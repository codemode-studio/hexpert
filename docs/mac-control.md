# Controlling your Mac

How Hexpert works with Mac apps, and how it stays under your control.

## Built-in apps

Finder, Spotlight, Contacts, Mail, Messages and Shortcuts start enabled. Turn any of them off in **Settings → Mac Control → Built-in Apps** to remove its tools and block pending actions for that integration.

With local routing on, Hexpert handles explicit contact and filename searches, literal Messages drafts, sending a dictated message, and listing or running Shortcuts on your Mac. Try “Find contact Ana Lima”, “Find files named Report.pdf”, or “Draft a message to Ana saying I’m on my way.” A named recipient needs a single matching contact with one usable number or, if there’s no number, one email address. If the match is unclear, Hexpert asks for a more specific recipient. Running a Shortcut requires approval, and so does sending in Ask First mode.

The optional d1-2B model can recognize indirect lookups such as “Look for Ana Lima in my contacts”. Requests that need writing, multiple steps, or an unsupported phrasing can go to the assistant provider. A failed local action stays local.

| Try asking | What happens |
| --- | --- |
| “Find the latest invoice in Downloads.” | The assistant can search, open and organize files. Moving files to the Trash needs approval in Ask First mode. |
| “Draft an email to Mia with the invoice attached.” | Hexpert can look up the recipient in Contacts and open a draft in Mail. You send it. |
| “Draft a message to Amor.” | Hexpert looks up the contact and opens an unsent draft in Messages (asking for Contacts permission if needed). |
| “Tell Mia I'll be there in five minutes.” | Hexpert sends an iMessage. In Ask First mode it shows you the recipient and message first. |
| “Run my Focus shortcut.” | You approve the shortcut before it runs. |

Contacts, Mail and Messages show **Allow…** until macOS gives Hexpert access. To check an app, right-click it and choose **Test**, which checks a temporary folder, a Spotlight search, a contact lookup, an enabled Mail or iMessage account, or the Shortcuts list. It can open Mail or Messages and macOS may request access. It won't send anything, create drafts, trash files or run shortcuts.

## Computer Use

On a fresh install, setup turns on **Let Hexpert Use Your Apps** and selects **Hands-Free**. Desktop control starts only after you finish setup and grant Accessibility. Screenshots also require Screen Recording. Turn it off or change how Hexpert acts in setup or **Settings → Mac Control**. A permission that’s missing shows in orange in the sidebar, with an **Allow…** button at the top of the page. Existing settings are preserved.

- **Ask First** (`supervised` in `config.json`) lets you choose apps with **Add Apps…**. The assistant can read accessible text in allowed apps, and the island asks before each click, hover, text entry, key press, drag, scroll, menu item, window move/resize, or screenshot/zoom.
- **Hands-Free** (`autonomous`) lets your local decision model and assistant control non-protected apps without asking before every step. When you ask it to send, reply or tell someone something, it sends it. When you only ask it to write a message to a person, it leaves its own wording unsent for you to check. If you are using the mouse or keyboard when it needs to take over, it waits for you to pause. Password fields, Passwords and Keychain Access remain off limits in both modes.

Hexpert can use Terminal and System Settings like any other app. In a terminal, it reads the session and types commands for you. It recognizes terminal apps by itself and uses your Mac’s default terminal unless you name another one. In Hands-Free mode, Hexpert asks before its first command in a terminal, showing the command. After you choose **Allow**, it uses that terminal without asking until you quit Hexpert or leave Hands-Free. It still asks each time before a high-risk command, such as one with `sudo` or `rm`, a force push, a deploy or a download piped into a shell, also when a coding agent in the terminal is the one asking to run it. It recognizes the usual ways to write these, so it can miss an unusual or disguised one. Pasting always asks. Before the assistant changes System Settings, it asks once per request. While Terminal or another terminal app shows a password prompt, such as one from `sudo` or `ssh`, Hexpert stops reading and typing in that app until you answer it.

Keep working in another app while Hexpert reads or operates a background window. If it needs the foreground while you’re active, the floating panel asks **Control Preview?** (with the target app’s name). Choose **Allow** to let it use that app for the rest of the request, or **Later** to pause. The pause controls appear beside the bubble. A paused request needs an explicit **Allow** and expires after 50 seconds.

