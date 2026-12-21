use crate::json::{Value, obj};
use crate::rules::{normalize, strip_leading_polite};
use crate::types::DecideRequest;

#[derive(Debug, Clone, PartialEq)]
pub struct Plan {
    pub app: String,
    pub intent: &'static str,
    pub argument: String,
    pub destination: Option<String>,
}

impl Plan {
    pub fn candidate(req: &DecideRequest) -> Option<Self> {
        if !req.computer_use_allowed || req.batch_apps.is_empty() || req.assistant_busy {
            return None;
        }
        let raw = req.text.trim();
        let raw = raw.strip_suffix('?').unwrap_or(raw);
        let mut quoted = raw.split(['"', '“', '”']);
        let prefix = quoted.next()?;
        let literal = quoted.next();
        let suffix = if literal.is_some() { quoted.next()? } else { "" };
        if quoted.next().is_some() || prefix.contains(['?', '!', ';', ':']) {
            return None;
        }
        let expanded = expand_symbols(prefix);
        let normalized = normalize(&expanded);
        let command = strip_leading_polite(&normalized);
        let command = command.strip_suffix(" please").unwrap_or(command);
        let mut targets = req
            .batch_apps
            .iter()
            .filter_map(|(id, role)| {
                let app = req.apps.iter().find(|a| a.id == *id)?;
                let (start, end) = find_name(command, &app.name)?;
                Some((start, id, role, &command[start..end]))
            })
            .collect::<Vec<_>>();
        targets.sort_by_key(|t| t.0);
        let (at, app, role, name) = *targets.first()?;
        let mut command = command.to_owned();
        command.replace_range(at..at + name.len(), "@");
        let words = command.split_whitespace().collect::<Vec<_>>();
        let mut destination = None;
        let (intent, argument) = if let Some(text) = literal {
            if targets.len() != 1 || role != "editor" || !document(&words) {
                return None;
            }
            if text.is_empty() || text.trim() != text || text.len() > 900 || text.contains(char::is_control) {
                return None;
            }
            let tail = normalize(suffix);
            let argument = match tail.as_str() {
                "" | "keep the capitalization as it is" => text.into(),
                "in uppercase" => text.to_uppercase(),
                "in lowercase" => text.to_lowercase(),
                _ => return None,
            };
            ("document", argument)
        } else if let Some(text) = dictated(prefix, &words).filter(|_| targets.len() == 1 && role == "editor") {
            if text.len() > 900 || text.contains(char::is_control) {
                return None;
            }
            ("document", text.into())
        } else {
            if raw.contains(['-', '−', '%'])
                || raw.as_bytes().windows(2).any(|w| matches!(w[0], b'.' | b',') && w[1].is_ascii_digit())
            {
                return None;
            }
            match role.as_str() {
                "viewer" | "zoom" if targets.len() == 1 => view_action(words, role == "viewer")?,
                "calculator" if targets.len() <= 2 => {
                    let expression = if let Some((_, id, role, name)) = targets.get(1) {
                        if *role != "editor" {
                            return None;
                        }
                        destination = Some((*id).clone());
                        before_transfer(&command, name)?
                    } else {
                        &command
                    };
                    let expression = arithmetic(expression)?;
                    let extra_steps = if destination.is_some() { 4 } else { 0 };
                    if expression.len() + 4 + extra_steps > 11 {
                        return None;
                    }
                    (if destination.is_some() { "transfer" } else { "calculate" }, expression)
                }
                _ => return None,
            }
        };
        Some(Self { app: app.clone(), intent, argument, destination })
    }

    pub fn payload(&self, text: &str) -> Value {
        let criteria = if self.destination.is_some() {
            obj([
                ("transfer", Value::String("Calculate a value and put just the result into a new document".into())),
                ("document", Value::String("Compose a note or explanatory text".into())),
                ("none", Value::String("Other request, question or cancellation".into())),
            ])
        } else {
            obj([
                ("document", Value::String("Create new document and insert specified text".into())),
                ("calculate", Value::String("Perform arithmetic using an app".into())),
                ("zoom_in", Value::String("Zoom in".into())),
                ("zoom_out", Value::String("Zoom out".into())),
                ("rotate_left", Value::String("Rotate left".into())),
                ("rotate_right", Value::String("Rotate right".into())),
                ("none", Value::String("Other, unclear, cancellation or just asking a question".into())),
            ])
        };
        obj([
            ("state", Value::String(text.to_owned())),
            (
                "questions",
                obj([(
                    "plan",
                    obj([
                        ("type", Value::String("choice".into())),
                        ("instructions", Value::String("Which desktop operation is the user requesting now?".into())),
                        ("criteria", criteria),
                    ]),
                )]),
            ),
        ])
    }
}

