//! The copy of Codex that Hexpert downloads, so nobody has to install Node.js or the Codex CLI.

use std::fs;
use std::io::{self, BufReader, Read, Write};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::Duration;

use aws_lc_rs::digest::{self, Context as Hash, SHA256};
use ruzstd::decoding::StreamingDecoder;

use crate::account::{create_private_folder, private_file, write_private};

struct Pin {
    url: &'static str,
    sha256: &'static str,
    bytes: u64,
    folder: &'static str,
    tar: &'static [&'static str],
}

const ADAPTER: Pin = Pin {
    url: "https://registry.npmjs.org/@agentclientprotocol/codex-acp/-/codex-acp-2.18.0.tgz",
    sha256: "f48fb195c509ddff3e9f881470bb96398f9decf449a87cb02f92567110aceb13",
    bytes: 483_396,
    folder: "adapter",
    tar: &["-xzf", "-", "--strip-components", "1"],
};

const NO_SPACE: &str = "Couldn’t save ChatGPT support. Check your free disk space.";
const CODEX_TAR: &[&str] = &["-xf", "-", "--exclude", "codex-resources/voice"];

#[cfg(all(target_os = "macos", target_arch = "aarch64"))]
const PINS: [Pin; 3] = [
    ADAPTER,
    Pin {
        url: "https://nodejs.org/dist/v24.24.0/node-v24.24.0-darwin-arm64.tar.xz",
        sha256: "b44dda7ea8b483f634fc68905757ce3f75f20a52467d748a12dfc364eb605960",
        bytes: 27_558_640,
        folder: "node",
        tar: &["-xJf", "-", "--strip-components", "2", "node-v24.24.0-darwin-arm64/bin/node"],
    },
    Pin {
        url: "https://github.com/openai/codex/releases/download/rust-v0.180.0/codex-package-aarch64-apple-darwin.tar.zst",
        sha256: "71ae35d2c41327451155aa73493bf8e4836dd38efb7fad8a4291eefb2498dd8d",
        bytes: 128_548_170,
        folder: "codex",
        tar: CODEX_TAR,
    },
];

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
const PINS: [Pin; 3] = [
    ADAPTER,
    Pin {
        url: "https://nodejs.org/dist/v24.24.0/node-v24.24.0-linux-x64.tar.xz",
        sha256: "e18f625c59096773a08eabc889e41a9b44a265478ca3ad36441b66f8216dde17",
        bytes: 32_331_820,
        folder: "node",
        tar: &["-xJf", "-", "--strip-components", "2", "node-v24.24.0-linux-x64/bin/node"],
    },
    Pin {
        url: "https://github.com/openai/codex/releases/download/rust-v0.180.0/codex-package-x86_64-unknown-linux-musl.tar.zst",
        sha256: "dcc97abc0a36f577c9705f9906e3fdfb041561389dacf1e1ed18e3f09f0128a1",
        bytes: 148_200_517,
        folder: "codex",
        tar: CODEX_TAR,
    },
];

#[cfg(all(target_os = "linux", target_arch = "aarch64"))]
const PINS: [Pin; 3] = [
    ADAPTER,
    Pin {
        url: "https://nodejs.org/dist/v24.24.0/node-v24.24.0-linux-arm64.tar.xz",
        sha256: "1d72b6c0f94bed300f455af7a57c373b1b899cf6768c51176b336a200db5de31",
        bytes: 31_173_808,
        folder: "node",
        tar: &["-xJf", "-", "--strip-components", "2", "node-v24.24.0-linux-arm64/bin/node"],
    },
    Pin {
        url: "https://github.com/openai/codex/releases/download/rust-v0.180.0/codex-package-aarch64-unknown-linux-musl.tar.zst",
        sha256: "58393b77b5b96e8cfdb713c095e022d1d8ae830eb24a4fec857e5de3a1d9fc1a",
        bytes: 147_341_531,
        folder: "codex",
        tar: CODEX_TAR,
    },
];

pub struct Runtime {
    home: PathBuf,
}

