import Foundation
import PDFKit

public struct KnowledgeDocument: Sendable, Equatable {
    public let title: String
    public let text: String

    public var tokens: Int { text.count / 4 }
}

public enum Knowledge {
    static let textExtensions: Set<String> = ["md", "markdown", "txt", "text", "org", "csv", "json", "yaml", "yml"]
    static let folderFileLimit = 200

    /// Reads the text of a file, or of the readable files in a folder and its subfolders.
    @concurrent public static func documents(at path: String) async -> [KnowledgeDocument] {
        let url = URL(fileURLWithPath: (path as NSString).expandingTildeInPath)
        var isFolder: ObjCBool = false
        guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isFolder) else { return [] }
        guard isFolder.boolValue else {
            return text(of: url).map { [KnowledgeDocument(title: url.lastPathComponent, text: $0)] } ?? []
        }
        let files = FileManager.default.enumerator(
            at: url, includingPropertiesForKeys: [.isRegularFileKey], options: [.skipsHiddenFiles, .skipsPackageDescendants])
        var documents: [KnowledgeDocument] = []
        while let file = files?.nextObject() as? URL, documents.count < folderFileLimit {
            guard let text = text(of: file) else { continue }
            let title = String(file.path.dropFirst(url.path.count + 1))
            documents.append(KnowledgeDocument(title: title, text: text))
        }
        return documents.sorted { $0.title < $1.title }
    }

    static func text(of file: URL) -> String? {
        let ext = file.pathExtension.lowercased()
        let text: String? =
            if ext == "pdf" {
                PDFDocument(url: file)?.string
            } else if textExtensions.contains(ext) {
                try? String(contentsOf: file, encoding: .utf8)
            } else {
                nil
            }
        guard let text = text?.trimmingCharacters(in: .whitespacesAndNewlines), !text.isEmpty else { return nil }
        return text
    }
}
