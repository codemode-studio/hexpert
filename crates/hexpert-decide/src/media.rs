//! Playback and volume commands ("skip this song", "abaixa o volume", "volume to 30"), which need no assistant.

use crate::rules::{clause_breaks, names_hexpert, normalize, not_a_command, open_app, resolve_app, strip_leading_fillers};
use crate::types::{Action, AppInfo, DecideRequest};

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Command {
    Next,
    Previous,
    Play,
    Pause,
    Mute,
    Unmute,
    /// Percentage points up or down.
    Change(i8),
    /// Percent.
    Set(u8),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Media {
    pub command: Command,
    /// The player named, when one was.
    pub app: Option<AppInfo>,
    /// "Go to Spotify and skip this song" also brings the player up.
    pub opens: bool,
    /// "Next" or "turn it down" could be meant for someone in the room, so it only counts while something plays.
    pub vague: bool,
}

const STEP: i8 = 10;
const TRACK: &[&str] = &["music", "song", "songs", "track", "tune", "musica", "musicas", "faixa", "cancao"];
const PLAYING: &[&str] = &["video", "podcast", "episode", "playback", "playing", "episodio", "spotify", "tocando"];
const SOUND: &[&str] = &["volume", "sound", "audio", "som", "speaker", "speakers"];

/// The command to run now. In continuous listening a vague one stays out until d1 says who it's for.
pub fn command(req: &DecideRequest) -> Option<Action> {
    let media = find(req)?;
    let addressed = !req.continuous_mode || names_hexpert(&req.text);
    (!media.vague || addressed).then_some(Action::Media(Media { vague: false, ..media }))
}

pub fn vague_command(req: &DecideRequest) -> Option<Action> {
    find(req).filter(|media| media.vague).map(Action::Media)
}

fn find(req: &DecideRequest) -> Option<Media> {
    let norm = normalize(&req.text);
    if req.awaiting_answer || not_a_command(&norm) {
        return None;
    }
    let spoken = parse(strip_leading_fillers(&norm), &req.apps);
    // "Pause" or "skip" during a task may be about the task.
    let is_sound = |media: &Media| matches!(media.command, Command::Mute | Command::Unmute | Command::Change(_) | Command::Set(_));
    if let Some(media) = spoken.filter(|media| !media.vague || !req.assistant_busy || is_sound(media)) {
        return Some(media);
    }
    let lower = req.text.to_lowercase();
    clause_breaks(&lower).into_iter().find_map(|(end, separator)| {
        let Action::OpenApp { app_id, .. } = open_app(req, strip_leading_fillers(&normalize(&lower[..end])))? else { return None };
        let media = parse(strip_leading_fillers(&normalize(&lower[end + separator.len()..])), &req.apps)?;
        let app = req.apps.iter().find(|app| app.id == app_id).cloned();
        media.app.is_none().then_some(Media { app, opens: true, vague: false, ..media })
    })
}

fn parse(spoken: &str, apps: &[AppInfo]) -> Option<Media> {
    let mut text = spoken;
    while let Some(rest) = [
        " please", " now", " right now", " thanks", " thank you", " for me", " hexpert", " por favor", " agora", " pra mim", " ai",
    ].iter().find_map(|end| text.strip_suffix(end)) {
        text = rest;
    }
    let (text, app) = named_player(text, apps);
    let (text, step) = amount(text);
    let text = text.replace(" back on", " on");
    let words = text.split(' ')
        .filter(|word| !matches!(*word, "the" | "this" | "that" | "my" | "current" | "o" | "a" | "essa" | "esse" | "esta" | "este" | "minha" | "some"))
        .collect::<Vec<_>>();
    let command = level(&words).map(|percent| (Command::Set(percent), false)).or_else(|| playback(&words, step))?;
    Some(Media { command: command.0, vague: command.1 && app.is_none(), app, opens: false })
}

/// "… on Spotify", or "pause Spotify" with the app standing for what it plays.
fn named_player<'a>(text: &'a str, apps: &[AppInfo]) -> (std::borrow::Cow<'a, str>, Option<AppInfo>) {
    for separator in [" on ", " in ", " no ", " na ", " do ", " da "] {
        if let Some((before, name)) = text.rsplit_once(separator) {
            if let Some(app) = resolve_app(name, apps, false) {
                return (before.into(), Some(app.clone()));
            }
        }
    }
    for verb in ["pause ", "resume ", "unpause ", "pausa ", "pausar "] {
        if let Some(app) = text.strip_prefix(verb).and_then(|name| resolve_app(name, apps, false)) {
            return (format!("{verb}music").into(), Some(app.clone()));
        }
    }
    (text.into(), None)
}

