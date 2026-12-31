use crate::json::{Value, obj};

#[derive(Debug, Clone, Default, PartialEq)]
pub struct AppInfo {
    pub id: String,
    pub name: String,
    pub running: bool,
    pub background: bool,
    pub aliases: Vec<String>,
}

impl AppInfo {
    pub fn from_json(v: &Value) -> Option<Self> {
        let aliases = v
            .get("aliases")
            .and_then(Value::as_array)
            .map(|items| {
                items
                    .iter()
                    .filter_map(Value::as_str)
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(str::to_string)
                    .collect()
            })
            .unwrap_or_default();
        Some(Self {
            id: v.get("id")?.as_str()?.to_string(),
            name: v.get("name")?.as_str()?.to_string(),
            running: v.get("running").and_then(Value::as_bool).unwrap_or(false),
            background: v.get("background").and_then(Value::as_bool).unwrap_or(false),
            aliases,
        })
    }
}

#[derive(Debug, Clone, Default)]
pub struct DecideRequest {
    pub text: String,
    pub mac_integrations: Vec<String>,
    pub apps: Vec<AppInfo>,
    pub focused_app: Option<String>,
    pub window_title: Option<String>,
    pub screen_text: Option<String>,
    pub computer_use_allowed: bool,
    pub check_window: bool,
    pub batch_apps: Vec<(String, String)>,
    pub recording_active: bool,
    pub meetings_enabled: bool,
    /// Whether this app can record annotations, and whether one is on screen waiting to be sent.
    pub annotations: bool,
    pub annotation_ready: bool,
    /// Whether the assistant may work in a terminal.
    pub terminals: bool,
    /// An annotation is recording, so only words that end it matter.
    pub annotating: bool,
    pub continuous_mode: bool,
    pub assistant_busy: bool,
    pub recent_assistant_reply: bool,
    /// The speaker and the assistant exchanged something in the last few minutes.
    pub in_conversation: bool,
    /// What the speaker last asked the assistant and what it answered, while that conversation is still going.
    pub last_request: Option<String>,
    pub last_reply: Option<String>,
    pub awaiting_answer: bool,
    /// The speaker just came back from standby, so what they say is for Hexpert.
    pub addressed: bool,
    /// The shell can switch workspaces itself.
    pub workspaces: bool,
    /// The newest phrase, when `text` joins it to earlier ones.
    pub latest: Option<String>,
    /// The speaker stopped after trailing off, so what they said is all there is.
    pub settled: bool,
}

impl DecideRequest {
    pub fn is_for_hexpert(&self) -> bool {
        self.addressed || crate::rules::names_hexpert(&self.text)
    }

