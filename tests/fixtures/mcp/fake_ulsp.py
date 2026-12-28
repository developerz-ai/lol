#!/usr/bin/env python3
"""A fake ulsp (universal-lsp's MCP server) for lol's tests: it says what a script says.

FAKE_ULSP: the path of a JSON file, read again for every request:
  says      serverInfo.name (default "ulsp")
  starting  seconds before initialize is answered
  old       true: `relations` lists no references, as before ulsp 1.0
  answers   {"<tool> <handle or query>[ <cursor>]": answer or [the 1st, the 2nd, … the last stays]}
An answer is a text, {"after": seconds, "text": …}, or {"die": true}. Without one `settle` has
every change, and anything else is not found. Each request is a line in "<script>.calls", behind a
tab the repository it is about; the server's pid is the first line.
"""
import json
import os
import sys
import threading
import time

path = os.environ["FAKE_ULSP"]
counts = {}
lock = threading.Lock()


def script():
    with open(path) as f:
        return json.load(f)


def note(line):
    with open(path + ".calls", "a") as f:
        f.write(line + "\n")


def send(mid, result):
    with lock:
        sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": mid, "result": result}) + "\n")
        sys.stdout.flush()


def tool(name, params, **more):
    properties = {p: {"type": "string"} for p in [*params, "projectPath"]}
    properties.update(more)
    return {
        "name": name,
        "description": name,
        "inputSchema": {"type": "object", "properties": properties},
        "annotations": {"readOnlyHint": True},
    }


def tools(old):
    directions = ["callers", "callees"] + ([] if old else ["references"])
    return [
        tool("settle", ["timeout_ms"]),
        tool("search", ["query", "limit", "cursor"]),
        tool("relations", ["handle", "allow_heuristic", "limit", "cursor"],
             direction={"type": "string", "enum": directions}),
    ]


def answer(mid, name, args):
    key = " ".join(str(a) for a in (name, args.get("handle", args.get("query")), args.get("cursor")) if a)
    note(key + "\t" + args.get("projectPath", ""))
    default = "status: not_found\nsummary: nothing\nindex: epoch 1 · pending 0 files\n"
    if name == "settle":
        default = "status: ok\nsummary: epoch 1, 0 files changed\nindex: epoch 1 · pending 0 files\n"
    said = script().get("answers", {}).get(key, default)
    if isinstance(said, list):
        n = counts.get(key, 0)
        counts[key] = n + 1
        said = said[min(n, len(said) - 1)]
    if isinstance(said, str):
        said = {"text": said}
    if said.get("die"):
        os._exit(3)
    result = {"content": [{"type": "text", "text": said["text"]}],
              "isError": said["text"].startswith("status: error")}
    if "after" in said:
        late = threading.Timer(said["after"], send, (mid, result))
        late.daemon = True
        late.start()
    else:
        send(mid, result)


def main():
    note("pid %d" % os.getpid())
    for line in sys.stdin:
        msg = json.loads(line)
        method, mid = msg.get("method"), msg.get("id")
        if mid is None:
            continue
        now = script()
        if method == "initialize":
            time.sleep(now.get("starting", 0))
            send(mid, {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                       "serverInfo": {"name": now.get("says", "ulsp"), "version": "1.3.0"}})
        elif method == "tools/list":
            send(mid, {"tools": tools(now.get("old", False))})
        else:
            answer(mid, msg["params"]["name"], msg["params"].get("arguments", {}))


if __name__ == "__main__":
    main()
