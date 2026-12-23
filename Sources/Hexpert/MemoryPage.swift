import AppKit
import HexpertCore
import SwiftUI

struct MemoryPage: View {
    let coordinator: Coordinator
    @State private var dropping = false
    @State private var showingEarlierWork = false
    @State private var habitIssue: String?

    static let budget = 120_000
    static let palette: [Color] = [
        Color(red: 0.75, green: 0.35, blue: 0.95), Color(red: 1, green: 0.27, blue: 0.23), Color(red: 0.04, green: 0.52, blue: 1),
        Color(red: 0.39, green: 0.82, blue: 1), .orange, Color(red: 0.19, green: 0.69, blue: 0.78), .yellow, .pink,
    ]

    var body: some View {
        Form {
            Section("Quick Facts") {
                TextEditor(text: coordinator.binding(\.facts))
                    .font(.body)
                    .frame(height: 90)
                    .scrollContentBackground(.hidden)
            }
            Section {
                ForEach(Array(sources.enumerated()), id: \.element.id) { index, source in
                    SourceRow(
                        coordinator: coordinator, source: source, color: color(index),
                        documents: coordinator.knowledgeDocuments[source.id])
                }
                dropZone
            } header: {
                HStack {
                    Text("Files and Folders")
                    Spacer()
                    Button("Add Files", systemImage: "doc") { choose(folders: false) }
                    Button("Add Folder", systemImage: "folder") { choose(folders: true) }
                }
            } footer: {
                VStack(alignment: .leading, spacing: 2) {
                    Text(coordinator.config.meetingsEnabled
                        ? "Quick facts and enabled files go to your assistant right away, and to every enabled provider when a recording starts."
                        : "Quick facts and enabled files go to your assistant right away.")
                    Text("\(usedTokens.tokenCount) of \(Self.budget.tokenCount) tokens used")
                        .monospacedDigit()
                        .foregroundStyle(usedTokens > Self.budget ? .orange : .secondary)
                }
            }
            if !coordinator.habits.isEmpty {
                Section("Habits") {
                    ForEach(coordinator.habits.reversed()) { habit($0) }
                    if let habitIssue { Label(habitIssue, systemImage: "exclamationmark.triangle").foregroundStyle(.orange) }
                }
            }
            Section {
                Toggle(isOn: coordinator.binding(\.rememberWork)) {
                    RowLabel(
                        "Remember Between Sessions", symbol: "clock.arrow.circlepath",
                        detail: "Shares your recent requests, their results and the habits Hexpert learns with your assistant provider.")
                }
                LabeledContent {
                    Button("Show…") { showingEarlierWork = true }
                } label: {
                    RowLabel("Earlier Work", symbol: "list.bullet")
                }
            }
        }
        .sheet(isPresented: $showingEarlierWork) { EarlierWorkSheet(coordinator: coordinator) }
        .onDisappear { coordinator.refreshAfterErasing() }
    }

    /// How much of the provider's context the user's own material takes.
    private var usedTokens: Int {
        sources.filter(\.enabled).reduce((coordinator.config.facts.count + coordinator.config.allInstructions.count) / 4) { $0 + tokens($1) }
    }

