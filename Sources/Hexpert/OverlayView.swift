import HexpertCore
import SwiftUI

/// The island: one glass shape that sits small in its corner and grows with what Hexpert has to show.
/// The window keeps one size the whole time, because resizing it while SwiftUI animates makes the island
/// jump. Clicks pass through its transparent area.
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
private let approvalTint = Color(red: 1, green: 0.62, blue: 0.04)

private struct Island: View {
    enum Section: Hashable { case status, presets, approval, reminder, issue, answer, tray }

    let coordinator: Coordinator
    let openSettings: () -> Void
    @State private var hovering = false
    @State private var leaving: Task<Void, Never>?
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

    var body: some View {
        let compact = bodySection == nil && !showsTray
        let isTop = coordinator.config.position.isTop
        VStack(spacing: 0) {
            ForEach(sections, id: \.self) { section in
                switch section {
                case .status:
                    StatusRow(
                        coordinator: coordinator, card: bodySection == .answer ? shownCard : nil,
                        wide: !compact, expanded: showsTray)
                case .presets:
                    PresetList(coordinator: coordinator, openSettings: openSettings) { choosingPreset = false }
                case .approval:
                    if let approval = coordinator.approvals.first {
                        ApprovalBody(coordinator: coordinator, approval: approval)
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
                            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(approvalTint).padding(.top, 5)
                        }
                        Text(coordinator.speechIssue?.message ?? coordinator.recordingIssue ?? "")
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .lineLimit(5)
                            .padding(.top, 4)
                        if let text = coordinator.speechIssue?.text {
                            Chip(title: "Copy Text", help: "Copy transcript to clipboard") {
                                NSPasteboard.general.clearContents()
                                if NSPasteboard.general.setString(text, forType: .string) { coordinator.speechIssue = nil }
                            }
                        }
                        IconButton(symbol: "xmark", size: 26, label: "Dismiss") {
                            if coordinator.speechIssue != nil { coordinator.speechIssue = nil } else { coordinator.clearRecordingIssue() }
                        }
                    }
                    .padding(.leading, 16).padding(.trailing, 8).padding(.bottom, 12)
                case .answer:
                    if let card = shownCard {
                        AnswerBody(coordinator: coordinator, card: card, page: { viewing = $0 }) {
                            hidden = coordinator.cards.last?.id
                            viewing = nil
                        }
                    }
                case .tray:
                    Tray(
                        coordinator: coordinator, question: $question, typing: $typing, canShowAnswer: hiddenCard,
                        choosePreset: { choosingPreset = true }, showAnswer: { hidden = nil }, openSettings: openSettings)
                }
            }
        }
        .frame(width: compact ? nil : OverlayView.width)
        .fixedSize(horizontal: compact, vertical: true)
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
        .glass(RoundedRectangle(cornerRadius: 20, style: .continuous), outline: coordinator.approvals.isEmpty ? nil : approvalTint)
        .overlay(alignment: isTop ? .bottomLeading : .topLeading) {
            if let tip = tooltip.current {
                TooltipPill(text: tip.text, shortcut: tip.shortcut)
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
        .animation(.smooth(duration: 0.24), value: sections)
        .onChange(of: coordinator.cards.last?.id) {
            choosingPreset = false
            viewing = nil
        }
        .onChange(of: sections) { tooltip.clear() }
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
        let card = [Section.status] + [bodySection].compactMap { $0 }
        guard showsTray else { return card }
        return coordinator.config.position.isTop ? card + [.tray] : [.tray] + card
    }

    private var bodySection: Section? {
        if !coordinator.approvals.isEmpty { .approval }
        else if choosingPreset && coordinator.meeting != nil { .presets }
        else if coordinator.speechIssue != nil || (coordinator.recordingIssue != nil && !typing) { .issue }
        else if coordinator.upcoming != nil && coordinator.assistantRequest == nil && coordinator.speech == .idle && !coordinator.assistantListening && !typing && question.isEmpty {
            .reminder
        }
        else if shownCard != nil { .answer }
        else { nil }
    }

    private var showsTray: Bool {
        let dictating = coordinator.speech == .listening(.dictation) || coordinator.speech == .transcribing(.dictation)
        guard !dictating else { return false }
        return (hovering || typing || !question.isEmpty) && bodySection != .presets && bodySection != .approval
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

private struct StopButton: View {
    let label: String
    var shortcut: String? = nil
    var size: CGFloat = 26
    let action: () -> Void
    @Environment(\.islandPointer) private var pointer
    @State private var frame = CGRect.zero

    var body: some View {
        let hovering = pointer.map { frame.contains($0) } ?? false
        let crimson = Color(red: 1, green: 0.27, blue: 0.23)
        Button(action: action) {
            Image(systemName: "stop.fill")
                .font(.system(size: size * 0.38, weight: .bold))
                .foregroundStyle(Color(red: 1, green: hovering ? 0.41 : 0.32, blue: hovering ? 0.38 : 0.28))
                .frame(width: size, height: size)
                .background(crimson.opacity(hovering ? 0.28 : 0.17), in: .circle)
                .overlay {
                    Circle().strokeBorder(crimson.opacity(hovering ? 0.42 : 0.28), lineWidth: 1)
                }
                .contentShape(.circle)
        }
        .buttonStyle(.pressable)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .named("island")) } action: { frame = $0 }
        .accessibilityLabel(label)
        .islandTip(label, shortcut: shortcut)
    }
}

private struct SpeechButton: View {
    let coordinator: Coordinator
    let action: SpeechAction

