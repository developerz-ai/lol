#!/usr/bin/env python3
"""lol eval harness: real tasks on public repos, lol vs Claude Code + /goal.

Usage (through evals/run.sh):
  evals/run.sh validate
  evals/run.sh run <lol|claude> [--tasks a,b] [--k N] [--model REF] [--max-cost USD]
                                [--nudges N] [--timeout MIN] [--out FILE]
  evals/run.sh run --dry-run [--tasks a,b]
  evals/run.sh report <results.jsonl>... [--out FILE]

A task (evals/tasks/<id>/task.json) names a public repo by URL and two commits: `base`, the
state the agent starts from, and `gold`, the upstream commit that did the work. The runner
clones at run time into tmp/lol/evals/ (no third-party source is committed), gives the agent a
checkout of `base` with no remote and no history past it, then grades a copy of the result:
the `hidden` files are taken from `gold` (tests the agent never saw) and `check` must exit 0.
`check` runs in that graded copy with EVAL_TASK_DIR (the task dir, for a check.sh) and
EVAL_BASE (the base sha: `git diff --name-only $EVAL_BASE` lists what the agent changed, even
after it committed).

Human messages: when the agent stops and the checker fails, the runner sends one neutral nudge
("not done, continue") and counts it, up to --nudges. Same rule for every agent.

--dry-run runs no model. Per task it applies two built-in agents: `gold` (the upstream diff)
must pass and `null` (no change) must fail. That proves the clone, the hidden-file overlay and
the checker discriminate before anyone spends a token.

Spend: --max-cost is a hard cap across the whole run. Each lol attempt gets the remaining
budget as its own --max-cost; the runner stops before an attempt when the cap is spent, and
aborts when an agent cannot report its cost while a cap is set (a cap it cannot see is no cap).
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime as dt
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TASKS_DIR = Path(__file__).resolve().parent / "tasks"
KINDS = ("bugfix", "feature", "refactor", "test", "docs")
TASK_FIELDS = {
    "id": str,
    "kind": str,
    "repo": str,
    "base": str,
    "gold": str,
    "hidden": list,
    "setup": str,
    "check": str,
}
SHA = re.compile(r"^[0-9a-f]{40}$")
NUDGE = "Not done yet: the task is not complete. Continue until it is fully done and verified."
PROMPT_SUFFIX = (
    "\n\nWork in this checkout only. It has no remote: do not push or open a pull request; "
    "commit your work locally when done."
)


class EvalError(Exception):
    """A broken task, tool or run: the run stops and says why."""


class SpendCapError(EvalError):
    """The spend cap is reached or cannot be enforced: never caught per task."""


# ---------- tasks ----------


@dataclasses.dataclass(frozen=True)
class Task:
    id: str
    kind: str
    repo: str
    base: str
    gold: str
    hidden: tuple[str, ...]
    setup: str
    check: str
    prompt: str
    dir: Path


def load_task(path: Path) -> Task:
    try:
        raw = json.loads((path / "task.json").read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise EvalError(f"{path.name}: task.json: {e}") from e
    for field, kind in TASK_FIELDS.items():
        if not isinstance(raw.get(field), kind):
            raise EvalError(f"{path.name}: task.json needs {field} ({kind.__name__})")
    unknown = set(raw) - set(TASK_FIELDS) - {"notes"}
    if unknown:
        raise EvalError(f"{path.name}: unknown fields {sorted(unknown)}")
    if raw["id"] != path.name:
        raise EvalError(f"{path.name}: id {raw['id']!r} differs from its directory")
    if raw["kind"] not in KINDS:
        raise EvalError(f"{path.name}: kind must be one of {KINDS}")
    for sha in ("base", "gold"):
        if not SHA.match(raw[sha]):
            raise EvalError(f"{path.name}: {sha} must be a full 40-char commit sha")
    if not raw["hidden"] and raw["kind"] != "docs" and raw["kind"] != "test":
        raise EvalError(f"{path.name}: a {raw['kind']} task needs hidden tests")
    prompt_file = path / "prompt.md"
    if not prompt_file.is_file() or not prompt_file.read_text().strip():
        raise EvalError(f"{path.name}: prompt.md is missing or empty")
    return Task(
        id=raw["id"],
        kind=raw["kind"],
        repo=raw["repo"],
        base=raw["base"],
        gold=raw["gold"],
        hidden=tuple(raw["hidden"]),
        setup=raw["setup"],
        check=raw["check"],
        prompt=prompt_file.read_text().strip(),
        dir=path,
    )


def load_tasks(tasks_dir: Path, only: list[str] | None = None) -> list[Task]:
    if not tasks_dir.is_dir():
        raise EvalError(f"no task directory {tasks_dir}")
    tasks = [load_task(p) for p in sorted(tasks_dir.iterdir()) if p.is_dir()]
    if only:
        missing = set(only) - {t.id for t in tasks}
        if missing:
            raise EvalError(f"unknown tasks: {sorted(missing)}")
        tasks = [t for t in tasks if t.id in only]
    if not tasks:
        raise EvalError("no tasks selected: an empty suite is never green")
    return tasks


# ---------- processes ----------


def sh(cmd, cwd: Path, env=None, timeout: float | None = None, check=True) -> subprocess.CompletedProcess:
    """Runs a command (list, or str through bash) in its own process group; kills the group on
    timeout so no grandchild outlives the run."""
    shell = isinstance(cmd, str)
    proc = subprocess.Popen(
        ["bash", "-c", cmd] if shell else cmd,
        cwd=cwd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        out, err = proc.communicate()
        raise EvalError(f"timed out after {timeout:.0f} s: {cmd}\n{err[-2000:]}") from None
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)  # leftovers the command backgrounded
        except ProcessLookupError:
            pass
    result = subprocess.CompletedProcess(proc.args, proc.returncode, out, err)
    if check and result.returncode != 0:
        shown = cmd if shell else " ".join(cmd)
        raise EvalError(f"`{shown}` exited {result.returncode}\n{(err or out)[-2000:]}")
    return result


def git(*args: str, cwd: Path, check=True) -> str:
    return sh(["git", *args], cwd=cwd, check=check).stdout.strip()


# ---------- checkouts ----------


class Workspace:
    """tmp/lol/evals/: a bare cache per repo, and one fresh checkout per attempt."""

    def __init__(self, root: Path):
        self.root = root
        self.cache = root / "cache"
        self.work = root / "work"

    def mirror(self, task: Task) -> Path:
        name = re.sub(r"[^A-Za-z0-9._-]", "_", task.repo.removesuffix(".git").split("://")[-1])
        bare = self.cache / f"{name}.git"
        if not bare.exists():
            self.cache.mkdir(parents=True, exist_ok=True)
            sh(["git", "clone", "--bare", "--quiet", task.repo, str(bare)], cwd=self.cache)
        for sha in (task.base, task.gold):
            if not git("cat-file", "-t", sha, cwd=bare, check=False) == "commit":
                git("fetch", "--quiet", "origin", sha, cwd=bare)
        return bare

    def checkout(self, task: Task, label: str) -> Path:
        """A repo at `base` whose object store holds nothing newer: the gold commit is unreachable."""
        bare = self.mirror(task)
        dest = self.work / label / task.id
        if dest.exists():
            shutil.rmtree(dest)
        dest.mkdir(parents=True)
        git("init", "--quiet", "-b", "eval", cwd=dest)
        git("fetch", "--quiet", "--no-tags", str(bare), task.base, cwd=dest)
        git("reset", "--quiet", "--hard", "FETCH_HEAD", cwd=dest)
        git("reflog", "expire", "--expire=now", "--all", cwd=dest)
        return dest

    def gold_diff(self, task: Task) -> str:
        # Not git(): it strips, and a diff whose last line is a blank context line would corrupt.
        return sh(["git", "diff", "--binary", task.base, task.gold], cwd=self.mirror(task)).stdout

    def hidden_files(self, task: Task) -> dict[str, bytes]:
        bare = self.mirror(task)
        files = {}
        for path in task.hidden:
            r = subprocess.run(
                ["git", "show", f"{task.gold}:{path}"], cwd=bare, capture_output=True, check=False
            )
            if r.returncode != 0:
                raise EvalError(f"{task.id}: hidden file {path} is not in gold {task.gold[:12]}")
            files[path] = r.stdout
        return files


def task_env(work: Path, extra: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ)
    env["EVAL_WORK"] = str(work)
    env.update(extra or {})
    return env


def grade(ws: Workspace, task: Task, work: Path, timeout_s: float) -> tuple[bool, str]:
    """Copies the agent's tree, overlays the hidden files from gold, runs the checker."""
    graded = work.parent / f"{task.id}.graded"
    if graded.exists():
        shutil.rmtree(graded)
    shutil.copytree(work, graded, symlinks=True)
    for path, data in ws.hidden_files(task).items():
        target = graded / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    env = task_env(graded, {"EVAL_TASK_DIR": str(task.dir), "EVAL_BASE": task.base})
    try:
        r = sh(task.check, cwd=graded, env=env, timeout=timeout_s, check=False)
    finally:
        shutil.rmtree(graded, ignore_errors=True)
    return r.returncode == 0, (r.stdout + r.stderr)[-3000:]


