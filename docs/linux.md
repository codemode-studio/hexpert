# Hexpert on Omarchy

Hexpert for Linux is in beta and has only been tested on Omarchy. It uses a Qt Quick overlay and the same Rust decision engine as the Mac app. It targets **Wayland with Lua-based Hyprland**. Omarchy supplies the theme, language and system tray. The bubble keeps its original artwork.

## Install

Run this in a terminal. If it says there’s no package yet, [build Hexpert from source](#build-and-run).

```sh
curl -fsSL https://codemode.studio/hexpert/install.sh | sh
```

It checks the newest release’s package against its checksum, then pacman installs it with everything it needs. The Hex speech engine is inside the package, so you don’t need the Hex app. Run it again to update. Remove Hexpert with `sudo pacman -Rs hexpert`. Your settings and history stay in your home folder.

Releases have packages for x86-64 and ARM64. The ARM64 package hasn’t been tried on a real computer yet. A copy you built into `~/.local` opens before the installed one, so remove it first.

## Build and run

Run these commands from the repository root.

```sh
linux/bin/test
linux/build/hexpert
```

- **Build** with a C++17 compiler, CMake, pkg-config, Cargo, Qt 6.5 or later (Base, Declarative, SVG and Test), LayerShellQt, toml++ 3, GLib/GIO, AT-SPI 2, libxcb, Wayland client headers, `wayland-scanner` and a recent `wayland-protocols` with the staging capture, idle notification and workspace protocols. Tests also use Python 3. Run `linux/bin/build` for a rebuild.
- **Voice** needs a speech model and PipeWire. The build downloads Hex 3.9.1, about 58 MB, checks it against a pinned checksum and keeps it in `linux/build`. To use another copy of Hex, set `hexPath` to its absolute path in `config.json`. The app calls `pw-record`, `pw-dump` and `pw-play`.
- **App Control** needs Hyprland, the ability to register a stop shortcut, and `tesseract` with its English data to work apps that hide their controls. Omarchy's `grim` lets it check that nothing covers a spot before clicking. ZIP archives use `bsdtar` or `zip`.
- **Downloads** need an internet connection. Hexpert uses `bsdtar` for archives. The optional local decision model uses a Vulkan build of llama.cpp on x86-64 and ARM64.
- **Install** with `cmake --install linux/build --prefix "$HOME/.local"` if you want a launcher entry. Keep `hexpert-decide` beside `hexpert`, Hex in `../lib/hexpert`, and the install directory’s `bin` on PATH.

## Try it

Right-click the **tray icon → Settings…**. Expand the tray with the chevron if the icon is hidden. You can also right-click the **bubble → gear** or run `linux/build/hexpert --settings`. In Settings, use **Ctrl+F** to search, **Ctrl+1** to **Ctrl+9** for its pages, **Ctrl+H** for History and **Ctrl+W** to close the window. An orange line under a page names what it still needs. The page opens with the fix at the top, and both go away once it’s done.

- **Move the overlay** by dragging the bubble. Drag any reply to move it. Choose a preset under **General → Position** to reset placement. Turn off **Show on All Workspaces** to keep Hexpert on one workspace.
- **Type** by right-clicking the bubble, clicking **Ask Hexpert**, then typing `open Chromium` and pressing Enter. Try an app from your launcher. Hexpert can focus an existing window or launch a desktop entry. It asks before closing a window. A close request never force-quits the app.
- **Speak** by clicking the bubble and talking for as long as you like. With the local decision model installed, Hexpert handles each request when you pause, waits longer if you stopped mid-sentence, and the microphone stays on until you click again or stay quiet for a minute. Turning it off with the shortcut or the tray leaves a request under way running, and clicking the bubble stops both. Recognized requests can go to your provider. **Voice** lets you choose a microphone and language, with the speech model under **Advanced**. **Vocabulary** holds names to spell your way, and what Hexpert writes instead, like “TL draw” for “tldraw”. The default is Parakeet v3, which understands 25 European languages and lets you switch between them. Until you download it, Hexpert uses the model selected in Hex. The app can install, cancel and remove its own models. Models you already use with Hex stay in place.
- **Have it ignore a video or people talking** by saying so, like “I’m putting on a video, ignore anything you hear until I’m back.” The bubble turns orange and its bars slowly rise and fall until you say “I’m back” or “Voltei”, with your request after it if you like, or click the bubble. You can return over a video that’s still playing if you’re clearly louder than it. Nothing else said meanwhile is answered, saved or sent anywhere.
- **Switch workspaces** by saying or typing “Go to workspace 3”, “Next workspace”, “Previous workspace” or “Go back to the last workspace”, in English or Portuguese. Hexpert switches by itself, without a provider, and your provider can do it as part of a longer request. Both number workspaces the way your Omarchy shortcuts do on each monitor. Add what to do there, like “Go to workspace 3 and open Chromium”.
- **Dictate** by holding the bubble and releasing it, or use the tray’s **Dictate** action. Dictation stays local even while a provider is answering. Each recording lasts up to two minutes. When you finish, the text goes into the text field that has focus, or to the clipboard if there isn’t one Hexpert can use. Password fields and single-line GTK inputs always get the clipboard. In a terminal, the text goes in as one line and Hexpert never presses Enter. While `sudo`, `ssh`, `tmux`, a container or a password prompt runs in one of that terminal’s windows, dictation is copied instead. **Voice → Dictation Style** writes the text as [Polished, Casual, Notes or Verbatim](using-hexpert.md#dictate-text).
- **Keep Listening Between Requests** under **Voice** applies to the bubble and the toggle shortcut. It starts on once the local decision model is installed, because Hexpert needs the model to tell your requests from other talk. Without the model, or with it turned off, each click records one request of up to 15 seconds. Hexpert sends it a second and a half after you finish a sentence, waits a little longer if you stop midway, and sends it at once if you click again. The hold shortcut always captures a single request, sent when you let go. If you stop with 20 or more unfinished words, choose **Do it**, **Copy it** or **Cancel**. With **Handle Simple Commands on This Computer** on, say “Type this”, dictate, use “scratch that” to correct the draft, then say “finish dictation” to insert it. **Stop Listening When Idle** defaults to 60 seconds. Choose 10 seconds to 60 minutes or turn it off. **Turn Off Microphone Between Uses** is on by default. Turning it off keeps the microphone open between requests, with a short buffer in memory. In Private Mode and with **Handle Simple Commands on This Computer** off, each click also records a single request. During meetings it does too, but only a second click or the 15 seconds sends it. You don’t have to start with “Hexpert”. During a call in any app, it acts only on speech that says “Hexpert” or is clearly a request, and drops everything else. While another app plays sound, Hexpert uses PipeWire’s echo cancellation to tell your voice from the speakers, and turns the speakers down until a second after you finish talking. With a Bluetooth headset’s microphone, it pauses the music instead and plays it again a few seconds after the microphone closes. Turn both off with **Lower Other Sound While You Talk**.
- **Show or hide** the overlay with a left-click on the tray icon or `--show`, `--hide` and `--toggle`. Use `--hidden` to start in the tray. Hiding cancels speech input. Use **Stop Request** for an assistant reply and **Stop Recording** for a meeting.

### Keyboard shortcuts

Turn on **Voice → Global Shortcuts** to register session-only Hyprland bindings. Choose **Hold to Talk** or **Press to Start and Stop** for voice and dictation. Settings reports conflicts and leaves existing bindings alone. The meeting bindings are available when Meetings is on.

To change a shortcut, click its current binding and press the new keys. For a single modifier, press and release **Right Ctrl**, **Right Alt**, **Right Shift** or **Right Super**. In Hold mode, keep it down until listening starts. Press **Esc** to cancel editing.

| Shortcut | Action |
| --- | --- |
| Ctrl+Alt+D | Talk to Hexpert |
| Ctrl+Alt+V | Dictate |
| Ctrl+Alt+O | Show or hide the overlay |
| Ctrl+Alt+R | Start or stop a recording |
| Ctrl+Alt+Space | Suggest an answer |
| Ctrl+Alt+A | Start or stop an annotation, when **Labs → Annotations** is on |
| Esc twice | Cancel speech, stop the current request and clear replies |

## Local actions and providers

**Handle Simple Commands on This Computer** uses local rules by default. Install the optional **d1-2B** model (1.1 GB) in Assistant for more flexible phrasing. Hexpert verifies both the model and llama.cpp downloads before installing them. The rules keep working while the model loads or if it fails. Advanced users can set absolute `decisionModelPath` and `llamaServerPath` values in the config file. For local site searches, put a compatible `extractor.gguf` in the data folder’s `decision/` directory or next to a manually configured model. Restart Hexpert. Confirm a recognized search before it opens your browser.

With a new profile, Hexpert detects installed CLIs and leaves them disabled. It checks the launcher's PATH, Omarchy account wrappers and common user locations including Mise shims and local package manager bins. A detected CLI may still require an ACP adapter. Sign in with the provider’s own CLI, then choose **Connect** in **Providers**. Click a connected provider to choose its model or disconnect it. **Add Provider** lists the ACP Registry and built-in providers that aren’t installed yet. A registry download stays disconnected until you connect it. Package providers may download software through `npx` or `uvx` when first started. Enable only providers you trust. They run as your Linux user, with their own credentials and file access. Hexpert removes common API key variables and declines provider requests for permissions, file operations and terminal access through ACP.

The selected provider starts ahead of time. A request the local router delegates goes to the first provider in **Settings → Providers**. With local routing off, assistant requests go straight to the provider. If it fails before returning text or using a tool, the next one can answer. After a quota error, Hexpert favors the others for ten minutes. Drag providers to change their order. To restrict where requests go, connect only one or choose it from the menu in the open bubble. A reply shows just the answer and stays until your next request. Click it to ask a follow-up, look back at earlier replies or see how long it took. To close it sooner, point at it and click the **X** in its corner. Pressing **Esc** twice, or clicking the bubble to stop Hexpert, clears every reply. Hexpert keeps an earlier reply beside the new one when you’ll want both, such as two options to compare. You can also say “don’t erase your messages” to keep them all, or “clear the messages”. Private Mode shows one reply at a time. Click the bubble to stop a request, or **Stop** while Hexpert controls an app. Reopen a dismissed reply from the tray. When the assistant asks a question, use a choice, speak or type an answer. “The second one” works too. You can also say yes or no to an approval, except in Private Mode. Hexpert resumes the same conversation.

Profile details, instructions and enabled files from **Memory** go into new provider conversations. Add text files, PDFs or folders using the desktop picker or by dropping them in Settings. PDF text extraction uses `pdftotext`. Subfolders count toward the shared context limit. Removing a source leaves the original files alone. **Remember Between Sessions** optionally includes recent successful exchanges. Review or delete individual exchanges with **Earlier Work → Show**. **Forget** resets that context and keeps History. With remembering on, Hexpert can also learn lasting preferences from what you say. Review and erase habits in **Memory**. Turn remembering off to stop sharing them.

## Desktop control

**App Control → Built-in Apps** switches file management, file search, contacts, mail, messages and shortcuts on or off. A row says what to add when something it needs is missing. Mail and messages open drafts in the registered app. Hexpert asks before passing local attachments to `xdg-email`. Check that the files appear in the draft before sending. Put local vCards in `~/.local/share/hexpert/contacts/` and trusted `.desktop` shortcuts in `~/.config/hexpert/shortcuts/`. Hexpert asks before running a shortcut or moving files to the Trash. Enabled providers can receive results, including matching contact details and file content.

**Let Hexpert Use Your Apps** starts off. In **Ask First**, use **Add Apps** to choose which apps Hexpert can inspect. It asks before sharing a screenshot or interacting. In **Hands-Free**, Hexpert can inspect and operate supported apps without per-action approval. It asks before changing system settings. Turn off **Advanced → Click and Type** for read-only use. Approved providers can receive window titles, visible text and images. Review apps and sensitive documents before enabling access.

In Hands-Free mode, when you name an app or window and it uniquely matches the active window, Hexpert can include a capture of that window with the request. Text-only providers can receive visible text and controls instead. Private Mode turns off this automatic context.

**Browsers and Electron apps** let accessibility tools read their fields but not edit them. Hexpert pastes there instead, for dictation and for typing, then puts your clipboard back. It does the same in apps such as Unblock that list a field as editable and then refuse the edit. When an app shows accessibility tools nothing at all, dictation asks fcitx5, Omarchy’s input method, whether a text field has focus. The borrowed text is marked so Omarchy's clipboard history skips it. If the clipboard holds a password, Hexpert inserts nothing. Dictated text is then copied, which replaces it.

**Copy or insert text** by asking, such as “Copy that summary to my clipboard” or “Insert my last dictation here”. Copying needs no app access and leaves the text on your clipboard. Inserting needs **App Control** and puts the text at the cursor of the field you’re using, keeping what’s already there. It never sends it. Text can have line breaks and up to 20,000 characters. For your last dictation, Hexpert fills in the words itself, so your provider doesn’t have to repeat them. That part is off in Private Mode.

**Background tasks** let Hexpert work on a website while you keep using your computer. Say or type **“in the background”**, such as “In the background, find the cheapest flight to Lisbon on May 3”. Hexpert does it in its own browser on a hidden desktop, so your windows, pointer, keyboard and clipboard stay yours. The bubble shows the task with a **Stop** button, brings up any question it has, and shows the answer when it’s done.

- It needs **Hands-Free**, and Omarchy already includes everything else. One task runs at a time.
- It can’t use the apps, tabs or sign-ins on your own desktop. For sites that need an account, choose **App Control → Sign In to Sites**, sign in once, then close that browser.
- **Esc twice** stops it too. Moving the pointer doesn’t.

**Apps that hide their controls**, such as Electron apps, need no special setup. Hexpert reads the text in a picture of the window on this computer, clicks where that text is, and checks that typed text appeared. Your pointer moves to each click. In Hands-Free mode your provider also gets a small numbered picture of the window with your request and after each call. It can send several steps at once. Hexpert waits for the text each step names, and stops before a step whose text isn’t there. Hexpert stops at anything that looks like a password prompt. It reads Latin letters best, and icons only through your provider. Dictating into these apps gives you **Copy to Clipboard**, and Hexpert can only watch one while it’s the window in front. Private Mode turns off clicking by position.

Press **Esc twice** to stop a desktop task. You can use the mouse and keyboard while one runs: Hexpert lets go right away, waits until your hands have been still for a second, looks at the window again and goes on. Hexpert checks that it has the right window, and that the spot it is about to click hasn't changed. Protected apps, terminals and password fields are unavailable. If you stop a task, check which steps completed before trying again.

## Annotate your screen

Show a coding agent what you mean by pointing at it. Turn on **Labs → Annotations**, then say “Start an annotation”, press **Ctrl+Alt+A**, or use the tray menu or the bubble’s right-click panel. Your assistant can start one too, and asks you first.

Talk while you point. Hexpert outlines what you rest the pointer on and notes it with what you said. Clicks still reach your apps and are noted too. To mark a gap or an area, hold **Alt** and drag. The app below doesn’t get that drag. To finish, say “Stop annotation”, click the bubble, press the shortcut again or press **Esc** twice. An annotation ends by itself after 30 minutes.

Then say where it should go. “Send it to T3 Code” types one line there that points to your notes, and sends it. This also works with Claude, OpenCode, Codex, ChatGPT and Conductor, and needs **App Control**. “Paste it into T3 Code” leaves it for you to send. Hexpert doesn’t type in terminals, so “Send it to Claude in my terminal” copies the line for you to paste. Your assistant handles other places, such as a thread or an editor. The other tool has to be able to read files on this computer. For one that can’t, choose **Copy to Clipboard**.

Unlike the Mac app, Hexpert doesn’t record a video here. It takes pictures of the window in front while you point at it, and each note keeps only the part it’s about. Protected apps, terminals and windows that ask for a password are left out. In an app that hides its controls, Hexpert reads the text on screen and recognizes a password prompt by its words. The bar next to the bubble shows what it heard last, and tells you when it can’t picture the window you’re on.

## Keep an eye on things

Ask your assistant to tell you when something in a window is done, such as a coding agent, a build or a download. You can also say “Keep choosing Allow once in this thread until it's done”, and Hexpert answers that thread's prompts with the one-time choice until its work ends. It never chooses “Always allow” or answers password prompts, and asks you about anything that goes further. You can also ask for something later or regularly, such as a reminder. Hexpert keeps checking after the reply and speaks up when there is news. **Settings → Monitors** lists everything it's watching or has scheduled, with the next run and how the last one went. Pause one with its switch, or use the **…** menu to run it now or delete it. To add or change one, ask Hexpert. You can also stop one by right-clicking the bubble or from the tray menu. Hexpert has to be running, so turn on **General → Open at Login**. After a restart it checks every watched window right away, and tells you what it dropped if it was closed for more than a day.

Watching a window needs App Control. Checks stay on this computer and never bring the window forward. When the change happens, your provider gets that window's text to write the outcome, with no tools unless you planned a task. In Private Mode, Hexpert reports the change itself. **Browsers and Electron apps** stop updating while their workspace is hidden, so Hexpert notices the change once the window is on screen again.

## Meetings and History

Turn on **Meetings** and get everyone’s consent before recording. Capture includes the microphone and all audio playing through the selected system output. Start or stop from the tray, Settings or the recording shortcut. Hexpert saves separate audio tracks and a rolling transcript locally. Stop recording when a call ends. Quitting or a system sleep notification also stops a Hexpert recording. Skipping final transcription keeps the audio and can leave the transcript incomplete.

For local call reminders, turn on **Meetings → Remind Me Before Video Calls** and choose an iCalendar file or folder. The reminder comes one minute before a call and never starts recording by itself. Reminders let you choose whether to record.

**Share Transcript for Questions** applies to one meeting. It permits all enabled providers to receive transcript context with your questions, recaps, follow-ups and suggestions. Turning on automatic suggestions can send context when someone asks a question. Changing the enabled providers resets sharing. **Labs → Follow Recordings in the Hex App** follows an existing Hex meeting, and appears when the Hex app is installed. Stop that recording in Hex.

**History** searches saved conversations and meetings. Open a meeting to read the transcript, play either track or ask a question. Deleting a recorded meeting removes its audio, transcript and answers. For a followed meeting, deleting the answers leaves the original in Hex. The [MCP server and meeting CLI](mcp-and-cli.md#linux-preview) have separate transcript access controls.

## Privacy and local files

**Private Mode** masks new replies, skips new request history, hides saved history, disables meeting access and stops active recording. It still lets you ask providers questions. Your provider’s own retention policy applies. **Log Routing Decisions** and **Save Voice Recordings** are separate opt-ins in **Labs**. Logs can include ignored speech. Audio retention is capped at 500 clips. Private requests and dedicated dictation bypass these logs.

**Hide from screen sharing** starts on. Hyprland's `no_screen_share` rule masks the overlay, Settings and supported file choosers with black rectangles in compositor captures. Direct display capture (including KMS recording) can still show everything. The shell draws the tray icon. The overlay requests keyboard input only while editing. Session-only rules and shortcuts leave Hyprland configuration files untouched. Omarchy theme colors, shell overrides, rounding and language changes apply live.

| Default location | Contents |
| --- | --- |
| `~/.config/hexpert/` | Live-reloaded `config.json`, Markdown notes in `notes/` and desktop shortcuts in `shortcuts/` |
| `~/.local/share/hexpert/` | `habits.json`, `monitors.json`, `annotations/`, `contacts/`, `history/`, `meetings/`, `routing/`, speech models in `engine/`, local models in `decision/`, provider working directories in `providers/` and downloaded executables in `agents/` |
| `$XDG_RUNTIME_DIR/hexpert.sock` | Local commands for the running app |

The preview honors `XDG_CONFIG_HOME` and `XDG_DATA_HOME`. The Mac updater does not run on Linux. Run the install command again to update, or rebuild a copy you built yourself.

### Optional window exclusion on Hyprland 0.57.2

With **Hide from screen sharing** on, the optional Hexpert privacy plugin uses Hyprland's workspace renderer for supported full-monitor captures. This leaves the desktop behind Hexpert visible. Screenshots cropped from a full output also work. The normal rules stay active for unsupported cases, including direct region requests, special workspaces and outputs with other protected windows. The plugin cannot change how a direct display recorder captures video. Check a sample in your sharing app first.

This plugin runs inside Hyprland. A crash can end your desktop session. Save your work before testing. Build with the headers for your running version and a C++23 compiler, Pixman, libdrm and libeis development files. Nothing loads automatically.

```sh
cmake -S linux/hyprland -B linux/build/hyprland -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build/hyprland
hyprctl plugin load "$PWD/linux/build/hyprland/hexpert-privacy.so"
```

To switch back to the built-in mask, run `hyprctl plugin unload "$PWD/linux/build/hyprland/hexpert-privacy.so"`. Unload before rebuilding or updating Hyprland. Logging out also unloads the plugin.
