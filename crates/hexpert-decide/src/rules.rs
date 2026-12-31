use crate::types::{Action, AppInfo, ControlInfo, DecideRequest, LocalStep, PickControlRequest};
use std::collections::HashMap;
use std::sync::atomic::{AtomicUsize, Ordering};

/// Fast deterministic local router for unambiguous OS/app/recording commands in English and Portuguese.
/// Returns `Some(Action)` only when the intent and target are clear and safe; otherwise returns `None`
/// so Tier 1 (System One model) or ACP handles the request.
pub fn decide(req: &DecideRequest) -> Option<Action> {
    let raw = req.text.trim();
    if raw.is_empty() {
        return Some(Action::Ignore);
    }

    let norm = normalize(raw);
    if norm.is_empty() {
        return Some(Action::Ignore);
    }

    // Comes first so a command at the end of the words to type ends dictation instead of dropping them.
    if let Some(action) = crate::dictation::start(req, &norm) {
        return Some(action);
    }

    if let Some(action) = crate::annotation::command(req, &norm) {
        return Some(action);
    }

    if req.continuous_mode {
        if let Some(request) = crate::standby::asked(&req.text) {
            return Some(Action::Standby(request));
        }
    }

    if let Some(action) = control_hexpert(req, &norm) {
        return Some(action);
    }

    // Talk in the room can say "scratch that" too, so without a request to take back it has to name the speaker's own words.
    if let Some((action, explicit)) = taken_back(&req.text) {
        if explicit || req.assistant_busy || req.recent_assistant_reply || req.awaiting_answer || !req.continuous_mode {
            return Some(action);
        }
    }

    // d1 hears a lone "again" as talk in the room.
    if (req.in_conversation || req.assistant_busy || req.awaiting_answer) && asks_to_repeat(&norm) {
        return Some(Action::Delegate);
    }

    // People also ask each other this on a call, so while recording it only counts when it names Hexpert.
    if !(req.continuous_mode && req.recording_active) || names_hexpert(&req.text) {
        if let Some(check) = hearing_check(&norm).or_else(|| asks_if_heard(raw)) {
            return Some(Action::Reply { text: check.answer(req.assistant_busy) });
        }
    }

    // An abandoned start like "open the" isn't a request, however sure d1 is that it was meant for Hexpert.
    if req.settled && norm.split_whitespace().count() < 5 {
        return Some(Action::Ignore);
    }

    if req.awaiting_answer {
        if is_stop_action_command(&norm) {
            return Some(Action::StopAction);
        }
        return open_app(req, &norm).or_else(|| trails_off(&norm).then_some(Action::Ignore));
    }

    if let Some(action) = crate::media::command(req).or_else(|| crate::workspace::command(req)) {
        return Some(action);
    }

    // Mid-action stop/cancel commands ("stop", "stop doing that", "hold on", "never mind")
    // stop the active task immediately without stopping continuous listening.
    if is_stop_action_command(&norm) {
        if req.assistant_busy {
            return Some(Action::StopAction);
        }
        if req.continuous_mode {
            return Some(Action::Ignore);
        }
        return None;
    }

    if norm.starts_with("click ") && has_phrase(&norm, "no wait") {
        let (previous, correction) = norm.split_once(" no wait")?;
        let correction = correction.trim();
        let correction = correction.strip_suffix(" instead").unwrap_or(correction);
        if req.computer_use_allowed
            && extract_click_control(previous).is_some()
            && correction.starts_with("click ")
            && !has_phrase(correction, "no wait")
            && !is_general_negation(correction)
            && !is_explicit_cancel_or_prohibition(correction)
        {
            if let Some(target) = extract_click_control(correction) {
                return Some(Action::ClickControl { target });
            }
        }
        return Some(Action::Ignore);
    }

    if !is_explicit_cancel_or_prohibition(&norm) {
        if let Some(action) = crate::integrations::direct(req) {
            return Some(action);
        }
        if crate::integrations::lookup_candidate(req).is_some() {
            return None;
        }
    }

    // Direct commands always run first so "stop open code" resolves to QuitApp(OpenCode), not interrupt + "open code".
    if let Some(action) = decide_command(req, raw, &norm) {
        return Some(action);
    }

    // Compound interrupt + replacement command ("oh stop, close code", "wait, never mind, open Safari").
    if let Some(remainder) = strip_interrupt_prefix(&norm) {
        if !remainder.is_empty() {
            let mut sub = req.clone();
            sub.text = remainder.to_string();
            if let Some(action) = decide_command(&sub, remainder, remainder) {
                return Some(action);
            }
            if req.continuous_mode && trails_off(remainder) {
                return Some(if req.assistant_busy { Action::StopAction } else { Action::Ignore });
            }
            return None;
        }
    }

    if req.continuous_mode && trails_off(&norm) {
        return Some(Action::Ignore);
    }

    None
}

/// What someone asks to find out whether Hexpert is listening, in English or Portuguese.
#[derive(Debug, Clone, Copy, PartialEq)]
pub(crate) enum HearingCheck {
    There,
    Hear,
    Ai,
    Ouve,
}

impl HearingCheck {
    /// Never the same words twice in a row.
    fn answer(self, busy: bool) -> &'static str {
        static ASKED: AtomicUsize = AtomicUsize::new(0);
        let answers = self.answers(busy);
        // One question can be decided several times, so the count of answers is a prime above that.
        answers[(std::process::id() as usize).wrapping_add(ASKED.fetch_add(1, Ordering::Relaxed)) % answers.len()]
    }

    pub(crate) fn answers(self, busy: bool) -> &'static [&'static str; 5] {
        match (self, busy) {
            (Self::There, false) => &["I'm here.", "Right here.", "Still here. What's up?", "Yep, go ahead.", "Here. What do you need?"],
            (Self::Hear, false) => &["Loud and clear.", "I hear you.", "Yep. What do you need?", "I'm listening.", "Hearing you fine."],
            (Self::There | Self::Hear, true) => {
                &["I'm here, still working on it.", "Yep, still on it.", "Still at it, and listening.", "I hear you. Not done yet.", "Here. Give me a moment to finish."]
            }
            (Self::Ai, false) => &["Tô aqui.", "Aqui. Pode falar.", "Tô sim, diga.", "Sempre aqui.", "Oi, pode falar."],
            (Self::Ouve, false) => &["Tô te ouvindo.", "Alto e claro.", "Ouço sim, pode falar.", "Tô ouvindo bem.", "Sim, diga."],
            (Self::Ai | Self::Ouve, true) => {
                &["Tô aqui, ainda trabalhando nisso.", "Sim, ainda tô nisso.", "Te ouço. Ainda não terminei.", "Aqui. Só mais um pouco.", "Continuo no seu pedido."]
            }
        }
    }
}

/// Someone who gets no answer asks again: "Are you there? Hello? Are you there?"
fn asks_if_heard(text: &str) -> Option<HearingCheck> {
    let sentences = text.split_inclusive(['.', '?', '!']).map(normalize).filter(|sentence| !sentence.is_empty());
    let mut check = None;
    for sentence in sentences {
        match hearing_check(&sentence) {
            Some(found) => check = Some(found),
            None if matches!(sentence.as_str(), "hello" | "hey" | "hi" | "oi" | "ola" | "alo" | "hexpert" | "hey hexpert") => {}
            None => return None,
        }
    }
    check
}

/// "Can you hear me?" sounds like talk in the room to d1, and staying silent looks like a dead microphone.
pub(crate) fn hearing_check(norm: &str) -> Option<HearingCheck> {
    let mut check = norm;
    loop {
        let opened = strip_leading_fillers(check);
        let next = ["hello ", "hey ", "hi ", "oi ", "ei ", "ola ", "alo "].iter().find_map(|word| opened.strip_prefix(word)).unwrap_or(opened);
        if next == check {
            break;
        }
        check = next;
    }
    while let Some(rest) = [" hexpert", " expert", " right now", " now", " ok", " okay", " please", " agora"].iter().find_map(|end| check.strip_suffix(end)) {
        check = rest;
    }
    match check {
        "hear me" | "still hear me" | "you hear me" | "do you hear me" | "do you still hear me" | "are you hearing me"
        | "are you listening" | "are you still listening" | "are you listening to me" | "you listening" => Some(HearingCheck::Hear),
        "are you there" | "are you still there" | "you there" | "you still there" | "are you with me" | "are you awake" => Some(HearingCheck::There),
        "me ouve" | "voce me ouve" | "me ouvir" | "consegue me ouvir" | "voce consegue me ouvir" | "me ouvindo"
        | "ta me ouvindo" | "esta me ouvindo" | "voce ta me ouvindo" | "voce esta me ouvindo" | "ta ouvindo"
        | "esta ouvindo" | "voce ta ouvindo" | "voce esta ouvindo" | "me escuta" | "voce me escuta"
        | "consegue me escutar" | "voce consegue me escutar" | "ta me escutando" | "esta me escutando"
        | "voce ta me escutando" | "voce esta me escutando" => Some(HearingCheck::Ouve),
        "ta ai" | "voce ta ai" | "voce esta ai" | "voce ainda ta ai" | "ainda ta ai" => Some(HearingCheck::Ai),
        _ => None,
    }
}

pub(crate) fn asks_to_repeat(norm: &str) -> bool {
    let command = strip_leading_fillers(norm);
    let command = command.strip_prefix("hexpert ").unwrap_or(command);
    matches!(
        command.strip_suffix(" please").unwrap_or(command),
        "again" | "once more" | "one more time" | "same again" | "do it again" | "do that again" | "repeat that"
            | "de novo" | "mais uma vez" | "outra vez" | "faz de novo" | "faz isso de novo" | "otra vez" | "una vez mas"
            | "de nuevo" | "hazlo otra vez" | "hazlo de nuevo"
    )
}

/// The request the speaker takes back when that's all they say, besides what they want instead.
pub(crate) fn taken_back(text: &str) -> Option<(Action, bool)> {
    let found = crate::scratch::find(text, false).filter(|found| found.before.split_whitespace().count() <= 2)?;
    let rest = (!found.rest.is_empty()).then(|| found.rest.to_string());
    Some((Action::Scratch { rest }, found.explicit))
}

/// Opens or switches to an app named clearly enough to need no confirmation.
pub(crate) fn open_app(req: &DecideRequest, norm: &str) -> Option<Action> {
    if not_a_command(norm) || requires_message_tool(norm) || opens_new_document(norm) || is_compound_or_compose_request(norm) {
        return None;
    }
    let app = resolve_app(&extract_open_target(norm)?, &req.apps, false)?;
    Some(Action::OpenApp {
        app_id: app.id.clone(),
        app_name: app.name.clone(),
    })
}

fn decide_command(req: &DecideRequest, raw: &str, norm: &str) -> Option<Action> {
    if not_a_command(norm) {
        return None;
    }

    if requires_message_tool(norm) || opens_new_document(norm) {
        return None;
    }

    // Explicit literal type / send-message / key desktop commands (handled locally in <1s without a cloud round-trip).
    if req.computer_use_allowed {
        if let Some(action) = extract_type_in_app(raw, norm, &req.apps) {
            return Some(action);
        }
        match extract_plan(raw, norm, &req.apps) {
            PlanMatch::Plan(plan) => return Some(plan),
            PlanMatch::Rejected => return None,
            PlanMatch::None => {}
        }
        if let Some(step) = extract_key_press_step(strip_leading_polite(norm)) {
            return Some(Action::Plan {
                local_task: vec![step],
                cloud_task: None,
            });
        }
    }

    if is_compound_or_compose_request(norm) {
        return None;
    }

    // Recording commands (when meetings are enabled).
    if req.meetings_enabled {
        if let Some(rec) = match_recording(norm, req.recording_active) {
            return Some(rec);
        }
    }

    // App quit / stop-in-background commands (must match a currently running app).
    if let Some((query, force)) = extract_quit_target(norm) {
        if let Some(app) = resolve_app(&query, &req.apps, true) {
            return Some(Action::QuitApp {
                app_id: app.id.clone(),
                app_name: app.name.clone(),
                force,
            });
        }
        let suggestions = suggest_apps(&query, &req.apps, true);
        if !suggestions.is_empty() {
            return Some(Action::ConfirmApp {
                intent: "quit",
                force,
                spoken: query,
                candidates: suggestions.into_iter().cloned().collect(),
            });
        }
        return None;
    }

    // App open / switch / bring-to-front commands (running or installed apps).
    if let Some(action) = open_app(req, strip_leading_fillers(norm)) {
        return Some(action);
    }
    let open_query = extract_open_target(norm);

    // Open an app and navigate to a named control/thread/channel/tab inside it.
    if let Some((app, target)) = extract_open_in_app(norm, &req.apps) {
        return Some(Action::OpenInApp {
            app_id: app.id,
            app_name: app.name,
            target,
        });
    }

    // Explicit click / select on a named control in the frontmost allowed window.
    if let Some(target) = extract_click_control(norm) {
        return Some(Action::ClickControl { target });
    }

    if let Some(query) = open_query {
        let suggestions = suggest_apps(&query, &req.apps, false);
        if !suggestions.is_empty() {
            return Some(Action::ConfirmApp {
                intent: "open",
                force: false,
                spoken: query,
                candidates: suggestions.into_iter().cloned().collect(),
            });
        }
    }

    None
}

pub fn normalize(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut prev_space = true;
    for ch in text.chars() {
        let mapped = strip_diacritic(ch.to_ascii_lowercase());
        if mapped.is_alphanumeric() {
            out.push(mapped);
            prev_space = false;
        } else if !prev_space {
            out.push(' ');
            prev_space = true;
        }
    }
    out.trim().to_string()
}