fn amount(text: std::borrow::Cow<'_, str>) -> (String, i8) {
    const LITTLE: &[&str] = &["just a little bit", "a little bit", "just a bit", "a little", "a bit", "slightly", "um pouquinho", "um pouco"];
    const LOT: &[&str] = &["a whole lot", "a lot", "way", "much", "bem", "muito"];
    let padded = format!(" {text} ");
    for (phrases, step) in [(LITTLE, STEP / 2), (LOT, STEP * 5 / 2)] {
        if let Some(phrase) = phrases.iter().find(|phrase| padded.contains(&format!(" {phrase} "))) {
            return (padded.replacen(&format!(" {phrase} "), " ", 1).trim().to_string(), step);
        }
    }
    (text.into_owned(), STEP)
}

fn playback(words: &[&str], step: i8) -> Option<(Command, bool)> {
    use Command::*;
    let (first, last) = (*words.first()?, *words.last()?);
    // "Turn the music down" and "turn down the music" say the same.
    let turned = matches!(first, "turn" | "crank" | "bring" | "put").then(|| {
        ["up", "down", "off", "on"].into_iter().find_map(|way| {
            let object = if last == way { &words[1..words.len() - 1] }
                else if words.get(1) == Some(&way) { &words[2..] }
                else { return None };
            Some((way, object))
        })
    }).flatten();
    let is = |object: &[&str], kinds: &[&[&str]]| matches!(object, [word] if kinds.iter().any(|kind| kind.contains(word)));
    let it = |object: &[&str]| matches!(object, [] | ["it"]);
    if let Some((way, object)) = turned {
        let command = match way {
            "up" => Change(step),
            "down" => Change(-step),
            "off" if is(object, &[SOUND]) => Mute,
            "on" if is(object, &[SOUND]) => Unmute,
            "off" if is(object, &[TRACK]) => Pause,
            "on" if is(object, &[TRACK]) => Play,
            _ => return None,
        };
        let named = is(object, &[SOUND, TRACK]) || matches!(object, [kind, "volume"] if TRACK.contains(kind));
        return (named || it(object)).then_some((command, !named));
    }
    match words {
        ["volume", "up"] | ["mais", "volume"] => return Some((Change(step), false)),
        ["volume", "down"] | ["menos", "volume"] => return Some((Change(-step), false)),
        ["louder"] | ["make", "it", "louder"] | ["mais", "alto"] => return Some((Change(step), true)),
        ["quieter"] | ["softer"] | ["make", "it", "quieter"] | ["mais", "baixo"] => return Some((Change(-step), true)),
        ["make", object, "louder"] if is(&[object], &[SOUND, TRACK]) => return Some((Change(step), false)),
        ["make", object, "quieter"] if is(&[object], &[SOUND, TRACK]) => return Some((Change(-step), false)),
        ["musica" | "faixa", "anterior"] | ["volta", "musica"] => return Some((Previous, false)),
        ["proxima"] => return Some((Next, true)),
        ["tira", "do", "mudo"] => return Some((Unmute, false)),
        _ => {}
    }
    let verbs: &[(&[&str], Command, &[&[&str]])] = &[
        (&["skip", "to", "next"], Next, &[TRACK]),
        (&["skip"], Next, &[TRACK]),
        (&["play", "next"], Next, &[TRACK]),
        (&["go", "to", "next"], Next, &[TRACK]),
        (&["put", "on", "next"], Next, &[TRACK]),
        (&["switch", "to", "next"], Next, &[TRACK]),
        (&["next"], Next, &[TRACK]),
        (&["change", "to", "next"], Next, &[TRACK]),
        (&["change"], Next, &[TRACK]),
        (&["switch"], Next, &[TRACK]),
        (&["pula", "para", "proxima"], Next, &[TRACK]),
        (&["pula"], Next, &[TRACK]),
        (&["pular"], Next, &[TRACK]),
        (&["passa"], Next, &[TRACK]),
        (&["muda", "de"], Next, &[TRACK]),
        (&["muda"], Next, &[TRACK]),
        (&["troca", "de"], Next, &[TRACK]),
        (&["troca"], Next, &[TRACK]),
        (&["toca", "proxima"], Next, &[TRACK]),
        (&["proxima"], Next, &[TRACK]),
        (&["go", "back", "to", "previous"], Previous, &[TRACK]),
        (&["go", "to", "previous"], Previous, &[TRACK]),
        (&["play", "previous"], Previous, &[TRACK]),
        (&["play", "last"], Previous, &[TRACK]),
        (&["previous"], Previous, &[TRACK]),
        (&["volta", "para", "anterior"], Previous, &[TRACK]),
        (&["pause"], Pause, &[TRACK, PLAYING, SOUND]),
        (&["stop"], Pause, &[TRACK, PLAYING]),
        (&["pausa"], Pause, &[TRACK, PLAYING, SOUND]),
        (&["pausar"], Pause, &[TRACK, PLAYING, SOUND]),
        (&["para"], Pause, &[TRACK, PLAYING, SOUND]),
        (&["parar"], Pause, &[TRACK, PLAYING, SOUND]),
        (&["desliga"], Pause, &[TRACK]),
        (&["play"], Play, &[TRACK]),
        (&["resume"], Play, &[TRACK, PLAYING]),
        (&["unpause"], Play, &[TRACK, PLAYING]),
        (&["continue"], Play, &[TRACK, PLAYING]),
        (&["start"], Play, &[TRACK]),
        (&["toca"], Play, &[TRACK]),
        (&["continua"], Play, &[TRACK]),
        (&["volta", "tocar"], Play, &[TRACK]),
        (&["mute"], Mute, &[SOUND, TRACK]),
        (&["unmute"], Unmute, &[SOUND, TRACK]),
        (&["silencia"], Mute, &[SOUND, TRACK]),
        (&["muta"], Mute, &[SOUND, TRACK]),
        (&["desmuta"], Unmute, &[SOUND, TRACK]),
        (&["raise"], Change(step), &[SOUND]),
        (&["increase"], Change(step), &[SOUND]),
        (&["aumenta"], Change(step), &[SOUND, TRACK]),
        (&["aumentar"], Change(step), &[SOUND, TRACK]),
        (&["sobe"], Change(step), &[SOUND, TRACK]),
        (&["lower"], Change(-step), &[SOUND, TRACK]),
        (&["decrease"], Change(-step), &[SOUND]),
        (&["reduce"], Change(-step), &[SOUND]),
        (&["abaixa"], Change(-step), &[SOUND, TRACK]),
        (&["abaixar"], Change(-step), &[SOUND, TRACK]),
        (&["baixa"], Change(-step), &[SOUND, TRACK]),
        (&["diminui"], Change(-step), &[SOUND, TRACK]),
    ];
    // Said alone, these are talk or another command: "change", "para", "start".
    const STANDS_ALONE: &[&str] = &["skip", "next", "pause", "pausa", "play", "resume", "mute", "unmute", "unpause", "pula", "abaixa", "aumenta", "previous"];
    verbs.iter().find_map(|&(verb, command, objects)| {
        let object = words.strip_prefix(verb)?;
        if is(object, objects) {
            return Some((command, false));
        }
        let alone = object.is_empty() && verb.len() == 1 && STANDS_ALONE.contains(&first);
        let pronoun = matches!(object, ["it"] | ["one"]) && STANDS_ALONE.contains(&first);
        (alone || pronoun).then_some((command, true))
    })
}

