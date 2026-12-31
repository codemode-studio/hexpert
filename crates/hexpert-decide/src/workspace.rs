//! Workspace commands ("go to workspace 3", "next workspace", "vai para a área de trabalho dois"), which need no assistant.

use crate::json::Value;
use crate::rules::{clause_breaks, normalize, not_a_command, strip_courtesy, strip_leading_fillers};
use crate::types::{Action, DecideRequest};
use std::collections::BTreeMap;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Workspace {
    Number(u8),
    Next,
    Previous,
    /// The one that was showing before this one.
    Last,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Switch {
    pub to: Workspace,
    /// What to do once there: "go to workspace 3 and open Spotify".
    pub rest: Option<String>,
}

impl Switch {
    pub fn write_to(&self, map: &mut BTreeMap<String, Value>) {
        let command = match self.to {
            Workspace::Number(number) => {
                map.insert("number".into(), Value::Number(f64::from(number)));
                "number"
            }
            Workspace::Next => "next",
            Workspace::Previous => "previous",
            Workspace::Last => "last",
        };
        map.insert("action".into(), Value::String("workspace".into()));
        map.insert("command".into(), Value::String(command.into()));
        if let Some(rest) = &self.rest {
            map.insert("rest".into(), Value::String(rest.clone()));
        }
    }
}

const NOUNS: &[&str] = &[
    "virtual desktops", "virtual desktop", "work spaces", "work space", "areas de trabalho", "area de trabalho",
    "espacos de trabalho", "espaco de trabalho", "workspaces", "desktops", "desktop",
];
const BACK: &[&str] = &[
    "go back to", "switch back to", "take me back to", "bring me back to", "back to", "return to", "volta para", "volta pra", "voltar para",
    "voltar pra",
];
const CHANGE: &[&str] = &["switch", "change", "troca de", "trocar de", "muda de", "mudar de"];
const GO: &[&str] = &[
    "go to", "go", "switch to", "change to", "move to", "move me to", "take me to", "bring me to", "jump to", "head to", "show me", "show",
    "open", "focus on", "focus", "vai para", "vai pra", "va para", "va pra", "ir para", "ir pra", "muda para", "muda pra", "mudar para",
    "mudar pra", "troca para", "troca pra", "trocar para", "trocar pra", "passa para", "passa pra", "me leva para", "me leva pra", "abre",
    "abrir", "mostra",
];

pub fn command(req: &DecideRequest) -> Option<Action> {
    if !req.workspaces || req.awaiting_answer || not_a_command(&normalize(&req.text)) {
        return None;
    }
    if let Some(to) = parse(&req.text, true) {
        return Some(Action::Workspace(Switch { to, rest: None }));
    }
    let lower = req.text.to_lowercase();
    clause_breaks(&lower).into_iter().find_map(|(end, separator)| {
        let to = parse(&lower[..end], false)?;
        let rest = req.text.get(end + separator.len()..)?.trim();
        (!rest.is_empty()).then(|| Action::Workspace(Switch { to, rest: Some(rest.to_string()) }))
    })
}

/// `whole` is false for the start of a longer sentence, which has to say to go there: "workspace 3 is broken" doesn't.
fn parse(text: &str, whole: bool) -> Option<Workspace> {
    let norm = normalize(text);
    let mut spoken = strip_courtesy(strip_leading_fillers(&norm)).to_string();
    for noun in NOUNS {
        spoken = format!(" {spoken} ").replace(&format!(" {noun} "), " workspace ").trim().to_string();
    }
    let after = |verbs: &[&str]| verbs.iter().filter_map(|verb| spoken.strip_prefix(verb)?.strip_prefix(' ')).min_by_key(|rest| rest.len());
    let (back, change) = (after(BACK), after(CHANGE));
    let verb = [back, change, after(GO)].into_iter().flatten().min_by_key(|rest| rest.len());
    if verb.is_none() && !whole {
        return None;
    }
    let rest = verb.unwrap_or(&spoken);
    let mut words = rest.split(' ').collect::<Vec<_>>();
    // Speech recognition writes "go to workspace two" and "four" as the little words that sound the same.
    if spoken.strip_suffix(rest).is_some_and(|verb| verb.ends_with(" to ")) {
        if let [.., "workspace" | "number", last] = &mut words[..] {
            *last = match *last {
                "to" | "too" => "two",
                "for" => "four",
                other => other,
            };
        }
    }
    words.retain(|word| !matches!(*word, "the" | "my" | "a" | "o" | "to" | "on" | "para" | "pra" | "da" | "number" | "numero"));
    match words[..] {
        ["workspace"] => (whole && change.is_some() && rest.ends_with("workspace")).then_some(Workspace::Next),
        ["workspace", which] | [which, "workspace"] | ["one" | "um" | "uma", "workspace", which] => match which {
            "next" | "right" | "proximo" | "proxima" | "seguinte" | "direita" => Some(Workspace::Next),
            "previous" | "anterior" if back.is_some() => Some(Workspace::Last),
            "previous" | "left" | "anterior" | "esquerda" => Some(Workspace::Previous),
            "last" | "former" | "other" | "ultimo" | "ultima" | "outro" | "outra" => Some(Workspace::Last),
            _ => number(which).map(Workspace::Number),
        },
        _ => None,
    }
}

fn number(word: &str) -> Option<u8> {
    const NAMES: [&[&str]; 10] = [
        &["one", "first", "1st", "um", "uma", "primeiro", "primeira"],
        &["two", "second", "2nd", "dois", "duas", "segundo", "segunda"],
        &["three", "third", "3rd", "tres", "terceiro", "terceira"],
        &["four", "fourth", "4th", "quatro", "quarto", "quarta"],
        &["five", "fifth", "5th", "cinco", "quinto", "quinta"],
        &["six", "sixth", "6th", "seis", "sexto", "sexta"],
        &["seven", "seventh", "7th", "sete", "setimo", "setima"],
        &["eight", "eighth", "8th", "oito", "oitavo", "oitava"],
        &["nine", "ninth", "9th", "nove", "nono", "nona"],
        &["ten", "tenth", "10th", "dez", "decimo", "decima"],
    ];
    let named = (1u8..).zip(NAMES).find(|(_, names)| names.contains(&word)).map(|(number, _)| number);
    named.or_else(|| word.parse().ok()).filter(|number| (1..=99).contains(number))
}

#[cfg(test)]
mod tests {
    use super::Workspace::*;
    use super::*;
    use crate::types::AppInfo;

    fn said(text: &str) -> Option<Switch> {
        let app = AppInfo { id: "spotify.desktop".into(), name: "Spotify".into(), running: true, background: false, aliases: vec![] };
        let req = DecideRequest { text: text.into(), continuous_mode: true, workspaces: true, apps: vec![app], ..Default::default() };
        match crate::rules::decide(&req) {
            Some(Action::Workspace(switch)) => Some(switch),
            _ => None,
        }
    }

    #[test]
    fn hears_which_workspace_in_english_and_portuguese() {
        for (text, to) in [
            ("Go to workspace 3.", Number(3)), ("Hexpert, can you switch to workspace two, please?", Number(2)), ("Workspace 10", Number(10)),
            ("Okay, go back to to the workspace too.", Number(2)), ("Go to workspace to", Number(2)), ("Switch to workspace for.", Number(4)),
            ("Take me to my third workspace", Number(3)), ("Switch workspace to 4", Number(4)), ("Go back to workspace one", Number(1)),
            ("Move to the second virtual desktop", Number(2)), ("Switch to desktop number five", Number(5)), ("Open work space 6", Number(6)),
            ("Vai para o workspace 3", Number(3)), ("Muda para a área de trabalho dois.", Number(2)), ("Abre a terceira área de trabalho", Number(3)),
            ("Next workspace", Next), ("Go to the workspace on the right", Next), ("Go one workspace to the right", Next),
            ("Switch workspaces", Next), ("Próxima área de trabalho", Next), ("Troca de workspace", Next),
            ("Previous workspace, please", Previous), ("Go to the previous workspace", Previous), ("Workspace anterior", Previous),
            ("Go to the last workspace", Last), ("Go back to the previous workspace", Last), ("Volta para o último workspace", Last),
        ] {
            assert_eq!(said(text), Some(Switch { to, rest: None }), "{text}");
        }
    }

    #[test]
    fn keeps_what_to_do_once_there() {
        for (text, to, rest) in [
            ("Go to workspace 3 and open Spotify.", Number(3), "open Spotify."),
            ("Switch to the next workspace, then tell Ana I'm late", Next, "then tell Ana I'm late"),
            ("Vai para o workspace 2 e abre o Spotify", Number(2), "abre o Spotify"),
            ("Go to workspace too and open Spotify", Number(2), "open Spotify"),
        ] {
            assert_eq!(said(text), Some(Switch { to, rest: Some(rest.into()) }), "{text}");
        }
    }

    #[test]
    fn leaves_everything_else_alone() {
        for text in [
            "Move this window to workspace 3", "Send Spotify to workspace 2", "Open Spotify on workspace 3", "Don't go to workspace 3",
            "How do I switch workspaces?", "What's on workspace 3?", "Workspace 3 is broken", "Workspace 3, that's where I keep it",
            "We should switch to workspace 3", "Go to workspace", "Show the desktop", "Open the desktop folder", "Close workspace 3",
            "Create a new workspace", "Go to workspace settings", "Change workspace to dark theme", "Switch to the marketing workspace in Slack",
            "Open Spotify on workspace too", "Open the project workspace too", "Show the desktop too", "Open a new workspace for", "Switch workspace to",
            "Go to workspace 0", "Go to workspace 500", "Open Spotify", "Next song",
        ] {
            assert_eq!(said(text), None, "{text}");
        }
        let elsewhere = DecideRequest { text: "Go to workspace 3".into(), ..Default::default() };
        assert_eq!(command(&elsewhere), None);
    }
}
