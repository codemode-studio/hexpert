# Development

For the Qt Quick shell, dependencies and Linux tests, see [Hexpert on Omarchy](linux.md).

Building the macOS app from source requires Xcode 26 or later (Swift 6.2) and Rust (`cargo`).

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

## Evaluate multi-app requests

Run `scripts/evaluate-desktop desk-check` without a provider to exercise window selection, typing, verification and navigation across three simulated apps. The test opens an offscreen WebKit workspace with synthetic people, email, messages and projects. Its buttons record attempted sends and runs locally. No mailbox, social account or coding project is connected.

The other workspace cases use your CLI sign-in and consume provider quota. Each run starts a fresh session with the selected provider, verifies the model and effort it accepted, then sends the simulated task. The provider sees the synthetic workspace, including window images when supported. The actions server exposes only clarification and setup planning. No change to the installed app’s provider selection is needed.

```sh
scripts/evaluate-desktop stack-voice --provider codex --model gpt-6.3-astra --effort medium
scripts/evaluate-desktop stack-voice --provider codex --model gpt-6-luna --effort medium
scripts/evaluate-desktop stack-voice --provider claude --model sonnet --effort medium
scripts/evaluate-desktop stack-voice --provider grok --model grok-4.7 --effort medium
scripts/evaluate-desktop stack-voice --provider antigravity --model gemini-4-neon --effort medium
```

- `navigate` starts in another app. It checks that the requested email stays open, that no drafts changed and that the answer contains the ticket and meeting time.
- `stack` asks for a Gmail reply, a LinkedIn follow-up and a new T3 Code draft in the right project. The time, issue and ticket are available only inside the email.
- `stack-voice` starts with both sites closed and feeds synthesized speech through the installed Parakeet v3 model without using the microphone.
- `followups` gives the instructions in three separate turns with a different ticket and meeting time.
- `queued` routes both follow-ups through Hexpert’s request queue while the first provider turn is active. It checks that the time and ticket survive across turns.
- `correction` redirects the provider after it opens Gmail. Only the new meeting time should appear in the unsent draft.
- `drafts` checks a new message’s recipient, subject and body.
- `ambiguous` gives two profiles the same name, company and job. `resume` answers the clarification in a second turn. `occupied` puts an unsent draft in the target conversation. `missing` leaves only a similarly named project.

Check `step-00.jpg` for the starting screen, the numbered images for each action and `drafts.json` for the final fields and attempted submissions. Each evaluation prints its folder under `build/`. The `run.json` file includes the request, router output, selected provider and model, setup and priming times, per-turn duration and input timings. The task clock starts after provider setup, any speech recognition and the first local routing decision. Native app permissions, real website layouts and network delays need separate checks.

## Evaluate drawing and recovery

Run `scripts/evaluate-desktop` to check two known gestures against a disposable Excalidraw board. The first run downloads checksum-pinned editor assets into `build/`. Calibration and `scripts/evaluate-desktop stroke` (a continuous curve and a small closed loop) use no provider.

The following cases use the same provider, model and effort flags as the workspace cases. The provider sees synthetic window titles and images of the test board. Each case starts a fresh session with Hexpert’s assistant prompt, Computer Use tools and batch executor. The local router uses d1 when installed.

```sh
scripts/evaluate-desktop shapes
scripts/evaluate-desktop recovery
scripts/evaluate-desktop dialog
scripts/evaluate-desktop duck --model gpt-6.3-astra --effort medium
scripts/evaluate-desktop voice --model gpt-6.3-astra --effort medium
scripts/evaluate-desktop launch --model gpt-6.3-astra --effort medium
```

`shapes` checks the size, order and spacing of two shapes. `recovery` drops a drag and `dialog` interrupts input with a simulated file picker. Both check that the batch stops and the final board contains exactly the requested pair.

`duck` and `voice` start with a different window in focus. `launch` starts without an editor window or a title hint and simulates the default web handler opening the local board. The drawing checks cover both freehand and geometric side views. Inspect the picture too. The script defaults to `gpt-6-luna` at `low` effort independently of your saved preferences. Pass `--model` and `--effort` to reproduce a particular Computer Use configuration.

`voice` and `launch` feed synthesized audio to the installed Hexpert speech helper and a temporary copy of the Parakeet v3 model. They never open the microphone. The test driver delivers input inside offscreen WebKit. Native input, browser selection, screen capture, focus changes and takeover need separate checks on a Mac.

Each run prints its folder under `build/` with the editable `drawing.excalidraw`, `result.jpg` and `run.json` containing the request, route, provider options, reply and input timings. Input times are relative to the provider request. Keep these local.

## Computer Use benchmarks

Use the full [OSWorld 2.1 release](https://github.com/xlang-ai/OSWorld-V2/blob/osworld-v2.1/benchmark_releases/osworld-v2.1.json) for comparable desktop results. Follow the [upstream evaluation guide](https://github.com/xlang-ai/OSWorld-V2/blob/osworld-v2.1/docs/PUBLIC_EVALUATION_GUIDELINE_v2.1.md) for access to tasks and assets, the pinned Ubuntu guest, websites and scoring. Keep the checkout and run data outside this repository.

```sh
scripts/check-osworld "$OSWORLD_DIR" --manifest-only
scripts/check-osworld "$OSWORLD_DIR"
scripts/check-osworld "$OSWORLD_DIR" --results "$RUN_DIR/tasks"
```

The first check needs only the public checkout. The second checks all 108 task implementations against the release hashes. The last also checks final result files for one run. Record the release, agent, environment, step budget, completion, partial credit and any setup failures with the upstream report. Keep incomplete and subset runs separate.

Hexpert’s native driver targets macOS. A full run requires an agent adapter for the OSWorld guest. Report Mac voice, focus, permission and takeover checks separately.

## Router diagnostics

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

The workflow also builds Omarchy packages for x86-64 and ARM64 with `scripts/release-linux 0.2.0`. It needs Podman or Docker, builds against Omarchy’s stable mirror, runs the Linux tests, and installs the package in a clean container with `linux/install.sh`. The site links to a release’s files by name, so keep the names if you change the scripts.
