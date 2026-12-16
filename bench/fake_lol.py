#!/usr/bin/env python3
"""A stand-in for the lol binary, used only by bench/selftest to prove the harness.

It speaks to the fake provider the way lol does (OpenAI chat completions through
OPENAI_BASE_URL, streamed), so a selftest run exercises every path of lol-bench:
`-v`, the REPL under a pty with `/exit`, `-p --json` with text events, six `task`
tool calls answered by six concurrent subagent streams, and the judge.

Negative controls for the selftest (set by a wrapper script, since lol-bench gives lol a clean
environment): FAKE_LOL_SERIAL=1 runs the subagents one after another, FAKE_LOL_HANG=1 makes
`-v` hang, FAKE_LOL_SPACED=1 prints events with spaces after separators, FAKE_LOL_NESTED=1
prints text only nested inside another event ({"t":"status","detail":{"t":"text"}}),
FAKE_LOL_ARRAY=1 prints text events wrapped in an array ([{"t":"text"}]).
"""

import json
import os
import sys
import threading
import urllib.request

BASE = os.environ.get("OPENAI_BASE_URL", "")
KEY = os.environ.get("OPENAI_API_KEY", "")
SERIAL = os.environ.get("FAKE_LOL_SERIAL") == "1"
HANG = os.environ.get("FAKE_LOL_HANG") == "1"
SPACED = os.environ.get("FAKE_LOL_SPACED") == "1"
NESTED = os.environ.get("FAKE_LOL_NESTED") == "1"
ARRAY = os.environ.get("FAKE_LOL_ARRAY") == "1"


def emit(event):
    sys.stdout.write(json.dumps(event, separators=(", ", ": ") if SPACED else (",", ":")) + "\n")
    sys.stdout.flush()


def post(messages, on_text=None):
    """One streamed chat completion. Returns (text, tool_calls)."""
    body = json.dumps(
        {"model": "bench-model", "stream": True, "messages": messages},
        separators=(",", ":"),
    ).encode()
    req = urllib.request.Request(
        BASE + "/chat/completions",
        data=body,
        headers={"Authorization": "Bearer " + KEY, "Content-Type": "application/json"},
    )
    text, calls = [], {}
    with urllib.request.urlopen(req, timeout=30) as resp:
        for raw in resp:
            line = raw.decode().strip()
            if not line.startswith("data: ") or line == "data: [DONE]":
                continue
            chunk = json.loads(line[6:])
            for choice in chunk.get("choices", []):
                delta = choice.get("delta", {})
                if delta.get("content"):
                    text.append(delta["content"])
                    if on_text:
                        on_text(delta["content"])
                for call in delta.get("tool_calls", []):
                    calls[call["index"]] = call
    return "".join(text), [calls[i] for i in sorted(calls)]


def headless(prompt):
    def show(delta):
        if NESTED:
            emit({"t": "status", "detail": {"t": "text", "delta": delta}})
        elif ARRAY:
            emit([{"t": "text", "agent": "main", "delta": delta}])
        else:
            emit({"t": "text", "agent": "main", "delta": delta})

    messages = [{"role": "user", "content": prompt}]
    text, calls = post(messages, show)
    if calls:
        results = [None] * len(calls)

        def run(i, call):
            args = json.loads(call["function"]["arguments"])
            results[i] = post([{"role": "user", "content": args["prompt"]}])[0]

        threads = [threading.Thread(target=run, args=(i, c)) for i, c in enumerate(calls)]
        for t in threads:
            t.start()
            if SERIAL:
                t.join()
        for t in threads:
            t.join()
        messages.append({"role": "assistant", "tool_calls": calls})
        for call, result in zip(calls, results):
            messages.append({"role": "tool", "tool_call_id": call["id"], "content": result})
        text, _ = post(messages, show)
    verdict, _ = post(
        [{"role": "user", "content": "You are the judge of an autonomous engineering run."}]
    )
    ok = json.loads(verdict)["verdict"] == "met"
    emit({"t": "done", "exit": 0 if ok else 1, "report": text})
    return 0 if ok else 1


def repl():
    urllib.request.urlopen(BASE + "/models", timeout=10).read()
    sys.stdout.write("fake-lol> ")
    sys.stdout.flush()
    for line in sys.stdin:
        if line.strip() == "/exit":
            return 0
        sys.stdout.write("fake-lol> ")
        sys.stdout.flush()
    return 1


def main(argv):
    if argv[:1] in (["-v"], ["--version"]):
        if HANG:
            threading.Event().wait()
        print("lol 0.0.0-fake")
        return 0
    warmed = os.path.join(os.environ["HOME"], ".fake-lol-warmed")
    if argv[:1] == ["models"]:
        urllib.request.urlopen(BASE + "/models", timeout=10).read()
        open(warmed, "w").close()
        return 0
    if not os.path.exists(warmed):
        sys.exit("fake-lol: measured on a cold start: the harness did not run `lol models` first")
    if "-p" in argv:
        return headless(argv[-1])
    return repl()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
