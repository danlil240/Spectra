#!/usr/bin/env python3
"""Talk to a running Spectra app over its local MCP server.

    python3 spectra_mcp.py                          list the running apps (pid and URL)
    python3 spectra_mcp.py get_state                call a tool
    python3 spectra_mcp.py wait_frames '{"count": 10}'
    python3 spectra_mcp.py --pid 1234 get_state     choose the app when several run

From Python: `from spectra_mcp import call`, then `call("wait_frames", count=10)`.

The app writes its URL and access token to a file that only its user can read. This script
reads that file itself and sends the token only to that app on this computer. It does not
show the token.

`headers` is for Claude Code, which runs it as the `headersHelper` of the MCP server.
"""

import argparse
import itertools
import json
import os
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

_ids = itertools.count(1)


class SpectraError(RuntimeError):
    pass


def _alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        pass
    return True


def _apps():
    """The running apps, newest first, each with `pid`, `endpoint` and `token`."""
    if not hasattr(os, "getuid"):
        raise SpectraError("the Spectra MCP server runs on Linux and macOS only")
    folder = os.environ.get("XDG_RUNTIME_DIR", "")
    if not os.path.isdir(folder):
        folder = tempfile.gettempdir()
    found = []
    for path in Path(folder).glob("spectra-mcp-*.json"):
        try:
            info = path.lstat()
            if info.st_uid != os.getuid():  # /tmp is shared: ignore files of other accounts
                continue
            app = json.loads(path.read_text())
            if _alive(app["pid"]):
                found.append((info.st_mtime, app))
        except (OSError, ValueError, KeyError, TypeError):
            continue  # the app just quit, or the file is not one of ours
    return [app for _, app in sorted(found, key=lambda item: item[0], reverse=True)]


def _select(pid=None):
    apps = [app for app in _apps() if pid is None or app["pid"] == pid]
    if not apps:
        raise SpectraError("no running Spectra app with automation on; start it with "
                           "SPECTRA_AUTOMATION=1 spectra")
    if len(apps) > 1:
        listed = ", ".join(f"{app['pid']} ({app['endpoint']})" for app in apps)
        raise SpectraError(f"several Spectra apps run, choose one by pid: {listed}")
    host = urllib.parse.urlsplit(apps[0]["endpoint"]).hostname
    if host not in ("127.0.0.1", "localhost"):
        raise SpectraError(f"the app listens on {host}, this script only talks to 127.0.0.1")
    return apps[0]


def call(tool, pid=None, **arguments):
    """Call an MCP tool of the running app and return its result as a dict."""
    app = _select(pid)
    body = {"jsonrpc": "2.0", "id": next(_ids), "method": "tools/call",
            "params": {"name": tool, "arguments": arguments}}
    request = urllib.request.Request(app["endpoint"], json.dumps(body).encode(), {
        "Authorization": "Bearer " + app["token"], "Content-Type": "application/json"})
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))  # never via a proxy
    try:
        with opener.open(request, timeout=30) as response:
            reply = json.load(response)
    except urllib.error.URLError as error:
        raise SpectraError(f"{app['endpoint']}: {error}") from None
    if "error" in reply:
        raise SpectraError(reply["error"].get("message", "request failed"))
    result = reply["result"]
    if result.get("isError"):
        raise SpectraError(result["content"][0]["text"])
    return result.get("structuredContent", {})


def _headers():
    url = os.environ.get("CLAUDE_CODE_MCP_SERVER_URL")
    if not url:
        raise SpectraError("`headers` is run by Claude Code when it connects, not by hand")
    for app in _apps():
        if app["endpoint"] == url:
            return {"Authorization": "Bearer " + app["token"]}
    raise SpectraError(f"no running Spectra app at {url}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pid", type=int, help="the app to use when several run")
    parser.add_argument("tool", nargs="?", help="tool to call; without it, list the apps")
    parser.add_argument("arguments", nargs="?", default="{}", help="its arguments as JSON")
    options = parser.parse_args()
    if options.tool is None:
        output = [{"pid": app["pid"], "url": app["endpoint"]} for app in _apps()]
    elif options.tool == "headers":
        output = _headers()
    else:
        try:
            arguments = json.loads(options.arguments)
        except ValueError as error:
            raise SpectraError(f"the arguments are not valid JSON: {error}") from None
        if not isinstance(arguments, dict):
            raise SpectraError('the arguments must be a JSON object, such as {"count": 10}')
        output = call(options.tool, options.pid, **arguments)
    print(json.dumps(output))


if __name__ == "__main__":
    try:
        main()
    except SpectraError as error:
        sys.exit(f"spectra_mcp: {error}")
