import Foundation

public struct UpcomingMeeting: Identifiable, Equatable, Sendable {
    public struct ID: Hashable, Sendable {
        let start: Date
        let host: String
        let path: String
    }

    public let id: ID
    public let title: String
    public let start: Date
    public let end: Date
    public let url: URL
    public let provider: String

    public init?(title: String?, start: Date, end: Date, fields: [String?]) {
        guard end > start else { return nil }
        for field in fields.compactMap({ $0 }) {
            for match in field.prefix(16_384).matches(of: /https:\/\/[^\s<>"'()\[\]{}|]+/.ignoresCase()) {
                let text = String(match.output).trimmingCharacters(in: CharacterSet(charactersIn: ".,;:!?"))
                guard let url = URL(string: text, encodingInvalidCharacters: false),
                    let host = url.host()?.lowercased(), url.user == nil, url.password == nil, url.port == nil || url.port == 443,
                    let provider = Self.provider(host: host, path: url.path().lowercased())
                else { continue }
                id = ID(start: start, host: host, path: url.path())
                let name = title?.split(whereSeparator: \.isWhitespace).joined(separator: " ") ?? ""
                self.title = name.isEmpty ? "Meeting" : name
                self.start = start
                self.end = end
                self.url = url
                self.provider = provider
                return
            }
        }
        return nil
    }

    private static func provider(host: String, path: String) -> String? {
        func domain(_ name: String) -> Bool { host == name || host.hasSuffix("." + name) }
        func prefix(_ name: String) -> Bool { path.hasPrefix(name) && path.count > name.count }
        if host == "meet.google.com", path.wholeMatch(of: /\/[a-z]{3}-[a-z]{4}-[a-z]{3}\/?/) != nil || prefix("/lookup/") {
            return "Google Meet"
        }
        if domain("zoom.us") || domain("zoomgov.com"), ["/j/", "/my/", "/w/", "/s/"].contains(where: prefix) {
            return "Zoom"
        }
        if domain("teams.microsoft.com") || domain("teams.cloud.microsoft") || domain("teams.live.com"),
            prefix("/l/meetup-join/") || prefix("/meet/") { return "Microsoft Teams" }
        if domain("webex.com"), prefix("/meet/") || prefix("/join/") || path.hasSuffix("/j.php") || path.contains("/wbxmjs/joinservice/") {
            return "Webex"
        }
        if domain("slack.com"), prefix("/huddle/") { return "Slack Huddle" }
        if host == "facetime.apple.com", path == "/join" { return "FaceTime" }
        return nil
    }

    public func isDue(at now: Date) -> Bool {
        now >= start.addingTimeInterval(-60) && now < min(end, start.addingTimeInterval(120))
    }
}

public struct MeetingReminders: Sendable {
    private var dismissed: [UpcomingMeeting.ID: Date] = [:]

    public init() {}

    public mutating func next(in meetings: [UpcomingMeeting], at now: Date) -> UpcomingMeeting? {
        dismissed = dismissed.filter { $0.value > now }
        return meetings.filter { $0.isDue(at: now) && dismissed[$0.id] == nil }.min { $0.start < $1.start }
    }

    public mutating func dismiss(_ meeting: UpcomingMeeting) {
        dismissed[meeting.id] = meeting.end
    }
}
