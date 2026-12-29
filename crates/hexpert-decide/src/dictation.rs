//! Voice dictation: starting it by voice, finishing it, and joining spoken phrases into one text.

use crate::rules::{self, normalize, not_a_command, resolve_app, strip_leading_fillers};
use crate::scratch::{self, Scope};
use crate::types::{Action, DecideRequest};

/// "Type this", "write what I'm going to say in T3 Code". Only while listening continuously, so the words can follow.
pub fn start(req: &DecideRequest, norm: &str) -> Option<Action> {
    const VERBS: &[&str] = &[
        "take a dictation", "take dictation", "start dictation", "start dictating", "let me dictate", "i ll dictate",
        "i will dictate", "i m going to dictate", "i m gonna dictate", "vou ditar", "write down", "dictate", "type",
        "write", "digita", "digite", "escreve", "escreva",
    ];
    const WHAT: &[&str] = &[
        "what i m going to say", "what i am going to say", "what i m gonna say", "what i gonna say", "what i m about to say",
        "what i will say", "what i ll say", "what i say", "the following", "o que eu vou falar", "o que eu falar",
        "o que eu disser", "this", "that", "it", "isso",
    ];
    const TAILS: &[&str] = &["wait for it", "and wait", "for me", "please", "por favor"];
    const HERE: &[&str] = &[
        "here", "in here", "in this app", "on this app", "in this window", "in the composer", "in the chat",
        "in the message box", "in the text box", "in the box", "in the field", "aqui", "nesse app", "neste app",
    ];
    let opener = |norm: &str| {
        if not_a_command(norm) {
            return None;
        }
        let spoken = strip_leading_fillers(norm);
        let mut rest = VERBS.iter().find_map(|verb| after_words(spoken, verb))?;
        for tail in TAILS {
            if let Some(head) = rest.strip_suffix(tail).filter(|head| head.is_empty() || head.ends_with(' ')) {
                rest = head.trim_end();
            }
        }
        if let Some(after) = WHAT.iter().find_map(|what| after_words(rest, what)) {
            rest = after;
        }
        if rest.is_empty() || HERE.contains(&rest) {
            return Some(None);
        }
        let place = ["in ", "on ", "into ", "no ", "na ", "em "].iter().find_map(|prefix| rest.strip_prefix(prefix))?;
        let app = resolve_app(place, &req.apps, false)?;
        Some(Some((app.id.clone(), app.name.clone())))
    };
    if !req.continuous_mode {
        return None;
    }
    if let Some(app) = opener(norm) {
        return Some(Action::Dictate { app, rest: None });
    }
    // Said in one breath, the words to type follow the opener: "Type this, my appointment is tomorrow."
    req.text.match_indices(['.', ':', ',']).find_map(|(cut, mark)| {
        let (head, rest) = (normalize(&req.text[..cut]), req.text[cut + 1..].strip_prefix(' ')?.trim());
        if mark == "," && !takes_words(&head, rest) {
            return None;
        }
        opener(&head).map(|app| Action::Dictate { app, rest: Some(rest.to_string()) })
    })
}

/// "Write this, then send it" and "Write it, but shorter" go on about the task, not the words to type.
fn takes_words(opener: &str, rest: &str) -> bool {
    let rest = normalize(rest);
    let next = rest.split(' ').next().unwrap_or_default();
    opener.contains(' ') && !opener.ends_with(" it") && !opener.ends_with(" that")
        && !matches!(next, "and" | "then" | "but" | "or" | "so" | "please" | "e" | "depois" | "mas" | "ou")
}

/// What to do with one phrase heard while dictating.
#[derive(Debug, PartialEq)]
pub struct Command {
    /// Text to insert, already joined to what came before.
    pub text: String,
    pub finish: bool,
    /// A command for Hexpert, to run once dictation ends.
    pub route: Option<String>,
    /// Dictated text to erase first. `text` then holds the words that follow as they were spoken.
    pub scratch: Option<Scope>,
}