fn view_action(mut words: Vec<&str>, rotate: bool) -> Option<(&'static str, String)> {
    match words.as_slice() {
        ["in", "@", ..] => {
            words.drain(..2);
        }
        ["switch", "to", "@", "and", ..] => {
            words.drain(..4);
        }
        [.., "in", "@"] => words.truncate(words.len() - 2),
        _ => {
            let i = words.windows(2).position(|w| w == ["in", "@"])?;
            words.drain(i..i + 2);
        }
    }
    let count = match words.as_slice() {
        [.., "twice", "to", "the", "left" | "right"] => {
            let i = words.len() - 4;
            words.remove(i);
            2
        }
        [.., "twice"] => {
            words.pop();
            2
        }
        [.., "once"] => {
            words.pop();
            1
        }
        [.., n, "times"] => {
            let n = number(n)?;
            words.truncate(words.len() - 2);
            n
        }
        _ => 1,
    };
    if !(1..=4).contains(&count) {
        return None;
    }
    let intent = match words.as_slice() {
        ["zoom", "in"] => "zoom_in",
        ["zoom", "out"] => "zoom_out",
        ["rotate", rest @ ..] if rotate => {
            let rest = rest
                .strip_prefix(&["this", "page"])
                .or_else(|| rest.strip_prefix(&["the", "current", "page"]))
                .unwrap_or(rest);
            match rest.strip_prefix(&["to", "the"]).unwrap_or(rest) {
                ["left"] => "rotate_left",
                ["right"] => "rotate_right",
                _ => return None,
            }
        }
        _ => return None,
    };
    Some((intent, count.to_string()))
}

fn find_name(command: &str, app_name: &str) -> Option<(usize, usize)> {
    let name = normalize(app_name).replace(' ', "");
    if name.is_empty() {
        return None;
    }
    let words = command.split(' ').scan(0, |at, word| {
        let start = *at;
        *at += word.len() + 1;
        Some((start, word))
    });
    let words = words.collect::<Vec<_>>();
    (0..words.len()).find_map(|i| {
        let mut joined = String::new();
        for &(start, word) in &words[i..] {
            joined.push_str(word);
            if !name.starts_with(&joined) {
                return None;
            }
            if joined == name {
                return Some((words[i].0, start + word.len()));
            }
        }
        None
    })
}

fn expand_symbols(prefix: &str) -> String {
    let mut expression = prefix.trim().trim_end_matches(['.', '?']).to_lowercase();
    for (op, word) in
        [("+", " plus "), ("*", " times "), ("×", " times "), ("/", " divided by "), ("÷", " divided by ")]
    {
        expression = expression.replace(op, word);
    }
    let mut expanded = String::new();
    for (i, c) in expression.char_indices() {
        if c == 'x'
            && expression[..i].ends_with(|v: char| v.is_ascii_digit())
            && expression[i + 1..].starts_with(|v: char| v.is_ascii_digit())
        {
            expanded.push_str(" times ");
        } else {
            expanded.push(c);
        }
    }
    expanded
}

fn before_transfer<'a>(line: &'a str, name: &str) -> Option<&'a str> {
    let left = line
        .strip_suffix(&format!(" document in {name}"))
        .or_else(|| line.strip_suffix(&format!(" {name} document")))?;
    let left = left.strip_suffix(" a new")?;
    let left = left.strip_suffix(" into").or_else(|| left.strip_suffix(" in"))?;
    let left = left.strip_suffix(" just the result").or_else(|| left.strip_suffix(" just that number"))?;
    let left = left.strip_suffix(" put").or_else(|| left.strip_suffix(" write"))?;
    let left = left.strip_suffix(" then").unwrap_or(left);
    Some(left.strip_suffix(" and").unwrap_or(left))
}

fn arithmetic(line: &str) -> Option<String> {
    let expr = line
        .strip_prefix("use @ to ")
        .or_else(|| line.strip_prefix("use @ for "))
        .or_else(|| line.strip_prefix("in @ "))
        .or_else(|| line.strip_prefix("on @ "))
        .or_else(|| line.strip_suffix(" on @"))
        .or_else(|| line.strip_suffix(" in @"))
        .or_else(|| line.strip_suffix(" using @"))?;
    let expr = expr.strip_prefix("calculate ").unwrap_or(expr);
    let parts = expr.split_whitespace().collect::<Vec<_>>();
    let (a, op, b) = match parts.as_slice() {
        [a, "plus", b] | ["add", a, "and", b] => (a, "+", b),
        [a, "minus", b] | ["subtract", b, "from", a] | ["take", b, "away", "from", a] => (a, "-", b),
        [a, "times" | "x", b] | ["multiply", a, "by", b] => (a, "*", b),
        [a, "divided", "by", b] | ["divide", a, "by", b] => (a, "/", b),
        _ => return None,
    };
    let (a, b) = (number(a)?, number(b)?);
    if op == "/" && (b == 0 || a % b != 0) {
        return None;
    }
    Some(format!("{a}{op}{b}"))
}

