# Local JavaScript

Enable Code Interpreter in the Plugins menu to offer the model one local
`eval_javascript` tool. Pass the source as the sole argument, `javascript_source_code`.
Each call runs asynchronously in a fresh Qt `QJSEngine` on a worker thread.
There is no script execution time limit. Press **Stop** to interrupt JavaScript,
cancel downloads, and skip remaining tool calls in the batch. A native file
operation already underway can finish, and completed writes remain on disk.
Use `print(...)` or `console.log(...)` to return output. Use files to carry
state between calls in the same conversation.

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

## Supported subset

Both bare and `node:` module names work. The runtime exposes only these modules.

- `fs` is also a global. It provides `existsSync`, `readdirSync`, `readFileSync`,
  `writeFileSync`, `mkdirSync` (including `{recursive: true}`) and `unlinkSync`.
  Reads return a Buffer by default. Pass `"utf8"`, `"hex"` or `"base64"` for
  a string. Writes accept strings, ArrayBuffers and typed array views. They
  create missing parent directories. The older `list`, `readText`, `writeText`,
  `exists` and `remove` helpers remain available.
- `buffer` provides the global `Buffer`, a Uint8Array with `from`, `alloc`,
  `concat`, `isBuffer`, `subarray`, `slice` and `toString`. It supports UTF-8,
  hex and Base64 conversion through Qt.
- `path` provides `sep`, `join`, `normalize`, `basename`, `dirname` and `extname`
  for virtual POSIX paths.
- `os` provides `homedir()` only.

Native file operations reject paths above the home and symlink components.
The interpreter runs inside the app process and assumes app-private storage.
There is no fixed file-size cap. Files and HTTP bodies are buffered in memory,
so available memory limits the size of inputs.
The script has no access to host environment variables, npm or a shell.

```js
const bytes = Buffer.from("00ff80", "hex");
fs.writeFileSync("data.bin", bytes);
print(fs.readFileSync("data.bin").toString("base64"));
```

## Web retrieval and text search

Call `fetch(url)` with a literal URL or one computed at runtime. MyChatty
checks each HTTP(S) GET when the script requests it. The Web Browser
plugin's Always setting is independent.

- **Yes** allows one GET.
- **Allow host** allows GETs to the same scheme, host and port until you
  leave the chat. Each redirect target goes through the same checks.
- **No** rejects the individual Promise. Use `.catch()` to handle a denial.

The controller shows one approval at a time. Approved downloads can run
concurrently while other requests await review. The script keeps its local
variables and Promise callbacks throughout. Approval waits have no time
limit. Each GET has a separate 30-second timeout. Cookies, cached
authentication and credentials in URLs are disabled.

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
