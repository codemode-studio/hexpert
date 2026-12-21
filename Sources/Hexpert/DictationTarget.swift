import AppKit
import ApplicationServices
import Carbon.HIToolbox
import HexpertCore

enum DictationTarget {
    /// Pastes `text` into the frontmost app via clipboard + ⌘V when Accessibility is granted and the focused control
    /// accepts text, falling back to copying `text` to the clipboard. Returns true when pasted, false when copied only.
    /// With `pid`, it pastes only into a text field of that app.
    static func deliver(_ text: String, clipboard: NSPasteboard, into pid: pid_t? = nil) async throws -> Bool {
        try Task.checkCancellation()
        let app = NSWorkspace.shared.frontmostApplication
        if let pid, app?.processIdentifier != pid {
            try copy(text.trimmingCharacters(in: .whitespaces), to: clipboard)
            return false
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
            return false
        }

        let insertion = spacingAdjusted(text, for: focused)
        let saved = restoreClipboard ? ClipboardSnapshot(clipboard) : nil
        try copy(insertion, to: clipboard)
        let writtenChangeCount = clipboard.changeCount
        try await Task.sleep(for: .milliseconds(30))
        try Task.checkCancellation()

        guard postPaste() else {
            // Leave the clean text on the clipboard if synthetic paste fails.
            if insertion != text { try? copy(text, to: clipboard) }
            return false
        }

        if let saved {
            Task { @MainActor in
                try? await Task.sleep(for: .milliseconds(250))
                saved.restore(to: clipboard, ifUnchangedFrom: writtenChangeCount)
            }
        }
        return true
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

    private static func postPaste() -> Bool {
        // Use a private event source so any modifier still physically held from the dictation shortcut cannot alter ⌘V.
        guard let source = CGEventSource(stateID: .privateState),
            let down = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(kVK_ANSI_V), keyDown: true),
            let up = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(kVK_ANSI_V), keyDown: false)
        else { return false }
        down.flags = .maskCommand
        up.flags = .maskCommand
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

    var selection: NSRange? {
        guard let value = attribute(kAXSelectedTextRangeAttribute), CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var range = CFRange()
        guard AXValueGetValue(unsafeDowncast(value, to: AXValue.self), .cfRange, &range), range.location >= 0, range.length >= 0 else { return nil }
        return NSRange(location: range.location, length: range.length)
    }
}
