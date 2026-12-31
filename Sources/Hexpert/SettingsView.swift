import AppKit
import HexpertCore
import SwiftUI

enum SettingsPage: Identifiable {
    case general, voice, assistant, providers, control, memory, meetings, monitors, labs

    static let groups: [[Self]] = [[.general], [.voice, .assistant, .providers, .control, .memory, .meetings, .monitors], [.labs]]

    var id: Self { self }

    var title: String {
        switch self {
        case .general: "General"
        case .voice: "Voice"
        case .assistant: "Assistant"
        case .providers: "Providers"
        case .control: "Mac Control"
        case .memory: "Memory"
        case .meetings: "Meetings"
        case .monitors: "Monitors"
        case .labs: "Labs"
        }
    }

    var symbol: String {
        switch self {
        case .general: "gearshape.fill"
        case .voice: "mic.fill"
        case .assistant: "sparkles"
        case .providers: "point.3.filled.connected.trianglepath.dotted"
        case .control: "cursorarrow.motionlines"
        case .memory: "brain.fill"
        case .meetings: "person.2.fill"
        case .monitors: "eye.fill"
        case .labs: "flask.fill"
        }
    }

    var color: Color {
        switch self {
        case .general: .gray
        case .voice: .teal
        case .assistant: .indigo
        case .providers: .cyan
        case .control: .purple
        case .memory: .orange
        case .meetings: .green
        case .monitors: .blue
        case .labs: .pink
        }
    }

    var keywords: String {
        switch self {
        case .general: "name about profile open at login startup launch version updates bubble overlay position spaces private mode privacy screen sharing keyboard shortcuts hotkey"
        case .voice: "speech dictation dictate text talk microphone model parakeet whisper language auto keyboard shortcuts hotkey push to talk hold idle sleep silence continuous listening accessibility vocabulary words names spelling misheard style polished casual notes verbatim fillers"
        case .assistant: "local commands simple routing decision model d1 llama"
        case .providers: "claude codex grok gemini antigravity copilot cursor acp registry harness agent model effort speed connect disconnect answer first automatic fallback default sign in"
        case .control: "computer use cua accessibility screen recording screenshots cursor allowed apps click type scroll permissions supervised autonomous hands-free ask first integrations finder files spotlight search contacts mail messages imessage shortcuts automation"
        case .memory: "knowledge base remember forget erase delete quick facts files folders context resume notes habits earlier work history"
        case .meetings: (["recording microphone system audio calendar reminders video join search transcripts history suggest instructions presets keyboard shortcuts hotkey"] + InstructionPreset.all.map(\.name)).joined(separator: " ")
        case .monitors: "monitoring watch window schedule scheduled tasks reminders recurring repeat pause resume run now"
        case .labs: "experimental beta annotate annotation draw point record keyboard shortcuts hotkey accessibility recording hex follow routing log voice recordings audio"
        }
    }
}

struct SettingsView: View {
    @Bindable var coordinator: Coordinator
    let checkForUpdates: () -> Void
    let showTitle: (String) -> Void
    @State private var search = ""
    @State private var status = SetupStatus()

    var body: some View {
        let page = coordinator.settingsPage
        NavigationSplitView {
            List(selection: $coordinator.settingsPage) {
                ForEach(groups, id: \.self) { group in
                    Section {
                        ForEach(group) { row($0) }
                    }
                }
            }
            .searchable(text: $search, placement: .sidebar, prompt: "Search Settings")
            .navigationSplitViewColumnWidth(220)
            .onChange(of: groups) { _, groups in
                let pages = groups.joined()
                if page.map(pages.contains) != true { coordinator.settingsPage = pages.first }
            }
        } detail: {
            Group {
                switch page {
                case nil: ContentUnavailableView.search(text: search)
                case .general: GeneralPage(coordinator: coordinator, checkForUpdates: checkForUpdates)
                case .voice: VoicePage(coordinator: coordinator)
                case .assistant: AssistantPage(coordinator: coordinator)
                case .providers: ProvidersPage(coordinator: coordinator)
                case .control: MacControlPage(coordinator: coordinator)
                case .memory: MemoryPage(coordinator: coordinator)
                case .meetings: MeetingsPage(coordinator: coordinator)
                case .monitors: MonitorsPage(coordinator: coordinator)
                case .labs: LabsPage(coordinator: coordinator)
                }
            }
            .formStyle(.grouped)
        }
        .environment(status)
        .onChange(of: page, initial: true) {
            if let page, !groups.joined().contains(page) { search = "" }
            showTitle(page?.title ?? "Settings")
        }
        .onAppear(perform: status.refresh)
        .onChange(of: coordinator.calendarIssue) { status.refresh() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in status.refresh() }
    }

    private var groups: [[SettingsPage]] {
        let query = search.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { return SettingsPage.groups }
        let matches = SettingsPage.groups.joined().filter { "\($0.title) \($0.keywords)".localizedCaseInsensitiveContains(query) }
        return matches.isEmpty ? [] : [matches]
    }

    private func row(_ page: SettingsPage) -> some View {
        Label {
            VStack(alignment: .leading, spacing: 1) {
                Text(page.title)
                if let summary = status.summary(of: page, for: coordinator) {
                    Text(summary)
                        .font(.caption)
                        .foregroundStyle(page == coordinator.settingsPage ? AnyShapeStyle(.secondary) : AnyShapeStyle(.orange))
                        .lineLimit(1)
                }
            }
        } icon: {
            SettingsTile(symbol: page.symbol, color: page.color)
        }
        .tag(page)
    }
}

/// The name of a setting, dimmed so the values beside it stand out.
enum SettingsRow {
    static let height: CGFloat = 24
    static let iconWidth: CGFloat = 24
    static let spacing: CGFloat = 8
    static let privateModeHint = "Masks sensitive details in replies, and hides action approvals until you review them."
}

struct RowLabel: View {
    let text: String
    let symbol: String?
    let detail: String?
    let tint: Color?

    init(_ text: String, symbol: String? = nil, detail: String? = nil, tint: Color? = nil) {
        self.text = text
        self.symbol = symbol
        self.detail = detail
        self.tint = tint
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: SettingsRow.spacing) {
            if let symbol {
                Image(systemName: symbol)
                    .frame(width: SettingsRow.iconWidth)
                    .foregroundStyle(tint.map(AnyShapeStyle.init) ?? AnyShapeStyle(.secondary))
                    .accessibilityHidden(true)
            }
            VStack(alignment: .leading, spacing: 2) {
                Text(text).foregroundStyle(Color.primary.opacity(0.7))
                if let detail {
                    Text(detail).font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .frame(minHeight: SettingsRow.height)
    }
}

struct SettingsTile: View {
    let symbol: String
    let color: Color
    var size: CGFloat = 22

    var body: some View {
        RoundedRectangle(cornerRadius: size * 0.27, style: .continuous)
            .fill(color.gradient)
            .frame(width: size, height: size)
            .overlay {
                Image(systemName: symbol).font(.system(size: size * 0.5, weight: .semibold)).foregroundStyle(.white)
            }
    }
}

extension Coordinator {
    func binding<Value>(_ keyPath: WritableKeyPath<OverlayConfig, Value>) -> Binding<Value> {
        Binding(get: { self.config[keyPath: keyPath] }, set: { value in self.update { $0[keyPath: keyPath] = value } })
    }
}