    pub fn from_json(v: &Value) -> Result<Self, String> {
        let text = v
            .get("text")
            .and_then(Value::as_str)
            .ok_or("missing text")?;
        let settled = v.get("settled").and_then(Value::as_bool).unwrap_or(false);
        let text = crate::rules::strip_leading_filler(text);
        let text = if settled { crate::rules::strip_trailing_off(text) } else { text }.to_string();
        let apps = v
            .get("apps")
            .and_then(Value::as_array)
            .map(|items| items.iter().filter_map(AppInfo::from_json).collect())
            .unwrap_or_default();
        let focused_app = v
            .get("focusedApp")
            .and_then(Value::as_str)
            .filter(|s| !s.is_empty())
            .map(str::to_string);
        let window_title = v
            .get("windowTitle")
            .and_then(Value::as_str)
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(|s| s.chars().take(160).collect());
        let screen_text = v
            .get("screenText")
            .and_then(Value::as_str)
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(|s| s.chars().take(600).collect());
        let computer_use_allowed = v
            .get("computerUseAllowed")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let recording_active = v
            .get("recordingActive")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let meetings_enabled = v
            .get("meetingsEnabled")
            .and_then(Value::as_bool)
            .unwrap_or(true);
        let continuous_mode = v
            .get("continuousMode")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let assistant_busy = v
            .get("assistantBusy")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let recent_assistant_reply = v
            .get("recentAssistantReply")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let in_conversation = v.get("inConversation").and_then(Value::as_bool).unwrap_or(false);
        let said = |key: &str, limit: usize| {
            v.get(key).and_then(Value::as_str).map(|s| s.split_whitespace().collect::<Vec<_>>().join(" "))
                .filter(|s| !s.is_empty()).map(|s| s.chars().take(limit).collect::<String>())
        };
        let awaiting_answer = v.get("awaitingAnswer").and_then(Value::as_bool).unwrap_or(false);
        Ok(Self {
            text,
            mac_integrations: v.get("macIntegrations").and_then(Value::as_array).unwrap_or_default()
                .iter().filter_map(Value::as_str).map(str::to_string).collect(),
            apps,
            focused_app,
            window_title,
            screen_text,
            computer_use_allowed,
            check_window: v.get("checkWindow").and_then(Value::as_bool).unwrap_or(false),
            batch_apps: v.get("batchApps").and_then(Value::as_array).unwrap_or_default().iter()
                .filter_map(|a| Some((a.get("id")?.as_str()?.into(), a.get("role")?.as_str()?.into()))).collect(),
            recording_active,
            meetings_enabled,
            annotations: v.get("annotations").and_then(Value::as_bool).unwrap_or(false),
            annotation_ready: v.get("annotationReady").and_then(Value::as_bool).unwrap_or(false),
            terminals: v.get("terminals").and_then(Value::as_bool).unwrap_or(true),
            annotating: v.get("annotating").and_then(Value::as_bool).unwrap_or(false),
            continuous_mode,
            assistant_busy,
            recent_assistant_reply,
            in_conversation,
            last_request: said("lastRequest", 200),
            last_reply: said("lastReply", 200),
            awaiting_answer,
            addressed: v.get("addressed").and_then(Value::as_bool).unwrap_or(false),
            workspaces: v.get("workspaces").and_then(Value::as_bool).unwrap_or(false),
            latest: v.get("latest").and_then(Value::as_str).map(|s| crate::rules::strip_leading_filler(s).to_string())
                .filter(|s| !s.is_empty()),
            settled,
        })
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum LocalStep {
    OpenApp {
        app_id: String,
        app_name: String,
    },
    Hotkey {
        key: String,
        modifiers: Vec<String>,
        label: String,
    },
    ClickControl {
        target: String,
    },
    TypeText {
        target: Option<String>,
        text: String,
        submit: bool,
    },
    Scroll {
        direction: String,
    },
}

impl LocalStep {
    pub fn to_json(&self) -> Value {
        match self {
            Self::OpenApp { app_id, app_name } => obj([
                ("step", Value::String("open_app".into())),
                ("appId", Value::String(app_id.clone())),
                ("appName", Value::String(app_name.clone())),
            ]),
            Self::Hotkey {
                key,
                modifiers,
                label,
            } => obj([
                ("step", Value::String("hotkey".into())),
                ("key", Value::String(key.clone())),
                (
                    "modifiers",
                    Value::Array(modifiers.iter().cloned().map(Value::String).collect()),
                ),
                ("label", Value::String(label.clone())),
            ]),
            Self::ClickControl { target } => obj([
                ("step", Value::String("click_control".into())),
                ("target", Value::String(target.clone())),
            ]),
            Self::TypeText {
                target,
                text,
                submit,
            } => {
                let mut map = match obj([
                    ("step", Value::String("type_text".into())),
                    ("text", Value::String(text.clone())),
                    ("submit", Value::Bool(*submit)),
                ]) {
                    Value::Object(m) => m,
                    _ => unreachable!(),
                };
                if let Some(t) = target {
                    map.insert("target".into(), Value::String(t.clone()));
                }
                Value::Object(map)
            }
            Self::Scroll { direction } => obj([
                ("step", Value::String("scroll".into())),
                ("direction", Value::String(direction.clone())),
            ]),
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum Action {
    Batch(crate::planner::Plan),
    Integration {
        tool: &'static str,
        target: String,
        text: String,
    },
    Plan {
        local_task: Vec<LocalStep>,
        cloud_task: Option<String>,
    },
    OpenApp {
        app_id: String,
        app_name: String,
    },
    OpenInApp {
        app_id: String,
        app_name: String,
        target: String,
    },
    ClickControl {
        target: String,
    },
    ScrollWindow {
        app_id: Option<String>,
        app_name: Option<String>,
        direction: String,
    },
    TypeInApp {
        app_id: Option<String>,
        app_name: Option<String>,
        target: Option<String>,
        text: String,
        submit: bool,
    },
    QuitApp {
        app_id: String,
        app_name: String,
        force: bool,
    },
    ConfirmApp {
        intent: &'static str,
        force: bool,
        spoken: String,
        candidates: Vec<AppInfo>,
    },
    OpenUrl {
        url: String,
        site: String,
        query: String,
    },
    StartRecording,
    StopRecording,
    StartAnnotation,
    StopAnnotation,
    SendAnnotation {
        app_id: String,
        app_name: String,
        submit: bool,
    },
    /// Put the last annotation on the clipboard, for a place only the user can paste into.
    CopyAnnotation,
    StopAction,
    StopListening,
    /// Keep running but take no notice of speech until the speaker returns.
    Standby(crate::standby::Request),
    QuitHexpert,
    /// Start voice dictation, in the named app (id, name) or wherever the speaker is typing.
    Dictate {
        app: Option<(String, String)>,
        /// Words to type that were said in the same breath.
        rest: Option<String>,
    },
    /// The speaker takes back what they asked, and may ask for something else instead.
    Scratch { rest: Option<String> },
    /// Skip, pause, or change the volume.
    Media(crate::media::Media),
    Workspace(crate::workspace::Switch),
    /// Answer the speaker right away with `text`.
    Reply { text: &'static str },
    Ignore,
    Delegate,
}

#[derive(Debug, Clone, PartialEq)]
pub struct ControlInfo {
    pub index: i64,
    pub label: String,
    pub role: String,
}

impl ControlInfo {
    pub fn from_json(v: &Value) -> Option<Self> {
        let index = v.get("index").and_then(Value::as_f64)? as i64;
        let label = v.get("label")?.as_str()?.to_string();
        let role = v
            .get("role")
            .and_then(Value::as_str)
            .unwrap_or("")
            .to_string();
        Some(Self { index, label, role })
    }
}

#[derive(Debug, Clone)]
pub struct PickControlRequest {
    pub query: String,
    pub controls: Vec<ControlInfo>,
}

impl PickControlRequest {
    pub fn from_json(v: &Value) -> Result<Self, String> {
        let query = v
            .get("query")
            .and_then(Value::as_str)
            .ok_or("missing query")?
            .to_string();
        let controls = v
            .get("controls")
            .and_then(Value::as_array)
            .map(|items| items.iter().filter_map(ControlInfo::from_json).collect())
            .unwrap_or_default();
        Ok(Self { query, controls })
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct PickControlDecision {
    pub element_index: Option<i64>,
    pub label: Option<String>,
    pub source: &'static str,
    pub confidence: f64,
    pub latency_ms: f64,
}

impl PickControlDecision {
    pub fn to_json(&self) -> Value {
        let mut map = match obj([
            ("source", Value::String(self.source.to_string())),
            ("confidence", Value::Number(self.confidence)),
            ("latencyMs", Value::Number((self.latency_ms * 100.0).round() / 100.0)),
        ]) {
            Value::Object(m) => m,
            _ => unreachable!(),
        };
        if let Some(index) = self.element_index {
            map.insert("elementIndex".into(), Value::Number(index as f64));
        } else {
            map.insert("elementIndex".into(), Value::Null);
        }
        if let Some(label) = &self.label {
            map.insert("label".into(), Value::String(label.clone()));
        } else {
            map.insert("label".into(), Value::Null);
        }
        Value::Object(map)
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct Decision {
    pub action: Action,
    pub source: &'static str,
    pub confidence: f64,
    pub latency_ms: f64,
}

impl Decision {
    pub fn to_json(&self) -> Value {
        let mut map = match obj([
            ("source", Value::String(self.source.to_string())),
            ("confidence", Value::Number(self.confidence)),
            ("latencyMs", Value::Number((self.latency_ms * 100.0).round() / 100.0)),
        ]) {
            Value::Object(m) => m,
            _ => unreachable!(),
        };
        match &self.action {
            Action::Batch(plan) => {
                map.insert("action".into(), Value::String("desktop_batch".into()));
                map.insert("appId".into(), Value::String(plan.app.clone()));
                map.insert("intent".into(), Value::String(plan.intent.into()));
                map.insert("argument".into(), Value::String(plan.argument.clone()));
                if let Some(dest) = &plan.destination {
                    map.insert("destination".into(), Value::String(dest.clone()));
                }
            }
            Action::Integration { tool, target, text } => {
                map.insert("action".into(), Value::String("integration".into()));
                map.insert("tool".into(), Value::String((*tool).into()));
                map.insert("target".into(), Value::String(target.clone()));
                map.insert("text".into(), Value::String(text.clone()));
            }
            Action::Plan {
                local_task,
                cloud_task,
            } => {
                map.insert("action".into(), Value::String("plan".into()));
                map.insert(
                    "localTask".into(),
                    Value::Array(local_task.iter().map(LocalStep::to_json).collect()),
                );
                if let Some(cloud) = cloud_task {
                    map.insert("cloudTask".into(), Value::String(cloud.clone()));
                }
            }
            Action::OpenApp { app_id, app_name } => {
                map.insert("action".into(), Value::String("open_app".into()));
                map.insert("appId".into(), Value::String(app_id.clone()));
                map.insert("appName".into(), Value::String(app_name.clone()));
            }
            Action::OpenInApp {
                app_id,
                app_name,
                target,
            } => {
                map.insert("action".into(), Value::String("open_in_app".into()));
                map.insert("appId".into(), Value::String(app_id.clone()));
                map.insert("appName".into(), Value::String(app_name.clone()));
                map.insert("target".into(), Value::String(target.clone()));
            }
            Action::ClickControl { target } => {
                map.insert("action".into(), Value::String("click_control".into()));
                map.insert("target".into(), Value::String(target.clone()));
            }
            Action::ScrollWindow {
                app_id,
                app_name,
                direction,
            } => {
                map.insert("action".into(), Value::String("scroll_window".into()));
                map.insert("direction".into(), Value::String(direction.clone()));
                if let Some(id) = app_id {
                    map.insert("appId".into(), Value::String(id.clone()));
                }
                if let Some(name) = app_name {
                    map.insert("appName".into(), Value::String(name.clone()));
                }
            }
            Action::TypeInApp {
                app_id,
                app_name,
                target,
                text,
                submit,
            } => {
                map.insert("action".into(), Value::String("type_in_app".into()));
                map.insert("text".into(), Value::String(text.clone()));
                map.insert("submit".into(), Value::Bool(*submit));
                if let Some(id) = app_id {
                    map.insert("appId".into(), Value::String(id.clone()));
                }
                if let Some(name) = app_name {
                    map.insert("appName".into(), Value::String(name.clone()));
                }
                if let Some(target) = target {
                    map.insert("target".into(), Value::String(target.clone()));
                }
            }
            Action::QuitApp {
                app_id,
                app_name,
                force,
            } => {
                map.insert("action".into(), Value::String("quit_app".into()));
                map.insert("appId".into(), Value::String(app_id.clone()));
                map.insert("appName".into(), Value::String(app_name.clone()));
                map.insert("force".into(), Value::Bool(*force));
            }
            Action::ConfirmApp {
                intent,
                force,
                spoken,
                candidates,
            } => {
                map.insert("action".into(), Value::String("confirm_app".into()));
                map.insert("intent".into(), Value::String((*intent).into()));
                map.insert("force".into(), Value::Bool(*force));
                map.insert("spoken".into(), Value::String(spoken.clone()));
                map.insert(
                    "candidates".into(),
                    Value::Array(
                        candidates
                            .iter()
                            .map(|app| {
                                obj([
                                    ("id", Value::String(app.id.clone())),
                                    ("name", Value::String(app.name.clone())),
                                    ("running", Value::Bool(app.running)),
                                    ("background", Value::Bool(app.background)),
                                ])
                            })
                            .collect(),
                    ),
                );
            }
            Action::OpenUrl { url, site, query } => {
                map.insert("action".into(), Value::String("open_url".into()));
                map.insert("url".into(), Value::String(url.clone()));
                map.insert("site".into(), Value::String(site.clone()));
                map.insert("query".into(), Value::String(query.clone()));
            }
            Action::StartRecording => {
                map.insert("action".into(), Value::String("start_recording".into()));
            }
            Action::StopRecording => {
                map.insert("action".into(), Value::String("stop_recording".into()));
            }
            Action::StartAnnotation => {
                map.insert("action".into(), Value::String("start_annotation".into()));
            }
            Action::StopAnnotation => {
                map.insert("action".into(), Value::String("stop_annotation".into()));
            }
            Action::SendAnnotation { app_id, app_name, submit } => {
                map.insert("action".into(), Value::String("send_annotation".into()));
                map.insert("appId".into(), Value::String(app_id.clone()));
                map.insert("appName".into(), Value::String(app_name.clone()));
                map.insert("submit".into(), Value::Bool(*submit));
            }
            Action::CopyAnnotation => {
                map.insert("action".into(), Value::String("copy_annotation".into()));
            }
            Action::StopAction => {
                map.insert("action".into(), Value::String("stop_action".into()));
            }
            Action::StopListening => {
                map.insert("action".into(), Value::String("stop_listening".into()));
            }
            Action::Standby(request) => {
                map.insert("action".into(), Value::String("standby".into()));
                if let Some(first) = &request.first {
                    map.insert("first".into(), Value::String(first.clone()));
                }
            }
            Action::QuitHexpert => {
                map.insert("action".into(), Value::String("quit_hexpert".into()));
            }
            Action::Dictate { app, rest } => {
                map.insert("action".into(), Value::String("dictate".into()));
                if let Some(rest) = rest {
                    map.insert("rest".into(), Value::String(rest.clone()));
                }
                if let Some((id, name)) = app {
                    map.insert("appId".into(), Value::String(id.clone()));
                    map.insert("appName".into(), Value::String(name.clone()));
                }
            }
            Action::Scratch { rest } => {
                map.insert("action".into(), Value::String("scratch".into()));
                if let Some(rest) = rest {
                    map.insert("rest".into(), Value::String(rest.clone()));
                }
            }
            Action::Media(media) => {
                use crate::media::Command;
                map.insert("action".into(), Value::String("media".into()));
                let (command, amount) = match media.command {
                    Command::Next => ("next", None),
                    Command::Previous => ("previous", None),
                    Command::Play => ("play", None),
                    Command::Pause => ("pause", None),
                    Command::Mute => ("mute", None),
                    Command::Unmute => ("unmute", None),
                    Command::Change(points) => ("change_volume", Some(f64::from(points))),
                    Command::Set(percent) => ("set_volume", Some(f64::from(percent))),
                };
                map.insert("command".into(), Value::String(command.into()));
                if let Some(amount) = amount {
                    map.insert("amount".into(), Value::Number(amount));
                }
                if media.vague {
                    map.insert("vague".into(), Value::Bool(true));
                }
                if let Some(app) = &media.app {
                    map.insert("appId".into(), Value::String(app.id.clone()));
                    map.insert("appName".into(), Value::String(app.name.clone()));
                    map.insert("opens".into(), Value::Bool(media.opens));
                }
            }
            Action::Workspace(switch) => switch.write_to(&mut map),
            Action::Reply { text } => {
                map.insert("action".into(), Value::String("reply".into()));
                map.insert("text".into(), Value::String((*text).into()));
            }
            Action::Ignore => {
                map.insert("action".into(), Value::String("ignore".into()));
            }
            Action::Delegate => {
                map.insert("action".into(), Value::String("delegate".into()));
            }
        }
        Value::Object(map)
    }
}