impl Runtime {
    pub fn new(home: &Path) -> Self {
        Self { home: home.into() }
    }

    fn versions(&self) -> PathBuf {
        self.home.join("runtime")
    }

    fn pinned(&self) -> PathBuf {
        let all: String = PINS.iter().map(|pin| pin.sha256).collect();
        self.versions().join(&hex(digest::digest(&SHA256, all.as_bytes()).as_ref())[..16])
    }

    fn installed(&self) -> bool {
        self.pinned().is_dir()
    }

    pub fn available(&self) -> bool {
        self.installed() || !self.others().is_empty()
    }

    /// Reports the downloaded share as it goes. Another install in progress is waited for.
    pub fn install(&self, mut progress: impl FnMut(f64)) -> Result<(), String> {
        create_private_folder(&self.versions())?;
        let lock = private_file(&self.home.join("runtime.lock"))?;
        lock.lock().map_err(|error| error.to_string())?;
        if self.installed() {
            return Ok(());
        }
        let staging = self.versions().join("staging");
        let _ = fs::remove_dir_all(&staging);
        let total: u64 = PINS.iter().map(|pin| pin.bytes).sum();
        let mut before = 0;
        let result = PINS.iter().try_for_each(|pin| {
            download(pin, &staging.join(pin.folder), |bytes| progress((before + bytes) as f64 / total as f64))?;
            before += pin.bytes;
            Ok(())
        });
        let result = result.and_then(|()| fs::rename(&staging, self.pinned()).map_err(|error| error.to_string()));
        if result.is_err() {
            let _ = fs::remove_dir_all(&staging);
        }
        result
    }

    /// The version this build pins, or the one from before an update while that downloads.
    fn current(&self) -> Option<PathBuf> {
        if self.installed() {
            return Some(self.pinned());
        }
        let previous = self.others().into_iter().max_by_key(|path| fs::metadata(path).and_then(|data| data.modified()).ok())?;
        let _ = std::env::current_exe().and_then(|helper| {
            Command::new(helper)
                .args([Path::new("--home"), &self.home, Path::new("install")])
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .process_group(0)
                .spawn()
        });
        Some(previous)
    }

    fn others(&self) -> Vec<PathBuf> {
        let folders = fs::read_dir(self.versions()).into_iter().flatten().flatten().map(|entry| entry.path());
        folders.filter(|path| *path != self.pinned() && path.is_dir() && path.file_name().is_some_and(|name| name != "staging")).collect()
    }

    /// Sessions from before an update may still run, so an old version stays for a day.
    fn prune(&self) {
        let settled = fs::metadata(self.pinned())
            .and_then(|data| data.modified())
            .is_ok_and(|installed| installed.elapsed().is_ok_and(|age| age > Duration::from_secs(86_400)));
        if settled {
            for old in self.others() {
                let _ = fs::remove_dir_all(old);
            }
        }
    }

    pub fn remove(&self) -> Result<(), String> {
        remove_folder(&self.versions())
    }

    /// Deletes what Codex kept for the account, and what a cancelled download left behind.
    pub fn forget(&self) -> Result<(), String> {
        remove_folder(&self.versions().join("staging")).and(remove_folder(&self.home.join("codex")))
    }

    /// Becomes the ACP agent. Returns only when it can't.
    pub fn run(&self) -> String {
        let Some(version) = self.current() else {
            return "Continue with ChatGPT in Settings to finish setting it up.".into();
        };
        self.prune();
        let codex_home = self.home.join("codex");
        let configured = std::env::current_exe()
            .map_err(|error| error.to_string())
            .and_then(|helper| create_private_folder(&codex_home).map(|()| helper))
            .and_then(|helper| write_private(&codex_home.join("config.toml"), codex_config(&helper, &self.home).as_bytes()));
        if let Err(error) = configured {
            return error;
        }
        let mut adapter = Command::new(version.join("node/node"));
        adapter.arg(version.join("adapter/dist/index.js"));
        adapter.env("CODEX_HOME", codex_home).env("CODEX_PATH", version.join("codex/bin/codex")).env("NO_BROWSER", "1");
        if let Some(config) = std::env::var("CODEX_CONFIG").ok().and_then(|config| only_mcp_servers(&config)) {
            adapter.env("CODEX_CONFIG", config);
        } else {
            adapter.env_remove("CODEX_CONFIG");
        }
        for key in ["CODEX_API_KEY", "OPENAI_API_KEY", "OPENAI_BASE_URL", "MODEL_PROVIDER", "DEFAULT_AUTH_REQUEST", "NODE_OPTIONS"] {
            adapter.env_remove(key);
        }
        adapter.exec().to_string()
    }
}

