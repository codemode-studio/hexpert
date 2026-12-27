import HexpertCore
import SwiftUI

struct VocabularySheet: View {
    private struct Word: Identifiable {
        let id = UUID()
        var term = ""
        var misheard = ""

        init() {}

        init(_ entry: SpeechVocabularyEntry) {
            term = entry.term
            misheard = entry.soundsLike.joined(separator: ", ")
        }

        var entry: SpeechVocabularyEntry? {
            let term = term.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !term.isEmpty else { return nil }
            let spellings = misheard.split(separator: ",").map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            return SpeechVocabularyEntry(term: term, soundsLike: spellings.filter { !$0.isEmpty })
        }
    }

    let coordinator: Coordinator

    @Environment(\.dismiss) private var dismiss
    @State private var words: [Word]
    @State private var showingAutomatic = false
    @FocusState private var focus: UUID?
    private let automatic: [String]

    init(coordinator: Coordinator) {
        self.coordinator = coordinator
        let own = coordinator.config.vocabulary
        _words = State(initialValue: own.isEmpty ? [Word()] : own.map(Word.init))
        automatic = ConfigFile.vocabularyStore.automaticTerms(besides: own)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Vocabulary").font(.title3.weight(.semibold))
            Form {
                Section {
                    ForEach($words) { $word in
                        HStack(spacing: 12) {
                            TextField("Word", text: $word.term)
                                .focused($focus, equals: word.id)
                                .frame(width: 170)
                            TextField("Misheard As", text: $word.misheard)
                            Button("Remove", systemImage: "trash") { words.removeAll { $0.id == word.id } }
                                .labelStyle(.iconOnly)
                                .buttonStyle(.borderless)
                        }
                        .labelsHidden()
                        .textFieldStyle(.roundedBorder)
                    }
                    Button("Add Word", systemImage: "plus") {
                        let word = Word()
                        words.append(word)
                        focus = word.id
                    }
                    .buttonStyle(.borderless)
                } header: {
                    HStack(spacing: 12) {
                        Text("Word").frame(width: 170, alignment: .leading)
                        Text("Misheard As, Separated by Commas")
                    }
                }
                if !automatic.isEmpty {
                    Section {
                        DisclosureRow(expanded: $showingAutomatic) { RowLabel("Added Automatically") }
                        if showingAutomatic {
                            Text(automatic.joined(separator: ", "))
                                .foregroundStyle(.secondary)
                                .textSelection(.enabled)
                        }
                    }
                }
            }
            .formStyle(.grouped)
            .scrollContentBackground(.hidden)
            HStack {
                Spacer()
                Button("Cancel") { dismiss() }
                    .buttonStyle(.glass)
                    .keyboardShortcut(.cancelAction)
                Button("Save") {
                    coordinator.update { $0.vocabulary = words.compactMap(\.entry) }
                    dismiss()
                }
                .buttonStyle(.glassProminent)
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 600, height: 460)
        .background(SheetSharing(hidden: coordinator.config.hideFromSharing))
        .onAppear { if words.count == 1, words[0].term.isEmpty { focus = words[0].id } }
    }
}
