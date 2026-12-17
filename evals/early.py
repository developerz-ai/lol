#!/usr/bin/env python3
"""Early measurements: what an agent has understood before it changes anything, many tries cheap.

  OPENROUTER_API_KEY=… python3 -I evals/early.py --lol BIN --task 32-ledger-cents --stop list \\
      --model env.openrouter/… --tries 10 --max-cost 0.50 --out tries.jsonl

A whole run costs a lot and gives one data point; what it will miss is usually decided by its
done-when list. Each try starts lol on a task's base in a HOME of its own and is killed
  --stop list   at its first `done_when` call, or
  --stop edit   before its first file change,
whichever comes first. A line per try: what it said, its lists, why it stopped, its cost from that
try's own lol.db (a shared key's usage would count other people's work). Whether a try passes is
graded on those lines with evals/early.md, blind to the version.

A try that ends in a provider error is void: kept in the file, not counted, repeated. Nothing
starts once the cost so far plus one --try-cost passes --max-cost.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import importlib.util
import json
import os
import re
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

spec = importlib.util.spec_from_file_location("harness", Path(__file__).with_name("harness.py"))
harness = importlib.util.module_from_spec(spec)
sys.modules["harness"] = harness
spec.loader.exec_module(harness)

PROVIDER_ERROR = re.compile(r"^provider error")


def read_until(lines, stop: str, work: Path) -> dict:
    """Follows the event stream up to the point that decides the measurement."""
    seen = {"said": "", "todo": [], "done_when": [], "calls": [], "stopped": "eof", "void": False}
    for raw in lines:
        try:
            ev = json.loads(raw.decode(errors="replace"))
        except ValueError:
            continue
        if ev.get("agent", "main") != "main":
            continue
        if ev.get("t") == "text":
            seen["said"] += ev["delta"]
        elif ev.get("t") == "done":
            seen["stopped"] = "done"
            seen["void"] = bool(PROVIDER_ERROR.match(ev.get("report", "")))
            return seen
        elif ev.get("t") == "tool":
            name, args = ev["name"], ev.get("args") or {}
            if name in ("edit", "write"):
                if (work / str(args.get("path", ""))).resolve().is_relative_to(work.resolve()):
                    seen["stopped"] = "edit"
                    return seen
            seen["said"] += "\n"
            seen["calls"].append(name)
            if name == "todo":
                seen["todo"] = [i.get("text", "") for i in args.get("items", [])
                                if isinstance(i, dict)]
            if name == "done_when":
                seen["done_when"] = args.get("items", [])
                if stop == "list":
                    seen["stopped"] = "list"
                    return seen
    return seen


def ledger(home: Path) -> float:
    db = home / ".lol" / "lol.db"
    if not db.exists():
        return 0.0
    with sqlite3.connect(db, timeout=30) as conn:
        return conn.execute("SELECT coalesce(sum(cost_usd), 0) FROM usage").fetchone()[0]


def one_try(args, task, n: int, root: Path) -> dict:
    here = root / f"try{n}"
    home = here / "home"
    home.mkdir(parents=True)
    (home / ".gitconfig").write_text("[user]\n\tname = dev\n\temail = dev@example.com\n")
    work = harness.Workspace(here / "shared", here / "run").checkout(task, "early")
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "LANG": "C.UTF-8",
           "OPENROUTER_API_KEY": os.environ["OPENROUTER_API_KEY"]}
    cmd = [args.lol, "-p", "--json", "-m", args.model, "--max-cost", str(args.try_cost),
           task.prompt + harness.PROMPT_SUFFIX]
    started = time.monotonic()
    proc = subprocess.Popen(cmd, cwd=work, env=env, stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            start_new_session=True)
    timer = threading.Timer(args.timeout, harness.kill_tree, [proc.pid])
    timer.start()
    try:
        seen = read_until(proc.stdout, args.stop, work)
    finally:
        timer.cancel()
        harness.kill_tree(proc.pid)
        proc.wait()
        proc.stdout.close()
    if seen["stopped"] == "eof" and time.monotonic() - started >= args.timeout:
        seen["stopped"] = "timeout"
    return {"task": task.id, "model": args.model, "label": args.label, "stop": args.stop, "try": n,
            **seen, "cost_usd": round(ledger(home), 5), "s": round(time.monotonic() - started, 1)}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--lol", required=True)
    p.add_argument("--label", default="")
    p.add_argument("--task", required=True)
    p.add_argument("--stop", choices=("list", "edit"), required=True)
    p.add_argument("--model", required=True)
    p.add_argument("--tries", type=int, default=10)
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--timeout", type=float, default=420)
    p.add_argument("--try-cost", type=float, default=0.10)
    p.add_argument("--max-cost", type=float, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    if not os.environ.get("OPENROUTER_API_KEY"):
        sys.exit("early: OPENROUTER_API_KEY is not set")
    args.lol = str(Path(args.lol).resolve())
    task = harness.load_tasks(harness.TASKS_DIR, [args.task])[0]
    spent, good, n, running = 0.0, 0, 0, {}
    with (tempfile.TemporaryDirectory(prefix="lol-early-", ignore_cleanup_errors=True) as tmp,
          args.out.open("a") as out,
          concurrent.futures.ThreadPoolExecutor(args.jobs) as pool):
        while True:
            # Every running try may still spend its whole cap.
            while (good + len(running) < args.tries and len(running) < args.jobs
                   and n < args.tries * 3
                   and spent + (len(running) + 1) * args.try_cost <= args.max_cost):
                n += 1
                running[pool.submit(one_try, args, task, n, Path(tmp))] = n
            if not running:
                break
            ready, _ = concurrent.futures.wait(running, return_when="FIRST_COMPLETED")
            for f in ready:
                del running[f]
                row = f.result()
                spent += row["cost_usd"]
                good += not row["void"]
                out.write(json.dumps(row, ensure_ascii=False) + "\n")
                out.flush()
    print(f"{args.label} {args.task} {args.model}: {good}/{args.tries} tries, "
          f"{n - good} void, ${spent:.3f}")
    return 0 if good == args.tries else 3


if __name__ == "__main__":
    sys.exit(main())
