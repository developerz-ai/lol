#!/usr/bin/env python3
"""lol beside Claude Code and Codex: how long each takes to be there, and what memory it holds.

    bench/beside.py --lol <binary> [--claude <binary>] [--codex <binary>] [--runs 10] [--settle 10] [--json]

It measures the programs, not the models: each talks to a server of this script on this machine,
which answers every request at once, so nothing is spent and no network is in a number. Each gets
a home of its own with nothing in it but what stops its first-start questions: no plugins, no MCP
servers, no memory files. The first start in that home is left out: a program may fetch lists or
make a database then. Codex runs without its background server, which would add to its memory.
One after the other, on an idle machine, Linux only (/proc). `--claude ''` leaves one out.

  version  start to exit of `--version`
  asked    start in a terminal, with a line as the argument, until that line is at the model
  prompt   start until the prompt takes a line, in a terminal
  idle     memory of the program and all it started, --settle seconds after that: PSS, where a page
           that several processes map counts once among them. Each program runs from a copy of its
           own, so another session on the machine shares no page of it; one that maps the system's
           libraries still shares those
  used     the same after one line was answered
  size     the installed program

Exit codes: 0 measured · 1 a program did not do what is measured · 64 bad usage
"""

import argparse
import fcntl
import http.server
import json
import os
import pathlib
import pty
import re
import select
import shutil
import signal
import statistics
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

ANSWER = "beside-answer"
MODEL = "claude-opus-5-6"  # a name all three take; nobody by that name is asked
KEY = "no-real-key-of-the-bench"