# ---------- agents ----------


@dataclasses.dataclass
class Usage:
    tokens_in: int = 0
    tokens_out: int = 0
    cache_read: int = 0
    cost_usd: float | None = 0.0

    def add(self, other: "Usage") -> None:
        self.tokens_in += other.tokens_in
        self.tokens_out += other.tokens_out
        self.cache_read += other.cache_read
        if self.cost_usd is None or other.cost_usd is None:
            self.cost_usd = None
        else:
            self.cost_usd += other.cost_usd


def parse_lol_events(stdout: str) -> tuple[Usage, int | None]:
    """Sums `usage` events (contracts § 6) and reads the `done` exit code."""
    usage, exit_code = Usage(), None
    for line in stdout.splitlines():
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except json.JSONDecodeError:
            continue
        if ev.get("t") == "usage":
            cost = ev.get("cost_usd")
            usage.add(
                Usage(
                    int(ev.get("in") or 0),
                    int(ev.get("out") or 0),
                    int(ev.get("cache_read") or 0),
                    None if cost is None else float(cost),
                )
            )
        elif ev.get("t") == "done":
            exit_code = ev.get("exit")
    return usage, exit_code


def parse_claude_result(stdout: str) -> tuple[Usage, str | None]:
    """Claude Code `--output-format json`: one result object with usage and total cost."""
    try:
        res = json.loads(stdout.strip().splitlines()[-1])
    except (IndexError, json.JSONDecodeError) as e:
        raise EvalError(f"claude printed no JSON result: {stdout[-500:]!r}") from e
    u = res.get("usage") or {}
    cost = res.get("total_cost_usd")
    usage = Usage(
        int(u.get("input_tokens") or 0) + int(u.get("cache_creation_input_tokens") or 0),
        int(u.get("output_tokens") or 0),
        int(u.get("cache_read_input_tokens") or 0),
        None if cost is None else float(cost),
    )
    return usage, res.get("session_id")


