//! "I'm putting on a video, ignore anything you hear until I'm back": Hexpert keeps running but takes no notice of
//! speech until the speaker clearly returns.

use crate::json::{Value, obj};
use crate::rules::{self, normalize, strip_leading_fillers};

/// A request to stop taking notice of speech.
#[derive(Debug, Clone, PartialEq)]
pub struct Request {
    /// What else was asked in the same breath, to do first.
    pub first: Option<String>,
}

const NOT: &[&str] = &["don t", "dont", "do not", "nao", "stop", "para de", "pare de", "pause"];
const TAKE_NOTICE: &[&str] = &[
    "respond", "reply", "answer", "react", "act", "listen", "talk", "speak", "responding", "replying", "answering", "reacting", "acting",
    "listening", "talking", "responde", "responda", "responder", "escuta", "escute", "escutar", "ouve", "ouca", "ouvir", "reage", "reagir",
    "faz nada", "faca nada", "fala", "fale", "falar",
];
const IGNORE: &[&str] = &["ignore", "ignores", "disregard", "tune out", "ignora"];
const EVERYTHING: &[&str] = &[
    "anything", "everything", "whatever", "all", "any", "what", "me", "the video", "the sound", "the audio", "the music", "the noise",
    "tudo", "qualquer coisa", "o que", "o video", "o som", "a musica", "me",
];
const GO: &[&str] = &[
    "go", "enter", "get", "switch", "change", "put yourself", "set yourself", "be", "stay", "activate", "turn on",
    "entra", "entre", "entrar", "fica", "fique", "ficar", "vai", "ativa", "ative", "ativar",
];
const INTO: &[&str] = &["in", "into", "on", "to", "the", "a", "an", "your", "em", "no", "o", "para", "pra", "modo", "de"];
const IDLE: &[&str] = &["idle", "idol mode", "standby", "stand by", "em espera", "de espera"];
/// The speech model often writes "idle" as "idol".
const GO_IDOL: &[&str] = &["go idol", "stay idol"];
const IDLE_MODE: &[&str] = &["idle mode", "idol mode", "standby mode", "modo idle", "modo de espera"];
/// What may come right before "go idle". Anything else talks about it: "did you go idle", "a button to go idle".
const TOLD_TO: &[&str] = &[
    "can you", "could you", "will you", "would you", "you can", "you could", "you should", "need you to", "want you to", "like you to",
    "and", "then", "but", "so", "please", "now", "just", "hexpert", "expert", "okay", "ok", "also", "um", "uh", "hey",
    "voce pode", "pode", "e", "depois", "mas", "entao", "agora", "favor",
];
const ASKS_ABOUT: &[&str] = &["when", "if", "how", "why", "whether", "what", "quando", "como", "por que", "se"];
/// Said by someone leaving, who then says when they are back.
const LEAVING: &[&str] = &[
    "i ll be right back", "i will be right back", "be right back", "i ll be back", "i ll be back soon", "i ll be back in a minute",
    "i ll be back in a bit", "i ll be back in a moment", "ja volto", "eu ja volto", "volto ja", "volto logo", "ja ja eu volto",
];
/// Why someone wants it, said right after: "go idle while I watch this".
const REASON: &[&str] = &["while i", "while we", "because", "cause", "since i", "enquanto eu", "porque", "que eu vou"];
/// Also how someone asks for quiet work, so these need the speaker's own return or a length of time.
const QUIET: &[&str] = &[
    "be quiet", "stay quiet", "keep quiet", "go quiet", "take a break", "stand by", "go to sleep", "tune everything out", "take a nap",
    "chill", "leave me alone", "fica quieto", "fique quieto", "fica quieta", "vai dormir", "me deixa quieto", "me deixa em paz",
];
const UNTIL: &[&str] = &["until", "till", "ate"];
const FOR_NOW: &[&str] = &[
    "for now", "for a while", "for a bit", "for a minute", "for a few", "for a moment", "from now on", "por enquanto", "por um tempo",
    "por um momento", "um pouco",
];
const HEARD: &[&str] = &["you hear", "you might hear", "you may hear", "i say", "voce ouvir", "que ouvir", "eu falar", "eu disser"];
const IF_HEARD: &[&str] = &[
    "hear anything", "hear something", "hear any", "hear me", "hear someone", "ouvir alguma coisa", "ouvir algo", "ouvir qualquer coisa",
];
/// Words that may stand between "don't respond" and "until", so "don't reply to Ana until I'm back" stays a task.
const BETWEEN: &[&str] = &[
    "to", "me", "anything", "everything", "whatever", "all", "any", "at", "again", "anymore", "more", "now", "on", "that", "what", "sound",
    "or", "and", "from", "the", "video", "a", "mim", "nada", "mais", "tudo", "qualquer", "coisa", "o", "que", "do", "e", "act", "respond", "ai",
    "okay", "ok", "please", "thanks", "right", "ta", "certo", "obrigado", "obrigada",
];
/// Words a command may follow in the middle of a sentence.
const LEADS_IN: &[&str] = &[
    "and", "then", "but", "so", "please", "now", "just", "hexpert", "expert", "okay", "ok", "can", "you", "could", "should", "to", "also",
    "e", "depois", "mas", "entao", "agora", "favor", "pode",
];

