# Hexpert

Hexpert is a private, local-first desktop assistant that lets people navigate their computer and get things done as they speak. Speech recognition, local dictation, and fast desktop routing run on-device via the bundled [Hex](https://anoma.ly/hex/) speech engine and a shared cross-platform Rust decision core (`crates/hexpert-decide` + Liquid AI `d1-2B` over local `llama-server`). Complex, creative, or multi-step requests escalate to the user's own Agent Client Protocol (ACP) providers (Claude, Codex, Gemini, etc.). Meetings are optional.

The architecture is a shared Rust core (`crates/`) paired with thin native UI shells: AppKit and SwiftUI built with SwiftPM for macOS 26 or later on Apple silicon today, with Linux/Wayland planned on the same Rust core (Windows is not a current target).

## Non-negotiables

1. **Local-first and fast.** Speech, dictation, and everyday desktop control run on-device before waking a cloud provider: Tier 0 rules decide in `< 1 ms` and local `d1-2B` (`/v1/systemone`) in `~250 ms`. Prefer exposing clean capabilities and live context to the decision model over hardcoding brittle verb lists. Prime the selected ACP provider ahead of time (and all enabled providers in parallel when a meeting starts) so escalated answers stream with visible time-to-first-words. Keep dictation local and independent of assistant activity.
2. **Invisible when hidden, interruptible when driving.** The island is a non-activating panel so it never takes focus, and with Hide from screen sharing on (default) every window sets `sharingType = .none` (a legacy macOS setting newer capture APIs may ignore—don't promise more). Dropping `sharingType = .none` or making the panel steal focus is a bug. Whenever Hexpert drives the desktop—whether supervised or autonomous—moving the mouse (`AssistantControl.watchPointer`) or pressing `Esc` twice stops it immediately (on Linux, using the mouse or keyboard makes it let go at once and go on when the user pauses, and only `Esc` twice ends the request), and password fields, password prompts in terminals and protected security apps (`ComputerUseSettings.canAdd`) are always off-limits.
3. **Private by design: accounts and data stay local.** Audio, dictation, local models, settings, notes, transcripts, and history stay on this Mac with zero telemetry. ACP providers use the user's own sign-ins; keep API key stripping in `ShellEnvironment.forAgents()`. Computer Use is opt-in during onboarding or Settings and supports both Supervised mode (**Ask First** in the UI: per-app allowlist + per-action approval) and Autonomous / Full Desktop mode (**Hands-Free** in the UI: all non-protected apps with live cursor/HUD and instant takeover, asking once before Hexpert uses a terminal, before every high-risk command there (`TerminalRisk`), and once per request before the assistant changes System Settings). Updates install only when signed by the same Developer ID team (`CodeSignatureVerifier`).

## How we build

Go after big ideas with small, plain systems. Existing complexity isn't a reason to keep it, and impressive architecture isn't a reason to add it. Find the constraint that actually matters and build the least that makes the right behavior obvious. Think before cutting, and keep the scope to what was asked.

Treat these as defaults. When one gets in the way of the task, say which and why, and wait for a yes before working around it.

## Glossary

- **you** means the agent reading this file.
- **user** means the person using Hexpert.
- **agent** means a coding agent that configures Hexpert through `Hexpert mcp`. Depending on context, that may include you.
- **decision engine** means the bundled Rust stdio helper (`crates/hexpert-decide`, driven by `DecisionEngine`) that routes requests locally before calling a cloud provider.
- **decision model** means the optional on-device System One GGUF (`d1-2B`, installed via `DecisionModelStore` and served over loopback `/v1/systemone` by `llama-server`).
- **provider** means an ACP agent like Claude or Codex: an `AgentSpec` in config, run by `AgentSession`.
- **assistant** means the active provider session for escalated spoken and typed requests, with its own tools, approvals, and history.
- **autonomy mode** means the Computer Use execution policy in `ComputerUseSettings` (Supervised vs Autonomous / Full Desktop).
- **meeting** means a recording in Hexpert, or a call followed through the separate Hex app when enabled. Both produce a rolling transcript.
- **Them** and **You** are transcript speakers: system audio is everyone else, the microphone is the user.
- **primer** means the first prompt of a provider session (profile, instructions, and enabled knowledge).
- **monitor** means something Hexpert keeps doing after a turn ends (`MonitorEngine`, run by `MonitorRunner`): watching a window for a sign, or running a scheduled task. Checks are local; only news wakes the assistant.
- **request** means a spoken or typed command sent to the local router/assistant, or a meeting question sent to enabled providers. Each reply is an **attempt**.
- **annotation** means what the user showed while talking, pointing and drawing, turned into notes with pictures for an agent (`Annotator`, `AnnotationNote`; `annotation.cpp` on Linux, which takes window pictures instead of a video).
- **card** means one request and its answers in the island.
- **preset** means a built-in set of meeting instructions (`InstructionPreset`).
- **knowledge** means files and folders included in the primer (`KnowledgeSource`).

## Sharp edges

1. **Killing by pattern.** Never `pkill`, `killall`, or kill a PID found by name. The user's installed `/Applications/Hexpert.app` (`dev.donnes.hexpert`) is usually running with its own agents and `llama-server`. Start dev builds with `&`, keep `$!`, and stop only that PID.
2. **Writing the live state.** Every build reads and writes `~/.config/hexpert/config.json` (auto-reloaded by the running app), `notes/`, `~/Library/Application Support/Hexpert/{history,meetings,engine,decision,providers}/` and `monitors.json`, `~/Library/Logs/Hexpert/`, and `~/Library/Caches/Hexpert/`. Run dev builds with `CFFIXED_USER_HOME=<scratch folder>` so all state stays isolated. Never edit real config or history to test.
3. **Starting a real meeting.** Recording in Hexpert or following Hex can start the user's cloud providers on their quota and write to History. Ask before recording; use a fake provider or simulated meeting instead.
4. **Taking the user's screen.** Posting real mouse or keyboard events moves the user's cursor and types into their work. Drive dev builds with `cua-driver` or read-only Accessibility queries, and capture windows with `screencapture -l <window id>`, never full-screen captures. Settings and Set Up Hexpert activate the app and take focus, so ask before opening them while the user works.
5. **Publishing a release.** `gh workflow run release.yml` signs, notarizes, and publishes an update to every installed copy. Run it only when asked. Add `-f test_build=true` for a signed build that isn't published, instead of compiling on the user's Mac. Use `scripts/release <version>` for local ad-hoc DMG builds.

## Done means everywhere

A change usually breaks by working where you tried it and nowhere else. Before you call it done, go through this list and say which entries the change touched:

- **Onboarding, Settings, and MCP.** New settings belong on their page in `Sources/Hexpert/*Page.swift` (experimental ones in `LabsPage`), and anything a feature can't work without in `SetupNeed`, which puts it in the sidebar and at the top of its page (and `SetupView` when needed on day one), `update_settings` / `get_settings` in `SettingsMCP`, hand-edited `config.json`, and the tables in `docs/mcp-and-cli.md`.
- **Entry points.** Check the island (compact pill, right-click controls, floating glass tooltips), voice shortcuts (`talkKey`, `dictationKey`, `overlayKey`, `suggestKey`, `recordKey`, `annotationKey`, double `Esc`), the menu bar, and the typed ask field.
- **Local router & providers.** Keep Tier 0 rules, Tier 1 `d1-2B` (`/v1/systemone`), and ACP providers (Claude, Codex) degrading gracefully when `d1-2B` isn't installed, an agent lacks options or steering, or a provider fails/hits a limit.
- **Contracts.** `config.json`, history JSONL, `hexpert-decide` JSON-RPC, and MCP tool schemas are read across versions and tools. Add fields with defaults; never rename or remove them. `ConfigStoreTests`, `HistoryTests`, `DecisionEngineTests`, and `SettingsMCPTests` cover them.
- **Failure paths.** Check missing speech/decision models, denied permissions, protected apps, password fields, failed providers, and mid-action mouse takeover or `Esc Esc` stop. Show problems clearly on the card or in Settings.
- **Reverse states.** Every action needs a way out and a visible state: install/cancel/remove models, enable/disable autonomy, collapse/expand, show/hide, stopped answers labelled Stopped.
- **Screen sharing.** Every window, panel, and floating HUD/cursor overlay honors Hide from screen sharing.

## Layout

- `crates/hexpert-decide/` is the zero-dependency Rust cross-platform local decision core (`rules.rs` Tier 0 fast path, `systemone.rs` loopback `llama-server` `/v1/systemone` client, stdio JSON-RPC). Keep platform-independent routing and matching here so macOS and future Linux shells share one brain.
- `Sources/HexpertCore/` holds macOS/Swift core logic: ACP client (`AgentSession`), assistant conversation, `DecisionEngine`, `DecisionModelStore`, `ComputerUse` / `LocalComputerAction` / `CuaDriver`, MCP servers, speech/recording, config, knowledge, history, and updater. Keep logic here so it tests without launching the app.
- `Sources/Hexpert/` is the thin macOS app shell (main-actor isolated): `Coordinator`, `OverlayPanel`, `OverlayView`, `SetupView`, `SettingsView`, `MacApps`, `ComputerAccess`, and `Updater/`. Keep views thin and put coordination in `Coordinator`.
- `Sources/HexpertCore/Instructions/*.md` is everything providers are told about how to answer and act, built into both the Mac and Linux apps. Change it there, never in one platform's code, and use `[mac]` or `[linux]` lines only where the tools differ. `Instructions.swift` describes the format.
- `Tests/HexpertCoreTests/` tests Swift core; `crates/hexpert-decide/src/main.rs` holds Rust unit tests.
- `Support/`, `assets/`, `public/`, and `scripts/` hold bundle metadata, icons, README media, and build/release scripts. `docs/` holds the user guides and the development reference.

## Running

- `scripts/build-app.sh debug` builds `build/Hexpert.app` including `Contents/Helpers/hexpert-decide`. Omit `debug` for a release build.
- Launch isolated and keep `$!`: write `<scratch>/home/.config/hexpert/config.json` with `{"setupComplete":true,"agents":[],"followHexMeetings":false}` and run `CFFIXED_USER_HOME=<scratch>/home build/Hexpert.app/Contents/MacOS/Hexpert &`.
- With `/Applications/Hexpert.app` running, global hotkeys belong to it; drive dev builds via `cua-driver`, `hexpert-decide` stdio, or transcript fixtures.
- `CFFIXED_USER_HOME=<scratch>/home build/Hexpert.app/Contents/MacOS/Hexpert mcp` runs the settings MCP server on stdio against the same isolated config.
- Logs: `/usr/bin/log stream --level info --predicate 'subsystem == "dev.donnes.hexpert"'` (full path; zsh has a `log` builtin) plus provider logs under `Library/Logs/Hexpert/`. Stop only the PIDs you started; `hexpert-decide`, `llama-server`, and agents exit with the app.

## Verifying

- Run what CI runs before every push: `cargo test --workspace`, `swift build --build-tests -Xswiftc -warnings-as-errors`, and `swift test -Xswiftc -warnings-as-errors`. While iterating, use `swift test --filter <Suite>`.
- Test behavior that can break: local decision routing (`rules` + `systemone` response validation + `pick_control`), `DecisionModelStore` checksum/extract/remove, `LocalComputerAction` / `ComputerUse` safety guards, config/history decoding, ACP handling, MCP tools, and update checks. Skip tests for layout and copy.
- Extend an existing test before adding one. A bug fix's test must fail before the fix. No sleeps, polling, or wall-clock assertions; tests write only to temporary folders.
- Verify decision-model changes against a real local `d1-2B` GGUF via `hexpert-decide` stdio and report real latency numbers. For visual changes, capture before/after `screencapture -l <window id>` with `hideFromSharing` set to `false` in the isolated config.
- After editing icon drawing, run `swift scripts/make-icon.swift` and commit `Support/AppIcon.icns` and `assets/hexpert-1024.png` together.

## Conventions

- Complexity belongs at the boundary: ACP quirks in `AgentSession`, `llama-server` HTTP in `systemone.rs`, Hex CLI/files in `Hex`, AppKit panel behavior in `OverlayPanel`. Keep coordinators and views thin.
- MCP tools decode arguments, update config via `ConfigStore`, and return a short reply.
- Prefer inferred types. No force unwraps or `try!` on user, disk, or agent input.
- Default to no comments; write one line only for a constraint, external quirk, or invariant the code can't show.
- User-facing errors state what happened in a short sentence and pass through the provider's own error text.

## Commits and pull requests

- Work lands on `main`. Push only when asked, and open a PR only when asked.
- Use plain-language conventional commits, e.g. `feat: add decision-model UI routing and autonomous desktop mode`. `scripts/release-notes` builds release notes from `feat` and `fix` subjects.
- A PR body states the problem, the fix, and how it was verified. UI changes include before/after screenshots; motion includes a short video. Never commit evidence.
- One request is one commit or PR.

## Documentation

Most changes need no documentation; agents can read the code. `README.md` is the short front page and `docs/` holds the details. Update the matching guide, and the README when its claims change, in the same change whenever settings, shortcuts, onboarding, privacy guarantees, MCP tools, or file paths change. Keep plans, research notes, and scratch files out of the repo (use `build/` only for gitignored local build outputs).
