import AVFoundation

/// Plays Hexpert's short sounds on its own thread. The first sound waits for a macOS audio service that can take
/// minutes to answer, which would freeze the app if it played on the main thread.
actor Chimes {
    nonisolated enum Sound: String {
        case listening = "minimal-on"
        case stopped = "minimal-off"
        case question
    }

    private let queue = DispatchSerialQueue(label: "dev.donnes.hexpert.chimes", qos: .userInitiated)
    nonisolated var unownedExecutor: UnownedSerialExecutor { queue.asUnownedSerialExecutor() }
    private var player: AVAudioPlayer?

    nonisolated func play(_ sound: Sound) {
        let asked = ContinuousClock.now
        Task { await play(sound, asked: asked) }
    }

    /// Replaces the sound that's playing, and skips one that would come too late to make sense.
    private func play(_ sound: Sound, asked: ContinuousClock.Instant) {
        guard .now - asked < .seconds(1), let url = Bundle.main.url(forResource: sound.rawValue, withExtension: "wav"),
            let next = try? AVAudioPlayer(contentsOf: url)
        else { return }
        next.prepareToPlay()
        guard .now - asked < .seconds(1) else { return }
        player?.stop()
        player = next
        next.play()
    }
}
