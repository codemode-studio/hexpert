use crate::json::{Value, obj, parse};
use crate::rules::{
    AppMention, ambiguous_number, asks_for_more, heard_apps, is_control_candidate, is_interactive_role, mentioned_app, normalize, requests_control,
    unclear_app,
};
use crate::types::{Action, ControlInfo, DecideRequest, PickControlRequest};
use std::collections::{BTreeMap, VecDeque};
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::sync::Mutex;
use std::time::{Duration, Instant};

/// A loopback `llama-server` child that only accepts requests carrying its random token.
pub(crate) struct Server {
    child: Child,
    port: u16,
    token: String,
    binary: String,
    model: String,
    answers: Answers,
}

/// The last few answers by request. The models answer the same request the same way, so a question asked while the
/// speaker paused is already answered once they turn out to be done.
#[derive(Default)]
struct Answers(Mutex<VecDeque<(String, String)>>);

impl Answers {
    const KEPT: usize = 8;

    fn get(&self, request: &str, ask: impl FnOnce() -> Result<String, String>) -> Result<String, String> {
        let known = self.0.lock().ok().and_then(|kept| kept.iter().find(|(asked, _)| asked == request).map(|(_, answer)| answer.clone()));
        if let Some(answer) = known {
            return Ok(answer);
        }
        let answer = ask()?;
        if let Ok(mut kept) = self.0.lock() {
            kept.truncate(Self::KEPT - 1);
            kept.push_front((request.into(), answer.clone()));
        }
        Ok(answer)
    }
}

