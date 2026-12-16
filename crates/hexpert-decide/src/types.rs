use crate::json::{Value, obj};

#[derive(Debug, Clone, PartialEq)]
pub struct AppInfo {
    pub id: String,
    pub name: String,
    pub running: bool,
    pub background: bool,
}

impl AppInfo {
    pub fn from_json(v: &Value) -> Option<Self> {
        Some(Self {
            id: v.get("id")?.as_str()?.to_string(),
            name: v.get("name")?.as_str()?.to_string(),
            running: v.get("running").and_then(Value::as_bool).unwrap_or(false),
            background: v.get("background").and_then(Value::as_bool).unwrap_or(false),
        })
    }
}

#[derive(Debug, Clone)]
pub struct DecideRequest {
    pub text: String,
    pub apps: Vec<AppInfo>,
    pub recording_active: bool,
    pub meetings_enabled: bool,
}

impl DecideRequest {
    pub fn from_json(v: &Value) -> Result<Self, String> {
        let text = v
            .get("text")
            .and_then(Value::as_str)
            .ok_or("missing text")?
            .to_string();
        let apps = v
            .get("apps")
            .and_then(Value::as_array)
            .map(|items| items.iter().filter_map(AppInfo::from_json).collect())
            .unwrap_or_default();
        let recording_active = v
            .get("recordingActive")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let meetings_enabled = v
            .get("meetingsEnabled")
            .and_then(Value::as_bool)
            .unwrap_or(true);
        Ok(Self {
            text,
            apps,
            recording_active,
            meetings_enabled,
        })
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum Action {
    OpenApp {
        app_id: String,
        app_name: String,
    },
    QuitApp {
        app_id: String,
        app_name: String,
        force: bool,
    },
    StartRecording,
    StopRecording,
    Ignore,
    Delegate,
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
            Action::OpenApp { app_id, app_name } => {
                map.insert("action".into(), Value::String("open_app".into()));
                map.insert("appId".into(), Value::String(app_id.clone()));
                map.insert("appName".into(), Value::String(app_name.clone()));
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
            Action::StartRecording => {
                map.insert("action".into(), Value::String("start_recording".into()));
            }
            Action::StopRecording => {
                map.insert("action".into(), Value::String("stop_recording".into()));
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
