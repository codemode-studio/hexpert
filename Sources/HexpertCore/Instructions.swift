import Foundation

/// What providers are told, shared with Linux as Markdown files in Instructions/. A line starting with conditions, such as
/// `[mac !terminal] `, is kept only when they all hold, and `{name}` is filled in. A value that isn't empty is also a condition.
enum Instructions {
    static func render(_ file: [UInt8], _ values: [String: String] = [:], conditions: Set<String> = []) -> String {
        let holds = conditions.union(values.filter { !$0.value.isEmpty }.keys)
        var lines: [Substring] = []
        for var line in String(decoding: file, as: UTF8.self).split(separator: "\n", omittingEmptySubsequences: false) {
            if let needs = line.prefixMatch(of: #/\[([a-z_! ]+)\] /#) {
                guard needs.1.split(separator: " ").allSatisfy({
                    $0.hasPrefix("!") ? !holds.contains(String($0.dropFirst())) : holds.contains(String($0))
                }) else { continue }
                line = line[needs.range.upperBound...]
            }
            if !line.isEmpty || lines.last?.isEmpty == false { lines.append(line) }
        }
        return lines.joined(separator: "\n").trimmingCharacters(in: .newlines)
            .replacing(#/\{([a-z_]+)\}/#) { values[String($0.1)] ?? String($0.0) }
    }
}
