# Providers

Hexpert does the everyday things itself. For everything else, sign in with ChatGPT or connect an AI agent you already have.

## Continue with ChatGPT

Choose **Continue with ChatGPT** in setup or **Settings → Providers**, sign in on OpenAI's page and allow Hexpert to use your ChatGPT plan. You don't need Codex, Node.js or an API key. While you sign in, Hexpert downloads its own copy of OpenAI's Codex (about 160 MB, or 180 MB on Linux) and checks it against checksums built into the app. It takes about 600 MB of disk space.

Requests count toward your ChatGPT plan. **Manage Usage** opens ChatGPT's settings, where you can see how much each app used, limit it or disconnect it. OpenAI decides which plans and workspaces can be used this way. **Sign Out** deletes the sign-in, Codex's local conversations and the download. To switch accounts, sign out and continue with the other one.

This connection is separate from the **Codex** provider, which uses the Codex command-line sign-in, settings and MCP servers you already have.

## Add a provider

Hexpert supports ChatGPT, Claude, Codex, Grok Build, Antigravity, Gemini CLI and GitHub Copilot. For more providers, search the [ACP Registry](https://agentclientprotocol.com/get-started/registry) from **Add Provider** in setup or **Settings → Providers**.

**Settings → Providers** lists connected providers in the order they answer. The first one answers. If it fails or reaches its limit, the next one does. Drag a provider by its handle to change the order. **Ready to Connect** shows the ones found on your computer. Click a connected provider to choose its model and effort, or to disconnect it. The model marked **Recommended** did best at spoken questions and desktop tasks in our own tests, weighing speed and correct answers. It isn’t selected for you, and may use more of your plan than a smaller one.

For a registry agent, choose **Add**, review its source and version, then choose **Connect**. Only connect agents you trust. They run under your Mac account. Hexpert uses the listed package version and checks native downloads against the registry's SHA-256 checksum. If the registry supplies no checksum for a binary, Hexpert looks for a copy you already have.

For registry agents, **Connect** opens an ACP session without a prompt or tools. A provider added from setup stays off until you turn it on. One added in **Settings → Providers** connects as the last one to answer.

## Set up Hexpert for your work

Ask the assistant “Help me set up Hexpert for coding and dictation.” The `plan_setup` tool returns relevant settings and suggests checks for one or more goals. It works from an existing assistant session or an external agent connected to `Hexpert mcp`. You can combine goals and change them later. Nothing is installed or enabled by asking for a plan.

| Goal | Where to start | First check |
| --- | --- | --- |
| Dictation | Choose the language, microphone and shortcut in **Voice**. | Dictate a sentence in an empty document with Computer Use off. |
| Software development | Choose a signed-in provider. Connect your project tool, such as T3 Code, to that provider. | Ask it to list projects using MCP before starting a coding thread. |
| Game development and streaming | Check the editor version and review connector permissions for Blender, Unreal or a voice service. | Read the current scene or list available voices. |
| Office work | Turn on the built-in apps you need in **Mac Control**. Check the account and workspace for a connected app such as Slack. | Find a channel or preview a spreadsheet change before writing. |
| Research and shopping | Use local routing for a site search, or a provider with search access for comparisons. | Confirm the market, currency and source links before choosing an item. |
| Meetings | Review the enabled providers and shared knowledge in **Settings**. | Check the microphone and system audio permissions before a recording. |

## Using a connected service

Hexpert runs the provider’s command-line client through the Agent Client Protocol (ACP). With local routing on, explicitly asking to use MCP, for example “List projects using the T3 Code MCP”, sends that request to the selected provider. Its adapter must expose the connection. Hexpert supplies neither the third-party service nor its credentials. A provider can start a separate coding thread through a compatible tool. Hexpert itself has one active assistant turn. Dictation and independent local actions can continue while it works.

ChatGPT and Codex skip their own review of Hexpert’s built-in tools, because Hexpert already enforces its app limits and approvals on them. For a recognized Claude, ChatGPT or Codex MCP permission request, the island shows the server, tool and arguments. **Allow Once** applies to that call only. Declining, stopping or changing requests invalidates the pending approval. Hexpert declines built-in shell requests (the assistant can still [type commands in a terminal app](mac-control.md#computer-use)), missing tool details, arguments over 600 bytes and persistent-only approvals. An unanswered connector prompt expires after two minutes. Hexpert never retries a connector request on a backup provider. These checks cover permission prompts the adapter sends to Hexpert. A provider may already have access through its own settings. Review its permissions before connecting an account.

See [Privacy](privacy.md#what-your-agents-receive) for what a provider receives.
