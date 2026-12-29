mod account;
mod runtime;

use std::io::{self, BufRead, Read, Write};
use std::path::PathBuf;
use std::process::{ExitCode, exit};
use std::thread;

use account::Account;
use runtime::Runtime;
use serde_json::{Value, json};

const USAGE: &str = "usage: hexpert-chatgpt [--home <folder>] status|sign-in|sign-out|remove|install|token|agent";

fn main() -> ExitCode {
    let mut args: Vec<_> = std::env::args_os().skip(1).collect();
    let home = if args.len() > 1 && args[0] == "--home" { args.drain(..2).nth(1).map(PathBuf::from) } else { default_home() };
    let (Some(home), [command]) = (home, args.as_slice()) else {
        eprintln!("{USAGE}");
        return ExitCode::from(2);
    };
    let (account, runtime) = (Account::new(&home), Runtime::new(&home));
    let result = match command.to_str() {
        Some("status") => account.status().map(|status| {
            emit(json!({"event": "status", "signedIn": status.signed_in && runtime.available(), "email": status.email}));
        }),
        Some("sign-in") => sign_in(&account, &runtime),
        Some("sign-out") => account.sign_out().and(runtime.forget()),
        Some("remove") => account.sign_out().and(runtime.forget()).and(runtime.remove()),
        Some("install") => runtime.install(|_| {}),
        Some("token") => account.access_token().map(|token| println!("{token}")),
        Some("agent") => {
            let problem = account.access_token().err().unwrap_or_else(|| runtime.run());
            refuse(&problem);
            Err(problem)
        }
        _ => Err(USAGE.into()),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(problem) if matches!(command.to_str(), Some("install" | "token" | "agent")) => {
            eprintln!("{problem}");
            ExitCode::FAILURE
        }
        Err(problem) => fail(&problem),
    }
}

fn fail(problem: &str) -> ! {
    emit(json!({"event": "failed", "message": problem}));
    exit(1)
}

/// Downloads Codex while the user is in the browser. Closing our input cancels both.
fn sign_in(account: &Account, runtime: &Runtime) -> Result<(), String> {
    thread::spawn(|| {
        let _ = io::copy(&mut io::stdin().lock(), &mut io::sink());
        exit(1);
    });
    let already = account.access_token().is_ok();
    thread::scope(|scope| {
        let installed = scope.spawn(|| {
            let mut shown = -1;
            runtime.install(|fraction| {
                let percent = (fraction * 100.0) as i32;
                if percent > shown {
                    shown = percent;
                    emit(json!({"event": "progress", "percent": percent}));
                }
            })
        });
        let signed_in = if already { account.status() } else { account.sign_in(|url| emit(json!({"event": "open", "url": url}))) };
        let status = signed_in.unwrap_or_else(|problem| fail(&problem));
        emit(json!({"event": "authorized", "email": status.email}));
        installed.join().map_err(|_| "Couldn’t set up ChatGPT support.")??;
        emit(json!({"event": "status", "signedIn": true, "email": status.email}));
        Ok(())
    })
}

/// Answers the client's first request with the problem, so it shows the reason instead of a stopped process.
fn refuse(problem: &str) {
    let mut line = String::new();
    let _ = io::stdin().lock().take(1024 * 1024).read_line(&mut line);
    if let Ok(request) = serde_json::from_str::<Value>(&line) {
        emit(json!({"jsonrpc": "2.0", "id": request["id"], "error": {"code": -32000, "message": problem}}));
    }
}

fn emit(value: Value) {
    let mut output = io::stdout().lock();
    let _ = writeln!(output, "{value}").and_then(|()| output.flush());
}

/// Outside `providers/`, whose folders agents may write to.
fn default_home() -> Option<PathBuf> {
    let folder = |key| std::env::var_os(key).map(PathBuf::from).filter(|path| path.is_absolute());
    if cfg!(target_os = "macos") {
        let home = folder("CFFIXED_USER_HOME").or_else(|| folder("HOME"))?;
        Some(home.join("Library/Application Support/Hexpert/chatgpt"))
    } else {
        let data = folder("XDG_DATA_HOME").or_else(|| Some(folder("HOME")?.join(".local/share")))?;
        Some(data.join("hexpert/chatgpt"))
    }
}