class Server(http.server.ThreadingHTTPServer):
    """Speaks the three formats the programs use, and notes when a line of the user's came."""

    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.asked = threading.Event()
        self.asked_at = 0.0
        threading.Thread(target=self.serve_forever, daemon=True).start()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.server_port}"


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def handle(self):
        try:
            super().handle()
        except ConnectionError:
            pass  # a program that was stopped in the middle

    def send(self, body, kind="application/json"):
        data = body.encode()
        self.send_response(200)
        self.send_header("content-type", kind)
        self.send_header("content-length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_HEAD(self):
        self.send_response(200)
        self.send_header("content-length", "0")
        self.end_headers()

    def do_GET(self):
        self.send(json.dumps({"object": "list", "has_more": False, "data": [
            {"id": MODEL, "object": "model", "type": "model", "display_name": MODEL}]}))

    def do_POST(self):
        raw = self.rfile.read(int(self.headers.get("content-length") or 0))
        now = time.monotonic()  # the line is in the body
        path = self.path.split("?")[0]
        if path.endswith("/count_tokens"):
            return self.send('{"input_tokens": 10}')
        formats = {"/messages": anthropic, "/responses": responses, "/chat/completions": chat}
        for end, events in formats.items():
            if path.endswith(end):
                if b"LINE-OF-THE-USER" in raw and not self.server.asked.is_set():
                    self.server.asked_at = now
                    self.server.asked.set()
                return self.send(events(), "text/event-stream")
        return self.send("{}")


def sse(events, named=True):
    return "".join((f"event: {e['type']}\n" if named else "") + f"data: {json.dumps(e)}\n\n"
                   for e in events)


def anthropic():
    usage = {"input_tokens": 10, "output_tokens": 5}
    return sse([
        {"type": "message_start", "message": {
            "id": "msg_1", "type": "message", "role": "assistant", "model": MODEL, "content": [],
            "stop_reason": None, "stop_sequence": None, "usage": usage}},
        {"type": "content_block_start", "index": 0, "content_block": {"type": "text", "text": ""}},
        {"type": "content_block_delta", "index": 0,
         "delta": {"type": "text_delta", "text": ANSWER}},
        {"type": "content_block_stop", "index": 0},
        {"type": "message_delta", "delta": {"stop_reason": "end_turn", "stop_sequence": None},
         "usage": usage},
        {"type": "message_stop"}])


def responses():
    item = {"id": "msg_1", "type": "message", "role": "assistant", "status": "completed",
            "content": [{"type": "output_text", "text": ANSWER, "annotations": []}]}
    usage = {"input_tokens": 10, "output_tokens": 5, "total_tokens": 15,
             "input_tokens_details": {"cached_tokens": 0},
             "output_tokens_details": {"reasoning_tokens": 0}}
    return sse([
        {"type": "response.created", "response": {"id": "resp_1", "status": "in_progress"}},
        {"type": "response.output_item.added", "output_index": 0,
         "item": {**item, "status": "in_progress", "content": []}},
        {"type": "response.output_text.delta", "item_id": "msg_1", "output_index": 0,
         "content_index": 0, "delta": ANSWER},
        {"type": "response.output_item.done", "output_index": 0, "item": item},
        {"type": "response.completed", "response": {
            "id": "resp_1", "status": "completed", "output": [item], "usage": usage}}])


def chat():
    chunk = {"id": "c", "object": "chat.completion.chunk", "model": MODEL}
    return sse([
        {**chunk, "choices": [{"index": 0, "delta": {"role": "assistant", "content": ANSWER}}]},
        {**chunk, "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
         "usage": {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}},
    ], named=False) + "data: [DONE]\n\n"


class Program:
    """One of the three: how it is started, and what its empty home has to hold."""

    def __init__(self, name, binary, prompt):
        self.name = name
        self.binary = str(pathlib.Path(binary).resolve())
        self.prompt = prompt  # what its input row begins with

    def world(self, tmp, server):
        home, repo = tmp / "home", tmp / "repo"
        home.mkdir()
        repo.mkdir()
        subprocess.run(["git", "init", "-q", str(repo)], check=True)
        env = {"HOME": str(home), "PATH": os.environ["PATH"], "TERM": "xterm-256color",
               "LANG": "C.UTF-8", "COLUMNS": "120", "LINES": "40"}
        if self.name == "codex":
            config = home / ".codex"
            config.mkdir()
            (config / "config.toml").write_text(
                f'model = "{MODEL}"\nmodel_provider = "bench"\n'
                "check_for_update_on_startup = false\n[analytics]\nenabled = false\n"
                f'[model_providers.bench]\nname = "bench"\nbase_url = "{server.url}/v1"\n'
                'env_key = "OPENAI_API_KEY"\nwire_api = "responses"\n'
                f'[projects."{repo}"]\ntrust_level = "trusted"\n')
            env["OPENAI_API_KEY"] = KEY
            return repo, env
        env |= {"ANTHROPIC_API_KEY": KEY, "ANTHROPIC_BASE_URL": server.url}
        if self.name == "claude":
            env |= {"CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC": "1", "DISABLE_AUTOUPDATER": "1"}
            (home / ".claude.json").write_text(json.dumps({
                "hasCompletedOnboarding": True, "theme": "dark",
                "customApiKeyResponses": {"approved": [KEY[-20:]], "rejected": []},
                "projects": {str(repo): {"hasTrustDialogAccepted": True,
                                         "hasCompletedProjectOnboarding": True}}}))
        else:
            env["LOL_NO_UPDATE_CHECK"] = "1"
        return repo, env

    def terminal(self, *line):
        flags = {"lol": ["-m", f"env.anthropic/{MODEL}"], "claude": ["--model", MODEL],
                 "codex": ["--no-daemon"]}
        return [self.binary, *flags[self.name], *line]


def tree(pid):
    """The process and everything it started."""
    children = {}
    for entry in pathlib.Path("/proc").iterdir():
        if entry.name.isdigit():
            try:
                stat = (entry / "stat").read_text()
            except OSError:
                continue
            children.setdefault(int(stat.rpartition(")")[2].split()[1]), []).append(int(entry.name))
    found, todo = [], [pid]
    while todo:
        found.append(todo.pop())
        todo += children.get(found[-1], [])
    return found


def memory_mib(program, terminal):
    total = 0
    for p in tree(terminal.pid):
        try:
            rollup = pathlib.Path(f"/proc/{p}/smaps_rollup").read_text()
        except OSError:
            rollup = ""  # it ended meanwhile
        if pss := re.search(r"^Pss:\s+(\d+)", rollup, re.M):
            total += int(pss[1])
        elif p == terminal.pid:
            fail(program, "it ended before its memory was read", terminal.seen)
    return total / 1024


class Terminal:
    """A pty that answers what a terminal is asked at the start, and keeps what is shown."""

    ANSWERS = {b"\x1b[6n": b"\x1b[1;1R", b"\x1b[c": b"\x1b[?62;22c", b"\x1b[?u": b"\x1b[?0u",
               b"\x1b]11;?": b"\x1b]11;rgb:0000/0000/0000\x1b\\",
               b"\x1b]10;?": b"\x1b]10;rgb:ffff/ffff/ffff\x1b\\"}

    def __init__(self, argv, cwd, env):
        self.started = time.monotonic()
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(cwd)
            os.execve(argv[0], argv, env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        self.seen = b""

    def until(self, done, limit):
        """Reads until done(what was shown); the time since the start, or None."""
        end = time.monotonic() + limit
        while time.monotonic() < end:
            if select.select([self.fd], [], [], 0.05)[0]:
                try:
                    data = os.read(self.fd, 65536)
                except OSError:
                    return None
                self.seen += data
                for question, answer in self.ANSWERS.items():
                    for _ in range(data.count(question)):
                        os.write(self.fd, answer)
            if done(self.seen):
                return time.monotonic() - self.started
        return None

    def end(self):
        for p in tree(self.pid):
            try:
                os.kill(p, signal.SIGKILL)
            except OSError:
                pass
        os.waitpid(self.pid, 0)
        os.close(self.fd)


def fail(program, what, shown=b""):
    text = re.sub(rb"\x1b\[[0-9;?]*[a-zA-Z]", b" ", shown)[-1500:].decode(errors="replace")
    sys.exit(f"beside: {program.name}: {what}\n{text}")


def version_of(program, **options):
    try:
        return subprocess.run([program.binary, "--version"], capture_output=True, text=True,
                              check=True, timeout=60, **options).stdout.strip()
    except (OSError, subprocess.SubprocessError) as error:
        fail(program, f"no --version: {error}")


def once(program, server, repo, env, settle):
    """One round of all that takes a start."""
    start = time.monotonic()
    version_of(program, env=env, cwd=repo)
    version = time.monotonic() - start

    server.asked.clear()
    terminal = Terminal(program.terminal("LINE-OF-THE-USER"), repo, env)
    if terminal.until(lambda _: server.asked.is_set(), 60) is None:
        fail(program, "its first line never came to the model", terminal.seen)
    asked = server.asked_at - terminal.started
    terminal.end()

    terminal = Terminal(program.terminal(), repo, env)
    prompt = terminal.until(lambda seen: program.prompt in seen, 60)
    if prompt is None:
        fail(program, "no prompt", terminal.seen)
    terminal.until(lambda _: False, settle)
    idle = memory_mib(program, terminal)
    # That it was the prompt, and no question of a first start: a line is answered.
    os.write(terminal.fd, b"LINE-OF-THE-USER")
    terminal.until(lambda _: False, 0.5)
    os.write(terminal.fd, b"\r")
    if terminal.until(lambda seen: ANSWER.encode() in seen, 60) is None:
        fail(program, "a typed line got no answer", terminal.seen)
    terminal.until(lambda _: False, 2)
    used = memory_mib(program, terminal)
    terminal.end()
    return {"version": version * 1000, "asked": asked * 1000, "prompt": prompt * 1000,
            "idle": idle, "used": used}


def end_all_of(home):
    """Also the daemons that a program left behind: what runs from the directory made for it."""
    for entry in pathlib.Path("/proc").iterdir():
        try:
            if entry.name.isdigit() and os.readlink(entry / "exe").startswith(home + "/"):
                os.kill(int(entry.name), signal.SIGKILL)
        except OSError:
            pass


def measure(program, runs, settle):
    says = version_of(program)
    size = os.path.getsize(program.binary) / 1024 / 1024
    server = Server()
    with tempfile.TemporaryDirectory(prefix="beside-", ignore_cleanup_errors=True) as name:
        copy = pathlib.Path(name) / "bin" / program.name
        copy.parent.mkdir()
        shutil.copy2(program.binary, copy)
        program.binary = str(copy)
        repo, env = program.world(pathlib.Path(name), server)
        try:
            rounds = [once(program, server, repo, env, settle) for _ in range(runs + 1)][1:]
        finally:
            end_all_of(name)
    server.shutdown()
    medians = {key: round(statistics.median(r[key] for r in rounds), 1) for key in rounds[0]}
    return {"name": program.name, "says": says, **medians, "size": round(size, 1)}


def main():
    parser = argparse.ArgumentParser(add_help=True, description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--lol", required=True)
    parser.add_argument("--claude", default=shutil.which("claude"))
    parser.add_argument("--codex", default=shutil.which("codex"))
    parser.add_argument("--runs", type=int, default=10)
    parser.add_argument("--settle", type=float, default=10)
    parser.add_argument("--json", action="store_true")
    try:
        args = parser.parse_args()
    except SystemExit as e:
        sys.exit(64 if e.code else 0)
    programs = [Program("lol", args.lol, "❯".encode())]
    if args.claude:
        programs.append(Program("claude", args.claude, "❯".encode()))
    if args.codex:
        programs.append(Program("codex", args.codex, "›".encode()))
    rows = [measure(p, args.runs, args.settle) for p in programs]
    if args.json:
        print(json.dumps(rows, indent=2))
        return
    for row in rows:
        print(f"{row['name']} ({row['says']}): --version {row['version']} ms · asked {row['asked']}"
              f" ms · prompt {row['prompt']} ms · idle {row['idle']} MiB · used {row['used']} MiB"
              f" · {row['size']} MiB on disk")


if __name__ == "__main__":
    main()
