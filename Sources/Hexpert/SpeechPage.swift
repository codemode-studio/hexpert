import AppKit
import HexpertCore
import SwiftUI

struct SpeechPage: View {
    let coordinator: Coordinator
    @State private var inputs = AudioInput.all()

    var body: some View {
        let recording = coordinator.recordingPhase != .idle || coordinator.speech != .idle
        Form {
            Section("Speech Recognition") {
                Picker(selection: coordinator.binding(\.microphone)) {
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
                Picker(selection: coordinator.binding(\.speechLanguage)) {
                    if current?.detectsLanguage == true { Text("Automatic").tag("auto") }
                    ForEach(current?.languages ?? [coordinator.config.speechLanguage], id: \.self) { code in
                        Text(Locale.current.localizedString(forLanguageCode: code) ?? code).tag(code)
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
                    RowLabel("Status", symbol: "checkmark.seal")
                    if coordinator.engineState != .ready, coordinator.engineState != .off {
                        Text(coordinator.engineState.detail(model: coordinator.speechModelName))
                    }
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
                Text("Hexpert needs Accessibility to insert dictated text in other apps.")
            }
        }
        .onAppear { inputs = AudioInput.all() }
    }

    private var models: [HexEngine.Model] { coordinator.speechModels }
    private var current: HexEngine.Model? { models.first { $0.id == coordinator.config.speechModel } }

    /// Picking a model keeps the language when the model speaks it, else switches to detection or its first language.
    private var model: Binding<String> {
        Binding(get: { coordinator.config.speechModel }) { id in
            coordinator.update { config in
                config.speechModel = id
                guard let model = models.first(where: { $0.id == id }), !model.languages.contains(config.speechLanguage) else { return }
                config.speechLanguage = model.detectsLanguage ? "auto" : model.languages.first ?? config.speechLanguage
            }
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

    var body: some View {
        ForEach(SpeechAction.allCases, id: \.self) { action in
            row(action)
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
                .padding(.vertical, 4)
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
            let modifiers = TalkKey.Modifier.allCases.filter { event.modifierFlags.contains($0.flags) }
            if event.type == .flagsChanged {
                if modifiers.isEmpty, !held.isEmpty { refused = "Hold ⌃, ⌥ or ⌘ and press a letter, digit, Space or F-key." }
                held = modifiers
                return nil
            }
            if event.keyCode == 53 {
                stop()
                return nil
            }
            guard let name = TalkKey.key(forCode: Int(event.keyCode)), let typed = TalkKey(key: name, modifiers: modifiers) else {
                refused = "Hold ⌃, ⌥ or ⌘ and press a letter, digit, Space or F-key."
                return nil
            }
            let other: SpeechAction = action == .assistant ? .dictation : .assistant
            guard !TalkKey.taken.contains(typed), coordinator.config[keyPath: other.shortcut] != typed else {
                refused = "Shortcut in use"
                return nil
            }
            stop()
            coordinator.update { $0[keyPath: action.shortcut] = typed }
            return nil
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
