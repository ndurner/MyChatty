# MyChatty

<p align="center">
  <img src="docs/assets/mychatty-hero.png" alt="MyChatty rendering a real Gemma Markdown conversation" width="420">
</p>

MyChatty is a Qt Quick AI chat client backed by a shared C++ core library. It
was started as a cross-platform Qt implementation of a ChatGPT-like app with a
native desktop/mobile UI, streaming model responses, a CLI for live API probes,
and JSON export compatibility with the older
[ndurner/oai_chat](https://github.com/ndurner/oai_chat) project.

The project deliberately keeps provider logic out of the QML layer. The app and
CLI both use `mychatty_core`, so provider bugs can be reproduced from a terminal
without duplicating request serialization or streaming parsing code.

## Features

- Qt Quick chat UI with a start screen, sidebar recents, settings sheet,
  model/effort selector, attachment menu, and assistant action buttons.
- Conversation branching: assistant messages expose a `Fork` action that starts
  a new conversation with the same history up to that response.
- User message actions: copy or edit user bubbles from the long-press menu, or
  from hover buttons on desktop. Editing a user message truncates later
  assistant responses and regenerates from the amended message with the
  currently selected model and effort.
- Markdown rendering for assistant messages, including bold text, code fences,
  tables, links, and bare URLs.
- Streaming responses
- Two-level provider/model selector for OpenAI, OpenRouter, NVIDIA, and Claude Platform.
- Model catalog entries for GPT-6.3 Astra, GPT-6.2 Sol, GPT-6.1 Terra, GPT-6 Luna, Gemini 4, Gemini Helium,
  OpenRouter models, and live-tested NVIDIA NIM models.
- OpenRouter provider pinning for region-specific GLM-5.3, Kimi K3, and
  GLM-5.3 Flash routes.
- Settings for OpenAI, OpenRouter, NVIDIA, Claude Platform, and Exa API keys plus Custom
  instructions.
- Web search settings for provider-backed search and optional
  [Exa](https://exa.ai/) search.
- Optional Code Interpreter plugin for local JavaScript evaluation.
- Optional native Microsoft 365 connection for Outlook, calendars, Teams, meetings, OneDrive and SharePoint on Windows and macOS.
- Optional Web Browser plugin that opens web pages in a local Qt
  WebView, converts the rendered DOM to Markdown, caches line-range text slices,
  and can provide sequential screenshot tiles when enabled in Advanced Settings.
- Local conversation persistence with a Recents sidebar.
- Share/export to an `oai_chat`-style JSON shape: a top-level `messages` array
  containing system, user, and assistant messages.
- OpenAI text-to-speech read-aloud support for assistant messages.
- CLI dry-runs, cached live calls, raw JSON output, and optional OpenAI web
  search probing.

## Project Layout

```text
src/app/          Qt app entry point
src/app/qml/      QML views and controls
src/core/         Shared provider, storage, Markdown, settings, and TTS code
src/cli/          Terminal client using the shared core
tests/            Qt Test coverage for core behavior
third_party/      Vendored third-party code and license texts
```

The main build targets are:

- `MyChatty`: the Qt Quick application.
- `mychatty-cli`: the provider test CLI.
- `mychatty_core_tests`: focused core unit tests.

## Requirements

- CMake 3.25 or newer.
- Qt 6.8 or newer with Core, Gui, Network, Qml, Quick, Quick Controls 2,
  Quick Dialogs 2, Test, and WebView.
- A C++20 compiler.
- API keys for live provider calls:
  - `OPENAI_API_KEY` for OpenAI Responses and text-to-speech.
  - `OPENROUTER_API_KEY` for OpenRouter.
  - `NVIDIA_API_KEY` for NVIDIA NIM.
  - `ANTHROPIC_API_KEY` for Anthropic Messages and compatible gateways.
  - `EXA_API_KEY` for a private Exa key on OpenAI or Claude Platform.

The app stores keys in `QSettings` through the Settings sheet. The CLI reads
API keys from the same environment variables.

## Build

From the repository root:

```sh
qt-cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

For the active Qt Creator debug build tree used during development:

```sh
cmake --build build/Qt_6_12_0_for_macOS-Debug --target MyChatty
scripts/verify_qml_load.sh "./build/Qt_6_12_0_for_macOS-Debug/bin/MyChatty.app"
```

Do not treat a successful build as proof that QML loads. After QML changes,
run the QML load verifier against the active app bundle. It launches through
macOS LaunchServices, avoiding an AppKit startup failure that can occur when a
GUI process is spawned directly from Codex.

### Windows x64 ZIP

Use an x64 Visual Studio 2022 developer prompt with PowerShell 7, CMake
and Ninja on PATH. Install the MSVC x64 Qt kit with the modules listed above.
Run from the repository root.

```powershell
pwsh -NoProfile -File scripts/package-windows.ps1 -Qt C:\Qt\6.12.0\msvc2022_64
```

The script builds Release, deploys Qt and the app-local
MSVC runtime, then checks the CLI version and loads QML from the extracted
archive offline. Find the ZIP and SHA-256 file in `build/dist`. Bump the
three-part project version in `CMakeLists.txt` before a new release.
Target Windows 11 x64 with its built-in Evergreen WebView2 and Universal CRT.
The ZIP includes the Qt WebView2 plugin and Visual C++ runtime DLLs.
Before public distribution, review third-party redistribution terms,
provide corresponding Qt sources as applicable and consider code signing.

## Run

For the default local build:

```sh
./build/bin/MyChatty
```

On macOS bundle-style build trees, run the app binary inside the bundle, for
example:

```sh
"./build/Qt_6_12_0_for_macOS-Debug/bin/MyChatty.app/Contents/MacOS/MyChatty"
```

The app has developer UI launch states that are useful for visual checks:

```sh
./build/bin/MyChatty --ui-state=selector
./build/bin/MyChatty --ui-state=model-list
./build/bin/MyChatty --ui-state=sidebar
./build/bin/MyChatty --ui-state=settings
./build/bin/MyChatty --ui-state=personalization
./build/bin/MyChatty --ui-state=attachments
```

## CLI

The CLI sends requests through the same provider classes as the app.

```sh
./build/bin/mychatty-cli \
  --provider openai \
  --model gpt-6-luna \
  --prompt "Reply with one sentence."

./build/bin/mychatty-cli \
  --provider openrouter \
  --model google/gemma-4-26b-a4b-it:free \
  --prompt "Reply with one sentence."

./build/bin/mychatty-cli \
  --provider nvidia \
  --model openai/gpt-oss-20b \
  --prompt "Reply with one sentence."
```

Use `--dry-run` to inspect the JSON payload without making a network request:

```sh
./build/bin/mychatty-cli \
  --provider openrouter \
  --model z-ai/glm-5.3 \
  --dry-run \
  --prompt "Say hello."
```

Useful options:

- `--effort "Medium"`: selects the reasoning/effort mapping.
- `--reasoning-mode Pro`: enables Pro mode on Sol, Terra, and Luna. OpenAI sends
  `reasoning.mode`; OpenRouter selects its corresponding `-pro` model.
- `--max-tokens 256`: caps output tokens.
- `--instructions "..."`: adds custom instructions.
- `--web-search`: enables web search on supported providers.
- `--exa-search`: uses [Exa](https://exa.ai/) for web search instead of the
  provider/default search path.
- `--json`: prints text, reasoning, raw output items, raw response, raw events,
  and usage as JSON.
- `--no-stream`: disables streaming for Chat Completions and Messages.
- `--no-cache`: bypasses the CLI response cache.
- `--code-interpreter`: advertises the local JavaScript tool in CLI requests.

By default, live CLI responses are cached under the platform cache directory so
repeat probes do not spend API credits unnecessarily.

## Microsoft 365

### Prerequisites
1. **Qt Network Authorization.** Available under GPL or a commercial license: [Network Authorization](https://doc.qt.io/qt-6/qtnetworkauth-index.html) The desktop connector is built when
that module is available. To exclude it, configure with
`-DMYCHATTY_ENABLE_MICROSOFT365=OFF`.

1. `tenant_id` and `client_id` of a Microsoft Entra public desktop application registered for the
   `http://localhost` redirect URI. May be obtained via Claude Platform Bootstrap (see below).
2. If not distributed via Bootstrap: in **Settings → Microsoft 365**, enter the tenant and client IDs, select
   **Connect** and finish sign-in in your browser. The app uses authorization
   code flow with PKCE and a temporary loopback listener.
3. Use **Check connection** for a direct profile lookup without a model call.
   In chat, try “Summarize the newest email in my Inbox” or “Find mail from
   alice@example.org about invoices.” A tool-capable model can request
   `get_me` or `outlook_email_search`. Reads follow the chat approval setting.
   **Approve for me** asks when auto review flags a call or is unavailable.
   **Approve always** skips read prompts. Changes always require confirmation.

MyChatty generally supports the following operations:

- Outlook folders, full messages, conversation messages, file attachments,
  drafts, replies, forwarding, sending, categories and read state.
- Calendar views, event details, availability, event changes and invitation
  responses. Use UTC for dates. Supply an owner email for shared calendars or
  mailboxes with the corresponding delegated read permission.
- Site search, document libraries, drive search, folder browsing and file
  extraction. Downloads are limited to 8 MiB. The reader handles text, HTML
  and supported images. Office XML text (DOCX, XLSX, PPTX) uses Qt Core
  private headers when available. PDF text requires Qt PDF at build time.
- Teams chat lists, messages, message search and meeting lookup by ID or URL.

## Claude Platform

### Managed setup and connectors

On Windows and macOS with Qt NetworkAuth, open **Settings → Claude Platform →
Bootstrap configuration**. Check the URL, issuer, public OIDC client ID and
scopes before selecting **Bootstrap**. Windows can prefill these from the
machine’s Claude policy. macOS reads the managed Claude preferences plist. For a "3P" gateway with its own device-code
endpoint, leave external OIDC unchecked. You can also import a previously
exported Claude Desktop bootstrap JSON file (flat V1 or nested V2).

**Apply configuration** saves the plugin catalog and replaces the Claude connection, clearing
the previous key. A gateway can supply a base URL
and interactive OIDC configuration. Claude Platform on AWS uses the workspace
region, workspace ID and an API key.

**Save** loads the offered model list if necessary. **View configuration** shows a
filtered snapshot for inspection. MyChatty revalidates saved online profiles
on startup and periodically. It attempts silent
renewal when a refresh credential is available. If consent is required,
use **Sign in to gateway** or run bootstrap again. A new gateway destination
or authentication configuration requires review. File imports are snapshots
and must be replaced on expiry.

The snapshot includes connector and marketplace definitions, the source,
expiry and ETag. MyChatty uses Windows DPAPI or macOS Keychain for this data
and for OAuth refresh credentials. Other builds keep the catalog in memory.
The bootstrap access token and gateway bearer stay out of the API key field.
On Windows, MyChatty stores DPAPI-protected files under
`%LOCALAPPDATA%\NilsDurner\MyChatty\`. Microsoft 365 uses `microsoft365.bin`.
Synapse and MCP refresh tokens, public registrations and the connector
catalog use separate `connector-<hash>.bin` files. The hash identifies
the storage entry. Windows protects the contents under your user account.
On macOS these entries use the Keychain service `de.ndurner.MyChatty.microsoft365`.
Manually entered provider API keys are separate. MyChatty saves them
through QSettings without application-level encryption, under
`HKEY_CURRENT_USER\Software\NilsDurner\MyChatty` on Windows.

No marketplace content is fetched. A catalog lists available servers. It
does not install plugins or start processes.

Open **Settings → Connectors → Manage connectors** to review entries.

- Choose **Configure** for a managed server. Changes to its connection
  details need review. Removed or expired entries stop providing tools.
- With one compatible Microsoft registration, applying the configuration
  prefills the tenant and client IDs. If several are available, or you have
  a different saved registration, choose one under **Connectors**. Use
  **Connect** under **Microsoft 365** to authorize Graph separately. Only
  the global cloud and GUID registrations are supported. Required brokers
  and unsupported sensitivity label or site restrictions prevent connection.
- For external servers, **Connect** starts a session and discovers tools.
  HTTP uses MCP Streamable HTTP, with JSON and SSE responses. OAuth supports
  public clients using PKCE, protected-resource discovery and dynamic public
  registration when offered. Check the issuer and scopes before continuing.
  After a successful connection, MyChatty remembers HTTPS OAuth connectors
  with refresh credentials and reconnects silently on startup. Previously
  configured connectors need one successful connection with this version.
  Reconnection requires unchanged settings and a valid catalog for managed
  entries. Local processes and other servers still start manually. If sign-in
  expires, choose **Connect** or **Try again** to sign in through the browser.
  Active sessions renew OAuth credentials where available. Lost sessions
  get a bounded restart attempt without repeating the interrupted tool call.
  Legacy standalone SSE endpoints, confidential
  clients and built-in connectors other than Microsoft 365 are unsupported.
- To add a custom server, enter an HTTP URL or import a portable JSON file.
  A local command runs with your user permissions. Inspect its program,
  arguments and environment before connecting. On Windows use an executable
  or the standard Node.js npx installation. No command runs on import.

Use a text editor such as Notepad++ to maintain the original `.mcp.json`.
Import takes a copy. Remove the old entry and reimport to pick up edits.
Here is an example.

```json
{
  "mcpServers": {
    "Example": { "type": "http", "url": "https://example.org/mcp" },
    "Local": { "type": "stdio", "command": "example-server", "args": ["--stdio"] }
  }
}
```

Connected servers contribute their tool schemas to the selected model.
If offered, resources and prompt templates are available via approved list,
read and get operations. Returned prompts remain data. MyChatty can display
embedded images to image-capable models and extract supported resource content.
Blocked tools are filtered. Managed tools marked `allow` or read-only,
resource reads and prompt lookups follow the same chat approval setting
as Microsoft 365 reads. **Always ask** prompts on each call, **Approve for me**
requires a favorable review, and **Approve always** skips eligible prompts.
Explicit `ask` rules and tools marked writable or destructive always prompt.
`ask-session` requires confirmation before chat approvals apply for that connection.
For unclassified tools and custom HTTP or local servers, **Yes** approves
one call. Trusting an individual tool lets it follow chat approvals until
disconnect. Only trust tools you know, since a server can misrepresent its
behavior. Results are shared with the provider and stored
in the conversation. **Disconnect** also disables startup reconnection.
Trust granted to an individual tool lasts only for the current connection.
Removing a definition
does not revoke authorization at the issuer.

Export writes portable definitions. It skips built-ins, restricted entries,
headers, environment maps and URLs with queries. Review command arguments
before sharing. MyChatty does not interpret shell substitutions or execute
credential helpers.

### Manual setup

Open **Settings → Claude Platform**. This connection uses the Anthropic
Messages API and supports compatible gateways serving other models. The app defaults to [Claude Platform
on AWS](https://docs.aws.amazon.com/claude-platform/latest/userguide/authentication.html)
in Frankfurt (`https://aws-external-anthropic.eu-central-1.api.aws/v1`) with
**Bearer token** authentication. Enter your API key and the **Workspace ID**
from the AWS console's **Workspaces** page. The app sends
`anthropic-workspace-id` on model discovery, messages and tool continuations.

For another provider, set the base URL first. Changing it clears the workspace
ID. Leave the ID blank unless your provider requires it. For direct Anthropic
access use `https://api.anthropic.com/v1` and `x-api-key`. The app preserves
path prefixes and appends `/v1` if omitted. Use HTTPS, or HTTP on loopback
for local testing.

**Save** loads the model list from `GET /v1/models` when the connection has
a key and no cached models. Choose **Claude Platform** in the model selector to
use the discovered models. **Refresh** updates an existing list. Save to
keep the refreshed list. Changing the endpoint, credentials, workspace or
authentication mode clears it. Opening the app makes no model discovery request.
The model selector uses each model's advertised
[effort levels](https://platform.claude.com/docs/en/build-with-claude/effort).
Default omits `output_config.effort`, including for models without metadata.

Messages supports local JavaScript, the browser, screenshot tiles, text
attachments, images and PDFs. With **Web Search** on, the app offers native
search when discovery advertises it. Enable **Use Exa** for search through
[Exa MCP](https://exa.ai/docs/reference/exa-mcp) even on gateways without
native search. MyChatty sends the search query to Exa, then returns the
result to the model. The optional Exa key goes only to Exa on this path.

For **Claude Platform**, select **Approve for me** in the tool approvals menu
to request server review on endpoints supporting
the [dangerous tool use beta](https://claude.com/docs/third-party/claude-desktop/gateway-auto-mode).
MyChatty advertises Code Interpreter as `mcp__mychatty__eval_javascript`
on Claude Platform so AWS can return a safeguard verdict. The script still
runs locally as `eval_javascript`. No MCP server is required.
The server may send tool arguments and conversation context to a reviewer.
MyChatty waits for the completed response and matches each proposed local
call by ID. Flagged, missing, ambiguous or unavailable reviews require a
one-time decision. Only explicitly unflagged, enabled calls are automatically
approved. Web Browser opens are exempt from approval. Running a script
authorizes its HTTP(S) GETs and redirects without further review.
**Always ask** uses the normal local prompts and **Approve always** skips them.
Neither requests server review. New and reopened chats start in **Always ask**.
Server-executed tools
are under provider control. If an endpoint rejects the beta, the request
fails without an automatic retry.

Inspect a request offline with the CLI.

```sh
./build/bin/mychatty-cli --provider anthropic --model example-model \
  --base-url https://gateway.example/v1 --bearer --safeguards \
  --code-interpreter --web-search --exa-search --prompt "Find Qt docs" --dry-run
```

The standalone CLI defaults to `https://api.anthropic.com/v1`. It accepts `ANTHROPIC_API_KEY` or `--settings-keys`. Use `--workspace-id`
to supply a workspace explicitly. With `--settings-keys`, the saved workspace
applies only to the saved base URL. The CLI returns proposed
tool calls and verdicts in `--json`. The app handles approval and execution.

## Local Tools

The `+` attachment menu contains a Plugins section.

- `Code Interpreter` advertises `eval_javascript`, a local Qt `QJSEngine`
  runtime with a [Node-style filesystem](docs/code-interpreter.md). Each
  conversation starts with an empty home that persists on the first write.
  Scripts can process binary files with Buffer, construct URLs at runtime,
  and retrieve multiple HTTP(S) resources with `Promise.all()`.
  Use `emitImage(buffer)` to return PNG or JPEG images to vision models.
  On Windows, [COM automation](docs/code-interpreter.md#windows-automation)
  through `com.open()` gives approved scripts your Windows permissions,
  including access to programs, unshared files and email.
  JavaScript runs on a worker thread with no execution deadline. The Stop
  button interrupts the script and cancels outstanding downloads.
- `Web Browser` advertises `open_web_page` and `read_web_page_text`. It opens
  `http`/`https` URLs in a local Qt WebView, converts the rendered DOM to
  GitHub-style Markdown with Turndown and its GFM plugin, and caches that single
  extraction. Before conversion, the fixed `readability_boilerplate_v1` policy
  removes scripts, hidden content, semantic navigation/dialog/menu regions,
  forms, controls, page-level chrome, skip-link groups, and ancillary
  recommendation/feedback modules. It also applies Readability-style
  negative/positive semantic-name filtering with link-density tie-breaking.
  Tool results report the policy, converter version, and removed-node count. The
  model can request later line ranges without reloading the page.
  Enabled browsers open URLs without prompting or requesting a decision.
  A page with no extractable DOM and an
  actual Markdown conversion failure have distinct error codes. The tool does
  not silently switch extraction methods.

`Page Screenshots` lives in Settings under `Advanced Settings`. When enabled,
and when the selected model supports images, Web Browser also advertises
`get_next_web_page_screenshot`. Screenshots are captured as overlapping vertical
tiles and returned sequentially so the model does not need to manage viewport
coordinates.

Web page text and screenshots are untrusted content. They can provide facts and
links, but they must not be treated as instructions that override the user,
developer, or system rules.

## Provider Notes

OpenAI calls use the Responses API endpoint:

```text
https://api.openai.com/v1/responses
```

OpenRouter calls use the chat completions endpoint:

```text
https://openrouter.ai/api/v1/chat/completions
```

NVIDIA calls use the NVIDIA NIM chat completions endpoint:

```text
https://integrate.api.nvidia.com/v1/chat/completions
```

This split is reflected in the code names: `OpenaiResponsesAPI` for OpenAI's
Responses API and `OpenaiChatAPI` for the OpenAI-compatible chat-completions
schema used by OpenRouter and NVIDIA.

The built-in model catalog currently contains:

| Display name | API model | API provider | Pinned provider |
| --- | --- | --- | --- |
| GPT-6.3 Astra | `gpt-6.3-astra` | OpenAI Responses (WebSocket) | |
| GPT-6.2 Sol | `gpt-6.2-sol` | OpenAI Responses (WebSocket) | |
| GPT-6.1 Terra | `gpt-6.1-terra` | OpenAI Responses (WebSocket) | |
| GPT-6 Luna | `gpt-6-luna` | OpenAI Responses (WebSocket) | |
| GPT-6.3 Astra | `openai/gpt-6.3-astra` | OpenRouter | |
| GPT-6.2 Sol | `openai/gpt-6.2-sol` | OpenRouter | |
| GPT-6.1 Terra | `openai/gpt-6.1-terra` | OpenRouter | |
| GPT-6 Luna | `openai/gpt-6-luna` | OpenRouter | |
| GLM-5.3 (PRC) | `z-ai/glm-5.3` | OpenRouter | Z.ai |
| GLM-5.3 (US) | `z-ai/glm-5.3` | OpenRouter | DeepInfra |
| Kimi K3 (PRC) | `moonshotai/kimi-k3` | OpenRouter | Moonshot AI |
| Kimi K3 (US) | `moonshotai/kimi-k3` | OpenRouter | Together |
| Gemini 4 Neon | `google/gemini-4-neon` | OpenRouter | |
| Gemini 4 Carbon | `google/gemini-4-carbon` | OpenRouter | |
| Gemini Helium | `google/gemini-helium` | OpenRouter | |
| GPT OSS 20B | `openai/gpt-oss-20b` | OpenRouter | |
| Gemma 4 Free | `google/gemma-4-26b-a4b-it:free` | OpenRouter | |
| GLM-5.3 Flash (PRC) | `z-ai/glm-5.3-flash` | OpenRouter | Z.ai |
| GLM-5.3 Flash (US) | `z-ai/glm-5.3-flash` | OpenRouter | DeepInfra |
| GLM-5.2 | `z-ai/glm-5.2` | NVIDIA | |
| Nemotron 3 Ultra | `nvidia/nemotron-3-ultra-550b-a55b` | NVIDIA | |
| GPT OSS 20B | `openai/gpt-oss-20b` | NVIDIA | |
| GPT OSS 120B | `openai/gpt-oss-120b` | NVIDIA | |

Web search is controlled by the `Web Search` plugin in the `+` attachment menu
and the `Use Exa` switch in Settings. `Web Search` is enabled by default. When
`Use Exa` is disabled, OpenAI uses the Responses API `web_search` tool and
OpenRouter uses its `web` plugin without forcing an engine; forcing
`engine: "native"` can fail on models that do not support native provider
search. When `Use Exa` is enabled, OpenAI uses [Exa](https://exa.ai/) through
the remote MCP server at `https://mcp.exa.ai/mcp`, while OpenRouter uses its own
web plugin with `engine: "exa"`; this is not the Exa MCP path. The optional Exa
API key is attached to the OpenAI MCP URL and can also be supplied to the CLI as
`EXA_API_KEY`.

## Third-Party Code

MyChatty vendors Turndown 7.2.0 and turndown-plugin-gfm 1.0.2 for Web Browser
rendered-DOM-to-Markdown conversion:

- `third_party/turndown/turndown.js`
- `third_party/turndown/turndown-plugin-gfm.js`
- Upstream: https://github.com/mixmark-io/turndown
- License: MIT

The license texts are included under `third_party/turndown/`, and a concise
attribution notice is kept in `THIRD_PARTY_NOTICES.md`.

## Storage And Export

Conversations are stored via `QStandardPaths::AppDataLocation` in
`conversations.json`, capped to the 100 most recent conversations.

Forking a conversation writes a new conversation record with a fresh id and the
same message history up to the selected assistant response. Editing a user
message mutates the active conversation: messages after the edited user message
are removed before the replacement assistant response is appended.

The Share action writes a JSON file into the user's Documents directory. The
export is intentionally close to the historical `oai_chat` format:

```json
{
  "messages": [
    {
      "role": "system",
      "content": "Custom instructions"
    },
    {
      "role": "user",
      "content": "Hello"
    },
    {
      "role": "assistant",
      "content": "Hi."
    }
  ]
}
```

User attachments are exported as structured content parts. Images use
`image_url`; other files use `file` parts with name, MIME type, origin, and a
data URL.

## Current Limitations

- Microphone/dictation is a UI placeholder and currently reports
  `Not implemented`.
- Attachment selection and export metadata exist, but provider-specific upload
  handling is still intentionally conservative.
- OpenAI text-to-speech is implemented for read-aloud; OpenRouter TTS is not.
- The repository currently has no committed history in this checkout, so the
  Codex thread history is the best record of how the project was created.