    var body: some View {
        let shortcut = coordinator.config[keyPath: action.shortcut].symbols.joined()
        IconButton(
            symbol: action == .assistant ? "sparkles" : "mic", size: 26,
            label: action.title, shortcut: shortcut, filled: true
        ) { coordinator.toggleSpeech(action) }
    }
}

private struct SpeechPill: View {
    let coordinator: Coordinator
    let action: SpeechAction
    @Environment(\.islandPointer) private var pointer
    @State private var frame = CGRect.zero

    var body: some View {
        let shortcut = coordinator.config[keyPath: action.shortcut].symbols.joined()
        let tip = action == .assistant ? "Talk to Hexpert" : "Dictate into active app"
        let hovering = pointer.map { frame.contains($0) } ?? false
        Button { coordinator.toggleSpeech(action) } label: {
            HStack(spacing: 5) {
                Image(systemName: action == .assistant ? "sparkles" : "mic").font(.system(size: 11))
                Text(action == .assistant ? "Ask" : "Dictate").font(.system(size: 12, weight: .medium))
            }
            .foregroundStyle(.white.opacity(hovering ? 0.98 : 0.86))
            .padding(.horizontal, 10)
            .frame(height: 26)
            .background(.white.opacity(hovering ? 0.16 : 0.1), in: .capsule)
            .contentShape(.capsule)
        }
        .buttonStyle(.pressable)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .named("island")) } action: { frame = $0 }
        .accessibilityLabel("\(action.title) (\(shortcut))")
        .islandTip(tip, shortcut: shortcut)
    }
}

/// The island's top line: what Hexpert is doing, the question being answered, Suggest during a call, and voice actions.
private struct StatusRow: View {
    let coordinator: Coordinator
    let card: Card?
    /// Whether the island is showing more than this row, so the row spans its width.
    let wide: Bool
    /// Whether the hover tray is open.
    let expanded: Bool

