//! On a call the microphone also hears people talking to each other, and their questions sound just like requests.
//! Only speech that calls Hexpert by name counts then, from the sentence that names it on.

use crate::rules;
use crate::types::{Action, DecideRequest};

/// The part of a phrase heard on a call that is for Hexpert, and whether the speaker isn't done, so the next phrase
/// belongs to it (`continues`). `None` when people are talking to each other.
pub fn addressed(text: &str, continues: bool) -> Option<(String, bool)> {
    let sentences: Vec<&str> =
        text.split_inclusive(['.', '?', '!']).map(str::trim).filter(|sentence| !sentence.is_empty()).collect();
    let first = if continues { Some(0) } else { sentences.iter().position(|sentence| calls_hexpert(sentence)) };
    let Some(first) = first else {
        return only_stops(text).then(|| (text.to_string(), false));
    };
    let speech = sentences[first..].join(" ");
    let open = !rules::ends_sentence(&speech) || only_calls_hexpert(&speech);
    Some((speech, open))
}

/// Anyone may make Hexpert stop.
fn only_stops(text: &str) -> bool {
    let req = DecideRequest { text: text.into(), continuous_mode: true, assistant_busy: true, ..Default::default() };
    matches!(rules::decide(&req), Some(Action::StopListening | Action::StopAction))
}

/// Speech recognition often writes the name as "expert", so that word counts only where a name would be.
fn calls_hexpert(sentence: &str) -> bool {
    let norm = rules::normalize(sentence);
    norm.split(' ').any(|word| word == "hexpert")
        || norm.split(' ').find(|word| !is_greeting(word)) == Some("expert")
        || sentence.trim_end_matches(['.', '?', '!']).to_lowercase().ends_with(", expert")
}

pub fn only_calls_hexpert(speech: &str) -> bool {
    rules::normalize(speech).split(' ').all(|word| is_greeting(word) || matches!(word, "hexpert" | "expert"))
}

fn is_greeting(word: &str) -> bool {
    matches!(word, "hey" | "hi" | "hello" | "ok" | "okay" | "oi" | "ei" | "ola")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn heard(text: &str) -> Option<String> {
        addressed(text, false).map(|(text, _)| text)
    }

    #[test]
    fn call_talk_needs_the_name_and_leaves_out_what_came_before_it() {
        for text in [
            "What's the status on the payments project?", "Who owns this one?", "Can you share your screen again?", "Open Slack.",
            "We need an expert on this.", "Yes.", "Send it to Ana.", "The second one.",
        ] {
            assert_eq!(heard(text), None, "{text}");
        }
        for text in [
            "Hexpert, what's the capital of Portugal?", "Hey expert, open Slack.", "What time is it, Hexpert?", "Open Slack, expert.",
            "Oi Hexpert, abre o Slack.", "Stop listening.", "Stop.",
        ] {
            assert_eq!(heard(text).as_deref(), Some(text));
        }
        assert_eq!(
            heard("Revenue is up this week. Let's move on. Hexpert, open my notes. Thanks.").as_deref(),
            Some("Hexpert, open my notes. Thanks.")
        );
    }

    #[test]
    fn a_pause_after_the_name_or_mid_sentence_keeps_listening() {
        let open = |text| addressed(text, false).unwrap().1;
        assert!(open("Hey Hexpert."));
        assert!(open("Hexpert, look up the weather in Boston and"));
        assert!(!open("Hexpert, look up the weather in Boston."));
        assert_eq!(addressed("Open my notes.", true), Some(("Open my notes.".into(), false)));
    }
}
