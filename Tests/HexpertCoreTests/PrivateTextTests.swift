import Testing
@testable import HexpertCore

struct PrivateTextTests {
    @Test func masksStructuredValuesSeparately() {
        let value = PrivateText("📬 alex+demo@example.com or +55 (11) 90000-0000")
        #expect(value.masked == "📬 •••• or ••••")
        #expect(value.parts == [.plain("📬 "), .hidden("alex+demo@example.com"), .plain(" or "), .hidden("+55 (11) 90000-0000")])
        #expect(PrivateText("Opened an unsent draft in Messages.").masked == "Opened an unsent draft in Messages.")
        #expect(PrivateText("Meet at 10:30 for 20 minutes.").masked == "Meet at 10:30 for 20 minutes.")
    }

    @Test(arguments: [
        "4111 1111 1111 1111", "4111-1111-1111-1111", "4111111111111111",
        "123.456.789-09", "12.345.678/0001-90", "12345678000190", "12345678909",
        "+1 (202) 555-0142", "11900000000", "OTP 4321", "código: 123456", "code is 123-456",
        "sk-proj-EXAMPLE_fake_KEY000", "API_KEY=sampleFakeToken", "Bearer abcdefg.example.demo",
        "https://example.com/?email=demo@example.org",
    ])
    func masksWholeValues(_ value: String) {
        #expect(PrivateText(value).masked == "••••")
    }
}

extension PrivateTextTests {
    @Test func privateInstructionsFollowTheCurrentTurnWithoutChangingTheRequest() {
        let text = "Find alex@example.com"
        let task = Prompts.task(text, at: .now, requestID: "current", privateMode: true)
        #expect(task.contains("Private Mode"))
        #expect(task.contains("Request ID current"))
        #expect(task.hasSuffix(text))
        #expect(!Prompts.task(text, at: .now).contains("Private Mode"))
        #expect(Prompts.ask(name: "Demo", newLines: [], request: .recap, privateMode: true).contains("Private Mode"))
    }
}