impl Server {
    fn spawn(binary: &str, model: &str, extra: &[&str]) -> Result<Self, String> {
        if !Path::new(binary).exists() {
            return Err(format!("llama-server not found at {binary}"));
        }
        if !Path::new(model).exists() {
            return Err(format!("model not found at {model}"));
        }
        let listener = TcpListener::bind("127.0.0.1:0").map_err(|e| format!("bind port: {e}"))?;
        let port = listener.local_addr().map_err(|e| format!("local_addr: {e}"))?.port();
        drop(listener);
        let token = make_token();
        let port_arg = port.to_string();
        let child = Command::new(binary)
            .args(["-m", model, "-t", "2", "-tb", "2", "-ngl", "99", "-np", "1", "--no-ui"])
            .args(extra)
            .args(["--host", "127.0.0.1", "--port", &port_arg, "--api-key", &token])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| format!("spawn llama-server: {e}"))?;
        let mut server = Self { child, port, token, binary: binary.into(), model: model.into(), answers: Answers::default() };
        let deadline = Instant::now() + Duration::from_secs(30);
        while Instant::now() < deadline {
            if let Ok(Some(status)) = server.child.try_wait() {
                return Err(format!("llama-server exited early ({status})"));
            }
            if http_get_health(server.port, &server.token) {
                return Ok(server);
            }
            std::thread::sleep(Duration::from_millis(80));
        }
        Err("llama-server did not become ready in time".into())
    }

    fn alive(&mut self) -> bool {
        matches!(self.child.try_wait(), Ok(None))
    }

    fn serves(&mut self, binary: &str, model: &str) -> bool {
        self.binary == binary && self.model == model && self.alive()
    }

    pub(crate) fn post(&self, path: &str, body: &str) -> Result<String, String> {
        self.answers.get(body, || http_post_json(self.port, path, &self.token, body))
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

/// Manages the optional local `llama-server` processes: d1 on `/v1/systemone`, and an optional message extractor.
pub struct SystemOneEngine {
    server: Option<Server>,
    extractor: Option<Server>,
}

impl SystemOneEngine {
    pub fn new() -> Self {
        Self { server: None, extractor: None }
    }

    pub fn is_ready(&mut self) -> bool {
        if self.server.as_mut().is_some_and(|s| !s.alive()) {
            self.server = None;
        }
        self.server.is_some()
    }

    pub fn configure(
        &mut self,
        llama_server_path: Option<&str>,
        model_path: Option<&str>,
        extractor_path: Option<&str>,
    ) -> Result<bool, String> {
        let present = |s: Option<&str>| s.filter(|s| !s.is_empty()).map(str::to_owned);
        let (Some(binary), Some(model)) = (present(llama_server_path), present(model_path)) else {
            self.stop();
            return Ok(false);
        };
        match present(extractor_path) {
            Some(path) if !self.extractor.as_mut().is_some_and(|s| s.serves(&binary, &path)) => {
                self.extractor = None;
                self.extractor = Server::spawn(&binary, &path, &["-c", "4096", "--jinja", "--reasoning", "off"]).ok();
            }
            Some(_) => {}
            None => self.extractor = None,
        }
        if self.server.as_mut().is_some_and(|s| s.serves(&binary, &model)) {
            return Ok(true);
        }
        self.server = None;
        self.server = Some(Server::spawn(&binary, &model, &["-c", "4096", "-b", "4096", "-ub", "4096"])?);
        Ok(true)
    }

    pub fn stop(&mut self) {
        self.server = None;
        self.extractor = None;
    }

    pub(crate) fn extractor(&mut self) -> Option<&Server> {
        if self.extractor.as_mut().is_some_and(|s| !s.alive()) {
            self.extractor = None;
        }
        self.extractor.as_ref()
    }

    pub fn confirm_plan(&mut self, plan: &crate::planner::Plan, text: &str) -> Option<f64> {
        if !self.is_ready() { return None; }
        let response = self.server.as_ref()?.post("/v1/systemone", &plan.payload(text).encode()).ok()?;
        let parsed = parse(&response).ok()?;
        let (choice, score) = top_choice(parsed.get("answers")?.get("plan")?)?;
        (choice == plan.intent && (0.8..=1.0).contains(&score)).then_some(score)
    }

    /// Routes with d1 (when `route`) while the extractor, if installed and relevant, reads a message to send or draft.
    pub fn route_and_compose(&mut self, req: &DecideRequest, route: bool) -> (Option<Action>, Option<(Action, f64)>) {
        self.is_ready();
        let run_extractor = crate::compose::might_dictate(req);
        if run_extractor {
            self.extractor();
        }
        let (server, extractor) = (self.server.as_ref(), run_extractor.then(|| self.extractor.as_ref()).flatten());
        std::thread::scope(|scope| {
            let composed = extractor.map(|e| scope.spawn(move || crate::compose::extract(e, req)));
            let routed = server.filter(|_| route).and_then(|s| route_with(s, req));
            (composed.and_then(|h| h.join().ok().flatten()), routed)
        })
    }

    /// Whether speech heard on a call that doesn't name Hexpert is still clearly for it.
    pub fn calls_on(&mut self, text: &str) -> bool {
        /// 37 of 63 requests in a test set score above this, and 1 of 63 things said in meetings or at home.
        const MIN_ON_CALL: f64 = 0.78;
        if text.split_whitespace().count() < 3 || !self.is_ready() {
            return false;
        }
        let request = obj([
            ("state", Value::String(format!("Voice transcript: {text}"))),
            ("questions", obj([("call", choice(
                "The speaker is on a call with colleagues. Is this said to the computer assistant or to the colleagues?",
                obj([
                    ("computer", Value::String("The computer assistant: a command or question about apps, files, the web, music, messages, reminders or the weather.".into())),
                    ("colleagues", Value::String("The colleagues: updates, numbers, deadlines, blockers, sharing a screen, a file or a link, who does or owns what, agreeing, thanking or greeting.".into())),
                ]),
            ))])),
        ]);
        let response = self.server.as_ref().and_then(|server| parse(&server.post("/v1/systemone", &request.encode()).ok()?).ok());
        let computer = response.as_ref().and_then(|r| probability(r.get("answers")?.get("call")?, "computer"));
        computer.is_some_and(|computer| computer >= MIN_ON_CALL)
    }

    pub fn route(&mut self, req: &DecideRequest) -> Option<(Action, f64)> {
        self.is_ready();
        route_with(self.server.as_ref()?, req)
    }

    /// Evaluates ambiguous or semantically phrased control targets via `/v1/systemone`.
    pub fn pick_control(&mut self, req: &PickControlRequest) -> Option<(i64, String, f64)> {
        if !self.is_ready() || req.controls.is_empty() {
            return None;
        }
        let server = self.server.as_ref()?;
        pick_control_with(req, |payload| {
            parse(&server.post("/v1/systemone", &payload.encode()).ok()?).ok()
        })
    }
}

fn route_with(server: &Server, req: &DecideRequest) -> Option<(Action, f64)> {
    let selected = select_candidate_apps(req, 12);
    let body = build_payload(req, &selected).encode();
    let parsed = parse(&server.post("/v1/systemone", &body).ok()?).ok()?;
    interpret_response(&parsed, req, &selected)
}

/// Picks up to `limit` app indices from `req.apps`, prioritizing any app whose name matches
/// words in `req.text`, followed by running apps, so installed apps past index 24 still match.
pub fn select_candidate_apps(req: &DecideRequest, limit: usize) -> Vec<usize> {
    let text_norm = normalize(&req.text);
    let text_compact = text_norm.replace(' ', "");
    let text_words: Vec<&str> = text_norm.split_whitespace().collect();
    let heard = heard_apps(&req.text, &req.apps);

    let mut ranked: Vec<(u8, usize)> = req
        .apps
        .iter()
        .enumerate()
        .map(|(idx, app)| {
            let name_norm = normalize(&app.name);
            let name_compact = name_norm.replace(' ', "");
            let text_match = heard.contains_key(&app.id)
                || (!name_compact.is_empty()
                    && (text_compact.contains(&name_compact)
                        || name_norm
                            .split_whitespace()
                            .any(|w| w.len() >= 3 && text_words.iter().any(|tw| *tw == w || tw.starts_with(w) || w.starts_with(*tw)))));
            let tier = if text_match && app.running {
                0
            } else if text_match {
                1
            } else if app.running {
                2
            } else {
                3
            };
            (tier, idx)
        })
        .collect();
    ranked.sort_by_key(|&(tier, idx)| (tier, idx));
    ranked.into_iter().take(limit).map(|(_, idx)| idx).collect()
}

pub fn build_payload(req: &DecideRequest, selected: &[usize]) -> Value {
    if let Some(Action::Integration { tool, .. }) = crate::integrations::lookup_candidate(req) {
        let criteria = obj([
            (tool, Value::String("Look up a named person in Contacts or a named file on this Mac.".into())),
            ("delegate", Value::String("Any other task, including multi-step requests.".into())),
        ]);
        let mut questions = BTreeMap::from([("route".to_string(), obj([
            ("type", Value::String("choice".into())),
            ("instructions", Value::String("Is this a single, direct lookup request?".into())),
            ("criteria", criteria),
        ]))]);
        if req.continuous_mode || req.awaiting_answer {
            questions.extend(audience_questions());
        }
        return obj([("state", Value::String(req.text.clone())), ("questions", Value::Object(questions))]);
    }
    let heard = heard_apps(&req.text, &req.apps);
    let mut app_criteria = BTreeMap::new();
    for (slot, &app_idx) in selected.iter().enumerate() {
        let app = &req.apps[app_idx];
        let status = if app.running {
            if app.background { " (running in background)" } else { " (running)" }
        } else {
            ""
        };
        let sounded = match heard.get(&app.id) {
            Some(phrase) if !normalize(&app.name).contains(phrase.as_str()) => format!(", heard as \"{phrase}\""),
            _ => String::new(),
        };
        app_criteria.insert(format!("app_{slot}"), Value::String(format!("{}{status}{sounded}", app.name)));
    }
    app_criteria.insert(
        "none".into(),
        Value::String("No matching application named".into()),
    );

    let mut route_map = BTreeMap::new();
    route_map.insert(
        "open_app".into(),
        Value::String("Just launch, show, bring to the front, switch to or go back to a named application, with nothing to play, find or do inside it.".into()),
    );
    route_map.insert(
        "quit_app".into(),
        Value::String("Quit, close, stop or terminate a running or background application.".into()),
    );
    let offers_control = req.computer_use_allowed && requests_control(&req.text);
    if offers_control {
        route_map.insert(
            "ui_action".into(),
            Value::String("Click, hit, press, submit, select or open a specific button, thread, tab or UI control inside the focused app or a named app.".into()),
        );
    }
    if req.computer_use_allowed {
        route_map.insert(
            "scroll_down".into(),
            Value::String("Scroll down in the focused window or a named app.".into()),
        );
        route_map.insert(
            "scroll_up".into(),
            Value::String("Scroll up in the focused window or a named app.".into()),
        );
    }
    route_map.insert(
        "start_recording".into(),
        Value::String("Begin recording a meeting or call now.".into()),
    );
    route_map.insert(
        "stop_recording".into(),
        Value::String("End an active meeting recording now.".into()),
    );
    if req.assistant_busy {
        route_map.insert(
            "stop_action".into(),
            Value::String("Stop, cancel, pause or abort the assistant's currently running action without closing listening.".into()),
        );
    }
    if req.continuous_mode {
        route_map.insert(
            "stop_listening".into(),
            Value::String("Hexpert itself should stop listening, turn off the microphone, go to sleep or take a break.".into()),
        );
    }
    route_map.insert(
        "quit_hexpert".into(),
        Value::String("Quit, turn off or shut down Hexpert, the assistant itself. Not another application.".into()),
    );
    route_map.insert(
        "delegate".into(),
        Value::String("Write or compose text, answer a question, play, find or search for something inside an app, code, or any multi-step task for the AI agent.".into()),
    );
    route_map.insert(
        "ignore".into(),
        Value::String("Negation, cancellation, bystander side conversation, filler, or speech not directed at the assistant.".into()),
    );
    let route_criteria = Value::Object(route_map);

    let focused_line = match &req.focused_app {
        Some(name) if req.computer_use_allowed => format!("\nFocused app: {name} (UI clicks allowed)"),
        Some(name) => format!("\nFocused app: {name}"),
        None => String::new(),
    };
    let window_line = match &req.window_title {
        Some(title) => format!("\nFocused window: {title}"),
        None => String::new(),
    };
    let screen_line = match &req.screen_text {
        Some(text) => {
            let snippet: String = text.chars().take(600).collect();
            format!("\nVisible screen text: {snippet}")
        }
        None => String::new(),
    };
    // Follow-ups are short. Told about the last reply, d1 takes long talk in the room for one too.
    let talking = req.recent_assistant_reply || req.in_conversation || req.assistant_busy;
    let replied = if talking && !crate::long_speech::is_long(&req.text) {
        match (&req.last_request, &req.last_reply) {
            (Some(asked), Some(reply)) => format!("\nThe speaker just asked the assistant: “{asked}”\nThe assistant replied: “{reply}”"),
            (Some(asked), None) => format!("\nThe speaker just asked the assistant: “{asked}”"),
            _ => "\nThe assistant just replied to the speaker.".to_string(),
        }
    } else {
        String::new()
    };
    let asked = if req.awaiting_answer { "\nThe assistant just asked the speaker a question." } else { "" };
    // A long explanation says what it wants at the start or the end, and d1's context is small.
    const MAX_CHARS: usize = 1600;
    let length = req.text.chars().count();
    let transcript = if length > MAX_CHARS {
        let head: String = req.text.chars().take(MAX_CHARS / 2).collect();
        let tail: String = req.text.chars().skip(length - MAX_CHARS / 2).collect();
        format!("{head} … {tail}")
    } else {
        req.text.clone()
    };
    let state = format!(
        "Voice transcript: {transcript}{focused_line}{window_line}{screen_line}\nMeetings enabled: {}\nRecording active: {}{replied}{asked}",
        if req.meetings_enabled { "yes" } else { "no" },
        if req.recording_active { "yes" } else { "no" }
    );

    let route_instructions = if offers_control {
        "Choose the route for the speaker's final intent. Use ui_action only for an explicit request to activate one control. Use delegate for answers, searches, writing, transformations and multi-step tasks, even when an app is named or focused."
    } else if req.computer_use_allowed {
        "Choose the route for the speaker's final intent. Use delegate for answers, searches, writing, transformations and multi-step tasks, even when an app is named or focused."
    } else {
        "Choose the single route that matches the speaker's final intent. Use delegate whenever unsure or when the request asks to do something inside an app."
    };

    let mut questions = BTreeMap::new();
    questions.insert("route".to_string(), obj([
        ("type", Value::String("choice".into())),
        ("instructions", Value::String(route_instructions.into())),
        ("criteria", route_criteria),
    ]));
    questions.insert("app".to_string(), obj([
        ("type", Value::String("choice".into())),
        (
            "instructions",
            Value::String("Which application did the speaker explicitly name (even if it is already focused)? Allow phonetic spelling. Pick none if no app was named.".into()),
        ),
        ("criteria", Value::Object(app_criteria)),
    ]));
    if req.continuous_mode || req.awaiting_answer {
        questions.extend(audience_questions());
    }
    if crate::standby::applies(req) {
        questions.extend([crate::standby::question()]);
    }
    obj([("state", Value::String(state)), ("questions", Value::Object(questions))])
}

fn choice(instructions: &str, criteria: Value) -> Value {
    obj([
        ("type", Value::String("choice".into())),
        ("instructions", Value::String(instructions.into())),
        ("criteria", criteria),
    ])
}

/// Asks who speech is for in two ways, because d1 misjudges different phrases in each. `addressed` averages them.
fn audience_questions() -> [(String, Value); 2] {
    const TASKS: &str = "open, draw, write, plan, play, skip, find, check, monitor, send or explain something, how a project or app is going";
    const FAMILY: &str = "asking whether they saw, did, heard or called something or someone, or about what they want, feel, hold or are, such as food, keys, doors, chores, plans or greetings, or telling them to come, wait, eat, wash, hold something, get dressed or be careful";
    [
        ("audience".into(), choice(
            "The microphone is always on in a home office. Is the speaker talking to the computer assistant or to a person?",
            obj([
                ("assistant", Value::String(format!("The computer assistant: {TASKS}, why it did or did not do something, or a follow-up to its last reply, however short."))),
                ("someone_else", Value::String(format!("A person in the room: {FAMILY}. Also small talk, thinking aloud, or filler. Or a meeting, a song or a video."))),
            ]),
        )),
        ("wants".into(), choice(
            "Does the speaker want the computer to do or answer this, or is it people talking to each other?",
            obj([
                ("computer", Value::String(format!("The computer: {TASKS}, or why it did or did not do something."))),
                ("people", Value::String(format!("People: {FAMILY}. Also a meeting, a song, a video, a story or filler."))),
            ]),
        )),
    ]
}

/// How likely the speech is meant for Hexpert, from the answers to `audience_questions`.
fn addressed(answers: &Value) -> f64 {
    let share = |question, label| answers.get(question).and_then(|answer| probability(answer, label)).unwrap_or(0.0);
    (share("audience", "assistant") + share("wants", "computer")) / 2.0
}

/// How sure d1 must be that speech is for Hexpert to pass it to the agent, and to act on it right away.
/// Of 81 requests from real use 79 score above the first, and 14 of 97 things family members say to each other.
/// Knowing about a conversation raises every score, so there only the second counts.
const MIN_HEARD: f64 = 0.46;
const MIN_ADDRESSED: f64 = 0.5;

/// Validates a `/v1/systemone` response in deterministic Rust code before authorizing a local action.
pub fn interpret_response(resp: &Value, req: &DecideRequest, selected: &[usize]) -> Option<(Action, f64)> {
    let answers = resp.get("answers")?;
    if let Some((label, confidence)) = answers.get(crate::standby::QUESTION).and_then(top_choice) {
        if let Some(request) = crate::standby::confirmed(&req.text, &label, confidence) {
            return Some((Action::Standby(request), confidence));
        }
    }
    let route = answers.get("route")?;
    let (route_label, route_prob) = top_choice(route)?;
    let handoff = if (req.continuous_mode || req.awaiting_answer) && !req.is_for_hexpert() {
        let addressed = addressed(answers);
        if addressed < MIN_ADDRESSED && route_label != "stop_action" {
            let talking = req.in_conversation || req.recent_assistant_reply || req.assistant_busy;
            return Some(if addressed >= MIN_HEARD && !talking { (Action::Delegate, addressed) } else { (Action::Ignore, 1.0 - addressed) });
        }
        (addressed >= MIN_ADDRESSED).then_some((Action::Delegate, addressed))
    } else {
        None
    };
    interpret_action(answers, req, selected, &route_label, route_prob).or(handoff)
}

/// Speech d1 finds only likely, not clearly, meant for Hexpert reaches the agent but never drives the desktop.
pub fn is_tentative_handoff(routed: &Option<(Action, f64)>) -> bool {
    matches!(routed, Some((Action::Delegate, addressed)) if *addressed < MIN_ADDRESSED)
}

fn interpret_action(
    answers: &Value, req: &DecideRequest, selected: &[usize], route_label: &str, route_prob: f64,
) -> Option<(Action, f64)> {
    const MIN_CONFIDENCE: f64 = 0.72;
    let (mut route_label, mut route_prob) = (route_label, route_prob);
    if matches!(route_label, "stop_listening" | "quit_hexpert") {
        let share = |label| answers.get("route").and_then(|route| probability(route, label)).unwrap_or(0.0);
        let names_app = !crate::rules::names_hexpert(&req.text)
            && matches!(mentioned_app(&req.text, &req.apps), AppMention::Named(_) | AppMention::Several(_));
        if names_app {
            (route_label, route_prob) = ("quit_app", share("quit_app") + share("quit_hexpert"));
        } else if route_prob < MIN_CONFIDENCE {
            // Sure it means Hexpert itself but split between the two. A click undoes one, and the other asks first.
            route_prob = share("stop_listening") + share("quit_hexpert");
        }
    }
    if route_prob < MIN_CONFIDENCE {
        return None;
    }

    if let Some(candidate) = crate::integrations::lookup_candidate(req) {
        return match candidate {
            Action::Integration { tool, .. } if route_label == tool => Some((candidate, route_prob)),
            _ => None,
        };
    }

    let target_app = || {
        let mention = mentioned_app(&req.text, &req.apps);
        let selected_app = answers.get("app").and_then(top_choice)
            .filter(|(key, prob)| *prob >= MIN_CONFIDENCE && key != "none");
        if let Some((key, prob)) = selected_app {
            let index = key.strip_prefix("app_")?.parse::<usize>().ok()?;
            let app = req.apps.get(*selected.get(index)?)?;
            let heard = match mention {
                AppMention::Named(named) => named.id == app.id,
                AppMention::Several(apps) => route_label == "open_app" && apps.iter().any(|heard| heard.id == app.id),
                AppMention::Unspecified | AppMention::Unclear => false,
            };
            return heard.then_some((Some(app), route_prob.min(prob)));
        }
        let named = match mention {
            AppMention::Named(app) => Some(app),
            AppMention::Unspecified => None,
            AppMention::Several(_) | AppMention::Unclear => return None,
        };
        Some((named, if named.is_some() { MIN_CONFIDENCE } else { route_prob }))
    };

    let names_several = || matches!(mentioned_app(&req.text, &req.apps), AppMention::Several(_));
    let one_step = route_label == "open_app" || (route_label == "quit_app" && !names_several());
    if one_step && asks_for_more(&req.text, &req.apps) {
        return Some((Action::Delegate, route_prob));
    }

    match route_label {
        "ignore" => Some((Action::Ignore, route_prob)),
        "stop_action" if req.assistant_busy => Some((Action::StopAction, route_prob)),
        "stop_listening" | "quit_hexpert" if req.continuous_mode && crate::standby::is_for_a_while(&req.text) => {
            Some((Action::Standby(crate::standby::Request { first: None }), route_prob))
        }
        "stop_listening" if req.continuous_mode => Some((Action::StopListening, route_prob)),
        "quit_hexpert" => Some((Action::QuitHexpert, route_prob)),
        "start_recording" if req.meetings_enabled => Some((Action::StartRecording, route_prob)),
        "stop_recording" if req.meetings_enabled => Some((Action::StopRecording, route_prob)),
        "ui_action" => {
            if !req.computer_use_allowed || !requests_control(&req.text) {
                return None;
            }
            let (app, confidence) = target_app()?;
            let action = match app {
                Some(app) => Action::OpenInApp {
                    app_id: app.id.clone(),
                    app_name: app.name.clone(),
                    target: req.text.clone(),
                },
                None => Action::ClickControl { target: req.text.clone() },
            };
            Some((action, confidence))
        }
        "scroll_down" | "scroll_up" if req.computer_use_allowed && crate::rules::only_scrolls(&req.text) => {
            let direction = if route_label == "scroll_up" { "up" } else { "down" }.to_string();
            let (app, confidence) = target_app()?;
            Some((
                Action::ScrollWindow {
                    app_id: app.map(|a| a.id.clone()),
                    app_name: app.map(|a| a.name.clone()),
                    direction,
                },
                confidence,
            ))
        }
        "open_app" | "quit_app" => {
            let quits = route_label == "quit_app";
            let Some((Some(app), confidence)) = target_app() else {
                if matches!(mentioned_app(&req.text, &req.apps), AppMention::Named(_)) {
                    return None;
                }
                let picked = answers.get("app").and_then(top_choice)
                    .and_then(|(key, _)| key.strip_prefix("app_")?.parse::<usize>().ok())
                    .and_then(|slot| req.apps.get(*selected.get(slot)?));
                let (spoken, candidates) = unclear_app(&req.text, picked, &req.apps, quits)?;
                return Some((
                    Action::ConfirmApp {
                        intent: if quits { "quit" } else { "open" },
                        force: false,
                        spoken,
                        candidates: candidates.into_iter().cloned().collect(),
                    },
                    route_prob,
                ));
            };
            if quits {
                if !app.running {
                    return None;
                }
                Some((
                    Action::QuitApp {
                        app_id: app.id.clone(),
                        app_name: app.name.clone(),
                        force: false,
                    },
                    confidence,
                ))
            } else {
                Some((
                    Action::OpenApp {
                        app_id: app.id.clone(),
                        app_name: app.name.clone(),
                    },
                    confidence,
                ))
            }
        }
        _ => Some((Action::Delegate, route_prob)),
    }
}

const MAX_CONTROLS: usize = 32;

fn ranked_controls(req: &PickControlRequest) -> Vec<(u8, usize)> {
    const STOP: &[&str] = &[
        "the", "to", "in", "on", "at", "for", "of", "and", "or", "a", "an", "this", "that", "open",
        "hit", "click", "press", "tap", "push", "select", "go", "switch", "jump", "thread", "button",
        "tab", "window", "no", "na", "em", "de", "da", "do", "pra", "pro", "para", "o", "os", "as",
        "uma", "um", "ver", "botao", "abre", "vai", "clica",
    ];
    let query_norm = normalize(&req.query);
    let query_words: Vec<&str> = query_norm
        .split_whitespace()
        .filter(|w| w.len() >= 2 && !STOP.contains(w))
        .collect();

    let mut ranked: Vec<(u8, usize)> = req
        .controls
        .iter()
        .enumerate()
        .filter(|(_, c)| is_control_candidate(c))
        .map(|(idx, c)| {
            let label_norm = normalize(&c.label);
            let word_match = query_words.iter().any(|qw| label_norm.contains(qw));
            let interactive = is_interactive_role(&c.role);
            let tier = match (interactive, word_match) {
                (true, true) => 0,
                (true, false) => 1,
                (false, true) => 2,
                (false, false) => 3,
            };
            (tier, idx)
        })
        .collect();
    ranked.sort_unstable();
    ranked.truncate(MAX_CONTROLS);
    ranked
}

fn build_control_payload(req: &PickControlRequest, selected: &[(u8, usize)]) -> Value {
    let mut criteria = BTreeMap::new();
    for (slot, &(_, ctrl_idx)) in selected.iter().enumerate() {
        let ctrl: &ControlInfo = &req.controls[ctrl_idx];
        criteria.insert(format!("ctrl_{slot}"), Value::String(ctrl.label.clone()));
    }
    criteria.insert("none".into(), Value::String("None".into()));

    obj([
        ("state", Value::String(format!("Command: {}", req.query))),
        (
            "questions",
            obj([(
                "control",
                obj([
                    ("type", Value::String("choice".into())),
                    (
                        "instructions",
                        Value::String("Choose the single control the user asked to activate. Choose None if the control is ambiguous or would only be one step toward the requested result.".into()),
                    ),
                    ("criteria", Value::Object(criteria)),
                ]),
            )]),
        ),
    ])
}

pub fn pick_control_with(
    req: &PickControlRequest,
    mut ask: impl FnMut(Value) -> Option<Value>,
) -> Option<(i64, String, f64)> {
    const MIN_CONTROL: f64 = 0.90;
    let mut selected = ranked_controls(req);
    if selected.is_empty() {
        return None;
    }
    let mut predict = |order: &[(u8, usize)]| {
        let response = ask(build_control_payload(req, order))?;
        let (key, prob) = top_choice(response.get("answers")?.get("control")?)?;
        let slot: usize = key.strip_prefix("ctrl_")?.parse().ok()?;
        let &(_, index) = order.get(slot)?;
        Some((index, prob))
    };
    let (ctrl_idx, prob) = predict(&selected)?;
    if !(0.50..=1.0).contains(&prob) {
        return None;
    }
    let ctrl = &req.controls[ctrl_idx];
    let label = normalize(&ctrl.label);
    if label.is_empty() || ambiguous_number(req, ctrl) {
        return None;
    }
    if req.controls.iter().enumerate().any(|(i, other)| {
        i != ctrl_idx && (other.index == ctrl.index || (other.role == ctrl.role && normalize(&other.label) == label))
    }) {
        return None;
    }
    if prob >= MIN_CONTROL {
        return Some((ctrl.index, ctrl.label.clone(), prob));
    }
    if req.controls.len() > MAX_CONTROLS {
        return None;
    }
    let mut reordered = false;
    for tier in selected.chunk_by_mut(|a, b| a.0 == b.0) {
        reordered |= tier.len() > 1;
        tier.reverse();
    }
    if !reordered {
        return None;
    }
    let (confirmed, confidence) = predict(&selected)?;
    (confirmed == ctrl_idx && (MIN_CONTROL..=1.0).contains(&confidence))
        .then(|| (ctrl.index, ctrl.label.clone(), confidence))
}

fn probability(answer: &Value, label: &str) -> Option<f64> {
    answer.get("probabilities")?.get(label)?.as_f64()
}

fn top_choice(answer: &Value) -> Option<(String, f64)> {
    let label = answer
        .get("answer")
        .or_else(|| answer.get("choice"))
        .and_then(Value::as_str)?
        .to_string();
    let prob = answer
        .get("probabilities")
        .and_then(|p| p.get(&label))
        .and_then(Value::as_f64)
        .or_else(|| answer.get("confidence").and_then(Value::as_f64))
        .unwrap_or(0.0);
    Some((label, prob))
}

fn make_token() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    format!("hexpert-{}-{nanos:x}", std::process::id())
}

