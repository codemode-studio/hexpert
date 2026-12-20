import HexpertCore
import SwiftUI

struct OverlayView: View {
    /// Transparent space around the island that leaves room for its shadow and floating tooltip pill.
    static let margins = EdgeInsets(top: 38, leading: 44, bottom: 60, trailing: 44)
    /// How far the island sits from the edges of the screen.
    static let screenGap: CGFloat = 12
    static let width: CGFloat = 360
    static let height: CGFloat = 620

    let coordinator: Coordinator
    let openSettings: () -> Void

    var body: some View {
        Island(coordinator: coordinator, openSettings: openSettings)
            .frame(width: Self.width, height: Self.height, alignment: coordinator.config.position.alignment)
            .padding(Self.margins)
            .environment(\.colorScheme, .dark)
    }
}

extension OverlayPosition {
    fileprivate var alignment: Alignment {
        switch (column, isTop) {
        case (.left, true): .topLeading
        case (.center, true): .top
        case (.right, true): .topTrailing
        case (.left, false): .bottomLeading
        case (.center, false): .bottom
        case (.right, false): .bottomTrailing
        }
    }
}

private let recording = Color(red: 1, green: 0.41, blue: 0.38)
private let gold = Color(red: 1, green: 0.81, blue: 0.42)
private let warningTint = Color(red: 1, green: 0.62, blue: 0.04)

private struct Island: View {
    enum Section: Hashable { case status, presets, approval, question, reminder, issue, answer, tray }

    let coordinator: Coordinator
    let openSettings: () -> Void
    @State private var hovering = false
    @State private var leaving: Task<Void, Never>?
    @State private var outsideClicks: Any?
    @State private var choosingPreset = false
    /// The newest card the user hid. A newer one shows again.
    @State private var hidden: UUID?
    /// An earlier card the user paged back to, or nil to follow the newest.
    @State private var viewing: UUID?
    @State private var question = ""
    @FocusState private var typing: Bool
    @State private var tooltip = IslandTooltip()
    @State private var pointer: CGPoint?
    @State private var tipTargets: [IslandTipTarget] = []
    @State private var islandWidth: CGFloat = 0
    @State private var tipWidth: CGFloat = 0

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var speaking: Bool {
        coordinator.speech != .idle || coordinator.continuousVoice == .speaking || coordinator.continuousVoice == .transcribing
    }
    private var meeting: Bool { coordinator.meeting != nil || coordinator.recordingPhase != .idle }

    private var engaged: Bool { hovering || typing || !question.isEmpty || viewing != nil }

    private enum Glance {
        case working(AssistantConversation.Request)
        case local(String)
        case result(Card, agent: String, answer: Answer)

        var key: String {
            switch self {
            case .working(let request): "working \(request.id)"
            case .local: "local"
            case .result(let card, _, _): "result \(card.id)"
            }
        }
    }

    private var glance: Glance? {
        guard !meeting, coordinator.speech == .idle, !engaged, bodySection == nil else { return nil }
        let request = coordinator.assistantRequest
        let last = coordinator.cards.last
        if let request, last?.id == request.id { return .working(request) }
        if let activity = coordinator.localActivity { return .local(activity) }
        if let last, last.id != hidden, let entry = last.answers.first, entry.value.isFinished {
            return .result(last, agent: entry.key, answer: entry.value)
        }
        return request.map(Glance.working)
    }

    private var expiringResult: UUID? {
        guard case .result(let card, let agent, let answer) = glance else { return nil }
        if answer.isStopped { return card.id }
        if case .done = answer, agent == "local" { return card.id }
        return nil
    }

