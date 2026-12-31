import AppKit
import HexpertCore
import SwiftUI

enum ShortcutSlot: CaseIterable, Hashable {
    case talk, dictation, overlay, suggest, record, annotation

    var keyPath: WritableKeyPath<OverlayConfig, TalkKey> {
        switch self {
        case .talk: \.talkKey
        case .dictation: \.dictationKey
        case .overlay: \.overlayKey
        case .suggest: \.suggestKey
        case .record: \.recordKey
        case .annotation: \.annotationKey
        }
    }

    var title: String {
        switch self {
        case .talk: "Talk to Hexpert"
        case .dictation: "Dictate Text"
        case .overlay: "Show or Hide"
        case .suggest: "Suggest Now"
        case .record: "Start or Stop Recording"
        case .annotation: "Start or Stop Annotation"
        }
    }

    var symbol: String {
        switch self {
        case .talk: "sparkles"
        case .dictation: "mic"
        case .overlay: "rectangle.on.rectangle"
        case .suggest: "sparkles"
        case .record: "record.circle"
        case .annotation: "pencil.and.scribble"
        }
    }
}

struct VoicePage: View {
    private enum SleepUnit: Hashable {
        case seconds, minutes

        var range: ClosedRange<Int> {
            switch self {
            case .seconds: OverlayConfig.autoSleepRange
            case .minutes: 1...(OverlayConfig.autoSleepRange.upperBound / 60)
            }
        }

        var step: Int { self == .seconds ? 5 : 1 }
    }

    let coordinator: Coordinator
    @State private var download: HexEngine.Model?
    @State private var requestedLanguage = ""
    @State private var inputs = AudioInput.all()
    @State private var deviceObserver: AudioDeviceObserver?
    @State private var sleepUnit: SleepUnit = .minutes
    @State private var editingVocabulary = false
    @Environment(SetupStatus.self) private var status

    var body: some View {
        let recording = coordinator.recordingPhase != .idle || coordinator.speech != .idle
        Form {
            SetupSection(page: .voice, coordinator: coordinator)
            Section {
                Picker(selection: microphone) {
                    Text("System Default").tag(String?.none)
                    ForEach(inputs) { Text($0.name).tag(String?.some($0.id)) }
                } label: {
                    RowLabel("Microphone", symbol: "mic")
                }
                .disabled(recording)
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
                    Button("Edit…") { editingVocabulary = true }
                } label: {
                    RowLabel("Vocabulary", symbol: "character.book.closed")
                }
                Picker(selection: coordinator.binding(\.dictationStyle)) {
                    ForEach(DictationStyle.allCases, id: \.self) { Text($0.title) }
                } label: {
                    RowLabel("Dictation Style", symbol: "textformat", detail: coordinator.config.dictationStyle.detail)
                }
            }
            Section("Shortcuts") {
                ShortcutRecorderRow(coordinator: coordinator, slot: .talk)
                ShortcutRecorderRow(coordinator: coordinator, slot: .dictation)
                Picker(selection: coordinator.binding(\.talkMode)) {
                    Text("Hold to Talk").tag(TalkMode.hold)
                    Text("Press to Start and Stop").tag(TalkMode.toggle)
                } label: {
                    RowLabel("Shortcut Behavior", symbol: "hand.raised")
                }
                if !status.accessibility, !coordinator.config.computerUse.enabled {
                    LabeledContent { AllowButton(need: .accessibility) } label: {
                        RowLabel("Paste Dictation into Apps", symbol: "accessibility", detail: pasteHint)
                    }
                }
            }
            .disabled(coordinator.speech != .idle)
            AdvancedSection {
                Picker(selection: model) {
                    if current == nil {
                        Text(coordinator.speechModelName).tag(coordinator.config.speechModel)
                    }
                    ForEach(models) { model in
                        Text(model.installed ? model.name : "\(model.name) · \(size(model))").tag(model.id)
                    }
                } label: {
                    RowLabel(
                        "Speech Model", symbol: "waveform",
                        detail: [.starting, .loading].contains(coordinator.engineState) ? coordinator.engineState.detail(model: coordinator.speechModelName) : nil)
                }
                .disabled(models.isEmpty || recording)
                Toggle(isOn: coordinator.binding(\.lowerOtherSound)) {
                    RowLabel("Lower Other Sound While You Talk", symbol: "speaker.wave.1")
                }
                Toggle(isOn: coordinator.binding(\.autoSleepListening)) {
                    RowLabel(
                        "Stop Listening When Idle", symbol: "moon.zzz")
                }
                if coordinator.config.autoSleepListening {
                    LabeledContent {
                        HStack(spacing: 6) {
                            TextField("", value: sleepAmount, format: .number)
                                .labelsHidden()
                                .multilineTextAlignment(.trailing)
                                .textFieldStyle(.roundedBorder)
                                .frame(width: 52)
                            Stepper("", value: sleepAmount, in: sleepUnit.range, step: sleepUnit.step)
                                .labelsHidden()
                            Picker("", selection: sleepUnitBinding) {
                                Text("seconds").tag(SleepUnit.seconds)
                                Text("minutes").tag(SleepUnit.minutes)
                            }
                            .labelsHidden()
                            .frame(width: 96)
                        }
                    } label: {
                        RowLabel("Sleep after", symbol: "timer")
                    }
                }
                Toggle(isOn: coordinator.binding(\.turnOffMicWhenIdle)) {
                    RowLabel(
                        "Turn Off Microphone Between Uses", symbol: "mic.slash",
                        detail: "The first moment of speech can be clipped.")
                }
                .disabled(recording)
            }
        }
        .onAppear {
            sleepUnit = coordinator.config.autoSleepSeconds.isMultiple(of: 60) ? .minutes : .seconds
            inputs = AudioInput.all()
            deviceObserver = AudioInput.observeChanges {
                Task { @MainActor in inputs = AudioInput.all() }
            }
        }
        .onDisappear { deviceObserver = nil }
        .sheet(isPresented: $editingVocabulary) { VocabularySheet(coordinator: coordinator) }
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

