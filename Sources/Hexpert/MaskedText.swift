import HexpertCore
import SwiftUI

struct MaskedText: View {
    let text: String

    var body: some View {
        RevealableText(value: PrivateText(text))
            .id(text)
    }
}

private struct RevealableText: View {
    let value: PrivateText
    @State private var revealed: Int?

    private struct ToggleSlot: TextAttribute {
        let index: Int

        static func bounds(in run: Text.Layout.Run) -> (index: Int, rect: CGRect)? {
            guard let slot = run[Self.self] else { return nil }
            return (slot.index, run.typographicBounds.rect)
        }
    }

    var body: some View {
        display
            .overlayPreferenceValue(Text.LayoutKey.self) { layouts in
                if let text = layouts.first {
                    GeometryReader { proxy in
                        let origin = proxy[text.origin]
                        let slots = text.layout.flatMap { $0.compactMap(ToggleSlot.bounds) }
                        ForEach(slots, id: \.index) { index, rect in
                            toggle(index, size: rect.size)
                                .position(x: origin.x + rect.midX, y: origin.y + rect.midY)
                        }
                    }
                }
            }
            .task(id: revealed) {
                guard revealed != nil else { return }
                do { try await Task.sleep(for: .seconds(10)) } catch { return }
                revealed = nil
            }
            .onDisappear { revealed = nil }
    }

    private func toggle(_ index: Int, size: CGSize) -> some View {
        let visible = revealed == index
        return Button {
            revealed = visible ? nil : index
        } label: {
            HStack(spacing: 5) {
                if !visible { Text("••••").font(.system(size: 12, weight: .medium)) }
                Image(systemName: visible ? "eye.slash" : "eye")
                    .font(.system(size: 11, weight: .medium))
            }
            .foregroundStyle(Color.accentColor)
            .frame(width: size.width, height: size.height)
            .background(Color.accentColor.opacity(0.14), in: .capsule)
            .contentShape(.capsule)
        }
        .buttonStyle(.plain)
        .accessibilityLabel(visible ? "Hide value" : "Reveal value")
    }

    private var display: Text {
        var result = Text("")
        for (index, part) in value.parts.enumerated() {
            switch part {
            case .plain(let text):
                result = Text("\(result)\(Text(verbatim: text))")
            case .hidden(let text):
                let visible = revealed == index
                let space = Image(size: CGSize(width: visible ? 26 : 58, height: 21)) { _ in }
                let slot = Text(space).baselineOffset(-5).customAttribute(ToggleSlot(index: index))
                if visible { result = Text("\(result)\(Text(verbatim: text))\u{a0}") }
                result = Text("\(result)\(slot)")
            }
        }
        return result
    }
}

extension OverlayConfig {
    func display(_ text: String) -> String {
        privateMode ? PrivateText(text).masked : text
    }
}