    var body: some View {
        let glance = glance
        let position = coordinator.config.position
        let anchor = UnitPoint(
            x: position.column == .left ? 0 : position.column == .right ? 1 : 0.5,
            y: position.isTop ? 0 : 1)
        Halo(coordinator: coordinator, hover: haloHover)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: position.alignment)
            .overlay(alignment: position.alignment) {
                Group {
                    if let status = coordinator.control.status {
                        controlCapsule(status)
                            .frame(maxWidth: 340, alignment: position.alignment)
                    } else if let glance {
                        glanceCapsule(glance)
                            .frame(maxWidth: 340, alignment: position.alignment)
                    } else if !sections.isEmpty {
                        panel
                    } else if speaking {
                        capsule { SpeechStatus(coordinator: coordinator) }
                    }
                }
                .transition(reduceMotion ? .opacity : .scale(scale: 0.9, anchor: anchor).combined(with: .opacity))
                .padding(position.isTop ? .top : .bottom, 48)
                .animation(reduceMotion ? nil : .smooth(duration: 0.22), value: glance?.key)
                .animation(reduceMotion ? nil : .smooth(duration: 0.22), value: sections)
                .animation(reduceMotion ? nil : .smooth(duration: 0.2), value: speaking)
            }
            .onChange(of: speaking) {
                leaving?.cancel()
                hovering = false
            }
            .onChange(of: coordinator.cards.last?.id) {
                choosingPreset = false
                if coordinator.assistantRequest != nil {
                    viewing = nil
                    leaving?.cancel()
                    hovering = false
                } else if viewing != nil {
                    viewing = coordinator.cards.last?.id
                }
            }
            .onChange(of: engaged) { wasEngaged, isEngaged in
                guard wasEngaged, !isEngaged, !meeting, let last = coordinator.cards.last,
                      last.id != coordinator.assistantRequest?.id else { return }
                hidden = last.id
            }
            .task(id: expiringResult) {
                guard let id = expiringResult else { return }
                do { try await Task.sleep(for: .seconds(3)) } catch { return }
                hidden = id
            }
            .onChange(of: sections) { tooltip.clear() }
            .onAppear {
                outsideClicks = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { _ in
                    switch bodySection {
                    case .issue:
                        if coordinator.speechIssue != nil { coordinator.speechIssue = nil } else { coordinator.clearRecordingIssue() }
                    case .reminder: coordinator.dismissReminder()
                    case .answer: collapse()
                    default: if showsTray { collapse() }
                    }
                }
            }
            .onDisappear {
                outsideClicks.map(NSEvent.removeMonitor)
                outsideClicks = nil
            }
    }

    private func controlCapsule(_ status: AssistantControl.Status) -> some View {
        let active = status.phase == .controlling
        let tint = active ? recording : gold
        let app = coordinator.config.display(status.app)
        let label = switch status.phase {
        case .asking: "Control \(app)?"
        case .paused: "Paused · \(app)"
        case .controlling: "Controlling \(app)"
        }
        return capsule {
            Image(systemName: status.phase == .paused ? "pause.fill" : "cursorarrow")
                .foregroundStyle(tint)
                .accessibilityHidden(true)
            Text(label)
                .lineLimit(1)
                .truncationMode(.middle)
                .foregroundStyle(.white)
            if status.phase == .asking {
                IslandAction(title: "Later") { coordinator.control.later(status.id) }
                    .fixedSize()
            }
            if !active {
                IslandAction(title: "Allow", primary: true) { coordinator.control.allow(status.id) }
                    .fixedSize()
                    .accessibilityLabel("Allow control of \(app)")
            }
            if status.phase != .asking {
                Button { coordinator.stopAssistantRequest(status.owner) } label: {
                    HStack(spacing: 5) {
                        Image(systemName: "stop.fill").font(.system(size: 9))
                        Text("Stop")
                    }
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(.white)
                    .padding(.horizontal, 11)
                    .frame(height: 28)
                    .background(Color(red: 0.76, green: 0.18, blue: 0.16), in: .capsule)
                    .contentShape(.capsule)
                }
                .fixedSize()
                .buttonStyle(.pressable)
                .accessibilityLabel("Stop request")
            }
        }
        .overlay(Capsule().strokeBorder(tint.opacity(0.38), lineWidth: 1).allowsHitTesting(false))
    }

    private func glanceCapsule(_ glance: Glance) -> some View {
        capsule {
            glanceLabel(glance)
                .id(glance.key)
                .frame(height: 26)
                .background(IslandMouseArea(hover: haloHover, press: .init(tap: expand, hold: { false }, release: {})) { _ in })
                .padding(.trailing, 11)
        }
        .accessibilityElement(children: .combine)
        .accessibilityAddTraits(.isButton)
        .accessibilityAction(.default) { expand() }
    }

    @ViewBuilder private func glanceLabel(_ glance: Glance) -> some View {
        let config = coordinator.config
        switch glance {
        case .working(let request):
            let responding = coordinator.cards.last { $0.id == request.id }?.arrived.contains(request.agent) == true
            LiveStatusBadge(agent: request.agent, target: .working(request, responding: responding, config: config), config: config)
        case .local(let activity):
            LiveStatusBadge(agent: "local", target: .init(phase: config.display(activity), channel: nil), config: config)
        case .result(_, let agent, let answer):
            ResultLine(agent: agent, answer: answer, config: config)
        }
    }

    private func expand() {
        leaving?.cancel()
        hovering = true
    }

    private func capsule(@ViewBuilder content: () -> some View) -> some View {
        HStack(spacing: 8, content: content)
            .font(.system(size: 13, weight: .medium))
            .padding(.leading, 14)
            .padding([.vertical, .trailing], 3)
            .glass(Capsule())
    }

    private var panel: some View {
        let isTop = coordinator.config.position.isTop
        return VStack(spacing: 0) {
            ForEach(sections, id: \.self) { section in
                switch section {
                case .status:
                    StatusRow(coordinator: coordinator, card: bodySection == .answer ? shownCard : nil,
                              tray: showsTray)
                case .presets:
                    PresetList(coordinator: coordinator, openSettings: openSettings) { choosingPreset = false }
                case .approval:
                    if let approval = coordinator.approvals.first {
                        ApprovalBody(coordinator: coordinator, approval: approval, standalone: !meeting && !speaking)
                            .id(approval.id)
                    }
                case .question:
                    if let question = coordinator.pendingQuestion {
                        QuestionBody(coordinator: coordinator, question: question)
                    }
                case .reminder:
                    if let call = coordinator.upcoming {
                        ReminderBody(coordinator: coordinator, call: call)
                    }
                case .issue:
                    HStack(alignment: .top, spacing: 8) {
                        if coordinator.speechIssue?.copied == true {
                            Image(systemName: "checkmark.circle.fill").foregroundStyle(.green).padding(.top, 5)
                                .task {
                                    do { try await Task.sleep(for: .seconds(2)) } catch { return }
                                    if coordinator.speechIssue?.copied == true { coordinator.speechIssue = nil }
                                }
                        } else {
                            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(warningTint).padding(.top, 5)
                        }
                        Text(coordinator.config.display(coordinator.speechIssue?.message ?? coordinator.recordingIssue ?? ""))
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .lineLimit(5)
                            .padding(.top, 4)
                        if let text = coordinator.speechIssue?.text {
                            Chip(title: "Copy Text", help: "Copy transcript to clipboard") {
                                NSPasteboard.general.clearContents()
                                if NSPasteboard.general.setString(text, forType: .string) { coordinator.speechIssue = nil }
                            }
                        }
                    }
                    .padding(.horizontal, 16).padding(.bottom, 12)
                    .padding(.top, sections.first == .issue ? 8 : 0)
                case .answer:
                    if let card = shownCard {
                        AnswerBody(coordinator: coordinator, card: card, page: { viewing = $0 })
                    }
                case .tray:
                    Tray(
                        coordinator: coordinator, question: $question, typing: $typing, canShowAnswer: hiddenCard, followUp: bodySection == .answer,
                        choosePreset: { choosingPreset = true }, showAnswer: { hidden = nil }, openSettings: openSettings)
                }
            }
        }
        .frame(width: meeting ? OverlayView.width : 326)
        .fixedSize(horizontal: false, vertical: true)
        .font(.system(size: 13))
        .foregroundStyle(.white)
        .coordinateSpace(name: "island")
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { islandWidth = $0 }
        .onPreferenceChange(IslandTipKey.self) { targets in
            tipTargets = targets
            updateTooltip()
        }
        .background(IslandMouseArea(hover: hover) { point in
            pointer = point
            updateTooltip()
        })
        .glass(RoundedRectangle(cornerRadius: 20, style: .continuous), approval: [.approval, .question].contains(bodySection))
        .overlay(alignment: isTop ? .bottomLeading : .topLeading) {
            if let tip = tooltip.current {
                TooltipPill(text: coordinator.config.display(tip.text), shortcut: tip.shortcut)
                    .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { tipWidth = $0 }
                    .opacity(tipWidth > 0 ? 1 : 0)
                    .offset(
                        x: clampedTipX(anchor: tip.anchorX, tipWidth: tipWidth, islandWidth: islandWidth),
                        y: isTop ? 32 : -32
                    )
                    .allowsHitTesting(false)
                    .transition(.opacity.combined(with: .scale(scale: 0.96)))
            }
        }
        .environment(\.islandPointer, pointer)
    }

    private func collapse() {
        leaving?.cancel()
        hidden = coordinator.cards.last?.id
        viewing = nil
        typing = false
        hovering = false
        question = ""
    }

    private func haloHover(_ inside: Bool) {
        guard inside else { return hover(false) }
        leaving?.cancel()
        guard !speaking || coordinator.assistantRequest != nil || glance != nil else { return }
        leaving = Task {
            do { try await Task.sleep(for: .milliseconds(420)) } catch { return }
            hovering = true
        }
    }

    private func updateTooltip() {
        guard let pointer, let hit = tipTargets.last(where: { $0.frame.contains(pointer) }) else {
            tooltip.hide()
            return
        }
        tooltip.show(hit.text, shortcut: hit.shortcut, anchorX: hit.frame.midX)
    }

    private func clampedTipX(anchor: CGFloat, tipWidth: CGFloat, islandWidth: CGFloat) -> CGFloat {
        guard tipWidth > 0 else { return 0 }
        if tipWidth >= islandWidth {
            return switch coordinator.config.position.column {
            case .left: 0
            case .center: (islandWidth - tipWidth) / 2
            case .right: islandWidth - tipWidth
            }
        }
        return min(islandWidth - tipWidth, max(0, anchor - tipWidth / 2))
    }

    private var sections: [Section] {
        if bodySection == .reminder { return [.reminder] }
        if let body = bodySection, [.approval, .question].contains(body), !meeting { return [body] }
        let needsHeader = meeting || showsTray || coordinator.assistantRequest != nil || coordinator.config.privateMode
        guard bodySection != nil || showsTray || meeting else { return [] }
        let card: [Section] = (needsHeader ? [.status] : []) + [bodySection].compactMap { $0 }
        guard showsTray else { return card }
        return card + [.tray]
    }

    private var bodySection: Section? {
        if !coordinator.approvals.isEmpty { .approval }
        else if coordinator.pendingQuestion != nil { .question }
        else if choosingPreset && coordinator.meeting != nil { .presets }
        else if coordinator.speechIssue != nil || (coordinator.recordingIssue != nil && !typing) { .issue }
        else if coordinator.upcoming != nil && coordinator.assistantRequest == nil && coordinator.speech == .idle && !coordinator.assistantListening && !typing && question.isEmpty {
            .reminder
        }
        else if shownCard != nil && (meeting || engaged) { .answer }
        else { nil }
    }

    private var showsTray: Bool {
        if bodySection == .answer && !meeting { return true }
        guard !speaking, bodySection == nil || (meeting && bodySection == .answer) else { return false }
        return hovering || typing || !question.isEmpty
    }

    private var shownCard: Card? {
        if let viewing, let card = coordinator.cards.first(where: { $0.id == viewing }) { return card }
        guard let last = coordinator.cards.last, last.id != hidden else { return nil }
        return last
    }

    private var hiddenCard: Bool { coordinator.cards.last.map { $0.id == hidden } ?? false }

    /// Leaving waits a moment, so the tray doesn't flicker when the pointer brushes past the edge.
    private func hover(_ inside: Bool) {
        leaving?.cancel()
        if inside { return hovering = true }
        leaving = Task {
            try? await Task.sleep(for: .milliseconds(350))
            if !Task.isCancelled {
                hovering = false
                tooltip.clear()
            }
        }
    }
}

