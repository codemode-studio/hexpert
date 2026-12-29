use std::collections::VecDeque;
use std::sync::{Arc, Mutex};

use aws_lc_rs::rsa::{KeyPair, KeySize};
use aws_lc_rs::signature::KeyPair as _;
use serde_json::json;

use super::*;

const ALL: &str = "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct";

struct OpenAI {
    issuer: String,
    key: KeyPair,
    /// What the token endpoint answers next, and the forms it received.
    answers: Mutex<VecDeque<(u16, Value)>>,
    forms: Mutex<Vec<HashMap<String, String>>>,
}

impl OpenAI {
    fn start() -> Arc<Self> {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let server = Arc::new(Self {
            issuer: format!("http://{}", listener.local_addr().unwrap()),
            key: KeyPair::generate(KeySize::Rsa2048).unwrap(),
            answers: Mutex::default(),
            forms: Mutex::default(),
        });
        let serving = server.clone();
        thread::spawn(move || listener.incoming().flatten().for_each(|stream| serving.serve(stream)));
        server
    }

    fn serve(&self, mut stream: TcpStream) {
        let mut data = Vec::new();
        let (head, body) = loop {
            let mut chunk = [0; 4096];
            let count = stream.read(&mut chunk).unwrap();
            data.extend_from_slice(&chunk[..count]);
            let text = String::from_utf8_lossy(&data).into_owned();
            let Some((head, body)) = text.split_once("\r\n\r\n") else { continue };
            let length = head.lines().find_map(|line| line.to_lowercase().strip_prefix("content-length: ")?.parse().ok());
            if body.len() >= length.unwrap_or(0) {
                break (head.to_owned(), body.to_owned());
            }
        };
        let url = |path: &str| format!("{}{path}", self.issuer);
        let public = self.key.public_key();
        let (status, answer) = match head.split(' ').nth(1).unwrap() {
            "/.well-known/openid-configuration" => (200, json!({
                "issuer": self.issuer, "authorization_endpoint": url("/authorize"), "token_endpoint": url("/token"),
                "jwks_uri": url("/jwks"), "revocation_endpoint": url("/revoke"),
            })),
            "/jwks" => (200, json!({"keys": [{
                "kid": "one", "kty": "RSA", "n": BASE64.encode(public.modulus().big_endian_without_leading_zero()),
                "e": BASE64.encode(public.exponent().big_endian_without_leading_zero()),
            }]})),
            _ => {
                self.forms.lock().unwrap().push(url::form_urlencoded::parse(body.as_bytes()).into_owned().collect());
                self.answers.lock().unwrap().pop_front().unwrap_or((500, json!({})))
            }
        };
        let answer = answer.to_string();
        write!(stream, "HTTP/1.1 {status} \r\nContent-Length: {}\r\nConnection: close\r\n\r\n{answer}", answer.len()).unwrap();
    }