class Agent:
    name = ""
    model: str | None = None

    def attempt(self, task: Task, work: Path, message: str, first: bool, budget: float | None,
                timeout_s: float) -> Usage:
        raise NotImplementedError


class LolAgent(Agent):
    name = "lol"

    def __init__(self, binary: str, model: str | None):
        self.binary, self.model = binary, model

    def attempt(self, task, work, message, first, budget, timeout_s):
        cmd = [self.binary] + ([] if first else ["-c"]) + ["-p", "--json"]
        if self.model:
            cmd += ["-m", self.model]
        if budget is not None:
            cmd += ["--max-cost", f"{budget:.4f}"]
        r = sh(cmd + [message], cwd=work, env=task_env(work), timeout=timeout_s, check=False)
        usage, exit_code = parse_lol_events(r.stdout)
        if exit_code is None and r.returncode not in (0, 1, 3):
            raise EvalError(f"lol exited {r.returncode} with no done event\n{r.stderr[-2000:]}")
        return usage


class ClaudeAgent(Agent):
    name = "claude"

    def __init__(self, binary: str, model: str | None):
        self.binary, self.model, self.session = binary, model, None

    def attempt(self, task, work, message, first, budget, timeout_s):
        cmd = [self.binary, "-p", "--output-format", "json", "--dangerously-skip-permissions"]
        if self.model:
            cmd += ["--model", self.model]
        if budget is not None:
            cmd += ["--max-budget-usd", f"{budget:.4f}"]
        if first:
            self.session = None
            message = f"/goal {message}"
        else:
            cmd += ["--resume", self.session]
        r = sh(cmd + [message], cwd=work, env=task_env(work), timeout=timeout_s, check=False)
        usage, self.session = parse_claude_result(r.stdout)
        if self.session is None:
            raise EvalError(f"claude exited {r.returncode} with no session id\n{r.stderr[-2000:]}")
        return usage


