import Foundation

public struct HexEngineError: LocalizedError, Equatable {
    public let message: String

    public init(message: String) {
        self.message = message
    }

    public var errorDescription: String? { message }
}

/// Hex's transcription engine, `hex service --embedded`: a child process that holds one speech model and turns
/// WAV audio into text over a loopback HTTP API. It exits when its stdin closes, so it never outlives Hexpert.
public actor HexEngine {
    public enum Progress: Sendable, Equatable {
        case downloading(fraction: Double)
        case verifying
        case loading
    }

    struct Endpoint: Equatable {
        let url: URL
        let token: String
        let pid: Int32
    }

    enum PrepareEvent: Equatable {
        case progress(Progress)
        case ready
    }

    public struct Model: Sendable, Equatable, Identifiable {
        public let id: String
        public let name: String
        public let installed: Bool
        public let downloadBytes: Int?
        public let languages: [String]
        public let detectsLanguage: Bool

        package func supports(_ code: String) -> Bool {
            code == "auto" ? detectsLanguage : languages.contains(code)
        }

        package static func preferred(for code: String, current: Model?, models: [Model]) -> Model? {
            if let current, current.supports(code) { return current }
            let compatible = models.filter { $0.supports(code) }
            return compatible.first(where: \.installed) ?? compatible.first
        }
    }

    public static let defaultModel = "parakeet_v3"
    /// What to offer for a model that takes any language, which the engine lists as "*".
    static let anyLanguage = ["en", "pt", "es", "fr", "de", "it", "nl", "pl", "uk", "ru", "ja", "ko", "zh", "hi", "ar"]

    private let lease: FileHandle?
    private let endpoint: Endpoint
    private let session: URLSession
    private let transport: @Sendable (URLRequest, Data) async throws -> (Data, URLResponse)
    private let sleep: @Sendable (Duration) async throws -> Void
    private let queueRetryTimeout: Duration
    private let queueRetryBaseDelay: Duration
    private let maxQueueRetries: Int
    private var transcribing = false
    private var waiting: [(id: UUID, continuation: CheckedContinuation<Void, Never>)] = []
    private var inFlight: (id: UUID, transfer: Task<(Data, URLResponse), any Error>)?
    private var uploadWaiters: [UUID: CheckedContinuation<(Data, URLResponse), any Error>] = [:]

    /// Starts the engine with its models and logs in `supportFolder`, and waits for its handshake.
    public init(executable: URL, supportFolder: URL, logURL: URL) async throws {
        let process = Process()
        process.executableURL = executable
        process.arguments = ["service", "--embedded"]
        process.environment = ProcessInfo.processInfo.environment.merging(
            ["HEX_APPLICATION_SUPPORT_DIR": supportFolder.path]) { _, new in new }
        let stdin = Pipe()
        let stdout = Pipe()
        process.standardInput = stdin
        process.standardOutput = stdout
        try FileManager.default.createDirectory(at: supportFolder, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: logURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        FileManager.default.createFile(atPath: logURL.path, contents: nil)
        process.standardError = try FileHandle(forWritingTo: logURL)
        try process.run()

        guard let handshake = await Self.firstLine(of: stdout.fileHandleForReading) else {
            try? stdin.fileHandleForWriting.close()
            throw HexEngineError(message: "Hex's engine stopped before it was ready. See \(logURL.path).")
        }
        let endpoint = try Self.endpoint(fromHandshake: handshake)
        guard endpoint.pid == process.processIdentifier else {
            process.terminate()
            throw HexEngineError(message: "Hex's engine reported a different process.")
        }
        let session = URLSession(configuration: .ephemeral)
        self.lease = stdin.fileHandleForWriting
        self.endpoint = endpoint
        self.session = session
        self.transport = { request, body in try await session.upload(for: request, from: body) }
        self.sleep = { try await Task.sleep(for: $0) }
        self.queueRetryTimeout = .seconds(30)
        self.queueRetryBaseDelay = .milliseconds(100)
        self.maxQueueRetries = 120
    }

    init(
        endpoint: Endpoint = Endpoint(url: URL(string: "http://127.0.0.1:1")!, token: "test", pid: 1),
        queueRetryTimeout: Duration = .seconds(30),
        queueRetryBaseDelay: Duration = .milliseconds(100),
        maxQueueRetries: Int = 120,
        sleep: @escaping @Sendable (Duration) async throws -> Void = { try await Task.sleep(for: $0) },
        transport: @escaping @Sendable (URLRequest, Data) async throws -> (Data, URLResponse)
    ) {
        self.lease = nil
        self.endpoint = endpoint
        self.session = URLSession(configuration: .ephemeral)
        self.queueRetryTimeout = queueRetryTimeout
        self.queueRetryBaseDelay = queueRetryBaseDelay
        self.maxQueueRetries = maxQueueRetries
        self.sleep = sleep
        self.transport = transport
    }

    deinit {
        try? lease?.close()
    }

    /// Downloads the model if needed and loads it, reporting progress on the way.
    public func prepare(model: String = defaultModel, language: String = "auto", progress: @Sendable (Progress) -> Void = { _ in }) async throws {
        let (bytes, response) = try await session.bytes(for: request("/models/\(model)/prepare?language=\(language)", method: "POST"))
        try await Self.check(response, body: { try await Data(bytes.reduce(into: []) { $0.append($1) }) })
        for try await line in bytes.lines where line.hasPrefix("data:") {
            switch try Self.prepareEvent(from: String(line.dropFirst(5))) {
            case .progress(let step): progress(step)
            case .ready: return
            }
        }
        throw HexEngineError(message: "Hex's engine stopped loading the model without saying why.")
    }

    /// The models the engine can download or already has.
    public func models() async throws -> [Model] {
        let (data, response) = try await session.data(for: request("/models", method: "GET"))
        try await Self.check(response, body: { data })
        return try Self.models(from: data)
    }

    package func transcribe(samples: [Float], model: String, language: String, optional: Bool = false) async throws -> String {
        try Task.checkCancellation()
        let text = try await transcribe(WAV.encode(samples), model: model, language: language, optional: optional)
        return Self.latinized(text, languages: Locale.preferredLanguages + [language])
    }

    /// Parakeet picks its own language, and can write a short English word like "stop" in Cyrillic. For someone whose
    /// languages all use the Latin alphabet, spell it back in that alphabet.
    static func latinized(_ text: String, languages: [String]) -> String {
        let latinOnly = languages.allSatisfy { $0 == "auto" || Locale.Language(identifier: $0).script == .latin }
        guard latinOnly, text.range(of: #"[\p{L}&&\P{Latin}]"#, options: .regularExpression) != nil else { return text }
        return text.applyingTransform(.toLatin, reverse: false) ?? text
    }

    /// Transcribes one WAV recording with a prepared model. Serializes calls so Hex's small HTTP queue never overflows.
    public func transcribe(
        _ wav: Data, model: String = defaultModel, language: String = "auto", timeout: TimeInterval = 600, optional: Bool = false
    ) async throws -> String {
        if optional {
            if transcribing || inFlight != nil { return "" }
            try Task.checkCancellation()
            transcribing = true
        } else {
            try await acquireTurn()
        }
        defer { releaseTurn() }

        let requestTimeout = optional ? min(timeout, 15) : timeout
        let queueDeadline = ContinuousClock.now + min(queueRetryTimeout, .seconds(max(0, timeout)))
        var networkRetries = 0
        var queueRetries = 0
        while true {
            let data: Data, response: URLResponse
            do {
                (data, response) = try await performUpload(wav, model: model, language: language, timeout: requestTimeout)
            } catch let error as URLError where error.code == .networkConnectionLost && networkRetries < 2 {
                // URLSession can reuse a keep-alive connection the engine just closed. Transcribing again is harmless.
                networkRetries += 1
                continue
            }
            do {
                try await Self.check(response, body: { data })
                return try Self.transcript(from: data)
            } catch let error as HexEngineError where error.message.localizedCaseInsensitiveContains("queue-full") {
                if optional { return "" }
                guard queueRetries < maxQueueRetries, ContinuousClock.now < queueDeadline else { throw error }
                queueRetries += 1
                let delay = Self.retryDelay(base: queueRetryBaseDelay, attempt: queueRetries)
                if delay > .zero {
                    try await sleep(delay)
                }
            }
        }
    }

    private static func retryDelay(base: Duration, attempt: Int) -> Duration {
        guard base > .zero else { return .zero }
        let cap = (base * 5) / 2
        let scaled = base + (base / 2) * max(0, attempt - 1)
        return min(scaled, cap)
    }

    private func acquireTurn() async throws {
        while transcribing || inFlight != nil {
            try Task.checkCancellation()
            let id = UUID()
            await withTaskCancellationHandler {
                await withCheckedContinuation { continuation in
                    if Task.isCancelled || (!transcribing && inFlight == nil) {
                        continuation.resume()
                    } else {
                        waiting.append((id, continuation))
                    }
                }
            } onCancel: {
                Task { await self.cancelWaiter(id) }
            }
        }
        if Task.isCancelled {
            wakeNextWaiter()
            throw CancellationError()
        }
        transcribing = true
    }

    private func cancelWaiter(_ id: UUID) {
        if let index = waiting.firstIndex(where: { $0.id == id }) {
            waiting.remove(at: index).continuation.resume()
        }
    }

    private func releaseTurn() {
        transcribing = false
        wakeNextWaiter()
    }

    private func wakeNextWaiter() {
        guard !transcribing, inFlight == nil, !waiting.isEmpty else { return }
        waiting.removeFirst().continuation.resume()
    }

    /// Runs the HTTP upload independently so cancelling a speculative caller returns immediately
    /// while keeping Hex's single-worker slot reserved until the embedded engine finishes.
    private func performUpload(_ wav: Data, model: String, language: String, timeout: TimeInterval) async throws -> (Data, URLResponse) {
        try Task.checkCancellation()
        var req = request("/transcriptions?model=\(model)&language=\(language)", method: "POST")
        req.timeoutInterval = timeout
        req.setValue("audio/wav", forHTTPHeaderField: "Content-Type")
        let uploadRequest = req
        let transport = self.transport
        let flightID = UUID()
        let waiterID = UUID()
        let transfer = Task<(Data, URLResponse), any Error> {
            try await transport(uploadRequest, wav)
        }
        inFlight = (flightID, transfer)
        Task {
            let result = await transfer.result
            self.finishUpload(flightID: flightID, waiterID: waiterID, result: result)
        }
        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                if Task.isCancelled {
                    continuation.resume(throwing: CancellationError())
                } else {
                    uploadWaiters[waiterID] = continuation
                }
            }
        } onCancel: {
            Task { await self.cancelUpload(waiterID: waiterID) }
        }
    }

    private func finishUpload(flightID: UUID, waiterID: UUID, result: Result<(Data, URLResponse), any Error>) {
        if inFlight?.id == flightID {
            inFlight = nil
            wakeNextWaiter()
        }
        uploadWaiters.removeValue(forKey: waiterID)?.resume(with: result)
    }

    private func cancelUpload(waiterID: UUID) {
        uploadWaiters.removeValue(forKey: waiterID)?.resume(throwing: CancellationError())
    }

    /// Returns the first line, then keeps reading so the engine never blocks on a full pipe.
    private static func firstLine(of output: FileHandle) async -> String? {
        // FileHandle.bytes reads every handle in turn, so a second engine would wait for the first one to exit.
        let chunks = AsyncStream<Data> { continuation in
            output.readabilityHandler = { _ in
                let data = output.availableData
                if data.isEmpty {
                    output.readabilityHandler = nil
                    continuation.finish()
                } else {
                    continuation.yield(data)
                }
            }
        }
        var received = Data()
        for await chunk in chunks {
            received.append(chunk)
            if let newline = received.firstIndex(of: 0x0A) { return String(decoding: received[..<newline], as: UTF8.self) }
        }
        return nil
    }

    public func stop() {
        try? lease?.close()
        inFlight?.transfer.cancel()
    }

    private func request(_ path: String, method: String) -> URLRequest {
        var request = URLRequest(url: URL(string: path, relativeTo: endpoint.url) ?? endpoint.url)
        request.httpMethod = method
        request.setValue("Bearer \(endpoint.token)", forHTTPHeaderField: "Authorization")
        request.timeoutInterval = 600
        return request
    }

    static func endpoint(fromHandshake line: String) throws -> Endpoint {
        let value = try? JSONValue.decode(Data(line.utf8))
        guard let value, value["type"]?.stringValue == "ready", let url = value["url"]?.stringValue.flatMap(URL.init(string:)),
            let token = value["token"]?.stringValue, case .number(let pid) = value["pid"]
        else { throw HexEngineError(message: "Hex's engine started with a handshake Hexpert can't read.") }
        return Endpoint(url: url, token: token, pid: Int32(pid))
    }

    static func prepareEvent(from data: String) throws -> PrepareEvent {
        let event = try JSONValue.decode(Data(data.utf8))
        switch event["type"]?.stringValue {
        case "downloading":
            guard case .number(let done) = event["downloadedBytes"], case .number(let total) = event["totalBytes"] else { break }
            return .progress(.downloading(fraction: total > 0 ? done / total : 0))
        case "verifying": return .progress(.verifying)
        case "loading": return .progress(.loading)
        case "ok": return .ready
        case "error":
            throw HexEngineError(message: event["error"]?["message"]?.stringValue ?? "Hex's engine couldn't load the model.")
        default: break
        }
        throw HexEngineError(message: "Hex's engine sent a model update Hexpert can't read.")
    }

    static func models(from data: Data) throws -> [Model] {
        guard let list = (try? JSONValue.decode(data))?.arrayValue else {
            throw HexEngineError(message: "Hex's engine sent a model list Hexpert can't read.")
        }
        return list.compactMap { model in
            guard let id = model["id"]?.stringValue, let name = model["name"]?.stringValue else { return nil }
            let bytes: Int? = if case .number(let bytes) = model["downloadBytes"] { Int(bytes) } else { nil }
            let languages = (model["languages"]?.arrayValue ?? []).compactMap(\.stringValue).filter { $0 != "auto" }
            return Model(
                id: id, name: name, installed: model["installed"]?.boolValue == true, downloadBytes: bytes,
                languages: languages.contains("*") ? anyLanguage : languages,
                detectsLanguage: model["supportsLanguageDetection"]?.boolValue == true)
        }
    }

    static func transcript(from data: Data) throws -> String {
        guard let text = (try? JSONValue.decode(data))?["transcript"]?.stringValue else {
            throw HexEngineError(message: "Hex's engine sent a transcription Hexpert can't read.")
        }
        return text.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private static func check(_ response: URLResponse, body: () async throws -> Data) async throws {
        guard let status = (response as? HTTPURLResponse)?.statusCode, !(200..<300).contains(status) else { return }
        let code = (try? JSONValue.decode(await body()))?["code"]?.stringValue
        throw HexEngineError(message: "Hex's engine refused the request: \(code ?? "HTTP \(status)").")
    }
}

package struct SpeechPreview: Sendable {
    private let count: Int
    private let threshold: Float
    private let task: Task<String, any Error>

    package init?(samples: [Float], transcribe: @escaping @Sendable ([Float]) async throws -> String) {
        guard samples.count >= WAV.sampleRate / 2 else { return nil }
        let peak = samples.reduce(Float(0)) { max($0, abs($1)) }
        guard peak > 0.015 else { return nil }
        let quietThreshold = max(0.004, min(0.012, peak * 0.12))
        guard Self.quiet(samples.suffix(WAV.sampleRate / 5), threshold: quietThreshold) else { return nil }
        count = samples.count
        threshold = quietThreshold
        task = Task { try await transcribe(samples) }
    }

    /// Checks RMS energy rather than single-sample peak so ambient microphone floor doesn't block previews.
    private static func quiet(_ audio: ArraySlice<Float>, threshold: Float) -> Bool {
        guard !audio.isEmpty else { return true }
        var sum: Float = 0
        for sample in audio { sum += sample * sample }
        return (sum / Float(audio.count)).squareRoot() < threshold
    }

    package func result(for samples: [Float]) async -> String? {
        // The embedded helper can reject a second transcription while the first is running.
        let text = await withTaskCancellationHandler {
            try? await task.value
        } onCancel: { task.cancel() }
        guard samples.count >= count, Self.quiet(samples[count...], threshold: threshold), let text, !text.isEmpty else { return nil }
        return text
    }

    package func cancel() { task.cancel() }
}

/// 16 kHz mono 16-bit PCM, the format Hex's engine reads.
public enum WAV {
    public static let sampleRate = 16_000

    static func header(samples: Int) -> Data {
        var data = Data(capacity: 44)
        func append<T: FixedWidthInteger>(_ value: T) { withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) } }
        let bytes = UInt32(samples * 2)
        data.append(contentsOf: Array("RIFF".utf8)); append(36 + bytes)
        data.append(contentsOf: Array("WAVEfmt ".utf8)); append(UInt32(16)); append(UInt16(1)); append(UInt16(1))
        append(UInt32(sampleRate)); append(UInt32(sampleRate * 2)); append(UInt16(2)); append(UInt16(16))
        data.append(contentsOf: Array("data".utf8)); append(bytes)
        return data
    }

    static func pcm(_ samples: [Float]) -> Data {
        var data = Data(count: samples.count * 2)
        data.withUnsafeMutableBytes { bytes in
            let pcm = bytes.bindMemory(to: Int16.self)
            for (index, sample) in samples.enumerated() {
                pcm[index] = Int16(sample.isFinite ? max(-1, min(1, sample)) * Float(Int16.max) : 0).littleEndian
            }
        }
        return data
    }

    public static func encode(_ samples: [Float]) -> Data {
        header(samples: samples.count) + pcm(samples)
    }
}