/// With `keep_fillers`, an opening "um" stays in the text, for a style to keep or trim.
pub fn command(spoken: &str, previous: Option<&str>, keep_fillers: bool) -> Command {
    let heard = spoken.trim();
    let spoken = rules::strip_leading_filler(heard).trim_start_matches([',', ' ']);
    let filler = if keep_fillers { &heard[..heard.len() - spoken.len()] } else { "" };
    let join = |words: &str| join(&format!("{filler}{words}"), previous);
    let whole = normalize(spoken);
    if whole.is_empty() {
        return Command { text: String::new(), finish: false, route: None, scratch: None };
    }
    if rules::hexpert_command(&whole).is_some() {
        return Command { text: String::new(), finish: true, route: Some(spoken.into()), scratch: None };
    }
    if let Some(found) = scratch::find(spoken, true) {
        if found.scope == Scope::Last && !found.before.is_empty() {
            return command(found.rest, previous, keep_fillers);
        }
        return Command { text: found.rest.into(), finish: false, route: None, scratch: Some(found.scope) };
    }
    if ends(strip_leading_fillers(&whole)) || rules::is_stop_action_command(&whole) {
        return Command { text: String::new(), finish: true, route: None, scratch: None };
    }
    if let Some((head, order)) = rules::last_clause(spoken).filter(|(_, tail)| rules::hexpert_command(&normalize(tail)).is_some()) {
        return Command { text: join(head), finish: true, route: Some(order.into()), scratch: None };
    }
    let body = spoken.trim_end_matches(['.', '!', '?', ',', ' ']);
    if let Some(cut) = body.rfind(['.', '!', '?', ',', ';']) {
        if ends(strip_leading_fillers(&normalize(&body[cut + 1..]))) {
            let head = spoken[..=cut].trim_end_matches([',', ';']);
            return Command { text: join(head), finish: true, route: None, scratch: None };
        }
    }
    Command { text: join(spoken), finish: false, route: None, scratch: None }
}

fn ends(norm: &str) -> bool {
    matches!(
        norm,
        "done" | "i m done" | "im done" | "that s it" | "thats it" | "that is it" | "that s all" | "that is all" | "stop dictating" | "stop dictation"
            | "end dictation" | "end of dictation" | "finish dictation" | "stop typing" | "pronto" | "terminei" | "acabei"
            | "fim do ditado" | "para de digitar"
    )
}

/// Speech recognition starts each phrase as a sentence. Mid-sentence, a common word goes back to lowercase.
fn join(text: &str, previous: Option<&str>) -> String {
    let Some(previous) = previous.map(str::trim_end).filter(|p| !p.is_empty()) else { return text.to_string() };
    let mut joined = text.to_string();
    let first = text.split_whitespace().next().unwrap_or_default().trim_end_matches([',', '.', '!', '?']);
    if !previous.ends_with(['.', '!', '?', ':']) && CONNECTIVES.contains(&first.to_lowercase().as_str()) {
        joined.replace_range(..first.len(), &first.to_lowercase());
    }
    if joined.starts_with([',', '.', ';', ':', '!', '?']) {
        joined
    } else {
        format!(" {joined}")
    }
}

const CONNECTIVES: &[&str] = &[
    "a", "about", "after", "all", "also", "an", "and", "any", "are", "as", "at", "be", "because", "been", "before",
    "but", "by", "can", "could", "did", "do", "does", "for", "from", "had", "has", "have", "he", "her", "his", "how",
    "if", "in", "into", "is", "it", "its", "just", "like", "maybe", "more", "my", "not", "of", "on", "one", "or",
    "our", "she", "should", "so", "some", "than", "that", "the", "their", "them", "then", "there", "they", "this",
    "to", "too", "was", "we", "were", "what", "when", "where", "which", "while", "who", "will", "with", "would", "you",
    "your",
];

