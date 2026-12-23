# Privacy

What stays on your Mac, what your AI agents receive, and where Hexpert keeps its files.

## Private Mode

Turn on **Private Mode** during setup, from the menu bar, or in **Settings → Assistant → Overlay**. It is off by default. A lock appears in the expanded island while your original request stays visible, including any sensitive details you spoke or typed. Hexpert waits for a complete reply before displaying it. On-device rules mask common phone numbers, emails, addresses, links, card numbers, CPF/CNPJ, verification codes and API tokens. Click the eye beside a masked value to reveal it for ten seconds. Click again to hide it sooner. Revealing another value hides the first. Select **Review** to see the exact action and enable approval. **Hide** conceals the details again and disables approval. Details hide automatically after ten seconds.

New private History entries omit the request text, prompt and session primer, and store masked replies. Previously saved entries are masked for display only. Detection can miss names, unusual formats and other free-form secrets. Private Mode omits automatic visual grounding (window frames and OCR), earlier work and recent local-action summaries from provider prompts, but does not otherwise filter what you explicitly send, what tools return, what appears in other apps, or what goes into separate meeting recordings and transcripts. **Hide from screen sharing** remains a separate setting.

## What your agents receive

- **Fast local actions** run through Hexpert's bundled Rust router (`hexpert-decide`) before calling an ACP provider. Clear commands like opening/switching apps, navigating to a thread/channel/control inside an allowed Computer Use app (such as “open T3 Code in the Unblock thread” or “click Unblock”, with click approval in Supervised mode), stopping a running or background app (with confirmation), and starting/stopping a recording run locally without calling a cloud provider—even offline or when cloud providers are out of quota. In **Settings → Assistant**, choose **Download d1-2B (1.1 GB)** to install `llama-server` and Liquid AI's local `d1-2B` decision model for messy or indirect phrasing via `/v1/systemone`, or point `llamaServerPath` and `decisionModelPath` at your own files.
- **Site searches** like “Search Amazon for a USB-C hub” or “Busca en YouTube tutoriales de SwiftUI” open the results in your browser without calling a provider. This works for Amazon, YouTube, Google, Google Maps, Wikipedia, GitHub, Reddit, eBay and Stack Overflow, and requires the optional local extractor. When a compatible `extractor.gguf` is present alongside d1, Hexpert can also extract a literal draft or message locally. The router checks the words and destination before acting.
- **Local desktop plans** use d1-2B when local routing and Autonomous Computer Use are enabled. Try “Zoom in twice in Preview”, “In a new TextEdit document, type Hello”, or “Calculate 4 plus 7 on Calculator”. Hexpert can prepare a plan while you speak. Only the final request can trigger input. For a transfer to a new document, Hexpert checks the result before switching apps and checks the inserted text afterward. Rust tracks the current step, the window and any pending approval. A mixed request hands its remaining instruction to the provider after the local steps succeed. If Hexpert cannot confirm an action, it stops without replaying the input.
- **Assistant** uses one provider. Pick a provider under **Settings → Assistant** to keep it pinned. **Automatic** starts with your **Preferred Provider** (or the first enabled provider) and lets you configure a default model, effort, and speed for each enabled provider. If it fails or reports a usage limit before replying, Hexpert switches to another enabled provider, which receives your profile, enabled knowledge and earlier work. Hexpert retries a new request only before any reply, tool activity or completed local steps. It never replays a spoken correction on another provider.
- **Knowledge Base** accepts quick facts, files and folders of text or PDFs. Hexpert shares your profile and enabled knowledge with the assistant when its session starts or those settings change. This can happen before you ask a question.
- **Earlier work** gives each new assistant session your recent assistant requests and their results from History, so it can continue after a restart or on another provider. It leaves out meetings, requests Hexpert handled on your Mac and anything asked in Private Mode, and shares nothing while Private Mode is on. Turn it off in **Settings → Knowledge Base**, or choose **Show Earlier Work** there to see it and erase any of it. Erasing deletes the requests, replies and saved prompts that quote them from History and starts a new assistant session. Other replies that mention them, the routing log and transcripts your provider keeps are separate.
- **Meetings** share your profile, enabled knowledge and meeting context with *every enabled provider*, including one you enable during a recording.
- **Dictation** uses the speech engine on your Mac. Hexpert inserts the text in the app you choose without sending it to an ACP provider.

Hexpert removes `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `XAI_API_KEY`, `GEMINI_API_KEY` and `GOOGLE_API_KEY` from the environment it passes to providers. Each agent manages its own sign-in and billing.

## Routing log

To measure how well local routing handles your real requests, turn on **Log Routing Decisions** in **Settings → Assistant** (shown while **Fast Local Actions** is on). It is off by default and is never written in Private Mode. Each held, typed or continuous-listening request the local router sees, including overheard speech it decides to ignore, is appended with the router's answer and the local action's result to `~/Library/Application Support/Hexpert/routing/<YYYY-MM-DD>.jsonl`. The log stays on this Mac. Dictation with the shortcut or by holding the bubble is never logged. Words you dictate by voice during continuous listening are speech like any other: they’re saved only when **Save Voice Recordings** is also on, or when you say them in the same breath as “Type this”. To check what the speech model misheard, also turn on **Save Voice Recordings**. It keeps the audio of the last 500 spoken requests, including overheard speech, in `routing/audio/` and logs each file beside the text it produced. It is off by default and stops when the log is off or Private Mode is on. **Delete All** removes every routing log and recording. `scripts/replay-routing` replays the logs through any build of `hexpert-decide` and lists the requests whose action changed.

## Files

| Path | What it holds |
| --- | --- |
| `~/.config/hexpert/config.json` | Settings |
| `~/.config/hexpert/notes/` | Markdown notes saved with `write_note` |
| `~/Library/Application Support/Hexpert/overlay.json` | Positions of the launcher and the response panel |
| `~/Library/Application Support/Hexpert/history/` | One JSON Lines file per meeting and one per day of assistant requests, including prompts, replies, outcomes, model options, time to first activity and first words, and speech timings when available |
| `~/Library/Application Support/Hexpert/routing/` | Only with **Log Routing Decisions** on: one JSON Lines file per day with each request sent to the local router, its decision and the local action's outcome. With **Save Voice Recordings** on, `audio/` holds the last 500 spoken requests |
| `~/Library/Application Support/Hexpert/meetings/<UUID>/` | `meeting.json`, `transcript.rolling.ndjson` and separate 16 kHz mono audio tracks in `microphone.wav` and `system.wav` |
| `~/Library/Application Support/Hexpert/engine/` | Downloaded speech models (Parakeet Unified English is 731 MB), synced speech vocabulary (`settings.json`), auto-learned app pronunciation aliases (`learned-aliases.json`), and the engine's own logs |
| `~/Library/Application Support/Hexpert/decision/` | Optional local `llama-server` and `d1-2B` decision model (1.1 GB) downloaded from Settings for semantic local routing |
| `~/Library/Application Support/Hexpert/providers/` | Native ACP executables downloaded after confirmation |
| `~/Library/Caches/Hexpert/icons/` | ACP Registry icons |
| `~/Library/Caches/Hexpert/provider-options.json` | Cached model and reasoning options for each provider |
| `~/Library/Logs/Hexpert/` | One log per provider, useful when Test fails, and `engine.log` for the speech engine |