// MARK: - Status

private struct SpeechStatus: View {
    let coordinator: Coordinator

    var body: some View {
        let label = switch coordinator.speech {
        case .transcribing: "Transcribing…"
        case .listening(.dictation): "Dictating…"
        case .listening(.assistant): "Listening…"
        case .idle:
            coordinator.continuousVoice == .transcribing ? "Transcribing…" : "Listening…"
        }
        Text(label)
            .lineLimit(1)
            .fixedSize()
            .modifier(Shimmer())
            .frame(height: 26)
            .padding(.trailing, 11)
    }
}

private struct StatusRow: View {
    let coordinator: Coordinator
    let card: Card?
    let tray: Bool

    private var speaking: Bool {
        coordinator.speech != .idle || coordinator.continuousVoice == .speaking || coordinator.continuousVoice == .transcribing
    }
    private var meeting: Bool { coordinator.meeting != nil || coordinator.recordingPhase != .idle }

    var body: some View {
        HStack(spacing: 7) {
            if coordinator.config.privateMode {
                Image(systemName: "lock.fill")
                    .font(.system(size: 11))
                    .foregroundStyle(.white.opacity(0.75))
                    .accessibilityLabel("Private Mode")
            }
            if let detail = card?.request.heading {
                Text(detail.detail ?? detail.title)
                    .foregroundStyle(.white.opacity(0.75))
                    .lineLimit(1)
                    .allowsHitTesting(false)
            } else if tray && !meeting && !speaking {
                provider
            }
            Spacer(minLength: 0)
            if !speaking, coordinator.meeting != nil, coordinator.recordingPhase != .finishing {
                Chip(title: "Suggest", help: "Suggest something to say", shortcut: coordinator.config.suggestKey.symbols.joined()) { coordinator.ask(.suggest) }
            } else if !speaking, tray && !meeting && card == nil {
                Button { coordinator.toggleSpeech(.dictation) } label: {
                    Label("Dictate", systemImage: "keyboard")
                        .font(.system(size: 12, weight: .medium))
                        .foregroundStyle(.white.opacity(0.86))
                        .padding(.horizontal, 10)
                        .frame(height: 26)
                        .background(.white.opacity(0.1), in: .capsule)
                }
                .buttonStyle(.pressable)
                .islandTip("Dictate into active app", shortcut: coordinator.config.dictationKey.symbols.joined())
            }
        }
        .font(.system(size: 12.5))
        .foregroundStyle(.white.opacity(0.65))
        .padding(.leading, 15)
        .padding([.vertical, .trailing], 8)
    }

    private var provider: some View {
        let agents = coordinator.config.agents.filter(\.enabled)
        let selected = agents.first { $0.id == coordinator.config.assistant }
        let autoTitle =
            if agents.count > 1, let preferred = coordinator.config.preferredAssistantAgent {
                "Auto (\(preferred.name))"
            } else {
                "Auto"
            }
        return Menu {
            Picker("Assistant Provider", selection: Binding(
                get: { selected?.id },
                set: { id in coordinator.update { $0.assistant = id } }
            )) {
                Text(autoTitle).tag(String?.none)
                ForEach(agents) { Text($0.name).tag(String?.some($0.id)) }
            }
        } label: {
            HStack(spacing: 5) {
                if coordinator.assistantAgent != nil {
                    Circle().fill(coordinator.assistantState.color).frame(width: 6, height: 6)
                }
                Text(selected?.name ?? "Auto").lineLimit(1)
                Image(systemName: "chevron.down").font(.system(size: 9))
            }
            .foregroundStyle(.white.opacity(0.8))
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .frame(maxWidth: 120, alignment: .leading)
        .disabled(agents.isEmpty || coordinator.assistantRequest != nil)
    }
}

private struct Halo: View {
    let coordinator: Coordinator
    let hover: (Bool) -> Void
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var inside = false

    private var listening: Bool {
        coordinator.isListening(.assistant) || coordinator.isListening(.dictation)
    }

    private var activelySpeaking: Bool {
        switch coordinator.speech {
        case .listening: true
        case .transcribing: false
        case .idle: coordinator.continuousVoice == .speaking
        }
    }

    private var transcribing: Bool {
        if case .transcribing = coordinator.speech { return true }
        return coordinator.continuousVoice == .transcribing
    }

    private var actionName: String {
        switch coordinator.speech {
        case .listening(.dictation): "Insert Dictated Text"
        case .listening(.assistant): "Finish Speaking"
        case .transcribing: "Cancel Transcription"
        case .idle:
            coordinator.assistantListening ? "Stop Listening" : coordinator.assistantRequest != nil ? "Stop Request" : "Talk to Hexpert"
        }
    }

    private func tap() {
        switch coordinator.speech {
        case .idle:
            if !coordinator.assistantListening, let request = coordinator.assistantRequest {
                coordinator.stopAssistantRequest(request.id)
            } else {
                coordinator.toggleSpeech(.assistant)
            }
        case .listening(let action): coordinator.finishSpeech(action)
        case .transcribing: coordinator.cancelSpeech()
        }
    }

