mod json;
mod rules;
mod systemone;
mod types;

use crate::json::{Value, obj, parse};
use crate::systemone::SystemOneEngine;
use crate::types::{Action, DecideRequest, Decision};
use std::io::{self, BufRead, Write};
use std::time::Instant;

fn main() {
    let stdin = io::stdin();
    let stdout = io::stdout();
    let mut out = io::BufWriter::new(stdout.lock());
    let mut engine = SystemOneEngine::new();

    for line in stdin.lock().lines() {
        let Ok(line) = line else { break };
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let reply = handle_line(trimmed, &mut engine);
        if writeln!(out, "{}", reply.encode()).is_err() || out.flush().is_err() {
            break;
        }
    }
}

fn handle_line(line: &str, engine: &mut SystemOneEngine) -> Value {
    let req = match parse(line) {
        Ok(v) => v,
        Err(err) => return error_reply(Value::Null, -32700, &err),
    };
    let id = req.get("id").cloned().unwrap_or(Value::Null);
    let Some(method) = req.get("method").and_then(Value::as_str) else {
        return error_reply(id, -32600, "missing method");
    };
    let params = req.get("params");

    match method {
        "ping" => ok_reply(
            id,
            obj([
                ("version", Value::String(env!("CARGO_PKG_VERSION").into())),
                ("modelReady", Value::Bool(engine.is_ready())),
            ]),
        ),
        "configure" => {
            let server = params.and_then(|p| p.get("llamaServerPath")).and_then(Value::as_str);
            let model = params.and_then(|p| p.get("modelPath")).and_then(Value::as_str);
            match engine.configure(server, model) {
                Ok(ready) => ok_reply(id, obj([("modelReady", Value::Bool(ready))])),
                Err(err) => error_reply(id, -32000, &err),
            }
        }
        "decide" => {
            let Some(params) = params else {
                return error_reply(id, -32602, "missing params");
            };
            let decide_req = match DecideRequest::from_json(params) {
                Ok(r) => r,
                Err(err) => return error_reply(id, -32602, &err),
            };
            let decision = run_decide(&decide_req, engine);
            ok_reply(id, decision.to_json())
        }
        other => error_reply(id, -32601, &format!("unknown method {other}")),
    }
}

