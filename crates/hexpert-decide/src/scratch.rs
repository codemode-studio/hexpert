//! Taking words back: "scratch that", "scratch everything I just said and start over".

use crate::rules::{normalize, strip_leading_fillers};

/// How much of what was said the speaker takes back.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Scope {
    Last,
    All,
}

#[derive(Debug, PartialEq)]
pub struct Scratch<'a> {
    pub before: &'a str,
    pub scope: Scope,
    /// The speaker named their own words, so it can't be about anything else.
    pub explicit: bool,
    pub rest: &'a str,
}

const BREAKS: [char; 6] = ['.', '!', '?', ',', ';', '…'];
const SCRATCH: &[&str] = &["scratch", "strike", "risca"];
const ERASE: &[&str] = &["erase", "delete", "apaga", "apague", "descarta", "descarte"];
const FORGET: &[&str] = &["forget", "ignore", "disregard", "esquece", "esqueca", "ignora"];
const LAST: &[&str] = &[
    "that", "this", "it", "that part", "the last part", "that last part", "the last sentence", "that last sentence", "isso",
    "essa parte", "a ultima parte", "a ultima frase",
];
const ALL: &[&str] = &["everything", "all that", "all of that", "all of it", "the whole thing", "tudo", "tudo isso"];
/// "Every I just said" is what the speech model writes for "everything I just said".
const SAID: &[&str] = &[
    "everything i just said", "every i just said", "everything that i just said", "all i just said", "what i just said",
    "everything i said", "everything i ve said", "all i said", "what i said", "everything i told you", "what i told you",
    "tudo que eu acabei de falar", "tudo o que eu acabei de falar", "tudo que eu acabei de dizer", "tudo o que eu acabei de dizer",
    "o que eu acabei de falar", "o que eu acabei de dizer", "tudo que eu falei", "tudo o que eu falei", "tudo que eu disse",
    "tudo o que eu disse", "o que eu falei", "o que eu disse",
];
const START_OVER: &[&str] = &[
    "start over", "start again", "start from scratch", "start from the top", "let s start over", "lets start over", "let me start over",
    "i ll start over", "i want to start over", "please", "comeca de novo", "comece de novo", "vamos comecar de novo", "por favor",
];

/// Finds the last time the speaker took their words back. While dictating, the words may be meant literally or name what
/// to erase; otherwise "delete that" is a task for an app.
pub fn find(text: &str, dictating: bool) -> Option<Scratch<'_>> {
    let mut start = 0;
    let mut found = None;
    for part in text.split_inclusive(BREAKS) {
        let end = start + part.len();
        if let Some((scope, explicit)) = phrase(&normalize(part), dictating) {
            found = Some(Scratch { before: text[..start].trim(), scope, explicit, rest: skip_start_over(&text[end..]) });
        }
        start = end;
    }
    found
}

fn phrase(norm: &str, dictating: bool) -> Option<(Scope, bool)> {
    let spoken = strip_leading_fillers(norm);
    let spoken = ["wait ", "actually ", "hexpert "].iter().find_map(|word| spoken.strip_prefix(word)).unwrap_or(spoken);
    let (verb, object) = spoken.split_once(' ')?;
    let object = without_start_over(object);
    let scratch = SCRATCH.contains(&verb);
    let erase = scratch || (dictating && ERASE.contains(&verb));
    if SAID.contains(&object) {
        let just_said = object.contains("just") || object.contains("acabei");
        let taken_back = scratch || ERASE.contains(&verb) || (FORGET.contains(&verb) && (just_said || !dictating));
        return taken_back.then_some((Scope::All, true));
    }
    if erase && ALL.contains(&object) {
        return Some((Scope::All, false));
    }
    (erase && LAST.contains(&object)).then_some((Scope::Last, false))
}

fn without_start_over(mut object: &str) -> &str {
    while let Some(head) = START_OVER.iter().find_map(|tail| object.strip_suffix(tail)?.strip_suffix(' ')) {
        object = head.strip_suffix(" and").or_else(|| head.strip_suffix(" e")).unwrap_or(head);
    }
    object
}

fn skip_start_over(mut rest: &str) -> &str {
    loop {
        rest = rest.trim_start_matches(|c: char| c.is_whitespace() || BREAKS.contains(&c));
        let end = rest.find(BREAKS).unwrap_or(rest.len());
        let clause = normalize(&rest[..end]);
        let clause = strip_leading_fillers(&clause);
        if clause.is_empty() || !START_OVER.contains(&clause) {
            return rest.trim();
        }
        rest = &rest[end..];
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn words_are_taken_back_only_when_the_speaker_says_so() {
        for text in [
            "Scratch everything I just said and start over.", "Scratch every I just said, and start over.",
            "No, wait, forget everything I just said.", "Forget what I said", "Esquece tudo que eu falei.",
            "Apaga tudo o que eu disse e começa de novo",
        ] {
            let found = find(text, false).unwrap_or_else(|| panic!("{text}"));
            assert_eq!((found.scope, found.explicit, found.rest), (Scope::All, true, ""), "{text}");
        }
        assert_eq!(find("Um, scratch that.", false).map(|s| (s.scope, s.rest)), Some((Scope::Last, "")));
        assert_eq!(find("Scratch that, make it blue instead.", false).map(|s| s.rest), Some("make it blue instead."));

        for text in [
            "Delete that.", "Erase everything", "Scratch that itch", "Build it from scratch", "Start over", "Ignore that warning",
            "What did I just say?", "Scratch disks are full",
        ] {
            assert_eq!(find(text, false), None, "{text}");
        }

        assert_eq!(find("Delete that.", true).map(|s| s.scope), Some(Scope::Last));
        assert_eq!(find("Ignore what I said.", true), None);
        let mid = find("I want a toggle, scratch that, I want a switch.", true).unwrap();
        assert_eq!((mid.before, mid.scope, mid.rest), ("I want a toggle,", Scope::Last, "I want a switch."));
    }
}