    var body: some View {
        HaloWave(
            level: activelySpeaking ? 1 : listening ? 0.45 : 0,
            active: activelySpeaking ? 1 : 0,
            shimmer: transcribing ? 1 : 0,
            meter: activelySpeaking ? coordinator.audioMeter : { .silent },
            reduceMotion: reduceMotion
        )
        .frame(width: 38, height: 38)
        .background { Color.clear.glass(Circle()) }
        .background {
            VoiceGlow(
                listening: listening,
                active: activelySpeaking,
                meter: activelySpeaking ? coordinator.audioMeter : { .silent })
        }
        .scaleEffect(inside && !reduceMotion ? 1.04 : 1)
        .animation(.easeOut(duration: 0.14), value: inside)
        .animation(.smooth(duration: reduceMotion ? 0 : 0.22), value: listening)
        .animation(.smooth(duration: reduceMotion ? 0 : 0.22), value: activelySpeaking)
        .animation(.smooth(duration: reduceMotion ? 0 : 0.2), value: transcribing)
        .overlay {
            IslandMouseArea(
                hover: { inside = $0; hover($0) },
                press: .init(tap: tap, hold: {
                    guard coordinator.speech == .idle, !coordinator.assistantListening else { return false }
                    coordinator.startSpeech(.dictation)
                    return true
                }, release: { coordinator.finishSpeech(.dictation) }),
                move: { _ in })
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(actionName)
        .accessibilityAddTraits(.isButton)
        .accessibilityAction { tap() }
        .accessibilityAction(named: "Dictate Text") { coordinator.toggleSpeech(.dictation) }
    }
}

private struct HaloWave: View, Animatable {
    var level: Double
    var active: Double
    var shimmer: Double
    let meter: () -> AudioMeter
    let reduceMotion: Bool

    var animatableData: AnimatablePair<Double, AnimatablePair<Double, Double>> {
        get { .init(level, .init(active, shimmer)) }
        set { level = newValue.first; active = newValue.second.first; shimmer = newValue.second.second }
    }

    var body: some View {
        TimelineView(.animation(minimumInterval: 1.0 / 30, paused: active == 0 && (shimmer == 0 || reduceMotion))) { context in
            let volume = active > 0 ? Double(meter().level) : 0
            let time = context.date.timeIntervalSinceReferenceDate
            Canvas { graphics, size in
                let heights = [4.0, 9, 15, 7.5, 12, 4.5]
                let sweep = time.truncatingRemainder(dividingBy: 0.86) / 0.86 * 1.8 - 0.32
                for (index, height) in heights.enumerated() {
                    let x = size.width / 2 + (Double(index) - 2.5) * 2.55
                    let phase = time * 10 - Double(index)
                    func bar(_ angle: Double) -> Path {
                        let wave = sin(angle) * (0.11 + 0.4 * volume)
                        let h = height + (reduceMotion ? 0 : active * (height * wave + volume * 1.9))
                        let rect = CGRect(x: x - 0.71, y: (size.height - h) / 2, width: 1.42, height: h)
                        return Path(roundedRect: rect, cornerRadius: 0.71)
                    }
                    let light = reduceMotion ? 0 : shimmer * max(0, 1 - abs(sweep - Double(index) / 5) / 0.38)
                    let gray = 0.6 + light * 0.4
                    let color = Color(
                        red: gray + (1 - gray) * level,
                        green: gray + (0.39 - gray) * level,
                        blue: gray + (0.35 - gray) * level)
                    if active > 0 && !reduceMotion {
                        graphics.fill(bar(phase - 1.35), with: .color(recording.opacity(0.35 * active)))
                    }
                    graphics.fill(bar(phase), with: .color(color))
                }
            }
        }
    }
}

private struct IslandAction: View {
    let title: String
    var primary = false
    var records = false
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(spacing: 6) {
                if records { Circle().fill(.red).frame(width: 8, height: 8) }
                Text(title)
            }
            .fontWeight(primary ? .semibold : .regular)
            .foregroundStyle(primary ? .black : .white)
            .padding(.horizontal, 12)
            .frame(height: 28)
            .background(.white.opacity(primary ? 0.94 : 0.1), in: .capsule)
            .contentShape(.capsule)
        }
        .buttonStyle(.pressable)
    }
}

private struct ReminderBody: View {
    let coordinator: Coordinator
    let call: UpcomingMeeting

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 7) {
                Group {
                    Image(systemName: "video.fill")
                    Text(call.start, style: .time).monospacedDigit()
                    Text("·")
                    Text(call.provider)
                }
                .allowsHitTesting(false)
                Spacer(minLength: 0)
            }
            .font(.system(size: 12.5, weight: .medium))
            .foregroundStyle(.white.opacity(0.65))
            Text(coordinator.config.display(call.title))
                .font(.system(size: 15, weight: .semibold))
                .lineLimit(2)
                .padding(.top, 2).padding(.trailing, 8)
                .allowsHitTesting(false)
            HStack(spacing: 8) {
                Spacer(minLength: 0)
                IslandAction(title: "Join") { coordinator.join(call, record: false) }
                    .islandTip("Open the meeting link")
                IslandAction(title: "Record & Join", primary: true, records: true) { coordinator.join(call, record: true) }
                    .islandTip("Open the meeting link and start recording")
            }
            .padding(.top, 12)
        }
        .padding(.leading, 16).padding([.top, .trailing, .bottom], 8)
    }
}

// MARK: - Answer

/// One provider's answer at a time, with the providers to switch between and the earlier requests.
private struct AnswerBody: View {
    let coordinator: Coordinator
    let card: Card
    let page: (UUID) -> Void
    @State private var chosen: String?

    var body: some View {
        let agents = coordinator.config.agents
        let ids = agents.map(\.id) + card.answers.keys.filter { id in !agents.contains { $0.id == id } }.sorted()
        let failed = ids.filter { if case .failed = card.answers[$0] { !card.arrived.contains($0) } else { false } }
        let shown = (card.arrived + failed).filter { card.answers[$0] != .abstained }
        let current = chosen.flatMap { shown.contains($0) ? $0 : nil } ?? shown.first
        let waiting = agents.filter { card.answers[$0.id] == .waiting }
        let request = coordinator.assistantRequest.flatMap { $0.id == card.id ? $0 : nil }

        VStack(alignment: .leading, spacing: 0) {
            if let current, request == nil || !coordinator.config.privateMode {
                ScrollView {
                    AnswerText(answer: card.answers[current] ?? .waiting, privateMode: coordinator.config.privateMode)
                        .id(card.id)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(.horizontal, 16)
                        .padding(.top, 4)
                        .padding(.bottom, 12)
                }
                .scrollIndicators(.never)
                .frame(maxHeight: 360)
                .fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 4) {
                if request == nil, current == nil, waiting.isEmpty {
                    Text(card.answers.values.contains(where: \.isStopped) ? "Stopped before answering" : "Nothing to suggest")
                        .font(.system(size: 12.5))
                        .foregroundStyle(.white.opacity(0.6))
                        .padding(.leading, 8)
                        .frame(height: 26)
                } else if request == nil {
                    ForEach(shown, id: \.self) { id in
                        ProviderChip(
                            agent: agents.first { $0.id == id }, id: id, latency: card.latency[id], stopped: card.answers[id]?.isStopped == true,
                            channels: card.channels[id] ?? [], selected: id == current
                        ) { chosen = id }
                    }
                }
                Spacer(minLength: 0)
                pager
            }
            .padding([.horizontal, .bottom], 8)
        }
        .onChange(of: card.id) { chosen = nil }
    }

