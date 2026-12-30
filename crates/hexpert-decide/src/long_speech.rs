//! Lets someone think out loud while the microphone stays on: an unfinished or long request waits for the rest of it,
//! and a long one that may not be for Hexpert still reaches the agent instead of being dropped.

use crate::on_call;
use crate::rules;
use crate::types::{Action, DecideRequest, Decision};

const LONG_WORDS: usize = 20;
/// How sure d1 must be to pass on long speech it leaned against. Long requests score 0.39 or more, talk in the room 0.31 or less.
const MIN_LONG: f64 = 0.35;
/// How sure d1 must be that speech is for Hexpert to wait for more of it.
const MIN_WAIT: f64 = 0.22;
/// Of 82 phrases from real use that stopped mid-thought, 89% went on within four seconds.
const MID_THOUGHT: f64 = 3.5;

/// What to do with speech once nothing follows it for `wait` seconds.
#[derive(Debug, PartialEq)]
pub struct Next {
    pub wait: f64,
    /// Pass it to the agent then, even though d1 leaned towards someone else being spoken to.
    pub delegate: bool,
}

pub fn is_long(text: &str) -> bool {
    text.split_whitespace().count() >= LONG_WORDS
}

/// How long a silence to sit through before taking speech as done: people stop briefly after a finished sentence, and
/// longer mid-thought. The Mac app has the same rule in `SpeechEnding`, for when this helper is off.
pub fn pause(req: &DecideRequest) -> f64 {
    let latest = req.latest.as_deref().unwrap_or(&req.text);
    let norm = rules::normalize(latest);
    let closes = latest.trim_end().ends_with(['.', '?', '!']);
    if rules::is_stop_action_command(&norm) {
        0.6
    } else if on_call::only_calls_hexpert(latest) || stops_mid_thought(latest) {
        1.6
    } else if closes {
        0.6
    } else {
        1.2
    }
}

/// The words stop where nobody ends a sentence: "send the", "we can't use the merge feature that's".
fn stops_mid_thought(text: &str) -> bool {
    let norm = rules::normalize(text);
    let closes = text.trim_end().ends_with(['.', '?', '!']);
    let last = norm.split_whitespace().last().unwrap_or_default();
    let clipped = || {
        let word = text.split_whitespace().last().unwrap_or_default().to_lowercase().replace('’', "'");
        matches!(word.as_str(), "that's" | "it's" | "there's" | "i'm" | "we're" | "can't" | "don't" | "doesn't" | "isn't" | "won't" | "i'll" | "we'll")
    };
    rules::trails_off(&norm) || matches!(last, "my" | "your" | "e" | "ou" | "de" | "que" | "uma") || !closes && (needs_more(last) || clipped())
}

/// Someone dictating what a message, goal or document should say goes quiet to think, and each part sounds finished.
fn dictates_content(text: &str) -> bool {
    const CONTENT: &[&str] = &[
        "draft", "message", "bullet", "bullets", "description", "title", "goal", "goals", "email", "document", "summary", "deadline",
        "rascunho", "mensagem", "descricao", "titulo", "meta", "metas", "documento", "resumo", "prazo",
    ];
    let norm = rules::normalize(text);
    is_long(text) && norm.split_whitespace().filter(|word| CONTENT.contains(word)).count() >= 2
}

/// Words a sentence can end on ("Turn it on."), but rarely does without a full stop.
fn needs_more(word: &str) -> bool {
    matches!(
        word,
        "with" | "for" | "from" | "in" | "on" | "at" | "by" | "as" | "if" | "is" | "are" | "was" | "were" | "his" | "her" | "our" | "their"
            | "i" | "you" | "we" | "they" | "he" | "she" | "then" | "like" | "about" | "into" | "than" | "which" | "who" | "when" | "where"
            | "how" | "can" | "could" | "would" | "should" | "will" | "also" | "com" | "para" | "em" | "no" | "na" | "do" | "da" | "por"
            | "se" | "eu"
    )
}

