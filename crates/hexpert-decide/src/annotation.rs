use crate::rules::{normalize, resolve_app, strip_leading_polite};
use crate::types::{Action, DecideRequest};

const COURTESY: &[&str] = &["please", "now", "thanks", "hexpert", "favor", "por", "agora", "me", "for"];
/// Words that don't change what is asked.
const FILLER: &[&str] = &[
    "okay", "ok", "alright", "a", "an", "the", "my", "new", "this", "that", "of", "on", "let", "s", "lets", "de", "uma", "um", "o", "da",
    "na", "minha", "nova", "essa", "esta",
];
/// Apps whose main text box talks to an agent. In an editor or a chat with people, the assistant looks first.
const AGENTS: &[&str] = &["t3", "claude", "opencode", "codex", "chatgpt", "conductor"];
const NAMES: &[&str] = &["annotation", "annotations", "notation", "notations", "anotacao", "anotacoes"];

/// Starting an annotation, or handing the last one to an app, when that is all they asked for.
pub(crate) fn command(req: &DecideRequest, norm: &str) -> Option<Action> {
    if req.annotating {
        return Some(if stops(norm) { Action::StopAnnotation } else { Action::Ignore });
    }
    if !req.annotations {
        return None;
    }
    if starts(norm) {
        return Some(Action::StartAnnotation);
    }
    send(req, norm)
}

/// The words that carry the command, so "please start a new annotation now" is "start annotation".
fn core(norm: &str) -> Vec<&str> {
    let mut words: Vec<&str> = strip_leading_polite(norm).split_whitespace().collect();
    while words.last().is_some_and(|word| COURTESY.contains(word)) {
        words.pop();
    }
    words.retain(|word| !FILLER.contains(word));
    words
}

fn starts(norm: &str) -> bool {
    match core(norm).as_slice() {
        [verb, name] if NAMES.contains(name) => matches!(
            *verb,
            "start" | "begin" | "make" | "create" | "record" | "take" | "do" | "comeca" | "comece" | "comecar" | "inicia" | "inicie"
                | "iniciar" | "faz" | "faca" | "fazer" | "grava" | "gravar" | "cria" | "criar"
        ),
        [verb, name, "screen"] if NAMES.contains(name) => matches!(*verb, "start" | "begin" | "make" | "create" | "record" | "take"),
        [verb, "screen", name] if NAMES.contains(name) => matches!(*verb, "start" | "begin" | "make" | "create" | "record" | "take"),
        ["start" | "begin", "annotating"] | ["start" | "begin", "annotating", "screen"] | ["annotate", "screen"] => true,
        ["comeca" | "comecar" | "comece", "anotar"] | ["anota" | "anotar" | "anote", "tela"] => true,
        _ => false,
    }
}

fn stops(norm: &str) -> bool {
    match core(norm).as_slice() {
        [verb, what] => {
            matches!(*verb, "stop" | "end" | "finish" | "para" | "pare" | "parar" | "encerra" | "encerrar" | "termina" | "terminar")
                && (NAMES.contains(what) || matches!(*what, "annotating" | "recording" | "anotar" | "gravar" | "gravacao"))
        }
        _ => false,
    }
}

fn send(req: &DecideRequest, norm: &str) -> Option<Action> {
    let mut words = strip_leading_polite(norm).split_whitespace().peekable();
    let submit = match words.next()? {
        "send" | "give" | "share" | "forward" | "pass" | "submit" | "manda" | "mande" | "envia" | "envie" | "passa" => true,
        "paste" | "put" | "drop" | "cola" | "cole" | "coloca" | "coloque" => false,
        _ => return None,
    };
    let mut named = false;
    let mut object = 0;
    while let Some(word) = words.next_if(|word| {
        NAMES.contains(word)
            || matches!(*word, "it" | "this" | "that" | "them" | "these" | "the" | "my" | "last" | "latest" | "notes" | "isso" | "isto" | "essa"
                | "esta" | "a" | "minha" | "ultima" | "notas")
    }) {
        named |= NAMES.contains(&word);
        object += 1;
    }
    if object == 0 || !(named || req.annotation_ready) {
        return None;
    }
    words.next_if(|word| matches!(*word, "over" | "straight" | "directly" | "direto"));
    if !matches!(words.next()?, "to" | "in" | "into" | "on" | "inside" | "pro" | "pra" | "para" | "no" | "na" | "ao" | "em") {
        return None;
    }
    let mut place: Vec<&str> = words.collect();
    while place.last().is_some_and(|word| COURTESY.contains(word)) {
        place.pop();
    }
    if place.first().is_some_and(|word| matches!(*word, "the" | "my" | "o" | "a")) {
        place.remove(0);
    }
    if place.len() > 1 && place.last().is_some_and(|word| matches!(*word, "desktop" | "app")) {
        place.pop();
    }
    if !req.terminals && place.iter().any(|word| matches!(*word, "terminal" | "terminals" | "cli" | "tui" | "shell")) {
        return Some(Action::CopyAnnotation);
    }
    // Another way to reach it, such as a thread or a command-line tool, takes looking at the screen.
    let spoken = place.concat();
    let app = resolve_app(&place.join(" "), &req.apps, false).filter(|app| {
        let name = normalize(&app.name).replace(' ', "");
        name.contains(&spoken) && AGENTS.iter().any(|agent| name.starts_with(agent))
    });
    Some(app.map_or(Action::Delegate, |app| Action::SendAnnotation {
        app_id: app.id.clone(),
        app_name: app.name.clone(),
        submit,
    }))
}