    @ViewBuilder private var pager: some View {
        let cards = coordinator.cards
        if cards.count > 1, let index = cards.firstIndex(where: { $0.id == card.id }) {
            HStack(spacing: 0) {
                IconButton(symbol: "chevron.left", size: 22, label: "Earlier Question") { page(cards[index - 1].id) }
                    .disabled(index == 0)
                Text("\(index + 1) of \(cards.count)").monospacedDigit()
                IconButton(symbol: "chevron.right", size: 22, label: "Later Question") { page(cards[index + 1].id) }
                    .disabled(index == cards.count - 1)
            }
            .font(.system(size: 11.5))
            .foregroundStyle(.white.opacity(0.4))
        }
    }
}

extension Answer {
    fileprivate var isStopped: Bool { if case .stopped = self { true } else { false } }

    fileprivate var isFinished: Bool {
        switch self {
        case .done, .failed, .stopped: true
        case .waiting, .streaming, .abstained: false
        }
    }
}

private struct ResultLine: View {
    let agent: String
    let answer: Answer
    let config: OverlayConfig

    var body: some View {
        HStack(spacing: 6) {
            if case .failed = answer {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.system(size: 11))
                    .foregroundStyle(warningTint)
            } else if answer.isStopped {
                Image(systemName: "stop.fill")
                    .font(.system(size: 10))
                    .foregroundStyle(.white.opacity(0.6))
            } else {
                ProviderIcon(id: agent, size: 14)
            }
            Text(text)
                .lineLimit(1)
                .truncationMode(.tail)
                .foregroundStyle(.white.opacity(0.86))
        }
        .accessibilityElement(children: .combine)
    }

    private var text: String {
        switch answer {
        case .failed(let message): config.display(message)
        case .stopped: "Stopped"
        case .done where config.privateMode && agent != "local": "Answer ready"
        case .done(let reply): config.display(Self.firstLine(of: reply))
        case .waiting, .streaming, .abstained: ""
        }
    }

    private static func firstLine(of reply: String) -> String {
        let line = Suggestion(reply).say.split(whereSeparator: \.isNewline)
            .lazy.map { $0.trimmingCharacters(in: .whitespaces) }
            .first { !$0.isEmpty } ?? ""
        return (try? AttributedString(markdown: line)).map { String($0.characters) } ?? line
    }
}

private struct AnswerText: View {
    let answer: Answer
    let privateMode: Bool

    var body: some View {
        switch answer {
        case .streaming where privateMode:
            EmptyView()
        case .stopped where privateMode:
            Text("Stopped").foregroundStyle(.secondary)
        case .done(let text) where privateMode:
            MaskedText(text: text)
                .font(.system(size: 14.5))
                .foregroundStyle(.white.opacity(0.94))
        case .streaming(let text), .done(let text), .stopped(let text):
            let suggestion = Suggestion(text)
            VStack(alignment: .leading, spacing: 6) {
                MarkdownText(markdown: suggestion.say)
                    .font(.system(size: 14.5))
                    .foregroundStyle(.white.opacity(0.94))
                if let note = suggestion.note {
                    Label(note, systemImage: "lightbulb")
                        .font(.system(size: 12.5))
                        .foregroundStyle(.white.opacity(0.5))
                }
            }
        case .failed(let message):
            Label {
                Text(privateMode ? PrivateText(message).masked : message).foregroundStyle(.white.opacity(0.78)).lineLimit(4)
            } icon: {
                Image(systemName: "exclamationmark.circle").foregroundStyle(warningTint)
            }
            .font(.system(size: 12.5))
        case .waiting, .abstained:
            EmptyView()
        }
    }
}

private struct Shimmer: ViewModifier {
    var base: Color = .white.opacity(0.62)
    var highlight: Color = .white
    var duration = 1.6
    var spread = 0.18
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var start = Date.now

    func body(content: Content) -> some View {
        if reduceMotion {
            content.foregroundStyle(base)
        } else {
            TimelineView(.animation(minimumInterval: 1.0 / 30)) { context in
                let t = context.date.timeIntervalSince(start).truncatingRemainder(dividingBy: duration) / duration
                let center = t * (1 + 2 * spread) - spread
                content.foregroundStyle(
                    LinearGradient(
                        colors: [base, highlight, base],
                        startPoint: UnitPoint(x: center - spread, y: 0.5),
                        endPoint: UnitPoint(x: center + spread, y: 0.5)
                    )
                )
            }
        }
    }
}

private struct LiveStatusBadge: View {
    struct Status: Equatable {
        let phase: String
        let channel: ToolChannel?

        static func working(_ request: AssistantConversation.Request, responding: Bool, config: OverlayConfig) -> Status {
            guard request.started else { return Status(phase: "Connecting…", channel: nil) }
            let fallback = responding ? "Responding…" : "Thinking…"
            return Status(phase: request.activity.map(config.display) ?? fallback, channel: request.activeChannel)
        }
    }

    let agent: String
    let target: Status
    let config: OverlayConfig
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    @State private var shown = Status(phase: "Connecting…", channel: nil)
    @State private var pendingUpdate: Task<Void, Never>?
    @State private var lastSwitch = ContinuousClock.now

    private var isMacIntegration: Bool { shown.channel?.isMacIntegration == true }

    private var label: some View {
        HStack(spacing: 6) {
            ProviderIcon(id: agent, size: 14)
            if let channel = shown.channel {
                if case .macIntegration(let integration) = channel {
                    MacAppIcon(integration: integration, size: 14)
                } else {
                    Image(systemName: channel.symbol)
                        .font(.system(size: 10.5, weight: .medium))
                        .foregroundStyle(.white.opacity(0.68))
                }
            }
            Text(shown.phase)
                .lineLimit(1)
                .truncationMode(.tail)
                .modifier(Shimmer(
                    base: isMacIntegration ? Color(red: 0.62, green: 0.84, blue: 1.0).opacity(0.70) : .white.opacity(0.56),
                    highlight: isMacIntegration ? .white.opacity(0.98) : .white.opacity(0.96)
                ))
        }
    }

    var body: some View {
        let agentName = config.agents.first { $0.id == agent }?.name
            ?? (agent == "local" ? "Local" : agent)
        label
            .accessibilityElement(children: .ignore)
            .accessibilityLabel("\(agentName) · \(shown.phase)")
            .animation(reduceMotion ? nil : .easeInOut(duration: 0.22), value: shown)
            .onAppear {
                shown = target
                lastSwitch = .now
            }
            .onChange(of: target) { _, next in
                scheduleTransition(to: next)
            }
            .onDisappear { pendingUpdate?.cancel() }
    }

    private func scheduleTransition(to next: Status) {
        pendingUpdate?.cancel()
        if next == shown { return }
        // Hold a tool label briefly across short gaps between tool calls so status never blinks back to Thinking/Responding.
        let droppingToFallback = next.channel == nil && shown.channel != nil
        let elapsed = ContinuousClock.now - lastSwitch
        let delay: Duration =
            if droppingToFallback { .milliseconds(380) }
            else if elapsed < .milliseconds(260) { .milliseconds(200) }
            else { .zero }
        if delay == .zero {
            shown = next
            lastSwitch = .now
            return
        }
        pendingUpdate = Task {
            try? await Task.sleep(for: delay)
            guard !Task.isCancelled else { return }
            shown = next
            lastSwitch = .now
        }
    }
}