fn strip_diacritic(ch: char) -> char {
    match ch {
        'á' | 'à' | 'â' | 'ã' | 'ä' | 'Á' | 'À' | 'Â' | 'Ã' | 'Ä' => 'a',
        'é' | 'è' | 'ê' | 'ë' | 'É' | 'È' | 'Ê' | 'Ë' => 'e',
        'í' | 'ì' | 'î' | 'ï' | 'Í' | 'Ì' | 'Î' | 'Ï' => 'i',
        'ó' | 'ò' | 'ô' | 'õ' | 'ö' | 'Ó' | 'Ò' | 'Ô' | 'Õ' | 'Ö' => 'o',
        'ú' | 'ù' | 'û' | 'ü' | 'Ú' | 'Ù' | 'Û' | 'Ü' => 'u',
        'ç' | 'Ç' => 'c',
        'ñ' | 'Ñ' => 'n',
        other => other.to_lowercase().next().unwrap_or(other),
    }
}

fn has_phrase(haystack: &str, phrase: &str) -> bool {
    let padded = format!(" {haystack} ");
    padded.contains(&format!(" {phrase} "))
}

/// Returns true when the utterance is an explicit cancellation, prohibition, reported speech, or
/// informational question that must never trigger a local action (even in Tier 1 `d1-2B`).
pub fn blocks_local_action(raw: &str) -> bool {
    let norm = normalize(raw);
    !norm.is_empty() && (requires_message_tool(&norm) || opens_new_document(&norm) || blocks_normalized(&norm))
}

pub fn forbids_action(raw: &str) -> bool {
    is_explicit_cancel_or_prohibition(&normalize(raw))
}

fn opens_new_document(norm: &str) -> bool {
    let Some(rest) = strip_leading_polite(norm).strip_prefix("open ") else { return false };
    let mut words = rest.strip_prefix("a ").unwrap_or(rest).split_whitespace();
    matches!(words.next(), Some("blank" | "fresh" | "new" | "empty"))
        && matches!(words.next(), Some("page" | "document" | "file" | "note"))
}

fn requires_message_tool(norm: &str) -> bool {
    (has_phrase(norm, "draft") && (has_phrase(norm, "message") || has_phrase(norm, "text")))
        || has_phrase(norm, "rascunho de mensagem")
        || ((has_phrase(norm, "messages") || has_phrase(norm, "imessage"))
            && (has_phrase(norm, "send") || has_phrase(norm, "message")))
}

fn blocks_normalized(norm: &str) -> bool {
    is_explicit_cancel_or_prohibition(norm)
        || is_informational_question(strip_leading_polite(norm))
        || is_compound_or_compose_request(norm)
}

pub(crate) fn not_a_command(norm: &str) -> bool {
    norm.is_empty()
        || is_explicit_cancel_or_prohibition(norm)
        || is_informational_question(strip_leading_polite(norm))
        || is_general_negation(norm)
}

/// Pre-filter for message extraction: blocks prohibitions and questions without rejecting
/// negations that may appear inside the dictated message body ("draft to Ana: I don't need a ride").
pub(crate) fn blocks_compose_prefilter(norm: &str) -> bool {
    norm.is_empty()
        || is_explicit_cancel_or_prohibition(norm)
        || is_informational_question(strip_leading_polite(norm))
}

pub(crate) fn is_compound_or_compose_request(norm: &str) -> bool {
    const PHRASES: &[&str] = &[
        "and then",
        "and send",
        "and write",
        "and type",
        "and ask",
        "and tell",
        "and reply",
        "and message",
        "and post",
        "and email",
        "send a message",
        "send message",
        "with the following",
        "asking for",
        "saying",
        "e depois",
        "e manda",
        "e envia",
        "e escreve",
        "e responde",
        "manda uma mensagem",
        "envia uma mensagem",
        "dizendo",
    ];
    PHRASES.iter().any(|p| has_phrase(norm, p))
}

fn is_explicit_cancel_or_prohibition(norm: &str) -> bool {
    const PHRASES: &[&str] = &[
        "never mind",
        "nevermind",
        "cancel that",
        "leave it alone",
        "changed my mind",
        "don t send",
        "do not send",
        "don t run",
        "do not run",
        "nao envie",
        "nao execute",
        "don t open",
        "dont open",
        "do not open",
        "don t quit",
        "dont quit",
        "do not quit",
        "don t stop",
        "dont stop",
        "do not stop",
        "don t close",
        "dont close",
        "do not close",
        "don t kill",
        "dont kill",
        "do not kill",
        "don t start",
        "dont start",
        "do not start",
        "don t record",
        "dont record",
        "do not record",
        "i already",
        "already opened",
        "already closed",
        "already stopped",
        "if i ever",
        "my colleague said",
        "he said",
        "she said",
        "deixa pra la",
        "deixa para la",
        "deixa quieto",
        "esquece",
        "cancela",
        "mudei de ideia",
        "ja abri",
        "ja fechei",
        "ja parei",
        "nao abra",
        "nao abre",
        "nao feche",
        "nao fecha",
        "nao pare",
        "nao para",
        "nao mate",
        "nao grave",
        "nao comeca",
        "nao comece",
        "se eu precisar",
        "disse pra",
        "disse para",
        "eu ia pedir",
    ];
    let padded = format!(" {norm} ");
    if PHRASES.iter().any(|p| padded.contains(&format!(" {p} "))) {
        return true;
    }
    // Catch "leave <app> alone" / "deixa o <app> quieto" patterns.
    if padded.contains(" leave ") && padded.contains(" alone ") {
        return true;
    }
    if (padded.contains(" deixa ") || padded.contains(" deixe ")) && padded.contains(" quieto ") {
        return true;
    }
    false
}

fn is_general_negation(norm: &str) -> bool {
    const NEGATIONS: &[&str] = &["don t", "dont", "do not", "no need", "nao ", "nao precisa"];
    let padded = format!(" {norm} ");
    NEGATIONS.iter().any(|p| {
        if p.ends_with(' ') {
            padded.contains(&format!(" {p}"))
        } else {
            padded.contains(&format!(" {p} "))
        }
    })
}

/// Every place a sentence can move on to its next part, as (end of the part before, separator).
pub(crate) fn clause_breaks(lower: &str) -> Vec<(usize, &str)> {
    const SEPARATORS: &[&str] = &[", ", ". ", "; ", " and ", " then ", " e ", " depois ", " to ", " pra ", " para "];
    let mut breaks: Vec<_> = SEPARATORS.iter().flat_map(|separator| lower.match_indices(separator)).collect();
    breaks.sort_unstable();
    breaks
}

/// The app a request for the assistant starts by opening, so it comes up without waiting for the assistant.
pub(crate) fn opens_first(req: &DecideRequest) -> Option<AppInfo> {
    if req.awaiting_answer || (req.assistant_busy && !interrupts(req)) {
        return None;
    }
    let lower = req.text.to_lowercase();
    let breaks = clause_breaks(&lower);
    breaks.iter().find_map(|&(end, separator)| {
        let Action::OpenApp { app_id, .. } = open_app(req, strip_leading_fillers(&normalize(&lower[..end])))? else { return None };
        let next = end + separator.len();
        let next_end = breaks.iter().map(|&(at, _)| at).find(|&at| at >= next).unwrap_or(lower.len());
        let changed_mind = is_explicit_cancel_or_prohibition(&normalize(&lower[next..next_end]));
        req.apps.iter().find(|app| app.id == app_id && !changed_mind).cloned()
    })
}

/// "Open T3 Code and see if the tests passed" wants more than the app, so opening it would drop the rest.
pub(crate) fn asks_for_more(text: &str, apps: &[AppInfo]) -> bool {
    const COURTESY: &[&str] = &[
        "please", "thanks", "thank you", "thank you so much", "por favor", "obrigado", "obrigada", "bring it to the front",
        "bring it to front", "bring it up", "show it", "show it to me", "focus it", "focus on it", "right now", "now", "agora",
    ];
    let lower = text.to_lowercase();
    clause_breaks(&lower).into_iter().any(|(at, separator)| {
        let rest = normalize(&lower[at + separator.len()..]);
        let rest = strip_leading_polite(["and ", "then ", "e "].iter().find_map(|word| rest.strip_prefix(word)).unwrap_or(&rest));
        let is_purpose = matches!(separator, " to " | " pra " | " para ");
        !rest.is_empty() && !COURTESY.contains(&rest) && (!is_purpose || is_task(rest)) && matches!(mentioned_app(&lower[..at], apps), AppMention::Named(_))
    })
}

fn is_informational_question(norm: &str) -> bool {
    const PREFIXES: &[&str] = &[
        "how do i ",
        "how can i ",
        "how to ",
        "show me how ",
        "walk me through ",
        "help me set up ",
        "me ajuda a configurar ",
        "me ajude a configurar ",
        "ayudame a configurar ",
        "explicame ",
        "what is ",
        "whats ",
        "what s ",
        "why ",
        "where ",
        "when ",
        "who ",
        "is it ",
        "explain ",
        "translate ",
        "como faco ",
        "como eu ",
        "qual e ",
        "qual o ",
        "qual a ",
        "por que ",
        "porque ",
        "onde ",
        "quando ",
        "quem ",
        "e uma boa ",
        "explica ",
        "traduz ",
    ];
    PREFIXES.iter().any(|p| norm.starts_with(p))
}

fn match_recording(norm: &str, recording_active: bool) -> Option<Action> {
    // Reject mixed/ambiguous utterances like "start or stop recording".
    if has_phrase(norm, "or") || has_phrase(norm, "ou") {
        return None;
    }

    const STOP_PHRASES: &[&str] = &[
        "stop recording",
        "end recording",
        "end the recording",
        "end the meeting recording",
        "finish recording",
        "turn off the recorder",
        "turn off recording",
        "para de gravar",
        "parar de gravar",
        "encerra a gravacao",
        "encerrar a gravacao",
        "encerra gravacao",
        "termina a gravacao",
        "desliga o gravador",
        "desliga a gravacao",
    ];
    if STOP_PHRASES.iter().any(|p| has_phrase(norm, p)) {
        return if recording_active {
            Some(Action::StopRecording)
        } else {
            Some(Action::StopRecording)
        };
    }

    const START_PHRASES: &[&str] = &[
        "start recording",
        "begin recording",
        "record this meeting",
        "record this call",
        "record the meeting",
        "record the call",
        "capture the rest of this call",
        "get this call on the record",
        "comeca a gravar",
        "comecar a gravar",
        "inicia a gravacao",
        "iniciar a gravacao",
        "grava essa reuniao",
        "grava esta reuniao",
        "grava essa chamada",
        "grava essa ligacao",
        "grava o resto dessa ligacao",
    ];
    if START_PHRASES.iter().any(|p| has_phrase(norm, p)) {
        return Some(Action::StartRecording);
    }

    None
}

/// The names of Hexpert's own Stop Listening and Quit commands. d1 recognizes every other way to ask.
pub(crate) fn control_hexpert(req: &DecideRequest, norm: &str) -> Option<Action> {
    let bare = || matches!(strip_leading_fillers(norm), "quit" | "exit").then_some(Action::QuitHexpert);
    let last_clause = || last_clause(&req.text).and_then(|(_, tail)| hexpert_command(&normalize(tail)));
    hexpert_command(norm).or_else(bare).or_else(last_clause)
        .filter(|action| *action == Action::QuitHexpert || req.continuous_mode)
}

/// Splits speech before its last clause. A command said right after other words often follows only a comma.
pub(crate) fn last_clause(text: &str) -> Option<(&str, &str)> {
    let body = text.trim_end_matches(|c: char| !c.is_alphanumeric());
    let before = |end: usize| body[..end].rfind(['.', '!', '?', ',']).map_or(0, |mark| mark + 1);
    let mut cut = before(body.len());
    // "…, Hexpert, stop listening" calls Hexpert by name first.
    if cut > 0 && matches!(normalize(&body[before(cut - 1)..cut]).as_str(), "hexpert" | "expert" | "hey hexpert") {
        cut = before(cut - 1);
    }
    if cut == 0 {
        return None;
    }
    Some((text[..cut].trim_end_matches([',', ' ']), text[cut..].trim()))
}

pub(crate) fn hexpert_command(norm: &str) -> Option<Action> {
    if not_a_command(norm) {
        return None;
    }
    let command = strip_leading_fillers(norm);
    let stops_listening = |command: &str| matches!(
        command,
        "stop yourself" | "stop listening" | "para de ouvir" | "para de escutar" | "pare de ouvir" | "pare de escutar"
    ) || command.strip_prefix("stop ").is_some_and(|word| edit_distance(word, "listening") <= 2);
    let plain = [" to me", " now", " please"].iter().find_map(|end| command.strip_suffix(end)).unwrap_or(command);
    if stops_listening(plain) {
        return Some(Action::StopListening);
    }
    if matches!(command, "shut yourself down" | "shut yourself off" | "turn yourself off" | "turn off yourself") {
        return Some(Action::QuitHexpert);
    }
    let (name, _) = extract_quit_target(command)?;
    // Includes what the speech model writes for "Hexpert" and "yourself".
    matches!(
        name.as_str(),
        "hexpert" | "hexperts" | "expert" | "experts" | "hex pert" | "hexpad" | "hex pad" | "hexbird" | "hex bird"
            | "yourself" | "yourselves" | "your self" | "voce mesmo"
    )
    .then_some(Action::QuitHexpert)
}