fn http_get_health(port: u16, token: &str) -> bool {
    let Ok(mut stream) = TcpStream::connect_timeout(
        &format!("127.0.0.1:{port}").parse().unwrap(),
        Duration::from_millis(300),
    ) else {
        return false;
    };
    let _ = stream.set_read_timeout(Some(Duration::from_millis(300)));
    let req = format!(
        "GET /health HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nConnection: close\r\n\r\n"
    );
    if stream.write_all(req.as_bytes()).is_err() {
        return false;
    }
    let mut buf = [0u8; 64];
    let Ok(n) = stream.read(&mut buf) else {
        return false;
    };
    std::str::from_utf8(&buf[..n])
        .map(|s| s.starts_with("HTTP/1.1 200") || s.starts_with("HTTP/1.0 200"))
        .unwrap_or(false)
}

fn http_post_json(port: u16, path: &str, token: &str, body: &str) -> Result<String, String> {
    let addr = format!("127.0.0.1:{port}")
        .parse()
        .map_err(|_| "bad addr".to_string())?;
    let mut stream = TcpStream::connect_timeout(&addr, Duration::from_millis(500))
        .map_err(|e| format!("connect: {e}"))?;
    let _ = stream.set_read_timeout(Some(Duration::from_millis(3500)));
    let _ = stream.set_write_timeout(Some(Duration::from_millis(500)));
    let header = format!(
        "POST {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
        body.len()
    );
    stream
        .write_all(header.as_bytes())
        .and_then(|_| stream.write_all(body.as_bytes()))
        .map_err(|e| format!("write: {e}"))?;
    let mut raw = Vec::new();
    stream.read_to_end(&mut raw).map_err(|e| format!("read: {e}"))?;
    let text = String::from_utf8(raw).map_err(|_| "non-utf8 response".to_string())?;
    let (head, rest) = text.split_once("\r\n\r\n").ok_or("malformed http")?;
    if !head.starts_with("HTTP/1.1 200") && !head.starts_with("HTTP/1.0 200") {
        return Err(format!("http error: {}", head.lines().next().unwrap_or("")));
    }
    let chunked = head
        .lines()
        .any(|line| line.to_ascii_lowercase().contains("transfer-encoding:") && line.to_ascii_lowercase().contains("chunked"));
    if chunked {
        decode_chunked(rest)
    } else {
        Ok(rest.to_string())
    }
}