fn run_decide(req: &DecideRequest, engine: &mut SystemOneEngine) -> Decision {
    let started = Instant::now();
    if let Some(action) = rules::decide(req) {
        return Decision {
            action,
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if rules::blocks_local_action(&req.text) {
        return Decision {
            action: Action::Delegate,
            source: "rules",
            confidence: 1.0,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    if let Some((action, confidence)) = engine.decide(req) {
        return Decision {
            action,
            source: "systemone",
            confidence,
            latency_ms: started.elapsed().as_secs_f64() * 1000.0,
        };
    }
    Decision {
        action: Action::Delegate,
        source: "fallback",
        confidence: 1.0,
        latency_ms: started.elapsed().as_secs_f64() * 1000.0,
    }
}

fn ok_reply(id: Value, result: Value) -> Value {
    obj([("id", id), ("result", result)])
}

fn error_reply(id: Value, code: i32, message: &str) -> Value {
    obj([
        ("id", id),
        (
            "error",
            obj([
                ("code", Value::Number(f64::from(code))),
                ("message", Value::String(message.to_string())),
            ]),
        ),
    ])
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::types::AppInfo;

    fn sample_apps() -> Vec<AppInfo> {
        vec![
            AppInfo {
                id: "ai.opencode.desktop".into(),
                name: "OpenCode".into(),
                running: true,
                background: true,
            },
            AppInfo {
                id: "com.tinyspeck.slackmacgap".into(),
                name: "Slack".into(),
                running: true,
                background: false,
            },
            AppInfo {
                id: "com.spotify.client".into(),
                name: "Spotify".into(),
                running: false,
                background: false,
            },
            AppInfo {
                id: "com.t3code.desktop".into(),
                name: "T3 Code".into(),
                running: true,
                background: false,
            },
            AppInfo {
                id: "com.apple.Notes".into(),
                name: "Notes".into(),
                running: false,
                background: false,
            },
            AppInfo {
                id: "com.apple.iCal".into(),
                name: "Calendar".into(),
                running: false,
                background: false,
            },
        ]
    }

    fn req(text: &str) -> DecideRequest {
        DecideRequest {
            text: text.into(),
            apps: sample_apps(),
            recording_active: false,
            meetings_enabled: true,
        }
    }

    #[test]
    fn stops_background_opencode_including_asr_spacing() {
        for phrase in [
            "Stop open code from running in background",
            "Stop OpenCode from running in the background via dock icon",
            "Quit OpenCode",
            "Para o OpenCode em segundo plano",
            "Fecha o open code por favor",
        ] {
            let action = rules::decide(&req(phrase));
            assert_eq!(
                action,
                Some(Action::QuitApp {
                    app_id: "ai.opencode.desktop".into(),
                    app_name: "OpenCode".into(),
                    force: false,
                }),
                "failed for: {phrase}"
            );
        }

        let forced = rules::decide(&req("Force quit OpenCode"));
        assert_eq!(
            forced,
            Some(Action::QuitApp {
                app_id: "ai.opencode.desktop".into(),
                app_name: "OpenCode".into(),
                force: true,
            })
        );
    }

    #[test]
    fn opens_apps_in_english_and_portuguese_with_corrections() {
        assert_eq!(
            rules::decide(&req("Open Spotify please")),
            Some(Action::OpenApp {
                app_id: "com.spotify.client".into(),
                app_name: "Spotify".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Abre o T três Code")),
            Some(Action::OpenApp {
                app_id: "com.t3code.desktop".into(),
                app_name: "T3 Code".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Muda pro Calendário pra mim.")),
            Some(Action::OpenApp {
                app_id: "com.apple.iCal".into(),
                app_name: "Calendar".into(),
            })
        );
        assert_eq!(
            rules::decide(&req("Actually, open Notes instead of Mail.")),
            Some(Action::OpenApp {
                app_id: "com.apple.Notes".into(),
                app_name: "Notes".into(),
            })
        );
    }

    #[test]
    fn rejects_questions_negations_and_compound_tasks() {
        for tricky in [
            "How do I open Slack at login?",
            "Como faço pra abrir o Slack ao iniciar?",
            "Don't stop recording.",
            "Não pare de gravar.",
            "Don't quit OpenCode.",
            "I already opened T3 Code.",
            "Open Slack and send Ana a message.",
            "Qual é o atalho para começar a gravar?",
            "Start or stop recording, I forget which.",
            "Quit Spotify", // Spotify is not running
        ] {
            assert_eq!(rules::decide(&req(tricky)), None, "should not fire locally: {tricky}");
        }
    }

    #[test]
    fn handles_recording_commands_and_respects_meetings_toggle() {
        assert_eq!(
            rules::decide(&req("Start recording this meeting.")),
            Some(Action::StartRecording)
        );
        assert_eq!(
            rules::decide(&req("Para de gravar agora.")),
            Some(Action::StopRecording)
        );
        let mut off = req("Start recording this meeting.");
        off.meetings_enabled = false;
        assert_eq!(rules::decide(&off), None);
    }

    #[test]
    fn validates_systemone_response_against_live_apps() {
        let r = req("shut down opencode");
        let selected: Vec<usize> = (0..r.apps.len()).collect();
        let resp = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"quit_app","probabilities":{"quit_app":0.92},"confidence":0.92},"app":{"type":"choice","choice":"app_0","probabilities":{"app_0":0.89},"confidence":0.89}}}"#,
        )
        .unwrap();
        let (action, conf) = systemone::interpret_response(&resp, &r, &selected).unwrap();
        assert_eq!(
            action,
            Action::QuitApp {
                app_id: "ai.opencode.desktop".into(),
                app_name: "OpenCode".into(),
                force: false,
            }
        );
        assert!((conf - 0.89).abs() < 1e-6);

        // Quitting a non-running app (Spotify = app_2) is rejected in code.
        let bad = parse(
            r#"{"answers":{"route":{"type":"choice","choice":"quit_app","probabilities":{"quit_app":0.95},"confidence":0.95},"app":{"type":"choice","choice":"app_2","probabilities":{"app_2":0.95},"confidence":0.95}}}"#,
        )
        .unwrap();
        assert_eq!(systemone::interpret_response(&bad, &r, &selected), None);
    }

    #[test]
    fn prioritizes_mentioned_apps_beyond_24_and_blocks_explicit_cancels() {
        let mut apps = Vec::new();
        for i in 0..35 {
            apps.push(AppInfo {
                id: format!("com.example.app{i}"),
                name: format!("App {i}"),
                running: false,
                background: false,
            });
        }
        apps.push(AppInfo {
            id: "com.spotify.client".into(),
            name: "Spotify".into(),
            running: false,
            background: false,
        });
        let r = DecideRequest {
            text: "Hey pull up my music player Spotify".into(),
            apps,
            recording_active: false,
            meetings_enabled: true,
        };
        let selected = systemone::select_candidate_apps(&r, 24);
        assert_eq!(selected.len(), 24);
        assert_eq!(r.apps[selected[0]].id, "com.spotify.client");

        assert!(rules::blocks_local_action("Actually never mind, leave OpenCode alone"));
        assert!(rules::blocks_local_action("Don't stop recording"));
        assert!(!rules::blocks_local_action("I don't need OpenCode lingering around anymore"));
        assert_eq!(
            systemone::decode_chunked("4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n").unwrap(),
            "Wikipedia"
        );
    }

    #[test]
    fn json_rpc_round_trip_works() {
        let mut engine = SystemOneEngine::new();
        let ping = handle_line(r#"{"id":1,"method":"ping"}"#, &mut engine);
        assert_eq!(ping.get("result").and_then(|r| r.get("modelReady")).and_then(Value::as_bool), Some(false));

        let decide = handle_line(
            r#"{"id":2,"method":"decide","params":{"text":"Stop open code from running in background","recordingActive":false,"meetingsEnabled":true,"apps":[{"id":"ai.opencode.desktop","name":"OpenCode","running":true,"background":true}]}}"#,
            &mut engine,
        );
        assert_eq!(
            decide.get("result").and_then(|r| r.get("action")).and_then(Value::as_str),
            Some("quit_app")
        );
        assert_eq!(
            decide.get("result").and_then(|r| r.get("appName")).and_then(Value::as_str),
            Some("OpenCode")
        );
    }
}
