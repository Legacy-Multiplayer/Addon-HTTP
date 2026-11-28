# Addon-HTTP

Asynchronous HTTP and HTTPS requests with JSON, URL and Base64 utilities for
Legacy Multiplayer servers.

## Install

Download your platform's package from [Releases](https://github.com/Legacy-Multiplayer/Addon-HTTP/releases),
copy `Addon-HTTP.dll` (Windows) or `Addon-HTTP.so` (Linux) into `addons/`,
then restart the server. Both builds are x86 and use the current Addon-SDK.

Windows requires the [Visual C++ x86 runtime](https://aka.ms/vc14/vc_redist.x86.exe).
Linux requires glibc 2.28+, libcurl 7.61+ and CA certificates.

Ubuntu/Debian on a 64-bit host:

```sh
sudo dpkg --add-architecture i386
sudo apt-get update
sudo apt-get install libcurl4:i386 ca-certificates
```

RHEL, Rocky Linux, AlmaLinux and CentOS Stream:

```sh
sudo dnf install libcurl.i686 ca-certificates
```

## Usage

```lua
httpGet("https://discord.com/api/v10/gateway", function(ok, response, problem)
    if not ok then
        print("Request failed: " .. problem)
        return
    end

    if response.status == 200 and response.json then
        print("Discord gateway: " .. response.json.url)
    else
        print("HTTP status: " .. response.status)
    end
end)

```

- `httpRequest`, `httpGet`, `httpPost`, `httpPostJson`, `cancelHttpRequest`
- `jsonEncode`, `jsonDecode`, `urlEncode`, `urlDecode`, `buildQuery`, `base64Encode`, `base64Decode`
- HTTPS only and private addresses blocked by default, checked again on every redirect; optional host allow list.

See [docs/API.md](docs/API.md) for the reference.

Requests run in the background; callbacks run on the server thread. HTTP
statuses such as 404 still count as received responses. Inspect
`response.status` or `response.ok` separately from the callback's `ok` argument.

## Example script

Copy [examples/http.lua](examples/http.lua) to `scripts/http.lua` and add
`"http"` to the `scripts` array in `setup.json`:

```json
"scripts": ["http"]
```

Connect and use `/http` to fetch the Discord gateway address. The example
handles duplicate requests, disconnects, reused player IDs and script shutdown.
Load the built-in Player and Messaging addons for its player checks and messages.

## Building

The [Addon-SDK](https://github.com/Legacy-Multiplayer/Addon-SDK) is a submodule.

```sh
git clone --recurse-submodules https://github.com/Legacy-Multiplayer/Addon-HTTP.git
cd Addon-HTTP
```

Windows:

```sh
cmake -S . -B build -A Win32
cmake --build build --config Release --parallel
```

Linux, with a multilib C++ toolchain and 32-bit libcurl development files:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-m32
cmake --build build --parallel
```

Output: `build/Release/Addon-HTTP.dll` or `build/Addon-HTTP.so`.
GitHub Actions builds both platforms. Run **Build plugins** manually with a
new release tag to prepare a draft release.

## Lua Integration and LMP

Release packages include generated `.d.lua` signatures for autocomplete and argument hints.
Definitions are editor-only; do not execute them as server scripts.

```text
lmp install Legacy-Multiplayer/Addon-HTTP:<version>
```

LMP installs the native addon in `addons/` and its signatures in `.lmp/definitions/`.
Use `--platform linux` or `--platform both` when preparing another target.

For source builds, install the signature generator before configuring CMake:

```text
python -m pip install -r SDK/tools/requirements.txt
```

On newer Visual Studio toolsets, set `LIBCLANG_FILE` to a compatible LLVM `libclang.dll`
when the bundled libclang does not support those headers. `SDK_GENERATE_LUA=OFF` is
for binary-only local builds; releases require generated signatures.

For manual installation, copy the generated `.d.lua` beside the DLL/SO in
`addons/` to enable Lua Integration hints. It is an editor definition, not a
server script.
