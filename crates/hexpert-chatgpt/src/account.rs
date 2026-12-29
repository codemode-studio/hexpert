//! Sign in with ChatGPT for local apps: https://developers.openai.com/siwc/token-sharing-open-source

use std::collections::HashMap;
use std::fs::{self, File, OpenOptions};
use std::io::{ErrorKind, Read, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use aws_lc_rs::{digest, rand, signature};
use base64::{Engine, engine::general_purpose::URL_SAFE_NO_PAD as BASE64};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use url::Url;

const PLAN_SCOPE: &str = "chatgpt.tokens.use.direct";
const SCOPES: &str = "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct";
const RESOURCE: &str = "https://api.openai.com/v1";
const RENEWAL_MARGIN: u64 = 600;
const CLOCK_SKEW: u64 = 60;

const SIGN_IN: &str = "Continue with ChatGPT in Settings to use this provider.";
const UNREACHABLE: &str = "Couldn’t reach ChatGPT. Check your connection and try again.";
const UNVERIFIED: &str = "ChatGPT’s sign-in couldn’t be verified. Try again.";

#[derive(Clone, Default, Serialize, Deserialize)]
struct Record {
    host_id: String,
    #[serde(default)]
    registration: Option<Registration>,
    #[serde(default)]
    tokens: Option<Tokens>,
}

/// The client OpenAI issued for one ChatGPT account and workspace. It outlives expired tokens.
#[derive(Clone, Serialize, Deserialize)]
struct Registration {
    client_id: String,
    subject: String,
    email: Option<String>,
    id_token: String,
}

#[derive(Clone, Serialize, Deserialize)]
struct Tokens {
    access: String,
    refresh: Option<String>,
    expires_at: u64,
    earliest_refresh_at: Option<u64>,
}

#[derive(Deserialize)]
struct TokenResponse {
    access_token: String,
    refresh_token: Option<String>,
    id_token: Option<String>,
    token_type: String,
    expires_in: u64,
    scope: String,
    earliest_refresh_at: Option<Value>,
}

#[derive(Deserialize)]
struct Endpoints {
    issuer: String,
    authorization_endpoint: String,
    token_endpoint: String,
    jwks_uri: String,
    revocation_endpoint: String,
}

#[derive(Debug, PartialEq)]
enum ExchangeError {
    Rejected,
    Unavailable,
}

struct Identity {
    subject: String,
    email: Option<String>,
}

pub struct Status {
    pub signed_in: bool,
    pub email: Option<String>,
}

pub struct Account {
    home: PathBuf,
    issuer: String,
    http: ureq::Agent,
}

impl Account {
    pub fn new(home: &Path) -> Self {
        Self::with_issuer(home, "https://auth.openai.com")
    }

    fn with_issuer(home: &Path, issuer: &str) -> Self {
        let http = ureq::Agent::config_builder()
            .http_status_as_error(false)
            .max_redirects(0)
            .timeout_global(Some(Duration::from_secs(20)))
            .build()
            .into();
        Self { home: home.into(), issuer: issuer.into(), http }
    }

    pub fn status(&self) -> Result<Status, String> {
        let record = self.read()?;
        Ok(Status {
            signed_in: record.tokens.is_some(),
            email: record.registration.and_then(|registration| registration.email),
        })
    }

    /// Hands `open` the page to show, then waits for the browser to come back.
    pub fn sign_in(&self, open: impl FnOnce(&str)) -> Result<Status, String> {
        let endpoints = self.discover()?;
        let (host_id, known) = self.begin()?;
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).map_err(|error| error.to_string())?;
        let port = listener.local_addr().map_err(|error| error.to_string())?.port();
        let redirect = format!("http://127.0.0.1:{port}/auth/callback");
        let (state, nonce, verifier) = (random(32)?, random(32)?, random(64)?);
        let challenge = BASE64.encode(digest::digest(&digest::SHA256, verifier.as_bytes()));

        let mut page = Url::parse(&endpoints.authorization_endpoint).map_err(|_| UNVERIFIED)?;
        {
            let mut query = page.query_pairs_mut();
            match &known {
                Some(registration) => {
                    query.append_pair("client_id", &registration.client_id);
                    query.append_pair("id_token_hint", &registration.id_token);
                    if let Some(email) = &registration.email {
                        query.append_pair("login_hint", email);
                    }
                }
                None => {
                    query.append_pair("client_id", "dynamic_agent_client");
                    query.append_pair("agent_name_hint", "Hexpert");
                }
            }
            for (key, value) in [
                ("ext_agent_host_id", host_id.as_str()),
                ("response_type", "code"),
                ("redirect_uri", &redirect),
                ("scope", SCOPES),
                ("resource", RESOURCE),
                ("state", &state),
                ("nonce", &nonce),
                ("code_challenge_method", "S256"),
                ("code_challenge", &challenge),
            ] {
                query.append_pair(key, value);
            }
        }
        open(page.as_str());

        let (answer, browser) = wait_for_callback(listener, state)?;
        let result = self.finish(&endpoints, answer, known, &redirect, &nonce, &verifier);
        respond(browser, 200, &callback_page(result.as_ref().err()));
        result
    }

    fn finish(
        &self,
        endpoints: &Endpoints,
        answer: HashMap<String, String>,
        known: Option<Registration>,
        redirect: &str,
        nonce: &str,
        verifier: &str,
    ) -> Result<Status, String> {
        if let Some(error) = answer.get("error") {
            return Err(match error.as_str() {
                "access_denied" => "You didn’t allow Hexpert to use ChatGPT.".into(),
                _ => "ChatGPT couldn’t complete the sign-in. Try again.".into(),
            });
        }
        let returned = answer.get("client_id");
        let client_id = match &known {
            Some(registration) if returned.is_none_or(|id| *id == registration.client_id) => &registration.client_id,
            None => returned.filter(|id| id.starts_with("oaiapp_")).ok_or(UNVERIFIED)?,
            Some(_) => return Err(UNVERIFIED.into()),
        };
        let code = answer.get("code").ok_or(UNVERIFIED)?;
        let response = self
            .exchange(
                endpoints,
                &[
                    ("grant_type", "authorization_code"),
                    ("client_id", client_id),
                    ("code", code),
                    ("code_verifier", verifier),
                    ("redirect_uri", redirect),
                    ("resource", RESOURCE),
                ],
            )
            .map_err(|error| match error {
                ExchangeError::Rejected => "ChatGPT didn’t accept the sign-in. Try again.",
                ExchangeError::Unavailable => UNREACHABLE,
            })?;
        let id_token = response.id_token.clone().ok_or(UNVERIFIED)?;
        let keys = self.get(&endpoints.jwks_uri)?;
        let identity = verify(&id_token, &keys, &endpoints.issuer, client_id, nonce, now()).ok_or(UNVERIFIED)?;
        if known.as_ref().is_some_and(|registration| registration.subject != identity.subject) {
            return Err("That’s a different ChatGPT account. Try again to connect it.".into());
        }
        let tokens = tokens(response).ok_or("Hexpert needs permission to use your ChatGPT plan. Try again and allow it.")?;
        let email = identity.email.clone();
        let _lock = self.lock()?;
        let mut record = self.read()?;
        record.registration =
            Some(Registration { client_id: client_id.clone(), subject: identity.subject, email: identity.email, id_token });
        record.tokens = Some(tokens);
        self.write(&record)?;
        Ok(Status { signed_in: true, email })
    }

    /// Codex runs this before requests, so renewals are serialized and an outage keeps a token that still works.
    pub fn access_token(&self) -> Result<String, String> {
        let _lock = self.lock()?;
        let mut record = self.read()?;
        let (Some(registration), Some(current)) = (&record.registration, &record.tokens) else {
            return Err(SIGN_IN.into());
        };
        let now = now();
        let valid = current.expires_at > now;
        if current.expires_at > now + RENEWAL_MARGIN || valid && current.earliest_refresh_at.is_some_and(|at| at > now) {
            return Ok(current.access.clone());
        }
        let renewed = match &current.refresh {
            Some(refresh) => self.discover().map_err(|_| ExchangeError::Unavailable).and_then(|endpoints| {
                self.exchange(
                    &endpoints,
                    &[
                        ("grant_type", "refresh_token"),
                        ("client_id", &registration.client_id),
                        ("refresh_token", refresh),
                        ("resource", RESOURCE),
                    ],
                )
            }),
            None => Err(ExchangeError::Rejected),
        };
        match renewed {
            Ok(response) => {
                let previous = current.refresh.clone();
                record.tokens = tokens(response).map(|tokens| Tokens { refresh: tokens.refresh.or(previous), ..tokens });
                self.write(&record)?;
                record.tokens.map(|tokens| tokens.access).ok_or(SIGN_IN.into())
            }
            Err(ExchangeError::Unavailable) if valid => Ok(current.access.clone()),
            Err(ExchangeError::Unavailable) => Err(UNREACHABLE.into()),
            Err(ExchangeError::Rejected) => {
                record.tokens = None;
                self.write(&record)?;
                Err(SIGN_IN.into())
            }
        }
    }

    /// Forgets the account even when ChatGPT can't be told, which the error then says.
    pub fn sign_out(&self) -> Result<(), String> {
        let _lock = self.lock()?;
        let record = self.read()?;
        self.write(&Record { host_id: record.host_id, ..Record::default() })?;
        let (Some(registration), Some(refresh)) = (record.registration, record.tokens.and_then(|tokens| tokens.refresh)) else {
            return Ok(());
        };
        let revoked = self.discover().is_ok_and(|endpoints| {
            self.http
                .post(&endpoints.revocation_endpoint)
                .send_form([
                    ("token", refresh.as_str()),
                    ("token_type_hint", "refresh_token"),
                    ("client_id", registration.client_id.as_str()),
                ])
                .is_ok_and(|response| response.status() == 200)
        });
        if revoked { Ok(()) } else { Err("Signed out here, but ChatGPT couldn’t confirm it. Disconnect Hexpert in ChatGPT’s settings.".into()) }
    }

    /// Takes the saved registration out until sign-in succeeds, so one OpenAI no longer accepts can't block the next try.
    fn begin(&self) -> Result<(String, Option<Registration>), String> {
        let _lock = self.lock()?;
        let mut record = self.read()?;
        if record.host_id.is_empty() {
            record.host_id = host_id()?;
        }
        let known = record.registration.take();
        record.tokens = None;
        self.write(&record)?;
        Ok((record.host_id, known))
    }

    fn discover(&self) -> Result<Endpoints, String> {
        let endpoints: Endpoints =
            serde_json::from_value(self.get(&format!("{}/.well-known/openid-configuration", self.issuer))?).map_err(|_| UNVERIFIED)?;
        let expected = Url::parse(&self.issuer).map_err(|_| UNVERIFIED)?.origin();
        let trusted = endpoints.issuer == self.issuer
            && [&endpoints.authorization_endpoint, &endpoints.token_endpoint, &endpoints.jwks_uri, &endpoints.revocation_endpoint]
                .into_iter()
                .all(|url| Url::parse(url).is_ok_and(|url| url.origin() == expected));
        if trusted { Ok(endpoints) } else { Err(UNVERIFIED.into()) }
    }

    fn get(&self, url: &str) -> Result<Value, String> {
        let mut response = self.http.get(url).call().map_err(|_| UNREACHABLE)?;
        if response.status() != 200 {
            return Err(UNREACHABLE.into());
        }
        response.body_mut().read_json().map_err(|_| UNREACHABLE.into())
    }

    fn exchange(&self, endpoints: &Endpoints, form: &[(&str, &str)]) -> Result<TokenResponse, ExchangeError> {
        let mut response = self
            .http
            .post(&endpoints.token_endpoint)
            .send_form(form.iter().copied())
            .map_err(|_| ExchangeError::Unavailable)?;
        if response.status() == 200 {
            return response.body_mut().read_json().map_err(|_| ExchangeError::Unavailable);
        }
        let body: Value = response.body_mut().read_json().unwrap_or_default();
        let rejected = [
            "invalid_grant", "invalid_client", "invalid_refresh_token", "token_expired", "refresh_token_expired",
            "refresh_token_invalidated", "refresh_token_reused",
        ];
        let code = body["error"].as_str().or(body["error"]["code"].as_str()).unwrap_or_default();
        Err(if rejected.contains(&code) { ExchangeError::Rejected } else { ExchangeError::Unavailable })
    }

    fn lock(&self) -> Result<File, String> {
        create_private_folder(&self.home)?;
        let file = private_file(&self.home.join("account.lock"))?;
        file.lock().map_err(|error| error.to_string())?;
        Ok(file)
    }

    fn read(&self) -> Result<Record, String> {
        match fs::read(self.home.join("account.json")) {
            Ok(data) => serde_json::from_slice(&data).map_err(|_| "The saved ChatGPT sign-in can’t be read.".into()),
            Err(error) if error.kind() == ErrorKind::NotFound => Ok(Record::default()),
            Err(error) => Err(error.to_string()),
        }
    }

    fn write(&self, record: &Record) -> Result<(), String> {
        let data = serde_json::to_vec(record).map_err(|error| error.to_string())?;
        write_private(&self.home.join("account.json"), &data)
    }
}

