import AppKit
import AVFoundation
import EventKit
import HexpertCore
import Observation
import SwiftUI

extension SetupNeed {
    func page(for config: OverlayConfig) -> SettingsPage {
        switch self {
        case .microphone, .speechModel: .voice
        case .provider: .providers
        case .accessibility, .screenRecording: config.computerUse.enabled ? .control : .labs
        case .calendar: .meetings
        }
    }

    var isPermission: Bool { ![.speechModel, .provider].contains(self) }

    var symbol: String {
        switch self {
        case .microphone: "mic"
        case .speechModel: "waveform"
        case .provider: "sparkles"
        case .accessibility: "accessibility"
        case .screenRecording: "rectangle.dashed.badge.record"
        case .calendar: "calendar"
        }
    }

    var title: String {
        switch self {
        case .microphone: "Microphone"
        case .speechModel: "Speech Model"
        case .provider: "No Provider Connected"
        case .accessibility: "Accessibility"
        case .screenRecording: "Screen Recording"
        case .calendar: "Calendar"
        }
    }

    func reason(for config: OverlayConfig) -> String {
        switch self {
        case .microphone: "Hexpert needs it to hear you."
        case .speechModel: "Turns your voice into text on this Mac."
        case .provider: "Connect one below, or download the local model in Assistant."
        case .accessibility: config.computerUse.enabled ? "Lets Hexpert click and type for you." : "Lets Hexpert name what you point at."
        case .screenRecording: config.computerUse.enabled ? "Lets Hexpert see the window it’s working in." : "Lets Hexpert record your screen."
        case .calendar: "Lets Hexpert find your next video call. macOS calls this Full Access."
        }
    }
}

/// Which macOS permissions Hexpert has, read again whenever the user comes back from granting one.
@Observable final class SetupStatus {
    private(set) var microphone = AVCaptureDevice.authorizationStatus(for: .audio)
    private(set) var accessibility = ComputerAccess.accessibility.granted
    private(set) var screenRecording = ComputerAccess.recording.granted
    private(set) var calendar = EKEventStore.authorizationStatus(for: .event)
    /// macOS shows its prompt once. After that the switch is only in System Settings.
    private var asked: Set<SetupNeed> = []

    func refresh() {
        microphone = AVCaptureDevice.authorizationStatus(for: .audio)
        accessibility = ComputerAccess.accessibility.granted
        screenRecording = ComputerAccess.recording.granted
        calendar = EKEventStore.authorizationStatus(for: .event)
    }

    func missing(on page: SettingsPage, for coordinator: Coordinator) -> [SetupNeed] {
        var granted = SetupNeed.Granted()
        granted.microphone = microphone == .authorized
        granted.speechModel = switch coordinator.engineState {
        case .ready, .starting, .loading: true
        case .off, .downloading, .failed: false
        }
        granted.localModel = coordinator.decisionModelState == .ready || coordinator.hasLocalDecisionModelFiles
        granted.accessibility = accessibility
        granted.screenRecording = screenRecording
        granted.calendar = calendar == .fullAccess
        return SetupNeed.missing(in: coordinator.config, granted: granted).filter { $0.page(for: coordinator.config) == page }
    }

    /// The sidebar's line for a page, or nil when nothing is missing.
    func summary(of page: SettingsPage, for coordinator: Coordinator) -> String? {
        let needs = missing(on: page, for: coordinator)
        guard needs.count < 2 else {
            return needs.allSatisfy(\.isPermission) ? "\(needs.count) permissions missing" : "\(needs.count) things to set up"
        }
        return needs.first.map { need in
            switch need {
            case .speechModel:
                switch coordinator.engineState {
                case .downloading: "Downloading speech model"
                case .failed: "Speech model didn’t load"
                default: "Download speech model"
                }
            case .provider: "Connect a provider"
            default: "Allow \(need.title)"
            }
        }
    }

    func opensSystemSettings(for need: SetupNeed) -> Bool {
        switch need {
        case .microphone: microphone != .notDetermined
        case .calendar: calendar != .notDetermined
        default: asked.contains(need)
        }
    }

    func allow(_ need: SetupNeed) {
        let opens = opensSystemSettings(for: need)
        asked.insert(need)
        switch need {
        case .microphone where !opens: Task { _ = await AVCaptureDevice.requestAccess(for: .audio); refresh() }
        case .calendar where !opens: Task { _ = try? await EKEventStore().requestFullAccessToEvents(); refresh() }
        case .microphone: openPrivacy("Microphone")
        case .calendar: openPrivacy("Calendars")
        case .accessibility: opens ? ComputerAccess.accessibility.openSettings() : ComputerAccess.accessibility.request()
        case .screenRecording: opens ? ComputerAccess.recording.openSettings() : ComputerAccess.recording.request()
        case .speechModel, .provider: break
        }
        refresh()
    }

    private func openPrivacy(_ pane: String) {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_\(pane)") { NSWorkspace.shared.open(url) }
    }
}

/// What a page still needs, each with the button that fixes it. Empty once everything is set up.
struct SetupSection: View {
    let page: SettingsPage
    let coordinator: Coordinator
    @Environment(SetupStatus.self) private var status

    var body: some View {
        let needs = status.missing(on: page, for: coordinator)
        if !needs.isEmpty {
            Section {
                ForEach(needs, id: \.self) { need in
                    LabeledContent { action(need) } label: {
                        RowLabel(need.title, symbol: need.symbol, detail: detail(need), tint: .orange)
                    }
                }
            }
        }
    }

    private func detail(_ need: SetupNeed) -> String {
        if need == .speechModel, case .failed(let message) = coordinator.engineState { return message }
        return need.reason(for: coordinator.config)
    }

    @ViewBuilder private func action(_ need: SetupNeed) -> some View {
        switch need {
        case .provider: EmptyView()
        case .speechModel:
            switch coordinator.engineState {
            case .downloading(let fraction): ProgressView(value: fraction).frame(width: 120)
            case .failed: Button("Try Again") { coordinator.startEngine() }.buttonStyle(.borderedProminent)
            default: Button("Download") { coordinator.startEngine() }.buttonStyle(.borderedProminent)
            }
        default: AllowButton(need: need)
        }
    }
}

struct AllowButton: View {
    let need: SetupNeed
    @Environment(SetupStatus.self) private var status

    var body: some View {
        Button(status.opensSystemSettings(for: need) ? "Open System Settings" : "Allow…") { status.allow(need) }
            .buttonStyle(.borderedProminent)
            .accessibilityHint(need.title)
    }
}

/// Settings most people never change, closed until asked for.
struct AdvancedSection<Content: View>: View {
    @ViewBuilder let content: Content
    @State private var expanded = false

    var body: some View {
        Section {
            DisclosureRow(expanded: $expanded) { RowLabel("Advanced") }
            if expanded { content }
        }
    }
}

/// A row that shows or hides the rows after it, from a click anywhere along it. Rows in a DisclosureGroup lose the form's spacing.
struct DisclosureRow<Label: View>: View {
    @Binding var expanded: Bool
    @ViewBuilder let label: Label

    var body: some View {
        Button { expanded.toggle() } label: {
            HStack(spacing: SettingsRow.spacing) {
                Image(systemName: "chevron.right")
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)
                    .rotationEffect(.degrees(expanded ? 90 : 0))
                    .animation(.easeOut(duration: 0.15), value: expanded)
                    .frame(width: 12)
                label
                Spacer(minLength: 0)
            }
            .contentShape(.rect)
        }
        .buttonStyle(.plain)
        .accessibilityValue(expanded ? "Expanded" : "Collapsed")
    }
}