/// Before the words, these make them someone else's or a quote: "I'm sure they ignore everything".
const SOMEONE_ELSE: &[&str] = &[
    "i", "he", "she", "it", "they", "we", "who", "that", "which", "people", "said", "say", "says", "saying", "told", "called", "never", "always",
    "eu", "ele", "ela", "eles", "elas", "que", "quem", "disse", "diz", "nunca", "sempre",
];

/// Recognizes the clear ways to ask. `Request::confirmed` handles the ones only d1 understands.
pub fn asked(text: &str) -> Option<Request> {
    let sentences: Vec<&str> = sentences(text).collect();
    if leaves(text) {
        return Some(Request { first: None });
    }
    sentences.iter().enumerate().find_map(|(index, sentence)| {
        let start = request_start(sentence)?;
        Some(Request { first: task(&sentences, index, &sentence[..start]) })
    })
}

/// "Good, I'll be right back." Nothing else may be said, since a story can hold those words too.
fn leaves(text: &str) -> bool {
    let norm = normalize(text);
    let mut said = strip_leading_fillers(&norm);
    while let Some(rest) = ["good ", "great ", "thanks ", "thank you ", "nice ", "perfect ", "cool ", "bom ", "beleza ", "valeu "].iter().find_map(|word| said.strip_prefix(word)) {
        said = strip_leading_fillers(rest);
    }
    LEAVING.contains(&rules::strip_courtesy(said))
}

/// Whether the words could ask for it at all, so d1 is only asked then.
pub fn may_ask(text: &str) -> bool {
    text.split_whitespace().count() <= 40 && sentences(text).any(may_ask_in)
}

fn may_ask_in(sentence: &str) -> bool {
    const ABOUT_HEARING: &[&str] = &[
        "ignore", "listen", "listening", "hear", "respond", "responding", "react", "attention", "quiet", "standby", "silent", "silence",
        "talking", "mute", "sleep", "alone", "ignora", "ignorar", "ouvir", "ouve", "escutar", "escuta", "responde", "responder", "quieto", "atencao", "silencio",
    ];
    normalize(sentence).split(' ').any(|word| ABOUT_HEARING.contains(&word))
}

pub const QUESTION: &str = "standby";
const YES: &str = "ignore_speech";
/// Of 1,102 phrases from real use, only talk about this feature itself scored above 0.6.
const MIN_CONFIDENCE: f64 = 0.68;

pub fn question() -> (String, Value) {
    (QUESTION.into(), obj([
        ("type", Value::String("choice".into())),
        ("instructions", Value::String("Does the speaker ask the assistant to take no notice of anything it hears for a while?".into())),
        ("criteria", obj([
            (YES, Value::String("Yes: ignore speech, sounds, a video or people in the room and don't respond until the speaker returns or asks again.".into())),
            ("quiet_work", Value::String("No: keep working in the background without interrupting or distracting the speaker.".into())),
            ("other", Value::String("No: any other request or talk, including ignoring, answering or muting a message, a file, an error, a person or an app.".into())),
        ])),
    ]))
}

