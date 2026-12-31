mod annotation;
mod compose;
mod dictation;
mod integrations;
mod json;
mod long_speech;
mod media;
mod background;
mod on_call;
mod rules;
mod scratch;
mod search;
mod standby;
mod planner;
mod style;
mod systemone;
mod types;
mod workflow;
mod workspace;

use crate::json::{Value, obj, parse};
use crate::systemone::SystemOneEngine;
use crate::types::{Action, DecideRequest, Decision, PickControlDecision, PickControlRequest};
use std::collections::VecDeque;
use std::io::{self, BufRead, Write};
use std::sync::mpsc;
use std::time::Instant;

fn main() {
    let stdin = io::stdin();
    let stdout = io::stdout();
    let mut out = io::BufWriter::new(stdout.lock());
    let mut engine = SystemOneEngine::new();
    let mut workflows = workflow::Workflows::default();

    let (arrived, lines) = mpsc::channel();
    std::thread::spawn(move || {
        for line in stdin.lock().lines() {
            let Ok(line) = line else { break };
            if !line.trim().is_empty() && arrived.send(line).is_err() {
                break;
            }
        }
    });
    let mut waiting = VecDeque::new();
    while let Some(line) = next_line(&mut waiting, &lines) {
        let reply = handle_line(line.trim(), &mut engine, &mut workflows);
        if writeln!(out, "{}", reply.encode()).is_err() || out.flush().is_err() {
            break;
        }
    }
}

/// The oldest request still wanted. New speech makes earlier questions pointless, and d1 answers one at a time, so without
/// this a fast speaker waits behind everything they said before.
fn next_line(waiting: &mut VecDeque<String>, lines: &mpsc::Receiver<String>) -> Option<String> {
    loop {
        if waiting.is_empty() {
            waiting.push_back(lines.recv().ok()?);
        }
        waiting.extend(lines.try_iter());
        let taken_back: Vec<Value> = waiting.iter().filter_map(|line| cancelled(line)).collect();
        if !taken_back.is_empty() {
            waiting.retain(|line| cancelled(line).is_none() && !request_id(line).is_some_and(|id| taken_back.contains(&id)));
        }
        if let Some(line) = waiting.pop_front() {
            return Some(line);
        }
    }
}

fn request_id(line: &str) -> Option<Value> {
    parse(line.trim()).ok()?.get("id").cloned()
}

/// The request a "cancel" line takes back. It gets no reply.
fn cancelled(line: &str) -> Option<Value> {
    let message = parse(line.trim()).ok()?;
    (message.get("method").and_then(Value::as_str) == Some("cancel")).then(|| message.get("params")?.get("id").cloned())?
}

fn handle_line(line: &str, engine: &mut SystemOneEngine, workflows: &mut workflow::Workflows) -> Value {
    let req = match parse(line) {
        Ok(v) => v,
        Err(err) => return error_reply(Value::Null, -32700, &err),
    };
    let id = req.get("id").cloned().unwrap_or(Value::Null);
    let Some(method) = req.get("method").and_then(Value::as_str) else {
        return error_reply(id, -32600, "missing method");
    };
    let params = req.get("params");

    match method {
        "workflow" => match workflows.event(params.unwrap_or(&Value::Null)) {
            Ok(result) => ok_reply(id, result),
            Err(message) => error_reply(id, -32602, message),
        },
        "ping" => ok_reply(
            id,
            obj([
                ("version", Value::String(env!("CARGO_PKG_VERSION").into())),
                ("modelReady", Value::Bool(engine.is_ready())),
            ]),
        ),
        "configure" => {
            let server = params.and_then(|p| p.get("llamaServerPath")).and_then(Value::as_str);
            let model = params.and_then(|p| p.get("modelPath")).and_then(Value::as_str);
            let extractor = params.and_then(|p| p.get("extractorModelPath")).and_then(Value::as_str);
            match engine.configure(server, model, extractor) {
                Ok(ready) => ok_reply(id, obj([("modelReady", Value::Bool(ready))])),
                Err(err) => error_reply(id, -32000, &err),
            }
        }
        "on_call" => {
            let Some(text) = params.and_then(|p| p.get("text")).and_then(Value::as_str) else {
                return error_reply(id, -32602, "missing text");
            };
            let continues = params.and_then(|p| p.get("continues")).and_then(Value::as_bool).unwrap_or(false);
            // Someone else on the call must not answer a question or approve an action.
            let answering = params.and_then(|p| p.get("answering")).and_then(Value::as_bool).unwrap_or(false);
            let speech = on_call::addressed(text, continues)
                .or_else(|| (!answering && engine.calls_on(text)).then(|| (text.to_string(), false)));
            let reply = match speech {
                Some((text, open)) => obj([("text", Value::String(text)), ("open", Value::Bool(open))]),
                None => obj([]),
            };
            ok_reply(id, reply)
        }
        "decide" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let decide_req = match DecideRequest::from_json(params) {
                Ok(r) => r,
                Err(err) => return error_reply(id, -32602, &err),
            };
            let (decide_req, decision, latest_only) = decide_joined(decide_req, engine);
            let mut reply = decision.to_json();
            if let Value::Object(map) = &mut reply {
                if latest_only {
                    map.insert("latestOnly".into(), Value::Bool(true));
                }
                map.insert("interrupts".into(), Value::Bool(rules::interrupts(&decide_req)));
                if let Some(next) = long_speech::review(&decide_req, &decision, || engine.route(&decide_req)) {
                    map.insert("waitSeconds".into(), Value::Number(next.wait));
                    if next.delegate {
                        map.insert("thenDelegate".into(), Value::Bool(true));
                    }
                }
                if !matches!(decision.action, Action::Ignore | Action::StopAction | Action::Standby(_)) && rules::after_current(&decide_req) {
                    map.insert("afterCurrent".into(), Value::Bool(true));
                }
                if matches!(decision.action, Action::Delegate) && rules::asks_to_repeat(&rules::normalize(&decide_req.text)) {
                    map.insert("repeats".into(), Value::Bool(true));
                }
                if matches!(decision.action, Action::Delegate) && rules::requests_connector(&decide_req.text) {
                    map.insert("connector".into(), Value::Bool(true));
                } else if matches!(decision.action, Action::Delegate) {
                    if let Some(app) = rules::opens_first(&decide_req) {
                        map.insert("opensApp".into(), obj([("id", Value::String(app.id)), ("name", Value::String(app.name))]));
                    }
                    if let Some(target) = rules::window_target(&decide_req) {
                        map.insert("windowTarget".into(), Value::String(target));
                    } else if let Some((name, focus)) = rules::context_window(&decide_req) {
                        map.insert("contextWindow".into(), Value::String(name));
                        if focus {
                            map.insert("focusWindow".into(), Value::Bool(true));
                        }
                    }
                    if let Some(intent) = rules::desktop_request(&decide_req) {
                        map.insert("expectsInput".into(), Value::Bool(true));
                        if intent.draft {
                            map.insert("expectsDraft".into(), Value::Bool(true));
                        }
                        if let Some(name) = intent.destination {
                            map.insert("destination".into(), Value::String(name));
                        }
                    }
                }
                if background::stops(&decide_req.text) {
                    map.insert("stopsBackground".into(), Value::Bool(true));
                }
                if params.get("backgroundAllowed").and_then(Value::as_bool).unwrap_or(false)
                    && !decide_req.awaiting_answer
                    && !matches!(decision.action, Action::Ignore | Action::StopAction | Action::StopListening | Action::Standby(_) | Action::QuitHexpert)
                {
                    if let Some(task) = background::task(&decide_req.text) {
                        map.insert("backgroundTask".into(), Value::String(task));
                    }
                }
            }
            ok_reply(id, reply)
        }
        "prepare" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let decide_req = match DecideRequest::from_json(params) {
                Ok(r) => r,
                Err(err) => return error_reply(id, -32602, &err),
            };
            // A window the shell finds by name needs no model, but only the shell knows whether it's there.
            let decide_req = DecideRequest { check_window: false, ..decide_req };
            let pause = long_speech::pause(&decide_req);
            // The answers are kept for the same questions once the pause turns out to be the end.
            if !params.get("onCall").and_then(Value::as_bool).unwrap_or(false) {
                let (decide_req, decision, _) = decide_joined(decide_req, engine);
                long_speech::review(&decide_req, &decision, || engine.route(&decide_req));
            } else if on_call::addressed(&decide_req.text, false).is_none() {
                engine.calls_on(&decide_req.text);
            }
            ok_reply(id, obj([("pauseSeconds", Value::Number(pause))]))
        }
        "pick_control" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let pick_req = match PickControlRequest::from_json(params) {
                Ok(r) => r,
                Err(err) => return error_reply(id, -32602, &err),
            };
            let rules_only = params.get("rulesOnly").and_then(Value::as_bool).unwrap_or(false);
            let decision = run_pick_control(&pick_req, engine, rules_only);
            ok_reply(id, decision.to_json())
        }
        "returned" => {
            let Some(text) = params.and_then(|p| p.get("text")).and_then(Value::as_str) else {
                return error_reply(id, -32602, "missing text");
            };
            let on_call = params.and_then(|p| p.get("onCall")).and_then(Value::as_bool).unwrap_or(false);
            ok_reply(id, standby::returned(text, on_call).map_or_else(|| obj([]), |text| obj([("text", Value::String(text))])))
        }
        "dictation" => {
            let Some(text) = params.and_then(|p| p.get("text")).and_then(Value::as_str) else {
                return error_reply(id, -32602, "missing text");
            };
            let previous = params.and_then(|p| p.get("previous")).and_then(Value::as_str);
            let (style, language) = dictation_style(params);
            let command = dictation::command(text, previous, style.is_some());
            let typed = match style.filter(|_| command.scratch.is_none()) {
                Some(style) => style::phrase(&command.text, previous, style, language, command.finish),
                None => command.text.clone(),
            };
            ok_reply(id, obj([
                ("text", Value::String(typed)),
                ("spoken", Value::String(command.text)),
                ("finish", Value::Bool(command.finish)),
                ("route", Value::Bool(command.route.is_some())),
                ("command", command.route.map_or(Value::Null, Value::String)),
                ("scratch", command.scratch.map_or(Value::Null, |scope| {
                    Value::String(if scope == scratch::Scope::All { "all" } else { "last" }.into())
                })),
            ]))
        }
        "style" => {
            let Some(text) = params.and_then(|p| p.get("text")).and_then(Value::as_str) else {
                return error_reply(id, -32602, "missing text");
            };
            let (style, language) = dictation_style(params);
            let styled = style.map_or_else(|| text.into(), |style| style::format(text, style, language));
            ok_reply(id, obj([("text", Value::String(styled))]))
        }
        "resolve_app" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let Some(query) = params.get("query").and_then(Value::as_str) else {
                return error_reply(id, -32602, "missing query");
            };
            let apps = params
                .get("apps")
                .and_then(Value::as_array)
                .map(|items| items.iter().filter_map(types::AppInfo::from_json).collect::<Vec<_>>())
                .unwrap_or_default();
            let entry = |app: &types::AppInfo| {
                obj([("appId", Value::String(app.id.clone())), ("appName", Value::String(app.name.clone()))])
            };
            if let Some(app) = rules::resolve_app(query, &apps, false) {
                return ok_reply(id, entry(app));
            }
            let candidates = rules::rank_apps(query, &apps, false)
                .into_iter()
                .filter(|(_, score)| *score >= 80)
                .take(3)
                .map(|(app, _)| entry(app))
                .collect();
            ok_reply(id, obj([("candidates", Value::Array(candidates))]))
        }
        "speculate" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let decide_req = match DecideRequest::from_json(params) {
                Ok(r) => r,
                Err(err) => return error_reply(id, -32602, &err),
            };
            if let Some(plan) = planner::Plan::candidate(&decide_req) {
                engine.confirm_plan(&plan, &decide_req.text);
                return ok_reply(id, obj([("needsDesktop", Value::Bool(false))]));
            }
            let (app, needs_desktop) = rules::speculate(&decide_req);
            let result = match app {
                Some(app) => obj([
                    ("needsDesktop", Value::Bool(needs_desktop)),
                    ("appId", Value::String(app.id)),
                    ("appName", Value::String(app.name)),
                ]),
                None => obj([("needsDesktop", Value::Bool(needs_desktop))]),
            };
            ok_reply(id, result)
        }
        other => error_reply(id, -32601, &format!("unknown method {other}")),
    }
}

/// The style and spoken language a dictation asks for. Without a style the words stay as they were heard.
fn dictation_style(params: Option<&Value>) -> (Option<style::Style>, &str) {
    let field = |name| params.and_then(|p| p.get(name)).and_then(Value::as_str);
    (field("style").and_then(style::Style::parse), field("language").unwrap_or_default())
}

