# HTTP functions

Place `Addon-HTTP.dll` (Windows) or `Addon-HTTP.so` (Linux) in the server's `addons` folder. These are global Lua functions. Requests run on four background workers; every callback arrives on the server thread.

## Requests

Every request function returns `requestId, ""` when queued, or `false, errorMessage` when refused (invalid or blocked URL, or 32 requests already in progress). Invalid argument types raise a Lua error.

Callbacks receive `callback(true, response)` when the server answered (any status, including 404 or 500) or `callback(false, nil, errorMessage)` when there was no answer (blocked, timeout, DNS failure, cancelled, too large). The callback is optional.

| Field | Meaning |
| --- | --- |
| `response.status` | HTTP status code |
| `response.ok` | `true` for status 200-299 |
| `response.body` | Raw response text |
| `response.json` | Parsed table when the content type is JSON (`response.jsonError` if it was invalid) |
| `response.headers` | Lowercase header names, e.g. `response.headers["content-type"]` |
| `response.url` | Final URL after redirects |
| `response.time` | Milliseconds |

### httpRequest(options, callback?)

| Option | Default | Meaning |
| --- | --- | --- |
| `url` | required | `https://...` |
| `method` | GET, or POST with a body | GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS |
| `headers` | none | `{ Authorization = "Bearer ..." }` |
| `body` | none | A string, or a table sent as a form (`a=1&b=2`) |
| `json` | none | A value sent as JSON with `Content-Type: application/json` |
| `timeout` | 15 | Seconds, 1-60 |
| `maxSize` | 8 MiB | Largest response accepted, up to 32 MiB |

```lua
httpRequest({
    url = "https://api.example.com/players",
    method = "POST",
    headers = { Authorization = "Bearer " .. apiKey },
    json = { name = "Jims_Smp", level = 3 },
    timeout = 10,
}, function(ok, response, problem)
    if not ok then return print(problem) end
    print(response.status, response.json and response.json.id)
end)
```

### httpGet(url, callback?, headers?)
### httpPost(url, body, callback?, headers?)

`body` is a string (sent as `text/plain`) or a table (sent as a form).

### httpPostJson(url, value, callback?, headers?)

### cancelHttpRequest(requestId)

Cancels a queued or running request. Its callback receives `false, nil, "Request cancelled"`. Returns `true` if the request was found.

## Helpers

| Function | Result |
| --- | --- |
| `jsonEncode(value, pretty?)` | JSON text. Tables with keys 1..n become arrays; an empty table becomes `[]`. |
| `jsonDecode(text)` | `value` or `nil, errorMessage`. JSON `null` becomes `nil`. |
| `urlEncode(text)` / `urlDecode(text)` | Percent-encoding |
| `buildQuery(table)` | `{page = 2, q = "kero"}` → `page=2&q=kero` |
| `base64Encode(text)` / `base64Decode(text)` | Base64; decode returns `nil, error` for invalid input |

## Safety

By default only `https://` to public addresses is allowed. Each redirect (at most 5) is checked again, an `https` to `http` redirect is refused, and authentication/cookie headers are dropped when a redirect changes origin (scheme, host or port). Optional `resources/http.cfg`:

```
allow_http = false
allow_private = false
allow = "discord.com, *.example.com"
max_response = 8388608
```

An empty `allow` permits every public host. Windows checks DNS results before connecting; those checks do not defend against DNS changing between validation and connection. Linux checks the actual destination address when opening each connection. Linux connects directly rather than using environment proxy settings. Both platforms verify TLS certificates using the system trust store.

## Limits

32 requests queued or running, 4 at a time. Request bodies up to 8 MiB. JSON converted to Lua is limited to 15 levels and 4096 items per table.