pub fn decode_chunked(mut input: &str) -> Result<String, String> {
    let mut out = String::new();
    loop {
        let Some((size_line, rest)) = input.split_once("\r\n") else {
            return Err("malformed chunked response".into());
        };
        let hex = size_line.split(';').next().unwrap_or("").trim();
        let size = usize::from_str_radix(hex, 16).map_err(|_| "invalid chunk size".to_string())?;
        if size == 0 {
            return Ok(out);
        }
        if rest.len() < size + 2 {
            return Err("truncated chunk".into());
        }
        out.push_str(&rest[..size]);
        input = &rest[size + 2..];
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_question_asked_twice_is_answered_once_and_a_failure_is_asked_again() {
        let answers = Answers::default();
        let asked = std::cell::Cell::new(0);
        let get = |request: &str, answer: Result<&str, &str>| {
            answers.get(request, || {
                asked.set(asked.get() + 1);
                answer.map(String::from).map_err(String::from)
            })
        };
        assert_eq!(get("open slack", Err("timed out")), Err("timed out".into()));
        assert_eq!(get("open slack", Ok("open_app")), Ok("open_app".into()));
        assert_eq!(get("open slack", Ok("asked again")), Ok("open_app".into()));
        assert_eq!(asked.get(), 2);
        for other in 0..Answers::KEPT {
            let _ = get(&other.to_string(), Ok("other"));
        }
        assert_eq!(get("open slack", Ok("asked again")), Ok("asked again".into()));
    }
}
