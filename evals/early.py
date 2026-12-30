#!/usr/bin/env python3
"""Early measurements: what an agent has understood before it changes anything, many tries cheap.

  OPENROUTER_API_KEY=… python3 -I evals/early.py --lol STATIC_BIN --image IMAGE \\
      --task 32-ledger-cents --stop list --model env.openrouter/… --tries 10 --max-cost 0.50 \\
      --out tries.jsonl

A whole run costs a lot and gives one data point; what it will miss is usually decided by its
done-when list. Each try starts lol on a task's base in a HOME of its own and is ended
  --stop list   at its first `done_when` call, or
  --stop edit   before its first file change,
whichever comes first; `requests` counts main's replies up to there (round trips), `batched` its
calls that came inside a `batch`. "First file change" is the first main-agent `edit` or `write` inside the
checkout, or any tool result after which `git status` of the checkout differs from its start (a
`bash` redirect, a worker), checked at every tool result. A line per try: what it said, its lists, why it stopped, its cost from that
try's own lol.db (a shared key's usage would count other people's work). Whether a try passes is
graded on those lines with evals/early.md, blind to the version. A try is ended with a call out, so
lol is asked to end first (SIGTERM) and writes down what it thinks that call has cost: the cost is
an estimate to that extent. It is null when lol had to be killed, or a call in lol.db has no cost.

A try that ends in a provider error, or that lol ends with no `done` event before any stop, is void:
kept in the file, not counted, repeated. Each line has a run id and a try id that are unique
across invocations. Transcript text is redacted (tokens, private keys, the configured key) before
it is written.

Isolation: every try's lol runs in a container of its own (docker, or podman), never on the host.
It sees the try's checkout at /work, an empty HOME at /home/user and the lol binary, read-only;
its environment is HOME, LANG and OPENROUTER_API_KEY, nothing else. No other path of the host
is mounted: not your home, not this repo with the task's gold. Without a container engine, or
with an image where `lol -v`, git and python3 don't run, the runner refuses to start (exit 75).
That check runs without the key and shows none of the image's output; a refusal is printed with
the key taken out.
The image is yours to name: any one with git, python3 and sqlite3 whose libc runs the binary
(a static release build runs anywhere). Nothing starts once the cost so far plus one --try-cost
passes --max-cost. --budget POOL takes --max-cost from the eval budget ledger
(evals/results/budget.jsonl, evals/budget.py): what the pool has left, or --max-cost when lower;
a spent pool refuses the run, and what the run spent is written back at its end, or null when the
cost of a try is not known. Such a try counts as its whole --try-cost against the cap, and the run
exits 1: the pool refuses the next one until the cost is written in. Exit 3: too few tries that count.
"""

from __future__ import annotations

import argparse
import collections
import contextlib
import concurrent.futures
import importlib.util
import json
import os
import re
import subprocess
import sys
import shlex
import shutil
import tempfile
import threading
import time
import uuid
from pathlib import Path

spec = importlib.util.spec_from_file_location("harness", Path(__file__).with_name("harness.py"))
harness = importlib.util.module_from_spec(spec)
sys.modules["harness"] = harness
spec.loader.exec_module(harness)

PROVIDER_ERROR = re.compile(r"^provider error")
# Tools that never change files; any other call, a worker's included, may have.
READ_ONLY = {"read", "grep", "glob", "todo", "done_when", "web", "skill", "mcp_list_tools",
             "mcp_describe_tools"}
MAX_SAID = 200_000  # a try's words kept for grading; the decisive part comes early


def redact(value, key: str):
    """Text fields with tokens, private keys and the configured key removed, before writing."""
    if isinstance(value, list):
        return [redact(v, key) for v in value]
    if isinstance(value, dict):  # a malformed call's items can be objects
        return {redact(k, key): redact(v, key) for k, v in value.items()}
    if not isinstance(value, str):
        return value
    value = harness.redact(value)
    return value.replace(key, "[redacted]") if key else value


def tree_state(work: Path) -> str:
    """The checkout's commit and changes, as git sees them (the agent's own scratch lives
    outside it): an edit committed in the same `bash` call, on any branch, still moves it;
    creating or switching a branch does not."""
    commits = sorted(set(harness.tree_git(work, "for-each-ref", "--format=%(objectname)",
                                          "refs/heads").split()))  # a new branch adds none
    return " ".join(commits) + "\0" + harness.tree_git(
        work, "status", "--porcelain=v1", "-z", "--untracked-files=all")


