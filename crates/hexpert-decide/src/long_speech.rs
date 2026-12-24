//! Lets someone think out loud while the microphone stays on: an unfinished or long request waits for the rest of it,
//! and a long one that may not be for Hexpert still reaches the agent instead of being dropped.

use crate::rules;
use crate::types::{Action, DecideRequest, Decision};

const LONG_WORDS: usize = 20;
/// How sure d1 must be to pass on long speech it leaned against. Long requests score 0.39 or more, talk in the room 0.31 or less.
const MIN_LONG: f64 = 0.35;
/// How sure d1 must be that speech is for Hexpert to wait for more of it.
const MIN_WAIT: f64 = 0.22;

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

/// What to do before acting on a decision, or `None` to act on it now. `route` runs d1 on speech the rules set aside.
pub fn review(req: &DecideRequest, decision: &Decision, route: impl FnOnce() -> Option<(Action, f64)>) -> Option<Next> {
    if !req.continuous_mode || req.settled {
        return None;
    }
    let long = is_long(&req.text);
    let finished = rules::ends_sentence(&req.text);
    match decision.action {
        Action::Delegate if long => Some(Next { wait: if finished { 0.6 } else { 1.5 }, delegate: false }),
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
            (addressed >= MIN_WAIT).then_some(Next { wait: if finished { 1.0 } else { 3.5 }, delegate: long && addressed >= MIN_LONG })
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
        assert_eq!(reviewed("what time is it in Tokyo", false, Action::Delegate, "systemone", 0.8, None), None);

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
}
