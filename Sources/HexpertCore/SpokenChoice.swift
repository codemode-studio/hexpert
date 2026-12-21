extension UserQuestion {
    /// The choice a reply picks by number ("Option 2", "the first one") or by its exact label.
    package func choice(for reply: String) -> String? {
        choiceIndex(for: reply).map { choices[$0] }
    }

    package func choiceIndex(for reply: String) -> Int? {
        let spoken = AppConfirmation.normalize(reply)
        let named = ["open ", "abre ", "abrir "].lazy.compactMap { spoken.hasPrefix($0) ? String(spoken.dropFirst($0.count)) : nil }.first
        let labeled = choices.indices.filter { [spoken, named].contains(AppConfirmation.normalize(choices[$0])) }
        if labeled.count == 1 { return labeled[0] }

        var words = spoken.split(separator: " ").map(String.init).filter { !Self.fillers.contains($0) }
        let saysOption = words.contains { Self.optionWords.contains($0) }
        words.removeAll { Self.optionWords.contains($0) }
        // "The second one" and "um, option two" name one number. "One" is only a number on its own.
        if words.count > 1 { words.removeAll { ["one", "um", "uma"].contains($0) } }
        guard words.count == 1, let word = words.first else { return nil }
        if ["last", "ultimo", "ultima"].contains(word) { return choices.indices.last }
        let number = Self.numbers.firstIndex { $0.contains(word) }
            ?? (saysOption ? Self.soundalikes.firstIndex { $0.contains(word) } : nil)
        return number.flatMap { choices.indices.contains($0) ? $0 : nil }
    }

    private static let optionWords: Set<String> = ["option", "optium", "opcao", "number", "numero", "choice"]
    private static let fillers: Set<String> = [
        "the", "a", "o", "uh", "yes", "yeah", "ok", "okay", "please", "sim", "por", "favor",
        "i", "ll", "want", "take", "pick", "choose", "select", "go", "with", "open", "abre", "abrir", "quero", "escolho",
    ]
    private static let numbers: [Set<String>] = [
        ["1", "one", "first", "um", "uma", "primeiro", "primeira"],
        ["2", "two", "second", "dois", "duas", "segundo", "segunda"],
        ["3", "three", "third", "tres", "terceiro", "terceira"],
        ["4", "four", "fourth", "quatro", "quarto", "quarta"],
    ]
    /// What the speech model writes for a number it can't place, trusted only after "option" or "number".
    private static let soundalikes: [Set<String>] = [["won"], ["to", "too"], ["tree", "free"], ["for"]]
}
