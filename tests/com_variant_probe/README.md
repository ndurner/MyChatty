# Opaque COM reference experiment

This standalone Windows executable exercises Qt's JavaScript engine on an STA
worker thread. It uses local Scripting.Dictionary objects. The optional Excel
check reads registered type library 1.9 without starting Excel or reading files.
The experiment is independent of the MyChatty targets.

From a Visual Studio developer shell with Qt, CMake and Ninja on PATH, run

```powershell
cmake -S tests/com_variant_probe -B build/probe-Debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64
cmake --build build/probe-Debug
./build/probe-Debug/com_variant_probe.exe
```

The test host exposes a small subset of automation for the experiment.

```js
const parent = com.open("Scripting.Dictionary");
const child = com.open("Scripting.Dictionary");
com.execute(parent, [{call:"Add",args:["child", child]}]);
com.release(child);
const members = com.inspect(parent, "Item");
const count = com.execute(parent, [{get:"Item",args:["child"]}, {get:"Count"}]);
com.release(parent);
```

The probe supports get and call steps with optional args. Only final object results cross the script boundary.
The host's copy function is a test hook for round-tripping a second QVariant.
Copies share one release state. A separate call returning the same
underlying COM object owns its own reference.

Counters track the bridge's persistent dispatch references. They exclude
temporary C++ smart pointers and references held internally by COM servers.
The last check in each trial runs after engine destruction and before
CoUninitialize. Native values must stay on the worker thread and must not
escape into session results, caches or queued signals. Explicit release drops
a reference. It does not close a document or quit an application.

Discovery reads ITypeInfo with an optional case-insensitive name filter.
Question marks indicate parameters marked optional in the metadata.
Servers may omit type information. Discovery cannot infer runtime values,
side effects, or which properties are valid in the current document.
