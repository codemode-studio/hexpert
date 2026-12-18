use crate::json::{Value, obj, parse};
use crate::rules::normalize;
use crate::systemone::{Server, select_candidate_apps};
use crate::types::{Action, AppInfo, DecideRequest, LocalStep};

const SYSTEM: &str = "Parse one spoken command into JSON. Never execute it. intent: send if the user wants to send text to someone, post, or ask another AI; draft to type text without sending; other for navigation, reading, summarizing or searching. app: exact app name. target: recipient, thread or channel name only, excluding app. message: verbatim outgoing words only, without routing or introductory words. Copy the entire span in its original language, never translate or paraphrase. Use null when missing. For other, message must be null. A compound command that navigates and then dictates text is a message. Available apps: ";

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

/// Asks the extractor whether the request dictates text to send or draft, and turns it into a local plan.
pub fn extract(server: &Server, req: &DecideRequest) -> Option<Action> {
    let response = server.post("/v1/chat/completions", &request(req).encode()).ok()?;
    let content = parse(&response).ok()?;
    let content = content.get("choices")?.as_array()?.first()?.get("message")?.get("content")?.as_str()?.to_owned();
    plan(&parse(&content).ok()?, req)
}

fn request(req: &DecideRequest) -> Value {
    let mut selected = select_candidate_apps(req, 20);
    selected.sort_unstable();
    let names = selected.iter().map(|&i| req.apps[i].name.as_str()).collect::<Vec<_>>();
    let message = |role: &str, content: &str| obj([("role", Value::String(role.into())), ("content", Value::String(content.into()))]);
    let mut messages = vec![message("system", &format!("{SYSTEM}{}.", names.join(", ")))];
    for (user, answer) in EXAMPLES {
        messages.push(message("user", user));
        messages.push(message("assistant", answer));
    }
    messages.push(message("user", &req.text));
    let nullable = |description: &str| {
        obj([
            ("type", Value::Array(vec![Value::String("string".into()), Value::String("null".into())])),
            ("description", Value::String(description.into())),
        ])
    };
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
    let spoken = format!(" {} ", normalize(&req.text));
    let said = |s: &str| {
        let s = normalize(s);
        !s.is_empty() && spoken.contains(&format!(" {s} "))
    };
    let message = field("message").filter(|m| said(m))?;
    let target = match field("target") {
        Some(t) if said(t) => Some(t),
        Some(_) => return None,
        None => None,
    };
    let app = match field("app") {
        Some(name) => find_app(&req.apps, name)?,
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
    let wanted = normalize(name);
    if wanted.is_empty() {
        return None;
    }
    let exact = apps.iter().filter(|a| normalize(&a.name) == wanted).collect::<Vec<_>>();
    let matches = if exact.is_empty() {
        apps.iter().filter(|a| normalize(&a.name).starts_with(&format!("{wanted} "))).collect()
    } else {
        exact
    };
    match matches.as_slice() {
        [one] => Some(one),
        many => {
            let running = many.iter().filter(|a| a.running).collect::<Vec<_>>();
            (running.len() == 1).then(|| *running[0])
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn request(text: &str) -> DecideRequest {
        let app = |id: &str, name: &str| AppInfo { id: id.into(), name: name.into(), running: true, background: false };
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
