// swift-tools-version: 6.2
import PackageDescription

let concurrency: [SwiftSetting] = [
    .enableUpcomingFeature("NonisolatedNonsendingByDefault"),
    .enableUpcomingFeature("InferIsolatedConformances"),
]

let package = Package(
    name: "Hexpert",
    platforms: [.macOS(.v26)],
    targets: [
        // Transcript parsing, question detection, prompts and the ACP client. Foundation only, so it tests without AppKit.
        .target(name: "HexpertCore", swiftSettings: concurrency),
        .executableTarget(
            name: "Hexpert",
            dependencies: ["HexpertCore"],
            swiftSettings: concurrency + [.defaultIsolation(MainActor.self)]
        ),
        .testTarget(name: "HexpertCoreTests", dependencies: ["HexpertCore"], swiftSettings: concurrency),
    ]
)