/// Drops the polite openers and spoken filler before a command ("um, okay, now type this").
pub(crate) fn strip_leading_fillers(mut s: &str) -> &str {
    const FILLERS: &[&str] = &[
        "uh", "um", "ok", "okay", "now", "so", "no", "yeah", "yes", "alright", "and", "just", "agora", "ta", "beleza", "expert", "expat",
    ];
    loop {
        let polite = strip_leading_polite(s);
        let next = FILLERS.iter().find_map(|word| polite.strip_prefix(word)?.strip_prefix(' ')).unwrap_or(polite);
        if next.len() == s.len() {
            return s;
        }
        s = next;
    }
}

pub(crate) fn strip_courtesy(mut text: &str) -> &str {
    while let Some(rest) = [
        " please", " now", " right now", " thanks", " thank you", " for me", " hexpert", " por favor", " agora", " pra mim", " ai",
    ].iter().find_map(|end| text.strip_suffix(end)) {
        text = rest;
    }
    text
}

pub(crate) fn is_stop_action_command(norm: &str) -> bool {
    const EXACT: &[&str] = &[
        "stop",
        "stop it",
        "stop that",
        "stop doing that",
        "stop doing this",
        "stop now",
        "stop please",
        "please stop",
        "cancel",
        "cancel that",
        "cancel it",
        "abort",
        "never mind",
        "nevermind",
        "forget it",
        "forget that",
        "leave it",
        "leave it alone",
        "hold on",
        "wait",
        "wait a second",
        "wait a sec",
        "hang on",
        "don t do that",
        "dont do that",
        "do not do that",
        "para",
        "para com isso",
        "pode parar",
        "cancela",
        "cancela isso",
        "espera",
        "espera ai",
        "deixa pra la",
    ];
    fn matches_exact(s: &str) -> bool {
        if EXACT.contains(&s) {
            return true;
        }
        // Handle urgent repeated stop words ("stop, stop", "wait wait", "para para").
        let mut collapsed = Vec::new();
        let mut count = 0usize;
        for word in s.split_whitespace() {
            count += 1;
            if collapsed.last().copied() != Some(word) {
                collapsed.push(word);
            }
        }
        collapsed.len() < count && EXACT.contains(&collapsed.join(" ").as_str())
    }
    const FILLERS: &[&str] = &[
        "oh ", "uh ", "um ", "hey ", "hey hexpert ", "hexpert ", "actually ", "wait ", "no ", "oi ", "ei ",
    ];
    let mut s = norm;
    loop {
        if matches_exact(s) {
            return true;
        }
        let mut changed = false;
        for f in FILLERS {
            if let Some(rest) = s.strip_prefix(f) {
                let trimmed = rest.trim_start();
                if !trimmed.is_empty() {
                    s = trimmed;
                    changed = true;
                    break;
                }
            }
        }
        if !changed {
            return false;
        }
    }
}

/// Whether the request explicitly drops the running task ("wait, never mind, open Safari") rather than adding one.
pub fn interrupts(req: &DecideRequest) -> bool {
    let norm = normalize(req.text.trim());
    is_stop_action_command(&norm)
        || (strip_interrupt_prefix(&norm).is_some() && decide_command(req, req.text.trim(), &norm).is_none())
}

pub fn after_current(req: &DecideRequest) -> bool {
    if !req.assistant_busy || req.awaiting_answer {
        return false;
    }
    let norm = normalize(&req.text);
    let command = strip_leading_polite(&norm);
    let Some(rest) = following_command(command) else { return false };
    !rest.is_empty() && !is_stop_action_command(rest) && strip_interrupt_prefix(rest).is_none()
        && !["don t ", "dont ", "do not ", "nao "].iter().any(|prefix| rest.starts_with(prefix))
}

fn following_command(command: &str) -> Option<&str> {
    [
        "after that ", "and then ", "then ", "when you re done ", "once you re done ",
        "when you are done ", "once you are done ", "once that s done ", "once that is done ",
        "e depois ", "depois disso ", "depois ",
    ].iter().find_map(|prefix| command.strip_prefix(prefix)).map(strip_leading_polite)
}

fn strip_interrupt_prefix(norm: &str) -> Option<&str> {
    let s = norm
        .strip_prefix("oh ")
        .or_else(|| norm.strip_prefix("actually "))
        .or_else(|| norm.strip_prefix("hey "))
        .or_else(|| norm.strip_prefix("no "))
        .unwrap_or(norm)
        .trim_start();

    const PREFIXES: &[&str] = &[
        "stop doing that and ",
        "stop doing that ",
        "stop doing this and ",
        "stop doing this ",
        "stop that and ",
        "stop that ",
        "stop it and ",
        "stop it ",
        "stop and ",
        "stop ",
        "cancel that and ",
        "cancel that ",
        "cancel and ",
        "never mind ",
        "nevermind ",
        "wait never mind ",
        "wait nevermind ",
        "hold on and ",
        "hold on ",
        "wait a second ",
        "wait ",
        "para com isso e ",
        "para com isso ",
        "para e ",
        "cancela e ",
        "espera ",
    ];
    for p in PREFIXES {
        if let Some(rest) = s.strip_prefix(p) {
            let trimmed = rest.trim();
            if trimmed.split_whitespace().count() >= 2 {
                // Don't strip "stop <appName>" when it's a direct quit command ("stop opencode").
                if *p == "stop " {
                    let first = trimmed.split_whitespace().next().unwrap_or("");
                    if !matches!(
                        first,
                        "open" | "close" | "quit" | "kill" | "launch" | "switch" | "go" | "type" | "write" | "send"
                            | "click" | "scroll" | "abre" | "fecha" | "manda" | "envia" | "please" | "can"
                    ) {
                        continue;
                    }
                }
                return Some(trimmed);
            }
        }
    }
    None
}

pub fn names_hexpert(text: &str) -> bool {
    let norm = normalize(text);
    has_phrase(&norm, "hexpert") || has_phrase(&norm, "expert")
}

/// A sentence abandoned mid-way ("um yeah i'll be the record and"). Whether finished speech is meant for
/// Hexpert is d1's call.
pub(crate) fn trails_off(norm: &str) -> bool {
    norm.split_whitespace().last().is_some_and(leaves_open)
}

/// The transcript closes with a full stop, a question mark or an exclamation mark, and not on a word that needs another.
pub(crate) fn ends_sentence(text: &str) -> bool {
    text.trim_end().ends_with(['.', '?', '!']) && !trails_off(&normalize(text))
}

fn leaves_open(word: &str) -> bool {
    matches!(word, "and" | "or" | "the" | "a" | "an" | "to" | "of" | "um" | "uh" | "but" | "so" | "because")
}

pub(crate) fn strip_trailing_off(mut text: &str) -> &str {
    loop {
        text = text.trim_end();
        let (head, last) = text.rsplit_once(char::is_whitespace).unwrap_or(("", text));
        if text.is_empty() || !leaves_open(&normalize(last)) {
            return text;
        }
        text = head;
    }
}

pub(crate) fn strip_leading_filler(mut text: &str) -> &str {
    loop {
        text = text.trim_start();
        let Some(rest) = ["uh", "um"].iter().find_map(|filler| {
            let head = text.get(..filler.len())?;
            head.eq_ignore_ascii_case(filler).then(|| &text[filler.len()..])
        }) else { return text };
        let next = rest.trim_start_matches(|c: char| !c.is_alphanumeric());
        if next.len() == rest.len() && !rest.is_empty() {
            return text;
        }
        text = next;
    }
}