private struct MacAppIcon: View {
    let integration: MacIntegration
    var size: CGFloat = 14

    private static var cache: [MacIntegration: NSImage] = [:]

    private static func image(for integration: MacIntegration) -> NSImage? {
        if let cached = cache[integration] { return cached }
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: integration.bundleIdentifier) else {
            return nil
        }
        let icon = NSWorkspace.shared.icon(forFile: url.path)
        cache[integration] = icon
        return icon
    }

    var body: some View {
        if let icon = Self.image(for: integration) {
            Image(nsImage: icon)
                .resizable()
                .interpolation(.high)
                .frame(width: size, height: size)
        } else {
            Image(systemName: ToolChannel.macIntegration(integration).symbol)
                .font(.system(size: size * 0.72, weight: .semibold))
                .foregroundStyle(Color(red: 0.45, green: 0.78, blue: 1.0))
        }
    }
}

private struct ProviderChip: View {
    let agent: AgentSpec?
    let id: String
    let latency: Duration?
    let stopped: Bool
    let channels: [ToolChannel]
    let selected: Bool
    let choose: () -> Void

    private var tooltip: String {
        let name = agent?.name ?? (id == "local" ? "Local" : id)
        let macApps = channels.compactMap { ch -> String? in
            if case .macIntegration(let app) = ch { return app.name }
            return nil
        }
        if !macApps.isEmpty { return "\(name) · \(macApps.joined(separator: ", "))" }
        if channels.contains(.computerUse) { return "\(name) · Computer Use" }
        return name
    }

    var body: some View {
        Button(action: choose) {
            HStack(spacing: 5) {
                ProviderIcon(id: id, size: 14)
                if stopped {
                    Text("Stopped").foregroundStyle(.white.opacity(0.45))
                } else if let latency {
                    Text(latency.responseTime)
                        .monospacedDigit()
                        .foregroundStyle(.white.opacity(selected ? 0.72 : 0.45))
                }
            }
            .font(.system(size: 12, weight: selected ? .medium : .regular))
            .padding(.horizontal, 8)
            .frame(height: 26)
            .background(.white.opacity(selected ? 0.12 : 0), in: .capsule)
        }
        .buttonStyle(.pressable)
        .accessibilityLabel(tooltip)
        .accessibilityAddTraits(selected ? .isSelected : [])
        .islandTip(tooltip)
    }
}

// MARK: - Approval

/// An action waiting for the user's yes, in place of the answer until it's decided.
private struct ApprovalBody: View {
    let coordinator: Coordinator
    let approval: Approval
    let standalone: Bool
    @State private var reviewing = false

    private var concealed: Bool { coordinator.config.privateMode && !reviewing }

    private var summary: String {
        if !concealed { return approval.request.summary }
        if let id = approval.assistantRequest,
           let card = coordinator.cards.last(where: { $0.id == id }),
           case .task(let text) = card.request { return text }
        return "Approval required"
    }

    var body: some View {
        VStack(spacing: 8) {
            HStack(alignment: .top, spacing: 8) {
                if standalone && coordinator.config.privateMode {
                    Image(systemName: "lock.fill")
                        .font(.system(size: 11))
                        .foregroundStyle(.white.opacity(0.65))
                        .frame(height: 26)
                        .accessibilityLabel("Private Mode")
                }
                Text(summary)
                    .font(.system(size: 13.5, weight: .medium))
                    .foregroundStyle(.white.opacity(0.94))
                    .lineLimit(concealed ? 2 : nil)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.vertical, 5)
                    .frame(maxWidth: .infinity, minHeight: 26, alignment: .leading)
            }
            .padding(.leading, 8)
            HStack(spacing: 8) {
                if coordinator.config.privateMode {
                    Button { reviewing.toggle() } label: {
                        Label(reviewing ? "Hide" : "Review", systemImage: reviewing ? "eye.slash" : "eye")
                            .font(.system(size: 12.5, weight: .medium))
                            .foregroundStyle(.white.opacity(0.8))
                            .padding(.horizontal, 8)
                            .frame(height: 28)
                    }
                    .buttonStyle(.pressable)
                    .accessibilityLabel(reviewing ? "Hide Details" : "Review Details")
                }
                Spacer(minLength: 0)
                IslandAction(title: approval.assistantRequest == nil ? "Cancel" : "Decline") { coordinator.answer(approval.id, approved: false) }
                IslandAction(title: approval.request.verb, primary: true) { coordinator.answer(approval.id, approved: true) }
                    .disabled(concealed)
                    .opacity(concealed ? 0.68 : 1)
            }
        }
        .padding([.horizontal, .bottom], 8)
        .padding(.top, standalone ? 8 : 0)
        .onChange(of: coordinator.config.privateMode) { reviewing = false }
        .task(id: reviewing) {
            guard reviewing else { return }
            do { try await Task.sleep(for: .seconds(10)) } catch { return }
            reviewing = false
        }
    }
}

private struct QuestionBody: View {
    let coordinator: Coordinator
    let question: UserQuestion

    var body: some View {
        VStack(alignment: .trailing, spacing: 8) {
            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "questionmark.bubble.fill")
                    .foregroundStyle(.white.opacity(0.7))
                    .frame(height: 26)
                Text(question.question)
                    .font(.system(size: 13.5, weight: .medium))
                    .foregroundStyle(.white.opacity(0.94))
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.vertical, 5)
                    .frame(maxWidth: .infinity, minHeight: 26, alignment: .leading)
            }
            .padding(.horizontal, 8)
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 8) { choices }
                VStack(alignment: .trailing, spacing: 6) { choices }
            }
        }
        .padding(8)
    }

    @ViewBuilder private var choices: some View {
        IslandAction(title: "Skip", action: coordinator.dismissQuestion)
        ForEach(question.choices, id: \.self) { choice in
            IslandAction(title: choice) { coordinator.answerQuestion(choice) }
        }
    }
}

// MARK: - Presets

private struct PresetList: View {
    let coordinator: Coordinator
    let openSettings: () -> Void
    let done: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            row(nil)
            ForEach(InstructionPreset.all) { row($0) }
            Button {
                done()
                coordinator.settingsPage = .presets
                openSettings()
            } label: {
                Text("Edit Meeting Presets…")
                    .foregroundStyle(.white.opacity(0.5))
                    .padding(.leading, 34)
                    .frame(maxWidth: .infinity, minHeight: 30, alignment: .leading)
            }
            .buttonStyle(.pressable)
        }
        .padding(8)
        .overlay(alignment: .top) { Rectangle().fill(.white.opacity(0.07)).frame(height: 1) }
    }

    private func row(_ preset: InstructionPreset?) -> some View {
        let id = preset?.id
        let selected = coordinator.config.preset == id
        return Button {
            coordinator.update { $0.preset = id }
            done()
        } label: {
            HStack(spacing: 8) {
                PresetIcon(preset: preset, size: 18)
                Text(preset?.name ?? "No Preset").fontWeight(selected ? .semibold : .regular)
                Spacer()
                if selected {
                    Image(systemName: "checkmark").font(.system(size: 11, weight: .semibold))
                }
            }
            .foregroundStyle(.white.opacity(selected ? 1 : 0.82))
            .padding(.horizontal, 8)
            .frame(maxWidth: .infinity, minHeight: 30, alignment: .leading)
            .background(.white.opacity(selected ? 0.1 : 0), in: .rect(cornerRadius: 8))
        }
        .buttonStyle(.pressable)
        .accessibilityAddTraits(selected ? .isSelected : [])
        .help(preset?.summary ?? "Only your own instructions")
    }
}

