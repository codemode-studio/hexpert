/// Counts how long a finished reply has been up while the user is at the computer.
package struct ReadingTime: Equatable {
    private let needed: Duration
    private var since: ContinuousClock.Instant?
    private var protectsFromClicks: Bool

    package init(
        needed: Duration, away: Bool, unpromptedAt: ContinuousClock.Instant? = nil, now: ContinuousClock.Instant = .now
    ) {
        self.needed = needed
        since = away ? nil : unpromptedAt ?? now
        protectsFromClicks = away || unpromptedAt != nil
    }

    package mutating func update(away: Bool, now: ContinuousClock.Instant = .now) {
        if away {
            since = nil
            protectsFromClicks = true
        } else if since == nil {
            since = now
        }
    }

    package func hasPassed(now: ContinuousClock.Instant = .now) -> Bool {
        since.map { now - $0 >= needed } ?? false
    }

    /// The click that brings the user back is usually meant for another app, not for a reply they haven't seen.
    package func survivesClick(now: ContinuousClock.Instant = .now) -> Bool {
        protectsFromClicks && !hasPassed(now: now)
    }
}
