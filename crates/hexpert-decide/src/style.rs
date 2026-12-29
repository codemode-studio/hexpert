//! The four ways to write a dictation: Polished, Casual, Notes and Verbatim. Punctuation, case and word lists only.
//!
//! Adapted from Hex (https://github.com/anomalyco/hex), Copyright (c) 2026 Christopher Langton, MIT License.

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Style {
    Polished,
    Casual,
    Notes,
    Verbatim,
}

impl Style {
    pub fn parse(name: &str) -> Option<Self> {
        match name {
            "polished" => Some(Self::Polished),
            "casual" => Some(Self::Casual),
            "notes" => Some(Self::Notes),
            "verbatim" => Some(Self::Verbatim),
            _ => None,
        }
    }
}

/// A whole dictation in `style`. `language` is a tag such as "en-US", or "auto" when the speech model picks it.
pub fn format(text: &str, style: Style, language: &str) -> String {
    let language = Language::of(language, text);
    let words = if style == Style::Verbatim { collapse_spaces(text) } else { strip_fillers(text, language) };
    if !words.contains(char::is_alphanumeric) {
        return text.trim().into();
    }
    match style {
        Style::Verbatim => words,
        Style::Polished => end_sentences(&polished(&words, language, true)),
        Style::Casual => casual(&words, language, true),
        Style::Notes => notes(&words, language, None).trim().into(),
    }
}