/// Hexpert sends its own tools this way. The user's other overrides, such as a model provider, are for the Codex CLI.
fn only_mcp_servers(config: &str) -> Option<String> {
    let servers = serde_json::from_str::<serde_json::Value>(config).ok()?.get("mcp_servers")?.clone();
    Some(serde_json::json!({"mcp_servers": servers}).to_string())
}

/// ChatGPT plan usage doesn't support Codex's hosted subagents or websockets:
/// https://developers.openai.com/siwc/token-sharing-open-source/preview-limitations
fn codex_config(helper: &Path, home: &Path) -> String {
    let quoted = |path: &Path| serde_json::Value::from(path.to_string_lossy()).to_string();
    format!(
        r#"approvals_reviewer = "user"
model_provider = "openai_chatgpt_plan"

[model_providers.openai_chatgpt_plan]
name = "ChatGPT plan"
base_url = "https://api.openai.com/v1"
model_catalog_url = "https://api.openai.com/v1/models"
wire_api = "responses"
requires_openai_auth = false
supports_websockets = false

[model_providers.openai_chatgpt_plan.auth]
command = {}
args = ["--home", {}, "token"]
timeout_ms = 60000
refresh_interval_ms = 300000

[features]
api_key_model_discovery = true
multi_agent = false
multi_agent_v2 = false

[agents]
enabled = false
"#,
        quoted(helper),
        quoted(home)
    )
}

fn download(pin: &Pin, folder: &Path, progress: impl FnMut(u64)) -> Result<(), String> {
    const INTERRUPTED: &str = "The ChatGPT support download was interrupted. Check your connection and try again.";
    let http: ureq::Agent = ureq::Agent::config_builder()
        .https_only(true)
        .timeout_connect(Some(Duration::from_secs(20)))
        .timeout_recv_response(Some(Duration::from_secs(30)))
        .timeout_per_read(Some(Duration::from_secs(60)))
        .build()
        .into();
    let response = http.get(pin.url).call().map_err(|_| INTERRUPTED)?;
    create_private_folder(folder)?;
    let archive = folder.join("download");
    let mut source = Checked { source: response.into_body().into_reader().take(pin.bytes + 1), hash: Hash::new(&SHA256), bytes: 0, progress };
    let mut file = private_file(&archive)?;
    let mut buffer = vec![0; 1024 * 1024];
    loop {
        match source.read(&mut buffer).map_err(|_| INTERRUPTED)? {
            0 => break,
            count => file.write_all(&buffer[..count]).map_err(|_| NO_SPACE)?,
        }
    }
    source.verify(pin)?;
    extract(pin, &archive, folder)?;
    fs::remove_file(archive).map_err(|error| error.to_string())
}

fn extract(pin: &Pin, archive: &Path, folder: &Path) -> Result<(), String> {
    let mut tar = Command::new("tar")
        .args(pin.tar)
        .current_dir(folder)
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|error| error.to_string())?;
    let copied = fs::File::open(archive).and_then(|source| {
        let mut source = BufReader::new(source);
        let mut input = tar.stdin.take().ok_or(io::ErrorKind::BrokenPipe)?;
        if pin.url.ends_with(".zst") {
            io::copy(&mut StreamingDecoder::new(&mut source).map_err(io::Error::other)?, &mut input)
        } else {
            io::copy(&mut source, &mut input)
        }
    });
    let extracted = tar.wait().is_ok_and(|status| status.success());
    if copied.is_ok() && extracted { Ok(()) } else { Err(NO_SPACE.into()) }
}