pub(crate) fn strip_leading_polite(mut s: &str) -> &str {
    const LEADING: &[&str] = &[
        "hey hexpert ",
        "hexpert ",
        "actually ",
        "na verdade ",
        "please ",
        "por favor ",
        "can you please ",
        "could you please ",
        "can you ",
        "could you ",
        "would you ",
        "pode ",
        "voce pode ",
        "por favor pode ",
        "i want to ",
        "i need to ",
        "i need ",
        "quero ",
        "preciso ",
    ];
    loop {
        let mut changed = false;
        for prefix in LEADING {
            if let Some(rest) = s.strip_prefix(prefix) {
                s = rest.trim_start();
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }
    s
}

/// Extracts explicit literal type/write/send-message desktop commands so they run locally in <1s
/// without waking a cloud reasoning model. Leaves open-ended compose tasks ("asking for...",
/// "explaining why...") for the cloud assistant.
enum PlanMatch {
    Plan(Action),
    Rejected,
    None,
}

fn extract_plan(raw: &str, norm: &str, apps: &[AppInfo]) -> PlanMatch {
    // Keep native Mail/Messages/Contacts drafting & sending routed to Mac Integrations (`ActionsMCP`).
    if is_native_integration_request(norm) {
        return PlanMatch::None;
    }

    let clauses = split_plan_clauses(raw);
    if clauses.len() < 2 {
        return PlanMatch::None;
    }

    let mut local_task: Vec<LocalStep> = Vec::new();
    let mut consumed = 0usize;
    let mut submits_key = false;

    for (idx, clause_raw) in clauses.iter().enumerate() {
        let mut clause_norm = normalize(clause_raw);
        if idx > 0 {
            for seq in ["and then ", "then ", "and ", "e depois ", "depois ", "e "] {
                if let Some(rest) = clause_norm.strip_prefix(seq) {
                    clause_norm = rest.trim_start().to_string();
                    break;
                }
            }
        }
        if clause_norm.is_empty() {
            consumed = idx + 1;
            continue;
        }
        if submits_key {
            // Never consume or execute any further clause (e.g. a correction) after a submitting Return step.
            return PlanMatch::Rejected;
        }
        if let Some(steps) = parse_plan_clause(clause_raw, &clause_norm, apps, idx == clauses.len() - 1) {
            let ended_with_type = matches!(steps.last(), Some(LocalStep::TypeText { .. }));
            if steps.iter().any(|s| matches!(s, LocalStep::Hotkey { key, .. } if key == "return")) {
                submits_key = true;
            }
            local_task.extend(steps);
            consumed = idx + 1;
            if ended_with_type {
                break;
            }
        } else if matches!(
            local_task.last(),
            Some(LocalStep::Hotkey { key, modifiers, .. }) if key == "tab" && modifiers.is_empty()
        ) && matches!(
            strip_leading_polite(&clause_norm),
            "send" | "send it" | "submit" | "submit it" | "confirm" | "envia" | "manda"
        ) {
            local_task.push(LocalStep::Hotkey {
                key: "return".into(),
                modifiers: vec![],
                label: "Press Return".into(),
            });
            submits_key = true;
            consumed = idx + 1;
        } else {
            break;
        }
    }

    let has_trailing_cancel = consumed < clauses.len() && {
        let remainder = clauses[consumed..].join(", ");
        let rem_norm = normalize(&remainder);
        let cancel_segment = |segment: &str| {
            let mut s_norm = normalize(segment);
            for conj in ["but ", "and ", "actually ", "mas ", "pero ", "no "] {
                if let Some(rest) = s_norm.strip_prefix(conj) {
                    s_norm = rest.trim_start().to_string();
                }
            }
            !s_norm.is_empty()
                && (is_stop_action_command(&s_norm)
                    || is_explicit_cancel_or_prohibition(&s_norm)
                    || is_general_negation(&s_norm))
        };
        cancel_segment(&rem_norm)
            || clauses[consumed..].iter().any(|clause| {
                cancel_segment(clause)
                    || clause
                        .split(['.', '!', '?', ';'])
                        .any(cancel_segment)
            })
    };

    if !local_task.is_empty() && has_trailing_cancel {
        return PlanMatch::Rejected;
    }

    // Require at least 2 local steps so single-app cloud delegations (e.g. "Open Slack and send Ana a message")
    // stay on the existing delegate + speculative pre-launch path.
    if local_task.len() < 2 {
        return PlanMatch::None;
    }

    let cloud_task = if consumed < clauses.len() {
        let remainder = clauses[consumed..].join(", ").trim().to_string();
        if remainder.is_empty() { None } else { Some(remainder) }
    } else {
        None
    };

    if cloud_task.is_some() && submits_key {
        // Never execute a local send plan when any trailing clause qualifies or modifies it.
        return PlanMatch::Rejected;
    }

    PlanMatch::Plan(Action::Plan {
        local_task,
        cloud_task,
    })
}

fn is_native_integration_request(norm: &str) -> bool {
    const MARKERS: &[&str] = &[
        "draft a message",
        "draft message",
        "write a draft message",
        "send a message",
        "send message",
        "text message",
        "imessage",
        "draft an email",
        "draft email",
        "send an email",
        "find contact",
        "look up contact",
        "rascunho de mensagem",
        "rascunho de email",
        "enviar mensagem",
        "mandar mensagem",
    ];
    MARKERS.iter().any(|m| has_phrase(norm, m))
}

/// Splits a multi-step spoken utterance into clauses while keeping literal text after `type`/`write`/`saying` intact.
fn split_plan_clauses(raw: &str) -> Vec<String> {
    let mut clauses: Vec<String> = Vec::new();
    let mut rest = raw.trim();
    const SEPS: &[&str] = &[
        ", and then ",
        ", then ",
        ", and ",
        " and then ",
        " then ",
        ". ",
        "! ",
        "? ",
        "; ",
        ", ",
        " and ",
        ", e depois ",
        " e depois ",
        " depois ",
        " e ",
    ];

    while !rest.is_empty() {
        let rest_norm = normalize(rest);
        // Never split inside the literal payload of a typing/writing/asking tail clause.
        if starts_with_literal_or_creative_tail(&rest_norm) {
            clauses.push(rest.trim().to_string());
            break;
        }

        let lower = rest.to_lowercase();
        let mut earliest: Option<(usize, usize)> = None;
        for sep in SEPS {
            if let Some(pos) = lower.find(sep) {
                if pos > 0 {
                    let candidate = (pos, sep.len());
                    if earliest.map_or(true, |(best_pos, best_len)| {
                        pos < best_pos || (pos == best_pos && sep.len() > best_len)
                    }) {
                        earliest = Some(candidate);
                    }
                }
            }
        }

        if let Some((pos, sep_len)) = earliest {
            let head = rest[..pos].trim().trim_end_matches(['.', ',', ';']);
            if !head.is_empty() {
                clauses.push(head.to_string());
            }
            rest = rest[pos + sep_len..].trim();
        } else {
            clauses.push(rest.trim().to_string());
            break;
        }
    }
    clauses
}

fn starts_with_literal_or_creative_tail(clause_norm: &str) -> bool {
    const PREFIXES: &[&str] = &[
        "type ",
        "write ",
        "enter ",
        "ask ",
        "draft ",
        "compose ",
        "reply ",
        "summarize ",
        "explain ",
        "digita ",
        "escreve ",
        "escreva ",
        "pergunta ",
        "resume ",
    ];
    PREFIXES.iter().any(|p| clause_norm.starts_with(p))
}

fn parse_plan_clause(
    clause_raw: &str,
    clause_norm: &str,
    apps: &[AppInfo],
    is_last: bool,
) -> Option<Vec<LocalStep>> {
    let s = strip_leading_polite(clause_norm);

    // 1. Open / switch / focus an app.
    if let Some(app_query) = extract_open_target(s) {
        if let Some(app) = resolve_app(&app_query, apps, false) {
            return Some(vec![LocalStep::OpenApp {
                app_id: app.id.clone(),
                app_name: app.name.clone(),
            }]);
        }
    }

    // 2. Open an app AND navigate to a named control inside the same clause ("open T3 Code in Unblock").
    if let Some((app, target)) = extract_open_in_app(s, apps) {
        return Some(vec![
            LocalStep::OpenApp {
                app_id: app.id,
                app_name: app.name,
            },
            LocalStep::ClickControl { target },
        ]);
    }

    // 3. Standard cross-app shortcut intents ("create a new document/note/file/window", "new tab", "press tab", etc.).
    if let Some(step) = extract_hotkey_step(s).or_else(|| extract_key_press_step(s)) {
        return Some(vec![step]);
    }

    // 4. Multi-step UI creation/navigation ("start a new thread on Purpose Monorepo").
    if let Some(steps) = extract_new_thread_steps(s, apps) {
        return Some(steps);
    }

    // 5. Explicit click / select / open a control/tab/project/channel.
    if let Some(target) = extract_click_control(s) {
        return Some(vec![LocalStep::ClickControl { target }]);
    }

    // 6. Scroll clause ("scroll down", "scroll up").
    if let Some(direction) = extract_scroll_direction(s) {
        return Some(vec![LocalStep::Scroll { direction }]);
    }

    // 7. Literal type clause (only allowed as the final clause so we never mis-split literal text).
    if is_last {
        if let Some(step) = extract_literal_type_clause(clause_raw, s) {
            return Some(vec![step]);
        }
    }

    None
}

fn extract_hotkey_step(s: &str) -> Option<LocalStep> {
    const NEW_DOC_PHRASES: &[&str] = &[
        "create a new document",
        "create new document",
        "start a new document",
        "make a new document",
        "open a new document",
        "new document",
        "create a new file",
        "create new file",
        "new file",
        "create a new note",
        "new note",
        "open a new window",
        "new window",
        "cria um novo documento",
        "criar um novo documento",
        "novo documento",
        "nova nota",
        "nova janela",
    ];
    if NEW_DOC_PHRASES.contains(&s) {
        return Some(LocalStep::Hotkey {
            key: "n".into(),
            modifiers: vec!["cmd".into()],
            label: "New document".into(),
        });
    }

    const NEW_TAB_PHRASES: &[&str] = &[
        "open a new tab",
        "open new tab",
        "create a new tab",
        "start a new tab",
        "new tab",
        "abre uma nova aba",
        "abrir nova aba",
        "nova aba",
    ];
    if NEW_TAB_PHRASES.contains(&s) {
        return Some(LocalStep::Hotkey {
            key: "t".into(),
            modifiers: vec!["cmd".into()],
            label: "New tab".into(),
        });
    }

    const CLOSE_TAB_PHRASES: &[&str] = &[
        "close this tab",
        "close the tab",
        "close tab",
        "fecha essa aba",
        "fechar aba",
    ];
    if CLOSE_TAB_PHRASES.contains(&s) {
        return Some(LocalStep::Hotkey {
            key: "w".into(),
            modifiers: vec!["cmd".into()],
            label: "Close tab".into(),
        });
    }

    const FIND_PHRASES: &[&str] = &["open find", "open search", "find in page", "abrir busca"];
    if FIND_PHRASES.contains(&s) {
        return Some(LocalStep::Hotkey {
            key: "f".into(),
            modifiers: vec!["cmd".into()],
            label: "Find".into(),
        });
    }

    None
}

fn extract_key_press_step(s: &str) -> Option<LocalStep> {
    const PREFIXES: &[&str] = &[
        "press ", "hit ", "tap ", "aperta ", "apertar ", "pressiona ", "pressionar ",
    ];
    let rest = PREFIXES.iter().find_map(|p| s.strip_prefix(p))?.trim();
    let rest = rest.strip_prefix("the ").or_else(|| rest.strip_prefix("a ")).unwrap_or(rest);
    let rest = rest.strip_suffix(" key").unwrap_or(rest).trim();
    let mut modifiers: Vec<String> = Vec::new();
    let mut parts = rest.split_whitespace().peekable();
    while let Some(&word) = parts.peek() {
        let modifier = match word {
            "cmd" | "command" => Some("cmd"),
            "shift" => Some("shift"),
            "option" | "alt" => Some("option"),
            "ctrl" | "control" => Some("ctrl"),
            _ => None,
        };
        if let Some(m) = modifier {
            if !modifiers.iter().any(|existing| existing == m) {
                modifiers.push(m.into());
            }
            parts.next();
        } else {
            break;
        }
    }
    let key_word = parts.next()?;
    if parts.next().is_some() {
        return None;
    }
    let (key, display) = match key_word {
        "tab" => ("tab", "Tab"),
        "enter" | "return" => ("return", "Return"),
        "escape" | "esc" => ("escape", "Escape"),
        "space" | "spacebar" => ("space", "Space"),
        "delete" | "backspace" => ("delete", "Delete"),
        "up" => ("up", "Up"),
        "down" => ("down", "Down"),
        "left" => ("left", "Left"),
        "right" => ("right", "Right"),
        _ => return None,
    };
    let label = if modifiers.is_empty() {
        format!("Press {display}")
    } else {
        format!("Press {}+{display}", modifiers.join("+"))
    };
    Some(LocalStep::Hotkey {
        key: key.into(),
        modifiers,
        label,
    })
}

fn extract_new_thread_steps(s: &str, apps: &[AppInfo]) -> Option<Vec<LocalStep>> {
    const PREFIXES: &[&str] = &[
        "start a new thread ",
        "start new thread ",
        "create a new thread ",
        "create new thread ",
        "open a new thread ",
        "new thread ",
        "comeca uma nova thread ",
        "cria uma nova thread ",
        "nova thread ",
    ];
    let rest = PREFIXES.iter().find_map(|p| s.strip_prefix(p))?;
    let project_raw = rest
        .strip_prefix("on ")
        .or_else(|| rest.strip_prefix("in "))
        .or_else(|| rest.strip_prefix("for "))
        .or_else(|| rest.strip_prefix("no "))
        .or_else(|| rest.strip_prefix("na "))
        .or_else(|| rest.strip_prefix("em "))?;
    let project = clean_target_query(project_raw);
    if project.is_empty()
        || project == "any"
        || project == "any project"
        || project == "a project"
        || project == "project"
        || project.split(' ').any(|word| matches!(word, "without" | "sem"))
        || apps.iter().any(|app| {
            let name = normalize(app.name.split('(').next().unwrap_or_default());
            !name.is_empty() && format!("{project} ").starts_with(&format!("{name} "))
        })
    {
        return None;
    }
    Some(vec![
        LocalStep::ClickControl {
            target: "New thread".into(),
        },
        LocalStep::ClickControl { target: project },
    ])
}

fn extract_scroll_direction(s: &str) -> Option<String> {
    match s {
        "scroll down" | "page down" | "rola pra baixo" | "rolar para baixo" => Some("down".into()),
        "scroll up" | "page up" | "rola pra cima" | "rolar para cima" => Some("up".into()),
        "scroll left" => Some("left".into()),
        "scroll right" => Some("right".into()),
        _ => None,
    }
}

fn extract_literal_type_clause(clause_raw: &str, clause_norm: &str) -> Option<LocalStep> {
    // Reject creative/open-ended compose prompts ("write a short poem", "write an email about...").
    const COMPOSE_MARKERS: &[&str] = &[
        "a short ",
        "a poem",
        "a summary",
        "a polite",
        "a message",
        "a draft",
        "an email",
        "a reply",
        "about ",
        "asking ",
        "explaining ",
        "summarizing ",
        "um poema",
        "um resumo",
        "uma mensagem",
    ];
    if COMPOSE_MARKERS.iter().any(|m| has_phrase(clause_norm, m.trim())) {
        return None;
    }

    const TYPE_PREFIXES: &[&str] = &[
        "type ",
        "enter ",
        "write ",
        "digita ",
        "digite ",
        "escreve ",
        "escreva ",
    ];
    let lower = clause_raw.trim().to_lowercase();
    let matched_prefix = TYPE_PREFIXES.iter().find(|p| lower.starts_with(*p))?;
    let (literal, submit) = split_submission(&clause_raw.trim()[matched_prefix.len()..]);

    // Reject open-ended noun phrases after "write " ("write a greeting", "write something nice").
    if *matched_prefix == "write " || *matched_prefix == "escreve " || *matched_prefix == "escreva " {
        let lit_norm = normalize(literal);
        if lit_norm.starts_with("a ")
            || lit_norm.starts_with("an ")
            || lit_norm.starts_with("some ")
            || lit_norm.starts_with("something ")
            || lit_norm.starts_with("um ")
            || lit_norm.starts_with("uma ")
        {
            return None;
        }
    }

    let cleaned = clean_literal_text(strip_trailing_document_phrase(literal).trim_end_matches('.'));
    if cleaned.is_empty() || cleaned.len() > 500 {
        return None;
    }
    Some(LocalStep::TypeText {
        target: None,
        text: cleaned,
        submit,
    })
}

fn extract_type_in_app(raw: &str, norm: &str, apps: &[AppInfo]) -> Option<Action> {
    // Reject open-ended compose requests that ask the assistant to invent content.
    const COMPOSE_MARKERS: &[&str] = &[
        "asking for",
        "asking them",
        "asking him",
        "asking her",
        "explaining",
        "summarizing",
        "about how",
        "about why",
        "a polite",
        "a message about",
        "an email",
        "a reply about",
        "pedindo para",
        "explicando",
    ];
    if COMPOSE_MARKERS.iter().any(|m| has_phrase(norm, m)) {
        return None;
    }

    // 1. Explicit "send ... saying / with the following / :" pattern (submit = true)
    const SEND_SEPS: &[&str] = &[
        " with the following ",
        " with the following: ",
        " with message ",
        " saying ",
        " saying: ",
        " dizendo ",
        " com a mensagem ",
        " escrevendo ",
    ];
    for sep in SEND_SEPS {
        if let Some((prefix_raw, msg_raw)) = split_case_insensitive(raw, sep) {
            let prefix_norm = normalize(prefix_raw);
            if !has_phrase(&prefix_norm, "send")
                && !has_phrase(&prefix_norm, "message")
                && !has_phrase(&prefix_norm, "manda")
                && !has_phrase(&prefix_norm, "envia")
                && !has_phrase(&prefix_norm, "reply")
            {
                continue;
            }
            let message = clean_literal_text(drop_connective(msg_raw));
            if message.is_empty() || message.len() > 500 {
                continue;
            }
            let Some((named, rest)) = split_channel(&prefix_norm, apps) else { return Some(Action::Delegate) };
            let (opened, target) = extract_app_and_target_for_send(&rest, apps);
            let app = named.or(opened);
            if app.is_some() || target.is_some() {
                return Some(Action::TypeInApp {
                    app_id: app.as_ref().map(|a| a.id.clone()),
                    app_name: app.as_ref().map(|a| a.name.clone()),
                    target,
                    text: message,
                    submit: true,
                });
            }
        }
    }

    // 2. Explicit "open <app> [in <target>] and type/write/send <literal>" pattern
    const AND_TYPE_SEPS: &[(&str, bool)] = &[
        (" and type ", false),
        (" and write ", false),
        (" then type ", false),
        (" then write ", false),
        (" e digita ", false),
        (" e escreve ", false),
        (" and send ", true),
        (" e manda ", true),
        (" e envia ", true),
    ];
    for (sep, submit) in AND_TYPE_SEPS {
        if let Some((prefix_raw, msg_raw)) = split_case_insensitive(raw, sep) {
            let prefix_norm = normalize(prefix_raw);
            let msg_norm = normalize(msg_raw);
            // Don't treat "and send a message..." or "and send Ana a message" as literal text.
            if *submit
                && (has_phrase(&msg_norm, "a message")
                    || has_phrase(&msg_norm, "message to")
                    || has_phrase(&msg_norm, "uma mensagem")
                    || has_phrase(&msg_norm, "an email")
                    || msg_norm.starts_with("message ")
                    || msg_norm.starts_with("it "))
            {
                continue;
            }
            if !*submit
                && (msg_norm.starts_with("a ")
                    || msg_norm.starts_with("an ")
                    || msg_norm.starts_with("some ")
                    || msg_norm.starts_with("um ")
                    || msg_norm.starts_with("uma "))
            {
                continue;
            }
            let (literal, trailing_submit) = split_submission(msg_raw);
            let message = clean_literal_text(strip_trailing_document_phrase(literal));
            if message.is_empty() || message.len() > 500 {
                continue;
            }
            if let Some((app, target)) = extract_open_in_app(&prefix_norm, apps) {
                return Some(Action::TypeInApp {
                    app_id: Some(app.id),
                    app_name: Some(app.name),
                    target: Some(target),
                    text: message,
                    submit: *submit || trailing_submit,
                });
            }
            if let Some(app_query) = extract_open_target(&prefix_norm) {
                if let Some(app) = resolve_app(&app_query, apps, false) {
                    return Some(Action::TypeInApp {
                        app_id: Some(app.id.clone()),
                        app_name: Some(app.name.clone()),
                        target: None,
                        text: message,
                        submit: *submit || trailing_submit,
                    });
                }
            }
        }
    }

    None
}

/// "saying that I might be late" and "dizendo que vou me atrasar" carry the message after the connecting word.
pub(crate) fn drop_connective(msg_raw: &str) -> &str {
    let msg = msg_raw.trim_start();
    let lower = msg.to_lowercase();
    if lower.starts_with("que ") {
        return &msg[4..];
    }
    const SUBJECTS: &[&str] = &[
        "i", "we", "you", "he", "she", "they", "it", "the", "my", "our", "your", "there", "this", "a", "an",
    ];
    match lower.strip_prefix("that ").and_then(|rest| rest.split([' ', '\'', '’']).next()) {
        Some(next) if SUBJECTS.contains(&next) => &msg[5..],
        _ => msg,
    }
}

/// Splits "send a message on WhatsApp to Ana" into the installed app and the rest of the request. `None` when it
/// names a channel that is not installed: the assistant answers instead of typing into whichever app is in front.
fn split_channel(prefix_norm: &str, apps: &[AppInfo]) -> Option<(Option<AppInfo>, String)> {
    const CHANNEL: &[&str] = &[" on ", " via ", " through ", " using ", " pelo ", " pela ", " usando "];
    const PLACE: &[&str] = &[" in ", " no ", " na ", " en ", " por "];
    const END: &[&str] = &[" to ", " for ", " pra ", " pro ", " para ", " a "];
    let padded = format!(" {prefix_norm} ");
    for (markers, must_resolve) in [(CHANNEL, true), (PLACE, false)] {
        for marker in markers {
            let Some(start) = padded.find(marker) else { continue };
            let tail = &padded[start + marker.len()..];
            let end = END.iter().filter_map(|e| tail.find(e)).min().unwrap_or(tail.len());
            let name = clean_app_query(&tail[..end]);
            match resolve_app(&name, apps, false) {
                Some(app) => {
                    let rest = format!("{}{}", &padded[..start], &tail[end..]);
                    return Some((Some(app.clone()), rest.split_whitespace().collect::<Vec<_>>().join(" ")));
                }
                None if must_resolve && !name.is_empty() => return None,
                None => {}
            }
        }
    }
    Some((None, prefix_norm.to_string()))
}

fn extract_app_and_target_for_send(prefix_norm: &str, apps: &[AppInfo]) -> (Option<AppInfo>, Option<String>) {
    let mut app: Option<AppInfo> = None;
    let mut target: Option<String> = None;

    // Extract app from "open <app> and send..." if present.
    for sep in [" and ", " then ", " e "] {
        if let Some((head, tail)) = prefix_norm.split_once(sep) {
            if let Some(app_q) = extract_open_target(head) {
                if let Some(found) = resolve_app(&app_q, apps, false) {
                    app = Some(found.clone());
                }
            } else if let Some((found, t)) = extract_open_in_app(head, apps) {
                app = Some(found);
                target = Some(t);
            }
            if target.is_none() {
                target = extract_thread_target(tail);
            }
            return (app, target);
        }
    }

    target = extract_thread_target(prefix_norm);
    (app, target)
}

fn extract_thread_target(s: &str) -> Option<String> {
    for marker in [" to the ", " to ", " in the ", " in ", " no ", " na ", " pro ", " pra "] {
        if let Some((_, rest)) = s.rsplit_once(marker) {
            let cleaned = clean_target_phrase(rest);
            if !cleaned.is_empty() && cleaned != "open" && cleaned != "current" && cleaned != "document" && cleaned != "chat" {
                return Some(cleaned);
            }
        }
    }
    None
}

fn clean_target_phrase(raw: &str) -> String {
    let mut s = raw.trim().to_string();
    for suffix in [" thread", " channel", " chat", " conversation", " tab", " window", " conversa", " canal"] {
        if let Some(head) = s.strip_suffix(suffix) {
            s = head.trim().to_string();
        }
    }
    for prefix in ["the ", "o ", "a "] {
        if let Some(rest) = s.strip_prefix(prefix) {
            s = rest.trim().to_string();
        }
    }
    s
}

fn strip_trailing_document_phrase(raw: &str) -> &str {
    let lower = raw.to_ascii_lowercase();
    for suffix in [
        " in the document.",
        " in the document",
        " into the document.",
        " into the document",
        " in the editor.",
        " in the editor",
        " in the note.",
        " in the note",
        " no documento.",
        " no documento",
    ] {
        if lower.ends_with(suffix) {
            return &raw[..raw.len() - suffix.len()];
        }
    }
    raw
}

fn split_submission(raw: &str) -> (&str, bool) {
    let literal = raw.trim();
    let command = literal.trim_end_matches(['.', '!', '?']);
    let lower = command.to_ascii_lowercase();
    for tail in [
        " and press enter", " and hit enter", " and press return", " and submit", " and send",
        " e aperta enter", " e envia", " y pulsa enter", " y envia", " y envía",
    ] {
        if let Some(prefix) = lower.strip_suffix(tail) {
            return (command[..prefix.len()].trim_end(), true);
        }
    }
    (literal, false)
}

fn clean_literal_text(raw: &str) -> String {
    let quoted = raw.trim().trim_end_matches(['.', '!', '?']);
    for (start, end) in [('"', '"'), ('\'', '\''), ('“', '”'), ('‘', '’')] {
        if let Some(text) = quoted.strip_prefix(start).and_then(|v| v.strip_suffix(end)) {
            return text.to_owned();
        }
    }
    let mut s = raw.trim().trim_matches(|c| matches!(c, '"' | '\'' | '“' | '”' | '‘' | '’' | ':' | ',')).trim().to_string();
    // Strip common spoken filler hesitation ("um", "uh") cleanly.
    for filler in [" um ", " uh ", " uhm "] {
        while let Some(pos) = s.to_ascii_lowercase().find(filler) {
            s.replace_range(pos..pos + filler.len(), " ");
        }
    }
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn split_case_insensitive<'a>(haystack: &'a str, needle_lower: &str) -> Option<(&'a str, &'a str)> {
    let lower = haystack.to_ascii_lowercase();
    let idx = lower.find(needle_lower)?;
    if haystack.is_char_boundary(idx) && haystack.is_char_boundary(idx + needle_lower.len()) {
        Some((&haystack[..idx], &haystack[idx + needle_lower.len()..]))
    } else {
        None
    }
}

fn strip_instead_of(s: &str) -> &str {
    for sep in [" instead of ", " not ", " em vez de ", " em vez do ", " em vez da "] {
        if let Some((head, _)) = s.split_once(sep) {
            return head.trim();
        }
    }
    s
}

fn looks_compound(tail: &str) -> bool {
    const CONJUNCTIONS: &[&str] = &[
        " and send ",
        " and write ",
        " and type ",
        " and tell ",
        " and search ",
        " and find ",
        " and check ",
        " and run ",
        " and ask ",
        " then ",
        " saying ",
        " e manda ",
        " e envia ",
        " e escreve ",
        " e procura ",
        " depois ",
        " dizendo ",
    ];
    let padded = format!(" {tail} ");
    CONJUNCTIONS.iter().any(|c| padded.contains(c))
}

fn clean_app_query(raw: &str) -> String {
    let mut s = strip_instead_of(raw).trim().to_string();
    const TRAILING: &[&str] = &[
        " from running in the background via dock icon",
        " from running in background via dock icon",
        " from running in the background",
        " from running in background",
        " running in the background",
        " running in background",
        " in the background",
        " in background",
        " via dock icon",
        " via the dock",
        " from the dock",
        " from dock",
        " em segundo plano",
        " rodando em segundo plano",
        " no fundo",
        " to the front",
        " up on screen",
        " on screen",
        " pra frente",
        " para frente",
        " na tela",
        " for me",
        " pra mim",
        " para mim",
        " please",
        " por favor",
        " right now",
        " now",
        " agora",
        " app",
        " application",
        " aplicativo",
        " window",
        " janela",
    ];
    loop {
        let mut changed = false;
        for suffix in TRAILING {
            if let Some(head) = s.strip_suffix(suffix) {
                s = head.trim().to_string();
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }
    for prefix in ["on ", "the ", "my ", "o ", "a ", "do ", "da ", "pro ", "pra ", "no ", "na ", "app "] {
        if let Some(rest) = s.strip_prefix(prefix) {
            s = rest.trim().to_string();
        }
    }
    s
}

fn extract_quit_target(norm: &str) -> Option<(String, bool)> {
    let s = strip_leading_polite(norm);
    if looks_compound(s) {
        return None;
    }

    const FORCE_PREFIXES: &[&str] = &[
        "force quit ",
        "force close ",
        "force stop ",
        "kill ",
        "mata ",
        "matar ",
        "forca fechar ",
        "forcar fechar ",
    ];
    for p in FORCE_PREFIXES {
        if let Some(rest) = s.strip_prefix(p) {
            let query = clean_app_query(rest);
            if !query.is_empty() && !is_generic_noun(&query) {
                return Some((query, true));
            }
        }
    }

    const QUIT_PREFIXES: &[&str] = &[
        "quit ",
        "close ",
        "stop ",
        "shut down ",
        "shutdown ",
        "exit ",
        "terminate ",
        "fecha ",
        "feche ",
        "fechar ",
        "para ",
        "parar ",
        "encerra ",
        "encerrar ",
        "sai do ",
        "sai da ",
        "sair do ",
        "sair da ",
        "desliga ",
        "desligue ",
        "desligar ",
    ];
    for p in QUIT_PREFIXES {
        if let Some(rest) = s.strip_prefix(p) {
            let query = clean_app_query(rest);
            if !query.is_empty() && !is_generic_noun(&query) {
                return Some((query, false));
            }
        }
    }

    None
}

pub fn window_target(req: &DecideRequest) -> Option<String> {
    if !req.computer_use_allowed || req.awaiting_answer || req.text.contains(['/', ':', '@']) {
        return None;
    }
    let norm = normalize(&req.text);
    if not_a_command(&norm) || has_phrase(&norm, "and") || has_phrase(&norm, "e") {
        return None;
    }
    let target = extract_open_target(&norm)?;
    window_name(&target)
}

pub fn context_window(req: &DecideRequest) -> Option<(String, bool)> {
    if !req.computer_use_allowed || req.awaiting_answer {
        return None;
    }
    let mut clauses = req.text.split(',').map(str::trim);
    let first = clauses.find(|part| !matches!(normalize(part).as_str(), "hexpert" | "hey hexpert" | "please" | "por favor"))?;
    if first.contains(['/', ':', '@']) {
        return None;
    }
    let norm = normalize(first);
    let first = strip_leading_polite(&norm);
    if clauses.next().is_some() {
        if let Some(name) = ["in ", "on ", "no ", "na ", "em "].iter().find_map(|p| first.strip_prefix(p)) {
            return if name.starts_with("the ") { None } else { window_name(name).map(|name| (name, false)) };
        }
    }
    let head = first.split(" and ").next()?.split(" e ").next()?;
    if not_a_command(head) { return None; }
    let name = window_name(&extract_open_target(head)?)?;
    let full = normalize(&req.text);
    let switch = ["go to ", "switch to ", "vai pro ", "vai pra ", "vai para ", "muda para "]
        .iter().any(|prefix| head.starts_with(prefix))
        && !req.assistant_busy && (!req.continuous_mode || req.is_for_hexpert())
        && !is_explicit_cancel_or_prohibition(&full)
        && !["background", "segundo plano", "if", "unless", "se", "without", "sem", "don t switch",
             "dont switch", "do not switch", "don t focus", "do not focus", "nao mude"]
            .iter().any(|cue| has_phrase(&full, cue));
    Some((name, switch))
}

fn window_name(target: &str) -> Option<String> {
    let name = target.strip_prefix("my ").unwrap_or(target);
    (name.chars().count() >= 3 && !is_generic_noun(name)).then(|| name.to_owned())
}

fn extract_open_target(norm: &str) -> Option<String> {
    let s = strip_leading_polite(norm);
    if looks_compound(s) {
        return None;
    }

    const OPEN_PREFIXES: &[&str] = &[
        "open ",
        "launch ",
        "switch to ",
        "bring up ",
        "bring ",
        "focus ",
        "go to ",
        "show me ",
        "show ",
        "abra ",
        "abre ",
        "abrir ",
        "muda pro ",
        "muda pra ",
        "muda para ",
        "mudar pro ",
        "mudar pra ",
        "mudar para ",
        "vai pro ",
        "vai pra ",
        "vai para ",
        "traz ",
        "trazer ",
        "mostra ",
    ];
    for p in OPEN_PREFIXES {
        if let Some(rest) = s.strip_prefix(p) {
            let query = clean_app_query(rest);
            if !query.is_empty() && !is_generic_noun(&query) {
                return Some(query);
            }
        }
    }

    // Natural phrasing: "I need Spotify up on screen" / "Quero o Spotify na tela"
    if s.ends_with(" up on screen") || s.ends_with(" na tela") {
        let query = clean_app_query(s);
        if !query.is_empty() && !is_generic_noun(&query) {
            return Some(query);
        }
    }

    None
}

fn looks_write_or_complex(norm: &str) -> bool {
    if looks_compound(norm) {
        return true;
    }
    const FORBIDDEN: &[&str] = &[
        " send ",
        " write ",
        " type ",
        " reply ",
        " email ",
        " message ",
        " draft ",
        " tell ",
        " ask ",
        " explain ",
        " fix ",
        " delete ",
        " remove ",
        " trash ",
        " search for ",
        " manda ",
        " envia ",
        " escreve ",
        " responde ",
        " pergunta ",
        " explica ",
        " apaga ",
    ];
    let padded = format!(" {norm} ");
    FORBIDDEN.iter().any(|w| padded.contains(w))
}

fn clean_target_query(raw: &str) -> String {
    let mut s = raw.trim().to_string();
    const TRAILING_POLITE: &[&str] = &[
        " please",
        " por favor",
        " pra mim",
        " for me",
        " right now",
        " agora",
        " now",
    ];
    loop {
        let mut changed = false;
        for suffix in TRAILING_POLITE {
            if let Some(head) = s.strip_suffix(suffix) {
                s = head.trim().to_string();
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }

    const LEADING_FILLER: &[&str] = &[
        "the ",
        "a ",
        "an ",
        "my ",
        "o ",
        "a ",
        "os ",
        "as ",
        "um ",
        "uma ",
        "meu ",
        "minha ",
        "thread ",
        "channel ",
        "tab ",
        "conversation ",
        "chat ",
        "button ",
        "section ",
        "page ",
        "window ",
        "canal ",
        "aba ",
        "conversa ",
        "botao ",
        "pagina ",
    ];
    const TRAILING_FILLER: &[&str] = &[
        " thread",
        " channel",
        " tab",
        " conversation",
        " chat",
        " button",
        " section",
        " page",
        " canal",
        " aba",
        " conversa",
        " botao",
        " pagina",
    ];
    let original = s.clone();
    loop {
        let mut changed = false;
        for prefix in LEADING_FILLER {
            if let Some(rest) = s.strip_prefix(prefix) {
                let candidate = rest.trim();
                if !candidate.is_empty() {
                    s = candidate.to_string();
                    changed = true;
                }
            }
        }
        for suffix in TRAILING_FILLER {
            if let Some(head) = s.strip_suffix(suffix) {
                let candidate = head.trim();
                if !candidate.is_empty() {
                    s = candidate.to_string();
                    changed = true;
                }
            }
        }
        if !changed {
            break;
        }
    }
    if s.is_empty() {
        original
    } else {
        s
    }
}

fn extract_open_in_app(norm: &str, apps: &[AppInfo]) -> Option<(AppInfo, String)> {
    let s = strip_leading_polite(norm);
    if looks_write_or_complex(s) {
        return None;
    }
    if s.starts_with("show ") && !s.split_whitespace().any(|word| {
        matches!(word, "thread" | "tab" | "channel" | "button" | "section" | "page" | "window")
    }) {
        return None;
    }

    const NAV_PREFIXES: &[&str] = &[
        "open ",
        "launch ",
        "switch to ",
        "bring up ",
        "focus ",
        "go to ",
        "show me ",
        "show ",
        "abre ",
        "abrir ",
        "muda pro ",
        "muda pra ",
        "muda para ",
        "vai pro ",
        "vai pra ",
        "vai para ",
    ];
    let rest = click_target(s).or_else(|| NAV_PREFIXES.iter().find_map(|p| s.strip_prefix(p)))?.trim();
    if rest.is_empty() {
        return None;
    }
    let portuguese = ["abr", "muda", "vai ", "clica", "seleciona"].iter().any(|p| s.starts_with(p));

    // Pattern A: "open <app> in/on/to/at <target>" (e.g. "open t3 code in the Unblock thread").
    const APP_THEN_TARGET_SEPS: &[&str] = &[
        " in ",
        " on ",
        " to ",
        " at ",
        " into ",
        " and go to ",
        " and open ",
        " and select ",
        " na ",
        " no ",
        " em ",
        " pra ",
        " pro ",
        " para ",
        " e vai pra ",
        " e vai pro ",
        " e abre ",
    ];
    for sep in APP_THEN_TARGET_SEPS {
        let mut search_start = 0;
        while let Some(rel) = rest[search_start..].find(sep) {
            let idx = search_start + rel;
            let left = clean_app_query(&rest[..idx]);
            let right = clean_target_query(&rest[idx + sep.len()..]);
            if !left.is_empty()
                && !right.is_empty()
                && !is_generic_noun(&right)
                && right.split_whitespace().count() <= 6
            {
                if let Some(app) = resolve_app(&left, apps, false) {
                    if is_indefinite(&rest[idx + sep.len()..], portuguese) || is_task(&right) {
                        return None;
                    }
                    return Some((app.clone(), right));
                }
            }
            search_start = idx + 1;
        }
    }

    // Pattern B: "go to <target> in/on <app>" (e.g. "go to the Unblock thread in T3 Code").
    const TARGET_THEN_APP_SEPS: &[&str] = &[" in ", " on ", " inside ", " from ", " no ", " na ", " em "];
    for sep in TARGET_THEN_APP_SEPS {
        let mut search_end = rest.len();
        while let Some(idx) = rest[..search_end].rfind(sep) {
            let left = clean_target_query(&rest[..idx]);
            let right = clean_app_query(&rest[idx + sep.len()..]);
            if !left.is_empty()
                && !right.is_empty()
                && !is_generic_noun(&left)
                && left.split_whitespace().count() <= 6
            {
                if let Some(app) = resolve_app(&right, apps, false) {
                    if is_indefinite(&rest[..idx], portuguese) {
                        return None;
                    }
                    return Some((app.clone(), left));
                }
            }
            search_end = idx;
        }
    }

    None
}

/// "Open T3 Code to check on the release" says why, not what to click.
fn is_task(target: &str) -> bool {
    target.split(' ').next().is_some_and(|word| matches!(word,
        "check" | "see" | "find" | "look" | "read" | "ask" | "tell" | "start" | "play" | "make" | "write" | "get"
            | "ver" | "checar" | "olhar" | "procurar" | "perguntar" | "tocar" | "escrever"))
}

/// "A project" or "another thread" names no particular one, so clicking a match would be a guess. "A new tab" names a command.
fn is_indefinite(target: &str, portuguese: bool) -> bool {
    let mut words = target.split_whitespace();
    let first = words.next().unwrap_or("");
    let open_ended = matches!(
        first,
        "another" | "some" | "any" | "an" | "um" | "uma" | "outro" | "outra" | "algum" | "alguma" | "qualquer"
    ) || (first == "a" && !portuguese);
    open_ended && !matches!(words.next(), Some("new" | "novo" | "nova"))
}

fn click_target(s: &str) -> Option<&str> {
    const CLICK_PREFIXES: &[&str] = &[
        "click on ",
        "click ",
        "tap on ",
        "tap ",
        "press ",
        "select ",
        "clica em ",
        "clica no ",
        "clica na ",
        "clicar em ",
        "seleciona ",
        "selecionar ",
    ];
    CLICK_PREFIXES.iter().find_map(|p| s.strip_prefix(p))
}

pub fn requests_control(text: &str) -> bool {
    let norm = normalize(text);
    let s = strip_leading_polite(&norm);
    let target = click_target(s)
        .or_else(|| s.strip_prefix("hit "))
        .or_else(|| s.strip_prefix("push "))
        .or_else(|| s.strip_prefix("toggle "));
    !looks_compound(s) && target.is_some_and(|t| !is_generic_noun(t) && !t.is_empty())
}

/// Nothing but a scroll: "um, scroll up a bit in Slack". Going somewhere, looking for something or trying again needs the assistant.
pub fn only_scrolls(text: &str) -> bool {
    const SCROLLS: &[&str] = &["scroll", "scrolls", "page", "up", "down", "rola", "role", "rolar", "sobe", "desce", "suba", "desca", "baixo", "cima"];
    const COURTESY: &[&str] = &["", "please", "thanks", "thank you", "hexpert", "expert", "hey hexpert", "por favor", "obrigado", "obrigada"];
    let parts = text.split([',', '.', '?', '!', ';']).map(|part| format!("{} ", normalize(part)));
    let said: Vec<String> = parts.map(|part| strip_leading_fillers(&part).trim().to_string()).filter(|part| !COURTESY.contains(&part.as_str())).collect();
    let [said] = said.as_slice() else { return false };
    said.split(' ').count() <= 10 && said.split(' ').any(|word| SCROLLS.contains(&word))
        && !["and", "then", "e", "depois", "go to"].iter().any(|more| has_phrase(said, more))
}

fn extract_click_control(norm: &str) -> Option<String> {
    let s = strip_leading_polite(norm);
    if looks_write_or_complex(s) {
        return None;
    }
    let rest = click_target(s)?.trim();
    let target = clean_target_query(rest);
    if target.is_empty() || is_generic_noun(&target) || target.split_whitespace().count() > 6 {
        return None;
    }
    Some(target)
}

pub fn is_interactive_role(role: &str) -> bool {
    matches!(
        role,
        "AXButton"
            | "AXLink"
            | "AXMenuItem"
            | "AXTab"
            | "AXRadioButton"
            | "AXRow"
            | "AXOutlineRow"
            | "AXCell"
            | "AXCheckBox"
            | "AXPopUpButton"
            | "AXDisclosureTriangle"
    )
}

pub fn is_control_candidate(control: &ControlInfo) -> bool {
    !matches!(control.role.as_str(), "AXWindow" | "AXMenuBar") && !control.label.trim().is_empty()
}

pub fn ambiguous_number(req: &PickControlRequest, chosen: &ControlInfo) -> bool {
    fn numbers(text: &str) -> Vec<&str> {
        text.split(|ch: char| !ch.is_numeric()).filter(|s| !s.is_empty()).collect()
    }

    fn pattern(label: &str) -> String {
        let mut key = String::new();
        for ch in normalize(label).chars() {
            if !ch.is_numeric() {
                key.push(ch);
            } else if !key.ends_with('#') {
                key.push('#');
            }
        }
        key
    }

    let digits = numbers(&chosen.label);
    let requested = numbers(&req.query);
    if digits.is_empty() || requested == digits {
        return false;
    }
    let key = pattern(&chosen.label);
    req.controls.iter().filter(|c| is_control_candidate(c)).any(|other| {
        if pattern(&other.label) != key {
            return false;
        }
        let sibling = numbers(&other.label);
        if sibling == digits {
            return false;
        }
        let distinguishing = digits.iter().zip(&sibling).filter_map(|(a, b)| (a != b).then_some(a));
        !distinguishing.eq(&requested) || requested.iter().any(|n| sibling.contains(n))
    })
}

/// Deterministic Tier 0 matcher for clickable Accessibility controls inside a window.
/// Strongly prefers interactive roles (e.g. `AXButton`) over passive text (`AXStaticText`)
/// and tolerates ASR spacing/typos (e.g. "on block" -> "Unblock").
pub fn pick_control(req: &PickControlRequest) -> Option<(i64, String, f64)> {
    let query = normalize(&clean_target_query(&req.query));
    if query.is_empty() {
        return None;
    }
    let query_compact = query.replace(' ', "");
    let query_tokens: Vec<&str> = query.split_whitespace().filter(|t| t.len() >= 2).collect();

    let mut scored: Vec<(u32, bool, &ControlInfo)> = req
        .controls
        .iter()
        .filter(|c| is_control_candidate(c))
        .filter_map(|c| {
            let base = score_control_label(&query, &query_compact, &query_tokens, &c.label);
            if base == 0 {
                return None;
            }
            let interactive = is_interactive_role(&c.role);
            let role_bonus: u32 = if interactive { 20 } else { 0 };
            let tightness: u32 = match c.label.len() {
                0..=24 => 4,
                25..=48 => 2,
                _ => 0,
            };
            Some((base + role_bonus + tightness, interactive, c))
        })
        .collect();

    if scored.is_empty() {
        return None;
    }
    scored.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.2.label.len().cmp(&b.2.label.len())));

    let (top_score, top_interactive, top) = scored[0];
    let min_required = if top_interactive { 96 } else { 88 };
    if top_score < min_required {
        return None;
    }
    if let Some(&(second_score, second_interactive, _)) = scored.get(1) {
        // Require a clear margin against another control of the same interactivity tier so ambiguous
        // siblings (like "Unblock BE" vs "Unblock FE") fall through to d1-2B or delegation.
        if top_interactive == second_interactive && top_score < second_score + 6 {
            return None;
        }
    }
    if ambiguous_number(req, top) {
        return None;
    }
    let confidence = ((top_score.min(124) as f64) / 124.0).clamp(0.8, 1.0);
    Some((top.index, top.label.clone(), confidence))
}

fn score_control_label(query: &str, query_compact: &str, query_tokens: &[&str], label: &str) -> u32 {
    let label_norm = normalize(label);
    if label_norm.is_empty() {
        return 0;
    }
    if label_norm == query {
        return 100;
    }
    let label_tokens: Vec<&str> = label_norm.split_whitespace().collect();
    if label_norm.starts_with(&format!("{query} ")) {
        return 94;
    }
    if has_phrase(&label_norm, query) {
        return 88;
    }
    if !query_tokens.is_empty()
        && query_tokens.iter().all(|qt| {
            label_tokens.iter().any(|lt| {
                *lt == *qt
                    || (qt.len() >= 3 && lt.starts_with(*qt))
                    || (qt.len() >= 5 && edit_distance(qt, lt) <= 1)
            })
        })
    {
        return 84;
    }
    // Handles ASR split words like "on block" / "un block" -> "unblock".
    if query_compact.len() >= 5 {
        if label_tokens
            .iter()
            .any(|lt| *lt == query_compact || (lt.len() >= 5 && edit_distance(query_compact, lt) <= 1))
        {
            return 80;
        }
        let label_compact = label_norm.replace(' ', "");
        if label_compact.starts_with(query_compact) {
            return 78;
        }
    }
    0
}

fn is_generic_noun(query: &str) -> bool {
    const GENERIC: &[&str] = &[
        "it",
        "this",
        "that",
        "that one",
        "this one",
        "him",
        "her",
        "them",
        "recording",
        "the recording",
        "request",
        "my",
        "ele",
        "ela",
        "isso",
        "aquilo",
        "aquele ali",
        "gravacao",
        "tudo",
        "everything",
        "all",
    ];
    GENERIC.contains(&query) || query.split_whitespace().count() > 5
}

pub fn resolve_app<'a>(query: &str, apps: &'a [AppInfo], require_running: bool) -> Option<&'a AppInfo> {
    let ranked = rank_apps(query, apps, require_running);
    let &(winner, score) = ranked.first()?;
    let second = ranked.get(1).map_or(0, |r| r.1);
    // Require high confidence and a clear margin over any runner-up so we never guess ambiguously.
    (score >= 80 && score >= second + 4).then_some(winner)
}

pub(crate) enum AppMention<'a> {
    Unspecified,
    Named(&'a AppInfo),
    /// Different words in the sentence each match an app.
    Several(Vec<&'a AppInfo>),
    /// An app was asked for by a name that matches none, or more than one.
    Unclear,
}

pub(crate) fn mentioned_app<'a>(text: &str, apps: &'a [AppInfo]) -> AppMention<'a> {
    let normalized = normalize(text);
    if let Some(target) = extract_open_target(&normalized) {
        return resolve_app(&target, apps, false)
            .or_else(|| name_phrases(&target).find_map(|name| resolve_app(name, apps, false)))
            .map_or(AppMention::Unclear, AppMention::Named);
    }
    if let Some((target, _)) = extract_quit_target(&normalized) {
        return resolve_app(&target, apps, false).map_or(AppMention::Unclear, AppMention::Named);
    }
    let mut found: Vec<&AppInfo> = Vec::new();
    for phrase in spoken_phrases(&normalized) {
        if let Some(app) = resolve_app(&phrase, apps, false) {
            if !found.iter().any(|seen| seen.id == app.id) {
                found.push(app);
            }
        }
    }
    match found.as_slice() {
        [] => AppMention::Unspecified,
        [app] => AppMention::Named(app),
        _ => AppMention::Several(found),
    }
}

/// The target with words dropped from the end, longest first, as in "slack back" and then "slack".
fn name_phrases(target: &str) -> impl Iterator<Item = &str> {
    std::iter::successors(Some(target), |name| name.rsplit_once(' ').map(|(head, _)| head))
}

/// Every run of one to four words, longest first.
fn spoken_phrases(normalized: &str) -> Vec<String> {
    let words = normalized.split_whitespace().collect::<Vec<_>>();
    (1..=words.len().min(4)).rev().flat_map(|len| words.windows(len).map(|gram| gram.join(" "))).collect()
}

/// Ids of the apps whose names sound like something in `text`, with the words that matched.
pub(crate) fn heard_apps(text: &str, apps: &[AppInfo]) -> HashMap<String, String> {
    let mut heard = HashMap::new();
    for phrase in spoken_phrases(&normalize(text)).into_iter().rev() {
        let clear = rank_apps(&phrase, apps, false).into_iter().filter(|(_, score)| *score >= 80).map(|(app, _)| app);
        for app in clear.chain(suggest_apps(&phrase, apps, false)) {
            heard.entry(app.id.clone()).or_insert_with(|| phrase.clone());
        }
    }
    heard
}

/// The words that sounded like `picked` and the apps they could mean, for a "Did you mean…?" question.
pub(crate) fn unclear_app<'a>(
    text: &str, picked: Option<&AppInfo>, apps: &'a [AppInfo], require_running: bool,
) -> Option<(String, Vec<&'a AppInfo>)> {
    let normalized = normalize(text);
    if let Some(target) = extract_open_target(&normalized).or_else(|| extract_quit_target(&normalized).map(|(name, _)| name)) {
        return name_phrases(&target).find_map(|name| {
            let options = suggest_apps(name, apps, require_running);
            (!options.is_empty()).then(|| (name.to_owned(), options))
        });
    }
    let picked = picked?;
    spoken_phrases(&normalized).into_iter().find_map(|phrase| {
        let options = suggest_apps(&phrase, apps, require_running);
        options.iter().any(|app| app.id == picked.id).then_some((phrase, options))
    })
}

