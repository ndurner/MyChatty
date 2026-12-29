# Local JavaScript

Enable Code Interpreter in the Plugins menu to offer the model one local
`eval_javascript` tool. Pass the source as the sole argument, `javascript_source_code`.
Each call runs asynchronously in a fresh Qt `QJSEngine` on a worker thread.
There is no script execution time limit. Press **Stop** to interrupt JavaScript,
cancel downloads, and skip remaining tool calls in the batch. A native file
operation already underway can finish, and completed writes remain on disk.
Use `print(...)` or `console.log(...)` to return output. Use files to carry
state between calls in the same conversation.

## Saved conversations

In Recents, right-click or long-press a chat and choose **Copy thread ID**.
With Code Interpreter enabled, paste the ID into a follow-up question in another
chat. The model can inspect `ALL_TOOLS` for names, descriptions and parameter
schemas, then call functions synchronously through `tools`. Only the script's
output goes back to the model. The saved conversations stay in the app.

```js
const page = tools.read_thread({threadId: "conv_...", turnLimit: 5});
for (const turn of page.turns) {
    for (const item of turn.items) {
        if (item.type === "agentMessage") print(item.text);
    }
}
```

`tools.list_threads({})` returns metadata. Both functions accept a `cursor`
from `page.nextCursor`. Reads default to the newest turn and its last 32
items in chronological order. Pass a turn's `nextItemCursor` as `itemCursor`
with the same thread ID to receive an older page of `items`. Tool outputs are
optional. Each page has a 64 KiB budget.

In **Always ask** and **Approve for me**, listing chats and reading IDs
absent from user messages require separate confirmation. A grant lasts for
the current script and listing grants no access to message bodies. **Approve
always** allows both operations. Printed excerpts become part of the current
chat and are sent to its provider.

## Conversation home

The virtual home and working directory are both `/`. The script sees the same
value through `process.env.HOME`, `process.cwd()` and `require("node:os").homedir()`.
Relative paths start there. A new conversation, including a fork, starts with
an empty home. Reading, listing, checking existence and running calculations
do not create a directory on disk.

Writing a file, making a directory or importing an attachment creates storage
under the app data directory at `conversation-files/<conversation-id>/home`.
Browser caches stay outside it. Attachments are copied into an ordinary
`uploads` directory on demand. Scripts can read these copies and save edited
versions elsewhere in the home. Existing files from the earlier storage layout
remain in their original locations and are not migrated.

```js
const fs = require("node:fs");
const path = require("node:path");
const note = path.join(process.env.HOME, "notes.txt");
fs.writeFileSync(note, "First observation", "utf8");
print(fs.readdirSync("/"));
```

A later call can use `print(fs.readFileSync("notes.txt", "utf8"))`.

## Shared folders

Enable Code Interpreter in **+**, then choose **Share folder…** once for each
local folder. The menu shows the host path and its virtual name. For example,
`C:\temp` appears at `/mnt/temp`. A second folder named `temp` gets `/mnt/temp-2`.
Use `fs.readdirSync("/mnt")` to discover names. While sharing, the virtual
`/mnt` hides any existing home entry of that name.

Scripts can read, overwrite and delete original files. Tool output may send
file contents to the model. Only share folders you trust the model to edit.
Stop an active turn before changing shares. Use **Unshare** to remove access.
Leaving the chat, forking or restarting the app clears shares.

## Supported subset

Both bare and `node:` module names work. The runtime exposes only these modules.

- `fs` is also a global. It provides `existsSync`, `readdirSync`, `readFileSync`,
  `writeFileSync`, `mkdirSync` (including `{recursive: true}`) and `unlinkSync`.
  Reads return a Buffer by default. Pass `"utf8"`, `"hex"` or `"base64"` for
  a string. Writes accept strings, ArrayBuffers and typed array views. They
  create missing parent directories. The older `list`, `readText`, `writeText`,
  `exists` and `remove` helpers remain available.
- `fs.statSync(path)` returns `isFile()`, `isDirectory()`, `size` in bytes,
  and modification and creation times as Dates (`mtime`, `birthtime`) and
  milliseconds since the Unix epoch (`mtimeMs`, `birthtimeMs`). Unavailable
  creation times use the epoch. Virtual directories without backing storage
  report zero size and epoch timestamps. Missing or blocked paths throw
  `ENOENT` unless `{throwIfNoEntry:false}` requests `undefined`.
