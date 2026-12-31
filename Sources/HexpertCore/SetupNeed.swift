/// Something a feature the user turned on still needs before it works.
package enum SetupNeed: CaseIterable, Sendable {
    case microphone, speechModel, provider, accessibility, screenRecording, calendar

    package struct Granted: Equatable, Sendable {
        package var microphone = false
        package var speechModel = false
        package var localModel = false
        package var accessibility = false
        package var screenRecording = false
        package var calendar = false

        package init() {}
    }

    package static func missing(in config: OverlayConfig, granted: Granted) -> [SetupNeed] {
        allCases.filter { need in
            switch need {
            case .microphone: !granted.microphone
            case .speechModel: !granted.speechModel
            case .provider: !config.agents.contains(where: \.enabled) && !(config.localRouting && granted.localModel)
            case .accessibility: (config.computerUse.enabled || config.annotations) && !granted.accessibility
            case .screenRecording: (config.computerUse.enabled || config.annotations || config.repliesAvoidContent) && !granted.screenRecording
            case .calendar: config.meetingsEnabled && config.meetingReminders && !granted.calendar
            }
        }
    }
}