/// Scores every app against a spoken name, best first, trying the words as said and with number words as digits.
pub fn rank_apps<'a>(query: &str, apps: &'a [AppInfo], require_running: bool) -> Vec<(&'a AppInfo, u32)> {
    let canonical = canonicalize_query(query);
    if canonical.is_empty() {
        return Vec::new();
    }
    let folded = fold_numbers(&canonical);
    let variants = [canonical.clone(), folded].map(|n| {
        let compact = n.replace(' ', "");
        (n, compact)
    });
    let mut ranked = apps
        .iter()
        .filter(|app| !require_running || app.running)
        .filter_map(|app| {
            let score = variants.iter().map(|(n, c)| score_app(n, c, app)).max()?;
            let score = score.max(spoken_score(&variants[0].1, app));
            (score > 0).then_some((app, score))
        })
        .collect::<Vec<_>>();
    ranked.sort_by(|a, b| b.1.cmp(&a.1));
    ranked
}

fn fold_numbers(norm: &str) -> String {
    norm.split_whitespace()
        .map(|word| match NUMBER_WORDS.iter().position(|row| row.contains(&word)) {
            Some(n) => (n + 1).to_string(),
            None => word.to_string(),
        })
        .collect::<Vec<_>>()
        .join(" ")
}

const NUMBER_WORDS: [&[&str]; 9] = [
    &["one", "um", "uno"],
    &["two", "dois", "dos"],
    &["three", "tres"],
    &["four", "quatro", "cuatro"],
    &["five", "cinco"],
    &["six", "seis"],
    &["seven", "sete", "siete"],
    &["eight", "oito", "ocho"],
    &["nine", "nove", "nueve"],
];