/// A command is never lost to the unfinished speech it was joined to: "so I was going to the. Stop listening."
/// Commands for Hexpert itself always count. Others count once the joined speech in `whole` was ignored.
fn latest_command(req: &DecideRequest, whole: Option<&Decision>) -> Option<(DecideRequest, Decision)> {
    let latest = DecideRequest { text: req.latest.clone()?, latest: None, settled: false, ..req.clone() };
    if latest.text == req.text {
        return None;
    }
    let ignored = whole.is_some_and(|whole| whole.action == Action::Ignore);
    let taken_back = || (req.assistant_busy || ignored).then(|| rules::taken_back(&latest.text)).flatten().map(|(action, _)| action);
    let action = rules::control_hexpert(&latest, &rules::normalize(&latest.text)).or_else(taken_back).or_else(|| {
        ignored.then(|| rules::decide(&latest)).flatten().filter(|action| *action != Action::Ignore)
    })?;
    let latency_ms = whole.map_or(0.0, |whole| whole.latency_ms);
    Some((latest, Decision { action, source: "rules", confidence: 1.0, latency_ms }))
}

/// Decides on the whole speech, or on its newest phrase alone when that is a command. The flag says which.
fn decide_joined(req: DecideRequest, engine: &mut SystemOneEngine) -> (DecideRequest, Decision, bool) {
    if let Some((latest, decision)) = latest_command(&req, None) {
        return (latest, decision, true);
    }
    let whole = run_decide(&req, engine);
    match latest_command(&req, Some(&whole)) {
        Some((latest, decision)) => (latest, decision, true),
        None => (req, whole, false),
    }
}