// MARK: - Tray

/// What the pointer reveals: Follow-ups, Recap and the preset during a call, the ask field, the providers' state
/// and Settings.
private struct Tray: View {
    let coordinator: Coordinator
    @Binding var question: String
    var typing: FocusState<Bool>.Binding
    let canShowAnswer: Bool
    let followUp: Bool
    let choosePreset: () -> Void
    let showAnswer: () -> Void
    let openSettings: () -> Void

    var body: some View {
        let inMeeting = coordinator.meeting != nil
        let canSend = !question.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        VStack(spacing: 8) {
            if inMeeting {
                HStack(spacing: 4) {
                    Chip(title: "Follow-ups", help: "Suggest follow-up questions") { coordinator.ask(.followUps) }
                    Chip(title: "Recap", help: "Recap the call so far") { coordinator.ask(.recap) }
                    Spacer(minLength: 0)
                    let preset = InstructionPreset.named(coordinator.config.preset)
                    Button(action: choosePreset) {
                        HStack(spacing: 5) {
                            PresetIcon(preset: preset, size: 16)
                            Text(preset?.name ?? "No Preset").lineLimit(1)
                            Image(systemName: "chevron.down").font(.system(size: 9, weight: .semibold)).foregroundStyle(.white.opacity(0.55))
                        }
                        .font(.system(size: 12.5))
                        .foregroundStyle(.white.opacity(0.72))
                        .padding(.horizontal, 8)
                        .frame(height: 26)
                    }
                    .buttonStyle(.pressable)
                    .accessibilityLabel("Meeting Presets")
                    .accessibilityValue(preset?.name ?? "No Preset")
                    .islandTip("Choose meeting preset")
                }
            }
            HStack(spacing: 4) {
                HStack(spacing: 6) {
                    TextField(inMeeting ? "Ask about the call" : followUp ? "Ask a follow-up" : "Ask Hexpert", text: $question)
                        .textFieldStyle(.plain)
                        .focused(typing)
                        .onSubmit(send)
                    Button(action: send) {
                        Image(systemName: "arrow.up.circle.fill")
                            .resizable()
                            .scaledToFit()
                            .frame(width: 26, height: 26)
                            .foregroundStyle(.white.opacity(canSend ? 0.94 : 0.23))
                    }
                    .buttonStyle(.pressable)
                    .disabled(!canSend)
                    .accessibilityLabel("Send")
                }
                .font(.system(size: 13))
                .padding(.leading, 12)
                .padding([.vertical, .trailing], 4)
                .background(.white.opacity(0.07), in: .capsule)
                if inMeeting { providers }
                if canShowAnswer { IconButton(symbol: "text.bubble", size: 26, label: "Show Answer", action: showAnswer) }
                if inMeeting || !followUp {
                    IconButton(symbol: "gearshape", size: 26, label: "Settings", action: openSettings)
                }
            }
        }
        .padding(8)
        .overlay(alignment: .top) {
            if inMeeting { Rectangle().fill(.white.opacity(0.07)).frame(height: 1) }
        }
    }

    private var providers: some View {
        HStack(spacing: 3) {
            ForEach(coordinator.config.agents.filter(\.enabled)) { agent in
                let state = coordinator.agentStates[agent.id] ?? .off
                ProviderIcon(id: agent.id, size: 16)
                    .overlay(alignment: .bottomTrailing) {
                        Circle().fill(state.color).frame(width: 5, height: 5)
                            .overlay { Circle().stroke(Color(red: 0.055, green: 0.055, blue: 0.063), lineWidth: 1.2) }
                            .offset(x: 1, y: 1)
                    }
                    .frame(width: 20, height: 22)
                    .contentShape(.rect)
                    .islandTip(state.help(agent.name))
            }
        }
        .padding(.horizontal, 4)
    }

    private func send() {
        let text = question.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !text.isEmpty else { return }
        if coordinator.meeting != nil { coordinator.ask(.custom(text)) } else { coordinator.askAssistant(text) }
        question = ""
        typing.wrappedValue = false
    }
}

// MARK: - Shared

private struct Glass<S: InsettableShape>: ViewModifier {
    let shape: S
    let approval: Bool

    func body(content: Content) -> some View {
        content
            .background {
                shape.fill(.ultraThinMaterial)
                shape.fill(Color(red: 0.055, green: 0.055, blue: 0.063).opacity(0.86))
            }
            .overlay {
                if approval {
                    shape.strokeBorder(
                        LinearGradient(colors: [gold.opacity(0.9), gold.opacity(0.55)], startPoint: .top, endPoint: .bottom),
                        lineWidth: 1
                    )
                } else {
                    shape.strokeBorder(.white.opacity(0.08))
                }
            }
            .clipShape(shape)
            .background { BreathingGlow(shape: shape, color: gold, radius: 14, active: approval) }
            .shadow(color: .black.opacity(0.4), radius: 18, y: 12)
    }
}

private struct VoiceGlow: View {
    let listening: Bool
    let active: Bool
    let meter: () -> AudioMeter
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        TimelineView(.animation(minimumInterval: 1.0 / 30, paused: !active || reduceMotion)) { _ in
            let voice = active && !reduceMotion ? Double(meter().level) : 0
            let baseOpacity = active ? 0.32 + voice * 0.5 : listening ? 0.16 : 0
            Circle().fill(recording)
                .blur(radius: 7 + voice * 6)
                .scaleEffect(1 + voice * 0.18)
                .opacity(baseOpacity)
        }
        .animation(.easeOut(duration: 0.3), value: listening)
        .animation(.easeOut(duration: 0.3), value: active)
    }
}

private struct BreathingGlow<S: Shape>: View {
    let shape: S
    let color: Color
    let radius: CGFloat
    let active: Bool
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        ZStack {
            if active {
                shape.fill(color).blur(radius: radius)
                    .phaseAnimator(reduceMotion ? [0.5] : [0.3, 0.62]) { glow, level in glow.opacity(level) } animation: { _ in
                        .easeInOut(duration: 1.6)
                    }
                    .transition(.opacity)
            }
        }
        .animation(.easeOut(duration: 0.3), value: active)
    }
}

extension View {
    fileprivate func glass(_ shape: some Shape & InsettableShape, approval: Bool = false) -> some View {
        modifier(Glass(shape: shape, approval: approval))
    }
}

extension AgentState {
    var color: Color {
        switch self {
        case .off: Color(white: 0.5)
        case .starting: .orange
        case .ready: Color(red: 0.19, green: 0.82, blue: 0.35)
        case .failed: .red
        }
    }

    func help(_ name: String) -> String {
        switch self {
        case .off: "\(name) is off"
        case .starting: "\(name) is starting"
        case .ready: "\(name) is ready"
        case .failed(let message): "\(name) failed: \(message)"
        }
    }
}

