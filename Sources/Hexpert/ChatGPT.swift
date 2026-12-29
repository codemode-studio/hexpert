import AppKit
import HexpertCore
import Observation
import SwiftUI

/// The user's ChatGPT sign-in, as the bundled helper reports it.
@Observable final class ChatGPTConnection {
    enum State: Equatable {
        case signedOut
        case inBrowser
        case settingUp(percent: Int)
        case signedIn(email: String?)
    }

    static let usage = URL(string: "https://chatgpt.com/settings/usage")!

    private(set) var state = State.signedOut
    private(set) var issue: String?
    @ObservationIgnored private var task: Task<Void, Never>?
    @ObservationIgnored private var interruptible = false
    @ObservationIgnored private var latest = 0
    @ObservationIgnored private let helper = ChatGPTHelper()

    var isSignedIn: Bool { if case .signedIn = state { true } else { false } }

    /// What stands between the user and a working sign-in, or nil when nothing does.
    var step: String? {
        switch state {
        case .signedOut: issue ?? "Not signed in"
        case .inBrowser: "Finish in your browser"
        case .settingUp(let percent): "Setting up… \(percent)%"
        case .signedIn: nil
        }
    }

    func refresh() {
        guard issue == nil else { return }
        run(.status)
    }

    func signIn(connected: @escaping () -> Void) {
        state = .inBrowser
        run(.signIn, connected: connected)
    }

    /// Stops a sign-in. One that ChatGPT already approved is signed out again. Signing out always finishes.
    func cancel() {
        if case .settingUp = state { return signOut() }
        guard interruptible, let task else { return }
        task.cancel()
        self.task = nil
        latest += 1
        state = .signedOut
    }

    func signOut() {
        state = .signedOut
        run(.signOut)
    }

    func remove() {
        state = .signedOut
        run(.remove)
    }

    private func run(_ command: ChatGPTHelper.Command, connected: @escaping () -> Void = {}) {
        let previous = task
        if command == .status, previous != nil { return }
        if interruptible { previous?.cancel() }
        interruptible = command == .status || command == .signIn
        issue = nil
        latest += 1
        let turn = latest
        task = Task {
            await previous?.value
            let mustFinish = command == .signOut || command == .remove
            guard mustFinish || turn == latest else { return }
            var percent = 0
            do {
                try await helper.run(command) { event in
                    guard turn == latest else { return }
                    switch event {
                    case .open(let url): NSWorkspace.shared.open(url)
                    case .progress(let value):
                        percent = value
                        if case .settingUp = state { state = .settingUp(percent: value) }
                    case .authorized: state = .settingUp(percent: percent)
                    case .status(let signedIn, let email): state = signedIn ? .signedIn(email: email) : .signedOut
                    }
                }
            } catch {
                guard turn == latest else { return }
                state = .signedOut
                issue = error.localizedDescription
            }
            guard turn == latest else { return }
            task = nil
            if isSignedIn { return connected() }
            state = .signedOut
            if command == .signIn, issue == nil { issue = "The sign-in stopped. Try again." }
        }
    }
}

/// The button that starts signing in, or the way out while it runs.
struct ChatGPTSignIn: View {
    let coordinator: Coordinator

    var body: some View {
        switch coordinator.chatGPT.state {
        case .signedOut:
            Button(action: coordinator.continueWithChatGPT) {
                HStack(spacing: 6) {
                    if let logo = ProviderIcon.logo(AgentSpec.chatGPT.id) {
                        Image(nsImage: logo).renderingMode(.template).resizable().scaledToFit().frame(width: 14, height: 14)
                    }
                    Text("Continue with ChatGPT").fontWeight(.medium)
                }
                .foregroundStyle(Color(nsColor: .windowBackgroundColor))
                .padding(.horizontal, 12)
                .padding(.vertical, 5)
                .background(Color.primary, in: .capsule)
                .contentShape(.capsule)
            }
            .buttonStyle(.plain)
        case .inBrowser:
            ProgressView().controlSize(.small)
            Button("Cancel", action: coordinator.chatGPT.cancel)
        case .settingUp(let percent):
            ProgressView(value: Double(percent), total: 100).frame(width: 96)
            Button("Cancel", action: coordinator.chatGPT.cancel)
        case .signedIn:
            EmptyView()
        }
    }
}
