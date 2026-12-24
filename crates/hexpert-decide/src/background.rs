//! Requests to work out of sight, such as "check my orders on Amazon in the background". They run on a hidden desktop,
//! so the words that ask for it are taken out of the task.

use crate::rules;

const CUES: [&str; 12] = [
    "in the background", "in background", "while i keep working", "while i work", "while im working", "while i am working",
    "em segundo plano", "no segundo plano", "enquanto eu trabalho", "enquanto trabalho", "enquanto eu continuo trabalhando",
    "enquanto continuo trabalhando",
];

/// With these, "in the background" describes a sound or something that already runs.
const SOUNDS: [&str; 11] =
    ["play", "music", "song", "playlist", "podcast", "toca", "toque", "tocar", "musica", "running", "rodando"];
const KEEPS_OR_STOPS: [&str; 13] =
    ["stop", "quit", "close", "kill", "pause", "keep", "leave", "para", "pare", "fecha", "feche", "deixa", "mantem"];

/// The task without the words that send it to the background, or `None` when it isn't meant for there.
pub fn task(text: &str) -> Option<String> {
    let words: Vec<(usize, usize, String)> = text
        .split_whitespace()
        .map(|word| {
            let start = word.as_ptr() as usize - text.as_ptr() as usize;
            (start, start + word.len(), rules::normalize(word).replace(' ', ""))
        })
        .filter(|(_, _, word)| !word.is_empty())
        .collect();
    let cue = CUES.iter().find_map(|cue| {
        let cue: Vec<&str> = cue.split(' ').collect();
        let fits = |at: usize| words[at..at + cue.len()].iter().zip(&cue).all(|(word, cue)| word.2 == *cue);
        let last = words.len().checked_sub(cue.len())?;
        [last, 0].into_iter().find(|at| fits(*at)).map(|at| (at, at + cue.len()))
    })?;
    let rest = if cue.0 == 0 { cue.1..words.len() } else { 0..cue.0 };
    let words = &words[rest];
    // "Do it in the background" says nothing about what to do there.
    let vague = words.iter().all(|(_, _, word)| ["do", "it", "this", "that", "please", "faz", "isso", "isto"].contains(&word.as_str()));
    if words.len() < 2 || vague || KEEPS_OR_STOPS.contains(&words[0].2.as_str())
        || words.iter().any(|(_, _, word)| SOUNDS.contains(&word.as_str()))
    {
        return None;
    }
    let task = text[words[0].0..words[words.len() - 1].1].trim_end_matches([',', ';', ':', '.', '!']);
    let mut letters = task.chars();
    letters.next().map(|first| first.to_uppercase().chain(letters).collect())
}

/// "Stop the background task" and the like.
pub fn stops(text: &str) -> bool {
    let norm = rules::normalize(text);
    let mut words = norm.split(' ');
    let about = ["the", "that", "this", "my", "your", "work", "task", "in", "please", "a", "o", "tarefa", "trabalho", "em", "de", "segundo"];
    let mut named = false;
    matches!(words.next(), Some("stop" | "cancel" | "kill" | "end" | "para" | "pare" | "cancela" | "cancele"))
        && words.all(|word| {
            let place = word == "background" || word == "plano";
            named |= place;
            place || about.contains(&word)
        })
        && named
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_task_for_the_background_loses_only_the_words_that_send_it_there() {
        for (said, task) in [
            ("Check my orders on Amazon in the background.", "Check my orders on Amazon"),
            ("In the background, find a flight to Lisbon on May 3.", "Find a flight to Lisbon on May 3"),
            ("compare prices for the Framework 13 while I keep working", "Compare prices for the Framework 13"),
            ("While I'm working, book a table for two at Taberna", "Book a table for two at Taberna"),
            ("Procura um voo para Lisboa em segundo plano", "Procura um voo para Lisboa"),
            ("Enquanto eu trabalho, vê os meus pedidos na Amazon.", "Vê os meus pedidos na Amazon"),
        ] {
            assert_eq!(super::task(said).as_deref(), Some(task), "{said}");
        }
    }

    #[test]
    fn stopping_names_the_background_and_nothing_else() {
        for said in ["Stop the background task.", "Cancel the background work, please", "Para a tarefa em segundo plano"] {
            assert!(super::stops(said), "{said}");
        }
        for said in ["Stop", "Stop OpenCode from running in the background", "Stop the task"] {
            assert!(!super::stops(said), "{said}");
        }
    }

    #[test]
    fn a_background_that_isnt_a_place_to_work_stays_an_ordinary_request() {
        for said in [
            "Play some music in the background", "Stop OpenCode from running in the background", "Keep Slack open in the background",
            "Change the background to blue", "Remove the person in the background of this photo", "In the background", "Do it in the background?",
            "Deixa o Slack aberto em segundo plano",
        ] {
            assert_eq!(super::task(said), None, "{said}");
        }
    }
}
