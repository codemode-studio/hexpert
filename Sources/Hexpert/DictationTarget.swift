import AppKit
import ApplicationServices
import HexpertCore

struct DictationTarget {
    private let field: AXUIElement
    private let selection: NSRange
    private let original: String
    private let label: String?
    private let electron: Bool

    init?() {
        guard ComputerAccess.accessibility.granted,
            let (app, field) = Self.focusedField(), let selection = field.selection else { return nil }
        electron = app.isElectron
        guard field.canSet(electron ? kAXValueAttribute : kAXSelectedTextAttribute),
            let original = field.string(kAXValueAttribute) else { return nil }
        self.field = field
        self.selection = selection
        self.original = original
        label = field.string(kAXDescriptionAttribute)
    }

    static func deliver(_ text: String, to target: DictationTarget?, clipboard: NSPasteboard) async throws -> Bool {
        if let target {
            do {
                try await target.insert(text)
                return true
            } catch {
                try Task.checkCancellation()
            }
        }
        try Task.checkCancellation()
        clipboard.clearContents()
        guard clipboard.setString(text, forType: .string) else {
            throw HexEngineError(message: "Couldn’t copy the dictated text.")
        }
        return false
    }

    private func insert(_ text: String) async throws {
        guard let (_, current) = Self.focusedField(), CFEqual(field, current),
            current.string(kAXDescriptionAttribute) == label, current.selection == selection,
            current.string(kAXValueAttribute)?.utf16.elementsEqual(original.utf16) == true
        else { throw HexEngineError(message: "The text field or selection changed.") }
        // Electron accepts AXSelectedText writes without applying them. Only replace plain text.
        let draft = electron ? try current.plainText(original) : original
        guard let edit = DictationEdit(text, in: draft, selection: selection) else {
            throw HexEngineError(message: "Couldn’t locate the cursor.")
        }
        let attribute = electron ? kAXValueAttribute : kAXSelectedTextAttribute
        let value = electron ? edit.result : edit.insertion
        guard AXUIElementSetAttributeValue(current, attribute as CFString, value as CFString) == .success else {
            throw HexEngineError(message: "Couldn’t insert text in this field.")
        }
        guard try await confirms({ current.string(kAXValueAttribute) == edit.result }) else {
            throw HexEngineError(message: "Couldn’t verify the dictated text.")
        }
        if electron, let (_, focused) = Self.focusedField(), CFEqual(current, focused) {
            var caret = CFRange(location: edit.caret, length: 0)
            if let value = AXValueCreate(.cfRange, &caret),
                AXUIElementSetAttributeValue(current, kAXSelectedTextRangeAttribute as CFString, value) == .success {
                _ = try await confirms { current.selection == NSRange(location: edit.caret, length: 0) }
            }
        }
    }

    // Chromium updates the accessibility tree asynchronously after a write.
    private func confirms(_ check: () -> Bool) async throws -> Bool {
        if check() { return true }
        for _ in 0..<6 {
            try await Task.sleep(for: .milliseconds(16))
            if check() { return true }
        }
        return false
    }

    private static func focusedField() -> (NSRunningApplication, AXUIElement)? {
        guard let app = NSWorkspace.shared.frontmostApplication else { return nil }
        let application = AXUIElementCreateApplication(app.processIdentifier)
        AXUIElementSetMessagingTimeout(application, 0.4)
        guard let value = application.attribute(kAXFocusedUIElementAttribute), CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
        let element = unsafeDowncast(value, to: AXUIElement.self)
        AXUIElementSetMessagingTimeout(element, 0.4)
        guard let role = element.string(kAXRoleAttribute), [kAXTextFieldRole, kAXTextAreaRole, kAXComboBoxRole].contains(role),
            element.string(kAXSubroleAttribute) != kAXSecureTextFieldSubrole,
            element.attribute(kAXEnabledAttribute) as? Bool != false
        else { return nil }
        return (app, element)
    }
}

private extension AXUIElement {
    func attribute(_ name: String) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(self, name as CFString, &value) == .success else { return nil }
        return value
    }

    func string(_ name: String) -> String? { attribute(name) as? String }

    func canSet(_ name: String) -> Bool {
        var settable = DarwinBoolean(false)
        return AXUIElementIsAttributeSettable(self, name as CFString, &settable) == .success && settable.boolValue
    }

    func plainText(_ value: String) throws -> String {
        let unsupported = HexEngineError(message: "Can’t insert text without changing the formatting.")
        guard !value.contains("\u{FFFC}"), let children = attribute(kAXChildrenAttribute) as? [AXUIElement] else { throw unsupported }
        if children.isEmpty { return value }
        guard children.count == 1, var run = children.first else { throw unsupported }
        if run.string(kAXRoleAttribute) == kAXGroupRole {
            // Chromium exposes a blank contenteditable paragraph as a line break.
            if run.string(kAXSubroleAttribute) == "AXEmptyGroup", value == "\n" { return "" }
            guard let runs = run.attribute(kAXChildrenAttribute) as? [AXUIElement], runs.count == 1, let first = runs.first else {
                throw unsupported
            }
            run = first
        }
        guard run.string(kAXRoleAttribute) == kAXStaticTextRole, run.string(kAXValueAttribute) == value else { throw unsupported }
        return value
    }

    var selection: NSRange? {
        guard let value = attribute(kAXSelectedTextRangeAttribute), CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var range = CFRange()
        guard AXValueGetValue(unsafeDowncast(value, to: AXValue.self), .cfRange, &range), range.location >= 0, range.length >= 0 else { return nil }
        return NSRange(location: range.location, length: range.length)
    }
}
