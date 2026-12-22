# Meetings

Hexpert can record your microphone and system audio on separate tracks and transcribe both on your Mac. It sends questions and transcript context to enabled providers in parallel. **Hide from screen sharing** is on by default, but some capture apps may still show the island.

## Start a recording

Get everyone’s permission before recording. Press **⌃⌥R**, choose **Start Recording** from the menu bar or **Settings → Meetings**, or click **Record & Join** when an upcoming call reminder appears. You can also ask the assistant to start or stop a recording and confirm in the island. macOS may request Microphone and Screen & System Audio Recording access. The system track can include other apps playing sound.

For calendar reminders, turn on **Remind me 1 minute before video calls** in **Settings → Meetings**. macOS requires Full Calendar Access to read events. Hexpert checks nearby events locally and never edits them. It looks for Google Meet, Zoom, Microsoft Teams, Webex, Slack Huddle and FaceTime links. **Join** opens the call. **Record & Join** also starts recording. Click outside the island to dismiss the reminder, or let it expire. A calendar event alone never starts recording.

## During the call

Press **⌃⌥Space** or click **Suggest** to ask what to say next. Select a provider as replies arrive. Hover over the island for follow-ups, a recap or a question about the call. Use the arrows to revisit earlier answers or **×** to hide the current one.

Choose or create instructions in **Settings → Meeting Presets**. Switch presets from the island during a call. **Settings → Meetings** controls automatic suggestions and access to past transcripts.

**Stop recording when you leave the call.** Click the red stop control beside the timer or use the menu bar or Settings. Sleep and quitting Hexpert also stop capture. Leaving the call or reaching the scheduled end time does not stop it. The two audio tracks use about 230 MB per hour in total.

Open **History** to read a transcript or choose **Show in Finder** for the audio files. To use Hexpert solely as an assistant, turn off **Meetings**. This stops an active Hexpert recording, disables reminders, hides Meeting Presets and frees the Suggest shortcut. Your history stays available.

If you also have Hex installed, **Follow recordings in the Hex app** lets Hexpert use a meeting started there. Stop that recording in Hex. New setups leave this off. Older configurations with a `hexPath` keep following Hex until you turn it off.

For the command line and MCP tools, see [MCP and CLI](mcp-and-cli.md#meeting-commands).