fn run_decide(req: &DecideRequest, engine: &mut SystemOneEngine) -> Decision {
    let started = Instant::now();
    let check_audience = req.continuous_mode && !req.is_for_hexpert();
    if !req.awaiting_answer && rules::requests_connector(&req.text) {
        let ignored = check_audience
            && (!engine.is_ready() || matches!(engine.route(req), Some((Action::Ignore, _)) | None));
        return Decision {
            action: if ignored { Action::Ignore } else { Action::Delegate },
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    let ruled = rules::decide(req);
    if req.awaiting_answer && ruled.is_none() {
        let routed = engine.route(req);
        let ignored = matches!(routed, Some((Action::Ignore, _)));
        return Decision {
            action: if ignored { Action::Ignore } else { Action::Delegate },
            source: if routed.is_some() { "systemone" } else { "rules" },
            confidence: routed.map_or(1.0, |(_, c)| c),
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some(Action::Plan { cloud_task: Some(_), .. }) = ruled {
        if let (Some(action), _) = engine.route_and_compose(req, false) {
            return Decision {
                action,
                source: "extractor",
                confidence: 1.0,
                latency_ms: started.elapsed().as_secs_f64() * 1000.0,
            };
        }
    }
    if let Some(action) = ruled {
        return Decision {
            action,
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if req.check_window && !req.assistant_busy && !check_audience && !rules::interrupts(req)
        && rules::window_target(req).is_some() && !rules::blocks_local_action(&req.text)
    {
        return Decision {
            action: Action::Delegate,
            source: "window",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some(action) = media::vague_command(req) {
        let ignored = !engine.is_ready() || matches!(engine.route(req), Some((Action::Ignore, _)) | None);
        return Decision {
            action: if ignored { Action::Ignore } else { action },
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if check_audience && !engine.is_ready() {
        // Without d1 nothing can tell a request from talk in the room, so only speech addressed to Hexpert counts.
        return Decision {
            action: Action::Ignore,
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some(plan) = planner::Plan::candidate(req) {
        let score = engine.confirm_plan(&plan, &req.text);
        return Decision {
            action: if score.is_some() { Action::Batch(plan) } else { Action::Delegate },
            source: if score.is_some() { "systemone" } else { "fallback" },
            confidence: score.unwrap_or(0.0),
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    let blocked = rules::blocks_local_action(&req.text);
    let (composed, routed) = if rules::forbids_action(&req.text) {
        (None, if check_audience || standby::applies(req) { engine.route(req) } else { None })
    } else {
        engine.route_and_compose(req, !blocked || check_audience || standby::applies(req))
    };
    if check_audience && routed.is_none() {
        return Decision {
            action: Action::Ignore,
            source: "fallback",
            confidence: 0.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some((Action::Ignore, confidence)) = routed {
        return Decision {
            action: Action::Ignore,
            source: "systemone",
            confidence,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some((action @ Action::Standby(_), confidence)) = routed {
        return Decision { action, source: "systemone", confidence, latency_ms: started.elapsed().as_secs_f64() * 1000.0 };
    }
    if check_audience && systemone::is_tentative_handoff(&routed) {
        return Decision {
            action: Action::Delegate,
            source: "systemone",
            confidence: routed.map_or(0.0, |(_, confidence)| confidence),
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    let other_action = matches!(routed, Some((ref action, _)) if *action != Action::Delegate);
    if composed.is_none() && !other_action && search::names_site(&req.text) {
        if let Some(action) = engine.extractor().and_then(|e| search::extract(e, req)) {
            return Decision {
                action,
                source: "extractor",
                confidence: 1.0,
                latency_ms: started.elapsed().as_secs_f64() * 1000.0,
            };
        }
    }
    if let Some(action) = composed {
        return Decision {
            action,
            source: "extractor",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if blocked {
        return Decision {
            action: Action::Delegate,
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some((action, confidence)) = routed {
        return Decision {
            action,
            source: "systemone",
            confidence,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    Decision {
        action: Action::Delegate,
        source: "fallback",
        confidence: 1.0,
        latency_ms: started.elapsed().as_secs_f64() * 1000.0,
    }
}

fn run_pick_control(req: &PickControlRequest, engine: &mut SystemOneEngine, rules_only: bool) -> PickControlDecision {
    let started = Instant::now();
    if let Some((index, label, confidence)) = rules::pick_control(req) {
        return PickControlDecision {
            element_index: Some(index),
            label: Some(label),
            source: "rules",
            confidence,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some((index, label, confidence)) = (!rules_only).then(|| engine.pick_control(req)).flatten() {
        return PickControlDecision {
            element_index: Some(index),
            label: Some(label),
            source: "systemone",
            confidence,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    PickControlDecision {
        element_index: None,
        label: None,
        source: "fallback",
        confidence: 0.0,
        latency_ms: started.elapsed().as_secs_f64() * 1000.0,
    }
}

fn ok_reply(id: Value, result: Value) -> Value {
    obj([("id", id), ("result", result)])
}

fn error_reply(id: Value, code: i32, message: &str) -> Value {
    obj([
        ("id", id),
        (
            "error",
            obj([
                ("code", Value::Number(f64::from(code))),
                ("message", Value::String(message.to_string())),
            ]),
        ),
    ])
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::types::AppInfo;

    fn sample_apps() -> Vec<AppInfo> {
        let app = |id: &str, name: &str, running: bool, background: bool| AppInfo {
            id: id.into(),
            name: name.into(),
            running,
            background,
            aliases: vec![],
        };
        vec![
            app("ai.opencode.desktop", "OpenCode", true, true),
            app("com.tinyspeck.slackmacgap", "Slack", true, false),
            app("com.spotify.client", "Spotify", false, false),
            app("com.t3tools.t3code", "T3 Code (Nightly)", true, false),
            app("com.apple.Notes", "Notes", false, false),
            app("com.apple.iCal", "Calendar", false, false),
            app("com.apple.TextEdit", "TextEdit", true, false),
        ]
    }

    fn req(text: &str) -> DecideRequest {
        DecideRequest {
            text: text.into(),
            apps: sample_apps(),
            focused_app: Some("T3 Code (Nightly)".into()),
            computer_use_allowed: true,
            recording_active: false,
            meetings_enabled: true,
            ..Default::default()
        }
    }

    #[test]
    fn native_drafts_never_submit_as_desktop_typing() {
        let mut engine = SystemOneEngine::new();
        let reply = handle_line(
            r#"{"id":1,"method":"decide","params":{"text":"Draft a message to Alex Example saying On my way!","computerUseAllowed":true,"macIntegrations":["messages","contacts"]}}"#,
            &mut engine,
            &mut workflow::Workflows::default(),
        );
        let result = reply.get("result").unwrap();
        assert_eq!(result.get("action").and_then(Value::as_str), Some("integration"), "{result:?}");
        assert_eq!(result.get("tool").and_then(Value::as_str), Some("draft_message"));
        assert_eq!(result.get("target").and_then(Value::as_str), Some("Alex Example"));
        assert_eq!(result.get("text").and_then(Value::as_str), Some("On my way!"));

        for (phrase, body) in [
            ("Draft a message to Amor saying, hey, testing Mac integrations.", "hey, testing Mac integrations."),
            ("Escreva um rascunho de mensagem para Amor, dizendo, “Oi, tudo bem?”", "Oi, tudo bem?"),
        ] {
            let mut request = req(phrase);
            request.mac_integrations = vec!["messages".into(), "contacts".into()];
            assert_eq!(run_decide(&request, &mut engine).action, Action::Integration {
                tool: "draft_message", target: "Amor".into(), text: body.into(),
            }, "{phrase}");
        }

        for phrase in [
            "Hey Hexpert, draft a message to Ana saying Hi",
            "Open Messages and draft a message to Ana saying Hi",
            "Draft a text message to Ana saying Hi",
            "Open Messages and send a message to Ana saying Hi",
            "Send a message to Ana saying hi and then email Max",
        ] {
            assert_eq!(run_decide(&req(phrase), &mut engine).action, Action::Delegate, "{phrase}");
        }
    }

    #[test]
    fn integration_routes_respect_capabilities_and_constrain_model_choices() {
        let mut engine = SystemOneEngine::new();
        let mut request = DecideRequest {
            mac_integrations: vec!["contacts".into(), "messages".into(), "shortcuts".into()],
            ..Default::default()
        };
        for (phrase, tool, expected_text) in [
            ("Hey Hexpert, draft a message to Ana saying Hi", "draft_message", "Hi"),
            ("Send a message to Ana saying Hello!", "send_message", "Hello!"),
            ("Send a message to Ana saying that I'm on my way", "send_message", "I'm on my way"),
            ("Manda uma mensagem para Ana dizendo “Não, amanhã!”", "send_message", "Não, amanhã!"),
            ("List my shortcuts", "list_shortcuts", ""),
        ] {
            request.text = phrase.into();
            let action = run_decide(&request, &mut engine).action;
            assert!(matches!(action, Action::Integration { tool: name, text, .. } if name == tool && text == expected_text), "{phrase}");
        }
        for phrase in [
            "Find files named Report.pdf", "Find contact Ana and then email her",
            "Send a message to Ana saying Hello and then email Max", "Don't run shortcut Focus",
            "Send a message to Ana saying, Hello and then email Max",
            "Draft a message to Ana saying,",
            "Draft a message to Ana about tomorrow", "Run shortcut -h",
        ] {
            request.text = phrase.into();
            assert_eq!(run_decide(&request, &mut engine).action, Action::Delegate, "{phrase}");
        }

        request.text = "Look for Ana Lima in my contacts".into();
        let choice = |tool: &str, confidence| obj([("answers", obj([("route", obj([
            ("choice", Value::String(tool.into())), ("confidence", Value::Number(confidence)),
        ]))]))]);
        assert!(systemone::interpret_response(&choice("send_message", 1.0), &request, &[]).is_none());
        assert!(systemone::interpret_response(&choice("find_contact", 0.4), &request, &[]).is_none());
        assert_eq!(systemone::interpret_response(&choice("find_contact", 0.95), &request, &[]),
            Some((Action::Integration { tool: "find_contact", target: "Ana Lima".into(), text: String::new() }, 0.95)));
        let asked = systemone::build_payload(&DecideRequest { continuous_mode: true, ..request.clone() }, &[]);
        assert!(asked.get("questions").and_then(|q| q.get("audience")).is_some(), "{asked:?}");
        request.mac_integrations.clear();
        assert!(systemone::interpret_response(&choice("find_contact", 1.0), &request, &[]).is_none());
    }

    #[test]
    fn stops_background_opencode_including_asr_spacing() {
        for phrase in [
            "Stop open code from running in background",
            "Stop OpenCode from running in the background via dock icon",
            "Quit OpenCode",
            "Para o OpenCode em segundo plano",
            "Fecha o open code por favor",
        ] {
            let action = rules::decide(&req(phrase));
            assert_eq!(
                action,
                Some(Action::QuitApp {
                    app_id: "ai.opencode.desktop".into(),
                    app_name: "OpenCode".into(),
                    force: false,
                }),
                "failed for: {phrase}"
            );
        }

        let forced = rules::decide(&req("Force quit OpenCode"));
        assert_eq!(
            forced,
            Some(Action::QuitApp {
                app_id: "ai.opencode.desktop".into(),
                app_name: "OpenCode".into(),
                force: true,
            })
        );
    }

    #[test]
    fn opens_the_app_at_once_when_the_request_wants_more_than_that() {
        let opens = |text: &str, state: &str| {
            let apps = r#"[{"id":"com.t3tools.t3code","name":"T3 Code (Nightly)","running":true},{"id":"com.spotify.client","name":"Spotify"},{"id":"com.tinyspeck.slackmacgap","name":"Slack"}]"#;
            let line = format!(r#"{{"id":1,"method":"decide","params":{{"text":"{text}","computerUseAllowed":true,"apps":{apps}{state}}}}}"#);
            let result = handle_line(&line, &mut SystemOneEngine::new(), &mut workflow::Workflows::default()).get("result").unwrap().clone();
            assert_eq!(result.get("action").and_then(Value::as_str), Some("delegate"), "{text}");
            result.get("opensApp").and_then(|app| app.get("name")).and_then(Value::as_str).map(String::from)
        };
        for (text, name) in [
            ("Open T3 Code and see if the tests passed.", "T3 Code (Nightly)"),
            ("Okay, open T3 Code to check on the release.", "T3 Code (Nightly)"),
            ("Go to Spotify and play some jazz.", "Spotify"),
            ("Open Slack and draft a reply to Ana. Don't send it.", "Slack"),
            ("Abre o Spotify e toca alguma coisa animada.", "Spotify"),
        ] {
            assert_eq!(opens(text, "").as_deref(), Some(name), "{text}");
        }
        for text in [
            "Don't open Spotify and tell me the weather.", "Tell me how to open Spotify and make a playlist.",
            "Do you know if I should open Spotify and pay for it?", "What's new, and is Spotify open?",
            "Open Spotify, never mind, tell me the weather.",
        ] {
            assert_eq!(opens(text, ""), None, "{text}");
        }
        assert_eq!(opens("Open Spotify and play some jazz.", r#","assistantBusy":true"#), None);
    }

    #[test]
    fn opens_apps_in_english_and_portuguese_with_corrections() {
        for text in ["And open Slack.", "Yes, open Slack", "Expat Open Slack."] {
            assert!(matches!(rules::decide(&req(text)), Some(Action::OpenApp { app_name, .. }) if app_name == "Slack"), "{text}");
        }
        let answer = DecideRequest { awaiting_answer: true, ..req("Yes, open Slack") };
        assert_eq!(rules::decide(&answer), None);
        let mut web = req("Go to Gmail");
        web.apps.push(AppInfo {
            id: "com.apple.mail".into(), name: "Mail".into(), running: true, background: false, aliases: vec![],
        });
        for name in ["Gmail", "G Mail", "XNotes"] {
            web.text = format!("Go to {name}");
            assert_eq!(run_decide(&web, &mut SystemOneEngine::new()).action, Action::Delegate, "{name}");
            assert!(rules::speculate(&web).0.is_none(), "{name}");
        }
        web.text = "Go to Gmail and draft a follow-up".into();
        assert!(rules::speculate(&web).0.is_none());
        web.text = "Open Mail".into();
        assert!(matches!(rules::decide(&web), Some(Action::OpenApp { app_name, .. }) if app_name == "Mail"));
        web.apps.last_mut().unwrap().aliases.push("Gmail".into());
        web.text = "Open Gmail".into();
        assert!(matches!(rules::decide(&web), Some(Action::OpenApp { app_name, .. }) if app_name == "Mail"));
        web.apps.push(AppInfo {
            id: "com.apple.Safari".into(), name: "Safari".into(), running: true, background: false, aliases: vec![],
        });
        for request in ["Open browser", "Abra o navegador"] {
            web.text = request.into();
            assert!(!matches!(rules::decide(&web), Some(Action::OpenApp { app_name, .. }) if app_name == "Safari"), "{request}");
        }
        web.text = "Abra o Safari".into();
        assert!(matches!(rules::decide(&web), Some(Action::OpenApp { app_name, .. }) if app_name == "Safari"));
        assert_eq!(
            rules::decide(&req("Open Spotify please")),
            Some(Action::OpenApp {
                app_id: "com.spotify.client".into(),
                app_name: "Spotify".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Abre o T três Code")),
            Some(Action::OpenApp {
                app_id: "com.t3tools.t3code".into(),
                app_name: "T3 Code (Nightly)".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Open tree code")),
            Some(Action::OpenApp { app_id: "com.t3tools.t3code".into(), app_name: "T3 Code (Nightly)".into() })
        );
        let mut two = sample_apps();
        two.push(AppInfo { id: "com.t3tools.t3code.stable".into(), name: "T3 Code".into(), running: false, background: false, aliases: vec![] });
        let resolve = |query: &str| {
            let apps = Value::Array(two.iter().map(|a| obj([("id", Value::String(a.id.clone())), ("name", Value::String(a.name.clone()))])).collect());
            let line = obj([("id", Value::Number(1.0)), ("method", Value::String("resolve_app".into())), ("params", obj([("query", Value::String(query.into())), ("apps", apps)]))]);
            handle_line(&line.encode(), &mut SystemOneEngine::new(), &mut workflow::Workflows::default()).get("result").cloned().unwrap_or(Value::Null)
        };
        assert_eq!(resolve("t3 code nightly").get("appId").and_then(Value::as_str), Some("com.t3tools.t3code"));
        let both = resolve("tree code");
        assert_eq!(both.get("appId"), None);
        assert_eq!(both.get("candidates").and_then(Value::as_array).map(|c| c.len()), Some(2));
        assert_eq!(
            rules::decide(&req("Muda pro Calendário pra mim.")),
            Some(Action::OpenApp {
                app_id: "com.apple.iCal".into(),
                app_name: "Calendar".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Actually, open Notes instead of Mail.")),
            Some(Action::OpenApp {
                app_id: "com.apple.Notes".into(),
                app_name: "Notes".into(),
            })
        );

        let mut mono_req = req("Open Mana Drive.");
        mono_req.apps.push(AppInfo {
            id: "dev.donnes.monodrive".into(),
            name: "Monodrive (Nightly)".into(),
            running: true,
            background: false,
            aliases: vec![],
        });
        assert_eq!(
            rules::decide(&mono_req),
            Some(Action::OpenApp {
                app_id: "dev.donnes.monodrive".into(),
                app_name: "Monodrive (Nightly)".into(),
            })
        );
        let mut onedrive_req = mono_req.clone();
        onedrive_req.text = "Open OneDrive.".into();
        assert_eq!(rules::decide(&onedrive_req), None);
    }

    #[test]
    fn rejects_questions_negations_and_compound_tasks() {
        for tricky in [
            "How do I open Slack at login?",
            "Como faço pra abrir o Slack ao iniciar?",
            "Don't stop recording.",
            "Não pare de gravar.",
            "Don't quit OpenCode.",
            "I already opened T3 Code.",
            "Open Slack and send Ana a message.",
            "Qual é o atalho para começar a gravar?",
            "Start or stop recording, I forget which.",
            "Quit Spotify", // Spotify is not running
        ] {
            assert_eq!(rules::decide(&req(tricky)), None, "should not fire locally: {tricky}");
        }
    }

    #[test]
    fn handles_recording_commands_and_respects_meetings_toggle() {
        assert_eq!(
            rules::decide(&req("Start recording this meeting.")),
            Some(Action::StartRecording)
        );
        assert_eq!(
            rules::decide(&req("Para de gravar agora.")),
            Some(Action::StopRecording)
        );
        let mut off = req("Start recording this meeting.");
        off.meetings_enabled = false;
        assert_eq!(rules::decide(&off), None);
    }

    #[test]
    fn starts_an_annotation_only_when_that_is_the_whole_request() {
        let ask = |text: &str| rules::decide(&DecideRequest { annotations: true, ..req(text) });
        for text in [
            "Start an annotation.", "start a annotation", "Hey Hexpert, start a new annotation please", "Let's start an annotation.",
            "Can you start annotating my screen?", "Annotate the screen", "Start a notation.", "Começa uma anotação", "Anota a tela",
        ] {
            assert_eq!(ask(text), Some(Action::StartAnnotation), "{text}");
        }
        for text in [
            "How do I start an annotation?", "Don't start an annotation", "We should start an annotation project",
            "Start an annotation in Preview and send it to Ana", "I already started an annotation",
        ] {
            assert_ne!(ask(text), Some(Action::StartAnnotation), "{text}");
        }
        assert_ne!(rules::decide(&req("Start an annotation.")), Some(Action::StartAnnotation), "an app without annotations");
    }

    #[test]
    fn only_words_that_end_it_matter_during_an_annotation() {
        let ask = |text: &str| rules::decide(&DecideRequest { annotating: true, ..req(text) });
        for text in ["Stop annotation.", "Stop the annotation", "Okay, stop recording", "Finish annotating please", "Para de gravar"] {
            assert_eq!(ask(text), Some(Action::StopAnnotation), "{text}");
        }
        for text in ["Stop recording should be red", "Open Slack", "The stop annotation button is too small", "Stop"] {
            assert_eq!(ask(text), Some(Action::Ignore), "{text}");
        }
    }

    #[test]
    fn hands_an_annotation_to_the_agent_app_they_name() {
        let app = |id: &str, name: &str| AppInfo { id: id.into(), name: name.into(), ..sample_apps()[0].clone() };
        let ask = |text: &str, ready: bool| {
            let mut request = DecideRequest { annotations: true, annotation_ready: ready, terminals: true, ..req(text) };
            request.apps.push(app("com.anthropic.claudefordesktop", "Claude"));
            rules::decide(&request)
        };
        let to = |id: &str, name: &str, submit| Some(Action::SendAnnotation { app_id: id.into(), app_name: name.into(), submit });
        let t3 = sample_apps().into_iter().find(|app| app.name.starts_with("T3")).unwrap();
        assert_eq!(ask("Send it to T3 Code.", true), to(&t3.id, &t3.name, true));
        assert_eq!(ask("Send my annotation to Claude desktop please", false), to("com.anthropic.claudefordesktop", "Claude", true));
        assert_eq!(ask("Paste this into T3 Code", true), to(&t3.id, &t3.name, false));
        assert_eq!(ask("Manda a anotação pro T3 Code", false), to(&t3.id, &t3.name, true));
        for elsewhere in ["Send it to Claude CLI", "Send it to Claude in my terminal", "Send it to T3 Code in the checkout thread", "Send it to Slack", "Send it to Ana"] {
            assert_eq!(ask(elsewhere, true), Some(Action::Delegate), "{elsewhere}");
        }
        assert!(!matches!(ask("Send it to T3 Code.", false), Some(Action::SendAnnotation { .. })), "nothing to send");
        for terminal in ["Send it to Claude CLI", "Send it to Claude in my terminal"] {
            let request = DecideRequest { annotations: true, annotation_ready: true, terminals: false, ..req(terminal) };
            assert_eq!(rules::decide(&request), Some(Action::CopyAnnotation), "{terminal}");
        }
    }

    #[test]
    fn a_related_control_is_not_an_instruction_to_click() {
        let choice = parse(
            r#"{"answers":{"route":{"choice":"ui_action","confidence":0.99},"app":{"choice":"app_1","confidence":0.99}}}"#,
        ).unwrap();
        for phrase in [
            "Calculate eight times six, please.",
            "Calculate 4 plus 7 on Calculator",
            "Make this photo brighter",
            "Get the average of column B in Numbers",
            "Summarize the open document in TextEdit",
            "Find the latest invoice in Slack",
            "Resuma a conversa no Slack",
        ] {
            let request = req(phrase);
            assert_eq!(rules::decide(&request), None, "{phrase}");
            assert!(systemone::interpret_response(&choice, &request, &[0, 1]).is_none(), "{phrase}");
        }
    }

    #[test]
    fn show_a_result_is_not_an_app_navigation_plan() {
        for phrase in [
            "Show me the latest invoice in Slack",
            "Could you show me total revenue in Notes, please?",
        ] {
            assert_eq!(run_decide(&req(phrase), &mut SystemOneEngine::new()).action, Action::Delegate, "{phrase}");
        }
        assert!(matches!(rules::decide(&req("Show me the Unblock thread in T3 Code")), Some(Action::OpenInApp { .. })));
    }

    #[test]
    fn quoted_text_and_submit_are_separate_instructions() {
        for (spoken, expected, submit) in [
            (r#""Budget 2.0" and send"#, "Budget 2.0", true),
            ("“This is a draft and send”", "This is a draft and send", false),
            ("“Tem um café.” and press Return.", "Tem um café.", true),
            (r#""Open the report and send it to Mia""#, "Open the report and send it to Mia", false),
        ] {
            let request = req(&format!("Open T3 Code in the Planning thread and type {spoken}"));
            assert!(matches!(rules::decide(&request), Some(Action::TypeInApp {
                text, submit: will_submit, ..
            }) if text == expected && will_submit == submit), "{spoken}");
        }
        for (spoken, expected) in [
            ("Hexpert, can you send a message on Slack to Connor saying that I might be late for our meeting", "I might be late for our meeting"),
            ("Send a message on Slack to Connor saying that works for me", "that works for me"),
            ("Manda uma mensagem no Slack pra Connor dizendo que vou me atrasar", "vou me atrasar"),
        ] {
            let decided = rules::decide(&req(spoken));
            assert!(matches!(&decided, Some(Action::TypeInApp {
                app_name: Some(app), target: Some(to), text, submit: true, ..
            }) if app == "Slack" && to == "connor" && text == expected), "{spoken}: {decided:?}");
        }
        let not_installed = req("Send a message on WhatsApp to Connor saying that I might be late for our meeting");
        assert_eq!(rules::decide(&not_installed), Some(Action::Delegate));
    }

    #[test]
    fn audience_and_app_identity_must_support_the_proposed_command() {
        let reply = parse(
            r#"{"answers":{"route":{"choice":"open_app","confidence":0.98},"app":{"choice":"app_0","confidence":0.98},"audience":{"probabilities":{"assistant":0.05,"someone_else":0.95}},"wants":{"probabilities":{"computer":0.1,"people":0.9}}}}"#,
        ).unwrap();
        let mut chatter = req("She was explaining how to open OpenCode");
        chatter.continuous_mode = true;
        assert!(matches!(systemone::interpret_response(&reply, &chatter, &[0]), Some((Action::Ignore, _))));
        let unavailable = req("Would you bring up the photo editor?");
        let unrelated = parse(r#"{"answers":{"route":{"choice":"open_app","confidence":0.98},"app":{"choice":"app_0","confidence":0.98}}}"#).unwrap();
        assert_eq!(systemone::interpret_response(&unrelated, &unavailable, &[0]), None);
        let mut split = req("Open G Mail");
        split.apps.push(AppInfo {
            id: "com.apple.mail".into(), name: "Mail".into(), running: true, background: false, aliases: vec![],
        });
        let selected = [split.apps.len() - 1];
        assert_eq!(systemone::interpret_response(&unrelated, &split, &selected), None);
        split.text = "Open Mail".into();
        assert!(matches!(systemone::interpret_response(&unrelated, &split, &selected), Some((Action::OpenApp { .. }, _))));

        let mut request = req("Please open my photo editor and improve the contrast");
        request.continuous_mode = true;
        for confidence in [0.52, 0.98] {
            let response = obj([("answers", obj([
                ("route", obj([("choice", Value::String("open_app".into())), ("confidence", Value::Number(confidence))])),
                ("audience", obj([("probabilities", obj([("assistant", Value::Number(0.96))]))])),
                ("wants", obj([("probabilities", obj([("computer", Value::Number(0.96))]))])),
            ]))]);
            assert!(matches!(systemone::interpret_response(&response, &request, &[0]), Some((Action::Delegate, _))));
        }

        let spoken_to = |assistant: f64| obj([("answers", obj([
            ("route", obj([("choice", Value::String("open_app".into())), ("confidence", Value::Number(0.98))])),
            ("app", obj([("choice", Value::String("app_0".into())), ("confidence", Value::Number(0.98))])),
            ("audience", obj([("probabilities", obj([("assistant", Value::Number(assistant))]))])),
            ("wants", obj([("probabilities", obj([("computer", Value::Number(assistant))]))])),
        ]))]);
        let mut likely = req("Open OpenCode for Marta");
        likely.continuous_mode = true;
        assert!(matches!(systemone::interpret_response(&spoken_to(0.35), &likely, &[0]), Some((Action::Ignore, _))));
        let heard = systemone::interpret_response(&spoken_to(0.48), &likely, &[0]);
        assert!(matches!(heard, Some((Action::Delegate, _))), "{heard:?}");
        assert!(systemone::is_tentative_handoff(&heard));
    }

    #[test]
    fn d1_switches_apps_however_the_request_is_worded() {
        let answer = |route: &str, sure: f64, app: &str, app_sure: f64| obj([("answers", obj([
            ("route", obj([("choice", Value::String(route.into())), ("confidence", Value::Number(sure))])),
            ("app", obj([("choice", Value::String(app.into())), ("confidence", Value::Number(app_sure))])),
            ("audience", obj([("probabilities", obj([("assistant", Value::Number(0.76))]))])),
            ("wants", obj([("probabilities", obj([("computer", Value::Number(0.76))]))])),
        ]))]);
        let spoken = |text: &str| DecideRequest { continuous_mode: true, ..req(text) };
        let routed = |text: &str, route: &str, sure: f64, app: &str| {
            systemone::interpret_response(&answer(route, sure, app, 0.91), &spoken(text), &[0, 1, 2, 3, 4, 5, 6]).unwrap().0
        };
        for (text, app, name) in [
            ("Bring the tricode to front.", "app_3", "T3 Code (Nightly)"),
            ("Bring Slack back", "app_1", "Slack"),
            ("I want to see my calendar", "app_5", "Calendar"),
            ("Can you put Slack in front of my notes?", "app_1", "Slack"),
        ] {
            assert!(matches!(routed(text, "open_app", 0.95, app), Action::OpenApp { app_name, .. } if app_name == name), "{text}");
        }
        assert_eq!(routed("Quit Slack and tell me what's next.", "quit_app", 0.95, "app_1"), Action::Delegate);
        assert_eq!(routed("Turn up the volume on Spotify.", "open_app", 0.63, "app_2"), Action::Delegate);
        for text in [
            "Open T3 Code and see if the tests passed.", "Switch to T3 Code and start a new thread.",
            "Open T3 Code. Check how the release is going.", "Open T3 Code to check on the release.", "Abre o T3 Code e vê se o teste passou.", "Open T3 Code and Slack.",
        ] {
            assert_eq!(routed(text, "open_app", 0.95, "app_3"), Action::Delegate, "{text}");
        }
        for text in ["Open T3 Code and bring it to the front.", "Okay, and bring T3 Code to the front, please.", "Open T3 Code. Thank you."] {
            assert!(matches!(routed(text, "open_app", 0.95, "app_3"), Action::OpenApp { .. }), "{text}");
        }
        let two_apps = routed("I'm done with Slack, back to OpenCode", "quit_app", 0.95, "app_1");
        assert!(matches!(two_apps, Action::ConfirmApp { intent: "quit", .. }), "{two_apps:?}");

        let mut slip = spoken("Can you put purple s up?");
        slip.apps.push(AppInfo {
            id: "com.purpose.os".into(), name: "Purpose OS".into(), running: true, background: false, aliases: vec![],
        });
        let asked = systemone::interpret_response(&answer("open_app", 0.95, "app_0", 0.5), &slip, &[7]);
        assert!(matches!(
            asked,
            Some((Action::ConfirmApp { intent: "open", ref spoken, ref candidates, .. }, _))
                if spoken.contains("purple s") && candidates[0].name == "Purpose OS"
        ), "{asked:?}");
    }

    #[test]
    fn shutting_hexpert_down_never_quits_by_accident_or_touches_another_app() {
        let torn = |sleep: f64, quit: f64, quit_app: f64, app: &str| obj([("answers", obj([
            ("route", obj([
                ("choice", Value::String(if sleep > quit { "stop_listening" } else { "quit_hexpert" }.into())),
                ("probabilities", obj([
                    ("stop_listening", Value::Number(sleep)), ("quit_hexpert", Value::Number(quit)), ("quit_app", Value::Number(quit_app)),
                ])),
            ])),
            ("app", obj([("choice", Value::String(app.into())), ("confidence", Value::Number(0.95))])),
            ("audience", obj([("probabilities", obj([("assistant", Value::Number(0.8))]))])),
            ("wants", obj([("probabilities", obj([("computer", Value::Number(0.8))]))])),
        ]))]);
        let spoken = |text: &str| DecideRequest { continuous_mode: true, ..req(text) };
        let routed = |text: &str, answer: &Value| systemone::interpret_response(answer, &spoken(text), &[0, 1, 2, 3]).unwrap().0;
        assert_eq!(routed("Shut yourself down", &torn(0.03, 0.82, 0.12, "none")), Action::QuitHexpert);
        for text in ["Vai dormir", "Go to sleep", "Pode parar de ouvir"] {
            assert_eq!(routed(text, &torn(0.46, 0.42, 0.04, "none")), Action::StopListening, "{text}");
        }
        let away = Action::Standby(standby::Request { first: None });
        assert_eq!(routed("Get out of my way for a bit", &torn(0.84, 0.02, 0.04, "none")), away.clone());
        assert_eq!(routed("Go away for a while", &torn(0.02, 0.84, 0.04, "none")), away);
        assert_eq!(routed("Turn the mic off for a while", &torn(0.84, 0.02, 0.04, "none")), Action::StopListening);
        assert_eq!(routed("Desliga você mesmo", &torn(0.08, 0.70, 0.17, "none")), Action::QuitHexpert);
        assert_eq!(routed("Turn off the lights before you leave", &torn(0.09, 0.50, 0.19, "none")), Action::Delegate);
        assert!(matches!(
            routed("Turn T3 Code off", &torn(0.02, 0.80, 0.15, "app_3")), Action::QuitApp { app_name, .. } if app_name == "T3 Code (Nightly)"
        ));

        for text in ["Quit Hexpert.", "Fecha o Hexpert", "Please close Hexpert"] {
            assert_eq!(rules::decide(&spoken(text)), Some(Action::QuitHexpert), "{text}");
        }
        assert_eq!(rules::decide(&spoken("Stop yourself.")), Some(Action::StopListening));
        for text in [
            "Close yourself.", "Um close yourself.", "Turn yourself off", "Close yourselves.", "Exit yourself.", "Close hexpad.",
            "Exit Hexbird", "Exit.", "Feche o Hexpert", "Fecha você mesmo",
        ] {
            assert_eq!(rules::decide(&req(text)), Some(Action::QuitHexpert), "{text}");
        }
        for text in ["Stop hastening.", "Bows, stop hastening.", "Stop listening to me", "Pare de escutar."] {
            assert_eq!(rules::decide(&spoken(text)), Some(Action::StopListening), "{text}");
        }
        // The speech model writes a comma, not a full stop, for a short pause.
        for text in [
            "Hexpert, take a look at the tests. Stop listening.", "I don't like that one. Hexpert, stop listening.",
            "That looks great to me, thank you, stop listening.", "I am writing, stop listening.",
        ] {
            assert_eq!(rules::decide(&spoken(text)), Some(Action::StopListening), "{text}");
        }
        for text in ["That looks great to me, thank you. Close yourself.", "I am done now, close yourself."] {
            assert_eq!(rules::decide(&spoken(text)), Some(Action::QuitHexpert), "{text}");
        }
        for text in ["He said stop listening to them", "Take a look, but don't stop listening", "Take a look. Don't stop listening.", "Kids, stop fighting", "Stop testing", "Take care of yourself", "Close the window", "Never stop listening"] {
            assert!(!matches!(rules::decide(&spoken(text)), Some(Action::QuitHexpert | Action::StopListening)), "{text}");
        }
        let joined = |text: &str, latest: &str| {
            let request = DecideRequest { latest: Some(latest.into()), ..spoken(text) };
            latest_command(&request, Some(&Decision { action: Action::Ignore, source: "systemone", confidence: 0.43, latency_ms: 0.0 })).map(|(_, d)| d.action)
        };
        assert_eq!(joined("Close yourselves. Stop instincting. Stop listening.", "Stop listening."), Some(Action::StopListening));
        assert_eq!(joined("So I was going to the Exit yourself.", "Exit yourself."), Some(Action::QuitHexpert));
        assert!(matches!(joined("Here's a comparison of Open T3 Code.", "Open T3 Code."), Some(Action::OpenApp { .. })));
        assert_eq!(joined("Here's a comparison of the two calls", "the two calls"), None);

        // Taking a request back stops whatever provider is working on it, and room talk can't.
        let long = "In the settings page I want a new section. Scratch everything I just said and start over.";
        let busy = DecideRequest { assistant_busy: true, latest: Some("Scratch everything I just said and start over.".into()), ..spoken(long) };
        assert_eq!(latest_command(&busy, None).map(|(_, d)| d.action), Some(Action::Scratch { rest: None }));
        assert!(latest_command(&DecideRequest { assistant_busy: false, ..busy.clone() }, None).is_none());
        let working = DecideRequest { assistant_busy: true, ..spoken("Scratch that, make it blue instead.") };
        assert_eq!(rules::decide(&working), Some(Action::Scratch { rest: Some("make it blue instead.".into()) }));
        assert!(!matches!(rules::decide(&spoken("Scratch that.")), Some(Action::Scratch { .. })));
        assert_eq!(rules::decide(&req("Stop listening")), None);
        assert_eq!(rules::decide(&spoken("Don't quit Hexpert")), None);
        let mut answering = spoken("Quit Hexpert");
        answering.awaiting_answer = true;
        assert_eq!(rules::decide(&answering), Some(Action::QuitHexpert));
    }

    #[test]
    fn someone_back_from_standby_is_heard_even_when_d1_doubts_it() {
        let doubts = obj([("answers", obj([
            ("route", obj([("choice", Value::String("delegate".into())), ("probabilities", obj([("delegate", Value::Number(0.9))]))])),
            ("audience", obj([("probabilities", obj([("assistant", Value::Number(0.3))]))])),
            ("wants", obj([("probabilities", obj([("computer", Value::Number(0.3))]))])),
        ]))]);
        let said = DecideRequest { continuous_mode: true, ..req("Can you open cloud desktop?") };
        let back = DecideRequest { addressed: true, ..said.clone() };
        let action = |request: &DecideRequest| systemone::interpret_response(&doubts, request, &[]).map(|(action, _)| action);
        assert_eq!(action(&said), Some(Action::Ignore));
        assert_eq!(action(&back), Some(Action::Delegate));
    }

    #[test]
    fn d1_sees_the_app_that_was_heard_and_only_routes_it_can_use() {
        let mut crowded = req("Bring the tricode to front.");
        crowded.apps.splice(0..0, (0..20).map(|i| AppInfo {
            id: format!("com.other.{i}"), name: format!("Other {i}"), running: true, background: false, aliases: vec![],
        }));
        let payload = |request: &DecideRequest| {
            systemone::build_payload(request, &systemone::select_candidate_apps(request, 12)).encode()
        };
        assert!(payload(&crowded).contains(r#"T3 Code (Nightly) (running), heard as \"tricode\""#), "{}", payload(&crowded));
        assert!(!payload(&crowded).contains("ui_action"));
        assert!(payload(&req("Click the Send button")).contains("ui_action"));
    }

    #[test]
    fn an_unnamed_thing_in_an_app_is_never_clicked() {
        for text in [
            "Open a project on T3 Code.", "Open another project in T3 Code", "Go to some thread in T3 Code",
            "Abre um projeto no T3 Code", "Abre outra thread no T3 Code", "Open T3 Code to check on the release",
        ] {
            assert_eq!(rules::decide(&req(text)), None, "{text}");
        }
        for (text, wanted) in [
            ("Open the Planning project in T3 Code", "planning project"), ("Open a new tab in T3 Code", "new"),
            ("Abre a thread Unblock no T3 Code", "unblock"),
        ] {
            let decided = rules::decide(&req(text));
            assert!(matches!(&decided, Some(Action::OpenInApp { target, .. }) if target.contains(wanted)), "{text}: {decided:?}");
        }
        let mut stop = req("Stop, stop.");
        stop.assistant_busy = true;
        assert_eq!(rules::decide(&stop), Some(Action::StopAction));
    }

    #[test]
    fn leading_filler_never_changes_the_request() {
        let decide = |text: &str| {
            let mut request = req(text);
            request.continuous_mode = true;
            let apps = request.apps.iter().map(|app| obj([
                ("id", Value::String(app.id.clone())), ("name", Value::String(app.name.clone())), ("running", Value::Bool(app.running)),
            ])).collect();
            let line = obj([("id", Value::Number(1.0)), ("method", Value::String("decide".into())), ("params", obj([
                ("text", Value::String(text.into())), ("apps", Value::Array(apps)), ("computerUseAllowed", Value::Bool(true)),
            ]))]).encode();
            handle_line(&line, &mut SystemOneEngine::new(), &mut workflow::Workflows::default()).get("result").unwrap().clone()
        };
        for text in ["Uh bring the tricode.", "Um, open T3 Code", "Uh... um, focus on the T3 Code."] {
            assert_eq!(decide(text).get("appName").and_then(Value::as_str), Some("T3 Code (Nightly)"), "{text}");
        }
        assert_eq!(decide("Uh.").get("action").and_then(Value::as_str), Some("ignore"));
        assert_eq!(decide("Focus on the budget").get("windowTarget").and_then(Value::as_str), Some("budget"));
        assert_eq!(rules::strip_leading_filler("Umbrella order"), "Umbrella order");
    }

    #[test]
    fn validates_systemone_response_against_live_apps() {
        let r = req("shut down opencode");
        let selected: Vec<usize> = (0..r.apps.len()).collect();
        let resp = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"quit_app","probabilities":{"quit_app":0.92},"confidence":0.92},"app":{"type":"choice","choice":"app_0","probabilities":{"app_0":0.89},"confidence":0.89}}}"#,
        )
        .unwrap();
        let (action, conf) = systemone::interpret_response(&resp, &r, &selected).unwrap();
        assert_eq!(
            action,
            Action::QuitApp {
                app_id: "ai.opencode.desktop".into(),
                app_name: "OpenCode".into(),
                force: false,
            }
        );
        assert!((conf - 0.89).abs() < 1e-6);

        // Quitting a non-running app (Spotify = app_2) is rejected in code.
        let bad = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"quit_app","probabilities":{"quit_app":0.95},"confidence":0.95},"app":{"type":"choice","choice":"app_2","probabilities":{"app_2":0.95},"confidence":0.95}}}"#,
        )
        .unwrap();
        assert_eq!(systemone::interpret_response(&bad, &r, &selected), None);

        let hit_send = req("Hit send to the open thread.");
        let ui_focused = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"ui_action","probabilities":{"ui_action":0.96},"confidence":0.96},"app":{"type":"choice","choice":"none","probabilities":{"none":0.88},"confidence":0.88}}}"#,
        )
        .unwrap();
        assert_eq!(
            systemone::interpret_response(&ui_focused, &hit_send, &selected).map(|x| x.0),
            Some(Action::ClickControl {
                target: "Hit send to the open thread.".into(),
            })
        );

        let pick_req = PickControlRequest {
            query: "Hit send to the open thread.".into(),
            controls: vec![
                crate::types::ControlInfo { index: 5, label: "Send message".into(), role: "AXButton".into() },
                crate::types::ControlInfo { index: 6, label: "Settings".into(), role: "AXButton".into() },
            ],
        };
        let pick_resp = parse(
            r#"{"answers":{"control":{"type":"choice","choice":"ctrl_0","probabilities":{"ctrl_0":0.93,"none":0.02},"confidence":0.93}}}"#,
        )
        .unwrap();
        assert_eq!(
            systemone::pick_control_with(&pick_req, |_| Some(pick_resp.clone())).map(|x| x.0),
            Some(5)
        );
        let uncertain = parse(r#"{"answers":{"control":{"choice":"ctrl_1","probabilities":{"ctrl_1":0.57,"ctrl_0":0.39,"none":0.04}}}}"#).unwrap();
        assert_eq!(systemone::pick_control_with(&pick_req, |_| Some(uncertain.clone())), None);
        let mut duplicate = pick_req.clone();
        duplicate.controls.push(crate::types::ControlInfo { index: 7, label: "Send message".into(), role: "AXButton".into() });
        assert_eq!(systemone::pick_control_with(&duplicate, |_| Some(pick_resp.clone())), None);

        let scroll_resp = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"scroll_down","probabilities":{"scroll_down":0.94},"confidence":0.94},"app":{"type":"choice","choice":"none","probabilities":{"none":0.91},"confidence":0.91}}}"#,
        )
        .unwrap();
        let named = req("Scroll down in Slack");
        assert!(matches!(
            systemone::interpret_response(&scroll_resp, &named, &selected),
            Some((Action::ScrollWindow { app_id: Some(id), .. }, _)) if id == "com.tinyspeck.slackmacgap"
        ));
        let wrong_app = parse(
            r#"{"answers":{"route":{"choice":"scroll_up","confidence":0.98},"app":{"choice":"app_0","confidence":0.98}}}"#,
        ).unwrap();
        assert_eq!(systemone::interpret_response(&wrong_app, &req("Scroll up in Notes"), &selected), None);
        assert_eq!(systemone::interpret_response(&scroll_resp, &req("Scroll down in Notes or Slack"), &selected), None);
        assert!(matches!(
            systemone::interpret_response(&ui_focused, &req("Toggle mute in Slack"), &selected),
            Some((Action::OpenInApp { app_id, .. }, _)) if app_id == "com.tinyspeck.slackmacgap"
        ));
        assert_eq!(
            systemone::interpret_response(&scroll_resp, &req("Scroll down a bit"), &selected).map(|x| x.0),
            Some(Action::ScrollWindow {
                app_id: None,
                app_name: None,
                direction: "down".into(),
            })
        );
    }

    #[test]
    fn prioritizes_mentioned_apps_beyond_24_and_blocks_explicit_cancels() {
        let mut apps = Vec::new();
        for i in 0..35 {
            apps.push(AppInfo {
                id: format!("com.example.app{i}"),
                name: format!("App {i}"),
                running: false,
                background: false,
                aliases: vec![],
            });
        }
        apps.push(AppInfo {
            id: "com.spotify.client".into(),
            name: "Spotify".into(),
            running: false,
            background: false,
            aliases: vec![],
        });
        let r = DecideRequest {
            text: "Hey pull up my music player Spotify".into(),
            apps,
            focused_app: None,
            computer_use_allowed: false,
            recording_active: false,
            meetings_enabled: true,
            ..Default::default()
        };
        let selected = systemone::select_candidate_apps(&r, 24);
        assert_eq!(selected.len(), 24);
        assert_eq!(r.apps[selected[0]].id, "com.spotify.client");

        assert!(rules::blocks_local_action("Actually never mind, leave OpenCode alone"));
        assert!(rules::blocks_local_action("Don't stop recording"));
        assert!(!rules::blocks_local_action("I don't need OpenCode lingering around anymore"));
        assert_eq!(
            systemone::decode_chunked("4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n").unwrap(),
            "Wikipedia"
        );
    }

    #[test]
    fn requests_taken_back_before_their_turn_are_never_answered() {
        let (arrived, lines) = mpsc::channel();
        for line in [r#"{"id":1,"method":"decide"}"#, r#"{"id":2,"method":"decide"}"#, r#"{"method":"cancel","params":{"id":1}}"#, r#"{"id":3,"method":"ping"}"#] {
            arrived.send(line.to_string()).unwrap();
        }
        drop(arrived);
        let mut waiting = VecDeque::new();
        let answered: Vec<Value> = std::iter::from_fn(|| next_line(&mut waiting, &lines)).filter_map(|line| request_id(&line)).collect();
        assert_eq!(answered, [Value::Number(2.0), Value::Number(3.0)]);
    }

    #[test]
    fn only_a_plain_scroll_is_done_locally() {
        for text in ["Um scroll up.", "Scroll down in Slack", "Go down a bit", "Rola pra baixo", "scroll up a little more please", "Uh, scroll up, please.", "Hexpert, scroll down."] {
            assert!(rules::only_scrolls(text), "{text}");
        }
        for text in [
            "Um yeah, try again.", "Um bro, go to the channel not in the search, go to the fucking channel and scroll up and figure out",
            "go to the channel and scroll up and check", "Scroll up and find the QA report", "Again", "Scroll down and summarize this", "Scroll down, summarize this.", "Scroll up. What does it say?",
            "Rola pra baixo e resume isso",
        ] {
            assert!(!rules::only_scrolls(text), "{text}");
        }
    }

    #[test]
    fn json_rpc_round_trip_works() {
        let mut engine = SystemOneEngine::new();
        let ping = handle_line(r#"{"id":1,"method":"ping"}"#, &mut engine, &mut workflow::Workflows::default());
        assert_eq!(ping.get("result").and_then(|r| r.get("modelReady")).and_then(Value::as_bool), Some(false));

        let decide = handle_line(
            r#"{"id":2,"method":"decide","params":{"text":"Stop open code from running in background","recordingActive":false,"meetingsEnabled":true,"apps":[{"id":"ai.opencode.desktop","name":"OpenCode","running":true,"background":true}]}}"#,
            &mut engine,
            &mut workflow::Workflows::default(),
        );
        assert_eq!(
            decide.get("result").and_then(|r| r.get("action")).and_then(Value::as_str),
            Some("quit_app")
        );
        assert_eq!(
            decide.get("result").and_then(|r| r.get("appName")).and_then(Value::as_str),
            Some("OpenCode")
        );

        let interrupts = |text: &str| {
            let line = obj([("id", Value::Number(3.0)), ("method", Value::String("decide".into())), ("params", obj([
                ("text", Value::String(text.into())), ("assistantBusy", Value::Bool(true)), ("continuousMode", Value::Bool(true)),
                ("apps", Value::Array(sample_apps().iter().map(|a| obj([("id", Value::String(a.id.clone())), ("name", Value::String(a.name.clone()))])).collect())),
            ]))]);
            handle_line(&line.encode(), &mut SystemOneEngine::new(), &mut workflow::Workflows::default()).get("result").and_then(|r| r.get("interrupts")).and_then(Value::as_bool)
        };
        assert_eq!(interrupts("Wait, never mind, open Slack"), Some(true));
        assert_eq!(interrupts("Stop"), Some(true));
        assert_eq!(interrupts("Open Slack"), Some(false));
        assert_eq!(interrupts("Stop OpenCode"), Some(false));
    }

    #[test]
    fn queued_followups_require_work_in_progress() {
        let mut engine = SystemOneEngine::new();
        let mut follows = |text: &str, busy: bool| {
            let line = obj([("id", Value::Number(4.0)), ("method", Value::String("decide".into())), ("params", obj([
                ("text", Value::String(text.into())), ("assistantBusy", Value::Bool(busy)),
                ("computerUseAllowed", Value::Bool(true)),
            ]))]);
            handle_line(&line.encode(), &mut engine, &mut workflow::Workflows::default())
                .get("result").and_then(|r| r.get("afterCurrent")).and_then(Value::as_bool).unwrap_or(false)
        };
        for text in [
            "After that, draft a follow-up to the same person", "Then open a new thread in the project",
            "When you are done open the browser", "Once that's done, draft a reply", "E depois abra o editor",
        ] {
            assert!(follows(text, true), "{text}");
            assert!(!follows(text, false), "{text}");
        }
        for text in ["Actually use the other project", "Stop", "Then stop", "Wait, never mind, open Slack", "Then don't send it"] {
            assert!(!follows(text, true), "{text}");
        }
    }

    #[test]
    fn desktop_requests_distinguish_work_from_context_and_explicit_switches() {
        let mut engine = SystemOneEngine::new();
        let mut desktop = |text: &str, allowed: bool| {
            let line = obj([("id", Value::Number(5.0)), ("method", Value::String("decide".into())), ("params", obj([
                ("text", Value::String(text.into())), ("computerUseAllowed", Value::Bool(allowed)),
            ]))]);
            handle_line(&line.encode(), &mut engine, &mut workflow::Workflows::default())
                .get("result").cloned().unwrap()
        };
        for (text, name) in [
            ("Open a new thread under the North Star project. Don't run it.", "north star"),
            ("In the Delta folder, create a new document and type Hello.", "delta"),
            ("Crie um rascunho no projeto Mar Azul e não envie.", "mar azul"),
        ] {
            let result = desktop(text, true);
            assert_eq!(result.get("destination").and_then(Value::as_str), Some(name), "{text}");
            assert_eq!(result.get("expectsInput").and_then(Value::as_bool), Some(true), "{text}");
            assert!(desktop(text, false).get("destination").is_none());
        }
        for text in ["In the portal, compose a draft to Devon. Leave it unsent.",
                     "Hexpert, after that, draft that same person a follow-up. Leave it unsent.",
                     "Then please draft them a reply. Don't send it.",
                     "Draft a reply, then open a new thread. Don't send or run anything."] {
            assert_eq!(desktop(text, true).get("expectsDraft").and_then(Value::as_bool), Some(true), "{text}");
        }
        for text in ["What's on this screen?", "Summarize the window", "Write a poem", "Draft a response for me",
                     "Read the unsent draft in the browser", "Summarize the draft in this window",
                     "Create a new poem about winter", "Give me ideas for how to open a new business",
                     "In English, draft a response for me", "Then read the unsent draft in the browser",
                     "Should I open a new document?", "Give me a draft in Spanish", "Find the draft in my inbox",
                     "Don't click anything", "Open the Atlas project using MCP", "Explain how to open the Atlas project"] {
            let result = desktop(text, true);
            assert!(result.get("expectsInput").is_none() && result.get("destination").is_none(), "{text}");
        }
        for (text, name) in [
            ("In Nimbus, find Pat's email and draft a reply. Don't send it.", "nimbus"),
            ("Go to my Night Sky and find the latest invoice.", "night sky"),
            ("Hexpert, no Portal, encontre o pedido de ontem.", "portal"),
        ] {
            let result = desktop(text, true);
            assert_eq!(result.get("contextWindow").and_then(Value::as_str), Some(name), "{text}");
            assert!(result.get("windowTarget").is_none());
            assert!(desktop(text, false).get("contextWindow").is_none());
        }
        for text in ["Don't go to Night Sky and find an invoice", "In the morning, remind me",
                     "Go to https://example.com and check the weather", "In Portal, look up my files using MCP"] {
            assert!(desktop(text, true).get("contextWindow").is_none(), "{text}");
        }
        for text in ["Go to my Night Sky and open the invoice. Don't change anything.",
                     "Switch to Portal, then find the preview", "Vai pro Portal e procure o arquivo"] {
            assert_eq!(desktop(text, true).get("focusWindow").and_then(Value::as_bool), Some(true), "{text}");
        }
        for text in ["In Nimbus, read the latest email", "Go to Portal and check it in the background",
                     "Go to Nimbus and read the reply if I confirm", "Switch to Portal, never mind",
                     "Go to Portal and check the preview. Don't switch windows.", "Open Portal and write a reply"] {
            assert!(desktop(text, true).get("focusWindow").is_none(), "{text}");
        }
        let first_route = |text: &str, busy: bool, continuous: bool| {
            let line = obj([("id", Value::Number(6.0)), ("method", Value::String("decide".into())), ("params", obj([
                ("text", Value::String(text.into())), ("computerUseAllowed", Value::Bool(true)),
                ("checkWindow", Value::Bool(true)), ("assistantBusy", Value::Bool(busy)), ("continuousMode", Value::Bool(continuous)),
            ]))]);
            handle_line(&line.encode(), &mut SystemOneEngine::new(), &mut workflow::Workflows::default())
                .get("result").and_then(|r| r.get("source")).and_then(Value::as_str).map(str::to_owned)
        };
        assert_eq!(first_route("Switch to Project Atlas", false, false).as_deref(), Some("window"));
        assert_ne!(first_route("Switch to Project Atlas", true, false).as_deref(), Some("window"));
        assert_ne!(first_route("Switch to Project Atlas", false, true).as_deref(), Some("window"));
        assert_ne!(first_route("Open Portal and write a reply", false, false).as_deref(), Some("window"));
        let mut window = |text: &str, allowed: bool| desktop(text, allowed).get("windowTarget").and_then(Value::as_str).map(str::to_owned);
        assert_eq!(window("Go to my Gmail", true).as_deref(), Some("gmail"));
        assert_eq!(window("Switch to Project Atlas", true).as_deref(), Some("project atlas"));
        assert_eq!(window("Abra o quadro", true).as_deref(), Some("quadro"));
        assert_eq!(window("Go to my Gmail", false), None);
        for text in ["Open the portal and draft a reply", "Don't open Sprint", "Go to Sprint using MCP",
                     "What is the status of Sprint?", "Open https://example.org/", "open Sprint, then click Reply"] {
            assert_eq!(window(text, true), None, "{text}");
        }
    }

    #[test]
    fn numbered_controls_need_the_matching_number_in_both_pickers() {
        use crate::types::ControlInfo;
        let response = parse(r#"{"answers":{"control":{"choice":"ctrl_0","confidence":0.99}}}"#).unwrap();
        for (query, button, text, expected) in [
            ("Project", "Project (12)", "Project (3)", None),
            ("Project 3", "Project (12)", "Project (3)", None),
            ("Project 12", "Project (12)", "Project (3)", Some(8)),
            ("Inbox", "Inbox (5)", "Inbox (5)", Some(8)),
            ("Project 12", "Project (12)", "Project (12)", Some(8)),
            ("Step 2", "Step 2 of 5", "Step 1 of 5", Some(8)),
            ("Q1", "Q1 2025", "Q2 2025", Some(8)),
            ("T3 Code", "T3 Code (3)", "T3 Code (12)", None),
            ("Project 1", "Project 1 (12)", "Project 1 (3)", None),
            ("Project 3", "Project 1 (3)", "Project 2 (12)", None),
            ("Hit Project 12 in T3 Code", "Project (3)", "Project (12)", None),
        ] {
            let req = PickControlRequest {
                query: query.into(),
                controls: vec![
                    ControlInfo { index: 8, label: button.into(), role: "AXButton".into() },
                    ControlInfo { index: 9, label: text.into(), role: "AXStaticText".into() },
                ],
            };
            assert_eq!(rules::pick_control(&req).map(|p| p.0), expected, "{query}");
            assert_eq!(systemone::pick_control_with(&req, |_| Some(response.clone())).map(|p| p.0), expected, "{query}");
        }
    }

    #[test]
    fn uncertain_picks_need_a_confident_second_vote_for_the_same_control() {
        use crate::types::ControlInfo;
        let req = PickControlRequest {
            query: "Keep a copy of the report".into(),
            controls: vec![
                ControlInfo { index: 4, label: "Cancel".into(), role: "AXButton".into() },
                ControlInfo { index: 7, label: "View report".into(), role: "AXButton".into() },
                ControlInfo { index: 9, label: "Save report".into(), role: "AXButton".into() },
            ],
        };
        let vote = |choice: &str, confidence| obj([("answers", obj([("control", obj([
            ("choice", Value::String(choice.into())), ("confidence", Value::Number(confidence)),
        ]))]))]);
        let pick = |votes: Vec<Value>| {
            let mut replies = votes.into_iter();
            let result = systemone::pick_control_with(&req, |payload| {
                let criteria = payload.get("questions")?.get("control")?.get("criteria")?;
                assert_eq!(criteria.get("ctrl_2")?.as_str(), Some("Cancel"));
                Some(replies.next().expect("unexpected model call"))
            });
            assert_eq!(replies.len(), 0);
            result
        };
        assert_eq!(pick(vec![vote("ctrl_1", 0.57), vote("ctrl_0", 0.90)]), Some((9, "Save report".into(), 0.90)));
        assert_eq!(pick(vec![vote("ctrl_1", 0.57), vote("ctrl_1", 0.99)]), None);
        assert_eq!(pick(vec![vote("ctrl_1", 0.57), vote("ctrl_0", 0.89)]), None);
        assert_eq!(pick(vec![vote("ctrl_1", 0.49)]), None);
        assert_eq!(pick(vec![vote("none", 0.73)]), None);
        assert_eq!(pick(vec![vote("ctrl_1", 0.93)]).map(|p| p.0), Some(9));
    }

    #[test]
    fn routes_open_in_app_and_click_control_and_picks_interactive_elements() {
        for phrase in [
            "Tap on the Unblock thread in T3 Code",
            "Press the Unblock thread in T3 Code",
            "open t3 code in the Unblock thread",
            "Go to the Unblock thread in T3 Code",
            "Abre o T3 Code na thread Unblock",
            "Vai pra thread Unblock no T3 Code",
        ] {
            assert_eq!(
                rules::decide(&req(phrase)),
                Some(Action::OpenInApp {
                    app_id: "com.t3tools.t3code".into(),
                    app_name: "T3 Code (Nightly)".into(),
                    target: "unblock".into(),
                }),
                "failed for: {phrase}"
            );
        }

        assert_eq!(
            rules::decide(&req("Open Slack in #general")),
            Some(Action::OpenInApp {
                app_id: "com.tinyspeck.slackmacgap".into(),
                app_name: "Slack".into(),
                target: "general".into(),
            })
        );

        assert_eq!(
            rules::decide(&req("Click the Unblock thread")),
            Some(Action::ClickControl {
                target: "unblock".into(),
            })
        );

        for (phrase, expected) in [
            ("Click Alpha, no wait, click Bravo", "bravo"),
            ("Click A. No, wait, click B", "b"),
            ("Click A. No, wait, click B instead.", "b"),
        ] {
            assert_eq!(
                rules::decide(&req(phrase)),
                Some(Action::ClickControl { target: expected.into() })
            );
        }
        assert!(!matches!(
            rules::decide(&req("Click Alpha, no wait")),
            Some(Action::ClickControl { .. })
        ));

        for phrase in [
            r#"Open a blank page in TextEdit and jot down "Bring water"."#,
            "Please open a fresh document in Pages",
        ] {
            assert_eq!(rules::decide(&req(phrase)), None, "{phrase}");
            assert!(rules::blocks_local_action(phrase));
        }

        // Explicit literal type/send commands resolve locally in <1ms; open-ended compose tasks delegate.
        assert_eq!(
            rules::decide(&req("Open TextEdit and type Verified fast autonomous batch in the document")),
            Some(Action::TypeInApp {
                app_id: Some("com.apple.TextEdit".into()),
                app_name: Some("TextEdit".into()),
                target: None,
                text: "Verified fast autonomous batch".into(),
                submit: false,
            })
        );
        assert_eq!(
            rules::decide(&req(
                "Open the tricode and send a message to the unlock thread with the following make sure you are um testing everything."
            )),
            Some(Action::TypeInApp {
                app_id: Some("com.t3tools.t3code".into()),
                app_name: Some("T3 Code (Nightly)".into()),
                target: Some("unlock".into()),
                text: "make sure you are testing everything.".into(),
                submit: true,
            })
        );
        assert_eq!(
            rules::decide(&req("Open T3 Code in the Unblock thread and send looks good")),
            Some(Action::TypeInApp {
                app_id: Some("com.t3tools.t3code".into()),
                app_name: Some("T3 Code (Nightly)".into()),
                target: Some("unblock".into()),
                text: "looks good".into(),
                submit: true,
            })
        );
        assert_eq!(
            rules::decide(&req("Open T3 code and then send a message to the open thread asking for a video afterwards")),
            None
        );
        assert_eq!(
            rules::decide(&req("Open Slack in general and message Ana")),
            Some(Action::Plan {
                local_task: vec![
                    crate::types::LocalStep::OpenApp {
                        app_id: "com.tinyspeck.slackmacgap".into(),
                        app_name: "Slack".into(),
                    },
                    crate::types::LocalStep::ClickControl {
                        target: "general".into(),
                    },
                ],
                cloud_task: Some("message Ana".into()),
            })
        );
        assert!(rules::blocks_local_action(
            "Open T3 code and then send a message to the open thread asking for a video afterwards"
        ));
        assert!(!rules::blocks_local_action("Hit send to the open thread"));
        assert!(!rules::blocks_local_action("Open T3 Code in the Unblock thread"));

        // Prefer AXButton over AXStaticText, and tolerate ASR spacing ("on block" -> "Unblock").
        let controls = vec![
            crate::types::ControlInfo {
                index: 0,
                label: "T3 Code (Nightly)".into(),
                role: "AXWindow".into(),
            },
            crate::types::ControlInfo {
                index: 21,
                label: "Unblock, Working, ade".into(),
                role: "AXButton".into(),
            },
            crate::types::ControlInfo {
                index: 26,
                label: "Unblock".into(),
                role: "AXStaticText".into(),
            },
        ];
        let picked = rules::pick_control(&PickControlRequest {
            query: "unblock".into(),
            controls: controls.clone(),
        });
        assert_eq!(picked.as_ref().map(|p| p.0), Some(21));

        let asr = rules::pick_control(&PickControlRequest {
            query: "on block".into(),
            controls,
        });
        assert_eq!(asr.as_ref().map(|p| p.0), Some(21));

        // Ambiguous siblings tie cleanly and return None for Tier 1 / delegation.
        let ambiguous = rules::pick_control(&PickControlRequest {
            query: "unblock".into(),
            controls: vec![
                crate::types::ControlInfo { index: 10, label: "Unblock BE".into(), role: "AXButton".into() },
                crate::types::ControlInfo { index: 11, label: "Unblock FE".into(), role: "AXButton".into() },
            ],
        });
        assert_eq!(ambiguous, None);
    }

    #[test]
    fn speculates_safe_open_app_and_desktop_intent_from_partial_speech() {
        let apps = sample_apps();
        for task in [
            "In the client portal, compose a new draft to Devon. Leave it unsent.",
            "Now draft the same person a follow-up on the website",
            "Write an unsent draft to Sam",
            "Hexpert, post the teaser on X with the image",
            "Upload the invoice to the website",
        ] {
            assert_eq!(rules::speculate(&req(task)), (None, true), "{task}");
        }
        for other in ["Explain how to draft an email", "Draft a poem", "Write a poem about cats", "Don't open a new draft",
                      "Draft a response for me", "In English, draft a response for me", "Draft a poem for my friend",
                      "How do I post on X?"] {
            assert_eq!(rules::speculate(&req(other)), (None, false), "{other}");
        }

        let (app, desktop) = rules::speculate(&DecideRequest {
            text: "open t3 code and type in the opened".into(),
            apps: apps.clone(),
            computer_use_allowed: true,
            ..Default::default()
        });
        assert_eq!(app.as_ref().map(|a| a.id.as_str()), Some("com.t3tools.t3code"));
        assert!(desktop);

        let connector = req("Open T3 Code in the Roadmap thread using its MCP");
        assert_eq!(rules::speculate(&connector), (None, false));
        assert_eq!(run_decide(&connector, &mut SystemOneEngine::new()).action, Action::Delegate);
        assert!(rules::requests_connector("Confira minha agenda usando o MCP conectado"));
        assert!(rules::requests_connector("Revisa el correo con mi MCP"));
        assert!(!rules::requests_connector("Type use the MCP in Notes"));
        assert!(!rules::requests_connector("Click MCP settings"));
        assert!(!rules::requests_connector("Help me set up Blender with MCP"));
        assert!(!rules::requests_connector("Can you explain how to use MCP?"));
        assert!(!rules::requests_connector("Me ajuda a configurar o editor com MCP"));
        assert!(!rules::requests_connector("Explícame cómo usar una cuenta con MCP"));
        assert!(!rules::requests_connector("Don't use the MCP"));

        // Negations and quit commands must never speculate opening an app.
        let (neg_app, neg_desktop) = rules::speculate(&DecideRequest {
            text: "don't open t3 code".into(),
            apps: apps.clone(),
            computer_use_allowed: true,
            ..Default::default()
        });
        assert_eq!(neg_app, None);
        assert!(!neg_desktop);

        let (quit_app, quit_desktop) = rules::speculate(&DecideRequest {
            text: "stop opencode".into(),
            apps,
            computer_use_allowed: true,
            ..Default::default()
        });
        assert_eq!(quit_app, None);
        assert!(!quit_desktop);
    }

    #[test]
    fn asking_whether_hexpert_hears_you_always_gets_an_answer() {
        let mut engine = SystemOneEngine::new();
        let mut reply = |request: DecideRequest| match run_decide(&request, &mut engine).action {
            Action::Reply { text } => Some(text),
            _ => None,
        };
        let spoken = |text: &str| DecideRequest { continuous_mode: true, ..req(text) };
        for text in [
            "Can you hear me?", "Uh, can you hear me?", "Hello? Hear me?", "Can you hear me right now?", "Do you still hear me?",
            "Hexpert, are you listening?", "Are you listening to me?", "Hey, are you there?",
        ] {
            let check = rules::hearing_check(&rules::normalize(text)).expect(text);
            let first = reply(spoken(text)).expect(text);
            let next = reply(DecideRequest { settled: true, ..spoken(text) }).expect(text);
            assert!(check.answers(false).contains(&first) && check.answers(false).contains(&next) && first != next, "{text}");
            assert!(check.answers(true).contains(&reply(DecideRequest { assistant_busy: true, ..spoken(text) }).expect(text)), "{text}");
        }
        for text in ["Uh are you there? Uh are you there?", "Hello? Can you hear me? Hello?"] {
            assert!(reply(spoken(text)).is_some(), "{text}");
        }
        for text in ["Você está me ouvindo?", "Oi, tá me ouvindo?", "Consegue me ouvir?", "Você tá aí?"] {
            assert!(matches!(rules::hearing_check(&rules::normalize(text)), Some(rules::HearingCheck::Ai | rules::HearingCheck::Ouve)), "{text}");
            assert!(reply(spoken(text)).is_some(), "{text}");
        }
        assert!(reply(DecideRequest { awaiting_answer: true, ..spoken("Can you hear me?") }).is_some());
        assert!(reply(req("Can you hear me?")).is_some());

        for text in ["Did you hear me come in?", "Can you hear me, Ana?", "Can you hear the neighbours?", "Hello?", "What's going on?"] {
            assert_eq!(reply(spoken(text)), None, "{text}");
        }
        let on_a_call = |text: &str| DecideRequest { recording_active: true, ..spoken(text) };
        assert_eq!(reply(on_a_call("Can you hear me?")), None);
        assert!(reply(on_a_call("Hexpert, can you hear me?")).is_some());
    }

    #[test]
    fn simulates_continuous_listening_interrupts_chatter_and_commands() {
        let mut apps = sample_apps();
        apps.push(AppInfo {
            id: "com.microsoft.VSCode".into(),
            name: "Visual Studio Code".into(),
            running: true,
            background: false,
            aliases: vec![],
        });
        apps.push(AppInfo {
            id: "com.apple.Safari".into(),
            name: "Safari".into(),
            running: false,
            background: false,
            aliases: vec![],
        });

        let cont = |text: &str, busy: bool, recent: bool| DecideRequest {
            text: text.into(),
            apps: apps.clone(),
            focused_app: Some("T3 Code (Nightly)".into()),
            computer_use_allowed: true,
            meetings_enabled: false,
            continuous_mode: true,
            assistant_busy: busy,
            recent_assistant_reply: recent,
            ..Default::default()
        };

        // 1. Mid-action stop interrupts Codex/Computer Use without ending listening.
        for stop_phrase in [
            "stop",
            "stop, stop.",
            "stop stop stop",
            "stop doing that",
            "oh stop",
            "cancel that",
            "wait, cancel that",
            "hold on",
            "wait",
            "wait wait",
            "wait a second",
            "oh, wait a second",
            "never mind",
            "para com isso",
            "para, para",
            "cancela",
        ] {
            assert_eq!(
                rules::decide(&cont(stop_phrase, true, false)),
                Some(Action::StopAction),
                "expected StopAction while busy for: {stop_phrase}"
            );
            // When nothing is running, stop/hold on is silently ignored.
            assert_eq!(
                rules::decide(&cont(stop_phrase, false, false)),
                Some(Action::Ignore),
                "expected Ignore while idle for: {stop_phrase}"
            );
        }

        // 2. Compound interrupt + replacement command ("oh stop, close code", "hold on, open Safari").
        assert_eq!(
            rules::decide(&cont("oh stop, close opencode", true, false)),
            Some(Action::QuitApp {
                app_id: "ai.opencode.desktop".into(),
                app_name: "OpenCode".into(),
                force: false,
            })
        );
        assert_eq!(
            rules::decide(&cont("wait, never mind, open Safari", true, false)),
            Some(Action::OpenApp {
                app_id: "com.apple.Safari".into(),
                app_name: "Safari".into(),
            })
        );
        assert_eq!(
            rules::decide(&cont("hold on, close vs code", true, false)),
            Some(Action::QuitApp {
                app_id: "com.microsoft.VSCode".into(),
                app_name: "Visual Studio Code".into(),
                force: false,
            })
        );

        // 3. Abandoned sentences aren't acted on; finished speech goes to d1, which judges side conversations,
        // so real requests in any language are never thrown away by a word list.
        for fragment in ["Um yeah, I'll be the record and", "Um", "So I was going to the"] {
            assert_eq!(rules::decide(&cont(fragment, false, false)), Some(Action::Ignore), "fragment: {fragment}");
        }
        for speech in [
            "Search Amazon for a USB-C hub",
            "How many meetings do I have today?",
            "Responde pra Ana que eu vou atrasar",
            "¿Cuántas reuniones tengo hoy?",
            "Hey babe, what's for dinner tonight?",
        ] {
            assert_eq!(rules::decide(&cont(speech, false, false)), None, "left to d1: {speech}");
        }

        // 4. Real commands & assistant tasks STILL route cleanly in continuous mode!
        assert_eq!(
            rules::decide(&cont("Open Slack", false, false)),
            Some(Action::OpenApp {
                app_id: "com.tinyspeck.slackmacgap".into(),
                app_name: "Slack".into(),
            })
        );
        // Compound task delegates to Codex/Claude (returns None from Tier 0 so it escalates).
        for task in [
            "Open VS Code and work on the auth refactor",
            "Hey Hexpert, what's on my calendar today?",
            "Can you summarize what's on screen?",
            "Draft a quick reply to Alex about tomorrow",
            "Explain why this Swift test failed",
            "Open Messages, pick the first Amor contact, and write a draft message saying Hey. Do not send it.",
            "Text my wife that I'll be home for dinner",
            "Remind me to call Mom after lunch",
        ] {
            assert_eq!(
                rules::decide(&cont(task, false, false)),
                None,
                "expected cloud delegation (None) for real task: {task}"
            );
        }

        // 5. While the assistant's question is on screen, "never mind" drops it, a trailing fragment waits,
        // and anything else answers it unless d1 hears side speech.
        let answering = |text: &str| DecideRequest { awaiting_answer: true, ..cont(text, false, false) };
        assert_eq!(rules::decide(&answering("The blue one and")), Some(Action::Ignore));
        for reply in ["Green", "The cheaper one", "A segunda opção", "La más barata"] {
            assert_eq!(run_decide(&answering(reply), &mut SystemOneEngine::new()).action, Action::Delegate, "answer: {reply}");
        }
        assert_eq!(rules::decide(&answering("never mind")), Some(Action::StopAction));
        // Opening an app is no answer, so it stays instant. Only an exact app name counts.
        assert!(matches!(
            rules::decide(&answering("Open to three code.")), Some(Action::OpenApp { app_name, .. }) if app_name == "T3 Code (Nightly)"
        ));
        assert_eq!(rules::decide(&answering("Open the second one")), None);

        // 6. "Again" repeats the last thing during a conversation. Out of the blue, or with more words, it's d1's call.
        let conversing = |text: &str| DecideRequest { in_conversation: true, ..cont(text, false, false) };
        for text in ["Again.", "Okay, again please.", "Hexpert, one more time.", "De novo.", "Otra vez."] {
            assert_eq!(rules::decide(&conversing(text)), Some(Action::Delegate), "{text}");
            assert_eq!(rules::decide(&cont(text, true, false)), Some(Action::Delegate), "busy: {text}");
            assert_eq!(rules::decide(&answering(text)), Some(Action::Delegate), "answer: {text}");
            assert_eq!(rules::decide(&cont(text, false, false)), None, "idle: {text}");
        }
        assert_eq!(rules::decide(&conversing("She called again.")), None);
    }

    #[test]
    fn d1_sees_what_the_conversation_was_about() {
        let state = |extra: &str| {
            let json = format!(r#"{{"text":"And in Portuguese?","continuousMode":true{extra}}}"#);
            let request = DecideRequest::from_json(&parse(&json).unwrap()).unwrap();
            systemone::build_payload(&request, &[]).get("state").and_then(Value::as_str).unwrap().to_string()
        };
        let asked = r#","inConversation":true,"lastRequest":"Write a\n tagline""#;
        assert!(state(asked).ends_with("The speaker just asked the assistant: “Write a tagline”"));
        assert!(state(&format!(r#"{asked},"lastReply":"Big ideas.""#)).ends_with("tagline”\nThe assistant replied: “Big ideas.”"));
        assert!(state(r#","inConversation":true"#).ends_with("The assistant just replied to the speaker."));
        assert!(!state(r#","lastRequest":"Write a tagline""#).contains("tagline"));
    }

    #[test]
    fn plans_multi_step_local_task_and_parallel_cloud_task() {
        use crate::types::LocalStep;

        // 1. Pure local multi-step: Open TextEdit, create a new document, and type literal text (0 cloud calls!).
        assert_eq!(
            rules::decide(&req("Open TextEdit, create a new document, and type Shipping Hexpert 0.2.12.")),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::OpenApp {
                        app_id: "com.apple.TextEdit".into(),
                        app_name: "TextEdit".into(),
                    },
                    LocalStep::Hotkey {
                        key: "n".into(),
                        modifiers: vec!["cmd".into()],
                        label: "New document".into(),
                    },
                    LocalStep::TypeText {
                        target: None,
                        text: "Shipping Hexpert 0.2.12".into(),
                        submit: false,
                    },
                ],
                cloud_task: None,
            })
        );

        // 2. Hybrid parallel: local opens TextEdit + Cmd+N while cloud generates creative text in parallel!
        assert_eq!(
            rules::decide(&req("Open TextEdit, create a new document, and write a short five word greeting.")),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::OpenApp {
                        app_id: "com.apple.TextEdit".into(),
                        app_name: "TextEdit".into(),
                    },
                    LocalStep::Hotkey {
                        key: "n".into(),
                        modifiers: vec!["cmd".into()],
                        label: "New document".into(),
                    },
                ],
                cloud_task: Some("write a short five word greeting.".into()),
            })
        );

        // 3. Multi-step UI navigation in third-party app: Open Purpose OS and start a new thread on Purpose Monorepo.
        let mut purpose_req = req("Open Purpose OS and start a new thread on Purpose Monorepo.");
        purpose_req.apps.push(AppInfo {
            id: "com.purpose.os".into(),
            name: "Purpose OS (Nightly)".into(),
            running: false,
            background: false,
            aliases: vec![],
        });
        assert_eq!(
            rules::decide(&purpose_req),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::OpenApp {
                        app_id: "com.purpose.os".into(),
                        app_name: "Purpose OS (Nightly)".into(),
                    },
                    LocalStep::ClickControl {
                        target: "New thread".into(),
                    },
                    LocalStep::ClickControl {
                        target: "purpose monorepo".into(),
                    },
                ],
                cloud_task: None,
            })
        );

        // Naming the app or a condition instead of a project needs the assistant's judgment.
        for text in [
            "Start a new thread in T3 Code without a project, and ask it to say hello.",
            "Start a new thread in T3 Code, then press tab",
            "Open T3 Code, start a new thread without a project",
        ] {
            let mut thread_req = req(text);
            thread_req.apps.push(AppInfo {
                id: "com.t3tools.t3code".into(),
                name: "T3 Code (Nightly)".into(),
                running: true,
                background: false,
                aliases: vec![],
            });
            let clicked_a_condition = match rules::decide(&thread_req) {
                Some(Action::Plan { local_task, .. }) => local_task.iter().any(|step| matches!(step, LocalStep::ClickControl { .. })),
                _ => false,
            };
            assert!(!clicked_a_condition, "{text}");
        }

        let mut msg_req = req("Open Messages, pick the first Amor contact, and write a draft message saying Hey.");
        msg_req.apps.push(AppInfo {
            id: "com.apple.MobileSMS".into(),
            name: "Messages".into(),
            running: false,
            background: false,
            aliases: vec![],
        });
        assert_eq!(rules::decide(&msg_req), None);

        // 4. Local key presses, tab-then-send, phonetic app match, screen context payload, and extractor gating.
        assert_eq!(
            rules::decide(&req("Press tab")),
            Some(Action::Plan {
                local_task: vec![LocalStep::Hotkey {
                    key: "tab".into(),
                    modifiers: vec![],
                    label: "Press Tab".into(),
                }],
                cloud_task: None,
            })
        );
        assert_eq!(
            rules::decide(&req("Press tab and then send it")),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::Hotkey {
                        key: "tab".into(),
                        modifiers: vec![],
                        label: "Press Tab".into(),
                    },
                    LocalStep::Hotkey {
                        key: "return".into(),
                        modifiers: vec![],
                        label: "Press Return".into(),
                    },
                ],
                cloud_task: None,
            })
        );
        assert_eq!(
            rules::decide(&req("Press command enter")),
            Some(Action::Plan {
                local_task: vec![LocalStep::Hotkey {
                    key: "return".into(),
                    modifiers: vec!["cmd".into()],
                    label: "Press cmd+Return".into(),
                }],
                cloud_task: None,
            })
        );
        assert_eq!(
            rules::decide(&req("Click Save")),
            Some(Action::ClickControl { target: "save".into() })
        );
        assert_eq!(rules::decide(&req("Press send")), None);
        assert_eq!(rules::decide(&req("Don't press tab")), None);
        assert_eq!(rules::decide(&req("Press tab, stop")), None);
        assert_eq!(rules::decide(&req("Press tab and then send it, stop, stop.")), None);
        assert_eq!(rules::decide(&req("Press tab and then send it, wait")), None);
        assert_eq!(rules::decide(&req("Press tab, press return, stop, check first")), None);
        assert_eq!(rules::decide(&req("Press tab, press return, stop. Check first.")), None);
        assert_eq!(rules::decide(&req("Press tab, press return. Stop.")), None);
        assert_eq!(rules::decide(&req("Press tab, press return, but stop.")), None);
        assert_eq!(rules::decide(&req("Press tab, press return. Actually click Cancel instead.")), None);
        assert_eq!(rules::decide(&req("Press tab, submit it, stop")), None);
        assert_eq!(
            rules::decide(&req("Press Tab. Then send it.")),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::Hotkey {
                        key: "tab".into(),
                        modifiers: vec![],
                        label: "Press Tab".into(),
                    },
                    LocalStep::Hotkey {
                        key: "return".into(),
                        modifiers: vec![],
                        label: "Press Return".into(),
                    },
                ],
                cloud_task: None,
            })
        );
        assert_eq!(
            rules::decide(&req("Press Tab. And press Return.")),
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::Hotkey {
                        key: "tab".into(),
                        modifiers: vec![],
                        label: "Press Tab".into(),
                    },
                    LocalStep::Hotkey {
                        key: "return".into(),
                        modifiers: vec![],
                        label: "Press Return".into(),
                    },
                ],
                cloud_task: None,
            })
        );
        assert_eq!(rules::decide(&req("Open TextEdit, create a new document, wait")), None);

        let mut purple_req = req("Go to purple OS");
        purple_req.apps.push(AppInfo {
            id: "com.purpose.os".into(),
            name: "Purpose OS (Nightly)".into(),
            running: true,
            background: false,
            aliases: vec![],
        });
        assert_eq!(
            rules::decide(&purple_req),
            Some(Action::OpenApp {
                app_id: "com.purpose.os".into(),
                app_name: "Purpose OS (Nightly)".into(),
            })
        );

        // Unclear phonetic slips prompt for confirmation ("Did you mean...?") instead of delegating blindly.
        let mut confirm_req = req("Go to purple s");
        confirm_req.apps.push(AppInfo {
            id: "com.purpose.os".into(),
            name: "Purpose OS (Nightly)".into(),
            running: true,
            background: false,
            aliases: vec![],
        });
        confirm_req.apps.push(AppInfo {
            id: "com.excalidraw.app".into(),
            name: "Excalidraw".into(),
            running: false,
            background: false,
            aliases: vec![],
        });
        assert!(matches!(
            rules::decide(&confirm_req),
            Some(Action::ConfirmApp { intent: "open", ref spoken, ref candidates, .. })
                if spoken == "purple s" && candidates.len() == 1 && candidates[0].id == "com.purpose.os"
        ));
        let mut excala_req = confirm_req.clone();
        excala_req.text = "Open Excala".into();
        assert!(matches!(
            rules::decide(&excala_req),
            Some(Action::ConfirmApp { intent: "open", ref spoken, ref candidates, .. })
                if spoken == "excala" && candidates.len() == 1 && candidates[0].id == "com.excalidraw.app"
        ));
        let mut xoly_req = confirm_req.clone();
        xoly_req.text = "Open Xolydra".into();
        assert!(matches!(
            rules::decide(&xoly_req),
            Some(Action::ConfirmApp { intent: "open", ref candidates, .. })
                if candidates.len() == 1 && candidates[0].id == "com.excalidraw.app"
        ));
        // Non-app words never trigger confirmation.
        let mut non_app_req = confirm_req.clone();
        non_app_req.text = "Open the latest PR".into();
        assert_eq!(rules::decide(&non_app_req), None);
        // Once learned as an alias, the same pronunciation resolves directly with zero prompt,
        // and an explicit channel preference beats a running sibling sharing the same base name.
        let mut learned_req = confirm_req.clone();
        learned_req.apps.iter_mut().find(|a| a.id == "com.purpose.os").unwrap().aliases.push("purple s".into());
        assert_eq!(
            rules::decide(&learned_req),
            Some(Action::OpenApp {
                app_id: "com.purpose.os".into(),
                app_name: "Purpose OS (Nightly)".into(),
            })
        );
        let mut channel_req = req("Open T3 Code");
        channel_req.apps.push(AppInfo {
            id: "com.t3tools.t3code.stable".into(),
            name: "T3 Code".into(),
            running: true,
            background: false,
            aliases: vec![],
        });
        channel_req.apps.iter_mut().find(|a| a.id == "com.t3tools.t3code").unwrap().aliases.push("t three code".into());
        assert_eq!(
            rules::decide(&channel_req),
            Some(Action::OpenApp {
                app_id: "com.t3tools.t3code".into(),
                app_name: "T3 Code (Nightly)".into(),
            })
        );
        let mut spoken_channel_req = channel_req.clone();
        spoken_channel_req.text = "Open T three Code".into();
        spoken_channel_req.apps.iter_mut().find(|a| a.id == "com.t3tools.t3code").unwrap().running = false;
        assert_eq!(
            rules::decide(&spoken_channel_req),
            Some(Action::OpenApp {
                app_id: "com.t3tools.t3code".into(),
                app_name: "T3 Code (Nightly)".into(),
            })
        );

        let mut screen_req = req("Send the recommended prompt");
        screen_req.window_title = Some("Resume Focus Steps".into());
        let long_ocr = format!(
            "Purpose OS Header | {} … Suggested prompt: Why don't we just fix the flaky test?",
            "Sidebar item ".repeat(35)
        );
        assert!(long_ocr.chars().count() > 500 && long_ocr.chars().count() <= 600);
        screen_req.screen_text = Some(long_ocr);
        let selected = systemone::select_candidate_apps(&screen_req, 12);
        let payload = systemone::build_payload(&screen_req, &selected);
        let state = payload.get("state").and_then(Value::as_str).unwrap_or("");
        assert!(state.contains("Focused window: Resume Focus Steps"));
        assert!(state.contains("Purpose OS Header"));
        assert!(state.contains("Why don't we just fix the flaky test?"));

        assert!(!compose::might_dictate(&req("See the screen.")));
        assert!(!compose::might_dictate(&req("Uh are you done?")));
        assert!(!compose::might_dictate(&req("And tell me what prompt is suggested there without sending it.")));
        assert!(!compose::might_dictate(&req("Tell me what the message says")));
        assert!(!compose::might_dictate(&req("Hexpert tell me what the message says")));
        assert!(!compose::might_dictate(&req("Ask me what to write.")));
        assert!(!compose::might_dictate(&req("Would you ask me what to write?")));
        assert!(compose::might_dictate(&req("Tell me what is on screen and then send hi to Ana in Slack")));
        assert!(compose::might_dictate(&req("Tell Ana in Slack I am on my way")));
    }
}