pub fn create_private_folder(path: &Path) -> Result<(), String> {
    fs::DirBuilder::new().recursive(true).mode(0o700).create(path).map_err(|error| error.to_string())
}

pub fn write_private(path: &Path, data: &[u8]) -> Result<(), String> {
    let staged = path.with_extension(format!("{}.tmp", std::process::id()));
    let saved = private_file(&staged)?.write_all(data).and_then(|()| fs::rename(&staged, path));
    saved.map_err(|error| {
        let _ = fs::remove_file(&staged);
        error.to_string()
    })
}

pub fn private_file(path: &Path) -> Result<File, String> {
    OpenOptions::new().write(true).create(true).truncate(true).mode(0o600).open(path).map_err(|error| error.to_string())
}

fn tokens(response: TokenResponse) -> Option<Tokens> {
    let shared = response.scope.split_whitespace().any(|scope| scope == PLAN_SCOPE);
    (shared && response.token_type.eq_ignore_ascii_case("bearer")).then(|| Tokens {
        access: response.access_token,
        refresh: response.refresh_token,
        expires_at: now() + response.expires_in,
        earliest_refresh_at: response.earliest_refresh_at.and_then(|at| at.as_f64()).map(|at| at as u64),
    })
}

fn verify(token: &str, keys: &Value, issuer: &str, client_id: &str, nonce: &str, now: u64) -> Option<Identity> {
    let (signed, signature) = token.rsplit_once('.')?;
    let (header, claims) = signed.split_once('.')?;
    let decode = |part: &str| serde_json::from_slice::<Value>(&BASE64.decode(part).ok()?).ok();
    let (header, claims) = (decode(header)?, decode(claims)?);
    if header["alg"] != "RS256" {
        return None;
    }
    let key = keys["keys"].as_array()?.iter().find(|key| key["kid"] == header["kid"] && key["kty"] == "RSA")?;
    let part = |name: &str| BASE64.decode(key[name].as_str()?).ok();
    signature::RsaPublicKeyComponents { n: part("n")?, e: part("e")? }
        .verify(&signature::RSA_PKCS1_2048_8192_SHA256, signed.as_bytes(), &BASE64.decode(signature).ok()?)
        .ok()?;
    let audience = &claims["aud"];
    let meant_for_us = audience == client_id || audience.as_array().is_some_and(|all| all.iter().any(|one| one == client_id));
    let valid = meant_for_us && claims["iss"] == issuer && claims["nonce"] == nonce && claims["exp"].as_f64()? as u64 + CLOCK_SKEW > now;
    valid.then_some(Identity { subject: claims["sub"].as_str()?.into(), email: claims["email"].as_str().map(Into::into) })
}