/// What to do before acting on a decision, or `None` to act on it now. `route` runs d1 on speech the rules set aside.
pub fn review(req: &DecideRequest, decision: &Decision, route: impl FnOnce() -> Option<(Action, f64)>) -> Option<Next> {
    if !req.continuous_mode || req.settled {
        return None;
    }
    let long = is_long(&req.text);
    let finished = rules::ends_sentence(&req.text);
    match decision.action {
        Action::Delegate if stops_mid_thought(&req.text) => Some(Next { wait: MID_THOUGHT, delegate: false }),
        Action::Delegate if dictates_content(&req.text) => Some(Next { wait: 2.5, delegate: false }),
        Action::Delegate if long => Some(Next { wait: if finished { 0.6 } else { 1.5 }, delegate: false }),
        Action::Delegate if !finished => Some(Next { wait: 1.0, delegate: false }),
        Action::Ignore => {
            let addressed = if decision.source == "systemone" {
                1.0 - decision.confidence
            } else if !rules::trails_off(&rules::normalize(&req.text)) {
                0.0
            } else if req.is_for_hexpert() {
                1.0
            } else {
                match route() {
                    Some((Action::Ignore, confidence)) => 1.0 - confidence,
                    Some(_) => 1.0,
                    None => 0.0,
                }
            };
            (addressed >= MIN_WAIT).then_some(Next { wait: if finished { 1.0 } else { MID_THOUGHT }, delegate: long && addressed >= MIN_LONG })
        }
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn reviewed(text: &str, settled: bool, action: Action, source: &'static str, confidence: f64, routed: Option<(Action, f64)>) -> Option<Next> {
        let req = DecideRequest { text: text.into(), continuous_mode: true, settled, ..Default::default() };
        review(&req, &Decision { action, source, confidence, latency_ms: 0.0 }, || routed)
    }

    #[test]
    fn long_or_unfinished_speech_waits_and_an_unsure_long_one_still_goes_through() {
        let long = "look into the latest interactions I did with it and figure out why it is so slow then fix it and add a test";
        let next = |wait, delegate| Some(Next { wait, delegate });
        assert_eq!(reviewed(long, false, Action::Delegate, "systemone", 0.8, None), next(1.5, false));
        assert_eq!(reviewed(&format!("{long}."), false, Action::Delegate, "systemone", 0.8, None), next(0.6, false));
        assert_eq!(reviewed(long, true, Action::Delegate, "systemone", 0.8, None), None);
        let passed_on = |text: &str| reviewed(text, false, Action::Delegate, "systemone", 0.8, None);
        assert_eq!(passed_on("What time is it in Tokyo?"), None);
        assert_eq!(passed_on("Merge stack stack"), next(1.0, false));
        for text in ["Uh and the third. send the", "So so why why w so basically we can't", "Okay, we can't use the the merge stack feature that's"] {
            assert_eq!(passed_on(text), next(3.5, false), "{text}");
        }
        assert_eq!(passed_on("Help me draft a message to Ana with the goals for the first quarter. The first goal is automated testing. The deadline is January."), next(2.5, false));

        let trailing = |routed| reviewed("look into the latest interactions and", false, Action::Ignore, "rules", 1.0, routed);
        assert_eq!(trailing(Some((Action::Delegate, 0.7))), next(3.5, false));
        assert_eq!(trailing(Some((Action::Ignore, 0.5))), next(3.5, false));
        assert_eq!(trailing(Some((Action::Ignore, 0.85))), None);
        assert_eq!(trailing(None), None);
        assert_eq!(reviewed("stop", false, Action::Ignore, "rules", 1.0, Some((Action::Delegate, 0.9))), None);

        assert_eq!(reviewed(long, false, Action::Ignore, "systemone", 0.7, None), next(3.5, false));
        assert_eq!(reviewed(long, false, Action::Ignore, "systemone", 0.6, None), next(3.5, true));
        assert_eq!(reviewed(&format!("{long}."), false, Action::Ignore, "systemone", 0.6, None), next(1.0, true));
        assert_eq!(reviewed(long, false, Action::Ignore, "systemone", 0.85, None), None);
        assert_eq!(reviewed("figure out if that makes sense", true, Action::Ignore, "systemone", 0.7, None), None);
    }

    #[test]
    fn finished_sentences_end_sooner_than_thoughts() {
        let pause = |text: &str| pause(&DecideRequest { text: text.into(), ..Default::default() });
        for text in ["Open Zen browser.", "stop", "Turn it on."] {
            assert_eq!(pause(text), 0.6, "{text}");
        }
        assert_eq!(pause("Okay, open the settled threads"), 1.2);
        for text in ["go to the thread in the", "Um type the composer to", "make it more concise and.", "So my message on", "Uh.", "Especially my", "Hey Hexpert.", "Expert."] {
            assert_eq!(pause(text), 1.6, "{text}");
        }
    }
}
