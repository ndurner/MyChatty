// Installed once per evaluation. Keep the native QObject wrappers private.
(function (global, host, store) {
    "use strict";
    if (typeof global.globalThis === "undefined")
        Object.defineProperty(global, "globalThis", {value: global, configurable: true, writable: true});
    const home = "/";
    function print(...values) {
        host.print(values.map(value => typeof value === "string" ? value : JSON.stringify(value)).join(" "));
    }
    function filename(value) {
        if (typeof value !== "string" || !value.length)
            throw new TypeError("Expected a non-empty path");
        return value;
    }
    function encoding(name = "utf8") {
        switch (name.toLowerCase()) {
        case "utf8": case "utf-8": return "utf8";
        case "base64": return "base64";
        case "hex": return "hex";
        default: throw new TypeError("Expected utf8, base64 or hex");
        }
    }
    function bytes(value) {
        if (value instanceof ArrayBuffer) return value;
        if (!ArrayBuffer.isView(value)) throw new TypeError("Expected binary data");
        const buffer = value.buffer;
        if (value.byteOffset === 0 && value.byteLength === buffer.byteLength) return buffer;
        return buffer.slice(value.byteOffset, value.byteOffset + value.byteLength);
    }
    // A Buffer is an ordinary Uint8Array with Node-style encoding helpers.
    function wrap(view) {
        Object.setPrototypeOf(view, Buffer.prototype);
        return view;
    }
    function Buffer() { throw new TypeError("Use Buffer.from or Buffer.alloc"); }
    Buffer.prototype = Object.create(Uint8Array.prototype);
    Buffer.from = function (value, name, length) {
        if (typeof value === "string")
            return wrap(new Uint8Array(host.encode(value, encoding(name))));
        if (value instanceof ArrayBuffer)
            return wrap(length === undefined ? new Uint8Array(value, name || 0) : new Uint8Array(value, name, length));
        if (Array.isArray(value) || ArrayBuffer.isView(value))
            return wrap(new Uint8Array(value));
        throw new TypeError("Expected text, an array or binary data");
    };
    Buffer.alloc = (size, fill = 0) => wrap(new Uint8Array(size).fill(fill));
    Buffer.isBuffer = value => value instanceof Buffer;
    Buffer.concat = function (chunks) {
        const out = Buffer.alloc(chunks.reduce((n, chunk) => n + chunk.length, 0));
        let offset = 0;
        for (const chunk of chunks) {
            out.set(chunk, offset);
            offset += chunk.length;
        }
        return out;
    };
    Buffer.prototype.subarray = function (start, end) {
        return wrap(Uint8Array.prototype.subarray.call(this, start, end));
    };
    Buffer.prototype.slice = Buffer.prototype.subarray;
    Buffer.prototype.toString = function (name, start, end) {
        const view = start === undefined && end === undefined ? this : this.subarray(start, end);
        return host.decode(bytes(view), encoding(name));
    };
    const bufferModule = Object.freeze({ Buffer });
    global.Buffer = Buffer;
    function fileType(info) {
        return {
            isDirectory: () => info.directory,
            isFile: () => info.file,
            isSymbolicLink: () => false
        };
    }
    function statSync(path, options) {
        const info = store.stat(filename(path));
        if (info.directory === undefined) {
            if (options && options.throwIfNoEntry === false) return undefined;
            const error = new Error("Cannot stat path: " + path);
            error.code = "ENOENT";
            error.path = path;
            throw error;
        }
        return Object.assign(fileType(info), {
            size: info.size,
            mtimeMs: info.mtimeMs, mtime: new Date(info.mtimeMs),
            birthtimeMs: info.birthtimeMs, birthtime: new Date(info.birthtimeMs)
        });
    }
    const promises = Object.freeze({
        stat(path) { return Promise.resolve().then(() => statSync(path)); }
    });
    const fs = Object.freeze({
        statSync, promises,
        stat(path, options, callback) {
            if (typeof options === "function") callback = options;
            if (typeof callback !== "function") throw new TypeError("Expected a callback");
            promises.stat(path).then(info => callback(null, info), error => callback(error));
        },
        existsSync(path) { return store.exists(filename(path)); },
        readdirSync(path, options) {
            if (!store.isDirectory(filename(path)))
                throw new Error("Cannot list directory: " + path);
            const names = Array.from(store.list(path));
            if (!options || !options.withFileTypes) return names;
            return names.map(name => {
                const info = store.stat(path + "/" + name);
                if (info.directory === undefined) throw new Error("Cannot stat entry: " + name);
                return Object.assign(fileType(info), { name });
            });
        },
        readFileSync(path, name) {
            const data = store.readBytes(filename(path));
            if (!(data instanceof ArrayBuffer)) throw new Error("Cannot read file: " + path);
            return name == null ? Buffer.from(data) : host.decode(data, encoding(name));
        },
        writeFileSync(path, value, name) {
            const data = typeof value === "string" ? host.encode(value, encoding(name)) : bytes(value);
            if (!store.writeBytes(filename(path), data)) throw new Error("Cannot write file: " + path);
        },
        mkdirSync(path, options) {
            if (!store.makeDirectory(filename(path), !!(options && options.recursive)))
                throw new Error("Cannot create directory: " + path);
        },
        unlinkSync(path) {
            if (!store.remove(filename(path)))
                throw new Error("Cannot remove file: " + path);
        },
        // Compatibility with earlier eval_javascript calls.
        list(path = home) { return Array.from(store.list(path)); },
        readText(path) { return store.readText(path) || ""; },
        writeText(path, text) { return store.writeText(path, text); },
        exists(path) { return store.exists(path); },
        remove(path) { return store.remove(path); }
    });

    function normalize(value) {
        const absolute = value.startsWith("/");
        const parts = [];
        for (const part of value.split("/")) {
            if (!part || part === ".") continue;
            if (part === "..") {
                if (parts.length && parts[parts.length - 1] !== "..") parts.pop();
                else if (!absolute) parts.push(part);
            } else parts.push(part);
        }
        return (absolute ? "/" : "") + parts.join("/") || ".";
    }
    function basename(value) {
        return value.split("/").filter(Boolean).pop() || "";
    }
    const path = Object.freeze({
        sep: "/", normalize, basename,
        join(...parts) { return normalize(parts.filter(p => p !== "").join("/")); },
        dirname(value) {
            const stripped = value.replace(/\/+$/, "");
            const end = stripped.lastIndexOf("/");
            return end > 0 ? stripped.slice(0, end) : value.startsWith("/") ? "/" : ".";
        },
        extname(value) {
            const name = basename(value);
            const dot = name.lastIndexOf(".");
            return dot > 0 && name !== ".." ? name.slice(dot) : "";
        }
    });
    const os = Object.freeze({ homedir: () => home });
    global.fetch = function (url, options) {
        if (options && Object.keys(options).some(key => key !== "method" || options.method !== "GET"))
            return Promise.reject(new Error("Only GET without options is supported"));
        return new Promise((resolve, reject) => {
            const accepted = host.fetch(String(url), (response, error) => {
                if (error) {
                    reject(new Error(error));
                    return;
                }
                const body = response.body;
                resolve({
                    url: response.url, status: response.status, redirected: response.redirected,
                    ok: response.status >= 200 && response.status < 300,
                    headers: { get: key => response.headers[key.toLowerCase()] || null },
                    text: () => Promise.resolve(host.decode(body, "utf8")),
                    json: () => Promise.resolve().then(() => JSON.parse(host.decode(body, "utf8"))),
                    arrayBuffer: () => Promise.resolve(body.slice(0))
                });
            });
            if (!accepted) reject(new TypeError("Expected an HTTP(S) URL without credentials"));
        });
    };
    if (typeof host.comRequest === "function") {
        // Keep native identities private. An object returned by a property or
        // method behaves exactly like one returned by com.open().
        const ids = new WeakMap();
        const missing = Object.freeze({});
        function idOf(object) {
            if (!ids.has(object)) throw new Error("COM object was released");
            return ids.get(object);
        }
        function argument(value, index) {
            if (value === missing || value === undefined) return {missing: true};
            if (value instanceof ComObject) return {handle: idOf(value)};
            if (value === null || typeof value === "boolean" || typeof value === "string" ||
                Number.isFinite(value)) return value;
            if (value && typeof value.path === "string")
                return {path: value.path, write: value.write === true};
            throw new TypeError("Unsupported COM argument " + (index + 1) +
                                ". Pass a scalar, COM object, com.path(...) or com.missing");
        }
        function request(action, params) {
            const result = JSON.parse(host.comRequest(action, JSON.stringify(params)));
            if (!result.success)
                throw new Error("COM " + (params.op || action) + " " +
                                (params.member || params.progid || "") + ": " + result.error);
            if (result.handle !== undefined) return new ComObject(result.handle);
            if (result.base64 !== undefined) return Buffer.from(result.base64, "base64");
            return result.value;
        }
        function invoke(object, op, member, args, renderEmf = false) {
            if (typeof member !== "string" || !member || member.indexOf(".") !== -1)
                throw new TypeError("Use one COM member at a time, e.g. app.get('Documents').call('Add')");
            if (args.length === 1 && Array.isArray(args[0])) args = args[0];
            return request("invoke", {handle: idOf(object), op, member, args: args.map(argument), renderEmf});
        }
        class ComObject {
            get(member, ...args) { return invoke(this, "get", member, args); }
            call(member, ...args) { return invoke(this, "call", member, args); }
            set(member, ...args) { return invoke(this, "set", member, args); }
            getImage(member) { return invoke(this, "get", member, [], true); }
            release() {
                request("release", {handle: idOf(this)});
                ids.delete(this);
            }
            constructor(id) {
                ids.set(this, id);
                Object.freeze(this);
            }
        }
        global.com = Object.freeze({
            open(progid, options = {}) {
                return request("open", {progid, active: options.active === true});
            },
            path(path, write = false) { return {path, write}; },
            tempDir: host.tempDirectory(),
            missing
        });
    }
    const catalog = JSON.parse(host.toolCatalog());
    const tools = Object.create(null);
    for (const entry of catalog) {
        const name = entry.name;
        tools[name] = function (args = {}) {
            return JSON.parse(host.callTool(name, JSON.stringify(args)));
        };
        Object.freeze(entry);
    }
    global.ALL_TOOLS = Object.freeze(catalog);
    global.tools = Object.freeze(tools);
    global.print = print;
    global.emitImage = function (data) {
        const error = host.emitImage(bytes(data));
        if (error) throw new Error(error);
    };
    global.console = Object.freeze({ log: print });
    global.fs = fs;
    global.process = Object.freeze({ env: Object.freeze({ HOME: home }), cwd: () => home });
    global.require = function (name) {
        switch (name) {
        case "node:buffer": case "buffer": return bufferModule;
        case "node:fs": case "fs": return fs;
        case "node:fs/promises": case "fs/promises": return promises;
        case "node:path": case "path": return path;
        case "node:os": case "os": return os;
        default: throw new Error("Module unavailable: " + name);
        }
    };
    return function observe(promise) {
        const state = Object.create(null);
        promise.then(value => { state.value = value; state.done = true; },
                     error => { state.failed = true; state.error = String(error); state.done = true; });
        return state;
    };
})