/// Browsers also open idle connections and ask for icons, so each request gets its own thread.
fn wait_for_callback(listener: TcpListener, state: String) -> Result<(HashMap<String, String>, TcpStream), String> {
    let (sender, receiver) = mpsc::channel();
    thread::spawn(move || {
        for stream in listener.incoming().flatten() {
            let (sender, state) = (sender.clone(), state.clone());
            thread::spawn(move || match read_callback(&stream) {
                Some(answer) if answer.get("state") == Some(&state) => {
                    let _ = sender.send((answer, stream));
                }
                _ => respond(stream, 404, "Not found"),
            });
        }
    });
    receiver.recv().map_err(|error| error.to_string())
}

fn read_callback(mut stream: &TcpStream) -> Option<HashMap<String, String>> {
    stream.set_read_timeout(Some(Duration::from_secs(5))).ok()?;
    let (mut request, mut chunk) = (Vec::new(), [0; 4096]);
    while !request.windows(4).any(|end| end == b"\r\n\r\n") && request.len() < 64 * 1024 {
        match stream.read(&mut chunk) {
            Ok(count) if count > 0 => request.extend_from_slice(&chunk[..count]),
            _ => return None,
        }
    }
    let target = std::str::from_utf8(&request).ok()?.strip_prefix("GET ")?.split(' ').next()?;
    let url = Url::parse("http://127.0.0.1").ok()?.join(target).ok()?;
    (url.path() == "/auth/callback").then(|| url.query_pairs().into_owned().collect())
}

