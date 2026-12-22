import AppKit
import ApplicationServices
import Carbon.HIToolbox
import HexpertCore

enum DictationTarget {
    /// Pastes `text` into the frontmost app via clipboard + ⌘V when Accessibility is granted and the focused control
    /// accepts text, falling back to copying `text` to the clipboard. Returns what it pasted, or nil when it only copied.
    /// With `pid`, it pastes only into a text field of that app.
    static func deliver(_ text: String, clipboard: NSPasteboard, into pid: pid_t? = nil) async throws -> String? {
        try Task.checkCancellation()
        let app = NSWorkspace.shared.frontmostApplication
        if let pid, app?.processIdentifier != pid {
            try copy(text.trimmingCharacters(in: .whitespaces), to: clipboard)
            return nil
        }
        let accessibility = ComputerAccess.accessibility.granted
        let focused = accessibility ? app.flatMap(focusedElement(in:)) : nil
        let decision = DictationDelivery.decide(
            accessibilityGranted: accessibility,
            bundleID: app?.bundleIdentifier,
            isSelf: app?.processIdentifier == getpid(),
            role: focused?.string(kAXRoleAttribute),
            subrole: focused?.string(kAXSubroleAttribute),
            editable: focused?.attribute("AXEditable") as? Bool == true,
            enabled: focused?.attribute(kAXEnabledAttribute) as? Bool != false,
            requiresTextField: pid != nil
        )

        guard case .paste(let restoreClipboard) = decision else {
            try copy(text.trimmingCharacters(in: .whitespaces), to: clipboard)
            return nil
        }

        let insertion = spacingAdjusted(text, for: focused)
        let before = focused?.string(kAXValueAttribute)
        let saved = restoreClipboard ? ClipboardSnapshot(clipboard) : nil
        try copy(insertion, to: clipboard)
        let writtenChangeCount = clipboard.changeCount
        try await Task.sleep(for: .milliseconds(30))
        try Task.checkCancellation()

        guard post(kVK_ANSI_V, .maskCommand) else {
            // Leave the clean text on the clipboard if synthetic paste fails.
            if insertion != text { try? copy(text, to: clipboard) }
            return nil
        }

        if let saved {
            // A task of its own, so cancelling dictation still puts the user's clipboard back.
            await Task { @MainActor in
                await waitForPaste(in: focused, changing: before)
                saved.restore(to: clipboard, ifUnchangedFrom: writtenChangeCount)
            }.value
        }
        return insertion
    }

    /// A busy app reads the clipboard late, and would paste the user's own clipboard if it were restored too soon.
    private static func waitForPaste(in element: AXUIElement?, changing before: String?) async {
        for tick in 1...60 {
            try? await Task.sleep(for: .milliseconds(50))
            if let before {
                if let value = element?.string(kAXValueAttribute), value != before { return }
            } else if tick == 20 {
                return
            }
        }
    }

    /// Erases `text` when it's still exactly what sits before the cursor in the focused field of `pid`.
    static func erase(_ text: String, in pid: pid_t) async throws -> Bool {
        guard let app = NSWorkspace.shared.frontmostApplication, app.processIdentifier == pid, let element = focusedElement(in: app),
            let value = element.string(kAXValueAttribute), let caret = element.selection,
            let range = DictationEdit.range(of: text, before: caret, in: value)
        else { return false }
        element.select(range)
        try await Task.sleep(for: .milliseconds(60))
        // Some editors ignore the selection, and then each character needs its own Delete.
        let selected = element.selection == range
        guard selected || element.selection == caret else { return false }
        for _ in 0..<(selected ? 1 : text.count) {
            guard post(kVK_Delete) else { return false }
        }
        for _ in 0..<20 {
            try await Task.sleep(for: .milliseconds(50))
            if element.selection?.location == range.location { return true }
        }
        return false
    }

    private static func copy(_ text: String, to clipboard: NSPasteboard) throws {
        clipboard.clearContents()
        guard clipboard.setString(text, forType: .string) else {
            throw HexEngineError(message: "Couldn’t copy the dictated text.")
        }
    }

    /// Adds a separating space when the focused element exposes plain text and selection via Accessibility.
    private static func spacingAdjusted(_ text: String, for element: AXUIElement?) -> String {
        guard let element, let selection = element.selection, let value = element.string(kAXValueAttribute),
            let edit = DictationEdit(text, in: value, selection: selection)
        else { return text }
        return edit.insertion
    }

    private static func focusedElement(in app: NSRunningApplication) -> AXUIElement? {
        let application = AXUIElementCreateApplication(app.processIdentifier)
        AXUIElementSetMessagingTimeout(application, 0.3)
        if app.buildsAccessibilityOnRequest { app.requestAccessibilityTree() }
        guard let value = application.attribute(kAXFocusedUIElementAttribute), CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
        let element = unsafeDowncast(value, to: AXUIElement.self)
        AXUIElementSetMessagingTimeout(element, 0.3)
        return element
    }

    private static func post(_ key: Int, _ flags: CGEventFlags = []) -> Bool {
        // Use a private event source so any modifier still physically held from the dictation shortcut cannot alter the key.
        guard let source = CGEventSource(stateID: .privateState),
            let down = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(key), keyDown: true),
            let up = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(key), keyDown: false)
        else { return false }
        down.flags = flags
        up.flags = flags
        down.post(tap: .cghidEventTap)
        up.post(tap: .cghidEventTap)
        return true
    }
}

private struct ClipboardSnapshot {
    let items: [[NSPasteboard.PasteboardType: Data]]

    init(_ pasteboard: NSPasteboard) {
        items = (pasteboard.pasteboardItems ?? []).compactMap { item in
            var data: [NSPasteboard.PasteboardType: Data] = [:]
            for type in item.types {
                if let value = item.data(forType: type) { data[type] = value }
            }
            return data.isEmpty ? nil : data
        }
    }

    func restore(to pasteboard: NSPasteboard, ifUnchangedFrom changeCount: Int) {
        guard pasteboard.changeCount == changeCount else { return }
        pasteboard.clearContents()
        guard !items.isEmpty else { return }
        let restored = items.map { types -> NSPasteboardItem in
            let item = NSPasteboardItem()
            for (type, value) in types { item.setData(value, forType: type) }
            return item
        }
        pasteboard.writeObjects(restored)
    }
}

private extension AXUIElement {
    func attribute(_ name: String) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(self, name as CFString, &value) == .success else { return nil }
        return value
    }

    func string(_ name: String) -> String? { attribute(name) as? String }

    func select(_ range: NSRange) {
        var selection = CFRange(location: range.location, length: range.length)
        guard let value = AXValueCreate(.cfRange, &selection) else { return }
        AXUIElementSetAttributeValue(self, kAXSelectedTextRangeAttribute as CFString, value)
    }

    var selection: NSRange? {
        guard let value = attribute(kAXSelectedTextRangeAttribute), CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var range = CFRange()
        guard AXValueGetValue(unsafeDowncast(value, to: AXValue.self), .cfRange, &range), range.location >= 0, range.length >= 0 else { return nil }
        return NSRange(location: range.location, length: range.length)
    }
}