/// "Volume to 30", "set the volume at fifty percent", "turn it up to 80", "volume no máximo".
fn level(words: &[&str]) -> Option<u8> {
    let words = words.strip_suffix(&["percent"]).or_else(|| words.strip_suffix(&["por", "cento"])).unwrap_or(words);
    let at = words.iter().position(|word| matches!(*word, "to" | "at" | "em" | "para" | "pra" | "no" | "ao"));
    let (before, amount) = match at {
        Some(at) => (&words[..at], &words[at + 1..]),
        None => {
            let at = words.iter().position(|word| *word == "volume")? + 1;
            match (&words[..at], &words[at..]) {
                (["max" | "full" | "maximum", "volume"], []) => return Some(100),
                (["half", "volume"], []) => return Some(50),
                split => split,
            }
        }
    };
    let about_volume = matches!(before, ["volume"] | ["set" | "put" | "turn" | "change" | "coloca" | "bota" | "poe" | "deixa" | "muda" | "aumenta" | "abaixa" | "raise" | "lower", "volume"]
        | ["turn", "up" | "down", "volume"] | ["turn", "volume", "up" | "down"] | ["turn", "it", "up" | "down"]);
    about_volume.then(|| number(amount)).flatten()
}

fn number(words: &[&str]) -> Option<u8> {
    const UNITS: &[(&str, u8)] = &[
        ("zero", 0), ("one", 1), ("two", 2), ("three", 3), ("four", 4), ("five", 5), ("six", 6), ("seven", 7), ("eight", 8), ("nine", 9),
        ("um", 1), ("dois", 2), ("tres", 3), ("quatro", 4), ("cinco", 5), ("seis", 6), ("sete", 7), ("oito", 8), ("nove", 9),
    ];
    const TENS: &[(&str, u8)] = &[
        ("ten", 10), ("fifteen", 15), ("twenty", 20), ("thirty", 30), ("forty", 40), ("fifty", 50), ("sixty", 60), ("seventy", 70),
        ("eighty", 80), ("ninety", 90), ("hundred", 100), ("dez", 10), ("quinze", 15), ("vinte", 20), ("trinta", 30), ("quarenta", 40),
        ("cinquenta", 50), ("sessenta", 60), ("setenta", 70), ("oitenta", 80), ("noventa", 90), ("cem", 100),
        ("max", 100), ("maximum", 100), ("full", 100), ("maximo", 100), ("half", 50), ("metade", 50),
    ];
    let look = |table: &[(&str, u8)], word: &str| table.iter().find(|(name, _)| *name == word).map(|(_, value)| *value);
    match words {
        [word] => word.parse().ok().or_else(|| look(TENS, word)).or_else(|| look(UNITS, word)),
        ["one", "hundred"] => Some(100),
        [tens, unit] | [tens, "e", unit] => Some(look(TENS, tens).filter(|tens| (20..100).contains(tens))? + look(UNITS, unit)?),
        _ => None,
    }.filter(|percent| *percent <= 100)
}