/// Matches speech-recognition spellings of names with digits, like "tree code" for "T3 Code", against the name read aloud.
fn spoken_score(query_compact: &str, app: &AppInfo) -> u32 {
    let base = app.name.split('(').next().unwrap_or(&app.name);
    if !base.chars().any(|c| c.is_ascii_digit()) || query_compact.len() < 7 {
        return 0;
    }
    let spoken = normalize(base)
        .chars()
        .map(|c| c.to_digit(10).filter(|d| *d > 0).map_or(c.to_string(), |d| NUMBER_WORDS[d as usize - 1][0].to_string()))
        .collect::<String>()
        .replace(' ', "");
    if edit_distance(query_compact, &spoken) > 2 || query_compact.chars().next() != spoken.chars().next() {
        return 0;
    }
    80 + u32::from(app.running) * 2
}

pub fn requests_connector(text: &str) -> bool {
    let normalized = normalize(text);
    let request = strip_leading_polite(&normalized);
    if !has_phrase(request, "mcp") || not_a_command(request) {
        return false;
    }
    let mut words = Vec::new();
    for word in request.split_whitespace() {
        if matches!(word, "type" | "dictate" | "saying" | "digita" | "dizendo" | "escribe" | "diciendo") {
            return false;
        }
        if word == "mcp" {
            return words.iter().rev().take(5).any(|w| matches!(*w,
                "via" | "through" | "using" | "use" | "with" | "usando" | "usa" | "pelo" | "com" | "por" | "con"));
        }
        words.push(word);
    }
    false
}

