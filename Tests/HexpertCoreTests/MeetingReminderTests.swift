import Foundation
import Testing

@testable import HexpertCore

struct MeetingReminderTests {
    private let now = Date(timeIntervalSince1970: 10_000)
    private let link = "https://meet.google.com/abc-defg-hij"

    @Test(arguments: [
        ("https://us02web.zoom.us/j/12345?pwd=test", "Zoom"),
        ("https://meet.google.com/abc-defg-hij?authuser=1", "Google Meet"),
        ("https://teams.microsoft.com/l/meetup-join/19%3ameeting_abc/0?context=abc", "Microsoft Teams"),
        ("https://teams.cloud.microsoft/meet/30004", "Microsoft Teams"),
        ("https://demo.webex.com/meet/team", "Webex"),
        ("https://app.slack.com/huddle/T000/C000", "Slack Huddle"),
        ("https://facetime.apple.com/join#v=1&p=abc", "FaceTime"),
    ])
    func `the first valid invitation link wins and its passcode survives`(link: String, provider: String) throws {
        let call = try #require(UpcomingMeeting(
            title: "Project sync", start: now, end: now + 600, fields: ["https://example.com", nil, "Join here (\(link))."]))
        #expect(call.provider == provider)
        #expect(call.url.absoluteString == link)
    }

    @Test(arguments: [
        "https://meet.google.com/new", "https://meet.google.com/", "https://zoom.us/pricing", "https://zoom.us.other.com/j/123",
        "https://zoom.us@evil.example/j/123", "https://notzoom.us/j/123", "file:///etc/passwd", "zoommtg://zoom.us/j/123",
        "https://user@zoom.us/j/123", "https://zoom.us:8443/j/123", "http://meet.google.com/abc-defg-hij",
    ])
    func `unrelated links and deceptive meeting domains are not join actions`(link: String) {
        #expect(UpcomingMeeting(title: nil, start: now, end: now + 60, fields: [link]) == nil)
    }

    @Test func `reminders appear a minute early, expire, and dismiss only this occurrence`() throws {
        let call = try #require(UpcomingMeeting(title: "Team", start: now + 60, end: now + 3600, fields: [link]))
        let duplicate = try #require(UpcomingMeeting(title: "Team", start: now + 60, end: now + 3600, fields: [link + "?authuser=1"]))
        let next = try #require(UpcomingMeeting(title: "Next", start: now + 120, end: now + 600, fields: [link]))
        var reminders = MeetingReminders()
        #expect(reminders.next(in: [call], at: now - 1) == nil)
        #expect(reminders.next(in: [next, call], at: now) == call)
        #expect(reminders.next(in: [], at: now) == nil)
        reminders.dismiss(call)
        #expect(reminders.next(in: [call, duplicate], at: now + 5) == nil)
        #expect(reminders.next(in: [call, next], at: now + 60) == next)
        #expect(reminders.next(in: [next], at: now + 240) == nil)
        let short = try #require(UpcomingMeeting(title: nil, start: now + 260, end: now + 290, fields: [link]))
        #expect(reminders.next(in: [short], at: now + 290) == nil)
    }
}