/// What d1's answer asks for, when it is sure.
pub fn confirmed(text: &str, choice: &str, confidence: f64) -> Option<Request> {
    if choice != YES || confidence < MIN_CONFIDENCE {
        return None;
    }
    let sentences: Vec<&str> = sentences(text).collect();
    let index = sentences.iter().rposition(|sentence| may_ask_in(sentence))?;
    let sentence = sentences[index];
    let clause = sentence.char_indices().filter(|(_, c)| *c == ',').map(|(at, _)| at + 1)
        .take_while(|&at| may_ask_in(&sentence[at..])).last().unwrap_or(0);
    Some(Request { first: task(&sentences, index, &sentence[..clause]) })
}

/// "Get out of my way for a bit" means they'll be back, so the microphone stays on to hear it unless they want it off.
pub fn is_for_a_while(text: &str) -> bool {
    let said = normalize(text);
    contains(&said, FOR_NOW) && !contains(&said, &["off", "mic", "microphone", "desliga", "desligar", "microfone"])
}

/// Everything the speaker asked besides being ignored, without what only explains it ("I'm putting on a video").
fn task(sentences: &[&str], index: usize, before: &str) -> Option<String> {
    let before = without_lead_in(before);
    let mut parts: Vec<&str> = sentences[..index].to_vec();
    parts.push(before);
    parts.extend(&sentences[index + 1..]);
    let wanted: Vec<&str> = parts.into_iter().map(|part| part.trim().trim_end_matches(',')).filter(|part| is_task(part)).collect();
    (!wanted.is_empty()).then(|| wanted.join(" "))
}

/// "Open Slack and then can you" without its last four words.
fn without_lead_in(mut before: &str) -> &str {
    const ENDS: &[&str] = &[
        "and", "then", "but", "so", "please", "can you", "could you", "will you", "would you", "you can", "you could", "you should",
        "i need you to", "i want you to", "i d like you to", "e", "depois", "mas", "pode", "voce pode",
    ];
    loop {
        before = before.trim_end_matches(|c: char| !c.is_alphanumeric());
        let said = words(before);
        let Some(at) = (0..said.len()).find(|&at| {
            ENDS.contains(&said[at..].iter().map(|word| word.text.as_str()).collect::<Vec<_>>().join(" ").as_str())
        }) else { return before };
        before = &before[..said[at].start];
    }
}

const ABOUT_THE_SPEAKER: &[&str] = &[
    "i m", "i am", "i ll", "i will", "i ve", "im", "i have to", "i have a", "let me", "we re", "we are", "we have", "my", "there s", "there is",
    "vou", "estou", "to", "eu vou", "eu estou", "eu to", "tenho que", "minha", "meu",
];

/// Whether the words only say why, as in "I'm putting on a video". The speech model may leave out the comma after them.
fn explains(before: &str) -> bool {
    starts(strip_leading_fillers(before), ABOUT_THE_SPEAKER).is_some() || contains(before, IF_HEARD)
}

fn quotes(before: &str) -> bool {
    before.split(' ').rfind(|word| !matches!(*word, "uh" | "um" | "like" | "tipo")).is_some_and(|word| SOMEONE_ELSE.contains(&word))
}

fn is_task(part: &str) -> bool {
    const COURTESY: &[&str] = &["right", "okay", "ok", "thanks", "thank you", "please", "hexpert", "expert", "hey hexpert", "obrigado", "obrigada", "ta", "certo"];
    let norm = normalize(part);
    let said = strip_leading_fillers(&norm);
    !said.is_empty() && !COURTESY.contains(&said) && starts(said, ABOUT_THE_SPEAKER).is_none() && !may_ask_in(part)
        && (said.contains(' ') || rules::is_stop_action_command(said))
}

/// Where in the sentence the speaker asks not to be heard.
fn request_start(sentence: &str) -> Option<usize> {
    let words = words(sentence);
    (0..words.len()).find(|&at| {
        let said: Vec<&str> = words[at..].iter().map(|word| word.text.as_str()).collect();
        let before = words[..at].iter().map(|word| word.text.as_str()).collect::<Vec<_>>().join(" ");
        let opens = at == 0 || words[at].after_break || LEADS_IN.contains(&words[at - 1].text.as_str())
            || (explains(&before) && !quotes(&before));
        opens && asks(&unstutter(&said).join(" "), &before)
    }).map(|at| words[at].start)
}

