use crate::json::{Value, obj};

#[derive(Default)]
pub struct Workflows {
    active: Option<Run>,
}

struct Run {
    id: String,
    steps: Vec<Step>,
    index: usize,
    supervised: bool,
    handoff: bool,
    window: Option<Value>,
    phase: Phase,
}

enum Step {
    Open(String),
    NewWindow,
    Click,
    Write { text: String, submit: bool },
    Input,
    Verify,
}

enum Phase {
    Ready,
    Reviewing(Value),
    Executing(Value),
    Submitting(Value),
}

fn string<'a>(v: &'a Value, key: &str) -> Option<&'a str> {
    v.get(key)?.as_str().filter(|s| !s.trim().is_empty())
}

fn yes(v: &Value, key: &str) -> bool {
    v.get(key) == Some(&Value::Bool(true))
}

fn reply(directive: &str, index: usize) -> Value {
    obj([
        ("directive", Value::String(directive.into())),
        ("index", Value::Number(index as f64)),
    ])
}

fn same_process(a: &Value, b: &Value) -> bool {
    a.get("app") == b.get("app") && a.get("pid") == b.get("pid")
}

fn window(v: &Value) -> Option<&Value> {
    let win = v.get("window")?;
    string(win, "app")?;
    for field in ["pid", "id"] {
        let number = win.get(field)?.as_f64()?;
        if number < 1.0 || number.fract() != 0.0 {
            return None;
        }
    }
    win.get("title")?.as_str()?;
    Some(win)
}

impl Step {
    fn parse(value: &Value) -> Option<Self> {
        Some(match string(value, "action")? {
            "open" | "focus" => Self::Open(string(value, "app")?.into()),
            "key"
                if value.get("key")?.as_str()? == "n"
                    && value.get("modifiers")?.as_array()? == [Value::String("cmd".into())] =>
            {
                Self::NewWindow
            }
            "type" => Self::Write {
                text: string(value, "text")?.into(),
                submit: value.get("submit").map_or(Some(false), Value::as_bool)?,
            },
            "click" => Self::Click,
            "key" | "keys" | "scroll" => Self::Input,
            "verify" => Self::Verify,
            _ => return None,
        })
    }
}

impl Workflows {
    pub fn event(&mut self, params: &Value) -> Result<Value, &'static str> {
        let id = string(params, "workflowId").ok_or("missing workflowId")?;
        let event = string(params, "event").ok_or("missing workflow event")?;
        if event == "start" {
            self.active = None;
            let steps = params
                .get("steps")
                .and_then(Value::as_array)
                .filter(|steps| !steps.is_empty())
                .and_then(|steps| steps.iter().map(Step::parse).collect::<Option<Vec<_>>>())
                .ok_or("invalid workflow steps")?;
            let supervised = match string(params, "mode") {
                Some("supervised") => true,
                Some("autonomous") => false,
                _ => return Err("invalid control mode"),
            };
            self.active = Some(Run {
                id: id.into(),
                steps,
                index: 0,
                supervised,
                handoff: yes(params, "handoff"),
                window: None,
                phase: Phase::Ready,
            });
            return Ok(reply("prepare", 0));
        }
        if self.active.as_ref().is_none_or(|r| r.id != id) {
            return Ok(reply("stop", 0));
        }
        let mut run = self.active.take().unwrap();
        if event == "cancel" || params.get("index") != Some(&Value::Number(run.index as f64)) {
            return Ok(reply("stop", run.index));
        }
        let directive = run.advance(event, params).unwrap_or("stop");
        let result = reply(directive, run.index);
        if matches!(directive, "prepare" | "approve" | "execute" | "submit") {
            self.active = Some(run);
        }
        Ok(result)
    }
}