class GoldAgent(Agent):
    """Applies the upstream change: the checker must pass."""

    name = "gold"

    def __init__(self, ws: Workspace):
        self.ws = ws

    def attempt(self, task, work, message, first, budget, timeout_s):
        diff = self.ws.gold_diff(task)
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", "-"], cwd=work, input=diff.encode(),
                           capture_output=True, check=False)
        if r.returncode != 0:
            raise EvalError(f"{task.id}: gold diff does not apply: {r.stderr.decode()[-1000:]}")
        return Usage()


class NullAgent(Agent):
    """Changes nothing: the checker must fail."""

    name = "null"

    def attempt(self, task, work, message, first, budget, timeout_s):
        return Usage()


# ---------- spend ----------


class Spend:
    """The run's money. Counts what agents report; with an OpenRouter key also reads the key's
    usage before and after, and trusts the larger number."""

    def __init__(self, cap: float | None):
        self.cap = cap
        self.reported = 0.0
        self._key_start = self._key_usage()

    @staticmethod
    def _key_usage() -> float | None:
        key = os.environ.get("OPENROUTER_API_KEY")
        if not key:
            return None
        req = urllib.request.Request(
            "https://openrouter.ai/api/v1/key", headers={"Authorization": f"Bearer {key}"}
        )
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                return float(json.load(resp)["data"]["usage"])
        except (OSError, ValueError, KeyError) as e:
            print(f"evals: could not read OpenRouter key usage ({e}); counting reported cost only",
                  file=sys.stderr)
            return None

    def spent(self) -> float:
        if self._key_start is None:
            return self.reported
        now = self._key_usage()
        return self.reported if now is None else max(self.reported, now - self._key_start)

    def record(self, usage: Usage, agent: str) -> None:
        if usage.cost_usd is None:
            if self.cap is not None and self._key_start is None:
                raise SpendCapError(f"{agent} reported no cost and no key usage is readable: "
                                "the --max-cost cap cannot be enforced, run stopped")
            return
        self.reported += usage.cost_usd

    def remaining(self) -> float | None:
        if self.cap is None:
            return None
        left = self.cap - self.spent()
        if left <= 0:
            raise SpendCapError(f"spend cap ${self.cap:.2f} reached (spent ${self.spent():.4f}): run stopped")
        return left


# ---------- runs ----------


def run_task(ws: Workspace, task: Task, agent: Agent, run_no: int, nudges: int, spend: Spend,
             timeout_s: float, label: str) -> dict:
    """One task, one agent, up to `nudges` follow-ups. A failing setup, a crashed or stalled
    agent is this task's failure (recorded in `error`); only the spend cap stops the run."""
    work = ws.checkout(task, label)
    total = Usage()
    started = time.monotonic()
    passed, log, human, error = False, "", 0, ""
    try:
        if task.setup:
            sh(task.setup, cwd=work, env=task_env(work, {"EVAL_TASK_DIR": str(task.dir)}),
               timeout=timeout_s)
        for attempt in range(nudges + 1):
            message = task.prompt + PROMPT_SUFFIX if attempt == 0 else NUDGE
            usage = agent.attempt(task, work, message, attempt == 0, spend.remaining(), timeout_s)
            spend.record(usage, agent.name)
            total.add(usage)
            passed, log = grade(ws, task, work, timeout_s)
            if passed:
                break
            if attempt < nudges:
                human += 1
    except SpendCapError:
        raise
    except EvalError as e:
        passed, error = False, str(e)[-800:]
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return {
        "task": task.id,
        "kind": task.kind,
        "agent": agent.name,
        "model": agent.model,
        "run": run_no,
        "pass": passed,
        "human_messages": human,
        "tokens_in": total.tokens_in,
        "tokens_out": total.tokens_out,
        "cache_read": total.cache_read,
        "cost_usd": total.cost_usd,
        "wall_s": round(time.monotonic() - started, 1),
        "check_tail": log[-800:],
        "error": error,
    }


