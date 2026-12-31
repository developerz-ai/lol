#!/usr/bin/env python3
"""A fake MCP stdio server for lol's tests. Behaviour is set by environment variables:

FAKE_MCP_PAGES      tools/list pages (default 1); every page but the last returns nextCursor
FAKE_MCP_EXTRA      number of extra generated tools t0..tN-1 (default 0)
FAKE_MCP_SILENT     "1": never answer anything (handshake deadline test)
FAKE_MCP_DELAY      seconds to sleep before answering initialize
FAKE_MCP_BAD_TOOL   "1": also list a tool with a non-object inputSchema (dropped by the client)
FAKE_MCP_CYCLE      "1": always answer tools/list with the same nextCursor (pagination cycle)
FAKE_MCP_IGNORE_EOF "1": keep running after stdin closes (forces the kill ladder)
FAKE_MCP_IGNORE_TERM "1": ignore SIGTERM (only SIGKILL ends it)
FAKE_MCP_EXIT_DELAY seconds to keep running after stdin closes (default 0)
FAKE_MCP_NOTES      a path: every notification received is appended to it, one JSON line each
FAKE_MCP_LISTS      a path: every tools/list appends the monotonic clock in seconds, one line each
FAKE_MCP_STDERR_ENV a variable name: print its value to stderr and exit 1 before answering anything
FAKE_MCP_LOCK       a path: hold an exclusive lock on it, or exit 1 at once when another process does
FAKE_MCP_TOOL       also list a read-only tool with this name; it echoes its arguments
FAKE_MCP_ROWS       "1": also list `rows`, which returns `count` JSON rows {id, kind, name} as text
FAKE_MCP_PROTOCOL   the protocolVersion initialize answers (default 2025-06-18)
"""
import fcntl
import json
import os
import signal
import subprocess
import sys
import time

pages = int(os.environ.get("FAKE_MCP_PAGES", "1"))
extra = int(os.environ.get("FAKE_MCP_EXTRA", "0"))
silent = os.environ.get("FAKE_MCP_SILENT") == "1"
delay = float(os.environ.get("FAKE_MCP_DELAY", "0"))
bad_tool = os.environ.get("FAKE_MCP_BAD_TOOL") == "1"
cycle = os.environ.get("FAKE_MCP_CYCLE") == "1"
ignore_eof = os.environ.get("FAKE_MCP_IGNORE_EOF") == "1"
exit_delay = float(os.environ.get("FAKE_MCP_EXIT_DELAY", "0"))
notes = os.environ.get("FAKE_MCP_NOTES")
lists = os.environ.get("FAKE_MCP_LISTS")
rows = os.environ.get("FAKE_MCP_ROWS") == "1"
extra_tool = os.environ.get("FAKE_MCP_TOOL")
changed = False
children = []

if os.environ.get("FAKE_MCP_IGNORE_TERM") == "1":
    signal.signal(signal.SIGTERM, signal.SIG_IGN)


def send(msg):
    sys.stdout.write(json.dumps(msg) + "\n")
    sys.stdout.flush()


def tool(name, desc, read_only=False):
    return {
        "name": name,
        "description": desc,
        "inputSchema": {"type": "object", "properties": {"text": {"type": "string"}, "seconds": {"type": "number"}}},
        "annotations": {"readOnlyHint": read_only},
    }


def all_tools():
    tools = [
        tool("echo", "Echo the arguments back.\nSecond line.", read_only=not changed),
        tool("slow", "Sleep for `seconds`."),
        tool("fail", "Return an error result."),
        tool("image", "Return two images."),
        tool("big", "Return a large text.", read_only=True),
        tool("trigger_change", "Add a tool and send list_changed."),
        tool("spawn_child", "Spawn a long-lived grandchild."),
        tool("whoami", "pid and pgid of the server.", read_only=True),
    ]
    if changed:
        tools.append(tool("added", "Appeared after list_changed."))
    if extra_tool:
        tools.append(tool(extra_tool, "Named by the test.", read_only=True))
    if rows:
        tools.append(tool("rows", "Return `count` JSON rows.", read_only=True))
    for i in range(extra):
        tools.append(tool("t%d" % i, "Generated tool %d." % i))
    if bad_tool:
        tools.append({"name": "broken", "inputSchema": "nope"})
    return tools


