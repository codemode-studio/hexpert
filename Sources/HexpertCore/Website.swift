import Foundation

package struct Website {
    package struct Destination {
        package let window: ComputerWindow
        package let redirected: Bool
    }

    package let url: URL
    package let browser: String?

    init(_ arguments: JSONValue) throws {
        guard arguments["window_id"] == nil, let raw = arguments["url"]?.stringValue, raw.utf8.count <= 4096,
            let url = URL(string: raw, encodingInvalidCharacters: false), let scheme = url.scheme?.lowercased(),
            ["https", "http"].contains(scheme), url.host?.isEmpty == false, url.user == nil, url.password == nil
        else { throw ToolError("Use a complete HTTP or HTTPS address without credentials or a window ID.") }
        self.url = url
        browser = arguments["app"]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines)
        guard arguments["app"] == nil || browser?.isEmpty == false else { throw ToolError("Pass a browser name or omit app.") }
    }

    private func sameOrigin(_ page: URL) -> Bool {
        func host(_ url: URL) -> String {
            let name = url.host?.lowercased() ?? ""
            return name.hasPrefix("www.") ? String(name.dropFirst(4)) : name
        }
        let scheme = page.scheme?.lowercased()
        let requested = url.scheme?.lowercased()
        return (scheme == requested || (requested == "http" && scheme == "https"))
            && page.user == nil && page.password == nil && host(url) == host(page) && url.port == page.port
    }

    func matches(_ page: URL) -> Bool {
        func path(_ url: URL) -> String {
            let value = url.path(percentEncoded: true)
            return value.hasSuffix("/") ? String(value.dropLast()) : value
        }
        return sameOrigin(page) && path(url) == path(page) && url.query(percentEncoded: true) == page.query(percentEncoded: true)
            && url.fragment(percentEncoded: true) == page.fragment(percentEncoded: true)
    }

    package var isHomePage: Bool {
        (url.path.isEmpty || url.path == "/") && url.query == nil && url.fragment == nil
    }

    package func destination(_ page: URL, in window: ComputerWindow, changed: Bool) -> Destination? {
        if matches(page) { return Destination(window: window, redirected: false) }
        guard changed, isHomePage, sameOrigin(page), !page.path.isEmpty, page.path != "/" else { return nil }
        return Destination(window: window, redirected: true)
    }
}