impl Run {
    fn advance(&mut self, event: &str, params: &Value) -> Option<&'static str> {
        let step = self.steps.get(self.index)?;
        match event {
            "unavailable" if matches!(self.phase, Phase::Ready) => return Some("partial"),
            "uncertain" => return Some("verify"),
            "denied" => return Some("stop"),
            _ => {}
        }
        if !yes(params, "allowed") {
            return Some("blocked");
        }
        let scope = params.get("scope")?;
        match (&self.phase, event) {
            (Phase::Ready, "observe") => {
                if let Step::Open(id) = step {
                    if string(scope, "app")? != id {
                        return Some("blocked");
                    }
                } else {
                    let observed = window(scope)?;
                    if self
                        .window
                        .as_ref()
                        .is_some_and(|expected| expected != observed)
                        || scope.get("target").is_none_or(|v| v == &Value::Null)
                    {
                        return Some("stale");
                    }
                }
                let sends = matches!(step, Step::Write { submit: true, .. });
                if sends && (!yes(scope, "empty") || !yes(scope, "destination")) {
                    return Some("blocked");
                }
                if (sends && yes(scope, "sensitive")) || (self.supervised && !matches!(step, Step::Open(_) | Step::Verify)) {
                    self.phase = Phase::Reviewing(scope.clone());
                    return Some("approve");
                }
                self.phase = Phase::Executing(scope.clone());
                Some("execute")
            }
            (Phase::Reviewing(expected), "approved") => {
                if expected != scope {
                    return Some("stale");
                }
                self.phase = Phase::Executing(scope.clone());
                Some("execute")
            }
            (Phase::Executing(expected), "readback") => {
                let Step::Write { text, submit: true } = step else {
                    return None;
                };
                if expected != scope || !yes(params, "focused") || string(params, "value")? != text
                {
                    return Some("verify");
                }
                self.phase = Phase::Submitting(scope.clone());
                Some("submit")
            }
            (Phase::Executing(expected), "confirmed")
            | (Phase::Submitting(expected), "receipt") => {
                if expected != scope
                    || (event == "confirmed" && matches!(step, Step::Write { submit: true, .. }))
                {
                    return Some("verify");
                }
                let after = window(params)?;
                let valid = match step {
                    Step::Open(app) => string(after, "app")? == app,
                    Step::NewWindow => {
                        same_process(window(scope)?, after)
                            && window(scope)?.get("id") != after.get("id")
                    }
                    Step::Click | Step::Write { submit: false, .. } => {
                        same_process(window(scope)?, after)
                            && window(scope)?.get("id") == after.get("id")
                    }
                    _ => window(scope)? == after,
                };
                if !valid {
                    return Some("verify");
                }
                self.index += 1;
                self.phase = Phase::Ready;
                self.window = Some(after.clone());
                Some(if self.index < self.steps.len() {
                    "prepare"
                } else if self.handoff {
                    "handoff"
                } else {
                    "complete"
                })
            }
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json::parse;

    fn start(runs: &mut Workflows, id: &str, mode: &str, steps: &str) {
        let result = runs
            .event(&obj([
                ("event", Value::String("start".into())),
                ("workflowId", Value::String(id.into())),
                ("mode", Value::String(mode.into())),
                ("steps", parse(steps).unwrap()),
                ("handoff", Value::Bool(true)),
            ]))
            .unwrap();
        assert_eq!(result, reply("prepare", 0));
    }

    fn event(name: &str) -> Value {
        let mut params = parse(
            r#"{
            "workflowId":"turn", "allowed":true, "index":0, "focused":true,
            "scope":{"window":{"app":"a.chat","pid":9,"id":42,"title":"Project"},
                     "target":"message","empty":true,"destination":true},
            "value":"Meet at 10?",
            "window":{"app":"a.chat","pid":9,"id":42,"title":"Project"}
        }"#,
        )
        .unwrap();
        set(&mut params, "event", Value::String(name.into()));
        params
    }

    fn set(params: &mut Value, key: &str, value: Value) {
        if let Value::Object(map) = params {
            map.insert(key.into(), value);
        }
    }