    fn id_token(&self, claims: Value) -> String {
        let signed = format!("{}.{}", BASE64.encode(r#"{"alg":"RS256","kid":"one"}"#), BASE64.encode(claims.to_string()));
        let mut signature = vec![0; self.key.public_modulus_len()];
        self.key.sign(&signature::RSA_PKCS1_SHA256, &rand::SystemRandom::new(), signed.as_bytes(), &mut signature).unwrap();
        format!("{signed}.{}", BASE64.encode(signature))
    }

    /// Plays the browser: approves as `subject` and follows the redirect back.
    fn approve(&self, page: &str, subject: &str, scope: &str, change: impl FnOnce(&mut Value)) {
        let query: HashMap<String, String> = Url::parse(page).unwrap().query_pairs().into_owned().collect();
        let mut claims = json!({
            "iss": self.issuer, "aud": "oaiapp_1", "sub": subject, "email": "ana@example.com", "nonce": query["nonce"], "exp": now() + 60,
        });
        change(&mut claims);
        self.answer(200, json!({
            "access_token": "first", "refresh_token": "refresh-1", "id_token": self.id_token(claims), "token_type": "Bearer",
            "expires_in": 3600, "scope": scope,
        }));
        let redirect = query["redirect_uri"].clone();
        let state = query["state"].clone();
        thread::spawn(move || {
            let visit = |query: &str| ureq::get(format!("{redirect}?{query}")).call().map(|response| response.status().as_u16());
            assert!(visit("code=stolen&state=wrong&client_id=oaiapp_1").is_err());
            assert_eq!(visit(&format!("code=good&state={state}&client_id=oaiapp_1")).unwrap(), 200);
        });
    }

    fn answer(&self, status: u16, body: Value) {
        self.answers.lock().unwrap().push_back((status, body));
    }

    fn last_form(&self) -> HashMap<String, String> {
        self.forms.lock().unwrap().last().unwrap().clone()
    }
}

struct Home(PathBuf);

impl Home {
    fn new(name: &str) -> Self {
        Self(std::env::temp_dir().join(format!("hexpert-chatgpt-{name}-{}", std::process::id())))
    }
}

impl Drop for Home {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn expire(account: &Account, by: i64) {
    let mut record = account.read().unwrap();
    record.tokens.as_mut().unwrap().expires_at = now().saturating_add_signed(by);
    account.write(&record).unwrap();
}

#[test]
fn signs_in_renews_and_signs_out() {
    let (openai, home) = (OpenAI::start(), Home::new("session"));
    let account = Account::with_issuer(&home.0, &openai.issuer);
    assert_eq!(account.access_token(), Err(SIGN_IN.into()));

    let mut opened = String::new();
    let status = account.sign_in(|page| {
        opened = page.into();
        openai.approve(page, "ana", ALL, |_| {});
    });
    assert_eq!(status.unwrap().email.as_deref(), Some("ana@example.com"));
    assert!(opened.contains("client_id=dynamic_agent_client&agent_name_hint=Hexpert"));
    let form = openai.last_form();
    let challenge = BASE64.encode(digest::digest(&digest::SHA256, form["code_verifier"].as_bytes()));
    assert!(opened.contains(&format!("code_challenge={challenge}")));
    assert_eq!((form["code"].as_str(), form["client_id"].as_str()), ("good", "oaiapp_1"));
    assert_eq!(account.access_token().unwrap(), "first");
    use std::os::unix::fs::PermissionsExt;
    assert_eq!(fs::metadata(home.0.join("account.json")).unwrap().permissions().mode() & 0o777, 0o600);

    expire(&account, 300);
    openai.answer(503, json!({}));
    assert_eq!(account.access_token().unwrap(), "first", "an outage keeps a token that still works");
    openai.answer(200, json!({
        "access_token": "second", "refresh_token": "refresh-2", "token_type": "Bearer", "expires_in": 3600, "scope": ALL,
    }));
    assert_eq!(account.access_token().unwrap(), "second");
    assert_eq!(openai.last_form()["refresh_token"], "refresh-1");

    expire(&account, -1);
    openai.answer(503, json!({}));
    assert_eq!(account.access_token(), Err(UNREACHABLE.into()));
    assert!(account.status().unwrap().signed_in, "an outage doesn't sign out");
    expire(&account, 300);
    openai.answer(400, json!({"error": "invalid_grant"}));
    assert_eq!(account.access_token(), Err(SIGN_IN.into()));
    assert_eq!(openai.last_form()["refresh_token"], "refresh-2");
    assert!(!account.status().unwrap().signed_in);

    let host = account.read().unwrap().host_id;
    account.sign_in(|page| {
        opened = page.into();
        openai.approve(page, "ana", ALL, |_| {});
    }).unwrap();
    assert!(opened.contains("client_id=oaiapp_1&id_token_hint=") && !opened.contains("agent_name_hint"));
    openai.answer(200, json!({}));
    account.sign_out().unwrap();
    assert_eq!(openai.last_form()["token"], "refresh-1");
    let record = account.read().unwrap();
    assert!(record.registration.is_none() && record.tokens.is_none() && record.host_id == host);
}

#[test]
fn rejects_sign_ins_it_cannot_trust() {
    let (openai, home) = (OpenAI::start(), Home::new("untrusted"));
    let account = Account::with_issuer(&home.0, &openai.issuer);
    let changes: [fn(&mut Value); 4] = [
        |claims| claims["nonce"] = json!("replayed"),
        |claims| claims["aud"] = json!("another-app"),
        |claims| claims["iss"] = json!("https://example.com"),
        |claims| claims["exp"] = json!(now() - 3600),
    ];
    for change in changes {
        assert_eq!(account.sign_in(|page| openai.approve(page, "ana", ALL, change)).err().unwrap(), UNVERIFIED);
    }
    let without_plan = account.sign_in(|page| openai.approve(page, "ana", "openid email", |_| {}));
    assert!(without_plan.err().unwrap().contains("ChatGPT plan"));
    assert!(!account.status().unwrap().signed_in);

    let token = openai.id_token(json!({"iss": openai.issuer, "aud": "a", "sub": "ana", "nonce": "n", "exp": now() + 60}));
    let keys = account.get(&format!("{}/jwks", openai.issuer)).unwrap();
    assert!(verify(&token, &keys, &openai.issuer, "a", "n", now()).is_some());
    let (signed, signature) = token.rsplit_once('.').unwrap();
    let forged = BASE64.encode(json!({"iss": openai.issuer, "aud": "a", "sub": "eve", "nonce": "n", "exp": now() + 60}).to_string());
    let forged = format!("{}.{forged}.{signature}", signed.split_once('.').unwrap().0);
    assert!(verify(&forged, &keys, &openai.issuer, "a", "n", now()).is_none());
}