#[cfg(test)]
mod tests {
    use super::*;
    use Command::*;

    fn req(text: &str) -> DecideRequest {
        let app = |id: &str, name: &str| AppInfo { id: id.into(), name: name.into(), running: true, background: false, aliases: vec![] };
        DecideRequest {
            text: text.into(), continuous_mode: true,
            apps: vec![app("com.spotify.client", "Spotify"), app("com.apple.Music", "Music"), app("com.t3tools.t3code", "T3 Code")],
            ..Default::default()
        }
    }

    fn said(text: &str) -> Option<(Command, bool)> {
        find(&req(text)).map(|media| (media.command, media.vague))
    }

    #[test]
    fn hears_playback_and_volume_commands_in_english_and_portuguese() {
        for (text, command) in [
            ("Skip this song.", Next), ("Next song, please.", Next), ("Um, can you skip to the next track?", Next), ("Change the music.", Next),
            ("Pula essa música.", Next), ("Próxima música.", Next), ("Muda a música", Next), ("Troca de música", Next),
            ("Go back to the previous song", Previous), ("Música anterior", Previous),
            ("Pause the music.", Pause), ("Stop the music", Pause), ("Turn off the music", Pause), ("Pause this video", Pause), ("Para a música.", Pause),
            ("Resume the music", Play), ("Play some music", Play), ("Resume playing", Play),
            ("Turn the volume up", Change(10)), ("Turn up the music a little bit", Change(5)), ("Volume down", Change(-10)),
            ("Lower the volume a lot", Change(-25)), ("Abaixa o volume.", Change(-10)), ("Aumenta um pouco o som", Change(5)),
            ("Set the volume to 30%", Set(30)), ("Volume to fifty five percent", Set(55)), ("Turn it up to 80", Set(80)),
            ("Volume 20", Set(20)), ("Coloca o volume em trinta", Set(30)), ("Max volume", Set(100)), ("Volume no máximo", Set(100)),
            ("Mute the sound", Mute), ("Turn the sound back on", Unmute), ("Unmute the audio", Unmute),
        ] {
            assert_eq!(said(text), Some((command, false)), "{text}");
        }
    }