def read_until(lines, stop: str, work: Path, changed=lambda: False) -> dict:
    """Follows the event stream up to the point that decides the measurement. `changed` says
    whether the checkout differs from its start; it is asked at every tool call and result.

    The stream lags the process: when a check sees a change, the call that made it may not have
    been read yet. Every call announces itself before it runs, so the cut goes at the earliest
    call that can have made it: one still running at the last clean check, or the next one
    announced. Words before that call came before the change and count. Which of two running
    `bash` calls wrote is beyond what the stream shows: the cut goes at the earlier one, so an
    ambiguous try counts against readiness, the same way for every version compared."""
    said: list[str] = []
    size = 0  # characters in `said`, kept as they arrive
    seen = {"todo": [], "done_when": [], "calls": [], "requests": 0, "batched": 0,
            "stopped": "eof", "void": False}
    running: dict[str, list[int]] = {}  # agent -> where in `said` each unfinished call began
    suspects: list[int] = []  # calls that may have made a change the last check missed
    moved = False  # a check saw a change; the cut waits for its call

    def result(stopped=None, cut=None):
        seen["said"] = "".join(said)[:MAX_SAID if cut is None else min(cut, MAX_SAID)]
        if stopped:
            seen["stopped"] = stopped
        return seen

    for raw in lines:
        try:
            ev = json.loads(raw.decode(errors="replace"))
        except ValueError:
            continue
        t, agent, here = ev.get("t"), ev.get("agent", "main"), size
        if t == "tool":
            if moved:
                return result("edit", here)  # the first call announced after the change was seen
            # Calls queue per agent, read-only ones as None: they finish but never write.
            running.setdefault(agent, []).append(None if ev.get("name") in READ_ONLY else here)
        elif t == "tool_result" and running.get(agent):
            running[agent].pop(0)
        if t in ("tool", "tool_result"):
            if changed():  # any agent, any tool: the checkout moved
                if t == "tool" and running[agent][-1] is not None:
                    suspects.append(here)  # this very call may already have run
                if suspects:
                    return result("edit", min(suspects))
                moved = True  # made by a call not yet read: words up to its announcement count
            suspects = [p for ps in running.values() for p in ps if p is not None]
        if agent != "main":
            continue
        if t == "usage":
            seen["requests"] += 1  # one per reply of main's: the round trips so far
        elif t == "text" and size < MAX_SAID:
            said.append(ev["delta"])
            size += len(ev["delta"])
        elif t == "done":
            seen["void"] = bool(PROVIDER_ERROR.match(ev.get("report", "")))
            return result("done")
        elif t == "tool":
            name, args = ev["name"], ev.get("args") or {}
            if name in ("edit", "write"):
                if (work / str(args.get("path", ""))).resolve().is_relative_to(work.resolve()):
                    return result("edit")
            said.append("\n")
            size += 1
            seen["calls"].append(name)
            seen["batched"] += "#" in str(ev.get("id", ""))  # `<batch id>#<n>`: sent in a batch
            if name == "todo":
                seen["todo"] = [i.get("text", "") for i in args.get("items", [])
                                if isinstance(i, dict)]
            if name == "done_when":
                seen["done_when"] = args.get("items", [])
                if stop == "list":
                    return result("list")
    return result()


INSIDE = Path("/work")  # the checkout, as the agent sees it


def identity(engine: str) -> list[str]:
    """Run as whoever owns the mounts on the host. Rootful docker: your uid. Rootless docker:
    the container's root, which is you on the host. Podman: keep-id maps you through."""
    if Path(engine).name == "podman":
        return ["--userns=keep-id"]
    r = subprocess.run([engine, "info", "--format", "{{json .SecurityOptions}}"],
                       capture_output=True, text=True, env=engine_env(), timeout=60)
    return [] if "rootless" in r.stdout else ["--user", f"{os.getuid()}:{os.getgid()}"]


def container(engine: str, image: str, lol: str, work: Path, home: Path, name: str,
              argv: list[str], user: list[str], entry: tuple[str, ...] = ("lol",),
              key: bool = True) -> list[str]:
    """The command that runs lol on one try's checkout, and nothing else of the host. The key is
    passed by name, so its value is in no argv."""
    return [engine, "run", "--rm", "-i", "--name", name, *user,
            "--cap-drop=ALL", "--security-opt=no-new-privileges",
            "-v", f"{work}:{INSIDE}", "-v", f"{home}:/home/user", "-v", f"{lol}:/usr/local/bin/lol:ro",
            "-w", str(INSIDE), "-e", "HOME=/home/user", "-e", "LANG=C.UTF-8",
            *(("-e", "OPENROUTER_API_KEY") if key else ()), image, *entry, *argv]


