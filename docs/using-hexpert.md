# Using Hexpert

Everything you can do with the bubble, your voice and the keyboard. New here? Start with the [README](../README.md).

## Install and set up

[Download Hexpert for Apple silicon](https://github.com/codemode-studio/hexpert/releases/latest) and drag the app from the disk image into Applications. If you already have Hexpert, choose **Check for Updates…** from the menu bar.

You'll need macOS 26 or later on Apple silicon. You can run Hexpert **100% locally** with the on-device speech and `d1-2B` decision models, or also connect signed-in ACP providers (providers that run through `npx`, such as Claude and Codex, need Node.js; Python providers may use `uvx`).

Hexpert bundles the [Hex](https://anoma.ly/hex/) speech engine. You don't need to install or open Hex to use speech or record meetings.

1. In **Set Up Hexpert**, download the on-device speech model and the **recommended `d1-2B` local decision model** (1.1 GB) for instant offline Mac control.
2. Review **Microphone**, **Accessibility** and **Screen & System Audio Recording**. With **Let Hexpert Use Your Apps** on, choose **Hands-Free**, or **Ask First** to select apps and approve each action.
3. Optionally enable your ACP providers (sign in first if needed, e.g. `claude auth login` or `codex login`) and choose **Check**.
4. Turn off **Open at Login** if you’d rather open Hexpert yourself. Enter your name and choose **Start Hands-Free** or **Start Using Hexpert**, depending on your selection.

## Shortcuts

| Shortcut | Action |
| --- | --- |
| ⌃⌥D (hold) | Talk to Hexpert or correct a running request |
| Esc twice | Stop the current request, cancel active speech and clear replies |
| ⌃⌥V (hold) | Dictate into the focused field or copy to the clipboard |
| ⌃⌥Space | Suggest something to say during a meeting |
| ⌃⌥R | Start or stop recording a meeting |
| ⌃⌥O | Show or hide the overlay |
| ⌃⌥A | Start or stop an annotation, when **Annotations** is on in **Settings → Labs** |

Open **Settings → Voice** from the menu bar to change the voice shortcuts, microphone, model or language, turn off the microphone when not dictating (off by default to keep a 250 ms warm buffer so the first syllable isn't clipped), or enable **Stop Listening When Idle** with a custom timeout for continuous listening (off by default). Both voice shortcuts use the same mode, either **Hold to Talk** or **Press to Start and Stop**. Change **Show or Hide Overlay** under **Assistant**, and **Start or Stop Recording** and **Suggest Now** under **Meetings**.

To use **⌃⌘** for dictation, click the shortcut next to **Dictate Text**, hold Control and Command together in either order, then release. In Hold mode, releasing either key ends dictation, and pressing another key (such as **⌃⌘F** or **⌃⌘Space**) cancels instead of dictating. In Toggle mode, release the pair cleanly to toggle. Allow Accessibility in **Settings** for modifier-only shortcuts in other apps and pasting dictation. A single modifier or bare typing key assigned globally can interfere with other apps.

**Voice → Language** lists languages across speech models. Choose **Auto** for language detection. Hexpert keeps your current model when it supports your choice, otherwise it prefers an installed model and asks before downloading a new one. **Voice → Vocabulary** holds names and words to spell your way, in requests and dictation. Under **Misheard As**, list what Hexpert writes instead, like “TL draw” for “tldraw”. Each one is replaced wherever it appears, so leave out ordinary phrases. Changes apply right away. When Hexpert hears a name wrong and sees how it’s really spelled, like a colleague’s in Slack, it adds it to this list by itself, unless **Remember Between Sessions** is off or Private Mode is on. Hexpert also seeds the on-device speech engine by itself with your Mac’s distinctive app names, distinctive terms from open non-protected window titles (outside Private Mode), any existing vocabulary from Hex (`~/Library/Application Support/Hex/settings.json`), and pronunciations learned when you confirm a **Did you mean…?** prompt in the island (not saved in Private Mode).

## Ask for something

Hold **⌃⌥D**, speak and release. **Listening…**, **Transcribing…**, progress, and alerts stay beside the bubble. The bubble sways while the assistant works on your request, and straightens when it needs an answer from you or hears you speak. Local confirmations disappear after a few seconds. Questions and approval prompts show there too, and you can answer them out loud. Replies open in a separate panel. Hexpert asks for a short summary. If a provider writes more, choose **Show full reply** to read the rest. Click the reply to open follow-up controls. It stays on screen until your next request, and clicking elsewhere leaves it alone. To close it sooner, point at it and click the **X** in its corner, or press **Esc** twice to clear every reply. Hexpert keeps an earlier reply beside the new one when you’ll want both, such as two options to compare. You can also say “don’t erase your messages” to keep them all, or “clear the messages”. Drag any reply to move it. With **Keep Replies Off Content** on in **Settings → Labs**, replies look for an empty spot near the bubble, and again when the window in front changes. One you dragged stays where you put it. Private Mode shows one reply at a time. In Private Mode, click **Answer ready** beside the bubble to open the masked reply.

Drag the bubble anywhere. Drop it near a corner or the top center of the screen to snap it into place. The status, questions and approval prompts move with it. Replies and meeting views hang below them, and move down when one of them appears. Drag a reply away to keep it somewhere else, and drag it back under the bubble to attach it again. Hexpert remembers both positions on this Mac. Right-click the bubble to choose a provider or type in **Ask Hexpert**. These controls move down when a status appears, and close when you send. **⌃⌥O** hides or shows the entire overlay.

## Keep listening

Click the bubble to start continuous listening and click again to stop, along with any request under way. Turning listening off with **⌃⌥D** or the menu bar, or letting it stop on its own, leaves the request running. While quiet or when only background noise is present, the bubble stays blue without showing **Listening…**. It turns red and shows **Listening…** only when it hears speech. The label stays put while you pause mid-sentence, until Hexpert has understood the request. Optionally enable **Stop Listening When Idle** in **Settings → Voice → Advanced** to automatically stop continuous listening after a chosen period of silence.

While listening, you can keep talking as Hexpert works: a request Hexpert can do itself runs right away, or waits until the assistant stops using the screen, and when the assistant asks you something, your next reply answers it. When the question lists choices, say its number, like “Option 2” or “the second one”, or its label. Opening an app by name, like “Open T3 Code”, still happens right away instead of answering. If you only asked to open something and your choice is on screen, Hexpert clicks it without waiting for the provider.

### Have it ignore everything for a while

When a video is about to play or people are talking, tell Hexpert in your own words, in English or Portuguese: “Go idle”, “Can you enter idle mode?”, “Take a break for a while”, “I’ll be right back” or “I’m putting on a video, ignore anything you hear until I’m back.” The bubble turns orange and its bars sink to dots that slowly rise and fall, and nothing said after that is answered, acted on, saved or kept for later. Work already under way goes on. Ask for something in the same breath, like “Open Code, then don’t respond until I ask”, and Hexpert does that first.

To return, say so however it comes out: “I’m back”, “Voltei”, “Wake up”, “Are you there?” or its name, with your request right after it if you like: “Okay, I’m back. Open Slack.” During a call, “Can you hear me?” is taken as meant for the other people. You can return over a video that’s still playing, because Hexpert listens for a voice clearly louder than what the room has been playing. If the video is as loud as you are, pause it first, or click the bubble or press **⌃⌥D**. Until the video stops, Hexpert keeps to the louder voice, so its narrator isn’t taken for you.

Asking for quiet work, like “Keep going and don’t distract me”, doesn’t turn this on. To turn the microphone off instead, say “Stop listening”.

### What counts as talking to Hexpert

You never have to start with “Hexpert”. Direct commands like **Open Safari** work offline. For other speech during continuous listening, d1 estimates whether you’re addressing Hexpert, using your last request and its reply for three minutes, so you can follow up with just “And in Portuguese?”. It can also open, switch to or quit an app when you phrase it your own way, like “Can you put Calculator in front of me?”, and asks **Did you mean…?** when the app’s name is unclear. When it recognizes a request but can’t choose a local action, it can pass the request to the assistant. To check that it hears you, ask “Can you hear me?”. It answers right away.

**While something plays**, Hexpert keeps the sound of your speakers out of what it hears, so a song’s lyrics or a video don’t count as requests. When you talk, it turns the other sound down and brings it back a second after you finish. Turn that off with **Lower Other Sound While You Talk** in **Settings → Voice → Advanced**. With Bluetooth headphones and during calls, Hexpert leaves the volume alone. On Linux, when you talk or dictate through a Bluetooth headset’s own microphone, the same setting pauses your music and plays it again a few seconds after the microphone closes, once the headset is back to full sound quality.

**During a call**, in any app or while recording a meeting, continuous listening is stricter, because the microphone also hears people talking to each other. d1 lets a request through only when it’s clearly for Hexpert, like “Play some jazz on Spotify”, and misses some. To be sure, say its name: “Hexpert, open my notes.” That passes on the sentence and what follows, not what was said before it, and if you pause after “Hexpert…”, your next phrase counts too. Everything else is dropped without being saved or sent. Answering a question or approving an action by voice always needs the name during a call, so nobody else can do it. Anyone can still say “Stop”. The island shows **Listening for clear requests** while people talk. Holding the shortcut works as usual.

While Hexpert is working and for three minutes afterward, d1 also knows a conversation is under way, which helps it recognize short follow-ups like “Make it darker”. Speech that d1 finds only likely to be for Hexpert also goes to the assistant, and never clicks or types on its own. Without d1, nothing can tell a request from talk in the room, so continuous listening needs the name. Holding the shortcut doesn’t.

## Music and volume

Say “Skip this song”, “Pause the music”, “Turn the volume down a bit” or “Volume to 30%”, in English or Portuguese. Hexpert does it itself, without a provider, even while the assistant works on something else. Name the player to be specific, like “Skip this song on Spotify”. While continuous listening is on, short words like “Next” or “Louder” only count while something is playing. To play something in particular, like “Play some jazz”, Hexpert asks the assistant.

## Change your mind or add more

**To explain something long**, keep talking while continuous listening is on. Hexpert acts soon after a finished sentence, and waits up to about five seconds when you stop mid-thought, joining the rest to what you already said. A request of 20 words or more waits a moment longer, and so do the parts of a message, goal or description you dictate. Hexpert then does it, or does it in the app you name, like “do this in T3 Code”. If you keep explaining after it starts, the rest joins the same work. A long explanation reaches the assistant even when Hexpert isn’t sure it was meant for it. If you stop listening before it acts, it asks **Should I do this?** Choose **Do it** or **Copy it**, or say where to do it. A command like “Stop listening” or “Open T3 Code” still runs right away, even while Hexpert is waiting for the rest.

**To correct a request**, hold **⌃⌥D** again and say “Use the version from Tuesday instead.” The current work carries on while you speak, and your words are sent when you finish. If the provider supports live corrections, the same reply continues. Otherwise Hexpert stops that reply and sends a new prompt. After a disconnect, it retries only a correction it knows never reached the provider, quoting the interrupted request for context.

**To take a request back**, say “Scratch that” or “Scratch everything I just said and start over”. Hexpert stops the provider and tells it to disregard that request. Say what you want instead right away, like “Scratch that, make it blue”, or start again when you’re ready. It can’t undo what was already done in an app.

**To add work while Hexpert is busy**, start a typed or continuously spoken request with “After that…” or “Then…”. With local routing enabled, the island shows how many requests are queued. Hexpert starts each one after the previous reply finishes. Correcting the running request keeps the queue. A clarification pauses it. Stopping or failing a request clears the remaining work and marks it Stopped in **History**.

**To ask something else mid-task**, just ask. If it isn’t a correction, Hexpert answers it and then finishes what it was doing.

**To teach Hexpert how you work**, tell it, like “From now on, send replies to Ana without showing me first”, or correct it the same way twice. It saves a short habit, shows **Learned** under its reply and follows it in every later session. Habits never skip an approval. Say “Forget that” to drop one, or erase it in **Settings → Memory**. Hexpert doesn’t learn in Private Mode or with **Remember Between Sessions** off.

**To do something again**, say “Again” or “One more time” within three minutes. Hexpert repeats a scroll right away. For other requests it asks before sending, posting, paying, buying or deleting anything twice, unless you name it, like “Send that to Ana again”.

**To turn Hexpert off by voice**, say “Go to sleep” or “Stop listening” to end continuous listening, which also stops the current request. Click the bubble to start again. Say “Quit Hexpert” or “Close yourself” to close it. Hexpert asks before quitting, and you can answer by voice. **Quit Hexpert** is also in the bubble’s right-click controls and the menu bar.

**To stop a request**, click the bubble, choose **Stop Request** in the menu bar or press **Esc** twice quickly. Moving the pointer while the corners glow also stops the request. Stopping yourself also clears the replies on screen. Moving the pointer leaves earlier ones up. To read what was written so far, choose **Show Answer** in the bubble’s right-click controls. Stop declines pending approvals. It can't undo completed actions.

- **Decline** refuses a single action. Unanswered approvals expire after two minutes.
- Clicking outside a reply hides it while work continues. Right-click the bubble and choose **Show Answer** to reopen it.
- Choose **Stop Recording** in the menu bar to end a meeting recording separately.

## Keep an eye on things

Ask “Monitor this thread and tell me when it’s ready” or “Let me know when that build finishes”. Hexpert keeps checking the window after it replies, every minute unless you say how often, without bringing the window forward. When it’s done, Hexpert plays a sound and shows the outcome, which stays until you dismiss it. Add what should happen next, like “and then ask it to open the PR”, and Hexpert does that too. Say “every time” to keep watching.

To let a coding agent work through its permission prompts, say “Keep choosing Allow once in this Claude thread until it’s done”. Hexpert reads each prompt, chooses the one-time answer when it fits what you allowed, and stops when that thread finishes. It checks every minute, never chooses “Always allow”, never answers password prompts, and asks you about anything that goes further. Say “Stop approving” to end it sooner. This needs **Hands-Free** mode.

The window has to stay open. Hexpert recognizes the thread, tab or row you meant, so you can open another one in a list that still shows it. If it’s out of view for half an hour, Hexpert tells you once and keeps checking. Watching needs **Let Hexpert Use Your Apps** in **Settings → Mac Control**.

For something later or regular, say “Remind me in 20 minutes to call Ana” or “Every weekday at 9, summarize my open pull requests”. Hexpert has to be running, so keep **Open at Login** on in **Settings → General**. A one-time task that is up to an hour late still runs, and Hexpert tells you about one it missed. A daily time missed by more than ten minutes waits for the next one.

News waits while you’re speaking, in a meeting or in the middle of another request. Monitors continue after Hexpert restarts, except those you start in Private Mode. When it opens, it checks every watched window right away. If it was closed for more than a day, it stops outdated watches and one-time tasks and tells you which ones. To stop one, say “Stop watching that”, right-click the bubble and click the eye, or use the menu bar.

**Settings → Monitors** lists everything Hexpert is watching or has scheduled, with the next run and how the last one went. Turn one off to pause it, or open its **…** menu to run it now or delete it. A one-time task whose time passes while it’s paused doesn’t run by itself, but you can still run it from the menu. To add or change one, ask Hexpert.

## Annotate your screen

Show a coding agent what you mean by pointing at it. Turn on **Annotations** in **Settings → Labs**, then say “Start an annotation”, press **⌃⌥A**, or use the menu bar or the bubble’s right-click controls.

Talk while you point. Hexpert records the display the pointer is on, outlines what you rest the pointer on, and notes it with what you said. Clicks still reach your apps and are noted too. To mark a gap or an area, hold **⌥** and draw. Everything you say goes into the annotation, so the voice shortcuts and continuous listening pause until it ends.

To finish, say “Stop annotation”, click the bubble, press the shortcut again or press **Esc** twice. An annotation ends by itself after 30 minutes. Hexpert then shows each note with a picture of the part of the screen it’s about. Click one to open it.

Then say where it should go:

| You say | Hexpert |
| --- | --- |
| “Send it to T3 Code” | Types a line pointing to your annotation in T3 Code and sends it. This also works with Claude, OpenCode, Codex, ChatGPT and Conductor |
| “Paste it into T3 Code” | Types the line and leaves it for you to send |
| “Send it to Claude in my terminal”, “Send it to Cursor” | Asks your assistant to find the right place and do the same |
| “Do what I asked in the annotation” | Gives it to Hexpert’s own assistant |

Sending needs **Let Hexpert Use Your Apps**. The other tool opens the notes and pictures itself, so it has to be able to read files on your Mac. For one that can’t, such as a chat, choose **Copy to Clipboard** and paste the notes.

Hexpert only names things in apps that describe themselves to Accessibility. Elsewhere the note has the window, your words and the picture. Password managers and other protected apps never appear in the recording, and the app you’re using disappears from it while it asks for a password.

## Pick up where you left off

Hexpert remembers what you were working on after you quit, update or switch providers. Ask “What were we working on?”, “Back to the launch page” or “What did we decide about the deadline?”. Each new session starts with your recent requests from **History** and what came of them, including corrections and anything that was stopped or failed. That covers roughly your last 50 requests in detail and older ones in brief. If something is further back, Hexpert says it doesn’t have it.

After five idle minutes, Hexpert starts a fresh session if the assistant has handled 32 requests or read at least 4 MB of window data. Your earlier work carries over.

To see what Hexpert remembers, choose **Show…** next to **Earlier Work** in **Settings → Memory**. Erase one request with its trash button, or choose **Erase All** to delete every assistant request and reply from History. Meetings stay. Erasing can’t be undone. Turn off **Remember Between Sessions** to keep sessions separate without deleting anything. Private Mode requests are never carried over.

## Dictate text

Hold **⌃⌥V** anywhere and speak. Allow microphone access when macOS asks. If you released the shortcut during the permission prompt, hold it again. You can also hold the bubble to dictate and release to finish. If you start with **Dictate** in the bubble’s right-click controls or **Dictate Text** in the menu bar, click the bubble to finish. Press **Esc** twice to cancel.

With Accessibility access, Hexpert pastes your words at the cursor in the active app (restoring your clipboard afterward for text inputs). Otherwise, or in password fields and non-editable views, it copies the transcript to the clipboard. Hexpert never pastes into password fields or presses Send.

**Voice → Dictation Style** sets how the text is written:

| Style | What you get |
| --- | --- |
| **Polished** (default) | Full sentences without “um” and “uh”. In English, “gonna” becomes “going to” |
| **Casual** | Like a text message: lowercase start, no final period |
| **Notes** | Short lines, and a bulleted list for several items. Say “new line”, “new paragraph” or “bullet” to break lines yourself |
| **Verbatim** | The exact words from the speech model |

While continuous listening is on, say “Type this”, “Type what I’m going to say” or “Write this in T3 Code” and keep talking. Hexpert switches to the named app first, then types each phrase into the selected text box until you say “Done”, stay quiet for 30 seconds, press **Esc** twice or click the bubble. “Stop” or “Cancel” ends it without typing those words, and “Stop listening” or “Quit Hexpert” still work. If you switch apps or no text box is selected, Hexpert stops dictating and leaves the last words on the clipboard. It never presses Send. Say “Scratch that” to erase the last phrase, or “Scratch everything I just said” to erase all you dictated since you started, and keep talking. Hexpert erases only words it typed itself, and only while they’re still right before the cursor. Because each phrase is typed before the next one is heard, Notes puts these on separate lines without bullets unless you say “bullet”.

Dictation runs locally, works with Computer Use off, and leaves ongoing assistant replies alone. Dictated text stays out of History and is never sent to an ACP provider.
