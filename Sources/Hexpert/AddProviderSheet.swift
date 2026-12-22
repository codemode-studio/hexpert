import HexpertCore
import SwiftUI

struct AddProviderSheet: View {
    let coordinator: Coordinator
    var added: (AgentSpec) -> Void = { _ in }

    @Environment(\.dismiss) private var dismiss
    @State private var choice: AgentSpec?
    @State private var catalog = [RegistryAgent]()
    @State private var query = ""
    @State private var retry = 0
    @State private var loadError: String?
    @State private var selected: RegistryAgent?
    @State private var connectionError: String?
    @State private var connecting: Task<Void, Never>?

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Add Provider").font(.title3.weight(.semibold))
            if let selected {
                confirmation(selected)
            } else {
                presets
                HStack(spacing: 12) {
                    Rectangle().fill(.separator.opacity(0.55)).frame(height: 1)
                    Text("ACP Registry").font(.subheadline.weight(.medium)).foregroundStyle(.secondary).fixedSize()
                    Rectangle().fill(.separator.opacity(0.55)).frame(height: 1)
                }
                .fixedSize(horizontal: false, vertical: true)
                registry
                HStack {
                    Spacer()
                    cancel
                    Button(choice.map { "Add \($0.name)" } ?? "Add Provider") {
                        guard var choice, !hasProvider(choice.id) else { return }
                        choice.enabled = false
                        coordinator.update { $0.agents.append(choice) }
                        added(choice)
                        dismiss()
                    }
                    .buttonStyle(.glassProminent)
                    .keyboardShortcut(.defaultAction)
                    .disabled(choice == nil || choice.map { hasProvider($0.id) } == true)
                }
            }
        }
        .padding(20)
        .frame(width: 540)
        .background(SheetSharing(hidden: coordinator.config.hideFromSharing))
        .task(id: retry) {
            loadError = nil
            do { catalog = try await RegistryAgent.fetch() }
            catch { if !Task.isCancelled { loadError = error.localizedDescription } }
        }
        .onDisappear { connecting?.cancel() }
    }

    private var cancel: some View {
        Button("Cancel") {
            connecting?.cancel()
            dismiss()
        }
        .buttonStyle(.glass)
        .keyboardShortcut(.cancelAction)
    }

    private func hasProvider(_ id: String) -> Bool { coordinator.config.agents.contains { $0.id == id } }

    private var presets: some View {
        LazyVGrid(columns: [GridItem(.flexible(), spacing: 8), GridItem(.flexible())], spacing: 8) {
            ForEach(AgentSpec.presets) { spec in
                let active = choice == spec
                let existing = hasProvider(spec.id)
                Button {
                    choice = spec
                    query = ""
                } label: {
                    HStack(spacing: 10) {
                        ProviderIcon(id: spec.id, size: 22)
                        Text(spec.name)
                        Spacer(minLength: 0)
                        if existing {
                            Text("Added").foregroundStyle(.secondary)
                        } else if active {
                            Image(systemName: "checkmark.circle.fill").foregroundStyle(Color.accentColor)
                        }
                    }
                    .padding(.horizontal, 12)
                    .padding(.vertical, 9)
                    .background(.quaternary.opacity(active ? 0.95 : 0.45), in: .rect(cornerRadius: 10))
                    .overlay {
                        RoundedRectangle(cornerRadius: 10).strokeBorder(active ? Color.accentColor : .clear, lineWidth: 1.5)
                    }
                    .contentShape(.rect)
                }
                .buttonStyle(.plain)
                .disabled(existing)
                .accessibilityAddTraits(active ? .isSelected : [])
            }
        }
    }

    private var registry: some View {
        VStack(spacing: 0) {
            HStack(spacing: 8) {
                Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
                TextField("Search ACP Registry", text: $query)
                    .textFieldStyle(.plain)
                    .onChange(of: query) { if !query.isEmpty { choice = nil } }
                if !query.isEmpty {
                    Button("Clear Search", systemImage: "xmark.circle.fill") { query = "" }
                        .labelStyle(.iconOnly)
                        .buttonStyle(.plain)
                        .foregroundStyle(.secondary)
                }
            }
            .padding(11)
            Divider()
            Group {
                if let loadError {
                    VStack(spacing: 8) {
                        Text(loadError).foregroundStyle(.secondary).multilineTextAlignment(.center).lineLimit(3)
                        Button("Try Again") { retry += 1 }
                    }
                    .padding(12)
                } else if catalog.isEmpty {
                    ProgressView("Loading Registry…").controlSize(.small)
                } else {
                    let results = RegistryAgent.search(query, in: catalog)
                    if results.isEmpty {
                        Text("No matching providers").foregroundStyle(.secondary)
                    } else {
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 0) {
                                ForEach(results) { agent in
                                    if agent.id != results.first?.id { Divider().padding(.leading, 48) }
                                    row(agent)
                                }
                            }
                        }
                        .id(query)
                    }
                }
            }
            .frame(maxWidth: .infinity)
            .frame(height: 167)
        }
        .background(.background.opacity(0.5), in: .rect(cornerRadius: 12))
        .overlay { RoundedRectangle(cornerRadius: 12).strokeBorder(.separator.opacity(0.55)) }
        .clipShape(.rect(cornerRadius: 12))
    }

    private func row(_ agent: RegistryAgent) -> some View {
        HStack(spacing: 10) {
            RegistryIcon(agent: agent)
            VStack(alignment: .leading, spacing: 3) {
                HStack(alignment: .firstTextBaseline, spacing: 6) {
                    Text(agent.name).fontWeight(.medium).lineLimit(1)
                    if !agent.usesInstalledCopy { Text(agent.version).font(.caption).foregroundStyle(.secondary).lineLimit(1) }
                }
                if !agent.summary.isEmpty {
                    Text(agent.summary).foregroundStyle(.secondary).font(.callout).lineLimit(1)
                }
            }
            Spacer(minLength: 0)
            if hasProvider(agent.providerID) {
                Text("Added").foregroundStyle(.secondary)
            } else {
                Button("Add") {
                    connectionError = nil
                    selected = agent
                }
                .accessibilityLabel("Add \(agent.name)")
                .fixedSize()
            }
        }
        .padding(.horizontal, 12)
        .frame(height: 55)
    }

    @ViewBuilder private func confirmation(_ agent: RegistryAgent) -> some View {
        HStack(spacing: 12) {
            RegistryIcon(agent: agent)
            VStack(alignment: .leading, spacing: 3) {
                Text(agent.usesInstalledCopy ? agent.name : "\(agent.name) \(agent.version)").fontWeight(.semibold)
                Text(agent.source).foregroundStyle(.secondary).lineLimit(2)
            }
            Spacer()
            if let website = agent.website {
                Link("Website", destination: website)
            }
        }
        .padding(14)
        .background(.quaternary.opacity(0.45), in: .rect(cornerRadius: 12))
        Text(agent.usesInstalledCopy
            ? "Hexpert will run the installed \(agent.name) agent with your Mac account to check its ACP connection."
            : "Hexpert will download and run \(agent.name) with your Mac account to check its ACP connection. Only add agents you trust.")
            .fixedSize(horizontal: false, vertical: true)
        if let connectionError {
            Text(connectionError).foregroundStyle(.red).lineLimit(4).textSelection(.enabled)
        }
        HStack {
            Button("Back") { selected = nil }
                .buttonStyle(.glass)
                .disabled(connecting != nil)
            Spacer()
            if connecting != nil { ProgressView().controlSize(.small) }
            cancel
            Button(connecting == nil ? "Connect \(agent.name)" : "Connecting…") {
                connectionError = nil
                connecting = Task {
                    defer { connecting = nil }
                    do {
                        let provider = try await coordinator.connect(agent)
                        added(provider)
                        dismiss()
                    } catch {
                        if !Task.isCancelled { connectionError = error.localizedDescription }
                    }
                }
            }
            .buttonStyle(.glassProminent)
            .disabled(connecting != nil || hasProvider(agent.providerID))
            .keyboardShortcut(.defaultAction)
        }
    }
}

private struct RegistryIcon: View {
    let agent: RegistryAgent
    @State private var icon: NSImage?

    var body: some View {
        Group {
            if let icon {
                Image(nsImage: icon).renderingMode(.template).resizable().scaledToFit().padding(3)
            } else {
                ProviderIcon(id: agent.providerID, size: 26)
            }
        }
        .frame(width: 26, height: 26)
        .task(id: agent.id) {
            guard agent.providerID.hasPrefix("acp-") else { return }
            if let cached = ProviderIcon.logo(agent.providerID) {
                icon = cached
            } else if let data = try? await agent.iconData(), !Task.isCancelled {
                icon = ProviderIcon.cacheLogo(data, for: agent.providerID)
            }
        }
    }
}

private struct SheetSharing: NSViewRepresentable {
    let hidden: Bool

    final class View: NSView {
        var sharing: NSWindow.SharingType = .none {
            didSet { window?.sharingType = sharing }
        }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            window?.sharingType = sharing
        }
    }

    func makeNSView(context: Context) -> View { View() }

    func updateNSView(_ view: View, context: Context) {
        view.sharing = hidden ? .none : .readOnly
    }
}
