use crate::json::{Value, obj, parse};
use crate::rules::normalize;
use crate::types::{Action, AppInfo, DecideRequest};
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

/// Manages an optional local `llama-server` process exposing `/v1/systemone` for d1-2B / d1-Omni.
pub struct SystemOneEngine {
    child: Option<Child>,
    port: u16,
    token: String,
    llama_server_path: String,
    model_path: String,
}

impl SystemOneEngine {
    pub fn new() -> Self {
        Self {
            child: None,
            port: 0,
            token: String::new(),
            llama_server_path: String::new(),
            model_path: String::new(),
        }
    }

    pub fn is_ready(&mut self) -> bool {
        if let Some(child) = self.child.as_mut() {
            if let Ok(Some(_)) = child.try_wait() {
                self.child = None;
                return false;
            }
            return true;
        }
        false
    }

    pub fn configure(&mut self, llama_server_path: Option<&str>, model_path: Option<&str>) -> Result<bool, String> {
        let Some(server) = llama_server_path.filter(|s| !s.is_empty()) else {
            self.stop();
            return Ok(false);
        };
        let Some(model) = model_path.filter(|s| !s.is_empty()) else {
            self.stop();
            return Ok(false);
        };
        if self.is_ready() && self.llama_server_path == server && self.model_path == model {
            return Ok(true);
        }
        self.stop();
        if !Path::new(server).exists() {
            return Err(format!("llama-server not found at {server}"));
        }
        if !Path::new(model).exists() {
            return Err(format!("decision model not found at {model}"));
        }

        let listener = TcpListener::bind("127.0.0.1:0").map_err(|e| format!("bind port: {e}"))?;
        let port = listener.local_addr().map_err(|e| format!("local_addr: {e}"))?.port();
        drop(listener);

        let token = make_token();
        let child = Command::new(server)
            .args([
                "-m",
                model,
                "-c",
                "4096",
                "-b",
                "4096",
                "-ub",
                "4096",
                "-t",
                "2",
                "-tb",
                "2",
                "-ngl",
                "99",
                "-np",
                "1",
                "--no-ui",
                "--host",
                "127.0.0.1",
                "--port",
                &port.to_string(),
                "--api-key",
                &token,
            ])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| format!("spawn llama-server: {e}"))?;

        self.child = Some(child);
        self.port = port;
        self.token = token;
        self.llama_server_path = server.to_string();
        self.model_path = model.to_string();

        let deadline = Instant::now() + Duration::from_secs(30);
        while Instant::now() < deadline {
            if let Some(child) = self.child.as_mut() {
                if let Ok(Some(status)) = child.try_wait() {
                    self.child = None;
                    return Err(format!("llama-server exited early ({status})"));
                }
            }
            if http_get_health(self.port, &self.token) {
                return Ok(true);
            }
            std::thread::sleep(Duration::from_millis(80));
        }
        self.stop();
        Err("llama-server did not become ready in time".into())
    }

    pub fn stop(&mut self) {
        if let Some(mut child) = self.child.take() {
            let _ = child.kill();
            let _ = child.wait();
        }
        self.port = 0;
        self.token.clear();
        self.llama_server_path.clear();
        self.model_path.clear();
    }

    /// Evaluates a request via `/v1/systemone` and validates the returned choice against live apps.
    pub fn decide(&mut self, req: &DecideRequest) -> Option<(Action, f64)> {
        if !self.is_ready() {
            return None;
        }
        let selected = select_candidate_apps(req, 12);
        let payload = build_payload(req, &selected);
        let body = payload.encode();
        let response_text = http_post_json(self.port, "/v1/systemone", &self.token, &body).ok()?;
        let parsed = parse(&response_text).ok()?;
        interpret_response(&parsed, req, &selected)
    }
}

impl Drop for SystemOneEngine {
    fn drop(&mut self) {
        self.stop();
    }
}