    var body: some View {
        let talkShortcut = coordinator.config.talkKey.symbols.joined()
        HStack(spacing: 8) {
            if coordinator.speech == .idle, !coordinator.assistantListening, coordinator.recordingPhase == .recording, coordinator.meeting != nil {
                StopButton(
                    label: "Stop Recording",
                    shortcut: coordinator.config.recordKey.symbols.joined(),
                    size: 24,
                    action: coordinator.toggleRecording)
            }
            Group {
                state
                if coordinator.speech == .idle, let detail = card?.request.heading {
                    Text(detail.detail ?? detail.title)
                        .foregroundStyle(.white.opacity(0.75))
                        .lineLimit(1)
                        .truncationMode(.tail)
                        .frame(maxWidth: .infinity, alignment: .leading)
                } else if wide {
                    Spacer(minLength: 0)
                }
            }
            .allowsHitTesting(false)
            if coordinator.meeting != nil, coordinator.speech == .idle, !coordinator.assistantListening, coordinator.recordingPhase != .finishing {
                let suggestShortcut = coordinator.config.suggestKey.symbols.joined()
                Button(action: { coordinator.ask(.suggest) }) {
                    HStack(spacing: 5) {
                        Image(systemName: "sparkles").font(.system(size: 11))
                        Text("Suggest")
                    }
                    .foregroundStyle(.white.opacity(0.9))
                    .padding(.horizontal, 10)
                    .frame(height: 26)
                    .background(.white.opacity(0.1), in: .capsule)
                }
                .buttonStyle(.pressable)
                .islandTip("Suggest something to say", shortcut: suggestShortcut)
            }
            if coordinator.speech != .idle {
                StopButton(
                    label: coordinator.speech == .listening(.dictation) ? "Stop Dictating" : "Stop",
                    action: coordinator.cancelSpeech)
                if case .listening(.dictation) = coordinator.speech {
                    IconButton(symbol: "checkmark", size: 26, label: "Insert Dictated Text", filled: true) {
                        coordinator.finishSpeech(.dictation)
                    }
                }
            } else if coordinator.assistantListening {
                StopButton(label: "Stop Listening", shortcut: talkShortcut, action: coordinator.stopContinuousAssistant)
            } else {
                if coordinator.meeting == nil, card == nil, expanded {
                    SpeechPill(coordinator: coordinator, action: .dictation)
                    SpeechPill(coordinator: coordinator, action: .assistant)
                } else {
                    SpeechButton(coordinator: coordinator, action: .assistant)
                }
            }
            if !coordinator.assistantListening, let request = coordinator.assistantRequest {
                StopButton(label: "Stop Request", shortcut: "Esc Esc") {
                    coordinator.stopAssistantRequest(request.id)
                }
            }
        }
        .font(.system(size: 12.5))
        .foregroundStyle(.white.opacity(0.55))
        .padding(.leading, wide ? 16 : 14)
        .padding([.vertical, .trailing], wide ? 8 : 5)
    }

    @ViewBuilder private var state: some View {
        switch coordinator.speech {
        case .listening(let action):
            VoiceWaveView(meter: coordinator.audioMeter)
            Text(action == .assistant ? "Listening" : "Dictating").foregroundStyle(.white.opacity(0.85))
        case .transcribing:
            ProgressView().controlSize(.mini)
            Text("Transcribing").foregroundStyle(.white.opacity(0.85))
        case .idle:
            if coordinator.assistantListening {
                VoiceWaveView(meter: coordinator.audioMeter)
                if card == nil {
                    Text("Listening").foregroundStyle(.white.opacity(0.85))
                }
            } else if coordinator.recordingPhase == .starting || coordinator.recordingPhase == .finishing {
                ProgressView().controlSize(.mini)
                Text(coordinator.recordingPhase.action)
            } else if let meeting = coordinator.meeting {
                if coordinator.recordingPhase != .recording {
                    Image(systemName: "waveform").foregroundStyle(recording)
                }
                TimelineView(.periodic(from: .now, by: 1)) { context in
                    Text(elapsed(since: meeting.startedAt, at: context.date)).monospacedDigit()
                }
            } else {
                Image(systemName: "waveform").foregroundStyle(.white.opacity(0.45)).accessibilityLabel("Hexpert")
            }
        }
    }

    private func elapsed(since start: Date, at now: Date) -> String {
        let seconds = max(0, Int(now.timeIntervalSince(start)))
        let (hours, minutes) = (seconds / 3600, seconds / 60 % 60)
        return hours > 0
            ? String(format: "%d:%02d:%02d", hours, minutes, seconds % 60) : String(format: "%02d:%02d", minutes, seconds % 60)
    }
}