/// The rest of `text` after the whole words of `prefix`.
fn after_words<'a>(text: &'a str, prefix: &str) -> Option<&'a str> {
    let rest = text.strip_prefix(prefix)?;
    (rest.is_empty() || rest.starts_with(' ')).then(|| rest.trim_start())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::types::AppInfo;

    fn listening(text: &str) -> DecideRequest {
        DecideRequest {
            text: text.into(),
            continuous_mode: true,
            apps: vec![AppInfo {
                id: "com.t3tools.t3code".into(), name: "T3 Code (Nightly)".into(), running: true, background: false, aliases: vec![],
            }],
            ..Default::default()
        }
    }

    #[test]
    fn asking_to_type_without_the_words_starts_dictation() {
        for text in [
            "Now type this.", "No, type what I gonna say, wait for it.", "Type what I'm going to say", "Write this here",
            "Okay, take dictation", "Digita isso", "Let me dictate",
        ] {
            assert_eq!(rules::decide(&listening(text)), Some(Action::Dictate { app: None, rest: None }), "{text}");
        }
        assert_eq!(
            rules::decide(&listening("Write this in T3 Code")),
            Some(Action::Dictate { app: Some(("com.t3tools.t3code".into(), "T3 Code (Nightly)".into())), rest: None })
        );
        let answering = DecideRequest { awaiting_answer: true, ..listening("Type what I say") };
        assert_eq!(rules::decide(&answering), Some(Action::Dictate { app: None, rest: None }));

        for text in ["Type hello world", "Don't type this", "Write this in Figma", "How do I type this?", "Write something funny"] {
            assert!(!matches!(rules::decide(&listening(text)), Some(Action::Dictate { .. })), "{text}");
        }
        let spoken_on = |text: &str| match start(&listening(text), &normalize(text)) {
            Some(Action::Dictate { app, rest }) => (app.map(|app| app.1), rest),
            other => panic!("{text}: {other:?}"),
        };
        assert_eq!(
            spoken_on("Hexpert, type this. My appointment is tomorrow. At three."),
            (None, Some("My appointment is tomorrow. At three.".into()))
        );
        assert_eq!(spoken_on("Write this in T3 Code: fix the failing tests"), (Some("T3 Code (Nightly)".into()), Some("fix the failing tests".into())));
        assert_eq!(spoken_on("Expert, type this, my appointment is tomorrow at 3."), (None, Some("my appointment is tomorrow at 3.".into())));
        assert_eq!(
            spoken_on("Write this in T3 Code, fix the failing tests, stop listening."),
            (Some("T3 Code (Nightly)".into()), Some("fix the failing tests, stop listening.".into()))
        );
        for text in ["Write this, then send it to John", "Write a poem. Make it short", "Write it, but shorter"] {
            assert_eq!(start(&listening(text), &normalize(text)), None, "{text}");
        }
        let held = DecideRequest { continuous_mode: false, ..listening("Type this") };
        assert!(!matches!(rules::decide(&held), Some(Action::Dictate { .. })));
    }

    #[test]
    fn dictation_joins_phrases_and_ends_only_when_asked() {
        let insert = |text: &str, previous: Option<&str>| command(text, previous, false);
        assert_eq!(insert("Looks like that when the", None).text, "Looks like that when the");
        assert_eq!(insert("The ha when Hexpert enters", Some("Looks like that when the")).text, " the ha when Hexpert enters");
        assert_eq!(insert("Donald said so.", Some("I talked to")).text, " Donald said so.");
        assert_eq!(insert("The next one.", Some("First sentence.")).text, " The next one.");
        assert_eq!(insert("Uh, anything at all", None).text, "anything at all");
        assert_eq!(command("Um café, por favor. Done.", None, true).text, "Um café, por favor.");
        assert!(command("Um, done.", Some("Some text"), true).finish);
        assert_eq!(insert("We're done here.", None), Command { text: "We're done here.".into(), finish: false, route: None, scratch: None });

        assert_eq!(
            insert("I think it's faster and more reliable as well. Done.", Some("Use it instead.")),
            Command { text: " I think it's faster and more reliable as well.".into(), finish: true, route: None, scratch: None }
        );
        assert_eq!(insert("more reliable, that's it", Some("It is")).text, " more reliable");
        for text in ["Done.", "Okay, I'm done", "Stop dictating", "Stop.", "Cancel that", "Terminei", "That is it."] {
            assert_eq!(insert(text, Some("Some text")), Command { text: String::new(), finish: true, route: None, scratch: None }, "{text}");
        }
        for (text, scope, rest) in [
            ("Scratch that.", Scope::Last, ""),
            ("Scratch everything I just said and start over.", Scope::All, ""),
            ("Scratch that, use a switch.", Scope::Last, "use a switch."),
        ] {
            assert_eq!(insert(text, Some("a toggle")), Command { text: rest.into(), finish: false, route: None, scratch: Some(scope) }, "{text}");
        }
        assert_eq!(insert("I want a toggle, scratch that, I want a switch.", None).text, "I want a switch.");
        assert_eq!(insert("We need to scratch that itch.", None).scratch, None);
        for (text, words, order) in [
            ("I am writing. Stop listening.", "I am writing.", "Stop listening."),
            ("Please make a note. Hexpert, quit Hexpert", "Please make a note.", "Hexpert, quit Hexpert"),
            ("I am writing, stop listening.", "I am writing", "stop listening."),
        ] {
            let heard = insert(text, None);
            assert_eq!((heard.text.as_str(), heard.finish, heard.route.as_deref()), (words, true, Some(order)), "{text}");
        }
        for text in ["Stop listening.", "Quit Hexpert", "Close yourself"] {
            assert_eq!(insert(text, None), Command { text: String::new(), finish: true, route: Some(text.into()), scratch: None }, "{text}");
        }
    }
}
