//! Lets someone think out loud while the microphone stays on: an unfinished or long request waits for the rest of it,
//! and a long one that may not be for Hexpert is worth a question instead of being dropped.

use crate::rules;
use crate::types::{Action, DecideRequest, Decision};

const LONG_WORDS: usize = 20;
const UNFINISHED_SECONDS: f64 = 5.0;
const LONG_SECONDS: f64 = 3.0;
/// How sure d1 must be that speech is for Hexpert to wait for more of it, or to ask about it. A long story told to
/// someone nearby scores below 0.2.
const MIN_WAIT: f64 = 0.22;
const MIN_ASK: f64 = 0.22;

#[derive(Debug, PartialEq)]
pub enum Next {
    /// Seconds of silence before acting on the decision, or before deciding again with `settled`.
    Wait(f64),
    Ask,
}

/// What to do before acting on a decision. `route` runs d1 on speech the rules set aside.
pub fn review(req: &DecideRequest, decision: &Decision, route: impl FnOnce() -> Option<(Action, f64)>) -> Option<Next> {
    if !req.continuous_mode {
        return None;
    }
    let long = req.text.split_whitespace().count() >= LONG_WORDS;
    match decision.action {
        Action::Delegate if long && !req.settled => Some(Next::Wait(LONG_SECONDS)),
        Action::Ignore => {
            let addressed = if decision.source == "systemone" {
                1.0 - decision.confidence
            } else if !rules::trails_off(&rules::normalize(&req.text)) {
                0.0
            } else if rules::names_hexpert(&req.text) {
                1.0
            } else {
                match route() {
                    Some((Action::Ignore, confidence)) => 1.0 - confidence,
                    Some(_) => 1.0,
                    None => 0.0,
                }
            };
            if req.settled {
                (long && addressed >= MIN_ASK).then_some(Next::Ask)
            } else {
                (addressed >= MIN_WAIT).then_some(Next::Wait(UNFINISHED_SECONDS))
            }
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
    fn long_or_unfinished_speech_waits_and_an_unsure_long_one_asks() {
        let long = "look into the latest interactions I did with it and figure out why it is so slow then fix it and add a test";
        assert_eq!(reviewed(long, false, Action::Delegate, "systemone", 0.8, None), Some(Next::Wait(LONG_SECONDS)));
        assert_eq!(reviewed(long, true, Action::Delegate, "systemone", 0.8, None), None);
        assert_eq!(reviewed("what time is it in Tokyo", false, Action::Delegate, "systemone", 0.8, None), None);

        let trailing = |routed| reviewed("look into the latest interactions and", false, Action::Ignore, "rules", 1.0, routed);
        assert_eq!(trailing(Some((Action::Delegate, 0.7))), Some(Next::Wait(UNFINISHED_SECONDS)));
        assert_eq!(trailing(Some((Action::Ignore, 0.5))), Some(Next::Wait(UNFINISHED_SECONDS)));
        assert_eq!(trailing(Some((Action::Ignore, 0.85))), None);
        assert_eq!(trailing(None), None);
        assert_eq!(reviewed("stop", false, Action::Ignore, "rules", 1.0, Some((Action::Delegate, 0.9))), None);

        assert_eq!(reviewed(long, true, Action::Ignore, "systemone", 0.38, None), Some(Next::Ask));
        assert_eq!(reviewed(long, true, Action::Ignore, "systemone", 0.85, None), None);
        assert_eq!(reviewed("figure out if that makes sense", true, Action::Ignore, "systemone", 0.38, None), None);
    }
}
