import AppKit
import HexpertCore
import os

// Setting a CGEvent's global location resets its window-local location for events posted to a different process.
@_silgen_name("CGEventSetWindowLocation")
private func setWindowLocation(_ event: CGEvent, _ location: CGPoint)

@MainActor enum WindowPointer {
    static func begin(_ window: ComputerWindow, size: CGSize, at start: CGPoint) throws -> PointerContact {
        guard let frame = visibleBounds(of: window), let primary = NSScreen.screens.first,
            frame.width > 0, frame.height > 0, size.width > 0, size.height > 0,
            abs(size.width * frame.height - size.height * frame.width) <= max(frame.width, frame.height) * 2,
            let app = NSRunningApplication(processIdentifier: window.pid),
            app.bundleIdentifier == window.bundleID, ComputerUseSettings.canAdd(window.bundleID),
            AXIsProcessTrusted(), CGPreflightScreenCaptureAccess()
        else {
            Logger(subsystem: "dev.donnes.hexpert", category: "computer").error("""
                Stroke refused: window at \(String(describing: visibleBounds(of: window)), privacy: .public), \
                capture \(String(describing: size), privacy: .public)
                """)
            throw DesktopBlock.changed
        }
        let number = Int(window.id)
        let height = primary.frame.maxY
        func events(_ type: NSEvent.EventType, at point: CGPoint) throws -> (input: CGEvent, up: CGEvent) {
            let local = CGPoint(x: point.x * frame.width / size.width, y: point.y * frame.height / size.height)
            let global = CGPoint(x: frame.minX + local.x, y: frame.minY + local.y)
            guard !app.isTerminated, app.isActive, visibleBounds(of: window) == frame,
                NSWindow.windowNumber(at: CGPoint(x: global.x, y: height - global.y), belowWindowWithWindowNumber: 0) == number
            else { throw DesktopBlock.needsForeground }
            guard let event = NSEvent.mouseEvent(
                with: type, location: CGPoint(x: local.x, y: frame.height - local.y), modifierFlags: [],
                timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: number, context: nil,
                eventNumber: 1, clickCount: 1, pressure: 1
            )?.cgEvent else { throw DesktopBlock.changed }
            event.location = global
            setWindowLocation(event, local)
            event.setIntegerValueField(.mouseEventWindowUnderMousePointer, value: Int64(number))
            event.setIntegerValueField(.mouseEventWindowUnderMousePointerThatCanHandleThisEvent, value: Int64(number))
            guard let up = event.copy() else { throw DesktopBlock.changed }
            up.type = .leftMouseUp
            up.setDoubleValueField(.mouseEventPressure, value: 0)
            return (event, up)
        }

        let first = try events(.leftMouseDown, at: start)
        var up = first.up
        first.input.postToPid(window.pid)
        return PointerContact(drag: { point in
            let next = try events(.leftMouseDragged, at: point)
            up = next.up
            next.input.postToPid(window.pid)
        }, lift: {
            guard !app.isTerminated else { return }
            up.timestamp = DispatchTime.now().uptimeNanoseconds
            up.postToPid(window.pid)
        })
    }

    static func visibleBounds(of window: ComputerWindow) -> CGRect? {
        guard let info = CGWindowListCopyWindowInfo(.optionIncludingWindow, window.id) as? [[String: Any]],
            let item = info.first, item[kCGWindowIsOnscreen as String] as? Bool == true,
            item[kCGWindowOwnerPID as String] as? pid_t == window.pid,
            let bounds = item[kCGWindowBounds as String] as? NSDictionary else { return nil }
        return CGRect(dictionaryRepresentation: bounds)
    }
}
