<p align="center">
  <img src="assets/hexpert-1024.png" alt="" width="88" />
</p>

<h1 align="center">Hexpert</h1>

<p align="center">
  <strong>A private, local-first voice assistant for Mac—powered by on-device models and the AI agents you already use.</strong>
</p>

<p align="center">
  <img width="512" alt="Hexpert finds Launch brief.pdf in Downloads and starts a Mail draft for Mia. A red Stop button sits at the top right." src="public/hexpert-overlay.png" />
</p>

Hold **⌃⌥D** and speak naturally: **“Open T3 Code in the Unblock thread”**, **“Hit send to the open thread”**, **“Stop OpenCode from running in background”**, or **“Email Mia the launch brief.”** Everyday navigation, app control, and dictation run **100% locally on your Mac** with zero cloud calls—and complex requests escalate to your own Claude, Codex, Gemini, or other [Agent Client Protocol (ACP)](https://agentclientprotocol.com) providers.

### Private & local-first by design

- **100% on-device speech & dictation:** Parakeet and Whisper run locally through the bundled [Hex](https://anoma.ly/hex/) speech engine. Your voice audio never leaves your Mac, and local dictation (**⌃⌥V**) never touches History or any cloud provider.
- **100% offline fast local actions (`d1-2B`):** Opening/stopping apps, switching threads, clicking buttons, scrolling windows, and controlling recordings run locally on Apple silicon through Hexpert's bundled Rust router (`hexpert-decide`) and Liquid AI's local `d1-2B` decision model—zero cloud tokens, zero telemetry, zero extra accounts.
- **Your accounts stay yours:** Cloud providers use your own local sign-ins, API keys are filtered out of agent environments, and all settings, notes, transcripts, and history stay on your Mac.
- **Explicit guardrails:** New setups select **Autonomous** Computer Use. Switch it off or choose **Supervised** to allow individual apps and confirm each action. Move your mouse during foreground control or press **Esc twice** to stop any request. Password fields and security apps (Passwords, Keychain, Terminal, System Settings) are always excluded, and Hide from screen sharing is on by default (using macOS's `sharingType = .none` where honored).

[Get started](#get-started) · [Shortcuts](#shortcuts) · [Providers](#providers) · [Mac integrations](#mac-integrations) · [Computer Use](#computer-use) · [MCP and CLI](#mcp-and-cli)

## Get started

[Download Hexpert for Apple silicon](https://github.com/codemode-studio/hexpert/releases/latest) and drag the app from the disk image into Applications. If you already have Hexpert, choose **Check for Updates…** from the menu bar.

You'll need macOS 26 or later on Apple silicon. You can run Hexpert **100% locally** with the on-device speech and `d1-2B` decision models, or also connect signed-in ACP providers (providers that run through `npx`, such as Claude and Codex, need Node.js; Python providers may use `uvx`).

Hexpert bundles the [Hex](https://anoma.ly/hex/) speech engine. You don't need to install or open Hex to use speech or record meetings.

1. In **Set Up Hexpert**, download the on-device speech model and the **recommended `d1-2B` local decision model** (1.1 GB) for instant offline Mac control.
2. Review **Microphone**, **Accessibility** and **Screen & System Audio Recording**. With **Computer Use** on, choose **Autonomous** for hands-free control or **Supervised** to select apps and approve each action.
3. Optionally enable your ACP providers (sign in first if needed, e.g. `claude auth login` or `codex login`) and choose **Check**.
4. Enter your name and choose **Start with Autonomous Control** or **Start Using Hexpert**, depending on your selection.

## Shortcuts

| Shortcut | Action |
| --- | --- |
| ⌃⌥D (hold) | Talk to Hexpert or correct a running request |
| Esc twice | Stop the current request and cancel active speech |
| ⌃⌥V (hold) | Dictate into the focused field or copy to the clipboard |
| ⌃⌥Space | Suggest something to say during a meeting |
| ⌃⌥R | Start or stop recording a meeting |
| ⌃⌥O | Show or hide the overlay |

Open **Settings → Speech** from the menu bar to change the voice shortcuts, microphone, model or language, turn off the microphone when not dictating (off by default to keep a 250 ms warm buffer so the first syllable isn't clipped), or enable **Stop listening when idle** with a custom timeout for continuous listening (off by default). Both voice shortcuts use the same mode, either **Hold to Talk** or **Press to Start and Stop**. Change **Show or Hide Overlay** under **Assistant**, and **Start or Stop Recording** and **Suggest Now** under **Meetings**.

To use **⌃⌘** for dictation, click the shortcut next to **Dictate Text**, hold Control and Command together in either order, then release. In Hold mode, releasing either key ends dictation, and pressing another key (such as **⌃⌘F** or **⌃⌘Space**) cancels instead of dictating. In Toggle mode, release the pair cleanly to toggle. Allow Accessibility in **Speech** for modifier-only shortcuts in other apps and pasting dictation. A single modifier or bare typing key assigned globally can interfere with other apps.

**Speech → Language** lists languages across speech models. Choose **Auto** for language detection. Hexpert keeps your current model when it supports your choice, otherwise it prefers an installed model and asks before downloading a new one. At startup, Hexpert automatically seeds the on-device speech engine with your Mac’s distinctive app names, distinctive terms from open non-protected window titles (outside Private Mode), any existing vocabulary from Hex (`~/Library/Application Support/Hex/settings.json`), and pronunciations learned when you confirm a **Did you mean…?** prompt in the island (not saved in Private Mode).

## Ask Hexpert

Hold **⌃⌥D**, speak and release. The compact island shows the provider or local icon and what Hexpert is doing. When it finishes, the island shows a local action’s result for a few seconds, or the first line of the reply, or the error, until you open it. Hover over or click the island to see the full answer. It opens by itself only when Hexpert needs you: approvals, the assistant’s questions, speech or recording problems and meeting reminders. During a meeting, answers open as they arrive.

Click the round waveform to start continuous listening and click again to stop. While quiet or when only background noise is present, the waveform stays softly lit without showing **Listening…**, and only pops up **Listening…** / **Transcribing…** when actual speech is detected. Optionally enable **Stop listening when idle** in **Settings → Speech** to automatically stop continuous listening after a chosen period of silence. While listening, you can keep talking as Hexpert works: a request Hexpert can do itself runs right away, or waits until the assistant stops using the screen, and when the assistant asks you something, your next reply answers it. Click anywhere outside the island to put an answer away. Direct commands like **Open Safari** work offline. For other speech during continuous listening, d1 estimates whether you’re addressing Hexpert. When it recognizes a request but can’t choose a local action, it can pass the request to the assistant. For 20 seconds after Hexpert replies or acts, a follow-up that d1 finds only likely to be for Hexpert also goes to the assistant, and never clicks, types or opens anything on its own. Without d1, say “Hexpert” to address the assistant. Hover over it to choose a provider or type in **Ask Hexpert**. Drag the waveform to a corner or the center of the top or bottom edge. The island opens below the waveform at the top of the screen and above it at the bottom.

**To correct a request**, hold **⌃⌥D** again and say “Use the version from Tuesday instead.” Hexpert pauses pending actions when you start speaking and sends your words when you finish. If the provider supports live corrections, the same reply continues. Otherwise Hexpert stops that reply and sends a new prompt. After a disconnect, it retries only a correction it knows never reached the provider, quoting the interrupted request for context.

**To stop a request**, click the round waveform, choose **Stop Request** in the menu bar or press **Esc** twice quickly. Moving the pointer while the corners glow also stops the request. Your partial reply stays visible. Stop declines pending approvals. It can't undo completed actions.

- **Decline** refuses a single action. Unanswered approvals expire after two minutes.
- **×** on an answer hides it while work continues.
- The red button next to a meeting timer stops the recording separately.

Your assistant remembers recent requests. After five idle minutes, Hexpert starts a fresh session if the assistant has handled 32 requests or read at least 4 MB of window data. You can still find earlier replies in **History**.

### Private Mode

Turn on **Private Mode** during setup, from the menu bar, or in **Settings → Assistant → Overlay**. It is off by default. A lock appears in the expanded island while your original request stays visible, including any sensitive details you spoke or typed. Hexpert waits for a complete reply before displaying it. On-device rules mask common phone numbers, emails, addresses, links, card numbers, CPF/CNPJ, verification codes and API tokens. Click the eye beside a masked value to reveal it for ten seconds. Click again to hide it sooner. Revealing another value hides the first. Select **Review** to see the exact action and enable approval. **Hide** conceals the details again and disables approval. Details hide automatically after ten seconds.

New private History entries omit the request text, prompt and session primer, and store masked replies. Previously saved entries are masked for display only. Detection can miss names, unusual formats and other free-form secrets. Private Mode omits automatic visual grounding (window frames and OCR) and recent local-action summaries from provider prompts, but does not otherwise filter what you explicitly send, what tools return, what appears in other apps, or what goes into separate meeting recordings and transcripts. **Hide from screen sharing** remains a separate setting.

### Routing log

To measure how well local routing handles your real requests, turn on **Log Routing Decisions** in **Settings → Assistant** (shown while **Fast Local Actions** is on). It is off by default and is never written in Private Mode. Each held, typed or continuous-listening request the local router sees, including overheard speech it decides to ignore, is appended with the router's answer and the local action's result to `~/Library/Application Support/Hexpert/routing/<YYYY-MM-DD>.jsonl`. The log stays on this Mac. Dictation is never logged. **Delete All** removes every routing log. `scripts/replay-routing` replays the logs through any build of `hexpert-decide` and lists the requests whose action changed.

### Dictate text

Hold **⌃⌥V** anywhere and speak. Allow microphone access when macOS asks. If you released the shortcut during the permission prompt, hold it again. You can also hold the round waveform to dictate and release to finish. If you start with **Dictate** in the hover tray or **Dictate Text** in the menu bar, click the waveform to finish. Press **Esc** twice to cancel.

With Accessibility access in **Settings → Speech**, Hexpert pastes your words at the cursor in the active app (restoring your clipboard afterward for text inputs). Otherwise, or in password fields and non-editable views, it copies the transcript to the clipboard. Hexpert never pastes into password fields or presses Send.

Dictation runs locally, works with Computer Use off, and leaves ongoing assistant replies alone. Dictated text stays out of History and is never sent to an ACP provider.

## Providers

Hexpert supports Claude, Codex, Grok Build, Antigravity, Gemini CLI and GitHub Copilot. For more providers, search the [ACP Registry](https://agentclientprotocol.com/get-started/registry) from **Add Provider** in setup or **Settings → Providers**.

For a registry agent, choose **Add**, review its source and version, then choose **Connect**. Only connect agents you trust. They run under your Mac account. Hexpert uses the listed package version and checks native downloads against the registry's SHA-256 checksum. If the registry supplies no checksum for a binary, Hexpert looks for a copy you already have.

For registry agents, **Connect** opens an ACP session without a prompt or tools. New providers start switched off. Enable a provider to use it, choose its model and reasoning level when available, or refresh its status. Choose **Remove Provider** in the detail pane to disconnect it.

### Set up Hexpert for your work

Ask the assistant “Help me set up Hexpert for coding and dictation.” The `plan_setup` tool returns relevant settings and suggests checks for one or more goals. It works from an existing assistant session or an external agent connected to `Hexpert mcp`. You can combine goals and change them later. Nothing is installed or enabled by asking for a plan.

| Goal | Where to start | First check |
| --- | --- | --- |
| Dictation | Choose the language, microphone and shortcut in **Speech**. | Dictate a sentence in an empty document with Computer Use off. |
| Software development | Choose a signed-in provider. Connect your project tool, such as T3 Code, to that provider. | Ask it to list projects using MCP before starting a coding thread. |
| Game development and streaming | Check the editor version and review connector permissions for Blender, Unreal or a voice service. | Read the current scene or list available voices. |
| Office work | Enable the Mac integrations you need. Check the account and workspace for a connected app such as Slack. | Find a channel or preview a spreadsheet change before writing. |
| Research and shopping | Use local routing for a site search, or a provider with search access for comparisons. | Confirm the market, currency and source links before choosing an item. |
| Meetings | Review the enabled providers and shared knowledge in **Settings**. | Check the microphone and system audio permissions before a recording. |

### Using a connected service

Hexpert runs the provider’s command-line client through the Agent Client Protocol (ACP). With local routing on, explicitly asking to use MCP, for example “List projects using the T3 Code MCP”, sends that request to the selected provider. Its adapter must expose the connection. Hexpert supplies neither the third-party service nor its credentials. A provider can start a separate coding thread through a compatible tool. Hexpert itself has one active assistant turn. Dictation and independent local actions can continue while it works.

For a recognized Claude or Codex MCP permission request, the island shows the server, tool and arguments. **Allow Once** applies to that call only. Declining, stopping or changing requests invalidates the pending approval. Hexpert declines built-in shell requests, missing tool details, arguments over 600 bytes and persistent-only approvals. An unanswered connector prompt expires after two minutes. Hexpert never retries a connector request on a backup provider. These checks cover permission prompts the adapter sends to Hexpert. A provider may already have access through its own settings. Review its permissions before connecting an account.

### What your agents receive

- **Fast local actions** run through Hexpert's bundled Rust router (`hexpert-decide`) before calling an ACP provider. Clear commands like opening/switching apps, navigating to a thread/channel/control inside an allowed Computer Use app (such as “open T3 Code in the Unblock thread” or “click Unblock”, with click approval in Supervised mode), stopping a running or background app (with confirmation), and starting/stopping a recording run locally without calling a cloud provider—even offline or when cloud providers are out of quota. In **Settings → Assistant**, choose **Download d1-2B (1.1 GB)** to install `llama-server` and Liquid AI's local `d1-2B` decision model for messy or indirect phrasing via `/v1/systemone`, or point `llamaServerPath` and `decisionModelPath` at your own files.
- **Site searches** like “Search Amazon for a USB-C hub” or “Busca en YouTube tutoriales de SwiftUI” open the results in your browser without calling a provider. This works for Amazon, YouTube, Google, Google Maps, Wikipedia, GitHub, Reddit, eBay and Stack Overflow, and requires the optional local extractor. When a compatible `extractor.gguf` is present alongside d1, Hexpert can also extract a literal draft or message locally. The router checks the words and destination before acting.
- **Local desktop plans** use d1-2B when local routing and Autonomous Computer Use are enabled. Try “Zoom in twice in Preview”, “In a new TextEdit document, type Hello”, or “Calculate 4 plus 7 on Calculator”. Hexpert can prepare a plan while you speak. Only the final request can trigger input. For a transfer to a new document, Hexpert checks the result before switching apps and checks the inserted text afterward. Rust tracks the current step, the window and any pending approval. A mixed request hands its remaining instruction to the provider after the local steps succeed. If Hexpert cannot confirm an action, it stops without replaying the input.
- **Assistant** uses one provider. Pick a provider under **Settings → Assistant** to keep it pinned. **Automatic** starts with your **Preferred Provider** (or the first enabled provider) and lets you configure a default model, effort, and speed for each enabled provider. If it fails or reports a usage limit before replying, Hexpert switches to another enabled provider, which receives your profile and enabled knowledge. Hexpert retries a new request only before any reply, tool activity or completed local steps. It never replays a spoken correction on another provider.
- **Knowledge Base** accepts quick facts, files and folders of text or PDFs. Hexpert shares your profile and enabled knowledge with the assistant when its session starts or those settings change. This can happen before you ask a question.
- **Meetings** share your profile, enabled knowledge and meeting context with *every enabled provider*, including one you enable during a recording.
- **Dictation** uses the speech engine on your Mac. Hexpert inserts the text in the app you choose without sending it to an ACP provider.

Hexpert removes `ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `XAI_API_KEY`, `GEMINI_API_KEY` and `GOOGLE_API_KEY` from the environment it passes to providers. Each agent manages its own sign-in and billing.

## Mac integrations

Finder, Spotlight, Contacts, Mail, Messages and Shortcuts start enabled. Turn any of them off in **Settings → Mac Integrations** to remove its tools and block pending actions for that integration.

With local routing on, Hexpert handles explicit contact and filename searches, literal Messages drafts, sending a dictated message, and listing or running Shortcuts on your Mac. Try “Find contact Ana Lima”, “Find files named Report.pdf”, or “Draft a message to Ana saying I’m on my way.” A named recipient needs a single matching contact with one usable number or, if there’s no number, one email address. If the match is unclear, Hexpert asks for a more specific recipient. Sending and running a Shortcut still require approval.

The optional d1-2B model can recognize indirect lookups such as “Look for Ana Lima in my contacts”. Requests that need writing, multiple steps, or an unsupported phrasing can go to the assistant provider. A failed local action stays local.

| Try asking | What happens |
| --- | --- |
| “Find the latest invoice in Downloads.” | The assistant can search, open and organize files. Moving files to the Trash needs approval. |
| “Draft an email to Mia with the invoice attached.” | Hexpert can look up the recipient in Contacts and open a draft in Mail. You send it. |
| “Draft a message to Amor.” | Hexpert looks up the contact and opens an unsent draft in Messages (asking for Contacts permission if needed). |
| “Tell Mia I'll be there in five minutes.” | The island shows the recipient and message for approval before sending an iMessage. |
| “Run my Focus shortcut.” | You approve the shortcut before it runs. |

**Test** checks a temporary folder, a Spotlight search, a contact lookup, an enabled Mail or iMessage account, or the Shortcuts list. It can open Mail or Messages and macOS may request access. It won't send anything, create drafts, trash files or run shortcuts.

## Computer Use

On a fresh install, setup preselects **Computer Use** and **Autonomous**. Desktop control starts only after you finish setup and grant Accessibility. Screenshots also require Screen Recording. Turn Computer Use off or change the mode in setup or **Settings → Computer Use**. Existing settings are preserved.

- **Supervised** lets you choose apps with **Add Apps…**. The assistant can read accessible text in allowed apps, and the island asks before each click, hover, text entry, key press, drag, scroll, menu item, window move/resize, or screenshot/zoom.
- **Autonomous (Hands-Free)** lets your local decision model and assistant control non-protected apps without asking before every step. Local workflows that type and submit a message still ask you to review it. Password fields and security apps (Passwords, Keychain, Terminal, System Settings) remain off-limits in both modes.

Keep working in another app while Hexpert reads or operates a background window. If it needs the foreground while you’re active, the island asks **Control Preview?** (with the target app’s name). Choose **Allow** to let it use that app for the rest of the request, or **Later** to pause. A paused request needs an explicit **Allow** and expires after 50 seconds.

During foreground control, the island names the app and a soft red glow marks the display corners. Move the pointer, click, scroll, type, switch apps or choose **Stop** to take over. **Esc twice** stops the request even in the background. The island shows **Stopped** when you take over. If a window disappears briefly, Hexpert checks again before reporting a problem.

When you start a request, Hexpert remembers which allowed window was frontmost. Ask “Where do I click?” to have it briefly outline a control. Turn off **Allow Interaction** to keep only reading and screenshots. **Show Assistant Cursor** displays the animated cursor overlay when **Hide from screen sharing** is off.

The local router can prepare a helper for the frontmost allowed window while you speak. It waits for the final transcript before opening an app or clicking. Hexpert rechecks the active window and control before sending input. For a control chosen by d1, the router requires at least 90% model confidence and rejects duplicate labels with the same role. For a composed message, it checks the destination and draft before pressing Return, then looks for the message in the conversation. An unclear result stays local so you can check it before trying again.

While waiting for a control, Hexpert listens for Accessibility changes. In Autonomous mode with **Screen Recording** access (outside Private Mode), Hexpert also keeps a rolling local window stream and on-device Vision OCR of the active non-protected window while continuous listening or an assistant request is running. Protected apps and password fields are excluded and clear any buffered frame immediately; the stream stops when continuous listening and active requests end.

For visual grounding in Autonomous mode (outside Private Mode), Hexpert may pass the active window's OCR summary and a compact list of open non-protected window titles to the local router and assistant prompt, and attach the buffered window frame to providers that support images (or on `computer_read` for Electron and sparse windows, post-batch canvas input, and visual recovery). Screenshots stay out of History (your provider may retain them). Active window OCR and open window titles included in an assistant prompt are stored with that prompt in local History, and enabled routing logs record the active window title and OCR snippet locally (both stay off in Private Mode). Supervised mode stays strictly on-demand and asks before every screenshot (including local coordinate-mapping captures for pixel actions).

Hexpert bundles [Cua Driver](https://cua.ai/docs/cua-driver/guides/use-the-sdk) and runs it locally for one window at a time, keeping the driver warm across steps in Autonomous mode.

## Meetings

Hexpert can record your microphone and system audio on separate tracks and transcribe both on your Mac. It sends questions and transcript context to enabled providers in parallel. **Hide from screen sharing** is on by default, but some capture apps may still show the island.

### Start a recording

Get everyone’s permission before recording. Press **⌃⌥R**, choose **Start Recording** from the menu bar or **Settings → Meetings**, or click **Record & Join** when an upcoming call reminder appears. You can also ask the assistant to start or stop a recording and confirm in the island. macOS may request Microphone and Screen & System Audio Recording access. The system track can include other apps playing sound.

For calendar reminders, turn on **Remind me 1 minute before video calls** in **Settings → Meetings**. macOS requires Full Calendar Access to read events. Hexpert checks nearby events locally and never edits them. It looks for Google Meet, Zoom, Microsoft Teams, Webex, Slack Huddle and FaceTime links. **Join** opens the call. **Record & Join** also starts recording. Click outside the island to dismiss the reminder, or let it expire. A calendar event alone never starts recording.

### During the call

Press **⌃⌥Space** or click **Suggest** to ask what to say next. Select a provider as replies arrive. Hover over the island for follow-ups, a recap or a question about the call. Use the arrows to revisit earlier answers or **×** to hide the current one.

Choose or create instructions in **Settings → Meeting Presets**. Switch presets from the island during a call. **Settings → Meetings** controls automatic suggestions and access to past transcripts.

**Stop recording when you leave the call.** Click the red stop control beside the timer or use the menu bar or Settings. Sleep and quitting Hexpert also stop capture. Leaving the call or reaching the scheduled end time does not stop it. The two audio tracks use about 230 MB per hour in total.

Open **History** to read a transcript or choose **Show in Finder** for the audio files. To use Hexpert solely as an assistant, turn off **Meetings**. This stops an active Hexpert recording, disables reminders, hides Meeting Presets and frees the Suggest shortcut. Your history stays available.

If you also have Hex installed, **Follow recordings in the Hex app** lets Hexpert use a meeting started there. Stop that recording in Hex. New setups leave this off. Older configurations with a `hexPath` keep following Hex until you turn it off.

## MCP and CLI

### Set up with an agent

Hexpert includes a settings MCP server. If you copied the app to `/Applications`, add it to Claude Code or Codex with the corresponding command. For a local build, replace `/Applications/Hexpert.app` with the absolute path to `build/Hexpert.app`.

```sh
claude mcp add hexpert -- /Applications/Hexpert.app/Contents/MacOS/Hexpert mcp
codex mcp add hexpert -- /Applications/Hexpert.app/Contents/MacOS/Hexpert mcp
```

For other agents, run `/Applications/Hexpert.app/Contents/MacOS/Hexpert` with the argument `mcp` as a stdio server. Then ask your agent to set your preferred assistant provider or turn off Messages.

| Tool | What it does |
| --- | --- |
| `plan_setup` | Suggests checks for a `goals` array containing `dictation`, `software`, `creative`, `office`, `research` or `meetings`. Also available through `Hexpert actions`. Returns only relevant settings and makes no changes. |
| `get_settings` | Reads `agents` (provider IDs, names and enabled states), `assistant`, `preferredAssistant`, speech, `privateMode`, Mac integrations, `computerUse`, profile, knowledge, meeting, preset and overlay settings |
| `update_settings` | Changes only the supplied settings, including `assistant` (a provider ID or `null` for Automatic), `preferredAssistant` (provider ID Automatic tries first, or `null` for the first enabled provider), `privateMode`, `localRouting`, `routingLog`, `decisionModelPath`, `llamaServerPath`, `talkKey`, `dictationKey`, `overlayKey`, `suggestKey`, `recordKey`, `talkMode`, `speechModel`, `speechLanguage`, `turnOffMicWhenIdle`, `autoSleepListening`, `autoSleepSeconds`, `computerUse`, `meetingsEnabled`, `meetingReminders`, `autoSuggest`, `searchMeetings` and `followHexMeetings`. For example, `{"macIntegrations":{"messages":false}}` disables Messages and preserves the other switches |
| `add_knowledge` | Adds files or folders to the knowledge base |
| `remove_knowledge` | Removes files or folders from the knowledge base |
| `write_note` | Saves a Markdown note, such as research about the company, to `~/.config/hexpert/notes/` and adds that folder to the knowledge base |
| `meeting_status` | Reports the current meeting, recording state and any recording error |
| `record_meeting` | Requests a recording with an optional `title`. Requires approval in the island |
| `stop_meeting` | Requests a stop and waits for the recording to finish. An optional `id` checks that it's the intended meeting. Requires approval |
| `list_meetings` | Lists the latest 50 meetings recorded by Hexpert |
| `get_transcript` | Reads a timestamped transcript by meeting `id` |
| `search_transcripts` | Returns up to 30 matching lines for a text `query` |

### Settings reference

The settings server edits `~/.config/hexpert/config.json`. A running Hexpert picks up changes within a couple of seconds. Meetings start enabled, with reminders off. Disable `meetingsEnabled` to turn off the meeting tools or `searchMeetings` to disable listing, reading and searching transcripts through MCP and the CLI.

For language detection, pass a compatible model and language together, for example `{"speechModel":"parakeet_v3","speechLanguage":"auto"}`. Hexpert downloads the specified model if needed.

Use distinct shortcuts for `talkKey`, `dictationKey`, `overlayKey`, `suggestKey` and `recordKey`, for example `{"dictationKey":{"key":"V","modifiers":["control","option"]},"talkMode":"hold"}`. For a modifier-only shortcut use `{"dictationKey":{"key":"Modifiers","modifiers":["control","command"]}}`. The mode can be `hold` or `toggle`. If your existing assistant shortcut is ⌃⌥V, dictation defaults to ⌃⌥D.

`{"routingLog":true}` records every local routing decision to `~/Library/Application Support/Hexpert/routing/` on this Mac. It defaults to `false` and writes nothing while `privateMode` is on.

The `macIntegrations` keys are `finder`, `spotlight`, `contacts`, `mail`, `messages` and `shortcuts`. Each takes `true` or `false`. Keys missing from `config.json` default to `true`.

For example, `{"computerUse":{"enabled":true,"autonomy":"autonomous","allowInteraction":true,"model":"gpt-6-luna","effort":"low","fastMode":true}}` enables hands-free Autonomous desktop control using a fast model and low effort while keeping your primary provider model for meetings and complex reasoning, while `{"computerUse":{"enabled":true,"autonomy":"supervised","allowedApps":["com.apple.TextEdit"],"allowInteraction":false}}` enables supervised read-only access to TextEdit. `allowedApps` replaces the list of exact bundle IDs. Pass `[]` to clear it. New app setups save `enabled: true` and `autonomy: "autonomous"`. Existing files with missing fields retain the previous defaults of `false` and `"supervised"`. Other defaults are `allowedApps` set to `[]`, `model` and `effort` set to `null` (match Assistant), and `allowInteraction`, `showCursor`, and `fastMode` set to `true`.

### Assistant tools

Only the active assistant gets the `hexpert-computer` server. Assistant tools require the `request` ID from the latest prompt so an earlier request can't use a new approval.

| Tool | What it does |
| --- | --- |
| `computer_windows` | Lists allowed windows |
| `computer_focus` | Brings a window to the front or opens/focuses an allowed app by name |
| `computer_read` | Reads a window by ID or uses the window that was active when you asked |
| `computer_highlight` | Outlines a control from the latest read |
| `computer_screenshot` | Captures an image of the window |
| `computer_zoom` | Captures a cropped high-detail image of a window region |
| `computer_click`, `computer_type`, `computer_scroll` | Interact with a control from the latest read (or scroll at window pixel coordinates with an optional `amount`). In Autonomous mode, `computer_type` with `submit: true` checks the exact draft and focused field before pressing Return. Supervised mode requires a separate key approval. |
| `computer_click_point`, `computer_hover`, `computer_key`, `computer_drag` | Click or hover at screenshot coordinates (with optional button, click count, and modifiers), press keys/hotkeys, or drag inside a window when interaction is enabled |
| `computer_menu`, `computer_window_frame` | Invoke an exact macOS menu bar item by path or move/resize an allowed window |
| `computer_batch` | Runs up to 30 steps in Autonomous mode (`click`, `click_point`, `drag`, `hover`, `type`, `key`, `keys`, `scroll`, `menu`, `wait`, `verify`, `focus`). Each key in a sequence counts separately. Batches with `drag` or `click_point` return a fresh post-batch screenshot outside Private Mode. Verify an exact output before switching apps with focus. After switching, typing requires an empty field. A failed check stops the remaining steps. |

`Hexpert actions` exposes Mac integrations over stdio. The assistant gets the enabled tools automatically. Another agent can use this server too, but only the running Hexpert can ask you to approve a message, moving files to the Trash or running a shortcut.

### Meeting commands

The CLI prints JSON. Keep Hexpert open for `status`, `record` and `stop`. Recording changes require confirmation in the island. Use the ID returned by `status` or `list` in place of `UUID`.

```sh
hexpert=/Applications/Hexpert.app/Contents/MacOS/Hexpert
"$hexpert" meetings status
"$hexpert" meetings record --title "Design review"
"$hexpert" meetings stop --id UUID
"$hexpert" meetings list
"$hexpert" meetings transcript UUID
"$hexpert" meetings search "next steps"
```

## Files

| Path | What it holds |
| --- | --- |
| `~/.config/hexpert/config.json` | Settings |
| `~/.config/hexpert/notes/` | Markdown notes saved with `write_note` |
| `~/Library/Application Support/Hexpert/history/` | One JSON Lines file per meeting and one per day of assistant requests, including prompts, replies, outcomes, model options, time to first activity and first words, and speech timings when available |
| `~/Library/Application Support/Hexpert/routing/` | Only with **Log Routing Decisions** on: one JSON Lines file per day with each request sent to the local router, its decision and the local action's outcome |
| `~/Library/Application Support/Hexpert/meetings/<UUID>/` | `meeting.json`, `transcript.rolling.ndjson` and separate 16 kHz mono audio tracks in `microphone.wav` and `system.wav` |
| `~/Library/Application Support/Hexpert/engine/` | Downloaded speech models (Parakeet Unified English is 731 MB), synced speech vocabulary (`settings.json`), auto-learned app pronunciation aliases (`learned-aliases.json`), and the engine's own logs |
| `~/Library/Application Support/Hexpert/decision/` | Optional local `llama-server` and `d1-2B` decision model (1.1 GB) downloaded from Settings for semantic local routing |
| `~/Library/Application Support/Hexpert/providers/` | Native ACP executables downloaded after confirmation |
| `~/Library/Caches/Hexpert/icons/` | ACP Registry icons |
| `~/Library/Caches/Hexpert/provider-options.json` | Cached model and reasoning options for each provider |
| `~/Library/Logs/Hexpert/` | One log per provider, useful when Test fails, and `engine.log` for the speech engine |

## Development

Building from source requires Xcode 26 or later (Swift 6.2) and Rust (`cargo`).

```sh
git clone https://github.com/codemode-studio/hexpert.git
cd hexpert
scripts/build-app.sh
open build/Hexpert.app
```

Quit any installed copy before opening a local build. They share settings, history and keyboard shortcuts.

`scripts/build-app.sh debug` builds a debug app in `build/`. To keep a local build, copy it to Applications. Rebuild from source to update it.

```sh
swift build --build-tests -Xswiftc -warnings-as-errors
swift test -Xswiftc -warnings-as-errors
swift scripts/make-icon.swift   # regenerates Support/AppIcon.icns and assets/hexpert-1024.png
```

### Computer Use benchmarks

Use the full [OSWorld 2.1 release](https://github.com/xlang-ai/OSWorld-V2/blob/osworld-v2.1/benchmark_releases/osworld-v2.1.json) for comparable desktop results. Follow the [upstream evaluation guide](https://github.com/xlang-ai/OSWorld-V2/blob/osworld-v2.1/docs/PUBLIC_EVALUATION_GUIDELINE_v2.1.md) for access to tasks and assets, the pinned Ubuntu guest, websites and scoring. Keep the checkout and run data outside this repository.

```sh
scripts/check-osworld "$OSWORLD_DIR" --manifest-only
scripts/check-osworld "$OSWORLD_DIR"
scripts/check-osworld "$OSWORLD_DIR" --results "$RUN_DIR/tasks"
```

The first check needs only the public checkout. The second checks all 108 task implementations against the release hashes. The last also checks final result files for one run. Record the release, agent, environment, step budget, completion, partial credit and any setup failures with the upstream report. Keep incomplete and subset runs separate.

Hexpert’s native driver targets macOS. A full run requires an agent adapter for the OSWorld guest. Report Mac voice, focus, permission and takeover checks separately.

### Router diagnostics

To investigate a router change, build the helper and replay your own routing logs. The script runs the helper with its home in `build/replay-home`.

```sh
cargo build --release -p hexpert-decide
decision=~/Library/Application\ Support/Hexpert/decision
scripts/replay-routing --decide target/release/hexpert-decide \
  --llama-server "$decision/llama/llama-server" --model "$decision/models/d1-2B-Q4_K_M.gguf" \
  ~/Library/Application\ Support/Hexpert/routing/*.jsonl
```

## Releases

Hexpert checks GitHub daily for updates. You can also choose **Check for Updates…** from the menu bar. Updates must be signed by the same Developer ID team.

Maintainers can publish from the **Release** workflow in GitHub Actions or run the following command.

```sh
gh workflow run release.yml -f version=0.2.0
```

Leave out the version to release one patch past the last one. The workflow tests `main`, builds the app, signs it with the Developer ID certificate, notarizes the disk image and publishes it as a GitHub release `vX.Y.Z`. The secrets it needs are listed at the top of `.github/workflows/release.yml`.

`scripts/release 0.2.0` builds the same disk image locally, signed ad hoc, and publishes nothing.
