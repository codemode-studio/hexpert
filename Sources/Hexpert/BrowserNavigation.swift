import AppKit
import HexpertCore
import RegexBuilder

struct BrowserNavigation {
    let website: Website
    let application: URL
    let bundleID: String
    let name: String
    let destinations: Set<String>

    init(_ website: Website, settings: ComputerUseSettings, instruction: String) throws {
        let workspace = NSWorkspace.shared
        guard let scheme = website.url.scheme, let kind = URL(string: scheme + ":") else { throw DesktopBlock.changed }
        let handlers = workspace.urlsForApplications(toOpen: kind)
        let selected: URL?
        if let requested = website.browser {
            let name = Regex {
                Anchor.wordBoundary
                requested
                Anchor.wordBoundary
            }.ignoresCase()
            guard instruction.contains(name) else {
                throw HexEngineError(message: "Use the default browser unless a browser was named in this request.")
            }
            selected = handlers.first {
                $0.deletingPathExtension().lastPathComponent.caseInsensitiveCompare(requested) == .orderedSame
                    || Bundle(url: $0)?.bundleIdentifier == requested
            }
        } else {
            selected = workspace.urlForApplication(toOpen: kind)
        }
        guard let selected, let bundle = Bundle(url: selected), let id = bundle.bundleIdentifier else {
            throw HexEngineError(message: "Couldn't find a registered browser for this address.")
        }
        guard settings.allows(id) else { throw DesktopBlock.protectedApp }
        self.website = website
        application = selected
        name = selected.deletingPathExtension().lastPathComponent
        bundleID = id
        let forwardsLinks = bundle.object(forInfoDictionaryKey: "LSUIElement") as? Bool == true
        destinations = forwardsLinks
            ? Set(handlers.compactMap { Bundle(url: $0)?.bundleIdentifier }.filter(settings.allows))
            : [id]
    }

    func open(authorized: () -> Bool) async throws -> Website.Destination {
        guard authorized(), !Task.isCancelled else { throw CancellationError() }
        let previous = website.isHomePage ? try await ComputerAccess.windows(in: Array(destinations), screenshot: false) : []
        guard authorized(), !Task.isCancelled else { throw CancellationError() }
        let config = NSWorkspace.OpenConfiguration()
        config.activates = true
        let launched = try await NSWorkspace.shared.open([website.url], withApplicationAt: application, configuration: config)
        let deadline = ContinuousClock.now + .seconds(8)
        while .now < deadline {
            guard authorized(), !Task.isCancelled else { throw CancellationError() }
            if let front = NSWorkspace.shared.frontmostApplication, let id = front.bundleIdentifier,
                destinations.contains(id), id != bundleID || launched.processIdentifier == front.processIdentifier,
                let window = try await ComputerAccess.windows(in: [id], screenshot: false).first(where: { $0.pid == front.processIdentifier })
            {
                if let block = await ComputerAccess.focusBlock(window.pid) { throw block }
                if let page = await ComputerAccess.pageAddress(in: window),
                    let destination = website.destination(page, in: window, changed: !previous.contains(window)),
                    authorized(), front.isActive,
                    let latest = try await ComputerAccess.windows(in: [id], screenshot: false).first(where: { $0.pid == window.pid }),
                    latest == window
                {
                    return destination
                }
            }
            try await Task.sleep(for: .milliseconds(120))
        }
        throw HexEngineError(message: "The browser received the link, but I couldn't confirm the page. Inspect the window before continuing. Don't open the link again.")
    }
}
