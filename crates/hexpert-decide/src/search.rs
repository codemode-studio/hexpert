use crate::compose::{chat_request, complete, nullable};
use crate::json::{Value, obj};
use crate::rules::normalize;
use crate::systemone::Server;
use crate::types::{Action, DecideRequest};

/// Sites Hexpert searches itself, and where their results live.
const SITES: &[(&str, &str)] = &[
    ("Amazon", "https://www.amazon.com/s?k="),
    ("YouTube", "https://www.youtube.com/results?search_query="),
    ("Google", "https://www.google.com/search?q="),
    ("Google Maps", "https://www.google.com/maps/search/"),
    ("Wikipedia", "https://en.wikipedia.org/w/index.php?search="),
    ("GitHub", "https://github.com/search?q="),
    ("Reddit", "https://www.reddit.com/search/?q="),
    ("eBay", "https://www.ebay.com/sch/i.html?_nkw="),
    ("Stack Overflow", "https://stackoverflow.com/search?q="),
];

const SYSTEM: &str = "Parse one spoken request to search a website into JSON. Never execute it. site: the website to search, exactly as listed, or null when none of the listed sites is named. query: the words to search for, copied from the request in their original language, without the site name, polite words or instructions such as find me or search for. Never translate or add words.";

const EXAMPLES: &[(&str, &str)] = &[
    ("Search Amazon for noise cancelling headphones", r#"{"site":"Amazon","query":"noise cancelling headphones"}"#),
    ("Procura no YouTube como trocar o pneu da bicicleta", r#"{"site":"YouTube","query":"como trocar o pneu da bicicleta"}"#),
    ("Busca en Google recetas de paella", r#"{"site":"Google","query":"recetas de paella"}"#),
    ("Find me a standing desk under 300 dollars on Amazon", r#"{"site":"Amazon","query":"standing desk under 300 dollars"}"#),
    ("Look up Ada Lovelace on Wikipedia", r#"{"site":"Wikipedia","query":"Ada Lovelace"}"#),
    ("Find me something nice for dinner", r#"{"site":null,"query":null}"#),
    ("Tell Pedro I bought the charger on Amazon", r#"{"site":null,"query":null}"#),
];

pub fn names_site(text: &str) -> bool {
    let said = format!(" {} ", normalize(text));
    SITES.iter().any(|(name, _)| said.contains(&format!(" {} ", normalize(name))))
}

/// Asks the extractor which listed site to search and for what, and opens its results page.
pub fn extract(server: &Server, req: &DecideRequest) -> Option<Action> {
    let names = SITES.iter().map(|(name, _)| *name).collect::<Vec<_>>().join(", ");
    let schema = obj([
        ("type", Value::String("object".into())),
        ("properties", obj([("site", nullable("One of the listed sites, or null.")), ("query", nullable("The search words, or null."))])),
        ("required", Value::Array(vec![Value::String("site".into()), Value::String("query".into())])),
        ("additionalProperties", Value::Bool(false)),
    ]);
    let body = chat_request(SYSTEM, EXAMPLES, format!("Sites: {names}\n{}", req.text), schema);
    plan(&complete(server, &body)?, req)
}

/// Accepts a listed site and only search words the user actually said.
fn plan(answer: &Value, req: &DecideRequest) -> Option<Action> {
    let field = |key: &str| answer.get(key).and_then(Value::as_str).map(str::trim).filter(|s| !s.is_empty() && *s != "null");
    let named = normalize(field("site")?);
    let (site, base) = SITES.iter().find(|(name, _)| normalize(name) == named)?;
    let query = field("query")?;
    let said = normalize(&req.text);
    let spoken: Vec<&str> = said.split_whitespace().collect();
    let words = normalize(query);
    if crate::rules::not_a_command(&said)
        || crate::rules::is_compound_or_compose_request(&said)
        || !format!(" {said} ").contains(&format!(" {named} "))
        || words.is_empty()
        || format!(" {words} ").contains(&format!(" {named} "))
        || !words.split_whitespace().all(|w| spoken.contains(&w))
    {
        return None;
    }
    Some(Action::OpenUrl { url: format!("{base}{}", encode(query)), site: (*site).into(), query: query.into() })
}

fn encode(text: &str) -> String {
    text.bytes()
        .map(|b| match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'.' | b'_' | b'~' => (b as char).to_string(),
            _ => format!("%{b:02X}"),
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json::parse;

    fn answer(text: &str, json: &str) -> Option<Action> {
        plan(&parse(json).unwrap(), &DecideRequest { text: text.into(), ..Default::default() })
    }

    #[test]
    fn opens_results_only_for_listed_sites_and_spoken_words() {
        assert_eq!(
            answer("Find me a USB-C hub with two HDMI ports on Amazon, under $50.", r#"{"site":"amazon","query":"USB-C hub with two HDMI ports under $50"}"#),
            Some(Action::OpenUrl {
                url: "https://www.amazon.com/s?k=USB-C%20hub%20with%20two%20HDMI%20ports%20under%20%2450".into(),
                site: "Amazon".into(),
                query: "USB-C hub with two HDMI ports under $50".into(),
            })
        );
        assert!(matches!(answer("Busca en YouTube tutoriales de SwiftUI", r#"{"site":"YouTube","query":"tutoriales de SwiftUI"}"#), Some(Action::OpenUrl { .. })));
        assert_eq!(answer("Search Etsy for a mug", r#"{"site":"Etsy","query":"mug"}"#), None, "unlisted site");
        assert_eq!(answer("Search Amazon for a mug", r#"{"site":"Amazon","query":"ceramic mug"}"#), None, "invented word");
        assert_eq!(answer("Open Amazon", r#"{"site":"Amazon","query":"Amazon"}"#), None, "nothing to search");
        assert_eq!(answer("Tell Ana I ordered the hub on Amazon", r#"{"site":"Amazon","query":"I ordered the hub on Amazon"}"#), None, "a sentence about the site");
        for text in [
            "Don't open Google for Orion",
            "How do I search Google for Orion?",
            "Don't search Google for Orion",
            "Não pesquisa Orion no Google",
            "Search Google for Orion and then email the first link",
        ] {
            assert_eq!(answer(text, r#"{"site":"Google","query":"Orion"}"#), None, "{text}");
        }
        assert_eq!(answer("Find me something nice", r#"{"site":null,"query":null}"#), None);
        assert_eq!(answer("Find coffee shops near me", r#"{"site":"Google Maps","query":"coffee shops"}"#), None, "site never named");
    }
}
