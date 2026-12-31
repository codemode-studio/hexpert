import AppKit
import ApplicationServices
import HexpertCore

// Maps an AXUIElement window to its WindowServer CGWindowID without needing Screen Recording titles.
@_silgen_name("_AXUIElementGetWindow")
nonisolated private func _AXUIElementGetWindow(_ element: AXUIElement, _ outWindow: UnsafeMutablePointer<CGWindowID>) -> AXError

enum ComputerAccess: String, CaseIterable, LocalizedError {
    case accessibility = "Accessibility"
    case recording = "Screen Recording"

    static let helper = Bundle.main.bundleURL.appending(path: "Contents/Helpers/cua-driver")

    nonisolated var errorDescription: String? {
        "Allow \(rawValue) for Hexpert in Settings › Mac Control."
    }

    var granted: Bool {
        switch self {
        case .accessibility: AXIsProcessTrusted()
        case .recording: CGPreflightScreenCaptureAccess()
        }
    }

    func request() {
        switch self {
        case .accessibility:
            _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
        case .recording: _ = CGRequestScreenCaptureAccess()
        }
    }

    func openSettings() {
        let pane = self == .accessibility ? "Accessibility" : "ScreenCapture"
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_\(pane)") {
            NSWorkspace.shared.open(url)
        }
    }

    static func focused(for settings: ComputerUseSettings) -> Task<ComputerWindow?, Never>? {
        guard let app = NSWorkspace.shared.frontmostApplication, let id = app.bundleIdentifier,
            settings.allows(id) else { return nil }
        let pid = app.processIdentifier
        return Task {
            let window = try? await windows(in: [id], screenshot: false).first { $0.pid == pid }
            guard !Task.isCancelled, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
            return window
        }
    }

    static func focused(in allowed: [String]) -> Task<ComputerWindow?, Never>? {
        guard let app = NSWorkspace.shared.frontmostApplication, let id = app.bundleIdentifier,
            allowed.contains(id), ComputerUseSettings.canAdd(id) else { return nil }
        let pid = app.processIdentifier
        return Task {
            let window = try? await windows(in: [id], screenshot: false).first { $0.pid == pid }
            guard !Task.isCancelled, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
            return window
        }
    }

    /// The screen frame of the element that has keyboard focus in an app, such as the text box someone just dictated into.
    nonisolated static func focusedFrame(pid: pid_t) -> CGRect? {
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.3)
        var focused: AnyObject?
        guard AXUIElementCopyAttributeValue(app, kAXFocusedUIElementAttribute as CFString, &focused) == .success,
            let focused, CFGetTypeID(focused) == AXUIElementGetTypeID()
        else { return nil }
        let element = unsafeDowncast(focused, to: AXUIElement.self)
        var position = CGPoint.zero
        var size = CGSize.zero
        var value: AnyObject?
        guard AXUIElementCopyAttributeValue(element, kAXPositionAttribute as CFString, &value) == .success, let value,
            AXValueGetValue(unsafeDowncast(value, to: AXValue.self), .cgPoint, &position)
        else { return nil }
        var sizeValue: AnyObject?
        guard AXUIElementCopyAttributeValue(element, kAXSizeAttribute as CFString, &sizeValue) == .success, let sizeValue,
            AXValueGetValue(unsafeDowncast(sizeValue, to: AXValue.self), .cgSize, &size)
        else { return nil }
        return CGRect(origin: position, size: size)
    }

    nonisolated static func openWindowTitles(for settings: ComputerUseSettings) -> [String] {
        guard CGPreflightScreenCaptureAccess() else { return [] }
        var allowedPIDs: Set<pid_t> = []
        for app in NSWorkspace.shared.runningApplications {
            guard let id = app.bundleIdentifier, settings.allows(id), id != Bundle.main.bundleIdentifier,
                app.activationPolicy == .regular, !app.isTerminated, app.processIdentifier != getpid()
            else { continue }
            allowedPIDs.insert(app.processIdentifier)
        }
        guard !allowedPIDs.isEmpty, let rawWindows = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
        else { return [] }
        let displays = activeDisplayBounds()
        var titles: [String] = []
        for item in rawWindows {
            guard let pid = item[kCGWindowOwnerPID as String] as? pid_t, allowedPIDs.contains(pid),
                visibleBounds(from: item, displays: displays) != nil,
                let title = (item[kCGWindowName as String] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
                !title.isEmpty
            else { continue }
            titles.append(title)
        }
        return titles
    }

    nonisolated static func hasOnScreenWindow(pid: pid_t) -> Bool {
        guard let rawWindows = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
        else { return false }
        let displays = activeDisplayBounds()
        return rawWindows.contains { item in
            guard item[kCGWindowOwnerPID as String] as? pid_t == pid else { return false }
            return visibleBounds(from: item, displays: displays) != nil
        }
    }

    /// A window with its title as it is now, also when it's minimized or on another desktop. Nil once it's closed.
    static func latest(_ window: ComputerWindow) -> ComputerWindow? {
        guard let app = NSRunningApplication(processIdentifier: window.pid), app.bundleIdentifier == window.bundleID, !app.isTerminated,
            let item = (CGWindowListCopyWindowInfo([.optionIncludingWindow], window.id) as? [[String: Any]])?.first,
            item[kCGWindowOwnerPID as String] as? pid_t == window.pid
        else { return nil }
        if app.buildsAccessibilityOnRequest { app.requestAccessibilityTree() }
        return window.retitled(item[kCGWindowName as String] as? String ?? window.title)
    }

    @concurrent static func windows(for settings: ComputerUseSettings, screenshot: Bool) async throws -> [ComputerWindow] {
        try await listWindows(screenshot: screenshot) { settings.allows($0) }
    }

    @concurrent static func windows(in allowed: [String], screenshot: Bool) async throws -> [ComputerWindow] {
        let ids = Set(allowed.filter(ComputerUseSettings.canAdd))
        return try await listWindows(screenshot: screenshot) { ids.contains($0) }
    }

    @concurrent private static func listWindows(screenshot: Bool, allow: @Sendable (String) -> Bool) async throws -> [ComputerWindow] {
        guard AXIsProcessTrusted() else { throw Self.accessibility }
        if screenshot, !CGPreflightScreenCaptureAccess() { throw Self.recording }
        var apps: [pid_t: NSRunningApplication] = [:]
        for app in NSWorkspace.shared.runningApplications {
            guard let id = app.bundleIdentifier, allow(id), id != Bundle.main.bundleIdentifier,
                app.activationPolicy == .regular, !app.isTerminated, app.processIdentifier != getpid()
            else { continue }
            if app.buildsAccessibilityOnRequest { app.requestAccessibilityTree() }
            apps[app.processIdentifier] = app
        }
        guard !apps.isEmpty, let rawWindows = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
        else { return [] }
        let displays = activeDisplayBounds()
        let entries: [(window: ComputerWindow, bounds: CGRect)] = rawWindows.compactMap { item in
            guard let pid = item[kCGWindowOwnerPID as String] as? pid_t, let app = apps[pid],
                let bundleID = app.bundleIdentifier, let id = item[kCGWindowNumber as String] as? CGWindowID,
                let name = app.localizedName, let bounds = visibleBounds(from: item, displays: displays)
            else { return nil }
            let window = ComputerWindow(
                id: id, pid: pid, bundleID: bundleID, app: name, title: item[kCGWindowName as String] as? String ?? "",
                isElectron: app.buildsAccessibilityOnRequest, isTerminal: app.isTerminal)
            return (window, bounds)
        }
        let grouped = Dictionary(grouping: entries, by: \.window.pid)
        var preferredByPID: [Int32: [UInt32]] = [:]
        for (pid, pidEntries) in grouped where pidEntries.count > 1 {
            let preferred = preferredWindowIDs(for: pid, candidates: pidEntries)
            if !preferred.isEmpty {
                preferredByPID[pid] = preferred
            }
        }
        return ComputerWindow.prioritize(entries.map(\.window), preferredIDsByPID: preferredByPID)
    }

    nonisolated private static func activeDisplayBounds() -> [CGRect] {
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
        var ids = Array(repeating: CGDirectDisplayID(0), count: Int(count))
        guard CGGetActiveDisplayList(count, &ids, &count) == .success else { return [] }
        return ids.prefix(Int(count)).map { CGDisplayBounds($0) }
    }

    nonisolated private static func visibleBounds(from item: [String: Any], displays: [CGRect]) -> CGRect? {
        guard item[kCGWindowLayer as String] as? Int == 0,
            item[kCGWindowIsOnscreen as String] as? Bool != false,
            (item[kCGWindowAlpha as String] as? Double ?? 1) > 0,
            let boundsDict = item[kCGWindowBounds as String] as? NSDictionary,
            let bounds = CGRect(dictionaryRepresentation: boundsDict),
            // Exclude tiny layer-0 spellcheck, autocomplete, and caret popovers (e.g. 60x22 in Messages).
            bounds.width >= 120, bounds.height >= 80,
            displays.isEmpty || displays.contains(where: { $0.intersects(bounds) })
        else { return nil }
        return bounds
    }

    nonisolated private static func preferredWindowIDs(
        for pid: pid_t,
        candidates: [(window: ComputerWindow, bounds: CGRect)]
    ) -> [CGWindowID] {
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.15)
        var preferred: [CGWindowID] = []
        for attribute in [kAXFocusedWindowAttribute, kAXMainWindowAttribute] {
            var value: CFTypeRef?
            guard AXUIElementCopyAttributeValue(app, attribute as CFString, &value) == .success,
                let element = value, CFGetTypeID(element) == AXUIElementGetTypeID()
            else { continue }
            let axWindow = unsafeDowncast(element, to: AXUIElement.self)
            AXUIElementSetMessagingTimeout(axWindow, 0.15)
            var minimized: CFTypeRef?
            if AXUIElementCopyAttributeValue(axWindow, kAXMinimizedAttribute as CFString, &minimized) == .success,
                minimized as? Bool == true
            {
                continue
            }
            if let id = windowID(for: axWindow, matching: candidates), !preferred.contains(id) {
                preferred.append(id)
            }
        }
        return preferred
    }

    nonisolated private static func windowID(
        for axWindow: AXUIElement,
        matching candidates: [(window: ComputerWindow, bounds: CGRect)]
    ) -> CGWindowID? {
        var id: CGWindowID = 0
        if _AXUIElementGetWindow(axWindow, &id) == .success, id != 0 {
            return id
        }
        guard let frame = axFrame(of: axWindow) else { return nil }
        let title = axTitle(of: axWindow)
        if let title, !title.isEmpty,
            let exact = candidates.first(where: { $0.window.title == title && rectsClose($0.bounds, frame) })
        {
            return exact.window.id
        }
        if let byFrame = candidates.first(where: { rectsClose($0.bounds, frame) }) {
            return byFrame.window.id
        }
        if let title, !title.isEmpty,
            let byTitle = candidates.first(where: { $0.window.title == title })
        {
            return byTitle.window.id
        }
        return nil
    }

    nonisolated private static func axFrame(of element: AXUIElement) -> CGRect? {
        var posValue: CFTypeRef?
        var sizeValue: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, kAXPositionAttribute as CFString, &posValue) == .success,
            AXUIElementCopyAttributeValue(element, kAXSizeAttribute as CFString, &sizeValue) == .success,
            let posRef = posValue, CFGetTypeID(posRef) == AXValueGetTypeID(),
            let sizeRef = sizeValue, CFGetTypeID(sizeRef) == AXValueGetTypeID()
        else { return nil }
        var origin = CGPoint.zero
        var size = CGSize.zero
        guard AXValueGetValue(unsafeDowncast(posRef, to: AXValue.self), .cgPoint, &origin),
            AXValueGetValue(unsafeDowncast(sizeRef, to: AXValue.self), .cgSize, &size)
        else { return nil }
        return CGRect(origin: origin, size: size)
    }

    nonisolated private static func axTitle(of element: AXUIElement) -> String? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, kAXTitleAttribute as CFString, &value) == .success else { return nil }
        return value as? String
    }

    /// Safely dismisses non-destructive blocking modal dialogs/sheets (e.g. quit confirmations, update prompts)
    /// without touching Open File panels or destructive buttons like "Don't Save" / "Delete".
    nonisolated static func dismissBlockingDialogs(pid: pid_t) -> Bool {
        guard AXIsProcessTrusted() else { return false }
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.15)
        var windows: [AXUIElement] = []
        var val: CFTypeRef?
        if AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute as CFString, &val) == .success,
            let el = val, CFGetTypeID(el) == AXUIElementGetTypeID()
        {
            windows.append(unsafeDowncast(el, to: AXUIElement.self))
        }
        val = nil
        if AXUIElementCopyAttributeValue(app, kAXWindowsAttribute as CFString, &val) == .success,
            let list = val as? [AXUIElement]
        {
            windows.append(contentsOf: list)
        }
        var containers: [AXUIElement] = []
        for win in windows {
            AXUIElementSetMessagingTimeout(win, 0.15)
            if isBlockingDialog(win) {
                containers.append(win)
            }
            var childrenVal: CFTypeRef?
            if AXUIElementCopyAttributeValue(win, kAXChildrenAttribute as CFString, &childrenVal) == .success,
                let children = childrenVal as? [AXUIElement]
            {
                for child in children where isSheet(child) {
                    containers.append(child)
                }
            }
        }
        var dismissed = false
        for dialog in containers {
            if pressSafeDismissButton(in: dialog) {
                dismissed = true
            }
        }
        return dismissed
    }

    nonisolated private static func attribute(_ element: AXUIElement, _ key: String) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, key as CFString, &value) == .success else { return nil }
        return value
    }

    nonisolated private static func related(_ element: AXUIElement, _ key: String) -> AXUIElement? {
        guard let value = attribute(element, key), CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
        return unsafeDowncast(value, to: AXUIElement.self)
    }

    /// The nearest labelled element under a point on screen, never a password field.
    nonisolated static func describeElement(at point: CGPoint, pid: pid_t) -> (role: String, label: String, frame: CGRect?)? {
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        var hit: AXUIElement?
        guard AXUIElementCopyElementAtPosition(app, Float(point.x), Float(point.y), &hit) == .success else { return nil }
        var next = hit
        for _ in 0..<5 {
            guard let element = next else { return nil }
            AXUIElementSetMessagingTimeout(element, 0.12)
            guard let role = attribute(element, kAXRoleAttribute) as? String, role != kAXWindowRole else { return nil }
            if attribute(element, kAXSubroleAttribute) as? String == kAXSecureTextFieldSubrole { return nil }
            let ownText = role == kAXTextAreaRole ? [] : [kAXValueAttribute]
            for key in [kAXTitleAttribute, kAXDescriptionAttribute] + ownText + [kAXPlaceholderValueAttribute] {
                guard let text = (attribute(element, key) as? String)?.trimmingCharacters(in: .whitespacesAndNewlines), !text.isEmpty
                else { continue }
                let label = text.split(whereSeparator: \.isWhitespace).joined(separator: " ")
                return (
                    attribute(element, kAXRoleDescriptionAttribute) as? String ?? "",
                    label.count > 80 ? label.prefix(80) + "…" : label, axFrame(of: element))
            }
            next = related(element, kAXParentAttribute)
        }
        return nil
    }

    nonisolated private static func focusedWindow(_ pid: pid_t) -> AXUIElement? {
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        guard let focused = related(app, kAXFocusedWindowAttribute) else { return nil }
        AXUIElementSetMessagingTimeout(focused, 0.12)
        return focused
    }

    nonisolated fileprivate static func accessibilityWindow(_ window: ComputerWindow) -> AXUIElement? {
        guard AXIsProcessTrusted(), !Task.isCancelled else { return nil }
        let app = AXUIElementCreateApplication(window.pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        guard let windows = attribute(app, kAXWindowsAttribute) as? [AXUIElement] else { return nil }
        return windows.first {
            var id = CGWindowID()
            return _AXUIElementGetWindow($0, &id) == .success && id == window.id
        }
    }

    nonisolated static func activatePreservingFrontWindow(_ running: NSRunningApplication) {
        _ = running.activate()
        if !running.isActive, AXIsProcessTrusted(), !Task.isCancelled {
            let app = AXUIElementCreateApplication(running.processIdentifier)
            AXUIElementSetMessagingTimeout(app, 0.2)
            _ = AXUIElementSetAttributeValue(app, kAXFrontmostAttribute as CFString, kCFBooleanTrue)
        }
    }

    @concurrent static func raise(_ window: ComputerWindow) async throws {
        guard ComputerUseSettings.canAdd(window.bundleID) else { throw DesktopBlock.protectedApp }
        guard let app = NSRunningApplication(processIdentifier: window.pid), !app.isTerminated,
            app.bundleIdentifier == window.bundleID, let element = accessibilityWindow(window)
        else { throw DesktopBlock.changed }
        AXUIElementSetMessagingTimeout(element, 0.12)
        guard !isBlockingDialog(element), !isSheet(element), await !hasDialog(window),
            !(attribute(element, kAXChildrenAttribute) as? [AXUIElement] ?? []).contains(where: isSheet)
        else { throw DesktopBlock.needsForeground }
        if let block = await focusBlock(window.pid) { throw block }
        try Task.checkCancellation()
        guard AXUIElementPerformAction(element, kAXRaiseAction as CFString) == .success else { throw DesktopBlock.changed }
        try Task.checkCancellation()
        if !app.isActive { activatePreservingFrontWindow(app) }
        let deadline = ContinuousClock.now + .milliseconds(1_500)
        while .now < deadline {
            try Task.checkCancellation()
            if app.isActive, let focused = focusedWindow(window.pid), CFEqual(focused, element) {
                if let block = await focusBlock(window.pid) { throw block }
                return
            }
            try await Task.sleep(for: .milliseconds(16))
        }
        throw DesktopBlock.changed
    }

    @concurrent static func pageAddress(in window: ComputerWindow) async -> URL? {
        func address(_ element: AXUIElement, _ key: String) -> URL? {
            let value = attribute(element, key)
            if let url = value as? URL { return url }
            return (value as? String).flatMap { URL(string: $0) }
        }
        guard let focused = focusedWindow(window.pid) else { return nil }
        var id = CGWindowID()
        guard _AXUIElementGetWindow(focused, &id) == .success, id == window.id else { return nil }
        if let document = address(focused, kAXDocumentAttribute), document.scheme?.hasPrefix("http") == true {
            return document
        }
        var nodes = [focused]
        for index in 0..<150 {
            guard index < nodes.count, !Task.isCancelled else { break }
            let node = nodes[index]
            let role = attribute(node, kAXRoleAttribute) as? String
            if role == "AXWebArea" {
                return address(node, kAXURLAttribute)
            }
            if role == kAXToolbarRole || role == kAXMenuBarRole || role == kAXOutlineRole { continue }
            if let children = attribute(node, kAXChildrenAttribute) as? [AXUIElement] {
                nodes.append(contentsOf: children.prefix(150 - nodes.count))
            }
        }
        return nil
    }

    @concurrent static func hasDialog(_ window: ComputerWindow) async -> Bool {
        guard let focused = focusedWindow(window.pid) else { return false }
        if isBlockingDialog(focused) || isSheet(focused) { return true }
        var id = CGWindowID()
        guard _AXUIElementGetWindow(focused, &id) == .success, id == window.id,
            let elements = attribute(focused, kAXChildrenAttribute) as? [AXUIElement] else { return false }
        return elements.contains(where: isSheet)
    }

    nonisolated private static func isBlockingDialog(_ element: AXUIElement) -> Bool {
        var subroleVal: CFTypeRef?
        let subrole = AXUIElementCopyAttributeValue(element, kAXSubroleAttribute as CFString, &subroleVal) == .success
            ? (subroleVal as? String ?? "") : ""
        if subrole == "AXDialog" || subrole == "AXSystemDialog" || subrole == "AXSheet" {
            return true
        }
        var modalVal: CFTypeRef?
        if AXUIElementCopyAttributeValue(element, kAXModalAttribute as CFString, &modalVal) == .success,
            modalVal as? Bool == true
        {
            return true
        }
        return false
    }

    nonisolated private static func isSheet(_ element: AXUIElement) -> Bool {
        var roleVal: CFTypeRef?
        let role = AXUIElementCopyAttributeValue(element, kAXRoleAttribute as CFString, &roleVal) == .success
            ? (roleVal as? String ?? "") : ""
        if role == "AXSheet" { return true }
        var subroleVal: CFTypeRef?
        let subrole = AXUIElementCopyAttributeValue(element, kAXSubroleAttribute as CFString, &subroleVal) == .success
            ? (subroleVal as? String ?? "") : ""
        return subrole == "AXSheet"
    }

    nonisolated private static func pressSafeDismissButton(in dialog: AXUIElement) -> Bool {
        var idVal: CFTypeRef?
        if AXUIElementCopyAttributeValue(dialog, kAXIdentifierAttribute as CFString, &idVal) == .success,
            let id = idVal as? String, id == "open-panel"
        {
            return false
        }
        let safeTitles: Set<String> = ["cancel", "later", "not now", "remind me later", "dismiss"]
        let buttons = collectButtons(in: dialog, limit: 80)
        // Leave macOS Open File panels alone so Cmd+N / New Document handling clicks "New Document".
        if buttons.contains(where: { axTitle(of: $0)?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() == "new document" }) {
            return false
        }
        var cancelVal: CFTypeRef?
        if AXUIElementCopyAttributeValue(dialog, kAXCancelButtonAttribute as CFString, &cancelVal) == .success,
            let el = cancelVal, CFGetTypeID(el) == AXUIElementGetTypeID()
        {
            let btn = unsafeDowncast(el, to: AXUIElement.self)
            let title = axTitle(of: btn)?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() ?? ""
            if title.isEmpty || safeTitles.contains(title) || title == "close" {
                return AXUIElementPerformAction(btn, kAXPressAction as CFString) == .success
            }
        }
        for btn in buttons {
            let title = axTitle(of: btn)?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased() ?? ""
            if safeTitles.contains(title) {
                return AXUIElementPerformAction(btn, kAXPressAction as CFString) == .success
            }
        }
        return false
    }

    nonisolated private static func collectButtons(in root: AXUIElement, limit: Int) -> [AXUIElement] {
        let skipRoles: Set<String> = ["AXScrollArea", "AXOutline", "AXTable", "AXBrowser", "AXList", "AXWebArea"]
        var queue: [(AXUIElement, Int)] = [(root, 0)]
        var visited = 0
        var buttons: [AXUIElement] = []
        while !queue.isEmpty && visited < limit {
            let (node, depth) = queue.removeFirst()
            visited += 1
            var roleVal: CFTypeRef?
            let role = AXUIElementCopyAttributeValue(node, kAXRoleAttribute as CFString, &roleVal) == .success
                ? (roleVal as? String ?? "") : ""
            if skipRoles.contains(role) { continue }
            if role == "AXButton" {
                var enabledVal: CFTypeRef?
                let enabled = AXUIElementCopyAttributeValue(node, kAXEnabledAttribute as CFString, &enabledVal) != .success
                    || (enabledVal as? Bool ?? true)
                if enabled { buttons.append(node) }
            }
            guard depth < 4 else { continue }
            var childrenVal: CFTypeRef?
            if AXUIElementCopyAttributeValue(node, kAXChildrenAttribute as CFString, &childrenVal) == .success,
                let children = childrenVal as? [AXUIElement]
            {
                for child in children {
                    queue.append((child, depth + 1))
                }
            }
        }
        return buttons
    }

    nonisolated private static func rectsClose(_ a: CGRect, _ b: CGRect, tolerance: CGFloat = 2) -> Bool {
        abs(a.origin.x - b.origin.x) <= tolerance
            && abs(a.origin.y - b.origin.y) <= tolerance
            && abs(a.size.width - b.size.width) <= tolerance
            && abs(a.size.height - b.size.height) <= tolerance
    }
}

