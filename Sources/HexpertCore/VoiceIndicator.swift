/// What the island says while someone talks. It stays put through short pauses until their request is understood,
/// so the speech engine's own steps don't show as flicker.
package struct VoiceIndicator: Sendable {
    package enum Phase: Sendable { case hidden, listening, transcribing }

    package private(set) var phase = Phase.hidden
    private var quietSince: ContinuousClock.Instant?
    private var settledSince: ContinuousClock.Instant?

    /// How long transcription runs after someone stops talking before it's worth naming.
    private static let slowTranscription = Duration.seconds(1)
    /// How long to stay once the words are settled, since people often go on after a breath.
    private static let linger = Duration.milliseconds(800)

    package init() {}

    /// `deciding` is true while heard words still wait for the rest or for a decision. `acting` is true once Hexpert
    /// carries out something itself, which shows at once.
    package mutating func update(
        speaking: Bool, transcribing: Bool, deciding: Bool, acting: Bool, at now: ContinuousClock.Instant = .now
    ) {
        if speaking {
            self = Self()
            phase = .listening
            return
        }
        guard phase != .hidden else { return }
        let quiet = quietSince ?? now
        quietSince = quiet
        if transcribing || deciding {
            settledSince = nil
            if transcribing, now - quiet >= Self.slowTranscription { phase = .transcribing }
            return
        }
        let settled = settledSince ?? now
        settledSince = settled
        if acting || now - settled >= Self.linger { self = Self() }
    }
}