/// Picks up to `limit` app indices from `req.apps`, prioritizing any app whose name matches
/// words in `req.text`, followed by running apps, so installed apps past index 24 still match.
pub fn select_candidate_apps(req: &DecideRequest, limit: usize) -> Vec<usize> {
    let text_norm = normalize(&req.text);
    let text_compact = text_norm.replace(' ', "");
    let text_words: Vec<&str> = text_norm.split_whitespace().collect();

    let mut ranked: Vec<(u8, usize)> = req
        .apps
        .iter()
        .enumerate()
        .map(|(idx, app)| {
            let name_norm = normalize(&app.name);
            let name_compact = name_norm.replace(' ', "");
            let text_match = !name_compact.is_empty()
                && (text_compact.contains(&name_compact)
                    || name_norm
                        .split_whitespace()
                        .any(|w| w.len() >= 3 && text_words.iter().any(|tw| *tw == w || tw.starts_with(w) || w.starts_with(*tw))));
            let tier = if text_match && app.running {
                0
            } else if text_match {
                1
            } else if app.running {
                2
            } else {
                3
            };
            (tier, idx)
        })
        .collect();
    ranked.sort_by_key(|&(tier, idx)| (tier, idx));
    ranked.into_iter().take(limit).map(|(_, idx)| idx).collect()
}

pub fn build_payload(req: &DecideRequest, selected: &[usize]) -> Value {
    let mut app_criteria = BTreeMap::new();
    for (slot, &app_idx) in selected.iter().enumerate() {
        let app = &req.apps[app_idx];
        let status = if app.running {
            if app.background { " (running in background)" } else { " (running)" }
        } else {
            ""
        };
        app_criteria.insert(format!("app_{slot}"), Value::String(format!("{}{status}", app.name)));
    }
    app_criteria.insert(
        "none".into(),
        Value::String("No matching application named".into()),
    );

    let route_criteria = obj([
        ("open_app", Value::String("Launch or switch to a named application.".into())),
        ("quit_app", Value::String("Quit, close, stop or terminate a running application, including in the background.".into())),
        ("start_recording", Value::String("Begin recording a meeting or call now.".into())),
        ("stop_recording", Value::String("End an active meeting recording now.".into())),
        ("delegate", Value::String("Any question, multi-step task, message, file search, email, coding or ambiguous request for the full AI agent.".into())),
        ("ignore", Value::String("Negation, cancellation, reported speech or already completed action.".into())),
    ]);

    let state = format!(
        "Voice transcript: {}\nMeetings enabled: {}\nRecording active: {}",
        req.text,
        if req.meetings_enabled { "yes" } else { "no" },
        if req.recording_active { "yes" } else { "no" }
    );

    obj([
        ("state", Value::String(state)),
        (
            "questions",
            obj([
                (
                    "route",
                    obj([
                        ("type", Value::String("choice".into())),
                        (
                            "instructions",
                            Value::String("Choose the single route that matches the speaker's final intent. Use delegate whenever unsure or when the request asks to do something inside an app.".into()),
                        ),
                        ("criteria", route_criteria),
                    ]),
                ),
                (
                    "app",
                    obj([
                        ("type", Value::String("choice".into())),
                        (
                            "instructions",
                            Value::String("Which application did the speaker name? Allow phonetic spelling. Pick none if no single app was named.".into()),
                        ),
                        ("criteria", Value::Object(app_criteria)),
                    ]),
                ),
            ]),
        ),
    ])
}

/// Validates a `/v1/systemone` response in deterministic Rust code before authorizing a local action.
pub fn interpret_response(resp: &Value, req: &DecideRequest, selected: &[usize]) -> Option<(Action, f64)> {
    const MIN_CONFIDENCE: f64 = 0.72;
    let answers = resp.get("answers")?;
    let (route_label, route_prob) = top_choice(answers.get("route")?)?;
    if route_prob < MIN_CONFIDENCE {
        return None;
    }

    match route_label.as_str() {
        "ignore" => Some((Action::Ignore, route_prob)),
        "start_recording" if req.meetings_enabled => Some((Action::StartRecording, route_prob)),
        "stop_recording" if req.meetings_enabled => Some((Action::StopRecording, route_prob)),
        "open_app" | "quit_app" => {
            let (app_key, app_prob) = top_choice(answers.get("app")?)?;
            if app_prob < MIN_CONFIDENCE || app_key == "none" {
                return None;
            }
            let slot: usize = app_key.strip_prefix("app_")?.parse().ok()?;
            let &app_idx = selected.get(slot)?;
            let app: &AppInfo = req.apps.get(app_idx)?;
            if route_label == "quit_app" {
                if !app.running {
                    return None;
                }
                Some((
                    Action::QuitApp {
                        app_id: app.id.clone(),
                        app_name: app.name.clone(),
                        force: false,
                    },
                    route_prob.min(app_prob),
                ))
            } else {
                Some((
                    Action::OpenApp {
                        app_id: app.id.clone(),
                        app_name: app.name.clone(),
                    },
                    route_prob.min(app_prob),
                ))
            }
        }
        _ => Some((Action::Delegate, route_prob)),
    }
}