extension Request {
    var heading: (title: String, detail: String?) {
        switch self {
        case .question(let text): ("They asked", text)
        case .suggest: ("What should I say?", nil)
        case .followUps: ("Follow-up questions", nil)
        case .recap: ("Recap", nil)
        case .custom(let text): ("You asked", text)
        case .task(let text): ("You asked", text)
        }
    }
}

private struct IconButton: View {
    let symbol: String
    var size: CGFloat = 28
    let label: String
    var shortcut: String? = nil
    var filled = false
    let action: () -> Void
    @Environment(\.isEnabled) private var isEnabled
    @Environment(\.islandPointer) private var pointer
    @State private var frame = CGRect.zero

    var body: some View {
        let hovering = pointer.map { frame.contains($0) } ?? false
        let highlighted = hovering && isEnabled
        let fullLabel = shortcut.map { "\(label) (\($0))" } ?? label
        Button(action: action) {
            Image(systemName: symbol)
                .frame(width: size, height: size)
                .foregroundStyle(.white.opacity(isEnabled ? (highlighted || filled ? 0.92 : 0.62) : 0.2))
                .background(.white.opacity(filled ? (highlighted ? 0.16 : 0.1) : highlighted ? 0.1 : 0), in: .circle)
        }
        .buttonStyle(.pressable)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .named("island")) } action: { frame = $0 }
        .accessibilityLabel(fullLabel)
        .islandTip(label, shortcut: shortcut)
    }
}

private struct Chip: View {
    let title: String
    var help: String? = nil
    var shortcut: String? = nil
    let action: () -> Void
    @Environment(\.islandPointer) private var pointer
    @State private var frame = CGRect.zero

    var body: some View {
        let hovering = pointer.map { frame.contains($0) } ?? false
        Button(action: action) {
            Text(title)
                .font(.system(size: 12.5))
                .foregroundStyle(.white.opacity(0.82))
                .padding(.horizontal, 10)
                .frame(height: 26)
                .background(.white.opacity(hovering ? 0.14 : 0.07), in: .capsule)
        }
        .buttonStyle(.pressable)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .named("island")) } action: { frame = $0 }
        .islandTip(help ?? title, shortcut: shortcut)
    }
}

private struct IslandPointerKey: EnvironmentKey {
    static let defaultValue: CGPoint? = nil
}

extension EnvironmentValues {
    fileprivate var islandPointer: CGPoint? {
        get { self[IslandPointerKey.self] }
        set { self[IslandPointerKey.self] = newValue }
    }
}

private struct IslandTipTarget: Equatable {
    let text: String
    let shortcut: String?
    let frame: CGRect
}

private struct IslandTipKey: PreferenceKey {
    static let defaultValue: [IslandTipTarget] = []
    static func reduce(value: inout [IslandTipTarget], nextValue: () -> [IslandTipTarget]) {
        value.append(contentsOf: nextValue())
    }
}

@Observable
private final class IslandTooltip {
    struct Item: Equatable {
        let text: String
        let shortcut: String?
        let anchorX: CGFloat
    }

    private(set) var current: Item?
    private var pendingText: String?
    private var showTask: Task<Void, Never>?
    private var hideTask: Task<Void, Never>?

    func show(_ text: String, shortcut: String?, anchorX: CGFloat) {
        hideTask?.cancel()
        let item = Item(text: text, shortcut: shortcut, anchorX: anchorX)
        if current != nil {
            showTask?.cancel()
            pendingText = nil
            if current != item {
                withAnimation(.easeOut(duration: 0.12)) { current = item }
            }
            return
        }
        if pendingText == text { return }
        showTask?.cancel()
        pendingText = text
        showTask = Task {
            try? await Task.sleep(for: .milliseconds(150))
            guard !Task.isCancelled else { return }
            pendingText = nil
            withAnimation(.easeOut(duration: 0.14)) { current = item }
        }
    }

    func hide() {
        showTask?.cancel()
        pendingText = nil
        guard current != nil else { return }
        hideTask?.cancel()
        hideTask = Task {
            try? await Task.sleep(for: .milliseconds(45))
            guard !Task.isCancelled else { return }
            withAnimation(.easeOut(duration: 0.12)) { current = nil }
        }
    }

    func clear() {
        showTask?.cancel()
        hideTask?.cancel()
        pendingText = nil
        current = nil
    }
}

private struct TooltipPill: View {
    let text: String
    let shortcut: String?

    var body: some View {
        HStack(spacing: 6) {
            Text(text)
                .font(.system(size: 11.5, weight: .medium))
                .foregroundStyle(.white.opacity(0.92))
            if let shortcut, !shortcut.isEmpty {
                Text(shortcut)
                    .font(.system(size: 10.5, weight: .medium))
                    .foregroundStyle(.white.opacity(0.55))
            }
        }
        .fixedSize()
        .padding(.horizontal, 10)
        .frame(height: 24)
        .background {
            Capsule().fill(.ultraThinMaterial)
            Capsule().fill(Color(red: 0.055, green: 0.055, blue: 0.063).opacity(0.92))
        }
        .overlay { Capsule().strokeBorder(.white.opacity(0.12)) }
        .shadow(color: .black.opacity(0.35), radius: 8, y: 4)
    }
}

extension View {
    fileprivate func islandTip(_ text: String, shortcut: String? = nil) -> some View {
        background {
            GeometryReader { proxy in
                Color.clear.preference(
                    key: IslandTipKey.self,
                    value: [IslandTipTarget(text: text, shortcut: shortcut, frame: proxy.frame(in: .named("island")))]
                )
            }
        }
        .help(shortcut.map { "\(text) (\($0))" } ?? text)
    }
}

private struct PressableStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .contentShape(.rect)
            .scaleEffect(configuration.isPressed ? 0.97 : 1)
            .animation(.easeOut(duration: 0.1), value: configuration.isPressed)
    }
}

extension ButtonStyle where Self == PressableStyle {
    fileprivate static var pressable: PressableStyle { PressableStyle() }
}

/// A reply's Markdown with every block at the same size: paragraphs, headings, lists and code.
struct MarkdownText: View {
    let markdown: String

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ForEach(Array(MarkdownBlock.parse(markdown).enumerated()), id: \.offset) { _, block in
                switch block {
                case .paragraph(let text): inline(text)
                case .heading(let text): inline(text).fontWeight(.semibold)
                case .bullet(let text): item("•", text)
                case .numbered(let number, let text): item("\(number).", text)
                case .code(let text):
                    Text(text)
                        .font(.system(size: 13, design: .monospaced))
                        .padding(8)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .background(.foreground.opacity(0.06), in: .rect(cornerRadius: 6))
                }
            }
        }
        .lineSpacing(2)
        .textSelection(.enabled)
        .fixedSize(horizontal: false, vertical: true)
    }

    private func inline(_ text: String) -> Text {
        let options = AttributedString.MarkdownParsingOptions(interpretedSyntax: .inlineOnlyPreservingWhitespace)
        return Text((try? AttributedString(markdown: text, options: options)) ?? AttributedString(text))
    }

    private func item(_ marker: String, _ text: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(marker).foregroundStyle(.secondary).frame(minWidth: 12, alignment: .trailing)
            inline(text)
        }
    }
}
