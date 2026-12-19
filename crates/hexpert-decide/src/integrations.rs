use crate::rules::normalize;
use crate::types::{Action, DecideRequest};

fn command(raw: &str) -> &str {
    let mut rest = raw.trim();
    for prefixes in [
        &["hey hexpert, ", "hey hexpert ", "hexpert, ", "hexpert "][..],
        &["could you please ", "can you ", "could you ", "please, ", "please ", "por favor, ", "por favor ", "pode "],
    ] {
        if let Some(tail) = after(rest, prefixes) {
            rest = tail;
        }
    }
    rest
}

fn after<'a>(text: &'a str, prefixes: &[&str]) -> Option<&'a str> {
    prefixes
        .iter()
        .find_map(|prefix| text.get(..prefix.len())?.eq_ignore_ascii_case(prefix).then(|| text[prefix.len()..].trim()))
}

fn single_target(raw: &str) -> Option<&str> {
    let target = raw.trim_end_matches(['.', '!', '?']).trim().trim_matches(['“', '”', '"']).trim();
    if target.is_empty()
        || target.starts_with('-')
        || target.contains([';', '\n'])
        || normalize(target).split_whitespace().any(|word| matches!(word, "and" | "then" | "or" | "e" | "depois" | "ou"))
    {
        return None;
    }
    Some(target)
}

fn action(req: &DecideRequest, integration: &str, tool: &'static str, target: &str, text: &str) -> Action {
    if !req.mac_integrations.iter().any(|name| name == integration) {
        return Action::Delegate;
    }
    Action::Integration { tool, target: target.into(), text: text.into() }
}

pub fn direct(req: &DecideRequest) -> Option<Action> {
    let raw = command(&req.text);
    let norm = normalize(raw);
    if matches!(norm.as_str(), "list my shortcuts" | "list shortcuts" | "listar atalhos" | "liste meus atalhos") {
        return Some(action(req, "shortcuts", "list_shortcuts", "", ""));
    }
    for (integration, tool, prefixes) in [
        (
            "contacts",
            "find_contact",
            &["find contact ", "find the contact ", "look up contact ", "buscar contato ", "busque o contato "][..],
        ),
        (
            "spotlight",
            "find_files",
            &[
                "find files named ",
                "find a file named ",
                "find the file named ",
                "find file named ",
                "find a file called ",
                "find the file called ",
                "find the file ",
                "find file ",
                "buscar arquivo ",
                "busque o arquivo ",
            ],
        ),
        (
            "shortcuts",
            "run_shortcut",
            &["run shortcut ", "run the shortcut ", "run my shortcut ", "executar atalho ", "execute o atalho "],
        ),
    ] {
        if let Some(tail) = after(raw, prefixes) {
            return Some(match single_target(tail) {
                Some(target) => action(req, integration, tool, target, ""),
                None => Action::Delegate,
            });
        }
    }
    if let Some(tail) = after(raw, &["run my ", "run the ", "run "]) {
        let tail = tail.trim_end_matches(['.', '!', '?']);
        if tail.to_ascii_lowercase().ends_with(" shortcut") {
            return Some(action(req, "shortcuts", "run_shortcut", single_target(&tail[..tail.len() - 9])?, ""));
        }
    }

    let raw = after(raw, &["open messages and ", "open messages, "]).unwrap_or(raw);
    let (tool, tail) = if let Some(tail) = after(
        raw,
        &[
            "draft a message to ",
            "draft message to ",
            "draft a text message to ",
            "write a draft message to ",
            "rascunho de mensagem para ",
            "escreva um rascunho de mensagem para ",
        ],
    ) {
        ("draft_message", tail)
    } else if let Some(tail) = after(
        raw,
        &[
            "send a message to ",
            "send message to ",
            "send an imessage to ",
            "envia uma mensagem para ",
            "manda uma mensagem para ",
            "enviar mensagem para ",
        ],
    ) {
        ("send_message", tail)
    } else {
        return None;
    };

    let lower = tail.to_ascii_lowercase();
    let Some((index, separator)) = [" saying ", " saying:", " saying,", " dizendo ", " dizendo:", " dizendo,", ":"]
        .iter()
        .filter_map(|sep| lower.find(sep).map(|i| (i, sep)))
        .min_by_key(|(i, _)| *i)
    else {
        return Some(Action::Delegate);
    };
    let Some(target) = single_target(tail[..index].trim_end_matches(',')) else {
        return Some(Action::Delegate);
    };
    let body = tail[index + separator.len()..].trim();
    let quoted = body.strip_suffix('.').unwrap_or(body);
    let literal = quoted
        .strip_prefix('“')
        .and_then(|s| s.strip_suffix('”'))
        .or_else(|| quoted.strip_prefix('"').and_then(|s| s.strip_suffix('"')));
    if literal.is_none() && crate::rules::is_compound_or_compose_request(&normalize(body)) {
        return Some(Action::Delegate);
    }
    let body = literal.unwrap_or_else(|| crate::rules::drop_connective(body));
    if body.trim().is_empty()
        || body.len() > 2000
        || target.split_whitespace().count() > 6
        || normalize(target)
            .split_whitespace()
            .any(|word| matches!(word, "in" | "on" | "via" | "using" | "no" | "na" | "about" | "asking"))
    {
        return Some(Action::Delegate);
    }
    Some(action(req, "messages", tool, target, body))
}

pub fn lookup_candidate(req: &DecideRequest) -> Option<Action> {
    let tail = after(command(&req.text), &["look for ", "look up ", "search for ", "check for ", "procure "])?
        .trim_end_matches(['?', '.', '!']);
    let lower = tail.to_ascii_lowercase();
    for (integration, tool, suffix) in [
        ("contacts", "find_contact", " in my contacts"),
        ("contacts", "find_contact", " in contacts"),
        ("spotlight", "find_files", " in my files"),
        ("contacts", "find_contact", " nos meus contatos"),
        ("spotlight", "find_files", " nos meus arquivos"),
    ] {
        if lower.ends_with(suffix) {
            let target = single_target(&tail[..tail.len() - suffix.len()])?;
            return Some(action(req, integration, tool, target, ""));
        }
    }
    None
}