/// One phrase of a dictation typed as it's spoken. `words` are already joined to `previous`, the phrase before as it was
/// spoken. Typed text is only ever added to, so a mark that depends on what follows waits for the next phrase.
pub fn phrase(words: &str, previous: Option<&str>, style: Style, language: &str, last: bool) -> String {
    let previous = previous.map(str::trim).filter(|previous| !previous.is_empty());
    let language = Language::of(language, &format!("{} {words}", previous.unwrap_or_default()));
    let body = words.trim_start_matches([' ', ',', '.', ';', ':', '!', '?']);
    let lead = &words[..words.len() - body.len()];
    let body = if style == Style::Verbatim { collapse_spaces(body) } else { strip_fillers(body, language) };
    if !body.contains(char::is_alphanumeric) {
        return String::new();
    }
    let opens = previous.is_none_or(ends_with_sentence);
    match style {
        Style::Verbatim => lead.to_string() + &body,
        Style::Polished => {
            let text = polished(&body, language, opens);
            lead.to_string() + &if last { end_sentences(&text) } else { text }
        }
        Style::Casual => {
            let held_back = if previous.is_some_and(drops_final_stop) { "." } else { "" };
            format!("{held_back}{lead}{}", casual(&body, language, opens))
        }
        Style::Notes => {
            let text = notes(&body, language, Some(opens));
            let on_new_line = previous.is_some_and(|previous| spoken_breaks(previous).ends_with(['\n', ' ']));
            match previous {
                None => text.trim_start().into(),
                Some(_) if on_new_line => text.trim_start().into(),
                Some(_) if text.starts_with('\n') => text,
                Some(_) if opens => format!("\n{text}"),
                Some(_) => lead.to_string() + &text,
            }
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
enum Language {
    English,
    Nordic,
    Spanish,
    German,
    Other,
}

impl Language {
    fn of(tag: &str, text: &str) -> Self {
        match tag.trim().split(['-', '_']).next().unwrap_or_default().to_ascii_lowercase().as_str() {
            "en" => Self::English,
            "nb" | "nn" | "no" | "da" | "sv" => Self::Nordic,
            "es" => Self::Spanish,
            "de" => Self::German,
            "" | "auto" if sounds_english(text) => Self::English,
            _ => Self::Other,
        }
    }

    /// Each language trims only its own: "um" is a word in Portuguese, and "er" in German and Danish.
    fn is_filler(self, word: &str) -> bool {
        let mut sound: Vec<char> = word.to_lowercase().chars().collect();
        let length = sound.len();
        sound.dedup();
        let sound: String = sound.into_iter().collect();
        let sounds: &[&str] = match self {
            Self::English => &["um", "uh", "uhm", "er", "erm", "ah"],
            Self::Nordic => &["eh", "ehm", "øh", "øhm", "öh", "öhm", "hm"],
            Self::Spanish if sound == "m" => return length > 1,
            Self::Spanish => &["eh", "ehm", "em", "hm"],
            Self::German => &["äh", "ähm", "öh", "öhm", "hm"],
            Self::Other => &[],
        };
        sounds.contains(&sound.as_str())
    }
}

/// Speech models don't say which language they heard, so common words that only one side uses decide.
fn sounds_english(text: &str) -> bool {
    const ENGLISH: &[&str] = &[
        "the", "and", "you", "it", "it's", "that", "that's", "this", "these", "those", "with", "have", "what", "your", "our",
        "i'm", "i'll", "i've", "i'd", "let's", "don't", "can't", "there", "they", "them", "then", "their", "would", "should",
        "could", "can", "please", "because", "about", "from", "how", "when", "where", "not", "but", "just", "going", "gonna",
        "wanna", "gotta", "kinda", "lemme", "we're", "we'll", "she", "if", "some", "all", "need", "think", "know", "want",
        "here", "now",
    ];
    const OTHER: &[&str] = &[
        "que", "não", "de", "o", "e", "os", "uma", "para", "pra", "com", "na", "da", "em", "eu", "é", "você", "isso", "está",
        "el", "la", "los", "las", "un", "una", "por", "y", "en", "es", "le", "les", "des", "et", "est", "je", "il", "di", "che",
        "per", "non", "der", "das", "und", "ist", "nicht", "ein", "eine", "ich", "het", "een", "van", "og", "det", "jeg", "och",
        "att", "är", "som", "på", "av",
    ];
    let (mut english, mut other) = (0, 0);
    for word in text.split_whitespace() {
        let word = word.trim_matches(|c: char| !c.is_alphanumeric()).to_lowercase().replace('’', "'");
        english += usize::from(ENGLISH.contains(&word.as_str()));
        other += usize::from(OTHER.contains(&word.as_str()));
    }
    english > other
}

fn strip_fillers(text: &str, language: Language) -> String {
    let chars: Vec<char> = text.chars().collect();
    let mut out = String::with_capacity(text.len());
    let mut index = 0;
    while index < chars.len() {
        let end = index + chars[index..].iter().take_while(|c| c.is_alphanumeric()).count();
        let starts = index == 0 || chars[index - 1].is_whitespace() || chars[index - 1] == ',';
        let ends = chars.get(end).is_none_or(|c| c.is_whitespace() || matches!(c, ',' | '.' | '!' | '?'));
        if end == index {
            out.push(chars[index]);
            index += 1;
        } else if starts && ends && language.is_filler(&chars[index..end].iter().collect::<String>()) {
            index = end;
            // A sentence of nothing but "Um." goes with its mark.
            let whole = out.trim().is_empty() || ends_with_sentence(out.trim_end());
            index += chars[index..].iter().take_while(|c| **c == ',' || (whole && matches!(c, '.' | '!' | '?'))).count();
            index += chars[index..].iter().take_while(|c| c.is_whitespace()).count();
            out.push(' ');
        } else {
            out.extend(&chars[index..end]);
            index = end;
        }
    }
    collapse_spaces(&out)
}

fn polished(text: &str, language: Language, opens: bool) -> String {
    let text = tighten_punctuation(text);
    if language != Language::English {
        return capitalize_sentences(&text, opens);
    }
    recase_i(&capitalize_sentences(&expand_contractions(&text), opens), 'i', 'I')
}

fn casual(text: &str, language: Language, opens: bool) -> String {
    let mut text = tighten_punctuation(text);
    if language == Language::English {
        text = drop_interjection_commas(&text, opens);
    }
    text = lowercase_sentences(&text, opens);
    if language == Language::English {
        text = recase_i(&text, 'I', 'i');
    }
    if drops_final_stop(&text) {
        text.pop();
    }
    text
}

/// A message of up to three sentences goes out without its last full stop.
fn drops_final_stop(text: &str) -> bool {
    let chars: Vec<char> = text.chars().collect();
    text.ends_with(['.', '。']) && !text.ends_with("..") && !text.contains('\n')
        && (0..chars.len()).filter(|&index| ends_sentence(&chars, index)).count() <= 3
}

/// Whole dictations of several sentences become a bulleted list. A phrase can't know if more follow, so its sentences
/// become lines. `opens` is set for a phrase, and tells if it starts a new sentence.
fn notes(text: &str, language: Language, opens: Option<bool>) -> String {
    let english = language == Language::English;
    let broken = spoken_breaks(text);
    let mut lines: Vec<String> = broken.split('\n').map(str::to_string).collect();
    if let [line] = lines.as_slice() {
        let line = tighten_punctuation(line);
        let sentences = note_sentences(&line);
        if sentences.len() > 1 {
            let bullet = if opens.is_none() { "- " } else { "" };
            lines = sentences.iter().map(|sentence| format!("{bullet}{sentence}")).collect();
        } else if let Some((intro, items)) = colon_list(&line, english) {
            lines = std::iter::once(format!("{intro}:")).chain(items.iter().map(|item| format!("- {item}"))).collect();
        }
    }
    lines
        .iter()
        .enumerate()
        .map(|(index, line)| {
            let line = collapse_spaces(line);
            if index == 0 && opens == Some(false) {
                return without_final_stop(&tighten_punctuation(&line)).into();
            }
            match line.strip_prefix('-') {
                Some("") if opens.is_some() => "- ".into(),
                Some(body) => match concise(body, english) {
                    note if note.is_empty() => note,
                    note => format!("- {note}"),
                },
                None => concise(&line, english),
            }
        })
        .collect::<Vec<_>>()
        .join("\n")
}

fn concise(line: &str, english: bool) -> String {
    let line = tighten_punctuation(line);
    let note = without_final_stop(if english { drop_connectives(&line) } else { &line }).trim();
    match note.char_indices().find(|(_, c)| c.is_alphabetic()) {
        Some((at, first)) if !is_address(&note[at..]) => {
            format!("{}{}{}", &note[..at], first.to_uppercase(), &note[at + first.len_utf8()..])
        }
        _ => note.into(),
    }
}

fn without_final_stop(line: &str) -> &str {
    if line.ends_with("..") { line } else { line.strip_suffix(['.', '。']).unwrap_or(line) }
}

/// Spoken "new line", "new paragraph" and "bullet" as line breaks.
fn spoken_breaks(text: &str) -> String {
    let text = replace_spoken(text, &["new paragraph"], "\n\n");
    let text = replace_spoken(&text, &["new line"], "\n");
    replace_spoken(&text, &["bullet point", "next bullet", "bullet"], "\n- ")
}

fn replace_spoken(text: &str, spoken: &[&str], replacement: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(next) = rest.chars().next() {
        let after = out.chars().next_back().is_none_or(char::is_whitespace).then(|| {
            spoken.iter().find_map(|phrase| {
                let tail = rest.get(..phrase.len())?.eq_ignore_ascii_case(phrase).then(|| &rest[phrase.len()..])?;
                (!tail.starts_with(char::is_alphanumeric)).then_some(tail)
            })
        });
        if let Some(tail) = after.flatten() {
            // A bullet starts on the line that's already open; breaks add up.
            let kept = if replacement == "\n- " { out.trim_end() } else { out.trim_end_matches(' ') };
            out.truncate(kept.len());
            out.push_str(replacement);
            rest = tail.strip_prefix([',', '.', ':', '-']).unwrap_or(tail).trim_start();
        } else {
            out.push(next);
            rest = &rest[next.len_utf8()..];
        }
    }
    out
}

fn drop_connectives(mut note: &str) -> &str {
    const BARE: &[&str] = &["and then", "and also", "and", "also", "then", "plus"];
    const WITH_COMMA: &[&str] = &[
        "so", "okay", "ok", "yeah", "oh", "well", "anyway", "alright", "basically", "first", "firstly", "second", "secondly",
        "third", "thirdly", "next", "finally", "lastly",
    ];
    let after = |note: &'_ str, word: &str| -> Option<usize> {
        note.get(..word.len())?.eq_ignore_ascii_case(word).then_some(word.len())
    };
    while let Some(rest) = BARE.iter().chain(WITH_COMMA).find_map(|word| {
        let rest = &note[after(note, word)?..];
        let rest = rest.strip_prefix(", ").or_else(|| rest.strip_prefix(' ').filter(|_| BARE.contains(word)))?;
        rest.starts_with(char::is_alphanumeric).then_some(rest)
    }) {
        note = rest;
    }
    note
}

fn note_sentences(line: &str) -> Vec<String> {
    const ABBREVIATIONS: &[&str] =
        &["mr", "mrs", "ms", "dr", "st", "jr", "sr", "prof", "vs", "etc", "inc", "ltd", "approx", "e.g", "i.e"];
    let chars: Vec<char> = line.chars().collect();
    let mut sentences = Vec::new();
    let mut start = 0;
    for index in 0..chars.len() {
        if !ends_sentence(&chars, index) {
            continue;
        }
        let sentence: String = chars[start..=index].iter().collect();
        if let Some(word) = sentence.strip_suffix('.').and_then(|text| text.split_whitespace().next_back()) {
            let initial = word.chars().count() == 1 && word.chars().all(char::is_alphabetic);
            if initial || ABBREVIATIONS.contains(&word.to_lowercase().as_str()) {
                continue;
            }
        }
        sentences.push(sentence);
        start = index + 1;
    }
    sentences.push(chars[start..].iter().collect());
    sentences.iter().map(|sentence| sentence.trim().to_string()).filter(|sentence| !sentence.is_empty()).collect()
}

/// "Shopping list: eggs, milk and bread" as its title and three or more short items.
fn colon_list(line: &str, english: bool) -> Option<(&str, Vec<&str>)> {
    let (intro, body) = line.split_once(": ")?;
    let mut items: Vec<&str> = without_final_stop(body.trim()).split(", ").map(str::trim).collect();
    if english {
        let last = items.pop()?;
        let last = ["and ", "or "].iter().find_map(|word| last.strip_prefix(word)).unwrap_or(last);
        match last.split_once(" and ").or_else(|| last.split_once(" or ")) {
            Some((left, right)) => items.extend([left.trim(), right.trim()]),
            None => items.push(last),
        }
    }
    let short = |item: &&str| (1..=4).contains(&item.split_whitespace().count()) && !item.contains(['.', '!', '?', ':', '。', '！', '？']);
    (!intro.trim().is_empty() && items.len() >= 3 && items.iter().all(short)).then(|| (intro.trim(), items))
}

/// "I'm gonna call" as "I'm going to call". Never inside quotes, nor on a capitalized word mid-sentence, which is a name.
fn expand_contractions(text: &str) -> String {
    const INFORMAL: &[(&str, &str)] =
        &[("gonna", "going to"), ("wanna", "want to"), ("gotta", "got to"), ("kinda", "kind of"), ("lemme", "let me")];
    let mut out = String::with_capacity(text.len());
    let mut quoted = false;
    for piece in text.split_inclusive(|c: char| !(c.is_alphanumeric() || matches!(c, '\'' | '’'))) {
        let word = piece.trim_end_matches(|c: char| !(c.is_alphanumeric() || matches!(c, '\'' | '’')));
        let expanded = INFORMAL.iter().find(|(informal, _)| !quoted && word.eq_ignore_ascii_case(informal));
        match expanded {
            Some((informal, full)) if word == *informal => out.push_str(full),
            Some((_, full)) if starts_sentence(&out) => {
                out.push_str(&full[..1].to_uppercase());
                out.push_str(&full[1..]);
            }
            _ => out.push_str(word),
        }
        let mark = &piece[word.len()..];
        out.push_str(mark);
        quoted = match mark {
            "\"" => !quoted,
            "“" => true,
            "”" => false,
            _ => quoted,
        };
    }
    out
}

/// "Yeah, sounds good" as "Yeah sounds good".
fn drop_interjection_commas(text: &str, opens: bool) -> String {
    const INTERJECTIONS: &[&str] = &[
        "yeah", "yes", "yep", "yup", "no", "nope", "nah", "ok", "okay", "oh", "hey", "hi", "hello", "so", "well", "sure",
        "alright", "cool", "thanks",
    ];
    let mut opens = opens;
    let mut words: Vec<&str> = text.split(' ').collect();
    let last = words.len() - 1;
    for (index, word) in words.iter_mut().enumerate() {
        let said = *word;
        if let Some(bare) = said.strip_suffix(',').filter(|bare| opens && index < last && INTERJECTIONS.contains(&bare.to_lowercase().as_str())) {
            *word = bare;
        }
        opens = said.contains('\n') || ends_with_sentence(said);
    }
    words.join(" ")
}

fn collapse_spaces(text: &str) -> String {
    let lines: Vec<String> = text
        .split('\n')
        .map(|line| line.split([' ', '\t']).filter(|word| !word.is_empty()).collect::<Vec<_>>().join(" "))
        .collect();
    lines.join("\n").trim().into()
}

/// No space before a mark, except an emoticon such as ":-)", and no comma left at the start.
fn tighten_punctuation(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for (at, c) in text.char_indices() {
        let emoticon = ["(", ")", "-(", "-)"].iter().any(|face| text[at + c.len_utf8()..].starts_with(face));
        if matches!(c, ',' | '.' | ';' | ':' | '!' | '?') && !emoticon {
            out.truncate(out.trim_end().len());
        }
        out.push(c);
    }
    out.trim_start_matches([',', ';', ' ']).trim().into()
}

/// A full stop for each line that has no mark yet. An address on its own is no sentence.
fn end_sentences(text: &str) -> String {
    const CLOSED: &[char] = &['.', '!', '?', '…', '"', '”', ')', ']', ':', ',', ';', '。', '！', '？', '」', '』', '）'];
    let end = |line: &str| match line.chars().next_back() {
        None => String::new(),
        Some(last) if CLOSED.contains(&last) || (line.contains('@') && !line.contains(' ')) => line.into(),
        Some('\u{3040}'..='\u{30ff}' | '\u{3400}'..='\u{9fff}') => format!("{line}。"),
        Some(_) => format!("{line}."),
    };
    text.split('\n').map(end).collect::<Vec<_>>().join("\n")
}

/// A full stop counts only before a space or the end, so "gmail.com" ends nothing.
fn ends_sentence(chars: &[char], index: usize) -> bool {
    match chars[index] {
        '。' | '！' | '？' => true,
        '.' | '!' | '?' | '…' => chars.get(index + 1).is_none_or(|next| next.is_whitespace()),
        _ => false,
    }
}

fn ends_with_sentence(text: &str) -> bool {
    text.trim_end_matches(['"', '”', '’', '\'', ')', ']']).ends_with(['.', '!', '?', '…', '。', '！', '？'])
}

fn starts_sentence(before: &str) -> bool {
    let line = before.rsplit('\n').next().unwrap_or_default().trim();
    line.is_empty() || line == "-" || ends_with_sentence(line)
}

fn is_address(word: &str) -> bool {
    word.split_whitespace().next().is_some_and(|word| word.contains('@'))
}

fn capitalize_sentences(text: &str, opens: bool) -> String {
    // Words after "…" go on with the same sentence.
    let ended = |word: &str| ends_with_sentence(word) && !word.ends_with('…');
    sentence_starts(text, opens, ended, |word| {
        let mut chars = word.chars();
        chars.next().map_or_else(String::new, |first| first.to_uppercase().chain(chars).collect())
    })
}

/// Acronyms and words with capitals inside, such as "NASA" and "iPhone", keep their case.
fn lowercase_sentences(text: &str, opens: bool) -> String {
    sentence_starts(text, opens, ends_with_sentence, |word| {
        let word_only: String = word.chars().take_while(|c| c.is_alphabetic() || matches!(c, '\'' | '’')).collect();
        if word_only != "OK" && word_only.chars().skip(1).any(char::is_uppercase) {
            return word.into();
        }
        let rest = &word[word_only.len()..];
        if word_only == "OK" { format!("ok{rest}") } else {
            let mut chars = word.chars();
            chars.next().map_or_else(String::new, |first| first.to_lowercase().chain(chars).collect())
        }
    })
}

/// Rewrites the first word of each sentence. `opens` tells if `text` starts one.
fn sentence_starts(text: &str, opens: bool, ended: impl Fn(&str) -> bool, rewrite: impl Fn(&str) -> String) -> String {
    let mut out = String::with_capacity(text.len());
    let mut starts = opens;
    for piece in text.split_inclusive(char::is_whitespace) {
        let word = piece.trim_end();
        let at = word.find(char::is_alphanumeric).unwrap_or(word.len());
        if starts && !is_address(word) && word[at..].starts_with(char::is_alphabetic) {
            out.push_str(&word[..at]);
            out.push_str(&rewrite(&word[at..]));
        } else {
            out.push_str(word);
        }
        out.push_str(&piece[word.len()..]);
        let only_marks = at == word.len() && !ended(word);
        starts = piece.ends_with('\n') || ended(word) || (starts && only_marks && word != "-");
    }
    out
}

/// English "i", "i'm", "i'll", "i've" and "i'd" from one case to the other, never "i.e." or an address.
fn recase_i(text: &str, from: char, to: char) -> String {
    let recased = |piece: &str| -> Option<String> {
        let word = piece.trim_start_matches(|c: char| !c.is_alphanumeric() && c != '@' && c != '\'');
        let rest = word.strip_prefix(from)?;
        let suffix = rest.strip_prefix(['\'', '’']).map_or(Some(rest), |tail| {
            ["m", "ll", "ve", "d"].iter().find_map(|end| tail.strip_prefix(end))
        })?;
        let ends = !suffix.starts_with(|c: char| c.is_alphanumeric() || matches!(c, '@' | '\'' | '’'))
            && !suffix.strip_prefix('.').is_some_and(|after| after.starts_with(char::is_alphabetic));
        ends.then(|| format!("{}{to}{rest}", &piece[..piece.len() - word.len()]))
    };
    text.split_inclusive(char::is_whitespace).map(|piece| recased(piece).unwrap_or_else(|| piece.into())).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use super::Style::{Casual, Notes, Polished, Verbatim};

    #[test]
    fn each_style_writes_a_dictation_as_hex_does() {
        for (said, expected) in [
            (
                "Um, buy milk. Call the dentist. Book the flights.",
                [
                    "Buy milk. Call the dentist. Book the flights.", "buy milk. call the dentist. book the flights",
                    "- Buy milk\n- Call the dentist\n- Book the flights", "Um, buy milk. Call the dentist. Book the flights.",
                ],
            ),
            (
                "i'm running late start without me",
                [
                    "I'm running late start without me.", "i'm running late start without me",
                    "I'm running late start without me", "i'm running late start without me",
                ],
            ),
            (
                "Yeah, I'll  text John about the iPhone order tomorrow.",
                [
                    "Yeah, I'll text John about the iPhone order tomorrow.", "yeah i'll text John about the iPhone order tomorrow",
                    "I'll text John about the iPhone order tomorrow", "Yeah, I'll text John about the iPhone order tomorrow.",
                ],
            ),
        ] {
            assert_eq!([Polished, Casual, Notes, Verbatim].map(|style| format(said, style, "en")), expected, "{said}");
        }
        for (said, style, language, expected) in [
            ("erm i think i'll go, it's fine", Polished, "en", "I think I'll go, it's fine."),
            ("I'm gonna call. Gonna Fly Now is \"gonna win\"", Polished, "en", "I'm going to call. Going to Fly Now is \"gonna win\""),
            ("we saw Gonna Fly Now", Polished, "en", "We saw Gonna Fly Now."),
            ("Um. Buy milk , please", Polished, "en", "Buy milk, please."),
            ("john@gmail.com is mine. call me", Polished, "en", "john@gmail.com is mine. Call me."),
            ("john@gmail.com", Polished, "en", "john@gmail.com"),
            ("well… maybe... yes", Polished, "en", "Well… maybe... Yes."),
            ("first line\nsecond line", Polished, "en", "First line.\nSecond line."),
            ("dimmi i nomi", Polished, "it", "Dimmi i nomi."),
            ("好的，明天见", Polished, "zh", "好的，明天见。"),
            ("Mmm, creo que sí, eh, pero no estoy seguro.", Polished, "es-ES", "Creo que sí, pero no estoy seguro."),
            ("Eh, ¿qué tal? Padre e hijo.", Polished, "es", "¿Qué tal? Padre e hijo."),
            ("Äh, das ist eh egal.", Polished, "de-DE", "Das ist eh egal."),
            ("det er bra, eh, vi ses", Polished, "nb-NO", "Det er bra, vi ses."),
            ("I think I can, i.e. maybe.", Casual, "en", "i think i can, i.e. maybe"),
            ("OK, can you send me the deck?", Casual, "en", "ok can you send me the deck?"),
            ("NASA launched it. Wow!", Casual, "en", "NASA launched it. wow!"),
            ("One. Two. Three. Four.", Casual, "en", "one. two. three. four."),
            ("Sí, claro.", Casual, "es", "sí, claro"),
            ("So, first, buy milk. And then call the dentist.", Notes, "en", "- Buy milk\n- Call the dentist"),
            ("Shopping list: eggs, milk, and bread.", Notes, "en", "Shopping list:\n- Eggs\n- Milk\n- Bread"),
            ("List: a, b, x or é", Notes, "en", "List:\n- A\n- B\n- X\n- É"),
            ("Dr. Patel called. Call her back.", Notes, "en", "- Dr. Patel called\n- Call her back"),
            ("Note: the build is green.", Notes, "en", "Note: the build is green"),
            ("todo bullet ship it. Then tag it bullet tell Ravi", Notes, "en", "Todo\n- Ship it. Then tag it\n- Tell Ravi"),
            ("Groceries new line milk new paragraph then eggs", Notes, "en", "Groceries\nMilk\n\nEggs"),
            ("milk new line, new line bread", Notes, "en", "Milk\n\nBread"),
            ("bullet john@gmail.com bullet call Ravi", Notes, "en", "- john@gmail.com\n- Call Ravi"),
            ("um", Polished, "en", "um"),
            ("  ", Notes, "en", ""),
        ] {
            assert_eq!(format(said, style, language), expected, "{said}");
        }
    }

    #[test]
    fn with_automatic_language_only_english_loses_its_fillers() {
        for (said, expected) in [
            ("So, um, I think it's gonna work", "So, I think it's going to work."),
            ("Um, let's go", "Let's go."),
            ("um café, por favor", "Um café, por favor."),
            ("Eu quero um café e um pão.", "Eu quero um café e um pão."),
            ("Abre um arquivo com o nome that", "Abre um arquivo com o nome that."),
            ("Das er kommt, ist gut", "Das er kommt, ist gut."),
        ] {
            for language in ["auto", ""] {
                assert_eq!(format(said, Polished, language), expected, "{said}");
            }
        }
    }

    /// Joins and types phrases one after another, the last one with "Done".
    fn typed(phrases: &[&str], style: Style) -> String {
        let mut previous = None;
        let mut out = String::new();
        for (index, said) in phrases.iter().enumerate() {
            let words = if index == 0 { said.to_string() } else { format!(" {said}") };
            out += &phrase(&words, previous, style, "auto", index + 1 == phrases.len());
            previous = Some(said);
        }
        out
    }

    #[test]
    fn phrases_typed_one_by_one_read_like_one_dictation() {
        let said = ["I think we should", "um, go with the toggle.", "It's gonna be faster", "and simpler"];
        assert_eq!(typed(&said, Polished), "I think we should go with the toggle. It's going to be faster and simpler.");
        assert_eq!(typed(&said, Casual), "i think we should go with the toggle. it's gonna be faster and simpler");
        assert_eq!(typed(&said, Verbatim), "I think we should um, go with the toggle. It's gonna be faster and simpler");
        assert_eq!(typed(&said, Notes), "I think we should go with the toggle\nIt's gonna be faster and simpler");

        assert_eq!(typed(&["Sounds good.", "See you at 5."], Casual), "sounds good. see you at 5");
        assert_eq!(typed(&["Can you come?", "I'll wait."], Casual), "can you come? i'll wait");
        assert_eq!(typed(&["Buy milk. Call the dentist.", "And then book the flights."], Notes), "Buy milk\nCall the dentist\nBook the flights");
        assert_eq!(typed(&["Groceries", "new line milk.", "New line.", "Eggs."], Notes), "Groceries\nMilk\nEggs");
        assert_eq!(typed(&["To do.", "Bullet.", "Ship it."], Notes), "To do\n- Ship it");
        assert_eq!(phrase(" Um.", Some("Hello."), Polished, "en", false), "");
        assert_eq!(phrase(", right?", Some("It works"), Polished, "auto", false), ", right?");
    }
}