    #[test]
    fn approvals_are_single_use_and_bound_to_a_turn_window_and_target() {
        let mut runs = Workflows::default();
        let steps =
            r#"[{"action":"click","query":"Project"},{"action":"scroll","direction":"down"}]"#;
        for change in ["denied", "cancel", "scope", "permission", "index"] {
            start(&mut runs, "turn", "supervised", steps);
            assert_eq!(runs.event(&event("observe")).unwrap(), reply("approve", 0));
            let mut answer = event("approved");
            match change {
                "scope" => set(
                    &mut answer,
                    "scope",
                    parse(r#"{"target":"other"}"#).unwrap(),
                ),
                "permission" => set(&mut answer, "allowed", Value::Bool(false)),
                "index" => set(&mut answer, "index", Value::Number(1.0)),
                _ => answer = event(change),
            }
            let result = runs.event(&answer).unwrap();
            assert!(matches!(
                result.get("directive").and_then(Value::as_str),
                Some("stop" | "blocked" | "stale")
            ));
            assert_eq!(runs.event(&event("approved")).unwrap(), reply("stop", 0));
        }
        start(&mut runs, "turn", "supervised", steps);
        assert_eq!(runs.event(&event("observe")).unwrap(), reply("approve", 0));
        start(&mut runs, "replacement", "supervised", steps);
        assert_eq!(runs.event(&event("approved")).unwrap(), reply("stop", 0));
        let mut next = event("observe");
        set(&mut next, "workflowId", Value::String("replacement".into()));
        assert_eq!(runs.event(&next).unwrap(), reply("approve", 0));
    }

    #[test]
    fn only_a_verified_draft_can_submit_once_and_only_a_receipt_can_hand_off() {
        let mut runs = Workflows::default();
        let steps = r#"[{"action":"type","text":"Meet at 10?","submit":true}]"#;
        for change in [
            "wrong draft",
            "focus",
            "missing readback",
            "unknown",
            "duplicate",
            "confirmed",
        ] {
            start(&mut runs, "turn", "autonomous", steps);
            assert_eq!(runs.event(&event("observe")).unwrap(), reply("execute", 0));
            let mut draft = event("readback");
            if change == "wrong draft" {
                set(&mut draft, "value", Value::String("Meet at 11?".into()));
            }
            if change == "focus" {
                set(&mut draft, "focused", Value::Bool(false));
            }
            if change == "missing readback" {
                draft = event("confirmed");
            }
            if matches!(change, "wrong draft" | "focus" | "missing readback") {
                assert_eq!(runs.event(&draft).unwrap(), reply("verify", 0));
            } else {
                assert_eq!(runs.event(&draft).unwrap(), reply("submit", 0));
                let (input, output) = match change {
                    "duplicate" => ("readback", reply("stop", 0)),
                    "unknown" => ("uncertain", reply("verify", 0)),
                    _ => ("receipt", reply("handoff", 1)),
                };
                assert_eq!(runs.event(&event(input)).unwrap(), output);
            }
            assert_eq!(runs.event(&event("receipt")).unwrap(), reply("stop", 0));
        }
    }

    #[test]
    fn sending_asks_first_in_supervised_mode_and_in_a_terminal_or_system_settings() {
        let mut runs = Workflows::default();
        let steps = r#"[{"action":"type","text":"ls","submit":true}]"#;
        start(&mut runs, "turn", "supervised", steps);
        assert_eq!(runs.event(&event("observe")).unwrap(), reply("approve", 0));

        start(&mut runs, "turn", "autonomous", steps);
        let mut observed = event("observe");
        let Value::Object(map) = &mut observed else { unreachable!() };
        set(map.get_mut("scope").unwrap(), "sensitive", Value::Bool(true));
        assert_eq!(runs.event(&observed).unwrap(), reply("approve", 0));
    }

    #[test]
    fn only_an_explicit_open_or_new_document_can_change_windows() {
        let mut runs = Workflows::default();
        let steps = r#"[{"action":"scroll","direction":"down"},{"action":"key","key":"n","modifiers":["cmd"]}]"#;
        start(&mut runs, "turn", "autonomous", steps);
        assert_eq!(runs.event(&event("observe")).unwrap(), reply("execute", 0));
        assert_eq!(
            runs.event(&event("confirmed")).unwrap(),
            reply("prepare", 1)
        );
        let mut next = event("observe");
        set(&mut next, "index", Value::Number(1.0));
        assert_eq!(runs.event(&next).unwrap(), reply("execute", 1));
        set(&mut next, "event", Value::String("confirmed".into()));
        assert_eq!(runs.event(&next).unwrap(), reply("verify", 1));
        start(&mut runs, "turn", "autonomous", steps);
        assert_eq!(runs.event(&event("observe")).unwrap(), reply("execute", 0));
        let mut changed = event("confirmed");
        set(
            &mut changed,
            "window",
            parse(r#"{"app":"a.chat","pid":9,"id":43,"title":"Project"}"#).unwrap(),
        );
        assert_eq!(runs.event(&changed).unwrap(), reply("verify", 0));
    }
}
