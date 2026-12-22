use crate::json::{Value, obj, parse};
use crate::rules::normalize;
use crate::systemone::{Server, select_candidate_apps};
use crate::types::{Action, AppInfo, DecideRequest, LocalStep};

const SYSTEM: &str = "Parse one spoken command into JSON. Never execute it. intent: send if the user wants to send text to someone, post, or ask another AI; draft to type text without sending; other for navigation, reading, summarizing or searching. app: exact app name. target: recipient, thread or channel name only, excluding app. message: verbatim outgoing words only, without routing or introductory words. Copy the entire span in its original language, never translate or paraphrase. Use null when missing. For other, message must be null. A compound command that navigates and then dictates text is a message.";

const EXAMPLES: &[(&str, &str)] = &[
    ("Show the conversation with Dan in Signal", r#"{"intent":"other","app":"Signal","target":"Dan","message":null}"#),
    ("Manda boa noite pro Luís no Telegram", r#"{"intent":"send","app":"Telegram","target":"Luís","message":"boa noite"}"#),
    ("Resume este chat en Teams", r#"{"intent":"other","app":"Teams","target":null,"message":null}"#),
    ("Ask the bot in the Ocean thread of Code to check the fix", r#"{"intent":"send","app":"Code","target":"Ocean","message":"check the fix"}"#),
    ("No Signal escreva até logo sem mandar", r#"{"intent":"draft","app":"Signal","target":null,"message":"até logo"}"#),
    ("Find cheap flights on Kayak", r#"{"intent":"other","app":"Kayak","target":null,"message":null}"#),
    ("Dile a Eva por Slack que voy en camino", r#"{"intent":"send","app":"Slack","target":"Eva","message":"voy en camino"}"#),
    ("Pergunta ao Gemini qual é a capital da Itália", r#"{"intent":"send","app":"Gemini","target":null,"message":"qual é a capital da Itália"}"#),
    ("Post we shipped it in the news channel on Slack", r#"{"intent":"send","app":"Slack","target":"news","message":"we shipped it"}"#),
    ("Draft a note to Raj in Signal saying I will call you later", r#"{"intent":"draft","app":"Signal","target":"Raj","message":"I will call you later"}"#),
    ("Open Code on the Bluebird thread and ask it to update the docs", r#"{"intent":"send","app":"Code","target":"Bluebird","message":"update the docs"}"#),
    ("Envía feliz cumpleaños a Marta por Signal", r#"{"intent":"send","app":"Signal","target":"Marta","message":"feliz cumpleaños"}"#),
];

/// Fast pre-filter so the local extractor LLM doesn't burn GPU time on non-compose turns.
pub fn might_dictate(req: &DecideRequest) -> bool {
    if !req.computer_use_allowed {
        return false;
    }
    let norm = normalize(&req.text);
    if crate::rules::blocks_compose_prefilter(&norm) {
        return false;
    }
    let words: Vec<&str> = norm.split_whitespace().collect();
    if words.len() < 3 && !req.text.contains(['"', '“', '”']) {
        return false;
    }
    const CUES: &[&str] = &[
        "send", "tell", "ask", "write", "type", "draft", "post", "reply", "message", "text", "say", "saying",
        "comment", "note", "ping", "dm", "dictate", "manda", "mandar", "envia", "enviar", "escreve", "escreva",
        "escrever", "digita", "digitar", "pergunta", "perguntar", "responde", "responder", "fala", "diz", "dizendo",
        "dile", "escribe", "diciendo",
    ];
    if req.text.contains(['"', '“', '”']) {
        return true;
    }
    const INFO_PREFIXES: &[&str] = &[
        "tell me ", "tell us ", "ask me ", "ask us ", "show me ", "read me ",
        "me diz ", "me fala ", "dime ",
    ];
    for segment in req.text.split(['.', '!', '?', ';', ',']) {
        for sub in split_compose_clauses(&normalize(segment)) {
            let mut clause = sub.trim();
            loop {
                let polite = crate::rules::strip_leading_polite(clause);
                let next = polite
                    .strip_prefix("and ")
                    .or_else(|| polite.strip_prefix("then "))
                    .or_else(|| polite.strip_prefix("e "))
                    .or_else(|| polite.strip_prefix("depois "))
                    .map(str::trim_start)
                    .unwrap_or(polite);
                if next.len() < clause.len() && !next.is_empty() {
                    clause = next;
                } else {
                    break;
                }
            }
            if clause.is_empty() || INFO_PREFIXES.iter().any(|p| clause.starts_with(p)) {
                continue;
            }
            if clause.split_whitespace().any(|w| CUES.contains(&w)) {
                return true;
            }
        }
    }
    false
}

fn split_compose_clauses(norm: &str) -> Vec<&str> {
    let mut parts = vec![norm];
    for sep in [" and then ", " then ", " and ", " e depois ", " depois "] {
        parts = parts.into_iter().flat_map(|p| p.split(sep)).collect();
    }
    parts
}

/// Asks the extractor whether the request dictates text to send or draft, and turns it into a local plan.
pub fn extract(server: &Server, req: &DecideRequest) -> Option<Action> {
    // The extractor answers in at most 128 tokens, so it can't repeat a long message word for word.
    if req.text.split_whitespace().count() > 90 || !might_dictate(req) {
        return None;
    }
    plan(&complete(server, &request(req))?, req)
}

/// Sends a chat request and returns the JSON object the extractor answered with.
pub(crate) fn complete(server: &Server, body: &Value) -> Option<Value> {
    let response = parse(&server.post("/v1/chat/completions", &body.encode()).ok()?).ok()?;
    let content = response.get("choices")?.as_array()?.first()?.get("message")?.get("content")?.as_str()?.to_owned();
    parse(&content).ok()
}

/// A few-shot chat request whose answer must match `schema`.
pub(crate) fn chat_request(system: &str, examples: &[(&str, &str)], user: String, schema: Value) -> Value {
    let message = |role: &str, content: &str| obj([("role", Value::String(role.into())), ("content", Value::String(content.into()))]);
    let mut messages = vec![message("system", system)];
    for (question, answer) in examples {
        messages.push(message("user", question));
        messages.push(message("assistant", answer));
    }
    messages.push(message("user", &user));
    obj([
        ("messages", Value::Array(messages)),
        ("temperature", Value::Number(0.0)),
        ("seed", Value::Number(42.0)),
        ("max_tokens", Value::Number(128.0)),
        ("cache_prompt", Value::Bool(true)),
        (
            "response_format",
            obj([
                ("type", Value::String("json_schema".into())),
                (
                    "json_schema",
                    obj([("name", Value::String("command".into())), ("strict", Value::Bool(true)), ("schema", schema)]),
                ),
            ]),
        ),
    ])
}

pub(crate) fn nullable(description: &str) -> Value {
    obj([
        ("type", Value::Array(vec![Value::String("string".into()), Value::String("null".into())])),
        ("description", Value::String(description.into())),
    ])
}

fn request(req: &DecideRequest) -> Value {
    let mut selected = select_candidate_apps(req, 20);
    selected.sort_unstable();
    let names = selected.iter().map(|&i| req.apps[i].name.as_str()).collect::<Vec<_>>();
    let schema = obj([
        ("type", Value::String("object".into())),
        (
            "properties",
            obj([
                (
                    "intent",
                    obj([
                        ("type", Value::String("string".into())),
                        ("enum", Value::Array(["other", "send", "draft"].map(|s| Value::String(s.into())).into())),
                    ]),
                ),
                ("app", nullable("Application name as spoken, or null.")),
                ("target", nullable("Name of the destination person, thread or channel only. Null if none. Never the app.")),
                (
                    "message",
                    nullable("Exact words to type or send, in the original language. Exclude routing instructions, recipient, introductory words and app. Null if no outgoing text was dictated."),
                ),
            ]),
        ),
        ("required", Value::Array(["intent", "app", "target", "message"].map(|s| Value::String(s.into())).into())),
        ("additionalProperties", Value::Bool(false)),
    ]);
    chat_request(SYSTEM, EXAMPLES, format!("Apps: {}\n{}", names.join(", "), req.text), schema)
}

/// Accepts only text the user actually said, sent to an app and recipient they named, or the focused app.
pub fn plan(answer: &Value, req: &DecideRequest) -> Option<Action> {
    if !req.computer_use_allowed {
        return None;
    }
    let field = |key: &str| answer.get(key).and_then(Value::as_str).map(str::trim).filter(|s| !s.is_empty() && *s != "null");
    let submit = match field("intent")? {
        "send" => true,
        "draft" => false,
        _ => return None,
    };
    let message = field("message")?;
    let (prefix, suffix) = req.text.rsplit_once(message)?;
    if (prefix.ends_with(char::is_alphanumeric) && message.starts_with(char::is_alphanumeric))
        || (message.ends_with(char::is_alphanumeric) && suffix.starts_with(char::is_alphanumeric))
    {
        return None;
    }
    let instruction = format!("{prefix} {suffix}");
    let normalized = normalize(&instruction);
    if crate::rules::not_a_command(&normalized) {
        return None;
    }
    let spoken = format!(" {normalized} ");
    let said = |s: &str| {
        let s = normalize(s);
        !s.is_empty() && spoken.contains(&format!(" {s} "))
    };
    let target = match field("target") {
        Some(t) if said(t) => Some(t),
        Some(_) => return None,
        None => None,
    };
    let app = match field("app") {
        Some(name) => {
            let named = find_app(&req.apps, name)?;
            if !said(name) && !matches!(
                crate::rules::mentioned_app(&instruction, &req.apps),
                crate::rules::AppMention::Named(app) if app.id == named.id
            ) {
                return None;
            }
            named
        }
        None => find_app(&req.apps, req.focused_app.as_deref()?)?,
    };
    let mut steps = vec![LocalStep::OpenApp { app_id: app.id.clone(), app_name: app.name.clone() }];
    if let Some(target) = target {
        steps.push(LocalStep::ClickControl { target: target.into() });
    }
    steps.push(LocalStep::TypeText { target: None, text: message.into(), submit });
    Some(Action::Plan { local_task: steps, cloud_task: None })
}

fn find_app<'a>(apps: &'a [AppInfo], name: &str) -> Option<&'a AppInfo> {
    crate::rules::resolve_app(name, apps, false)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn request(text: &str) -> DecideRequest {
        let app = |id: &str, name: &str| AppInfo { id: id.into(), name: name.into(), running: true, background: false, aliases: vec![] };
        DecideRequest {
            text: text.into(),
            computer_use_allowed: true,
            focused_app: Some("Slack".into()),
            apps: vec![app("t3.code", "T3 Code (Alpha)"), app("com.tinyspeck.slackmacgap", "Slack")],
            ..Default::default()
        }
    }

    fn answer(intent: &str, app: Option<&str>, target: Option<&str>, message: Option<&str>) -> Value {
        let text = |s: Option<&str>| s.map_or(Value::Null, |s| Value::String(s.into()));
        obj([
            ("intent", Value::String(intent.into())),
            ("app", text(app)),
            ("target", text(target)),
            ("message", text(message)),
        ])
    }

    #[test]
    fn dictated_messages_become_local_plans() {
        let plan = super::plan(
            &answer("send", Some("T3 Code"), Some("Hexpert"), Some("add a changelog entry")),
            &request("Open T3 Code on the Hexpert thread and ask it to add a changelog entry, then send it"),
        );
        assert_eq!(
            plan,
            Some(Action::Plan {
                local_task: vec![
                    LocalStep::OpenApp { app_id: "t3.code".into(), app_name: "T3 Code (Alpha)".into() },
                    LocalStep::ClickControl { target: "Hexpert".into() },
                    LocalStep::TypeText { target: None, text: "add a changelog entry".into(), submit: true },
                ],
                cloud_task: None,
            })
        );
        let draft = super::plan(&answer("draft", None, None, Some("até já")), &request("Escreve até já sem mandar"));
        assert!(matches!(
            draft,
            Some(Action::Plan { ref local_task, .. })
                if local_task[0] == LocalStep::OpenApp { app_id: "com.tinyspeck.slackmacgap".into(), app_name: "Slack".into() }
                    && local_task[1] == LocalStep::TypeText { target: None, text: "até já".into(), submit: false }
        ));
    }

    #[test]
    fn outgoing_words_cannot_supply_their_own_destination_or_change_punctuation() {
        let draft = answer("draft", Some("Slack"), Some("Ana"), Some("Thanks"));
        for text in ["Show me how to draft Thanks to Ana in Slack", "Don't type Thanks to Ana in Slack"] {
            assert_eq!(super::plan(&draft, &request(text)), None, "{text}");
        }
        let draft = answer("draft", Some("Slack"), Some("Ana"), Some("I don't need a ride"));
        let negation_body = request("In Slack draft to Ana: I don't need a ride");
        assert!(super::might_dictate(&negation_body));
        assert!(super::plan(&draft, &negation_body).is_some());
        assert!(!super::might_dictate(&request("Show me how to draft Thanks to Ana in Slack")));
        assert!(!super::might_dictate(&request("Don't open Slack")));
        let req = request("In Slack tell the team: Ana, please check the T3 Code budget of $15.00");
        let words = "Ana, please check the T3 Code budget of $15.00";
        for answer in [
            answer("send", Some("Slack"), Some("Ana"), Some(words)),
            answer("send", Some("T3 Code"), Some("team"), Some(words)),
            answer("send", Some("Slack"), Some("team"), Some("Ana, please check the T3 Code budget of $15,00")),
            answer("send", Some("Slack"), Some("team"), Some("15.0")),
        ] {
            assert_eq!(super::plan(&answer, &req), None, "{}", answer.encode());
        }
    }

    #[test]
    fn rejects_words_the_user_never_said() {
        let text = "Tell Ana in Slack that I'm running late";
        for wrong in [
            answer("send", Some("Slack"), Some("Ana"), Some("estou atrasado")),
            answer("send", Some("Slack"), Some("Bruno"), Some("I'm running late")),
            answer("send", Some("Signal"), Some("Ana"), Some("I'm running late")),
            answer("other", Some("Slack"), Some("Ana"), Some("I'm running late")),
        ] {
            assert_eq!(super::plan(&wrong, &request(text)), None, "{}", wrong.encode());
        }
    }
}