fn asks(said: &str, before: &str) -> bool {
    if goes_idle(said, before) {
        return true;
    }
    if let Some(rest) = starts(said, QUIET) {
        if before.ends_with(" to") && !before.ends_with("you to") {
            return false;
        }
        let rest = starts(rest, &["ai", "now", "there"]).unwrap_or(rest);
        return starts(rest, FOR_NOW).is_some() || starts(rest, UNTIL).is_some_and(|until| starts(until, &["i", "eu"]).is_some());
    }
    if let Some(rest) = starts(said, IGNORE).and_then(|rest| starts(rest, EVERYTHING)) {
        return lasts(rest) || (rest.is_empty() && contains(before, IF_HEARD));
    }
    let Some(rest) = starts(said, NOT).and_then(|rest| starts(rest, TAKE_NOTICE)) else { return false };
    lasts(rest) || contains(rest, IF_HEARD) || (contains(before, IF_HEARD) && rest.split(' ').all(|word| BETWEEN.contains(&word) || word.is_empty()))
}

/// "Go idle", "enter the idle mode", "put yourself on standby", or only "idle mode".
fn goes_idle(said: &str, before: &str) -> bool {
    let before = before.trim();
    let mut idle = starts(said, IDLE_MODE).filter(|_| strip_leading_fillers(&format!("{before} ")).trim().is_empty());
    if let Some(mut rest) = starts(said, GO).filter(|_| idle.is_none()) {
        while let (None, Some(next)) = (starts(rest, IDLE), starts(rest, INTO)) {
            rest = next;
        }
        let told = before.is_empty() || explains(before) || TOLD_TO.iter().any(|end| before == *end || before.ends_with(&format!(" {end}")));
        idle = starts(rest, IDLE).or_else(|| starts(said, GO_IDOL)).map(|rest| starts(rest, &["mode", "state"]).unwrap_or(rest))
            .filter(|_| told && !contains(before, ASKS_ABOUT));
    }
    idle.is_some_and(|rest| {
        lasts(rest) || starts(rest, REASON).is_some() || starts(rest, ABOUT_THE_SPEAKER).is_some()
            || rest.split(' ').all(|word| word.is_empty() || BETWEEN.contains(&word) || matches!(word, "hexpert" | "expert" | "for"))
    })
}

/// The words say how long or what for, with nothing before that which makes it about something else.
fn lasts(mut rest: &str) -> bool {
    loop {
        if starts(rest, FOR_NOW).is_some() || starts(rest, HEARD).is_some() {
            return true;
        }
        if let Some(condition) = starts(rest, UNTIL) {
            return !condition.is_empty();
        }
        let (word, next) = rest.split_once(' ').unwrap_or((rest, ""));
        if !BETWEEN.contains(&word) {
            return false;
        }
        rest = next;
    }
}

/// The words after the speaker's return ("Okay, I'm back. Open Slack."), empty when that is all they said.
/// `None` for anything else, which is not for Hexpert. On a call, "can you hear me?" is for the people there.
pub fn returned(text: &str, on_call: bool) -> Option<String> {
    const RETURNS: &[&str] = &[
        "i m back", "i am back", "im back", "you can listen", "you can start listening", "you can listen to me",
        "start listening", "listen to me", "you can respond", "voltei", "eu voltei", "ja voltei", "to de volta", "estou de volta",
        "eu to de volta", "eu estou de volta", "pode ouvir", "pode escutar", "pode me ouvir", "pode me escutar", "pode voltar a ouvir",
        "pode voltar a escutar", "volta a ouvir", "volta a escutar",
    ];
    /// Only a return when nothing follows: "Wake up to the smell of coffee".
    const RETURNS_ALONE: &[&str] = &[
        "wake up", "you can wake up", "come back", "you can come back", "resume", "you can resume", "resume listening", "unpause", "acorda", "pode voltar",
    ];
    /// "I'm back in Lisbon", "I'm back with another video".
    const NOT_A_RETURN: &[&str] = &[
        "to", "in", "at", "with", "on", "from", "home", "for", "here", "there", "if", "when", "where", "because", "by", "under", "into", "as",
        "de", "da", "do", "das", "dos", "para", "pra", "com", "em", "no", "na", "a", "ao", "por", "quando", "ontem", "hoje",
    ];
    let sentences: Vec<&str> = sentences(text).collect();
    for (index, sentence) in sentences.iter().enumerate() {
        if calls_by_name(sentence) || (!on_call && rules::hearing_check(&normalize(sentence)).is_some()) {
            return Some(sentences[index..].join(" "));
        }
        let words = words(sentence);
        let opening = words.iter().take_while(|word| is_opening(&word.text)).count();
        let said = words[opening..].iter().map(|word| word.text.as_str()).collect::<Vec<_>>().join(" ");
        let alone = rules::strip_courtesy(&said);
        if RETURNS_ALONE.contains(&alone) || leaves_idle(alone) {
            let request = sentences[index + 1..].join(" ");
            return Some(if is_empty_talk(&request) { String::new() } else { request });
        }
        let Some(rest) = RETURNS.iter().filter_map(|phrase| starts(&said, &[phrase])).min_by_key(|rest| rest.len()) else { continue };
        let rest = starts(rest, &["again", "now", "de novo", "novamente", "agora"]).unwrap_or(rest);
        let left = if rest.is_empty() { 0 } else { rest.split(' ').count() };
        let next = words.len() - left;
        if left > 0 && !words[next].after_break && NOT_A_RETURN.contains(&words[next].text.as_str()) {
            continue;
        }
        let same = if left == 0 { "" } else { &sentence[words[next].start..] };
        let request = [&[same], &sentences[index + 1..]].concat().join(" ");
        return Some(if is_empty_talk(&request) { String::new() } else { request.trim().to_string() });
    }
    None
}