/// Dual-trace live audio wave that sits in the island's icon slot: warm ivory at rest, blending to coral as you speak.
private struct VoiceWaveView: View {
    let meter: () -> AudioMeter
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        TimelineView(.animation(minimumInterval: reduceMotion ? 1.0 / 12.0 : 1.0 / 60.0)) { context in
            let current = meter()
            let t = reduceMotion ? 0 : context.date.timeIntervalSinceReferenceDate
            Canvas { graphics, size in
                let level = Double(current.level)
                let blend = min(1, level * 1.35)
                let r = 1.0
                let g = 0.957 + (0.412 - 0.957) * blend
                let b = 0.898 + (0.380 - 0.898) * blend

                func drawTrace(shift: Double, amp: Double, lineWidth: CGFloat, alpha: Double) {
                    var path = Path()
                    let steps = 24
                    let width = size.width - 4
                    let midY = size.height / 2
                    let maxAmp = size.height * 0.43
                    let wave = current.wave
                    for step in 0...steps {
                        let u = Double(step) / Double(steps)
                        let x = 2 + u * width
                        let env = sin(.pi * u)
                        let sample: Double
                        if wave.count >= 2 {
                            let scaled = u * Double(wave.count - 1)
                            let i0 = min(wave.count - 1, Int(scaled))
                            let i1 = min(wave.count - 1, i0 + 1)
                            let frac = scaled - Double(i0)
                            sample = Double(wave[i0]) * (1 - frac) + Double(wave[i1]) * frac
                        } else {
                            sample = 0
                        }
                        let idle = sin(u * 7.5 + shift + t * 5.0) * 0.14
                        let y = midY + (sample * amp + idle * (0.38 + level)) * maxAmp * env
                        if step == 0 { path.move(to: CGPoint(x: x, y: y)) }
                        else { path.addLine(to: CGPoint(x: x, y: y)) }
                    }
                    graphics.stroke(
                        path,
                        with: .color(Color(red: r, green: g, blue: b).opacity(alpha)),
                        style: StrokeStyle(lineWidth: lineWidth, lineCap: .round, lineJoin: .round)
                    )
                }

                drawTrace(shift: 1.8, amp: -0.6, lineWidth: 1.3, alpha: 0.30 + level * 0.24)
                drawTrace(shift: 0, amp: 1.05, lineWidth: 1.9, alpha: 0.58 + level * 0.42)
            }
        }
        .frame(width: 28, height: 18)
        .accessibilityHidden(true)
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
                IconButton(symbol: "xmark", size: 26, label: "Dismiss Reminder", action: coordinator.dismissReminder)
            }
            .font(.system(size: 12.5, weight: .medium))
            .foregroundStyle(.white.opacity(0.65))
            Text(call.title)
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
    let hide: () -> Void
    @State private var chosen: String?

    var body: some View {
        let agents = coordinator.config.agents
        let failed = agents.map(\.id).filter { if case .failed = card.answers[$0] { !card.arrived.contains($0) } else { false } }
        let shown = (card.arrived + failed).filter { card.answers[$0] != .abstained }
        let current = chosen.flatMap { shown.contains($0) ? $0 : nil } ?? shown.first
        let waiting = agents.filter { card.answers[$0.id] == .waiting }
        let request = coordinator.assistantRequest.flatMap { $0.id == card.id ? $0 : nil }

        VStack(alignment: .leading, spacing: 0) {
            if let current {
                ScrollView {
                    AnswerText(answer: card.answers[current] ?? .waiting)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(.horizontal, 16)
                        .padding(.top, 4)
                        .padding(.bottom, 12)
                }
                .scrollIndicators(.never)
                .frame(maxHeight: 360)
                .fixedSize(horizontal: false, vertical: true)
            } else if request == nil, !waiting.isEmpty {
                HStack(spacing: 6) {
                    if waiting.count == 1, let single = waiting.first {
                        ProviderIcon(id: single.id, size: 14)
                        Text(single.name)
                            .fontWeight(.semibold)
                            .foregroundStyle(.white.opacity(0.85))
                        Text("·").foregroundStyle(.white.opacity(0.35))
                        Text("Thinking…")
                    } else {
                        Text("\(waiting.map(\.name).joined(separator: ", ")) · Thinking…")
                    }
                    ProgressView().controlSize(.mini)
                }
                .font(.system(size: 12.5))
                .foregroundStyle(.white.opacity(0.6))
                .padding(.horizontal, 16)
                .padding(.top, 4)
                .padding(.bottom, 12)
            }
            HStack(spacing: 4) {
                if let request {
                    let agentName = agents.first { $0.id == request.agent }?.name
                        ?? (request.agent == "local" ? "Local" : request.agent)
                    let fallback = current == nil ? "Thinking…" : "Responding…"
                    LiveStatusBadge(
                        agentID: request.agent,
                        agentName: agentName,
                        started: request.started,
                        rawActivity: request.activity,
                        rawChannel: request.activeChannel,
                        fallback: fallback
                    )
                } else if current == nil, waiting.isEmpty {
                    Text(card.answers.values.contains(where: \.isStopped) ? "Stopped before answering" : "Nothing to suggest")
                        .font(.system(size: 12.5))
                        .foregroundStyle(.white.opacity(0.6))
                        .padding(.leading, 8)
                        .frame(height: 26)
                } else {
                    ForEach(shown, id: \.self) { id in
                        ProviderChip(
                            agent: agents.first { $0.id == id }, id: id, latency: card.latency[id], stopped: card.answers[id]?.isStopped == true,
                            channels: card.channels[id] ?? [], selected: id == current
                        ) { chosen = id }
                    }
                    ForEach(waiting) { agent in
                        HStack(spacing: 5) {
                            ProviderIcon(id: agent.id, size: 14).opacity(0.5)
                            ProgressView().controlSize(.mini)
                        }
                        .padding(.horizontal, 6)
                        .islandTip("\(agent.name) is still answering")
                    }
                }
                Spacer(minLength: 0)
                pager
                IconButton(symbol: "xmark", size: 22, label: "Hide Answer", action: hide)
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
}

private struct AnswerText: View {
    let answer: Answer

    var body: some View {
        switch answer {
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
            Text(message).font(.system(size: 12.5)).foregroundStyle(.red.opacity(0.9)).lineLimit(4)
        case .waiting, .abstained:
            EmptyView()
        }
    }
}

private struct ShimmerText: View {
    let text: String
    let base: Color
    let highlight: Color
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        let label = Text(text)
            .lineLimit(1)
            .truncationMode(.tail)
            .fixedSize(horizontal: true, vertical: false)
        if reduceMotion {
            label.foregroundStyle(base)
        } else {
            TimelineView(.animation(minimumInterval: 1.0 / 30.0)) { context in
                let cycle = 1.6
                let t = context.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: cycle) / cycle
                let start = -0.35 + t * 1.7
                label
                    .foregroundStyle(
                        LinearGradient(
                            stops: [
                                .init(color: base, location: max(0, start - 0.18)),
                                .init(color: highlight, location: min(1, max(0, start))),
                                .init(color: base, location: min(1, start + 0.18)),
                            ],
                            startPoint: .leading,
                            endPoint: .trailing
                        )
                    )
            }
        }
    }
}

