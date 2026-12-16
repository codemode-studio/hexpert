import AppKit
import Carbon.HIToolbox
import HexpertCore

/// A global shortcut through Carbon's hot key API, which needs no Accessibility permission.
final class HotKey {
    private struct Registration {
        let keyCode: UInt32
        let modifiers: UInt32
        let pressed: () -> Void
        let released: (() -> Void)?
        var ref: EventHotKeyRef?
    }

    private(set) static var suspended = false
    private(set) static var suspendGeneration = 0
    private static var registrations: [UInt32: Registration] = [:]
    private static var handlerRef: EventHandlerRef?
    private static var nextID: UInt32 = 1

    private let id: UInt32

    init(keyCode: Int, modifiers: Int, action: @escaping () -> Void, released: (() -> Void)? = nil) {
        Self.installHandler()
        id = Self.nextID
        Self.nextID += 1
        Self.registrations[id] = Registration(keyCode: UInt32(keyCode), modifiers: UInt32(modifiers), pressed: action, released: released)
        Self.register(id)
    }

    isolated deinit {
        if let ref = Self.registrations[id]?.ref { UnregisterEventHotKey(ref) }
        Self.registrations[id] = nil
    }

    /// Lets every Hexpert shortcut reach the app as an ordinary key press, so one can be recorded as a new shortcut.
    static func suspendAll() {
        suspended = true
        suspendGeneration += 1
        for id in registrations.keys {
            if let ref = registrations[id]?.ref { UnregisterEventHotKey(ref) }
            registrations[id]?.ref = nil
        }
    }

    static func resumeAll() {
        suspended = false
        for id in registrations.keys where registrations[id]?.ref == nil { register(id) }
    }

    private static func register(_ id: UInt32) {
        guard let registration = registrations[id] else { return }
        var ref: EventHotKeyRef?
        RegisterEventHotKey(
            registration.keyCode, registration.modifiers, EventHotKeyID(signature: OSType(0x4858_4F56), id: id),
            GetApplicationEventTarget(), 0, &ref
        )
        registrations[id]?.ref = ref
    }

    private static func installHandler() {
        guard handlerRef == nil else { return }
        var eventTypes = [
            EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed)),
            EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyReleased)),
        ]
        InstallEventHandler(
            GetApplicationEventTarget(),
            { _, event, _ in
                var hotKeyID = EventHotKeyID()
                GetEventParameter(
                    event, EventParamName(kEventParamDirectObject), EventParamType(typeEventHotKeyID), nil,
                    MemoryLayout<EventHotKeyID>.size, nil, &hotKeyID)
                let pressed = GetEventKind(event) == UInt32(kEventHotKeyPressed)
                // Carbon delivers hot key events on the main thread.
                MainActor.assumeIsolated {
                    guard let registration = HotKey.registrations[hotKeyID.id] else { return }
                    if pressed { registration.pressed() } else { registration.released?() }
                }
                return noErr
            },
            eventTypes.count, &eventTypes, nil, &handlerRef
        )
    }
}