extension NSRunningApplication {
    nonisolated var isElectron: Bool { bundles("Electron Framework") }

    nonisolated var isTerminal: Bool {
        TerminalApp.isTerminal(
            pid: processIdentifier, info: bundleURL.flatMap(Bundle.init(url:))?.infoDictionary ?? [:],
            isElectron: buildsAccessibilityOnRequest)
    }

    /// Chromium-based apps and browsers only build their web content's accessibility tree when a client asks for it.
    nonisolated var buildsAccessibilityOnRequest: Bool {
        isElectron || embedsChromium
            || ["Chromium Framework", "Google Chrome Framework", "Brave Browser Framework", "Microsoft Edge Framework", "Vivaldi Framework"]
                .contains(where: bundles)
    }

    nonisolated func requestAccessibilityTree() {
        let application = AXUIElementCreateApplication(processIdentifier)
        AXUIElementSetMessagingTimeout(application, 0.3)
        AXUIElementSetAttributeValue(application, "AXManualAccessibility" as CFString, kCFBooleanTrue)
        // Chromium browsers and CEF require AXEnhancedUserInterface before exposing web content to Accessibility.
        if !isElectron {
            AXUIElementSetAttributeValue(application, "AXEnhancedUserInterface" as CFString, kCFBooleanTrue)
        }
    }