def engine_env(key: bool = False) -> dict:
    """The container CLI's own environment: what it needs to reach its daemon, plus the key it
    forwards by name, for a try only."""
    keep = ("PATH", "HOME", "XDG_RUNTIME_DIR", "DOCKER_HOST", "DOCKER_CONFIG", "CONTAINER_HOST",
            *(("OPENROUTER_API_KEY",) if key else ()))
    return {k: os.environ[k] for k in keep if k in os.environ}


def preflight(engine: str | None, image: str, lol: str, user: list[str]) -> str | None:
    """Why the runner must not start, or None. The probe runs with a try's own mounts and
    identity, so a HOME or checkout lol can't write is caught before money is spent. It never
    gets the key, and its output is never shown: an image's entrypoint can print anything."""
    if not engine:
        return "no container engine (docker or podman): early.py never runs a try on the host"
    with tempfile.TemporaryDirectory() as tmp:
        work, home = Path(tmp, "work"), Path(tmp, "home")
        work.mkdir()
        home.mkdir()
        tools = "lol -v && git --version && python3 --version"
        probe = f"{tools} && touch /work/.w /home/user/.w"
        cmd = container(engine, image, lol, work, home, f"lol-early-probe-{uuid.uuid4().hex[:8]}",
                        ["-c", probe], user, ("sh",), key=False)
        try:
            # Its output is never read, so it can neither be shown nor fail to decode.
            r = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=engine_env(), timeout=300)
        except subprocess.TimeoutExpired:  # its message carries the command line: never shown
            return f"the check of image {image} did not finish in 300 s"
        if r.returncode != 0:
            return (f"image {image} can't run lol, git and python3 and write its checkout and "
                    f"HOME (exit {r.returncode}); to see why: "
                    + shlex.join([Path(engine).name, "run", "--rm", "-v", f"{lol}:/usr/local/bin/lol:ro",
                                  image, "sh", "-c", tools]))
        if not (work / ".w").exists() or not (home / ".w").exists():
            return "the container's writes don't reach the host's mounts"
    return None


@contextlib.contextmanager
def sealed(path: Path):
    """`path` unreadable for the duration, its mode restored after."""
    mode = path.stat().st_mode & 0o7777
    path.chmod(0)
    try:
        yield
    finally:
        path.chmod(mode)


def one_try(args, task, n: int, root: Path, run_id: str) -> dict:
    with tempfile.TemporaryDirectory(prefix=f"try{n}-", dir=root, ignore_cleanup_errors=True) as tmp:
        return attempt(args, task, n, Path(tmp), run_id)  # each try's files go as it ends


def attempt(args, task, n: int, here: Path, run_id: str) -> dict:
    home = here / "home"
    home.mkdir(parents=True)
    (home / ".gitconfig").write_text("[user]\n\tname = dev\n\temail = dev@example.com\n")
    ws = harness.Workspace(here / "shared", here / "run")
    work = ws.checkout(task, "early")
    name = f"lol-early-{run_id}-{n}"
    cmd = container(args.engine, args.image, args.lol, work, home, name,
                    ["-p", "--json", "-m", args.model, "--max-cost", str(args.try_cost),
                     task.prompt + harness.PROMPT_SUFFIX], args.user)

    late = threading.Event()  # the timeout came first

    def stop():
        harness.ask_to_end(proc.pid)  # the container's client hands the signal on to lol
        try:  # a stuck daemon must not hold the try: the local client dies either way
            subprocess.run([args.engine, "kill", name], capture_output=True, env=engine_env(),
                           timeout=30)
        except subprocess.TimeoutExpired:
            pass  # the container may outlive this; `--rm` removes it once the daemon answers
        finally:
            harness.kill_tree(proc.pid)

    start = tree_state(work)
    started = time.monotonic()
    # Both mirrors hold the gold commit: unreadable while the agent runs, as in harness.py.
    with ws.sealed(), sealed(ws.shared):
        proc = subprocess.Popen(cmd, cwd=work, env=engine_env(key=True), stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                start_new_session=True)
        timer = threading.Timer(args.timeout, lambda: (late.set(), stop()))
        timer.start()
        # What lol still says when it ends is read, or a full pipe would keep it from ending.
        drain = threading.Thread(target=lambda: collections.deque(proc.stdout, maxlen=0), daemon=True)
        try:
            seen = read_until(proc.stdout, args.stop, INSIDE, lambda: tree_state(work) != start)
            timed_out = late.is_set()  # then its last event answers our signal
        finally:
            drain.start()  # before the timer is waited for: it may be the one that ends lol
            timer.cancel()
            timer.join()  # a firing timer must be done with the pid before it is reaped
            stop()
            code = proc.wait()
            drain.join()
            proc.stdout.close()
    if timed_out or seen["stopped"] == "eof":
        # No end of its own and no stop of ours: a crash, a config error or the timeout. Not a sample.
        seen["stopped"], seen["void"] = ("timeout" if timed_out else f"exit {code}"), True
    # The client ends with lol's own exit code, 128 and more for a signal: then a call of lol's may
    # stand in no ledger. One that answered has a ledger.
    killed = not 0 <= code < 128
    cost = None if killed else harness.Spend._ledger_usage(seen["requests"] > 0, home)
    key = os.environ["OPENROUTER_API_KEY"]
    seen = {k: redact(v, key) if k in ("said", "todo", "done_when") else v for k, v in seen.items()}
    return {"run": run_id, "id": f"{run_id}-{n}", "task": task.id, "model": args.model,
            "label": args.label, "stop": args.stop, "try": n, **seen, "cost_usd": cost,
            "s": round(time.monotonic() - started, 1)}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--lol", required=True, help="a lol binary that runs inside --image")
    p.add_argument("--image", required=True, help="container image with git, python3, sqlite3")
    p.add_argument("--label", default="")
    p.add_argument("--task", required=True)
    p.add_argument("--stop", choices=("list", "edit"), required=True)
    p.add_argument("--model", required=True)
    p.add_argument("--tries", type=int, default=10)
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--timeout", type=float, default=420)
    p.add_argument("--try-cost", type=float, default=0.10)
    p.add_argument("--max-cost", type=float, help="required without --budget")
    harness.budget.add_option(p)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    if args.budget is None and args.max_cost is None:
        sys.exit("early: --max-cost or --budget is required: a paid run is capped before it starts")
    try:
        harness.budget.key()
        with harness.budget.capped(args.budget, args.max_cost, args.out) as args.max_cost:
            return budgeted(args)
    except harness.budget.BudgetError as e:
        sys.exit(f"early: {e}")