pub fn speculate(req: &DecideRequest) -> (Option<AppInfo>, bool) {
    let raw = req.text.trim();
    if raw.is_empty() || requests_connector(raw) {
        return (None, false);
    }
    let norm = normalize(raw);
    if not_a_command(&norm) {
        return (None, false);
    }

    // Never speculate launching an app if the utterance is asking to stop/quit/close something.
    const QUIT_PREFIXES: &[&str] = &[
        "quit ", "close ", "stop ", "kill ", "exit ", "terminate ", "shut down ",
        "fecha ", "fechar ", "encerra ", "encerrar ", "para ", "parar ",
    ];
    let stripped = strip_leading_polite(&norm);
    if QUIT_PREFIXES.iter().any(|p| stripped.starts_with(p)) {
        return (None, false);
    }

    let app = extract_speculative_open_app(stripped, &req.apps);
    let needs_desktop = req.computer_use_allowed && looks_like_desktop_task(stripped, app.is_some());
    (app, needs_desktop)
}

fn extract_speculative_open_app(stripped: &str, apps: &[AppInfo]) -> Option<AppInfo> {
    const OPEN_PREFIXES: &[&str] = &[
        "open up ", "open ", "launch ", "start ", "switch to ", "go to ", "focus ", "bring up ", "show ",
        "abre ", "abrir ", "vai para ", "ir para ", "mostra ", "mostrar ",
    ];
    let rest = OPEN_PREFIXES.iter().find_map(|p| stripped.strip_prefix(p))?.trim();
    let rest = rest
        .strip_prefix("the ")
        .or_else(|| rest.strip_prefix("o "))
        .or_else(|| rest.strip_prefix("a "))
        .unwrap_or(rest)
        .trim();
    if rest.is_empty() {
        return None;
    }

    // Stop before clause continuations ("open t3 code and type...", "open t3 code in the...").
    let head = rest
        .split(" and ")
        .next()
        .unwrap_or(rest)
        .split(" then ")
        .next()
        .unwrap_or(rest)
        .split(" in ")
        .next()
        .unwrap_or(rest)
        .split(" on ")
        .next()
        .unwrap_or(rest)
        .split(" e ")
        .next()
        .unwrap_or(rest)
        .trim();

    if let Some(app) = resolve_app(head, apps, false) {
        return Some(app.clone());
    }
    // Also probe leading 1..4 word prefixes in case the user is mid-clause without a separator yet.
    let words: Vec<&str> = head.split_whitespace().collect();
    for len in (1..=words.len().min(4)).rev() {
        let candidate = words[..len].join(" ");
        if let Some(app) = resolve_app(&candidate, apps, false) {
            return Some(app.clone());
        }
    }
    None
}

pub struct DesktopRequest {
    pub destination: Option<String>,
    pub draft: bool,
}

pub fn desktop_request(req: &DecideRequest) -> Option<DesktopRequest> {
    if !req.computer_use_allowed || req.awaiting_answer {
        return None;
    }
    let normalized = normalize(&req.text);
    let request = strip_leading_polite(&normalized);
    let request = following_command(request).unwrap_or(request);
    let task = ["don t ", "do not ", "dont ", "nao "].iter()
        .filter_map(|p| request.find(p)).min().map_or(request, |i| request[..i].trim_end());
    if not_a_command(task) || task.starts_with("should ") {
        return None;
    }
    let direct = ["click ", "type ", "scroll ", "press ", "drag ", "paste ", "clica ", "digita ", "rola "]
        .iter().any(|prefix| task.starts_with(prefix));
    let destination = named_destination(task);
    let draft = (task.starts_with("draft ") || ["draft a", "draft an", "draft the", "new draft", "compose a draft", "um rascunho"]
        .iter().any(|cue| has_phrase(task, cue)))
        && (destination.is_some() || editor_draft(request));
    let create = ["open a new", "create a new", "start a new", "nova thread", "novo documento"]
        .iter().any(|cue| has_phrase(task, cue))
        && (destination.is_some() || task.split_whitespace().any(|word| matches!(word,
            "thread" | "document" | "documento" | "window" | "tab" | "file" | "note" | "board" | "page" | "folder")));
    (direct || draft || create).then_some(DesktopRequest { destination, draft })
}

fn editor_draft(text: &str) -> bool {
    ["unsent", "don t send", "do not send", "dont send", "sem enviar", "nao envie", "new draft", "follow up"]
        .iter().any(|cue| has_phrase(text, cue))
        || (has_phrase(text, "in") && ["reply", "email", "message"].iter().any(|cue| has_phrase(text, cue)))
}