    nonisolated private var embedsChromium: Bool { bundles("Chromium Embedded Framework") }

    nonisolated private func bundles(_ framework: String) -> Bool {
        guard let url = bundleURL?.appending(path: "Contents/Frameworks/\(framework).framework") else { return false }
        return FileManager.default.fileExists(atPath: url.path)
    }
}

extension ComputerAccess {
    @concurrent static func scrollPosition(in window: ComputerWindow, frame: CGRect, vertical: Bool) async -> Double? {
        let app = AXUIElementCreateApplication(window.pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        var hit: AXUIElement?
        var id: CGWindowID = 0
        guard !Task.isCancelled, !frame.isEmpty,
            AXUIElementCopyElementAtPosition(app, Float(frame.midX), Float(frame.midY), &hit) == .success,
            var item = hit, let parent = related(item, kAXWindowAttribute),
            _AXUIElementGetWindow(parent, &id) == .success, id == window.id else { return nil }
        let key = vertical ? kAXVerticalScrollBarAttribute : kAXHorizontalScrollBarAttribute
        for _ in 0..<10 {
            guard !Task.isCancelled, !CFEqual(item, parent) else { break }
            AXUIElementSetMessagingTimeout(item, 0.12)
            if let bar = related(item, key) { return attribute(bar, kAXValueAttribute) as? Double }
            guard let next = related(item, kAXParentAttribute) else { break }
            item = next
        }
        return nil
    }

    @concurrent static func emptyEditor(in window: ComputerWindow, frame: CGRect) async -> Bool {
        guard ComputerUseSettings.canAdd(window.bundleID), !Task.isCancelled else { return false }
        let app = AXUIElementCreateApplication(window.pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        guard let field = related(app, kAXFocusedUIElementAttribute) else { return false }
        AXUIElementSetMessagingTimeout(field, 0.12)
        var id = CGWindowID()
        guard let role = attribute(field, kAXRoleAttribute) as? String, role == kAXTextAreaRole || role == kAXTextFieldRole,
            attribute(field, kAXSubroleAttribute) as? String != kAXSecureTextFieldSubrole,
            let owner = related(field, kAXWindowAttribute), _AXUIElementGetWindow(owner, &id) == .success, id == window.id,
            axFrame(of: field)?.integral == frame.integral,
            attribute(field, kAXNumberOfCharactersAttribute) as? Int == 0
        else { return false }
        return true
    }

    /// The end of a text area, where a terminal shows its prompt.
    nonisolated private static func tail(of element: AXUIElement) -> String {
        let length = 2_000
        var text: CFTypeRef?
        if let count = attribute(element, kAXNumberOfCharactersAttribute) as? Int, count > 0 {
            var range = CFRange(location: max(0, count - length), length: min(count, length))
            if let value = AXValueCreate(.cfRange, &range), AXUIElementCopyParameterizedAttributeValue(
                element, kAXStringForRangeParameterizedAttribute as CFString, value, &text) == .success, let text = text as? String {
                return text
            }
        }
        return String((attribute(element, kAXValueAttribute) as? String ?? "").suffix(length))
    }

    nonisolated static func focusBlockSync(_ pid: Int32) -> DesktopBlock? {
        let running = NSRunningApplication(processIdentifier: pid)
        let isTerminal = running?.isTerminal ?? false
        if isTerminal, TerminalApp.awaitsSecret(pid: pid, bundleID: running?.bundleIdentifier) { return .password }
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, 0.12)
        var value: CFTypeRef?
        let status = AXUIElementCopyAttributeValue(app, kAXFocusedUIElementAttribute as CFString, &value)
        if status == .noValue || status == .attributeUnsupported { return nil }
        guard status == .success, let value, CFGetTypeID(value) == AXUIElementGetTypeID() else { return .changed }
        let element = unsafeDowncast(value, to: AXUIElement.self)
        for key in [kAXRoleAttribute, kAXSubroleAttribute] {
            var role: CFTypeRef?
            let result = AXUIElementCopyAttributeValue(element, key as CFString, &role)
            if role as? String == kAXSecureTextFieldSubrole { return .password }
            if result == .cannotComplete { return .changed }
        }
        return isTerminal && TerminalApp.asksForSecret(tail(of: element)) ? .password : nil
    }

    /// An app that was idle for a while answers late as it comes forward, so give it time before calling its window gone.
    @concurrent static func focusBlock(_ pid: Int32) async -> DesktopBlock? {
        let deadline = ContinuousClock.now + .milliseconds(1_500)
        while true {
            let block = focusBlockSync(pid)
            guard block == .changed, .now < deadline, !Task.isCancelled else { return block }
            try? await Task.sleep(for: .milliseconds(30))
        }
    }
}

nonisolated final class WindowObserver: @unchecked Sendable {
    private let observer: AXObserver
    private let changes: WindowChanges

    private init(_ observer: AXObserver, changes: WindowChanges) {
        self.observer = observer
        self.changes = changes
    }

    @concurrent static func make(_ window: ComputerWindow, changes: WindowChanges) async -> WindowObserver? {
        guard let element = ComputerAccess.accessibilityWindow(window) else { return nil }
        var observer: AXObserver?
        guard AXObserverCreate(window.pid, { _, _, _, context in
            guard let context else { return }
            let changes = Unmanaged<WindowChanges>.fromOpaque(context).takeUnretainedValue()
            MainActor.assumeIsolated { changes.signal() }
        }, &observer) == .success, let observer else { return nil }
        for name in [kAXLayoutChangedNotification, kAXValueChangedNotification, kAXSelectedChildrenChangedNotification,
            kAXCreatedNotification, kAXUIElementDestroyedNotification, kAXTitleChangedNotification] {
            if Task.isCancelled { return nil }
            AXObserverAddNotification(observer, element, name as CFString, Unmanaged.passUnretained(changes).toOpaque())
        }
        return WindowObserver(observer, changes: changes)
    }

    @MainActor func start() { CFRunLoopAddSource(CFRunLoopGetMain(), AXObserverGetRunLoopSource(observer), .commonModes) }
    @MainActor func stop() { CFRunLoopSourceInvalidate(AXObserverGetRunLoopSource(observer)) }
    deinit { CFRunLoopSourceInvalidate(AXObserverGetRunLoopSource(observer)) }
}