    #[test]
    fn a_command_that_could_be_for_someone_in_the_room_waits_for_d1() {
        for (text, meant) in [("Turn it down.", Change(-10)), ("Next.", Next), ("Skip this one", Next), ("Pause", Pause), ("Louder", Change(10)), ("Mute", Mute)] {
            assert_eq!(said(text), Some((meant, true)), "{text}");
            assert_eq!(command(&req(text)), None, "{text}");
            assert!(vague_command(&req(text)).is_some());
            assert!(command(&DecideRequest { continuous_mode: false, ..req(text) }).is_some(), "{text}");
            assert!(command(&req(&format!("Hexpert, {text}"))).is_some(), "{text}");
        }
        assert_eq!(find(&DecideRequest { assistant_busy: true, ..req("Pause") }), None);
        for text in ["Skip this song", "Turn it down a bit"] {
            assert!(find(&DecideRequest { assistant_busy: true, ..req(text) }).is_some(), "{text}");
        }
        assert_eq!(find(&DecideRequest { awaiting_answer: true, ..req("Skip") }), None);
    }

    #[test]
    fn a_named_player_is_kept_and_opened_when_asked() {
        for (text, command, opens) in [
            ("Go to Spotify and change music.", Next, true), ("Open Spotify and skip this song", Next, true), ("Abre o Spotify e pula essa música", Next, true),
            ("Skip this song on Spotify", Next, false), ("Pause Spotify", Pause, false), ("Pausa a música no Spotify", Pause, false),
        ] {
            let media = find(&req(text)).expect(text);
            assert_eq!((media.command, media.opens, media.vague), (command, opens, false), "{text}");
            assert_eq!(media.app.expect(text).name, "Spotify", "{text}");
        }
    }

    #[test]
    fn leaves_everything_else_alone() {
        for text in [
            "Don't skip this song.", "How do I turn the volume up?", "Open Spotify and play some jazz", "Play Bohemian Rhapsody", "Play some jazz",
            "Stop", "Stop it", "Change it", "Next week", "Skip the tests", "Skip the meeting", "Pause the deployment", "Turn it off", "Turn off the lights",
            "Turn down the offer", "Mute me", "Mute the microphone", "What song is this?", "The volume of orders is up", "Volume 130", "Set the timer to 30",
            "Para", "Muda o tema", "Start", "Continue", "Open Music", "Bring T3 Code up", "Next song is my favorite", "Turn up at 8",
        ] {
            assert_eq!(find(&req(text)), None, "{text}");
        }
    }
}