fn respond(mut stream: TcpStream, status: u16, body: &str) {
    let _ = write!(
        stream,
        "HTTP/1.1 {status} \r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nCache-Control: no-store\r\n\
         Referrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\nConnection: close\r\n\r\n{body}",
        body.len()
    );
}

fn callback_page(error: Option<&String>) -> String {
    let (title, detail) = match error {
        None => ("Signed in", "Go back to Hexpert."),
        Some(error) => ("Couldn’t sign in", error.as_str()),
    };
    format!(
        "<!doctype html><meta name=viewport content=\"width=device-width\"><title>{title}</title>\
         <style>:root{{color-scheme:light dark}}body{{font:17px/1.5 system-ui;display:grid;place-content:center;min-height:90vh;\
         margin:0;padding:24px;text-align:center}}h1{{font-size:28px;margin:0}}p{{margin:8px 0 0;opacity:.7}}</style>\
         <h1>{title}</h1><p>{detail}</p>"
    )
}

fn random(bytes: usize) -> Result<String, String> {
    let mut data = vec![0; bytes];
    rand::fill(&mut data).map_err(|error| error.to_string())?;
    Ok(BASE64.encode(data))
}

fn host_id() -> Result<String, String> {
    let mut id = [0; 16];
    rand::fill(&mut id).map_err(|error| error.to_string())?;
    id[6] = id[6] & 0x0f | 0x40;
    id[8] = id[8] & 0x3f | 0x80;
    let hex: String = id.iter().map(|byte| format!("{byte:02x}")).collect();
    Ok(format!("urn:uuid:{}-{}-{}-{}-{}", &hex[..8], &hex[8..12], &hex[12..16], &hex[16..20], &hex[20..]))
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |time| time.as_secs())
}

#[cfg(test)]
mod tests;