    private var pasteHint: String {
        let needsModifiers = ShortcutSlot.allCases.contains { coordinator.config[keyPath: $0.keyPath].keyCode == nil }
        return needsModifiers
            ? "Needs Accessibility, as does your modifier-only shortcut in other apps. Until then, dictation goes to the clipboard."
            : "Needs Accessibility. Until then, dictation goes to the clipboard."
    }

    private var microphone: Binding<String?> {
        Binding(
            get: { inputs.first { $0.id == coordinator.config.microphone }?.id },
            set: { id in coordinator.update { $0.microphone = id } })
    }

    private var sleepAmount: Binding<Int> {
        Binding(
            get: {
                let seconds = coordinator.config.autoSleepSeconds
                return sleepUnit == .minutes ? max(1, (seconds + 30) / 60) : seconds
            },
            set: { value in
                let rawSeconds = sleepUnit == .minutes ? value * 60 : value
                let clamped = OverlayConfig.clampedAutoSleepSeconds(rawSeconds)
                coordinator.update { $0.autoSleepSeconds = clamped }
            })
    }

    private var sleepUnitBinding: Binding<SleepUnit> {
        Binding(
            get: { sleepUnit },
            set: { newUnit in
                guard newUnit != sleepUnit else { return }
                sleepUnit = newUnit
                if newUnit == .minutes {
                    let rounded = OverlayConfig.clampedAutoSleepSeconds(max(1, (coordinator.config.autoSleepSeconds + 30) / 60) * 60)
                    coordinator.update { $0.autoSleepSeconds = rounded }
                }
            })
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

private extension DictationStyle {
    var title: String {
        switch self {
        case .polished: "Polished"
        case .casual: "Casual"
        case .notes: "Notes"
        case .verbatim: "Verbatim"
        }
    }

    var detail: String {
        switch self {
        case .polished: "Full sentences, fillers trimmed"
        case .casual: "Texting: lowercase start, no final period"
        case .notes: "Short lines, a list for several items"
        case .verbatim: "Exact words from the model"
        }
    }
}

struct ShortcutRecorderRow: View {
    private static var cancelActive: (() -> Void)?

    let coordinator: Coordinator
    let slot: ShortcutSlot
    @State private var recording = false
    @State private var held: [TalkKey.Modifier] = []
    @State private var monitor: Any?
    @State private var refused: String?
    @State private var pending: TalkKey?

    var body: some View {
        let key = coordinator.config[keyPath: slot.keyPath]
        LabeledContent {
            HStack(spacing: 10) {
                if recording, let refused { Text(refused).font(.callout).foregroundStyle(.secondary) }
                Button {
                    recording ? stop() : start()
                } label: {
                    HStack(spacing: 8) {
                        if recording {
                            Circle().fill(.red).frame(width: 7, height: 7)
                                .padding(.leading, 4)
                            if held.isEmpty { Text("Press Shortcut") } else { KeyCaps(held.map(\.symbol)) }
                            KeyCaps(["esc"]).opacity(0.6)
                        } else {
                            KeyCaps(key.symbols)
                        }
                    }
                    .frame(minHeight: SettingsRow.height)
                    .padding(.horizontal, recording ? 4 : 0)
                    .background(.quaternary.opacity(recording ? 0.6 : 0), in: .rect(cornerRadius: 9))
                    .contentShape(.rect)
                }
                .buttonStyle(.plain)
                .accessibilityLabel(recording ? "Press Shortcut" : "\(slot.title) \(key.symbols.joined())")
                .help("Change Shortcut")
            }
        } label: {
            RowLabel(slot.title, symbol: slot.symbol)
        }
        .alert("Use \(pending?.symbols.joined() ?? "") as a global shortcut?", isPresented: Binding(
            get: { pending != nil }, set: { if !$0 { pending = nil } }
        ), presenting: pending) { shortcut in
            Button("Cancel", role: .cancel) {}
            Button("Use Shortcut") { coordinator.update { $0[keyPath: slot.keyPath] = shortcut } }
        } message: { _ in
            Text("Hexpert will capture this key even when you’re working in another app.")
        }
        .onDisappear(perform: stop)
        .onReceive(NotificationCenter.default.publisher(for: NSWindow.didResignKeyNotification)) { _ in stop() }
    }

    private func start() {
        Self.cancelActive?()
        stop()
        recording = true
        Self.cancelActive = { stop() }
        HotKey.suspendAll()
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .flagsChanged]) { event in
            let modifiers = TalkKey.Modifier.held(in: event)
            if event.type == .flagsChanged {
                if modifiers.count < held.count, let shortcut = TalkKey(key: "Modifiers", modifiers: held) {
                    save(shortcut)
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
            save(typed)
            return nil
        }
    }

    private func save(_ shortcut: TalkKey) {
        held = []
        let conflicts = ShortcutSlot.allCases.contains { $0 != slot && coordinator.config[keyPath: $0.keyPath] == shortcut }
        guard !TalkKey.taken.contains(shortcut), !conflicts else {
            refused = "Shortcut in use"
            return
        }
        stop()
        if shortcut.replacesTyping {
            pending = shortcut
        } else {
            coordinator.update { $0[keyPath: slot.keyPath] = shortcut }
        }
    }

    private func stop() {
        if let monitor { NSEvent.removeMonitor(monitor) }
        if recording {
            Self.cancelActive = nil
            HotKey.resumeAll()
        }
        monitor = nil
        held = []
        refused = nil
        recording = false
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

extension EngineState {
    func detail(model: String) -> String {
        switch self {
        case .off, .ready: "\(model), on this Mac"
        case .starting: "Starting \(model)"
        case .downloading(let fraction): "Downloading \(model) · \(fraction.formatted(.percent.precision(.fractionLength(0))))"
        case .loading: "Loading \(model)"
        case .failed(let message): message
        }
    }
}