fn top_choice(answer: &Value) -> Option<(String, f64)> {
    let label = answer
        .get("answer")
        .or_else(|| answer.get("choice"))
        .and_then(Value::as_str)?
        .to_string();
    let prob = answer
        .get("probabilities")
        .and_then(|p| p.get(&label))
        .and_then(Value::as_f64)
        .or_else(|| answer.get("confidence").and_then(Value::as_f64))
        .unwrap_or(0.0);
    Some((label, prob))
}

fn make_token() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    format!("hexpert-{}-{nanos:x}", std::process::id())
}

fn http_get_health(port: u16, token: &str) -> bool {
    let Ok(mut stream) = TcpStream::connect_timeout(
        &format!("127.0.0.1:{port}").parse().unwrap(),
        Duration::from_millis(300),
    ) else {
        return false;
    };
    let _ = stream.set_read_timeout(Some(Duration::from_millis(300)));
    let req = format!(
        "GET /health HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nConnection: close\r\n\r\n"
    );
    if stream.write_all(req.as_bytes()).is_err() {
        return false;
    }
    let mut buf = [0u8; 64];
    let Ok(n) = stream.read(&mut buf) else {
        return false;
    };
    std::str::from_utf8(&buf[..n])
        .map(|s| s.starts_with("HTTP/1.1 200") || s.starts_with("HTTP/1.0 200"))
        .unwrap_or(false)
}

fn http_post_json(port: u16, path: &str, token: &str, body: &str) -> Result<String, String> {
    let addr = format!("127.0.0.1:{port}")
        .parse()
        .map_err(|_| "bad addr".to_string())?;
    let mut stream = TcpStream::connect_timeout(&addr, Duration::from_millis(500))
        .map_err(|e| format!("connect: {e}"))?;
    let _ = stream.set_read_timeout(Some(Duration::from_millis(3500)));
    let _ = stream.set_write_timeout(Some(Duration::from_millis(500)));
    let header = format!(
        "POST {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
        body.len()
    );
    stream
        .write_all(header.as_bytes())
        .and_then(|_| stream.write_all(body.as_bytes()))
        .map_err(|e| format!("write: {e}"))?;
    let mut raw = Vec::new();
    stream.read_to_end(&mut raw).map_err(|e| format!("read: {e}"))?;
    let text = String::from_utf8(raw).map_err(|_| "non-utf8 response".to_string())?;
    let (head, rest) = text.split_once("\r\n\r\n").ok_or("malformed http")?;
    if !head.starts_with("HTTP/1.1 200") && !head.starts_with("HTTP/1.0 200") {
        return Err(format!("http error: {}", head.lines().next().unwrap_or("")));
    }
    let chunked = head
        .lines()
        .any(|line| line.to_ascii_lowercase().contains("transfer-encoding:") && line.to_ascii_lowercase().contains("chunked"));
    if chunked {
        decode_chunked(rest)
    } else {
        Ok(rest.to_string())
    }
}

pub fn decode_chunked(mut input: &str) -> Result<String, String> {
    let mut out = String::new();
    loop {
        let Some((size_line, rest)) = input.split_once("\r\n") else {
            return Err("malformed chunked response".into());
        };
        let hex = size_line.split(';').next().unwrap_or("").trim();
        let size = usize::from_str_radix(hex, 16).map_err(|_| "invalid chunk size".to_string())?;
        if size == 0 {
            return Ok(out);
        }
        if rest.len() < size + 2 {
            return Err("truncated chunk".into());
        }
        out.push_str(&rest[..size]);
        input = &rest[size + 2..];
    }
}
