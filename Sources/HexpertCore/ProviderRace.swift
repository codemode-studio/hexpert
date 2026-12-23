/// Opens the preferred provider, and a backup beside it when the first is slow or fails, so one stuck provider
/// doesn't hold up the assistant.
package enum ProviderRace {
    private enum Event<Opened: Sendable>: Sendable {
        case opened(Opened)
        case failed(any Error)
        case waited
    }

    /// Returns whichever opens first and cancels the other. `patience` returns once `first` has had its head start.
    /// When both fail, throws the first failure.
    package static func open<Opened: Sendable>(
        _ first: @escaping @Sendable () async throws -> Opened,
        backup: (@Sendable () async throws -> Opened)?,
        after patience: @escaping @Sendable () async throws -> Void
    ) async throws -> Opened {
        guard let backup else { return try await first() }
        return try await withThrowingTaskGroup(of: Event<Opened>.self) { group in
            func add(_ open: @escaping @Sendable () async throws -> Opened) {
                group.addTask {
                    do { return .opened(try await open()) } catch { return .failed(error) }
                }
            }
            add(first)
            group.addTask {
                try? await patience()
                return .waited
            }
            defer { group.cancelAll() }
            var openedBackup = false
            var failure: (any Error)?
            for try await event in group {
                if case .opened(let opened) = event { return opened }
                try Task.checkCancellation()
                if case .failed(let error) = event {
                    if let failure { throw failure }
                    failure = error
                }
                if !openedBackup {
                    openedBackup = true
                    add(backup)
                }
            }
            throw failure ?? CancellationError()
        }
    }
}