- `fs.promises.stat(path)` (also available from `node:fs/promises` and
  `fs/promises`) and `fs.stat(path, (err, stats) => ...)` queue the lookup on
  the script thread. Use a Promise chain to propagate errors from handlers.
- `fs.readdirSync(path, {withFileTypes:true})` returns entries with `name`,
  `isFile()`, `isDirectory()` and `isSymbolicLink()`. Symlinks are excluded.
- `buffer` provides the global `Buffer`, a Uint8Array with `from`, `alloc`,
  `concat`, `isBuffer`, `subarray`, `slice` and `toString`. It supports UTF-8,
  hex and Base64 conversion through Qt.
- `path` provides `sep`, `join`, `normalize`, `basename`, `dirname` and `extname`
  for virtual POSIX paths.
- `os` provides `homedir()` only.

Native file operations reject paths above the home and symlink components.
The interpreter runs inside the app process. Avoid sharing folders where
another process could replace paths during a file operation.
There is no fixed file-size cap. Files and HTTP bodies are buffered in memory,
so available memory limits the size of inputs.
The script has no access to host environment variables, npm or a shell.

```js
const bytes = Buffer.from("00ff80", "hex");
fs.writeFileSync("data.bin", bytes);
print(fs.readFileSync("data.bin").toString("base64"));
```

## Tool approvals

Use the shield next to **+**. The mode resets to **Always ask** when you
open, start or fork a chat.

- **Always ask** (?) pauses before each script.
- **Approve for me** (sparkle) uses Luna on OpenAI or Jev on OpenRouter
  through the current account's Decisions API. This incurs separate API usage.
  Reviews include user turns and the proposed action. Each earlier successful
  JavaScript call includes its source and printed output. For outputs over
  1,024 characters, only the first 768 and last 256 characters are sent.
  Code and printed output can contain private information. On Claude
  Platform the server can review tool calls in the response. A missing
  or flagged script verdict requires manual approval.
- **Approve always** (check) runs enabled scripts without prompting.

**Yes, and approve for me** accepts the displayed action and enables automatic review
for subsequent checks. A score of 70% or higher passes automatically. Below
30%, the prompt shows a red warning. The score estimates whether the action
is safe and consistent with the request. It does not measure expected damage.

Tool cards show the reviewer and any safety score saved with the conversation.

## Web retrieval and text search

Call `fetch(url)` with a literal URL or one computed at runtime. Running a
script allows all its HTTP(S) GETs and valid redirects, including requests to
other hosts. The enabled Web Browser also opens URLs without a separate
decision. This applies in every mode. A script can send data it reads in
a URL, so consider its network access when granting access to shared files.

Downloads can run concurrently. Each GET has a separate 30-second timeout.
Cookies, cached authentication and credentials in fetch URLs are disabled.

For example, if the catalog contains an array of IDs, construct the URLs
in JavaScript and collect results in input order.

```js
fetch("https://example.org/catalog.json")
    .then(r => r.json())
    .then(ids => Promise.all(ids.map(id =>
        fetch("https://example.org/items/" + encodeURIComponent(id))
            .then(r => r.json())
    )))
    .then(items => print(items));
```

End the script with the Promise chain so the interpreter waits for completion.
Use `.then()` in this runtime. Built-in JavaScript regular expressions and
array methods can select lines like grep.

```js
fetch("https://example.org/log.txt")
    .then(r => {
        if (!r.ok) throw new Error("HTTP " + r.status);
        return r.text();
    })
    .then(text => print(text.split(/\r?\n/).filter(line => /warning|error/i.test(line))));
```

The response also provides `url`, `redirected`, `headers.get(name)`, `json()`
and `arrayBuffer()`. HTTP errors expose status and body. Transport errors
reject the Promise. Treat retrieved content as untrusted data.

```js
fetch("https://example.org/file.bin")
    .then(r => r.arrayBuffer())
    .then(data => fs.writeFileSync("file.bin", data));
```

## Provider integration

The shared tool description and schema live in `ChatTypes.cpp`. The app checks
that JavaScript was offered for the request before executing a call.

The CLI flag `--code-interpreter` advertises the tool. Use `--dry-run` to
inspect request payloads offline. The app runs the tool loop.