fn named_destination(task: &str) -> Option<String> {
    let words: Vec<_> = task.split_whitespace().collect();
    let mut destination = None;
    for (i, word) in words.iter().enumerate() {
        let before = &words[..i];
        let after = &words[i+1..];
        let name = match *word {
            "project" | "folder" | "workspace" | "channel" => {
                let Some(start) = before.iter().rposition(|w| matches!(*w, "in" | "under" | "inside" | "into")) else { continue };
                let prefix = &before[start+1..];
                let prefix = prefix.strip_prefix(&["the"]).unwrap_or(prefix);
                if prefix.is_empty() {
                    let rest = after.strip_prefix(&["named"]).or_else(|| after.strip_prefix(&["called"])).unwrap_or(after);
                    &rest[..rest.iter().position(|w| matches!(*w, "and" | "then" | "in" | "to" | "on")).unwrap_or(rest.len())]
                } else {
                    prefix
                }
            }
            "projeto" | "pasta" | "canal" if matches!(before.last(), Some(&"no" | &"na" | &"em")) => {
                &after[..after.iter().position(|w| matches!(*w, "e" | "para" | "no" | "na")).unwrap_or(after.len())]
            }
            _ => continue,
        };
        if !(1..=6).contains(&name.len()) || name.iter().any(|w| matches!(*w, "and" | "or" | "my" | "new" | "same" | "current")) {
            continue;
        }
        let found = name.join(" ");
        if destination.as_ref().is_some_and(|prior| prior != &found) {
            return None;
        }
        destination = Some(found);
    }
    destination
}

fn looks_like_desktop_task(norm: &str, has_app: bool) -> bool {
    if (has_phrase(norm, "draft") || has_phrase(norm, "rascunho")) && editor_draft(norm) {
        return true;
    }
    const HINTS: &[&str] = &[
        "click", "type", "send", "scroll", "select", "press", "fill", "paste",
        "post", "publish", "tweet", "upload", "attach", "submit", "browser", "website",
        "thread", "channel", "tab", "window", "screen", "button", "field", "document",
        "clica", "digita", "manda", "envia", "rola", "seleciona", "posta", "publica", "anexa",
    ];
    if HINTS.iter().any(|h| has_phrase(norm, h)) {
        return true;
    }
    has_app && (has_phrase(norm, "and") || has_phrase(norm, "in") || has_phrase(norm, "to") || has_phrase(norm, "e"))
}

fn canonicalize_query(query: &str) -> String {
    let norm = normalize(query)
        .replace("t three", "t3")
        .replace("t tres", "t3")
        .replace("t tri", "t3")
        .replace("tricode", "t3 code")
        .replace("tea three", "t3")
        .replace("vs code", "visual studio code")
        .replace("vscode", "visual studio code");
    match norm.as_str() {
        "calendario" => "calendar".into(),
        "calculadora" => "calculator".into(),
        "notas" => "notes".into(),
        "mensagens" => "messages".into(),
        "ajustes" | "configuracoes" | "preferencias" => "system settings".into(),
        _ => norm,
    }
}

fn score_app(q_norm: &str, q_compact: &str, app: &AppInfo) -> u32 {
    let name_norm = normalize(&app.name);
    let name_compact = name_norm.replace(' ', "");
    let base_name_norm = normalize(app.name.split('(').next().unwrap_or(&app.name));
    let base_compact = base_name_norm.replace(' ', "");
    let id_last = normalize(app.id.rsplit('.').next().unwrap_or(""));
    let id_compact = id_last.replace(' ', "");

    let alias_match = app.aliases.iter().any(|alias| {
        let alias_norm = canonicalize_query(alias);
        let alias_folded = fold_numbers(&alias_norm);
        [alias_norm, alias_folded].iter().any(|variant| {
            let compact = variant.replace(' ', "");
            !variant.is_empty() && (q_norm == variant || (!q_compact.is_empty() && q_compact == compact))
        })
    });

    let mut score = if alias_match {
        // Explicit user-confirmed pronunciation or channel preference outranks unaliased sibling names.
        106
    } else if q_norm == name_norm {
        100
    } else if !q_compact.is_empty() && q_compact == name_compact {
        // Handles "open code" -> "OpenCode", "t 3 code" -> "T3 Code".
        96
    } else if !base_name_norm.is_empty() && (q_norm == base_name_norm || (!q_compact.is_empty() && q_compact == base_compact)) {
        // Handles "t3 code" -> "T3 Code (Nightly)".
        95
    } else if !id_compact.is_empty() && (q_compact == id_compact || q_norm == id_last) {
        92
    } else if q_norm.contains(' ') && format!("{base_name_norm} ").starts_with(&format!("{q_norm} ")) {
        // Handles "visual studio" -> "Visual Studio Code".
        87
    } else if name_norm.split_whitespace().any(|tok| tok == q_norm) && q_norm.len() >= 4 {
        // Handles "chrome" -> "Google Chrome", "teams" -> "Microsoft Teams".
        86
    } else if q_compact.len() >= 5 && q_compact.chars().next() == name_compact.chars().next()
        && (edit_distance(q_compact, &name_compact) <= 1
            || (!base_compact.is_empty() && edit_distance(q_compact, &base_compact) <= 1))
    {
        82
    } else if phonetic_app_match(q_compact, &name_compact)
        || (!base_compact.is_empty() && phonetic_app_match(q_compact, &base_compact))
    {
        // Handles ASR vowel drift on custom app names (e.g. "mana drive" -> "Monodrive (Nightly)").
        81
    } else {
        0
    };

    // Slightly prefer already-running apps when two installed apps share a similar name.
    if score > 0 && app.running {
        score += 2;
    }
    score
}

/// Returns 1-2 plausible app candidates for a mispronounced or ambiguous open/quit command
/// so the UI can ask "Did you mean <App>?" and auto-learn the spelling on confirmation.
pub fn suggest_apps<'a>(query: &str, apps: &'a [AppInfo], require_running: bool) -> Vec<&'a AppInfo> {
    let canonical = canonicalize_query(query);
    let compact = canonical.replace(' ', "");
    let words: Vec<&str> = canonical.split_whitespace().collect();
    if compact.len() < 4 || words.is_empty() || words.len() > 4 || is_non_app_suggestion(&canonical, &words) {
        return Vec::new();
    }

    // If two apps tied at high confidence (e.g. T3 Code vs T3 Code Nightly), ask between them.
    let ranked = rank_apps(&canonical, apps, require_running);
    if ranked.len() >= 2 && ranked[0].1 >= 80 && ranked[0].1 < ranked[1].1 + 4 {
        return ranked.into_iter().take(2).map(|(app, _)| app).collect();
    }

    let mut scored: Vec<(&AppInfo, u32)> = apps
        .iter()
        .filter(|app| !require_running || app.running)
        .filter_map(|app| {
            let s = suggest_app_score(&compact, &words, app);
            (s >= 68).then_some((app, s))
        })
        .collect();
    if scored.is_empty() {
        return Vec::new();
    }
    scored.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| b.0.running.cmp(&a.0.running)));
    let top = scored[0].1;
    let mut out = vec![scored[0].0];
    if let Some(&(second_app, second_score)) = scored.get(1) {
        if second_app.id != out[0].id && top <= second_score + 6 {
            out.push(second_app);
        }
    }
    out
}

fn is_non_app_suggestion(norm: &str, words: &[&str]) -> bool {
    const STOP_WORDS: &[&str] = &[
        "link", "url", "file", "folder", "directory", "tab", "page", "issue", "ticket", "pr", "pull",
        "branch", "repo", "repository", "thread", "channel", "chat", "email", "doc", "document",
        "sheet", "slide", "pdf", "image", "photo", "video", "website", "site", "project", "latest",
        "last", "new", "next", "previous", "other", "settings", "preferences", "window", "screen",
        "menu", "button", "door", "bottle", "book", "box", "bag", "car", "room", "report", "draft",
        "message", "inbox", "search", "result", "results", "workspace", "session", "terminal",
    ];
    if is_generic_noun(norm) {
        return true;
    }
    words.iter().any(|w| STOP_WORDS.contains(w))
}

fn suggest_app_score(q_compact: &str, q_words: &[&str], app: &AppInfo) -> u32 {
    let base_norm = normalize(app.name.split('(').next().unwrap_or(&app.name));
    let base_compact = base_norm.replace(' ', "");
    if base_compact.len() < 4 {
        return 0;
    }

    let mut score: u32 = 0;

    // 1. Truncated ASR prefix on distinctive app names ("excala" -> "Excalidraw").
    let shared_prefix = q_compact
        .chars()
        .zip(base_compact.chars())
        .take_while(|(a, b)| a == b)
        .count();
    if shared_prefix >= 5 && q_compact.len() * 2 >= base_compact.len() && q_compact.len() <= base_compact.len() + 2 {
        score = score.max(75);
    }

    // 2. Multi-word phonetic match ("purple s" -> "Purpose OS").
    let base_words: Vec<&str> = base_norm.split_whitespace().collect();
    if q_words.len() >= 2 && base_words.len() >= 2 {
        let qw0 = q_words[0];
        let bw0 = base_words[0];
        let q_last = *q_words.last().unwrap_or(&"");
        let b_last = *base_words.last().unwrap_or(&"");
        let head_close = qw0 == bw0
            || (qw0.len() >= 4
                && bw0.len() >= 4
                && qw0.chars().take(3).eq(bw0.chars().take(3))
                && levenshtein(qw0, bw0) <= 3);
        let tail_close = q_last == b_last
            || (!q_last.is_empty() && (b_last.ends_with(q_last) || b_last.starts_with(q_last) || q_last.ends_with(b_last)))
            || (q_last.len() >= 3 && b_last.len() >= 3 && levenshtein(q_last, b_last) <= 1);
        if head_close && tail_close {
            score = score.max(74);
        }
    }

    // 3. Whole-name edit similarity with shared opening.
    if q_compact.len() >= 5 && base_compact.len() >= 5 {
        let dist = levenshtein(q_compact, &base_compact);
        let max_len = q_compact.len().max(base_compact.len());
        let sim = 1.0 - (dist as f64 / max_len as f64);
        let same_first = q_compact.as_bytes().first() == base_compact.as_bytes().first();
        if sim >= 0.62 && same_first {
            score = score.max(60 + (sim * 16.0) as u32);
        }
        // 4. Dropped leading vowel / phonetic drift on long distinctive names ("xolydra" -> "Excalidraw").
        let q_cons = consonant_skeleton(q_compact);
        let b_cons = consonant_skeleton(&base_compact);
        let leading_vowel_drop = base_compact
            .chars()
            .next()
            .is_some_and(|c| matches!(c, 'a' | 'e' | 'i' | 'o' | 'u'))
            && base_compact.chars().nth(1) == q_compact.chars().next();
        if leading_vowel_drop
            && q_cons.len() >= 4
            && is_subsequence(&q_cons, &b_cons)
            && q_cons.len() * 3 >= b_cons.len() * 2
            && q_compact.len() * 2 >= base_compact.len()
            && has_common_substring(q_compact, &base_compact, 3)
        {
            score = score.max(70);
        }
    }

    if score > 0 && app.running {
        score = (score + 4).min(79);
    }
    score
}

fn is_subsequence(needle: &str, haystack: &str) -> bool {
    let mut hay = haystack.chars();
    for ch in needle.chars() {
        if !hay.any(|h| h == ch) {
            return false;
        }
    }
    true
}

fn has_common_substring(a: &str, b: &str, len: usize) -> bool {
    let a_chars: Vec<char> = a.chars().collect();
    if a_chars.len() < len {
        return false;
    }
    for win in a_chars.windows(len) {
        let sub: String = win.iter().collect();
        if b.contains(&sub) {
            return true;
        }
    }
    false
}

fn levenshtein(a: &str, b: &str) -> usize {
    let a: Vec<char> = a.chars().collect();
    let b: Vec<char> = b.chars().collect();
    let mut prev: Vec<usize> = (0..=b.len()).collect();
    let mut curr = vec![0; b.len() + 1];
    for (i, &ca) in a.iter().enumerate() {
        curr[0] = i + 1;
        for (j, &cb) in b.iter().enumerate() {
            let cost = usize::from(ca != cb);
            curr[j + 1] = (prev[j + 1] + 1).min(curr[j] + 1).min(prev[j] + cost);
        }
        std::mem::swap(&mut prev, &mut curr);
    }
    prev[b.len()]
}

fn phonetic_app_match(query_compact: &str, target_compact: &str) -> bool {
    if query_compact.len() < 6 || target_compact.len() < 6 {
        return false;
    }
    if query_compact.as_bytes().first() != target_compact.as_bytes().first() {
        return false;
    }
    if edit_distance(query_compact, target_compact) > 2 {
        return false;
    }
    let q_cons = consonant_skeleton(query_compact);
    if q_cons.len() >= 4 && q_cons == consonant_skeleton(target_compact) {
        return true;
    }
    // Handles close ASR drift on longer app names sharing a 4+ char prefix (e.g. "purple os" -> "Purpose OS").
    query_compact.len() >= 7
        && target_compact.len() >= 7
        && query_compact.chars().take(4).eq(target_compact.chars().take(4))
}

fn consonant_skeleton(s: &str) -> String {
    s.chars()
        .filter(|c| !matches!(c, 'a' | 'e' | 'i' | 'o' | 'u' | 'y'))
        .collect()
}

fn edit_distance(a: &str, b: &str) -> usize {
    if a.chars().count().abs_diff(b.chars().count()) > 2 {
        return 3;
    }
    levenshtein(a, b)
}