    private func habit(_ habit: Habit) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            VStack(alignment: .leading, spacing: 4) {
                Text(coordinator.config.display(habit.text))
                Text("“\(coordinator.config.display(habit.said))”").font(.callout).foregroundStyle(.secondary).lineLimit(2)
            }
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
            Button("Erase", systemImage: "trash") {
                do {
                    try coordinator.eraseHabit(habit.id)
                    habitIssue = nil
                } catch {
                    habitIssue = "Couldn't erase it. \(error.localizedDescription)"
                }
            }
            .labelStyle(.iconOnly)
            .buttonStyle(.borderless)
            .foregroundStyle(.red)
        }
    }

    private var sources: [KnowledgeSource] { coordinator.config.knowledge }

    private func color(_ index: Int) -> Color { Self.palette[index % Self.palette.count] }

    private func tokens(_ source: KnowledgeSource) -> Int {
        (coordinator.knowledgeDocuments[source.id] ?? []).reduce(0) { $0 + $1.tokens }
    }

    private var dropZone: some View {
        Label("Drop files or folders", systemImage: "plus")
            .foregroundStyle(dropping ? .primary : .secondary)
            .frame(maxWidth: .infinity, minHeight: 52)
            .background(dropping ? Color.accentColor.opacity(0.08) : .clear, in: .rect(cornerRadius: 10))
            .overlay {
                RoundedRectangle(cornerRadius: 10)
                    .strokeBorder(dropping ? Color.accentColor : .secondary.opacity(0.4), style: StrokeStyle(lineWidth: 1.5, dash: [5, 4]))
            }
            .dropDestination(for: URL.self) { urls, _ in
                add(urls)
                return true
            } isTargeted: { dropping = $0 }
    }

    private func choose(folders: Bool) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = !folders
        panel.canChooseDirectories = folders
        panel.allowsMultipleSelection = true
        panel.prompt = folders ? "Add Folder" : "Add Files"
        guard panel.runModal() == .OK else { return }
        add(panel.urls)
    }

    private func add(_ urls: [URL]) {
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        coordinator.update { config in
            for url in urls where url.isFileURL {
                let path = url.path.hasPrefix(home) ? "~" + url.path.dropFirst(home.count) : url.path
                guard !config.knowledge.contains(where: { $0.path == path }) else { continue }
                config.knowledge.append(KnowledgeSource(path: path))
            }
        }
    }
}

private func name(_ source: KnowledgeSource) -> String { (source.path as NSString).lastPathComponent }

private struct SourceRow: View {
    let coordinator: Coordinator
    let source: KnowledgeSource
    let color: Color
    let documents: [KnowledgeDocument]?

    var body: some View {
        HStack(spacing: SettingsRow.spacing) {
            SettingsTile(symbol: isFolder ? "folder.fill" : "doc.text.fill", color: color, size: SettingsRow.iconWidth)
            VStack(alignment: .leading, spacing: 2) {
                Text(name(source)).lineLimit(1)
                Text(detail).font(.caption).foregroundStyle(.secondary).lineLimit(1)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            Button("Remove \(name(source)) from Memory", systemImage: "trash", action: remove)
                .labelStyle(.iconOnly)
                .buttonStyle(.borderless)
                .foregroundStyle(.red)
                .help("Remove from Memory")
            Toggle("Use \(name(source))", isOn: Binding(get: { source.enabled }, set: { on in update { $0.enabled = on } }))
                .labelsHidden()
        }
        .frame(minHeight: SettingsRow.height)
        .contextMenu {
            Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([url]) }
            Button("Remove from Memory", role: .destructive, action: remove)
        }
    }

    private var url: URL { URL(fileURLWithPath: (source.path as NSString).expandingTildeInPath) }

    private var isFolder: Bool { (try? url.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true }

    private var detail: String {
        guard let documents else { return "Reading…" }
        guard !documents.isEmpty else { return isFolder ? "No readable files" : "Can't read this file" }
        let tokens = documents.reduce(0) { $0 + $1.tokens }.tokenCount + " tokens"
        return isFolder ? "\(source.path) · \(documents.count) files · \(tokens)" : tokens
    }

    private func update(_ change: (inout KnowledgeSource) -> Void) {
        coordinator.update { config in
            guard let index = config.knowledge.firstIndex(where: { $0.id == source.id }) else { return }
            change(&config.knowledge[index])
        }
    }

    private func remove() {
        coordinator.update { $0.knowledge.removeAll { $0.id == source.id } }
    }
}

extension Int {
    fileprivate var tokenCount: String {
        self >= 1000 ? (Double(self) / 1000).formatted(.number.precision(.fractionLength(0...1))) + "k" : "\(self)"
    }
}
