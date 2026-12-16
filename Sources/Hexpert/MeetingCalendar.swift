import EventKit
import HexpertCore

actor MeetingCalendar {
    private let store = EKEventStore()

    func events(at now: Date) async throws -> [UpcomingMeeting] {
        switch EKEventStore.authorizationStatus(for: .event) {
        case .fullAccess: break
        case .notDetermined:
            guard try await store.requestFullAccessToEvents() else { throw Self.denied }
        default: throw Self.denied
        }
        try Task.checkCancellation()
        let range = store.predicateForEvents(
            withStart: now.addingTimeInterval(-120), end: now.addingTimeInterval(75), calendars: nil)
        return store.events(matching: range).compactMap { event in
            guard !event.isAllDay, event.status != .canceled, let start = event.startDate, let end = event.endDate,
                start > now.addingTimeInterval(-120), end > now,
                event.attendees?.contains(where: { $0.isCurrentUser && $0.participantStatus == .declined }) != true
            else { return nil }
            return UpcomingMeeting(
                title: event.title, start: start, end: end,
                fields: [event.url?.absoluteString, event.location, event.notes])
        }
    }

    private static let denied = HexEngineError(message: "Allow Calendar access in System Settings to see upcoming calls.")
}