/// "Exit idle mode", "you can stop idling", "get out of standby".
fn leaves_idle(said: &str) -> bool {
    let said = starts(said, &["you can", "can you", "please", "pode"]).unwrap_or(said);
    starts(said, &["exit", "leave", "stop", "end", "get out of", "come out of", "turn off", "sai do", "sair do", "desativa o"]).is_some_and(|rest| {
        let rest = starts(rest, &["the", "being"]).unwrap_or(rest);
        matches!(rest, "idling" | "idle" | "idol" | "standby") || IDLE_MODE.contains(&rest)
    })
}

fn is_opening(word: &str) -> bool {
    matches!(
        word,
        "hey" | "hi" | "hello" | "ok" | "okay" | "alright" | "right" | "so" | "um" | "uh" | "yeah" | "yes" | "and" | "well" | "hexpert"
            | "expert" | "oi" | "ei" | "ola" | "pronto" | "ta" | "bom" | "beleza" | "certo" | "e" | "entao"
    )
}

fn is_empty_talk(text: &str) -> bool {
    normalize(text).split(' ').all(|word| word.is_empty() || is_opening(word) || matches!(word, "now" | "again" | "agora" | "thanks" | "obrigado"))
}

/// The speech model writes the name in many ways. The ones that are also English words need a pause after them.
fn calls_by_name(sentence: &str) -> bool {
    let words = words(sentence);
    let Some(at) = words.iter().position(|word| !matches!(word.text.as_str(), "hey" | "hi" | "hello" | "ok" | "okay" | "oi" | "ei" | "ola" | "um" | "uh"))
    else { return false };
    let paused = words.get(at + 1).is_none_or(|next| next.after_break);
    match words[at].text.as_str() {
        "hexpert" | "hexpad" | "hexpat" | "hexbird" => true,
        "expert" | "expat" => paused,
        _ => words.last().is_some_and(|last| last.text == "hexpert" && last.after_break),
    }
}

struct Word {
    text: String,
    start: usize,
    after_break: bool,
}

/// Normalized words with where they start, so "don't" is "don" and "t" as in `normalize`.
fn words(sentence: &str) -> Vec<Word> {
    let mut found: Vec<Word> = Vec::new();
    let mut after_break = false;
    let mut start = None;
    for (at, c) in sentence.char_indices().chain([(sentence.len(), ' ')]) {
        match (c.is_alphanumeric(), start) {
            (true, None) => start = Some(at),
            (false, Some(from)) => {
                found.push(Word { text: normalize(&sentence[from..at]), start: from, after_break: std::mem::take(&mut after_break) });
                start = None;
            }
            _ => {}
        }
        after_break |= matches!(c, ',' | ';' | ':' | '—' | '…');
    }
    found
}

