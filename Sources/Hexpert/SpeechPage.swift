import AppKit
import HexpertCore
import SwiftUI

struct SpeechPage: View {
    let coordinator: Coordinator
    @State private var download: HexEngine.Model?
    @State private var requestedLanguage = ""
    @State private var inputs = AudioInput.all()

    var body: some View {
        let recording = coordinator.recordingPhase != .idle || coordinator.speech != .idle
        Form {
            Section("Speech Recognition") {
                Picker(selection: microphone) {
                    Text("System Default").tag(String?.none)
                    ForEach(inputs) { Text($0.name).tag(String?.some($0.id)) }
                } label: {
                    RowLabel("Microphone", symbol: "mic")
                }
                .disabled(recording)
                Picker(selection: model) {
                    if current == nil {
                        Text(coordinator.speechModelName).tag(coordinator.config.speechModel)
                    }
                    ForEach(models) { model in
                        Text(model.installed ? model.name : "\(model.name) · \(size(model))").tag(model.id)
                    }
                } label: {
                    RowLabel("Model", symbol: "waveform")
                }
                .disabled(models.isEmpty || recording)
                Picker(selection: language) {
                    if models.contains(where: \.detectsLanguage) || coordinator.config.speechLanguage == "auto" {
                        Text("Auto").tag("auto")
                    }
                    ForEach(languages, id: \.self) { code in
                        Text(languageName(code)).tag(code)
                    }
                } label: {
                    RowLabel("Language", symbol: "character.bubble")
                }
                .disabled(recording)
                LabeledContent {
                    switch coordinator.engineState {
                    case .ready: Label("Ready", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
                    case .off: Button("Load Speech Model") { coordinator.startEngine() }
                    case .failed: Button("Try Again") { coordinator.startEngine() }
                    case .downloading(let fraction): ProgressView(value: fraction).frame(width: 120)
                    case .starting, .loading: ProgressView().controlSize(.small)
                    }
                } label: {
                    RowLabel("Status", symbol: "checkmark.seal", detail: coordinator.engineState == .ready || coordinator.engineState == .off
                        ? nil : coordinator.engineState.detail(model: coordinator.speechModelName))
                }
            }
            Section("Shortcuts") {
                SpeechShortcuts(coordinator: coordinator)
                Picker(selection: coordinator.binding(\.talkMode)) {
                    Text("Hold to Talk").tag(TalkMode.hold)
                    Text("Press to Start and Stop").tag(TalkMode.toggle)
                } label: {
                    RowLabel("Recording Mode", symbol: "hand.raised")
                }
            }
            .disabled(coordinator.speech != .idle)
            Section {
                PermissionRow(permission: .accessibility)
            } footer: {
                if coordinator.config.talkKey.keyCode == nil || coordinator.config.dictationKey.keyCode == nil {
                    Text("Allow Accessibility to use modifier-only shortcuts in other apps and insert dictation into text fields.")
                } else {
                    Text("Accessibility lets Hexpert insert dictation into text fields. Otherwise it copies the text to the clipboard.")
                }
            }
        }
        .onAppear { inputs = AudioInput.all() }
        .alert("Download \(download?.name ?? "Speech Model")?", isPresented: Binding(
            get: { download != nil }, set: { if !$0 { download = nil } }
        ), presenting: download) { model in
            Button("Cancel", role: .cancel) {}
            Button(model.downloadBytes == nil ? "Download" : "Download \(size(model))") {
                select(model, language: requestedLanguage)
            }
        } message: { model in
            Text("\(languageName(requestedLanguage)) requires a different speech model. Hexpert will switch to \(model.name).")
        }
    }

    private var microphone: Binding<String?> {
        Binding(
            get: { inputs.first { $0.id == coordinator.config.microphone }?.id },
            set: { id in coordinator.update { $0.microphone = id } })
    }

    private var models: [HexEngine.Model] { coordinator.speechModels }
    private var current: HexEngine.Model? { models.first { $0.id == coordinator.config.speechModel } }

    private func languageName(_ code: String) -> String {
        code == "auto" ? "Auto" : Locale.current.localizedString(forLanguageCode: code) ?? code
    }

    private var languages: [String] {
        Set(models.flatMap(\.languages) + [coordinator.config.speechLanguage])
            .subtracting(["auto"]).sorted { languageName($0).localizedStandardCompare(languageName($1)) == .orderedAscending }
    }

    private var language: Binding<String> {
        Binding(get: { coordinator.config.speechLanguage }) { code in
            guard let model = HexEngine.Model.preferred(for: code, current: current, models: models) else { return }
            if model.id == current?.id || model.installed {
                select(model, language: code)
            } else {
                requestedLanguage = code
                download = model
            }
        }
    }

    private func select(_ model: HexEngine.Model, language: String) {
        coordinator.update { config in
            config.speechModel = model.id
            config.speechLanguage = language
        }
    }

    /// Picking a model keeps the language when the model speaks it, else switches to detection or its first language.
    private var model: Binding<String> {
        Binding(get: { coordinator.config.speechModel }) { id in
            guard let model = models.first(where: { $0.id == id }) else { return }
            let code = coordinator.config.speechLanguage
            select(model, language: model.supports(code) ? code : model.detectsLanguage ? "auto" : model.languages.first ?? code)
        }
    }

    private func size(_ model: HexEngine.Model) -> String {
        model.downloadBytes.map { Int64($0).formatted(.byteCount(style: .file)) } ?? "Download"
    }
}

private struct SpeechShortcuts: View {
    let coordinator: Coordinator
    @State private var recording: SpeechAction?
    @State private var held: [TalkKey.Modifier] = []
    @State private var monitor: Any?
    @State private var refused: String?
    @State private var pending: TalkKey?
    @State private var pendingAction: SpeechAction = .assistant