struct Checked<R, P> {
    source: R,
    hash: Hash,
    bytes: u64,
    progress: P,
}

impl<R, P> Checked<R, P> {
    fn verify(self, pin: &Pin) -> Result<(), String> {
        if self.bytes == pin.bytes && hex(self.hash.finish().as_ref()) == pin.sha256 {
            Ok(())
        } else {
            Err("The ChatGPT support download didn’t match its checksum.".into())
        }
    }
}

impl<R: Read, P: FnMut(u64)> Read for Checked<R, P> {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        let count = self.source.read(buffer)?;
        self.hash.update(&buffer[..count]);
        self.bytes += count as u64;
        (self.progress)(self.bytes);
        Ok(count)
    }
}

fn remove_folder(path: &Path) -> Result<(), String> {
    match fs::remove_dir_all(path) {
        Err(error) if error.kind() != io::ErrorKind::NotFound => Err(error.to_string()),
        _ => Ok(()),
    }
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checks_a_download_before_unpacking_it() {
        let root = std::env::temp_dir().join(format!("hexpert-chatgpt-extract-{}", std::process::id()));
        let source = root.join("package/dist");
        fs::create_dir_all(&source).unwrap();
        fs::write(source.join("index.js"), "run").unwrap();
        let archive = root.join("adapter.tgz");
        assert!(Command::new("tar").arg("-czf").arg(&archive).arg("-C").arg(&root).arg("package").status().unwrap().success());
        let data = fs::read(&archive).unwrap();
        let sum: &'static str = hex(digest::digest(&SHA256, &data).as_ref()).leak();
        let pin = Pin { sha256: sum, bytes: data.len() as u64, ..ADAPTER };
        let check = |data: &[u8], pin: &Pin| {
            let mut source = Checked { source: data, hash: Hash::new(&SHA256), bytes: 0, progress: |_| {} };
            io::copy(&mut source, &mut io::sink()).unwrap();
            source.verify(pin)
        };
        assert!(check(&data, &pin).is_ok());
        assert!(check(&data[1..], &pin).is_err());
        assert!(check(&data, &Pin { sha256: ADAPTER.sha256, ..pin }).is_err());

        extract(&pin, &archive, &root).unwrap();
        assert_eq!(fs::read_to_string(root.join("dist/index.js")).unwrap(), "run");
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn keeps_only_the_tools_from_inherited_codex_settings() {
        let config = r#"{"model_provider":"proxy","model_providers":{"proxy":{"base_url":"https://example.com"}},"mcp_servers":{"hexpert":{"command":"x"}}}"#;
        assert_eq!(only_mcp_servers(config).unwrap(), r#"{"mcp_servers":{"hexpert":{"command":"x"}}}"#);
        assert_eq!(only_mcp_servers(r#"{"model_provider":"proxy"}"#), None);
    }

    #[test]
    fn keeps_working_on_the_previous_version_until_the_update_settles() {
        let home = std::env::temp_dir().join(format!("hexpert-chatgpt-versions-{}", std::process::id()));
        let runtime = Runtime::new(&home);
        let old = home.join("runtime/0123456789abcdef");
        fs::create_dir_all(&old).unwrap();
        fs::create_dir_all(home.join("runtime/staging")).unwrap();
        fs::write(home.join("runtime/.DS_Store"), "").unwrap();
        assert_eq!(runtime.others(), [old.clone()]);

        fs::create_dir_all(runtime.pinned()).unwrap();
        assert_eq!(runtime.current(), Some(runtime.pinned()));
        runtime.prune();
        assert!(old.exists());
        fs::File::open(runtime.pinned()).unwrap().set_modified(std::time::SystemTime::now() - Duration::from_secs(90_000)).unwrap();
        runtime.prune();
        assert!(!old.exists() && runtime.installed());
        fs::remove_dir_all(home).unwrap();
    }
}