fn sentences(text: &str) -> impl Iterator<Item = &str> {
    text.split_inclusive(['.', '?', '!']).map(str::trim).filter(|sentence| !sentence.is_empty())
}

/// What follows the longest of `phrases` that `said` starts with.
fn starts<'a>(said: &'a str, phrases: &[&str]) -> Option<&'a str> {
    phrases.iter().filter_map(|phrase| {
        let rest = said.strip_prefix(phrase)?;
        if rest.is_empty() { Some(rest) } else { rest.strip_prefix(' ') }
    }).min_by_key(|rest| rest.len())
}

fn contains(said: &str, phrases: &[&str]) -> bool {
    phrases.iter().any(|phrase| format!(" {said} ").contains(&format!(" {phrase} ")))
}

/// "Don't don't act" is "don't act".
fn unstutter<'a>(words: &[&'a str]) -> Vec<&'a str> {
    let mut kept: Vec<&str> = Vec::new();
    for word in words {
        kept.push(word);
        for size in 1..=2 {
            let n = kept.len();
            if n >= size * 2 && kept[n - size..] == kept[n - size * 2..n - size] {
                kept.truncate(n - size);
            }
        }
    }
    kept
}

/// Whether d1 should say if this asks to be ignored. Someone who just came back wants something else.
pub fn applies(req: &crate::types::DecideRequest) -> bool {
    req.continuous_mode && !req.awaiting_answer && !req.addressed && may_ask(&req.text) && !rules::trails_off(&normalize(&req.text))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn asking_to_be_ignored_is_recognized_and_what_else_was_asked_is_kept() {
        for (text, first) in [
            ("I'm putting on a video, ignore anything you hear until I'm back.", None),
            ("Stop listening for now until I wake you up.", None),
            ("Open Code, then don't respond until I ask.", Some("Open Code")),
            ("Open Code. Then don't respond until I ask.", Some("Open Code.")),
            ("Keep going with the tests and ignore everything you hear until I'm back.", Some("Keep going with the tests")),
            ("So I'll I will stop talking now, right? I'll be I'll start playing the YouTube video. So if you hear anything, don't don't act. Okay.", None),
            ("Go idle.", None),
            ("Um can you enter in the idol mode?", None),
            ("Put yourself on standby, please.", None),
            ("I need you to go into idle mode for a bit.", None),
            ("Go to idle mode, I'm getting on a call.", None),
            ("Can you go idle while I watch this?", None),
            ("Idle mode.", None),
            ("Can you stay idle for a while?", None),
            ("Can you go idle for me?", None),
            ("Go idol.", None),
            ("Good, I'll be right back.", None),
            ("Já volto.", None),
            ("Take a break for a while.", None),
            ("Pause listening until I call you.", None),
            ("Pode entrar no modo de espera?", None),
            ("Open Slack and then can you go into the idle mode?", Some("Open Slack")),
            ("Take a break until I call you.", None),
            ("Só fica quieto aí até eu falar com você.", None),
            ("I have to take a call, don't listen until I tell you.", None),
            ("Hexpert, don't listen to me for a while.", None),
            ("Ignore the video until I come back, please.", None),
            ("Vou colocar um vídeo, ignora tudo que você ouvir até eu voltar.", None),
            ("Abre o Slack e depois não responde até eu chamar.", Some("Abre o Slack")),
            ("Stop. Ignore anything you hear until I'm back.", Some("Stop.")),
        ] {
            assert_eq!(asked(text), Some(Request { first: first.map(str::to_string) }), "{text}");
        }
        for text in [
            "Keep doing this in the background and don't distract me.", "Stop listening.", "Ignore that warning.", "Ignore what I just said.",
            "Don't reply to Ana until I'm back.", "Don't merge it until I approve.", "Ignore everything in the tests folder.",
            "Don't respond to that email until tomorrow.", "He said don't respond until I ask.", "Wait until I'm back.", "Don't answer the phone.",
            "Did you go idle?", "Are you in idle mode?", "How do I get you to go idle?", "Add a button to go idle.", "Go to the idle mode thread.",
            "Put the server in idle mode.", "When you go into idle mode, I need a chime.", "Don't go idle.", "Exit idle mode.", "Get the idol.", "Vai, espera!", "I'll be right back with the report.", "He said I'll be right back.", "I just want to be quiet for a bit.",
            "What does ignore anything you hear mean?", "Stop talking.", "Stay quiet until the build finishes.", "Não responde a Ana até eu voltar.",
        ] {
            assert_eq!(asked(text), None, "{text}");
        }
    }

    #[test]
    fn only_a_deliberate_return_counts_and_the_request_starts_after_it() {
        for (text, request) in [
            ("Okay, I'm back. Open Slack.", "Open Slack."),
            ("Okay, I'm back, open Slack.", "open Slack."),
            ("Okay I'm back open Slack", "open Slack"),
            ("Okay, I'm back. Um I actually need you to go to the idle thread.", "Um I actually need you to go to the idle thread."),
            ("I'm back.", ""),
            ("Okay, I'm back now. Thanks.", ""),
            ("You can listen again.", ""),
            ("Pronto, voltei. Abre o Slack.", "Abre o Slack."),
            ("Voltei, o que tem na agenda hoje?", "o que tem na agenda hoje?"),
            ("And that is the end of it. Okay, I'm back. Open Slack.", "Open Slack."),
            ("Hexpert, open Slack.", "Hexpert, open Slack."),
            ("Hey expert, are you there?", "Hey expert, are you there?"),
            ("Uh are you there?", "Uh are you there?"),
            ("Can you hear me? Open Slack.", "Can you hear me? Open Slack."),
            ("Okay, wake up. Open Slack.", "Open Slack."),
            ("You can come back now.", ""),
            ("Exit idle mode.", ""),
        ] {
            assert_eq!(returned(text, false).as_deref(), Some(request), "{text}");
        }
        for text in [
            "I'm back with another video.", "I'm back in Lisbon.", "When I'm back, open Slack.", "Open Slack.", "Wake up at six every day.", "Come back next week.", "He's back.", "We're back!",
            "And then she said, I'm back.", "Expert advice is cheap.", "Wake up, experts told the committee.", "Voltei para casa.",
            "Listen to me when I say this is absurd.", "",
        ] {
            assert_eq!(returned(text, false), None, "{text}");
        }
        assert_eq!(returned("Can you hear me?", true), None);
    }

    #[test]
    fn the_speech_model_may_leave_out_punctuation() {
        for (text, first) in [
            ("So I'll I'll stop talking now, right? I'll be I'll start playing the YouTube video. So if you hear anything don't don't act Okay.", None),
            ("I'm putting on a video ignore anything you hear until I'm back", None),
            ("I have to take a call don't listen until I tell you okay", None),
            ("Vou colocar um vídeo ignora tudo que você ouvir até eu voltar", None),
            ("Se você ouvir alguma coisa não responde tá", None),
            ("Open Code then don't respond until I ask", Some("Open Code")),
        ] {
            assert_eq!(asked(text), Some(Request { first: first.map(str::to_string) }), "{text}");
        }
        for text in [
            "I'm sure they ignore everything you hear", "I'm telling you he said don't respond until I ask", "I'll write a rule that says ignore everything until it ends",
            "I'm not sure why it doesn't respond until I ask", "I want Hexpert to go idle with me saying uh stop listening for now until I wake you up",
            "To go idle like for like me saying uh stop listening for now until I woke you up", "If you hear anything from Ana tell me",
        ] {
            assert_eq!(asked(text), None, "{text}");
        }
    }

    #[test]
    fn a_sure_answer_from_d1_splits_off_the_rest() {
        let first = |text| confirmed(text, "ignore_speech", 0.9).unwrap().first;
        assert_eq!(first("Start the build, and pay no attention to the room for now."), Some("Start the build".into()));
        assert_eq!(first("I'm going to watch something, so stay quiet."), None);
        assert_eq!(confirmed("Stay quiet.", "ignore_speech", 0.5), None);
        assert_eq!(confirmed("Stay quiet.", "quiet_work", 0.9), None);
        assert!(may_ask("Pay no attention to the room.") && !may_ask("Open Slack."));
        assert!(!may_ask("Um I actually need you to go to the idle thread we started in T3 Code."));
        let quiet = crate::types::DecideRequest { text: "Make the quiet mode louder.".into(), continuous_mode: true, ..Default::default() };
        assert!(applies(&quiet) && !applies(&crate::types::DecideRequest { addressed: true, ..quiet }));
    }
}