    var body: some View {
        ForEach(SpeechAction.allCases, id: \.self) { action in
            row(action)
        }
        .alert("Use \(pending?.symbols.joined() ?? "") as a global shortcut?", isPresented: Binding(
            get: { pending != nil }, set: { if !$0 { pending = nil } }
        ), presenting: pending) { shortcut in
            Button("Cancel", role: .cancel) {}
            Button("Use Shortcut") { coordinator.update { $0[keyPath: pendingAction.shortcut] = shortcut } }
        } message: { _ in
            Text("Hexpert will capture this key even when you’re typing in another app.")
        }
        .onDisappear(perform: stop)
        .onReceive(NotificationCenter.default.publisher(for: NSWindow.didResignKeyNotification)) { _ in stop() }
    }

    private func row(_ action: SpeechAction) -> some View {
        let active = recording == action
        let key = coordinator.config[keyPath: action.shortcut]
        return HStack(spacing: 10) {
            RowLabel(action.title, symbol: action == .assistant ? "sparkles" : "keyboard")
            Spacer()
            if active, let refused { Text(refused).font(.callout).foregroundStyle(.secondary) }
            Button {
                active ? stop() : start(action)
            } label: {
                HStack(spacing: 8) {
                    if active {
                        Circle().fill(.red).frame(width: 7, height: 7)
                            .padding(.leading, 4)
                        if held.isEmpty { Text("Press Shortcut") } else { KeyCaps(held.map(\.symbol)) }
                        KeyCaps(["esc"]).opacity(0.6)
                    } else {
                        KeyCaps(key.symbols)
                    }
                }
                .frame(minHeight: SettingsRow.height)
                .padding(.horizontal, active ? 4 : 0)
                .background(.quaternary.opacity(active ? 0.6 : 0), in: .rect(cornerRadius: 9))
                .contentShape(.rect)
            }
            .buttonStyle(.plain)
            .accessibilityLabel(active ? "Press Shortcut" : "\(action.title) \(key.symbols.joined())")
            .help("Change Shortcut")
        }
    }

    private func start(_ action: SpeechAction) {
        stop()
        recording = action
        HotKey.suspendAll()
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .flagsChanged]) { event in
            let modifiers = TalkKey.Modifier.held(in: event)
            if event.type == .flagsChanged {
                if modifiers.count < held.count, let shortcut = TalkKey(key: "Modifiers", modifiers: held) {
                    save(shortcut, for: action)
                } else {
                    held = modifiers
                }
                return nil
            }
            held = []
            if event.keyCode == 53, modifiers.isEmpty {
                stop()
                return nil
            }
            guard let name = TalkKey.key(forCode: Int(event.keyCode)), let typed = TalkKey(key: name, modifiers: modifiers) else {
                refused = "Unsupported key"
                return nil
            }
            save(typed, for: action)
            return nil
        }
    }

    private func save(_ shortcut: TalkKey, for action: SpeechAction) {
        held = []
        let other: SpeechAction = action == .assistant ? .dictation : .assistant
        guard !TalkKey.taken.contains(shortcut), coordinator.config[keyPath: other.shortcut] != shortcut else {
            refused = "Shortcut in use"
            return
        }
        stop()
        if shortcut.replacesTyping {
            pendingAction = action
            pending = shortcut
        } else {
            coordinator.update { $0[keyPath: action.shortcut] = shortcut }
        }
    }

    private func stop() {
        if let monitor { NSEvent.removeMonitor(monitor) }
        if recording != nil { HotKey.resumeAll() }
        monitor = nil
        held = []
        refused = nil
        recording = nil
    }
}

/// A shortcut drawn as keyboard keys, one cap per modifier and key.
struct KeyCaps: View {
    let keys: [String]

    init(_ keys: [String]) { self.keys = keys }

    var body: some View {
        HStack(spacing: 3) {
            ForEach(Array(keys.enumerated()), id: \.offset) { _, key in
                Text(key)
                    .font(.system(size: 12, weight: .medium))
                    .padding(.horizontal, 4)
                    .frame(minWidth: 22, minHeight: 22)
                    .background(.quaternary, in: .rect(cornerRadius: 5))
                    .overlay { RoundedRectangle(cornerRadius: 5).strokeBorder(.separator) }
            }
        }
        .accessibilityElement(children: .combine)
    }
}
