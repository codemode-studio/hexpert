import Contacts
import CoreServices
import Foundation

public enum MacIntegration: String, CaseIterable, Codable, CodingKeyRepresentable, Sendable {
    case finder, spotlight, contacts, mail, messages, shortcuts

    public var name: String { rawValue.capitalized }

    public var bundleIdentifier: String {
        switch self {
        case .finder: "com.apple.finder"
        case .spotlight: "com.apple.Spotlight"
        case .contacts: "com.apple.AddressBook"
        case .mail: "com.apple.mail"
        case .messages: "com.apple.MobileSMS"
        case .shortcuts: "com.apple.shortcuts"
        }
    }

    static let defaults = Dictionary(uniqueKeysWithValues: allCases.map { ($0, true) })
}

extension MacIntegration {
    public enum Access: Sendable, Equatable {
        case allowed, limited, notRequested, denied, restricted, appClosed
    }

    /// Checks existing access without launching an app or prompting for permission.
    @concurrent public func access() async -> Access? {
        switch self {
        case .contacts:
            switch CNContactStore.authorizationStatus(for: .contacts) {
            case .authorized: return .allowed
            case .limited: return .limited
            case .notDetermined: return .notRequested
            case .denied: return .denied
            case .restricted: return .restricted
            @unknown default: return nil
            }
        case .mail, .messages:
            let target = NSAppleEventDescriptor(bundleIdentifier: bundleIdentifier)
            let status = AEDeterminePermissionToAutomateTarget(target.aeDesc, typeWildCard, typeWildCard, false)
            switch Int(status) {
            case Int(noErr): return .allowed
            case errAEEventWouldRequireUserConsent: return .notRequested
            case errAEEventNotPermitted: return .denied
            case procNotFound: return .appClosed
            default: return nil
            }
        case .finder, .spotlight, .shortcuts: return nil
        }
    }
}