private struct LiveStatusBadge: View {
    private struct Status: Equatable {
        let phase: String
        let channel: ToolChannel?
    }

    let agentID: String
    let agentName: String
    let started: Bool
    let rawActivity: String?
    let rawChannel: ToolChannel?
    let fallback: String

    @State private var shown = Status(phase: "Connecting…", channel: nil)
    @State private var pendingUpdate: Task<Void, Never>?
    @State private var lastSwitch = ContinuousClock.now

    private var target: Status {
        let phase = started ? (rawActivity ?? fallback) : "Connecting…"
        let channel = started ? ToolActivity.channel(forActivity: rawActivity) : nil
        return Status(phase: phase, channel: channel)
    }

    private var isMacIntegration: Bool { shown.channel?.isMacIntegration == true }

    var body: some View {
        HStack(spacing: 6) {
            ProviderIcon(id: agentID, size: 14)
            if let channel = shown.channel {
                if case .macIntegration(let integration) = channel {
                    MacAppIcon(integration: integration, size: 14)
                } else {
                    Image(systemName: channel.symbol)
                        .font(.system(size: 10.5, weight: .medium))
                        .foregroundStyle(.white.opacity(0.68))
                }
            }
            ShimmerText(
                text: shown.phase,
                base: isMacIntegration ? Color(red: 0.62, green: 0.84, blue: 1.0).opacity(0.70) : .white.opacity(0.56),
                highlight: isMacIntegration ? .white.opacity(0.98) : .white.opacity(0.96)
            )
        }
        .font(.system(size: 12, weight: .medium))
        .padding(.horizontal, 8)
        .frame(height: 26)
        .background(
            (isMacIntegration ? Color(red: 0.25, green: 0.58, blue: 1.0).opacity(0.16) : Color.white.opacity(0.08)),
            in: .capsule
        )
        .clipShape(.capsule)
        .overlay {
            if isMacIntegration {
                Capsule().strokeBorder(Color(red: 0.40, green: 0.72, blue: 1.0).opacity(0.28), lineWidth: 0.75)
            }
        }
        .islandTip("\(agentName) · \(shown.phase)")
        .animation(.easeInOut(duration: 0.22), value: shown)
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

    var body: some View {
        VStack(alignment: .trailing, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Image(systemName: "exclamationmark.circle.fill").foregroundStyle(approvalTint)
                Text(approval.request.summary)
                    .font(.system(size: 14.5))
                    .foregroundStyle(.white.opacity(0.94))
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(.horizontal, 8)
            HStack(spacing: 8) {
                IslandAction(title: approval.assistantRequest == nil ? "Cancel" : "Decline") { coordinator.answer(approval.id, approved: false) }
                IslandAction(title: approval.request.verb, primary: true) { coordinator.answer(approval.id, approved: true) }
            }
        }
        .padding([.horizontal, .bottom], 8)
        .padding(.top, 4)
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
                if inMeeting {
                    HStack(spacing: 6) {
                        TextField("Ask about the call", text: $question)
                            .textFieldStyle(.plain)
                            .focused(typing)
                            .onSubmit(send)
                        if canSend {
                            IconButton(symbol: "arrow.up.circle.fill", size: 22, label: "Send", action: send)
                        }
                    }
                    .font(.system(size: 12.5))
                    .padding(.leading, 8)
                    .padding(.trailing, canSend ? 4 : 8)
                    .frame(height: 30)
                    .background(.white.opacity(0.06), in: .rect(cornerRadius: 9))
                } else {
                    providers
                    Spacer(minLength: 0)
                }
                if inMeeting { providers }
                if canShowAnswer { IconButton(symbol: "text.bubble", size: 26, label: "Show Answer", action: showAnswer) }
                IconButton(symbol: "gearshape", size: 26, label: "Settings", action: openSettings)
            }
        }
        .padding(8)
        .overlay(alignment: coordinator.config.position.isTop ? .top : .bottom) {
            Rectangle().fill(.white.opacity(0.07)).frame(height: 1)
        }
    }

    private var providers: some View {
        HStack(spacing: 3) {
            ForEach(coordinator.config.agents.filter(\.enabled)) { agent in
                let state = coordinator.meeting == nil && agent.id == coordinator.assistantAgent?.id
                    ? coordinator.assistantState : coordinator.agentStates[agent.id] ?? .off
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
    let outline: Color?

    func body(content: Content) -> some View {
        content
            .background {
                shape.fill(.ultraThinMaterial)
                shape.fill(Color(red: 0.055, green: 0.055, blue: 0.063).opacity(0.86))
            }
            .overlay { shape.strokeBorder(outline?.opacity(0.45) ?? .white.opacity(0.08)) }
            .clipShape(shape)
            .shadow(color: .black.opacity(0.4), radius: 18, y: 12)
    }
}

extension View {
    fileprivate func glass(_ shape: some Shape & InsettableShape, outline: Color? = nil) -> some View {
        modifier(Glass(shape: shape, outline: outline))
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
        .islandTip(help ?? title)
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