def dry_run(ws: Workspace, tasks: list[Task], timeout_s: float) -> int:
    """gold must pass and null must fail on every task. No model is called."""
    bad = 0
    spend = Spend(None)
    for task in tasks:
        verdicts = {}
        for agent in (GoldAgent(ws), NullAgent()):
            row = run_task(ws, task, agent, 1, 0, spend, timeout_s, f"dry-{agent.name}")
            verdicts[agent.name] = row
        ok = verdicts["gold"]["pass"] and not verdicts["null"]["pass"]
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {task.id:<32} gold={'pass' if verdicts['gold']['pass'] else 'fail'}"
              f" null={'pass' if verdicts['null']['pass'] else 'fail'}")
        if not ok:
            for name, row in verdicts.items():
                detail = row["error"] or row["check_tail"]
                if detail and (name == "gold") != row["pass"]:
                    print(f"     {name}: {detail}")
    print(f"dry-run: {len(tasks) - bad}/{len(tasks)} tasks discriminate")
    return 1 if bad else 0


def make_agent(name: str, model: str | None) -> Agent:
    if name == "lol":
        return LolAgent(os.environ.get("LOL_BIN", "lol"), model)
    if name == "claude":
        return ClaudeAgent(os.environ.get("CLAUDE_BIN", "claude"), model)
    raise EvalError(f"unknown agent {name!r}: lol or claude")


# ---------- report ----------


def pass_at_k(rows: list[dict]) -> tuple[int, int]:
    return sum(r["pass"] for r in rows), len(rows)


def fmt_tokens(n: int) -> str:
    for unit, size in (("B", 1e9), ("M", 1e6), ("k", 1e3)):
        if n >= size:
            return f"{n / size:.1f}{unit}"
    return str(n)


def fmt_cost(c: float | None) -> str:
    return "?" if c is None else f"${c:.2f}"


def report(rows: list[dict]) -> str:
    if not rows:
        raise EvalError("no results: an empty table is never green")
    agents = sorted({r["agent"] for r in rows})
    tasks = sorted({(r["task"], r["kind"]) for r in rows})
    models = {a: sorted({str(r["model"]) for r in rows if r["agent"] == a}) for a in agents}
    lines = [f"# Evals: {' vs '.join(agents)}", ""]
    lines += [f"- {a}: model {', '.join(models[a])}" for a in agents]
    lines += [
        "- pass = checker exit 0 on hidden upstream tests; msgs = nudges the agent needed",
        "",
        "| task | kind | " + " | ".join(f"{a} pass | {a} msgs | {a} tokens | {a} cost | {a} wall"
                                         for a in agents) + " |",
        "|---|---|" + "---|---|---|---|---|" * len(agents),
    ]
    for task, kind in tasks:
        cells = []
        for a in agents:
            rs = [r for r in rows if r["agent"] == a and r["task"] == task]
            if not rs:
                cells.append("- | - | - | - | -")
                continue
            p, n = pass_at_k(rs)
            costs = [r["cost_usd"] for r in rs]
            cost = None if None in costs else sum(costs)
            cells.append(
                f"{p}/{n} | {sum(r['human_messages'] for r in rs)} | "
                f"{fmt_tokens(sum(r['tokens_in'] + r['tokens_out'] for r in rs))} | {fmt_cost(cost)} | "
                f"{sum(r['wall_s'] for r in rs) / 60:.1f} min"
            )
        lines.append(f"| {task} | {kind} | " + " | ".join(cells) + " |")
    lines += ["", "| agent | tasks passed | runs passed | human msgs | tokens | cost | cost/success |",
              "|---|---|---|---|---|---|---|"]
    for a in agents:
        rs = [r for r in rows if r["agent"] == a]
        by_task = {}
        for r in rs:
            by_task.setdefault(r["task"], []).append(r["pass"])
        costs = [r["cost_usd"] for r in rs]
        cost = None if None in costs else sum(costs)
        wins = sum(r["pass"] for r in rs)
        per_success = "n/a (0 passed)" if wins == 0 or cost is None else f"${cost / wins:.3f}"
        lines.append(
            f"| {a} | {sum(any(v) for v in by_task.values())}/{len(by_task)} | {wins}/{len(rs)} | "
            f"{sum(r['human_messages'] for r in rs)} | "
            f"{fmt_tokens(sum(r['tokens_in'] + r['tokens_out'] for r in rs))} | {fmt_cost(cost)} | "
            f"{per_success} |"
        )
    return "\n".join(lines) + "\n"