def budgeted(args) -> int:
    """main past its arguments, with the ledger held when the run spends from a pool."""
    args.lol = str(Path(args.lol).resolve())
    args.engine = shutil.which("docker") or shutil.which("podman")
    args.user = identity(args.engine) if args.engine else []
    refused = preflight(args.engine, args.image, args.lol, args.user)
    if refused:
        # Whatever a refusal names (an image, a path) is printed with the key taken out.
        print(f"early: refused: {redact(refused, os.environ['OPENROUTER_API_KEY'])}", file=sys.stderr)
        return 75
    task = harness.load_tasks(harness.TASKS_DIR, [args.task])[0]
    run_id = uuid.uuid4().hex[:8]
    # What the tries whose cost is known have cost, and how many others there are, running or ended.
    tally = {"spent": 0.0, "unsettled": 0}

    def cost() -> tuple[float | None, str]:
        note = f"early {args.task} {args.label}".strip()
        if tally["unsettled"]:
            return None, (f"{note}; at least ${tally['spent']:.4f}: the cost of {tally['unsettled']} "
                          "tries is not known")
        return tally["spent"], f"{note}; about: lol estimates the call a try is ended in"

    with (harness.budget.result(args.out, new=False),  # each row says its run and its label
          harness.budget.spending(args.budget, args.out, cost)):
        return run_tries(args, task, run_id, tally)


def run_tries(args, task, run_id: str, tally: dict) -> int:
    def kept(n: int) -> dict:  # by the try itself: a run that is stopped still pays for it
        row = one_try(args, task, n, Path(tmp), run_id)
        harness.budget.append(args.out, row)
        return row

    good, n, running = 0, 0, {}
    with (tempfile.TemporaryDirectory(prefix="lol-early-", ignore_cleanup_errors=True) as tmp,
          concurrent.futures.ThreadPoolExecutor(args.jobs) as pool):
        while True:
            # Every running try may still spend its whole cap, one of unknown cost may have.
            while (good + len(running) < args.tries and len(running) < args.jobs
                   and n < args.tries * 3
                   and tally["spent"] + (tally["unsettled"] + 1) * args.try_cost <= args.max_cost):
                n += 1
                tally["unsettled"] += 1
                running[pool.submit(kept, n)] = n
            if not running:
                break
            ready, _ = concurrent.futures.wait(running, return_when="FIRST_COMPLETED")
            for f in ready:
                del running[f]
                row = f.result()
                if row["cost_usd"] is not None:
                    tally["spent"] += row["cost_usd"]
                    tally["unsettled"] -= 1
                good += not row["void"]
    print(f"{args.label} {args.task} {args.model}: {good}/{args.tries} tries, "
          f"{n - good} void, ${tally['spent']:.3f}")
    if args.budget is not None and tally["unsettled"]:
        return 1  # the pool refuses every other run until that cost is written in
    return 0 if good == args.tries else 3


if __name__ == "__main__":
    sys.exit(main())
