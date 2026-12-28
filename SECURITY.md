# Security Policy

## Supported versions

Spectra is pre-1.0. Security fixes land on `main` and ship in the next release; only the
latest `0.x` release is supported.

| Version          | Supported |
|------------------|-----------|
| latest `0.x`     | Yes       |
| older `0.x`      | No — please upgrade |

## Reporting a vulnerability

Please **do not** open a public issue, pull request or discussion for security problems.

Report privately through GitHub's private vulnerability reporting:

1. Go to <https://github.com/danlil240/Spectra/security/advisories/new>
   (repository **Security** tab → **Report a vulnerability**).
2. Describe the issue, the affected version/commit, and steps to reproduce
   (a minimal proof of concept helps).

You should get an acknowledgement within a few days. We will work with you on a fix and a
coordinated disclosure date, and credit you in the advisory unless you prefer otherwise.

## Automation and MCP server

Spectra includes an automation interface used by QA tooling and AI agents:

- a JSON-lines **Unix socket** (`spectra-auto-<pid>.sock`), and
- an **MCP HTTP server** (JSON-RPC, `http://127.0.0.1:8765/mcp` by default; it tries
  ports 8765–8780 when the default is taken).

Through these endpoints a client can run any UI command, inject keyboard and mouse input,
create figures and write screenshots. Treat access to them as equivalent to control of
the running application.

### Off by default

Neither endpoint starts unless you turn it on explicitly, in one of these ways:

| How | Effect |
|-----|--------|
| `AppConfig{.enable_automation = true}` | Programmatic opt-in for an embedding app |
| `SPECTRA_AUTOMATION=1` | Environment opt-in (`1`, `true`, `yes`, `on`) |
| `SPECTRA_AUTO_SOCKET=/path/to.sock` | Opt-in with an explicit socket path |

```bash
export SPECTRA_AUTOMATION=1
export SPECTRA_MCP_TOKEN="$(openssl rand -hex 32)"   # optional; otherwise one is generated
./build/spectra
```

### Unix socket

- Created under `$XDG_RUNTIME_DIR` (a per-user `0700` directory) when it is set, otherwise
  `$TMPDIR` or `/tmp`.
- The socket node is created with `umask 077`, so only the owner can connect, and the
  server also checks the peer's uid (`SO_PEERCRED` / `getpeereid`) and drops connections
  from other users.

### MCP HTTP server

- Binds to `127.0.0.1` only. `SPECTRA_MCP_BIND` can change this, and Spectra logs a warning
  when it does. Do not expose the server on a network you do not trust.
- **Token auth.** Every request, including `GET /`, must carry
  `Authorization: Bearer <token>` (or `X-Spectra-Token: <token>`). The token is either
  `$SPECTRA_MCP_TOKEN`, or a random 256-bit value generated for each process.
- **Token discovery.** On startup the server writes
  `<runtime dir>/spectra-mcp-<pid>.json` with mode `0600`, containing
  `{"endpoint": ..., "token": ..., "pid": ...}`, and logs the file path (never the token).
  The file is deleted when the server stops.
- **Browser protections.**
  - Requests that carry an `Origin` header are rejected, which blocks cross-site requests
    from web pages.
  - The `Host` header must be `127.0.0.1`, `localhost` or `[::1]`, optionally with the
    server's port. This blocks DNS rebinding.
  - `POST` requests must use `Content-Type: application/json`, so a `text/plain` or form
    request a browser can send without a preflight is refused.

Example client call:

```bash
TOKEN_FILE=$(ls -t "${XDG_RUNTIME_DIR:-/tmp}"/spectra-mcp-*.json | head -1)
TOKEN=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["token"])' "$TOKEN_FILE")
curl -s -X POST http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer $TOKEN" \
  -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}'
```

## Update check

The `spectra` app asks `https://github.com/danlil240/Spectra/releases/latest` for the latest version, at most once a
day, with the `curl` or `wget` of the system and over HTTPS only. It reads the version number from the answer and
shows it; it downloads and runs nothing. Settings > UI Defaults switches it off. The libraries, `spectra-backend` and
headless programs make no such request.

## Backend and topic socket

`spectra-backend`, and an app that takes topics, listen on a Unix domain socket
(`spectra-<pid>.sock`). Whoever can connect can change figures, read their data and write
image files, so only your own account may: the socket file is created owner-only. On Windows
it gets an access list for your account alone before anybody can connect, and the C++, Python
and Rust clients refuse a socket file that belongs to another account (other than the system
or the administrators). On Linux and macOS the socket is in `$XDG_RUNTIME_DIR`, which only you
can write to, or, when that is not set, in the temporary directory (`$TMPDIR`, `/tmp`). Others
may put files there, so a client that looks for a backend in such a directory takes only
sockets of its own account. It does use the socket that you name in `SPECTRA_SOCKET` or in the
call, whoever it belongs to. Nothing listens on the network.

## UDP topic bridge

`spectra-backend --udp-bridge [HOST:]PORT` (or `SPECTRA_UDP_BRIDGE`, which in-process apps
also read) turns UDP datagrams into topics; see [docs/topics.md](docs/topics.md#bridges-udp-json--csv).

- **Off by default.** Nothing listens unless the flag or the environment variable is set.
- **Loopback by default.** A bare port binds `127.0.0.1`. Binding another address, such
  as `0.0.0.0`, must be written out explicitly, and Spectra logs a warning when it does.
- **No authentication.** Any process or host that can reach the port can create topics and
  publish samples, which changes what plots show. Bind a non-loopback address only on a
  network you trust, or put a firewall in front of the port.
- **Bounded.** Datagrams are at most 64 KiB, JSON nesting is limited to 32 levels and 1024
  fields per message, a bridge creates at most 1024 distinct topics, and its hand-off queue
  to the event loop is bounded, so a flood is dropped instead of exhausting memory.
- The bridge only creates and publishes topics. It cannot subscribe, read data back, run
  commands or touch files.

### Screenshot output paths

`capture_screenshot` and `capture_window` write only inside the capture directory:

- `$SPECTRA_CAPTURE_DIR` if it is set, otherwise
- `$XDG_RUNTIME_DIR/spectra-captures`, otherwise
- `<tmp>/spectra-captures-<uid>`.

The directory is created with mode `0700` and must be a real directory (not a symlink)
owned by the current user. A `path` argument is resolved relative to that directory.
Absolute paths outside it, and any `..` component, are rejected. The tool result returns
the absolute path that was written.
