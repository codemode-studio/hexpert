<p align="center">
  <img src="public/bubble.webp" width="300" alt="The Hexpert bubble going from ready to listening, following a voice, then transcribing it" />
</p>

<h1 align="center">Hexpert</h1>

<p align="center">
  <strong>Your computer, by voice.</strong>
</p>

<p align="center">
  Open apps, write, and get things done by talking.<br />
  Everyday commands stay on your Mac. Bigger jobs go to the AI agent you already use.
</p>

<p align="center">
  <a href="https://codemode.studio/hexpert/downloads"><strong>Download</strong></a>
  &nbsp;·&nbsp;
  <a href="#say-it">What you can say</a>
  &nbsp;·&nbsp;
  <a href="#guides">Guides</a>
</p>

<p align="center">
  <sub>In beta. Only tested on <a href="docs/linux.md">Omarchy</a> and on macOS 26 with Apple silicon so far.</sub>
</p>

## Say it

Click the bubble and talk for as long as you like. For a single request, hold **⌃⌥D** instead.

**Hexpert does these itself, on your Mac:**

| You say | Hexpert |
| --- | --- |
| “Open T3 Code.” | Brings it to the front |
| “Draft a message to Ana saying I’m on my way.” | Leaves it ready in Messages for you to send |
| “Type this, my appointment is tomorrow at 3.” * | Types it where your cursor is |
| “Write this in TextEdit, fix the failing tests.” * | Switches to TextEdit and types it |
| “Scratch that, use a switch for push.” * | Erases what you just dictated and types the new words |
| “Ignore anything you hear until I’m back.” * | Takes no notice of a video or people talking until you say “I’m back” |
| “Stop listening.” | Stops listening until you click the bubble again |

<sub>* While the bubble is listening</sub>

**Your AI agent takes the rest:**

| You say | Hexpert |
| --- | --- |
| “Find the latest invoice in Downloads.” | Searches your files for it |
| “Draft an email to Mia with the invoice attached.” | Leaves a draft in Mail for you to send |
| “Tell Mia I’ll be there in five minutes.” | Sends it, or shows you the message first in Ask First mode |
| *A long explanation, pauses and all…* “do this in T3 Code.” | Waits until you finish, then hands over the whole thing |

Changed your mind? “Scratch everything I just said and start over” stops the agent and takes the request back.

## The bubble

It floats over whatever you’re doing. Drag it anywhere, or drop it in a corner.

<table>
  <tr>
    <td align="center" valign="top" width="16%"><img src="public/bubble-idle.png" width="110" alt="" /><br /><strong>Ready</strong><br />Click it to talk</td>
    <td align="center" valign="top" width="16%"><img src="public/bubble-listening.png" width="110" alt="" /><br /><strong>Listening</strong><br />Waiting for you to speak</td>
    <td align="center" valign="top" width="16%"><img src="public/bubble-speaking.png" width="110" alt="" /><br /><strong>Hearing you</strong><br />The bars follow your voice</td>
    <td align="center" valign="top" width="16%"><img src="public/bubble-transcribing.png" width="110" alt="" /><br /><strong>Transcribing</strong><br />Turning speech into text</td>
    <td align="center" valign="top" width="16%"><img src="public/bubble-working.png" width="110" alt="" /><br /><strong>Working</strong><br />Swaying until your request is done</td>
    <td align="center" valign="top" width="16%"><img src="public/bubble-ignoring.png" width="110" alt="" /><br /><strong>Ignoring</strong><br />Until you say you’re back</td>
  </tr>
</table>

## Private by design

- **Your voice stays on your Mac.** Speech becomes text on your Mac, and the audio is never sent anywhere.
- **So do everyday commands.** They’re recognized on your Mac, even offline.
- **No Hexpert account and no telemetry.** Claude, Codex, Grok and other agents run with your own sign-in. [See what they receive](docs/privacy.md#what-your-agents-receive).
- **You can always take over.** Press **Esc** twice at any time and Hexpert stops. Move the mouse while it’s controlling an app and it lets go right away. On Linux it goes on once you pause.
- **Your passwords are off limits.** Hexpert can’t use password fields, Passwords, Keychain Access or password managers such as Proton Pass and 1Password.

New setups start **Hands-Free**, where Hexpert uses your apps without asking about each step. It sends messages you ask it to send. It still asks before running a shortcut, once before it uses a terminal, before each high-risk command there, and once per request before its assistant changes System Settings. Choose **Ask First** to pick which apps it can use and approve every action.

## Get started

1. [Download Hexpert](https://codemode.studio/hexpert/downloads) and drag it into Applications. On Omarchy, follow [its guide](docs/linux.md) instead.
2. In **Set Up Hexpert**, download the speech model and the `d1-2B` model that recognizes everyday commands (1.1 GB).
3. Allow the microphone, Accessibility and screen recording access that Hexpert explains as it asks.
4. To take on bigger jobs, connect Claude, Codex, Grok, Antigravity, Gemini or GitHub Copilot. You can also skip this and stay fully on your Mac.

Then hold **⌃⌥D**, say “Open Safari” and let go.

| Shortcut | What it does |
| --- | --- |
| **⌃⌥D** (hold) | Talk to Hexpert |
| **⌃⌥V** (hold) | Dictate where your cursor is |
| **Esc** twice | Stop the current request and clear replies |
| **⌃⌥O** | Show or hide the bubble |
| **⌃⌥R** | Start or stop recording a meeting |
| **⌃⌥Space** | Get a suggestion during a meeting |

You can [change any of them](docs/using-hexpert.md#shortcuts).

## Guides

- **[Using Hexpert](docs/using-hexpert.md):** talking, dictating, long explanations and changing your mind
- **[Hexpert on Omarchy](docs/linux.md)** covers installing it, setup, local actions, dictation, providers, meetings and History
- **[Controlling your Mac](docs/mac-control.md):** Mail, Messages, Finder and Shortcuts, plus how Hexpert uses other apps
- **[Meetings](docs/meetings.md):** recording, transcripts and suggestions during a call
- **[Providers](docs/providers.md):** connecting AI agents and the services they can reach
- **[Privacy](docs/privacy.md):** Private Mode, what agents receive and where files live
- **[MCP and CLI](docs/mcp-and-cli.md):** letting another agent set Hexpert up, and scripting meetings
- **[Development](docs/development.md):** building from source, evaluations and releases

## Build it yourself

You’ll need Xcode 26 and Rust.

```sh
git clone https://github.com/codemode-studio/hexpert.git
cd hexpert
scripts/build-app.sh
open build/Hexpert.app
```

## License

Hexpert is open source under the [MIT License](LICENSE). The apps, models and services it works with have their own licenses.

<p align="center">
  <sub>Speech by <a href="https://anoma.ly/hex/">Hex</a> · App control by <a href="https://cua.ai/docs/cua-driver/guides/use-the-sdk">Cua Driver</a> · Agents over the <a href="https://agentclientprotocol.com">Agent Client Protocol</a></sub>
</p>