def page(cursor):
    tools = all_tools()
    if cycle:
        return {"tools": tools[:1], "nextCursor": "again"}
    n = max(1, pages)
    size = (len(tools) + n - 1) // n
    index = int(cursor) if cursor else 0
    chunk = tools[index * size:(index + 1) * size]
    result = {"tools": chunk}
    if index + 1 < n:
        result["nextCursor"] = str(index + 1)
    return result


def call(name, args):
    global changed
    if name in ("echo", extra_tool):
        return {"content": [{"type": "text", "text": json.dumps(args, sort_keys=True)}]}
    if name == "slow":
        time.sleep(float(args.get("seconds", 5)))
        return {"content": [{"type": "text", "text": "slept"}]}
    if name == "fail":
        return {"content": [{"type": "text", "text": "it broke"}], "isError": True}
    if name == "image":
        img = {"type": "image", "data": "aGVsbG8=", "mimeType": "image/png"}
        return {"content": [{"type": "text", "text": "two pictures"}, img, img]}
    if name == "big":
        return {"content": [{"type": "text", "text": "x" * 80000}]}
    if name == "trigger_change":
        changed = True
        send({"jsonrpc": "2.0", "method": "notifications/tools/list_changed"})
        return {"content": [{"type": "text", "text": "changed"}]}
    if name == "spawn_child":
        children.append(subprocess.Popen(["sleep", "300"]))
        return {"content": [{"type": "text", "text": str(children[-1].pid)}]}
    if name == "die_held":  # a process of another session has its pipes, for as long as `while` is there
        subprocess.Popen(["sh", "-c", 'while [ -d "$0" ]; do sleep 0.05; done', args["while"]], start_new_session=True)
        os._exit(3)
    if name == "stall":
        time.sleep(300)  # stops reading stdin: lol's writes to it block
        return {"content": [{"type": "text", "text": "woke"}]}
    if name == "rows":
        n = int(args.get("count", 10))
        data = [{"id": i, "kind": "odd" if i % 2 else "even", "name": "row %d" % i + "x" * int(args.get("pad", 0))} for i in range(n)]
        return {"content": [{"type": "text", "text": json.dumps(data)}]}
    if name == "whoami":
        return {"content": [{"type": "text", "text": "%d %d" % (os.getpid(), os.getpgid(0))}]}
    return None


def main():
    print("fake-mcp: starting (a banner on stdout, as real servers do)", flush=True)
    sys.stderr.write("fake-mcp: stderr is alive\n")
    sys.stderr.flush()
    if os.environ.get("FAKE_MCP_STDERR_ENV"):
        sys.stderr.write("fake-mcp: bad key %s\n" % os.environ[os.environ["FAKE_MCP_STDERR_ENV"]])
        sys.stderr.flush()
        sys.exit(1)
    if os.environ.get("FAKE_MCP_LOCK"):
        lock = open(os.environ["FAKE_MCP_LOCK"], "w")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            sys.stderr.write("fake-mcp: lock held\n")
            sys.exit(1)
    for line in sys.stdin:
        line = line.strip()
        if not line or silent:
            continue
        msg = json.loads(line)
        method = msg.get("method")
        mid = msg.get("id")
        if mid is None:
            # notifications (initialized, cancelled) need no answer; recorded when asked
            if notes:
                with open(notes, "a") as f:
                    f.write(json.dumps(msg, sort_keys=True) + "\n")
            continue
        if method == "initialize":
            time.sleep(delay)
            send({"jsonrpc": "2.0", "id": mid, "result": {
                "protocolVersion": os.environ.get("FAKE_MCP_PROTOCOL", "2025-06-18"),
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "fake", "version": "1"}}})
        elif method == "tools/list":
            if lists:
                with open(lists, "a") as f:
                    f.write("%f\n" % time.monotonic())
            send({"jsonrpc": "2.0", "id": mid, "result": page((msg.get("params") or {}).get("cursor"))})
        elif method == "tools/call":
            params = msg.get("params") or {}
            result = call(params.get("name"), params.get("arguments") or {})
            if result is None:
                send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32602, "message": "unknown tool"}})
            else:
                send({"jsonrpc": "2.0", "id": mid, "result": result})
        else:
            send({"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": "no such method"}})
    time.sleep(exit_delay)
    if ignore_eof:
        while True:
            time.sleep(1)


if __name__ == "__main__":
    main()
