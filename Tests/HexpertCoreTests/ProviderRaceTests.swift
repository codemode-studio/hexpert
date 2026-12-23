import Foundation
import Testing
@testable import HexpertCore

struct ProviderRaceTests {
    private actor Log {
        var events: [String] = []
        func add(_ event: String) { events.append(event) }
    }

    private struct Failed: Error, Equatable { let name: String }

    /// Never finishes until it's cancelled.
    private static func hang(_ name: String, _ log: Log) async throws -> String {
        do {
            try await Task.sleep(for: .seconds(3_600))
            return name
        } catch {
            await log.add("\(name) cancelled")
            throw error
        }
    }

    @Test func `a provider that opens in time is used alone`() async throws {
        let log = Log()
        let opened = try await ProviderRace.open(
            { "first" }, backup: { await log.add("backup started"); return "backup" }, after: { try await Task.sleep(for: .seconds(3_600)) })
        #expect(opened == "first")
        #expect(await log.events.isEmpty)
    }

    @Test func `a slow provider loses to the backup and is cancelled`() async throws {
        let log = Log()
        #expect(try await ProviderRace.open({ try await Self.hang("first", log) }, backup: { "backup" }, after: {}) == "backup")
        #expect(await log.events == ["first cancelled"])
    }

    @Test func `the backup opens at once when the first fails, and the first failure is reported when both do`() async throws {
        let wait: @Sendable () async throws -> Void = { try await Task.sleep(for: .seconds(3_600)) }
        #expect(try await ProviderRace.open({ throw Failed(name: "first") }, backup: { "backup" }, after: wait) == "backup")
        await #expect(throws: Failed(name: "first")) {
            try await ProviderRace.open({ () async throws -> String in throw Failed(name: "first") }, backup: { throw Failed(name: "backup") }, after: wait)
        }
        await #expect(throws: Failed(name: "only")) {
            try await ProviderRace.open({ () async throws -> String in throw Failed(name: "only") }, backup: nil, after: wait)
        }
    }

    @Test func `stopping cancels both providers`() async throws {
        let log = Log()
        let (started, start) = AsyncStream.makeStream(of: Void.self)
        let race = Task {
            try await ProviderRace.open(
                { try await Self.hang("first", log) }, backup: { start.yield(); return try await Self.hang("backup", log) }, after: {})
        }
        for await _ in started { break }
        race.cancel()
        await #expect(throws: CancellationError.self) { try await race.value }
        #expect(await log.events.sorted() == ["backup cancelled", "first cancelled"])
    }
}