def read_rows(paths: list[str]) -> list[dict]:
    rows = []
    for p in paths:
        for i, line in enumerate(Path(p).read_text().splitlines(), 1):
            if line.strip():
                try:
                    rows.append(json.loads(line))
                except json.JSONDecodeError as e:
                    raise EvalError(f"{p}:{i}: {e}") from e
    return rows


# ---------- CLI ----------


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog="evals/run.sh")
    sub = ap.add_subparsers(dest="cmd", required=True)
    v = sub.add_parser("validate", help="check every task file; no network")
    v.add_argument("--tasks-dir", default=str(TASKS_DIR))
    r = sub.add_parser("run", help="run an agent (or --dry-run) over the tasks")
    r.add_argument("agent", nargs="?", choices=("lol", "claude"))
    r.add_argument("--dry-run", action="store_true")
    r.add_argument("--tasks", default="")
    r.add_argument("--tasks-dir", default=str(TASKS_DIR))
    r.add_argument("--k", type=int, default=1)
    r.add_argument("--model")
    r.add_argument("--max-cost", type=float)
    r.add_argument("--nudges", type=int, default=3)
    r.add_argument("--timeout", type=float, default=45, help="minutes per attempt")
    r.add_argument("--workdir", default=str(ROOT / "tmp/lol/evals"))
    r.add_argument("--out")
    p = sub.add_parser("report", help="render result JSONL files as the markdown table")
    p.add_argument("results", nargs="+")
    p.add_argument("--out")
    args = ap.parse_args(argv)

    try:
        if args.cmd == "validate":
            tasks = load_tasks(Path(args.tasks_dir))
            kinds = {t.kind for t in tasks}
            print(f"validate: {len(tasks)} tasks, kinds: {', '.join(sorted(kinds))}")
            return 0
        if args.cmd == "report":
            text = report(read_rows(args.results))
            if args.out:
                Path(args.out).write_text(text)
            sys.stdout.write(text)
            return 0
        tasks = load_tasks(Path(args.tasks_dir), [t for t in args.tasks.split(",") if t])
        ws = Workspace(Path(args.workdir))
        timeout_s = args.timeout * 60
        if args.dry_run:
            if args.agent:
                raise EvalError("--dry-run runs the built-in gold and null agents; drop the agent")
            return dry_run(ws, tasks, timeout_s)
        if not args.agent:
            raise EvalError("run needs an agent: lol or claude (or --dry-run)")
        if args.k < 1 or args.nudges < 0:
            raise EvalError("--k must be >= 1 and --nudges >= 0")
        agent = make_agent(args.agent, args.model)
        spend = Spend(args.max_cost)
        stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H%M%SZ")
        out = Path(args.out or ws.root / f"results-{args.agent}-{stamp}.jsonl")
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("a") as f:
            for task in tasks:
                for k in range(1, args.k + 1):
                    row = run_task(ws, task, agent, k, args.nudges, spend, timeout_s,
                                   f"{args.agent}-{stamp}")
                    f.write(json.dumps(row) + "\n")
                    f.flush()
                    print(f"{task.id:<32} run {k}: {'pass' if row['pass'] else 'FAIL'} "
                          f"msgs={row['human_messages']} cost={fmt_cost(row['cost_usd'])} "
                          f"spent=${spend.spent():.4f}", flush=True)
        print(f"results: {out}")
        return 0
    except EvalError as e:
        print(f"evals: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
