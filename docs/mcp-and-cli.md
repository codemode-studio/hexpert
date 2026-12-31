# MCP and CLI

Let another agent set Hexpert up, or read your meetings from a script.

## Linux preview

On [Omarchy](linux.md), use the absolute path to `linux/build/hexpert` with the argument `mcp` for a stdio server. The same executable accepts the [meeting commands](#meeting-commands) below. The settings server works without a graphical session. Keep the app open for recording status, start and stop. Both changes require approval on the overlay.

| Tools | Linux behavior |
| --- | --- |
| `get_settings`, `plan_setup` | Read preferences and provider names, IDs, installation and enabled states, or request setup checks for the listed goals. Commands and arguments stay out of the response. |
| `update_settings` | Patch typed settings in `$XDG_CONFIG_HOME/hexpert/config.json` (normally `~/.config/hexpert/config.json`). Select an enabled `assistant` or pass `null` for Automatic. Install models in Settings. |
| `add_knowledge`, `remove_knowledge`, `write_note` | Update local text or PDF sources. Create a Markdown note or replace a note with the same title. Enabled sources go to providers. |
| `meeting_status`, `record_meeting`, `stop_meeting` | Available with `meetingsEnabled` on and `privateMode` off. |
| `list_meetings`, `get_transcript`, `search_transcripts` | Also require `searchMeetings` (**Let Providers Search Past Meetings**). This applies to the CLI as well. |

Linux starts with `localRouting` and `hideFromSharing` on, and with `continuousListening` on once the local decision model is installed. Providers, `shortcutsEnabled`, `rememberWork`, `annotations`, `repliesAvoidContent` (Mac only), `routingLog`, `routingAudio`, `meetingsEnabled`, `followHexMeetings`, `autoSuggest` and `searchMeetings` start off. Set `talkMode` to `"toggle"` or `"hold"`. For continuous listening, `autoSleepListening` defaults to true and `autoSleepSeconds` accepts 10–3600. The settings server can configure desktop access. Only the in-app assistant receives desktop tools, scoped to an active request.

| Linux setting | Meaning |
| --- | --- |
| `talkKey`, `dictationKey`, `overlayKey`, `suggestKey`, `recordKey`, `annotationKey` | Use distinct bindings with `shortcutsEnabled`. A single right-side modifier uses an empty modifier list, e.g. `{"key":"Right Ctrl","modifiers":[]}`. Right Alt, Right Shift and Right Super also work. For chords, use `control`, `option` (Alt), `shift` and `command` (Super), e.g. `{"key":"Left","modifiers":["control","option"]}`. |
| `computerUse` | Off by default. Patch `enabled`, `autonomy` (`supervised` for **Ask First** or `autonomous` for **Hands-Free**), `allowedApps` (exact desktop filenames), `allowInteraction`, `showCursor`, `model`, `effort` or `fastMode`. Ask before enabling or widening access. |
| `macIntegrations` | Shared config keys `finder`, `spotlight`, `contacts`, `mail`, `messages` and `shortcuts` switch the matching **Built-in Apps** on or off. |
| `allSpaces`, `position` | Show on all workspaces by default. Choose `topLeft`, `topCenter`, `topRight`, `bottomLeft`, `bottomCenter` or `bottomRight`. The UI saves manual placement in `launcherCenter` and `detachedAt`. |
| `hiddenProviders` | Built-in IDs to skip when scanning installed CLIs. Pass an empty list to show them again. Explicit `agents` entries still take precedence. |
| `decisionModelPath`, `llamaServerPath` | Use an absolute path to a readable GGUF and an installed `llama-server` on the launcher’s PATH or the managed server. Use `null` to reset either override. Set other executable paths directly in `config.json`. |
| `turnOffMicWhenIdle` | Defaults to true. Ask before keeping the microphone open. |
| `lowerOtherSound` | Defaults to true. Turns the speakers down while the user talks to Hexpert and another app plays sound. On Linux, pauses the music instead while a Bluetooth headset’s microphone is in use. |
| `vocabulary` | Words to spell a certain way, e.g. `[{"term":"tldraw","soundsLike":["TL draw"]}]`. Replaces the whole list. |
| `dictationStyle` | `polished` (default), `casual`, `notes` or `verbatim`. |
| `openAtLogin` | Defaults to false. Adds `hexpert.desktop` to `~/.config/autostart/`. An entry you edited or turned off stays as it is. |
| `meetingReminders`, `calendarPath` | Opt in to reminders and choose the absolute path to a local iCalendar file or folder. `calendarReminders` is a compatibility alias for the same switch. |

The following setup instructions and defaults describe macOS.

## Set up with an agent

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
| `update_settings` | Changes only the supplied settings, including `assistant` (a provider ID or `null` for Automatic), `preferredAssistant` (provider ID Automatic tries first, or `null` for the first enabled provider), `privateMode`, `openAtLogin`, `localRouting`, `routingLog`, `routingAudio`, `annotations`, `repliesAvoidContent`, `decisionModelPath`, `llamaServerPath`, `talkKey`, `dictationKey`, `overlayKey`, `suggestKey`, `recordKey`, `annotationKey`, `talkMode`, `dictationStyle`, `speechModel`, `speechLanguage`, `vocabulary`, `turnOffMicWhenIdle`, `lowerOtherSound`, `autoSleepListening`, `autoSleepSeconds`, `computerUse`, `meetingsEnabled`, `meetingReminders`, `autoSuggest`, `searchMeetings`, `rememberWork` and `followHexMeetings`. For example, `{"macIntegrations":{"messages":false}}` disables Messages and preserves the other switches |
| `add_knowledge` | Adds files or folders to the knowledge base |
| `remove_knowledge` | Removes files or folders from the knowledge base |
| `write_note` | Saves a Markdown note, such as research about the company, to `~/.config/hexpert/notes/` and adds that folder to the knowledge base |
| `meeting_status` | Reports the current meeting, recording state and any recording error |
| `record_meeting` | Requests a recording with an optional `title`. Requires approval in the island |
| `stop_meeting` | Requests a stop and waits for the recording to finish. An optional `id` checks that it's the intended meeting. Requires approval |
| `list_meetings` | Lists the latest 50 meetings recorded by Hexpert |
| `get_transcript` | Reads a timestamped transcript by meeting `id` |
| `search_transcripts` | Returns up to 30 matching lines for a text `query` |

## Settings reference

The settings server edits `~/.config/hexpert/config.json`. A running Hexpert picks up changes within a couple of seconds. Meetings start enabled, with reminders off. Disable `meetingsEnabled` to turn off the meeting tools or `searchMeetings` to disable listing, reading and searching transcripts through MCP and the CLI.

For language detection, pass a compatible model and language together, for example `{"speechModel":"parakeet_v3","speechLanguage":"auto"}`. Hexpert downloads the specified model if needed.

`{"vocabulary":[{"term":"tldraw","soundsLike":["TL draw"]}]}` sets the user’s own words for speech and dictation. It replaces the whole list, so read it with `get_settings` first. Each `soundsLike` spelling is replaced with the term wherever it’s heard.

`{"dictationStyle":"casual"}` changes how dictated text is written. It takes `polished` (default), `casual`, `notes` or `verbatim`.

Use distinct shortcuts for `talkKey`, `dictationKey`, `overlayKey`, `suggestKey`, `recordKey` and `annotationKey`, for example `{"dictationKey":{"key":"V","modifiers":["control","option"]},"talkMode":"hold"}`. For a modifier-only shortcut use `{"dictationKey":{"key":"Modifiers","modifiers":["control","command"]}}`. The mode can be `hold` or `toggle`. If your existing assistant shortcut is ⌃⌥V, dictation defaults to ⌃⌥D.

`{"rememberWork":false}` stops new assistant sessions from receiving your recent requests, their results and learned habits, and stops Hexpert from learning new ones. It defaults to `true`.

`{"openAtLogin":true}` opens Hexpert when you log in. New setups start with it on, and existing `config.json` files without it keep it off. If you turn Hexpert off in System Settings › General › Login Items, it stays off until you allow it there.

`{"annotations":true}` turns on [annotations](using-hexpert.md#annotate-your-screen), off by default. `annotationKey` starts and stops one.

`{"routingLog":true}` records every local routing decision to `~/Library/Application Support/Hexpert/routing/` on this Mac. It defaults to `false` and writes nothing while `privateMode` is on. Add `"routingAudio":true` to keep the audio of spoken requests too.

The `macIntegrations` keys are `finder`, `spotlight`, `contacts`, `mail`, `messages` and `shortcuts`. Each takes `true` or `false`. Keys missing from `config.json` default to `true`.

For example, `{"computerUse":{"enabled":true,"autonomy":"autonomous","allowInteraction":true,"model":"gpt-6-luna","effort":"low","fastMode":true}}` enables **Hands-Free** desktop control using a fast model and low effort while keeping your primary provider model for meetings and complex reasoning, while `{"computerUse":{"enabled":true,"autonomy":"supervised","allowedApps":["com.apple.TextEdit"],"allowInteraction":false}}` enables read-only access in **Ask First** mode to TextEdit. `allowedApps` replaces the list of exact bundle IDs. Pass `[]` to clear it. New app setups save `enabled: true` and `autonomy: "autonomous"`. Existing files with missing fields retain the previous defaults of `false` and `"supervised"`. Other defaults are `allowedApps` set to `[]`, `model` and `effort` set to `null` (match Assistant), and `allowInteraction`, `showCursor`, and `fastMode` set to `true`.

## Assistant tools

Only the active assistant gets the `hexpert-computer` server. Assistant tools require the `request` ID from the latest prompt so an earlier request can't use a new approval.

| Tool | What it does |
| --- | --- |
| `computer_windows` | Lists allowed windows |
| `computer_focus` | Focuses a window or opens an allowed app. Pass `url` alone for the default web handler. In Autonomous mode outside Private Mode, pass `window_id` and `prepare: true` to get a screenshot while the window comes forward. The next tool waits for focus. |
| `computer_read` | Reads a window by ID or uses the window that was active when you asked |
| `computer_highlight` | Outlines a control from the latest read |
| `computer_screenshot` | Captures the window and reports the image dimensions in pixels |
| `computer_zoom` | Captures a high-detail crop and reports the crop dimensions in pixels |
| `computer_click`, `computer_type`, `computer_scroll` | Interact with a control from the latest read (or scroll at window pixel coordinates with an optional `amount`). In Autonomous mode, `computer_type` with `submit: true` checks the exact draft and focused field before pressing Return. Supervised mode requires a separate key approval. |
| `computer_click_point`, `computer_hover`, `computer_key`, `computer_drag` | Click or hover at screenshot coordinates (with optional button, click count, and modifiers), press keys/hotkeys, or drag inside a window when interaction is enabled. An unmodified left drag accepts 1–128 intermediate `[x, y]` points in `via` between the usual endpoints. |
| `computer_menu`, `computer_window_frame` | Invoke an exact macOS menu bar item by path or move/resize an allowed window |
| `computer_batch` | Runs up to 30 steps in Autonomous mode (`click`, `click_point`, `drag`, `hover`, `type`, `key`, `keys`, `scroll`, `menu`, `wait`, `verify`, `focus`). Each key in a sequence counts separately. For clicks, match a full label or a complete segment separated by a bullet, dash or line break. For partial names, inspect the returned controls and select by index. Outside Private Mode, canvas edits and navigation with limited Accessibility feedback can return a window image. Each drag, including curves with `via`, checks the affected area against live frames. If the change is missing, the frame is unavailable or a dialog blocks the window, Hexpert stops and returns `needs_recovery` for inspection. Check the result before continuing. After an exact `verify`, use `focus` with a window ID, app or URL to continue in the same batch. A `type` followed by `verify` of the whole field preserves existing drafts and skips an already matching value. After switching, new text requires an empty field. A failed check stops the remaining steps. Text typed into a field with suggestions comes back with the suggestions, since typing alone chooses nothing. If Return or a click opens another page in the same window, checks follow it, while further input stops with `needs_recovery` and the new page. Finding typed text only in its own field after that is reported as `verification_warning`, never as verified. |

`Hexpert actions` exposes Mac integrations over stdio. The assistant gets the enabled tools automatically. Another agent can use this server too, but only the running Hexpert can ask you to approve sending a message, moving files to the Trash or running a shortcut.

## Meeting commands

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