During foreground control, the island names the app and a soft red glow marks the display corners. Move the pointer, click, scroll, type, switch apps or choose **Stop** to take over. **Esc twice** stops the request even in the background. The island shows **Stopped** when you take over. If a window disappears briefly, Hexpert checks again before reporting a problem.

When you start a request, Hexpert remembers which allowed window was frontmost. Ask “Where do I click?” to have it briefly outline a control. Under **Advanced**, turn off **Click and Type** to keep only reading and screenshots. **Show Hexpert’s Cursor** displays the animated cursor overlay when **Hide from screen sharing** is off.

In Hands-Free mode with local commands on and Private Mode off, a simple “switch to” request can go straight to an open window. The name must match an app name or a whole section of a window title, with exactly one allowed match. Hexpert rechecks the match before bringing it forward. For a longer request like “Go to Mail and open the latest invoice”, Hexpert can make the switch before the provider starts. “In Mail” can keep the window in the background.

For more complex requests, models vary in speed and how well they use the screen and tools. You can choose a separate model under **Mac Control → Advanced**. When local commands recognizes a named destination such as “under the North Star project”, Hexpert checks visible controls and headings for conflicting names such as “North Star Archive”. This depends on the labels the app exposes through Accessibility.

If a recognized desktop command gets only a text reply or a window inspection, Hexpert shows **No desktop action recorded** above the provider’s reply. Unresolved desktop actions stop dependent requests in the queue. A recorded input alone doesn’t prove the whole task succeeded.

The local router can prepare a helper for the frontmost allowed window while you speak. It waits for the final transcript before opening an app or clicking. Hexpert rechecks the active window and control before sending input. For a control chosen by d1, the router requires at least 90% model confidence and rejects duplicate labels with the same role. For a composed message, it checks the destination and draft before pressing Return, then looks for the message in the conversation. An unclear result stays local so you can check it before trying again.

While waiting for a control, Hexpert listens for Accessibility changes. In Hands-Free mode with **Screen Recording** access (outside Private Mode), Hexpert also keeps a rolling local window stream and on-device Vision OCR of the active non-protected window while continuous listening or an assistant request is running. Protected apps and password fields are excluded and clear any buffered frame immediately; the stream stops when continuous listening and active requests end.

Outside Private Mode, the local router can use cached text from the active window. In Hands-Free mode, Hexpert automatically includes screen context in the assistant prompt only for requests classified as desktop tasks. This can include allowed window IDs and titles, OCR from the active or requested window, and a buffered frame if the provider supports images. When Hexpert recognizes a named starting window but can’t match it uniquely, it omits the initial image and OCR. The assistant can request a window read when needed.

Images can also accompany `computer_read` for Electron and sparse windows, navigation, canvas input and visual recovery. Screenshots stay out of History (your provider may retain them). Window OCR, IDs and titles included in an assistant prompt are stored with that prompt in local History. Enabled routing logs record the active window title and OCR snippet locally. Both stay off in Private Mode. Ask First mode asks before every screenshot, including local coordinate-mapping captures for pixel actions.

When a request needs a website, Hexpert can reuse an open window by ID. With the Finder integration enabled, `computer_focus` can also open an HTTP or HTTPS address through the default browser. Specify a different browser only when the user names it. If the default handler forwards links, Hexpert checks the receiving browser against macOS’s registered handlers and the Computer Use permissions. It checks the focused page address through Accessibility. A home page can redirect to another path on the same site in a new or changed window. Hexpert stops any remaining batch steps for inspection. A document link must match its path, query and fragment. If the page can’t be confirmed, inspect the window before continuing.

Hexpert bundles [Cua Driver](https://cua.ai/docs/cua-driver/guides/use-the-sdk) and runs it locally for one window at a time, keeping the driver warm across steps in Hands-Free mode. For a curved drag, Hexpert uses the driver's screenshot coordinates and sends one continuous mouse gesture directly to the foreground app. It checks the target under each point and releases the gesture on takeover. Ask First mode asks for approval of the full gesture before capture or input.