fn document(words: &[&str]) -> bool {
    let rest = match words {
        ["in", "a", "new" | "fresh", "@", "document", rest @ ..] => rest,
        ["crie" | "criar", "um", "novo", "documento", "no", "@", "e", "escreva", "exatamente"] => return true,
        _ => {
            let (prefix, words) = match words {
                ["in", "@", rest @ ..] => (true, rest),
                _ => (false, words),
            };
            let ["start" | "make" | "create", "a", "new" | "fresh", rest @ ..] = words else {
                return false;
            };
            let rest = match (prefix, rest) {
                (true, ["document", rest @ ..])
                | (false, ["@", "document", rest @ ..])
                | (false, ["document", "in", "@", rest @ ..]) => rest,
                _ => return false,
            };
            match rest {
                ["that", "says"] | ["with", "the", "text"] => return true,
                ["and", rest @ ..] => rest,
                _ => return false,
            }
        }
    };
    literal_verb(rest)
}

/// Unquoted text after a new-document command, as speech never carries quotes; a second clause makes it ambiguous.
fn dictated<'a>(prefix: &'a str, words: &[&str]) -> Option<&'a str> {
    let start = (1..words.len()).rev().find(|&k| document(&words[..k]))?;
    let spoken = &words[start..];
    let line = prefix.trim().trim_end_matches('.');
    let starts = line
        .char_indices()
        .filter(|&(i, c)| c.is_alphanumeric() && !line[..i].ends_with(char::is_alphanumeric))
        .map(|(i, _)| i)
        .collect::<Vec<_>>();
    let text = &line[*starts.get(starts.len().checked_sub(spoken.len())?)?..];
    if normalize(text) != spoken.join(" ") || text.contains([',', ';', ':', '!', '?']) || spoken.contains(&"then") {
        return None;
    }
    Some(text)
}

fn literal_verb(words: &[&str]) -> bool {
    matches!(
        words,
        ["write" | "type" | "enter"] | ["write" | "type" | "enter", "exactly"] | ["write" | "type", "the", "word"]
    )
}

fn number(s: &str) -> Option<u32> {
    if s.bytes().all(|b| b.is_ascii_digit()) {
        return s.parse().ok();
    }
    ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven", "twelve"]
        .iter()
        .position(|w| *w == s)
        .map(|n| n as u32)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::types::AppInfo;

    fn request(text: &str) -> DecideRequest {
        let mut req = DecideRequest { text: text.into(), computer_use_allowed: true, ..Default::default() };
        for (name, role) in [("Viewer", "viewer"), ("Calc", "calculator"), ("Writer", "editor")] {
            let id = format!("test.{name}");
            req.apps.push(AppInfo { id: id.clone(), name: name.into(), running: true, background: false, aliases: vec![] });
            req.batch_apps.push((id, role.into()));
        }
        req
    }

    #[test]
    fn binds_complete_requests_to_advertised_apps() {
        for (command, intent, argument) in [
            ("In Writer, create a new document and type “Café at 5”", "document", "Café at 5"),
            ("In a new Writer document, type Hello.", "document", "Hello"),
            ("In a new Writer document, type the word Café", "document", "Café"),
            ("Zoom out three times in Viewer", "zoom_out", "3"),
            ("In Calc, subtract 2 from 13", "calculate", "13-2"),
            ("Calculate 8x6 on Calc", "calculate", "8*6"),
            ("Use Calc for 3 plus 5 then put just the result in a new Writer document", "transfer", "3+5"),
        ] {
            let plan = Plan::candidate(&request(command)).unwrap_or_else(|| panic!("{command}"));
            assert_eq!((plan.intent, plan.argument.as_str()), (intent, argument));
            assert_eq!(plan.destination.as_deref(), (intent == "transfer").then_some("test.Writer"));
        }
        for (command, argument) in [
            ("Create a new text edit document and type “Hi”", "Hi"),
            ("In a new text edit document, type hello.", "hello"),
            ("Use Calc for 3 plus 5 then put just the result in a new text edit document", "3+5"),
        ] {
            let mut req = request(command);
            req.apps[2].name = "TextEdit".into();
            assert_eq!(Plan::candidate(&req).map(|plan| plan.argument), Some(argument.into()), "{command}");
        }
        let mut req = request("In Viewer, zoom in twice");
        req.computer_use_allowed = false;
        assert!(Plan::candidate(&req).is_none());
        req.computer_use_allowed = true;
        req.batch_apps.clear();
        assert!(Plan::candidate(&req).is_none());
    }

    #[test]
    fn incomplete_or_ambiguous_batches_must_never_run_a_prefix() {
        for command in [
            "What is 4 plus 7?",
            "Don't zoom in twice in Viewer",
            "Zoom in twice in Viewer then rotate left",
            "How do I create a new Writer document and type “example”?",
            "In a new Writer document, type “today”, not “tomorrow”",
            "In a new Writer document, type “hi” translated to Spanish",
            "In a new Writer document, type hi, then save it",
            "In a new Writer document, type hi then close it",
            "In Calc 3 plus .5",
            "Calculate 10% plus 2 on Calc",
            "Calculate 8/0 on Calc",
            "On Calc subtract 4 from 6, no wait subtract 3",
            "In Viewer zoom in 1.5 times",
            "Use Calc for 18 divided by 2 then put just the result in a new Writer document",
        ] {
            assert_eq!(Plan::candidate(&request(command)), None, "{command}");
        }
    }
}
