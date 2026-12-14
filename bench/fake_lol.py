#!/usr/bin/env python3
"""A stand-in for the lol binary, used only by bench/selftest to prove the harness.

It speaks to the fake provider the way lol does (OpenAI chat completions through
OPENAI_BASE_URL, streamed), so a selftest run exercises every path of lol-bench:
`-v`, the REPL under a pty with `/exit`, `-p --json` with text events, six `task`
tool calls answered by six concurrent subagent streams, and the judge.
"""

import json
import os
import sys
import threading
import urllib.request

BASE = os.environ.get("OPENAI_BASE_URL", "")
KEY = os.environ.get("OPENAI_API_KEY", "")


def emit(event):
    sys.stdout.write(json.dumps(event, separators=(",", ":")) + "\n")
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
        print("lol 0.0.0-fake")
        return 0
    if "-p" in argv:
        return headless(argv[-1])
    return repl()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
