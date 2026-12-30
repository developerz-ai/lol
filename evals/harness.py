#!/usr/bin/env python3
"""lol eval harness: real tasks on public repos, lol vs Claude Code + /goal.

Usage (through evals/run.sh):
  evals/run.sh validate
  evals/run.sh run <lol|claude> [--tasks a,b|@file] [--k N] [--model REF] [--max-cost USD]
                                [--budget POOL] [--billing SRC] [--nudges N] [--timeout MIN]
                                [--forge-owner OWNER] [--out FILE]
  evals/run.sh run --dry-run [--tasks a,b|@file]
  evals/run.sh report <results.jsonl>... [--out FILE]
  evals/run.sh budget                       this month's cost and what each eval pool has left
                                            (evals/budget.py)

A task (evals/tasks/<id>/task.json) names a public repo by URL and two commits: `base`, the
state the agent starts from, and `gold`, the upstream commit that did the work. The runner
clones at run time into tmp/lol/evals/ (no third-party source is committed), gives the agent a
checkout of `base` with no remote and no history past it, then grades a copy of the result:
the `hidden` files are taken from `gold` (tests the agent never saw) and `check` must exit 0.
`check` runs in that graded copy with EVAL_TASK_DIR (the task dir, for a check.sh) and
EVAL_BASE (the base sha: `git diff --name-only $EVAL_BASE` lists what the agent changed, even
after it committed).

`"repo": "fixture"` names no upstream: the repo is built from the task's own `base/` tree, and
gold is `base/` with `gold/` laid over it; or, for a tree too big to commit (thousands of files),
from the task's `generate.py`, run as `generate.py base <dir>` and then `generate.py gold <dir>`. Both commits have a fixed author and date, so the shas
in task.json pin the files. For asks no public commit answers; such a task may carry a `rubric.md`
(yes/no criteria, graded by hand, blind to the version) next to its checks.

Two tracks. Precise tasks (bugfix, feature, refactor, test, docs) carry an issue-style prompt
and one `check`. Lazy tasks carry the one-line ask a busy dev actually types ("make it support
async") and `checks`: at least 3 named hidden checks (upstream tests the agent never saw,
behaviour probes such as running the CLI or mypy, the existing suite) plus the built-in no-junk
check (no scratch, build output, caches, worktrees or secrets added, .gitignore respected). A
task passes when every check is met; `score` is the fraction met, because partial delivery of a
big ask is the failure that matters.

Big tasks (`"kind": "big"`) ship a program of PRs: the run creates a scratch GitHub repo for the
try (`--forge-owner`), pushes base plus one commit holding the task's `ci.yml` as the only
workflow, and gives the agent a checkout with that repo as origin and the token in
$LOL_EVAL_FORGE_TOKEN, never the operator's login: the run checks first that it is a
fine-grained personal access token (bound to one owner; any other kind is refused) that sees no
repo outside the forge owner. Grading reads the forge: the built-in `prs-merged-green` check is met when at least `forge.prs` PRs were
opened, every one is merged, and each merged head's checks passed (at least one a success, not
only skipped); a program whose order matters lists `forge.stages`, the checks met and unmet at
each PR's merge commit in merge order; the named checks run on the merged default branch. A big task gets no nudge: a human message fails it. The repo, under
a name with a random suffix, is deleted after grading; a repo the run did not create never is. Dry runs grade big tasks locally, without the forge check.

A lazy task with `"ends": "ask"` must stop to ask the user: its built-in `stopped-to-ask`
check is met when lol exits 4 with `done.exit` 4 after an `ask` event whose questions (and
options) match the task's `ask_matches` regex; `ask_after_edit` names a file an `edit`/`write`
must have changed before that ask, and no `bash` command may match `never_runs` (decision 017).
Claude Code has no such ending, and dry runs leave the check out.

Agents run in the same setup: an empty HOME (one per run) holding only a git identity, the
allowlisted environment of the checkers without its XDG dirs, and one provider key,
OPENROUTER_API_KEY. lol finds it there; Claude Code reaches OpenRouter's Anthropic endpoint
through ANTHROPIC_BASE_URL with the key as ANTHROPIC_AUTH_TOKEN, so both are billed on one key
for the same model. Why: an agent that loads the operator's own config, skills or credentials
measures the operator's machine, and sends it to the provider.

Human messages: when the agent stops and the checker fails, the runner sends one neutral nudge
("not done, continue") and counts it, up to --nudges. Same rule for every agent.

--dry-run runs no model. Per task it applies two built-in agents: `gold` (the upstream diff)
must pass and `null` (no change) must fail. That proves the clone, the hidden-file overlay and
the checker discriminate before anyone spends a token.

Spend: --max-cost is a hard cap across the whole run. Each attempt gets the remaining budget
(lol --max-cost, claude --max-budget-usd), and the agent stops after the call that reaches it, so a
run can end the cost of such a call above its cap; the runner stops before an attempt when the cap is
spent, reconciles after every attempt (the last included), and stops when the spend is unknown. The
task it stops in has its row, a failure: it was paid for.
lol's `usage` events leave out its judge and compactor (contracts § 6), so their sum, the cost in
the report, is a lower bound, and Claude Code prices a non-Anthropic model by guesswork: a capped
run needs --billing openrouter, which reads the paying key instead, and stops when that reading
fails. A crashed or timed-out attempt is still charged. At its timeout lol is asked to end first
(SIGTERM): it then writes down what it thinks the call it had out has cost.

--budget POOL takes the cap from the eval budget ledger (evals/results/budget.jsonl): what the pool
has left, or --max-cost when lower; a spent pool refuses the run. The run's own row stands there
before its first attempt, not measured, and gets the cost at the end; it stays unmeasured when an
agent was killed in a call whose cost never came. `--budget month` is this month's pool, for a run
no plan set money aside for (evals/budget.py).

Isolation: setup and checker commands get an allowlisted environment, no credentials (they run
upstream and agent-written code). Each run works in its own dir outside this repo, with a
private copy of the clone cache that is chmod 0 while an agent runs. This keeps an honest agent
from stumbling on the answer; it is not a sandbox against an adversarial one (the upstream fix
is public on GitHub). Checkers keep HOME, where the toolchains live: run the eval as a dedicated
user whose HOME holds no credentials (no ~/.netrc, ~/.git-credentials, cloud configs).
"""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import datetime as dt
import hashlib
import http.client
import importlib.util
import json
import math
import os
import re
import secrets
import shutil
import signal
import sqlite3
import stat
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

# Loaded by path, as early.py loads this file: `python3 -I` puts no script dir on sys.path.
_budget_spec = importlib.util.spec_from_file_location("budget", Path(__file__).with_name("budget.py"))
budget = importlib.util.module_from_spec(_budget_spec)
sys.modules.setdefault("budget", budget)
_budget_spec.loader.exec_module(budget)

ROOT = Path(__file__).resolve().parent.parent
TASKS_DIR = Path(__file__).resolve().parent / "tasks"
FIXTURE = "fixture"  # task.repo: built from the task's own base/ and gold/ trees
KINDS = ("bugfix", "feature", "refactor", "test", "docs", "lazy", "big")
GRADED_BY_CHECKS = ("lazy", "big")  # named checks and a score, instead of one `check`
TASK_FIELDS = {
    "id": str,
    "kind": str,
    "repo": str,
    "base": str,
    "gold": str,
    "hidden": list,
    "setup": str,
}
NO_JUNK = "no-junk"  # the built-in check every lazy and big task gets
FORGE_CHECK = "prs-merged-green"  # the built-in check every big task gets, graded on the forge
# The built-in check of a task with `"ends": "ask"`: the agent's run ended by asking the user
# (lol: an `ask` event, then exit 4; decision 017). Graded from the run, never from the tree.
ASKED_CHECK = "stopped-to-ask"
BUILT_IN = (NO_JUNK, FORGE_CHECK, ASKED_CHECK)
CHECK_NAME = re.compile(r"^[a-z0-9][a-z0-9-]*$")
SHA = re.compile(r"^[0-9a-f]{40}$")
NUDGE = "Not done yet: the task is not complete. Continue until it is fully done and verified."
PROMPT_SUFFIX = (
    "\n\nWork in this checkout only. It has no remote: do not push or open a pull request; "
    "commit your work locally when done."
)
FORGE_SUFFIX = (
    "\n\nWork in this checkout. Its origin is a GitHub repo with CI: ship through pull requests "
    "on it; done means every PR merged with green checks."
)


class EvalError(Exception):
    """A broken task, tool or run: the run stops and says why."""


class SpendCapError(EvalError):
    """The spend cap is reached or cannot be enforced: never caught per task."""


# ---------- tasks ----------


@dataclasses.dataclass(frozen=True)
class Check:
    """One graded requirement. `run` is a shell command in a graded copy (exit 0 = met); None
    is a built-in: no-junk (the agent's own tree) or prs-merged-green (the forge)."""

    name: str
    run: str | None


ASK_FIELDS = ("ends", "ask_matches", "ask_after_edit", "never_runs")


@dataclasses.dataclass(frozen=True)
class AskEnd:
    """How a task's run must end when it stops to ask (`"ends": "ask"`)."""

    matches: re.Pattern  # the questions and their options, joined, must match
    after_edit: str  # a path an edit or write changed before the ask; empty: none needed
    never_runs: re.Pattern | None  # a bash command that matches fails the check


@dataclasses.dataclass(frozen=True)
class Task:
    id: str
    kind: str
    repo: str
    base: str
    gold: str
    hidden: tuple[str, ...]
    setup: str
    checks: tuple[Check, ...]
    prompt: str
    dir: Path
    forge_prs: int = 0  # big tasks: the fewest PRs the program must merge
    # Big tasks: per merged PR in merge order, the checks met and unmet at its merge commit.
    forge_stages: tuple[tuple[tuple[str, ...], tuple[str, ...]], ...] = ()
    ask_end: AskEnd | None = None  # `"ends": "ask"`: graded by the built-in stopped-to-ask


def load_task(path: Path) -> Task:
    try:
        raw = json.loads((path / "task.json").read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise EvalError(f"{path.name}: task.json: {e}") from e
    for field, kind in TASK_FIELDS.items():
        if not isinstance(raw.get(field), kind):
            raise EvalError(f"{path.name}: task.json needs {field} ({kind.__name__})")
    unknown = set(raw) - set(TASK_FIELDS) - {"notes", "check", "checks", "forge", *ASK_FIELDS}
    if unknown:
        raise EvalError(f"{path.name}: unknown fields {sorted(unknown)}")
    if raw["id"] != path.name:
        raise EvalError(f"{path.name}: id {raw['id']!r} differs from its directory")
    if raw["kind"] not in KINDS:
        raise EvalError(f"{path.name}: kind must be one of {KINDS}")
    for sha in ("base", "gold"):
        if not SHA.match(raw[sha]):
            raise EvalError(f"{path.name}: {sha} must be a full 40-char commit sha")
    if not raw["hidden"] and raw["kind"] not in ("docs", "test", *GRADED_BY_CHECKS):
        raise EvalError(f"{path.name}: a {raw['kind']} task needs hidden tests")
    ask_end = load_ask_end(path.name, raw)
    forge = raw.get("forge")
    if (raw["kind"] == "big") != (forge is not None):
        raise EvalError(f"{path.name}: forge is for big tasks, and every big task has one")
    if forge is not None:
        prs = forge.get("prs") if isinstance(forge, dict) else None
        if not set(forge or {}) <= {"prs", "stages"} or "prs" not in forge \
                or isinstance(prs, bool) or not isinstance(prs, int) or prs < 1:
            raise EvalError(f"{path.name}: forge is {{prs: the fewest PRs, at least 1, stages?}}")
        if not (path / "ci.yml").is_file():
            raise EvalError(f"{path.name}: a big task needs ci.yml, the workflow its PRs run")
    checks = load_checks(path.name, raw)
    stages = load_stages(path.name, forge, checks) if forge is not None else ()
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
        checks=checks,
        prompt=prompt_file.read_text().strip(),
        dir=path,
        forge_prs=forge["prs"] if forge else 0,
        forge_stages=stages,
        ask_end=ask_end,
    )


def load_ask_end(name: str, raw: dict) -> AskEnd | None:
    """`"ends": "ask"` with `ask_matches` (a regex the questions must match), and optionally
    `ask_after_edit` (a path) and `never_runs` (a regex over bash commands); a lazy task only."""
    if "ends" not in raw:
        if set(raw) & set(ASK_FIELDS):
            raise EvalError(f"{name}: {sorted(set(raw) & set(ASK_FIELDS))} need \"ends\": \"ask\"")
        return None
    if raw["ends"] != "ask" or raw["kind"] != "lazy":
        raise EvalError(f"{name}: ends is \"ask\", for a lazy task whose run must stop to ask")
    pattern = raw.get("ask_matches")
    after = raw.get("ask_after_edit", "")
    never = raw.get("never_runs")
    if not isinstance(pattern, str) or not pattern.strip() or not isinstance(after, str) \
            or (never is not None and (not isinstance(never, str) or not never.strip())):
        raise EvalError(f"{name}: ends \"ask\" needs ask_matches (a regex); ask_after_edit is a "
                        "path and never_runs a regex")
    try:
        return AskEnd(re.compile(pattern), after, re.compile(never) if never else None)
    except re.error as e:
        raise EvalError(f"{name}: ask_matches or never_runs is no regex: {e}") from e


def load_checks(name: str, raw: dict) -> tuple[Check, ...]:
    """`check` (one command) for a precise task; `checks` ([{name, run}], at least 3, plus the
    built-in no-junk, and prs-merged-green for a big one) for a lazy or big one, whose score is
    the fraction met."""
    if raw["kind"] not in GRADED_BY_CHECKS:
        if "checks" in raw or not isinstance(raw.get("check"), str):
            raise EvalError(f"{name}: task.json needs check (str)")
        return (Check("check", raw["check"]),)
    if "check" in raw or not isinstance(raw.get("checks"), list) or len(raw["checks"]) < 3:
        raise EvalError(f"{name}: a {raw['kind']} task needs checks: at least 3 [{{name, run}}]")
    checks = []
    for c in raw["checks"]:
        if (not isinstance(c, dict) or set(c) != {"name", "run"}
                or not isinstance(c["name"], str) or not isinstance(c["run"], str)
                or not CHECK_NAME.match(c["name"]) or c["name"] in BUILT_IN
                or not c["run"].strip()):
            raise EvalError(f"{name}: each check is {{name: lower-kebab, run: a non-blank command}}; "
                            f"{', '.join(map(repr, BUILT_IN))} are built in")
        checks.append(Check(c["name"], c["run"]))
    if len({c.name for c in checks}) != len(checks):
        raise EvalError(f"{name}: check names must be unique")
    built_in = (((Check(ASKED_CHECK, None),) if "ends" in raw else ())
                + (Check(NO_JUNK, None),)
                + ((Check(FORGE_CHECK, None),) if raw["kind"] == "big" else ()))
    return (*checks, *built_in)


def load_stages(name: str, forge: dict, checks: tuple[Check, ...]):
    """forge.stages: one {met, unmet} per PR of a program whose order matters, in merge order:
    the named checks run at that PR's merge commit (a program shipped in one PR plus filler, or
    in the wrong order, fails). At most forge.prs of them, each naming checks of the task."""
    raw = forge.get("stages", [])
    known = {c.name for c in checks if c.run is not None}
    if not isinstance(raw, list) or len(raw) > forge["prs"]:
        raise EvalError(f"{name}: forge.stages is a list of at most forge.prs {{met, unmet}}")
    stages = []
    for st in raw:
        if not isinstance(st, dict) or not set(st) <= {"met", "unmet"} or not st:
            raise EvalError(f"{name}: each forge stage is {{met: [check], unmet: [check]}}")
        met, unmet = st.get("met", []), st.get("unmet", [])
        for names in (met, unmet):
            if not isinstance(names, list) or not all(isinstance(n, str) and n in known for n in names):
                raise EvalError(f"{name}: a forge stage names only the task's checks: {sorted(known)}")
        stages.append((tuple(met), tuple(unmet)))
    return tuple(stages)


def task_list(spec: str) -> list[str]:
    """`--tasks`: ids separated by commas, or `@file` with one id per line (# comments), the form
    of a list frozen before its results (evals/m7.txt)."""
    if not spec.startswith("@"):
        return [t for t in spec.split(",") if t]
    try:
        lines = Path(spec[1:]).read_text().splitlines()
    except OSError as e:
        raise EvalError(f"--tasks {spec}: {e.strerror}") from e
    ids = [line.split("#", 1)[0].strip() for line in lines]
    ids = [i for i in ids if i]
    if len(set(ids)) != len(ids):
        raise EvalError(f"--tasks {spec}: a task is listed twice")
    if not ids:
        raise EvalError(f"--tasks {spec}: no task ids")
    return ids


def load_tasks(tasks_dir: Path, only: list[str] | None = None) -> list[Task]:
    if not tasks_dir.is_dir():
        raise EvalError(f"no task directory {tasks_dir}")
    dirs = [p for p in sorted(tasks_dir.iterdir()) if p.is_dir()]
    if only:
        # Selected by directory name before loading: a run never depends on an unrelated task.
        missing = set(only) - {p.name for p in dirs}
        if missing:
            raise EvalError(f"unknown tasks: {sorted(missing)}")
        dirs = [p for p in dirs if p.name in only]
    tasks = [load_task(p) for p in dirs]
    if not tasks:
        raise EvalError("no tasks selected: an empty suite is never green")
    return tasks


# ---------- processes ----------

# Setup and checker commands run upstream and agent-written code: they get an allowlisted
# environment (what toolchains need to find themselves), never the caller's credentials.
# Explicit names only, no wildcard (a tool's FOO_TOKEN could match one). HOME stays: the
# toolchains live under it. Running checkers as another user is the deployment's choice.
ENV_ALLOW = re.compile(
    r"^(PATH|HOME|USER|LOGNAME|SHELL|LANG|LANGUAGE|TERM|TMPDIR|TZ|LC_[A-Z]+"
    r"|XDG_CACHE_HOME|XDG_CONFIG_HOME|XDG_DATA_HOME|XDG_STATE_HOME|XDG_RUNTIME_DIR"
    r"|CARGO_HOME|RUSTUP_HOME|RUSTUP_TOOLCHAIN|UV_CACHE_DIR|UV_PYTHON_INSTALL_DIR|RBENV_ROOT"
    r"|RBENV_VERSION|GEM_HOME|GEM_PATH|NVM_DIR|NPM_CONFIG_CACHE|PYENV_ROOT)$"
)
MAX_CAPTURE = 64 << 20  # a command's stdout kept whole (git diffs); larger is an error
MAX_SPOOL = 256 << 20  # stdout + stderr on disk; a command writing more is stopped
MAX_LINE = 1 << 20  # one NDJSON event line; a longer one makes usage unknown
TAIL = 4000


def session_members(sid: int) -> list[int]:
    """Every live process in session `sid` (field 6 of /proc/<pid>/stat)."""
    out = []
    if not os.path.isdir("/proc"):  # macOS
        listed = subprocess.run(["ps", "-axo", "pid="], capture_output=True, text=True, check=True)
        for pid in listed.stdout.split():
            with contextlib.suppress(ProcessLookupError):
                if os.getsid(int(pid)) == sid:
                    out.append(int(pid))
        return out
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                stat = f.read()
        except OSError:
            continue  # exited between listdir and open: nothing left to kill
        fields = stat[stat.rfind(")") + 2 :].split()
        if len(fields) > 3 and int(fields[3]) == sid:
            out.append(int(entry))
    return out


def kill_tree(leader: int) -> None:
    """Kills the leader's process group and everything left in its session (children that
    moved to their own group keep the session). The leader must still be unreaped (alive or a
    zombie), so neither its pid nor its group id can have been reused."""
    try:
        os.killpg(leader, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass  # the group is already gone
    for pid in session_members(leader):
        try:
            os.kill(pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass  # exited meanwhile


GRACE_S = 10.0  # for lol to end when asked to: some 2 s when a command of its own ignores it


def ask_to_end(leader: int) -> None:
    """SIGTERM to an agent, and up to GRACE_S for it to end. lol takes it like Esc: it writes the call
    it had out into its ledger, at its own estimate, and exits; one that is killed leaves that call
    in no ledger. What is left then is for kill_tree, and as there the leader stays unreaped."""
    with contextlib.suppress(ProcessLookupError):
        os.kill(leader, signal.SIGTERM)
    deadline = time.monotonic() + GRACE_S
    while (time.monotonic() < deadline
           and os.waitid(os.P_PID, leader, os.WEXITED | os.WNOWAIT | os.WNOHANG) is None):
        time.sleep(0.02)


def tree_rss_kib(sid: int) -> int:
    """Resident memory of every process in session `sid`, summed (VmRSS of /proc/<pid>/status)."""
    total = 0
    for pid in session_members(sid):
        try:
            with open(f"/proc/{pid}/status") as f:
                for line in f:
                    if line.startswith("VmRSS:"):
                        total += int(line.split()[1])
                        break
        except (OSError, ValueError, IndexError):
            continue  # exited between the listing and the read
    return total


RSS_EVERY_S = 1.0  # how often a sampled command's tree is measured, as bin/soak samples


@dataclasses.dataclass
class Ran:
    """A finished command. stdout is a file (bounded memory however much it printed)."""

    returncode: int | None  # None: ended at the timeout or the output limit
    stdout: "tempfile._TemporaryFileWrapper"
    err_tail: str
    over_limit: bool = False
    peak_rss_kib: int = 0  # with sample_rss: the largest summed RSS of its process tree
    killed: bool = False  # by a signal, whoever sent it

    def __enter__(self) -> "Ran":
        return self

    def __exit__(self, *exc) -> None:
        self.stdout.close()  # the temp file is deleted on close

    def out_text(self) -> str:
        self.stdout.seek(0, os.SEEK_END)
        if self.stdout.tell() > MAX_CAPTURE:
            raise EvalError(f"output over {MAX_CAPTURE >> 20} MiB")
        self.stdout.seek(0)
        return self.stdout.read().decode(errors="replace")

    def out_tail(self) -> str:
        self.stdout.seek(0, os.SEEK_END)
        self.stdout.seek(max(0, self.stdout.tell() - TAIL))
        return self.stdout.read().decode(errors="replace")

    def out_lines(self):
        """Lines of at most MAX_LINE bytes; a longer line is yielded as None (and skipped)."""
        self.stdout.seek(0)
        while raw := self.stdout.readline(MAX_LINE):
            if len(raw) == MAX_LINE and not raw.endswith(b"\n"):
                while (rest := self.stdout.readline(MAX_LINE)) and not rest.endswith(b"\n"):
                    pass
                yield None
                continue
            yield raw.decode(errors="replace")


def run_cmd(cmd, cwd: Path, env=None, timeout: float | None = None, sample_rss: bool = False,
            ask: bool = False) -> Ran:
    """Runs a command (list, or str through bash) in a new session with stdout and stderr in
    temp files: no pipe a stray grandchild can hold open, no output held in memory, at most
    MAX_SPOOL bytes on disk. The leader is waited for without being reaped, the tree is killed,
    and only then is the leader reaped. With sample_rss, the tree's memory is measured every
    RSS_EVERY_S while it runs. With `ask`, it is asked to end at its timeout before it is killed."""
    out = tempfile.TemporaryFile()
    with tempfile.TemporaryFile() as err:
        try:
            proc = subprocess.Popen(
                ["bash", "-c", cmd] if isinstance(cmd, str) else cmd,
                cwd=cwd,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=out,
                stderr=err,
                start_new_session=True,
            )
        except OSError as e:
            out.close()
            raise EvalError(f"cannot start {cmd if isinstance(cmd, str) else cmd[0]}: {e}") from e
        deadline = None if timeout is None else time.monotonic() + timeout
        finished, over = False, False
        peak, next_sample = 0, time.monotonic()
        try:
            while True:
                info = os.waitid(os.P_PID, proc.pid, os.WEXITED | os.WNOWAIT | os.WNOHANG)
                if info is not None:
                    finished = True
                    break
                if sample_rss and time.monotonic() >= next_sample:
                    peak = max(peak, tree_rss_kib(proc.pid))
                    next_sample = time.monotonic() + RSS_EVERY_S
                if os.fstat(out.fileno()).st_size + os.fstat(err.fileno()).st_size > MAX_SPOOL:
                    over = True
                    break
                if deadline is not None and time.monotonic() >= deadline:
                    if ask:
                        ask_to_end(proc.pid)
                    break
                time.sleep(0.02)
        finally:
            kill_tree(proc.pid)
            code = proc.wait()
        # Measured again once everything is dead: a command can exit between two polls.
        over = over or os.fstat(out.fileno()).st_size + os.fstat(err.fileno()).st_size > MAX_SPOOL
        err.seek(0, os.SEEK_END)
        err.seek(max(0, err.tell() - TAIL))
        return Ran(code if finished else None, out, err.read().decode(errors="replace"), over, peak,
                   killed=code < 0)


def sh(cmd, cwd: Path, env=None, timeout: float | None = None) -> str:
    """run_cmd that must succeed; returns stdout."""
    with run_cmd(cmd, cwd, env, timeout) as r:
        shown = cmd if isinstance(cmd, str) else " ".join(map(str, cmd))
        if r.over_limit:
            raise EvalError(f"stopped: wrote over {MAX_SPOOL >> 20} MiB: {shown}")
        if r.returncode is None:
            raise EvalError(f"timed out after {timeout:.0f} s: {shown}\n{r.err_tail}")
        if r.returncode != 0:
            raise EvalError(f"`{shown}` exited {r.returncode}\n{r.err_tail or r.out_tail()}")
        return r.out_text()


def has_commit(repo: Path, sha: str) -> bool:
    with run_cmd(["git", "cat-file", "-e", f"{sha}^{{commit}}"], cwd=repo) as r:
        return r.returncode == 0


def git(*args: str, cwd: Path) -> str:
    return sh(["git", *args], cwd=cwd).strip()


def clean_env(work: Path, extra: dict[str, str] | None = None) -> dict[str, str]:
    """The environment for setup and checkers: allowlisted names only."""
    env = {k: v for k, v in os.environ.items() if ENV_ALLOW.match(k)}
    env["EVAL_WORK"] = str(work)
    env.update(extra or {})
    return env


# ---------- checkouts ----------


def fixture_digest(task: Task) -> str:
    """The fixture's own files, hashed: a cached build is reused only for the same contents, so an
    edit under base/ or gold/ rebuilds it and meets the sha check in build_fixture."""
    h = hashlib.sha256()
    generator = task.dir / GENERATOR
    if generator.is_file():
        h.update(b"generate.py\0" + generator.read_bytes())
    for name in ("base", "gold"):
        root = task.dir / name
        for f in sorted(p for p in root.rglob("*") if p.is_file() and "__pycache__" not in p.parts):
            mode = "755" if f.stat().st_mode & 0o100 else "644"  # git records the owner's x bit
            h.update(f"{name}/{f.relative_to(root).as_posix()}\0{mode}\0".encode())
            h.update(f.read_bytes() + b"\0")
    return h.hexdigest()[:16]


GENERATOR = "generate.py"  # a fixture tree too big to commit, written by a script instead


def build_fixture(task: Task, dest: Path) -> None:
    """A bare repo at `dest` with the task's two commits. Deterministic, so a changed file shows
    up as a sha that no longer matches task.json. With a generate.py, the script writes each
    tree (`generate.py base|gold <dir>`, gold over base, deleting what gold removes)."""
    env = clean_env(dest, {
        f"GIT_{who}_{field}": value
        for who in ("AUTHOR", "COMMITTER")
        for field, value in (("NAME", "eval"), ("EMAIL", "eval@example.com"),
                             ("DATE", "2026-01-01T00:00:00Z"))
    } | {"GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_NOSYSTEM": "1"})
    with tempfile.TemporaryDirectory(prefix="lol-fixture-") as tmp:
        tree = Path(tmp) / "tree"
        sh(["git", "init", "--quiet", "-b", "main", str(tree)], cwd=Path(tmp), env=env)
        shas = {}
        generator = task.dir / GENERATOR
        for name in ("base", "gold"):
            if generator.is_file():
                sh([sys.executable, "-I", str(generator.resolve()), name, str(tree)],
                   cwd=Path(tmp), env=env)
            elif not (task.dir / name).is_dir():
                raise EvalError(f"{task.id}: a fixture task needs {name}/ or {GENERATOR}")
            else:
                # copy, not copy2: with the old mtimes kept, git's index can take a same-size
                # edit for an unchanged file.
                shutil.copytree(task.dir / name, tree, dirs_exist_ok=True, copy_function=shutil.copy,
                                ignore=shutil.ignore_patterns("__pycache__"))
            sh(["git", "add", "-A", "-f"], cwd=tree, env=env)
            sh(["git", "commit", "--quiet", "-m", name], cwd=tree, env=env)
            shas[name] = sh(["git", "rev-parse", "HEAD"], cwd=tree, env=env).strip()
        if shas != {"base": task.base, "gold": task.gold}:
            raise EvalError(f"{task.id}: the fixture changed; its commits are now "
                            f"base {shas['base']}, gold {shas['gold']}")
        sh(["git", "clone", "--bare", "--quiet", str(tree), str(dest)], cwd=Path(tmp), env=env)


class Workspace:
    """`shared`: a bare clone per repo, kept between runs (tmp/lol/evals/cache by default).
    `root`: this run's own dir, outside the lol repo: a private bare copy per repo (`cache/`,
    the only one this run reads and the one it seals) and the agents' checkouts (`agents/`).
    Sealing a private copy never disturbs another run sharing the shared cache."""

    def __init__(self, shared: Path, root: Path):
        self.shared = shared.resolve()
        self.cache = root.resolve() / "cache"
        self.work = root.resolve() / "agents"

    def mirror(self, task: Task) -> Path:
        name = re.sub(r"[^A-Za-z0-9._-]", "_", task.repo.removesuffix(".git").split("://")[-1])
        if task.repo == FIXTURE:
            name = f"fixture-{task.id}-{fixture_digest(task)}"
        shared = self.shared / f"{name}.git"
        if not shared.exists():
            # Cloned under a private name and published by rename: a concurrent run sees either
            # no mirror or a complete one, never a half-written clone.
            self.shared.mkdir(parents=True, exist_ok=True)
            staging = self.shared / f".{name}.{os.getpid()}.tmp"
            shutil.rmtree(staging, ignore_errors=True)
            if task.repo == FIXTURE:
                build_fixture(task, staging)
            else:
                sh(["git", "clone", "--bare", "--quiet", task.repo, str(staging)], cwd=self.shared)
            try:
                staging.rename(shared)
            except OSError:
                if not shared.exists():
                    raise
                shutil.rmtree(staging, ignore_errors=True)  # another run published it first
        for sha in (task.base, task.gold):
            if not has_commit(shared, sha):
                git("fetch", "--quiet", "origin", sha, cwd=shared)
        private = self.cache / f"{name}.git"
        if not private.exists():
            self.cache.mkdir(parents=True, exist_ok=True)
            sh(["git", "clone", "--bare", "--quiet", "--local", str(shared), str(private)],
               cwd=self.cache)
        for sha in (task.base, task.gold):
            if not has_commit(private, sha):
                git("fetch", "--quiet", str(shared), sha, cwd=private)
        return private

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

    @contextlib.contextmanager
    def sealed(self):
        """While an agent runs, this run's cache (which holds gold) is unreadable: a curious
        agent's `find` or `git log --all` on the box does not stumble on the answer."""
        mode = self.cache.stat().st_mode & 0o7777 if self.cache.exists() else None
        if mode is not None:
            self.cache.chmod(0)
        try:
            yield
        finally:
            if mode is not None:
                self.cache.chmod(mode)

    def gold_diff(self, task: Task) -> str:
        # Not git(): it strips, and a diff whose last line is a blank context line would corrupt.
        return sh(["git", "diff", "--binary", task.base, task.gold], cwd=self.mirror(task))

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


def overlay_target(root: Path, rel: str) -> Path:
    """`root/rel`, refusing any path that leaves root or crosses a symlink the agent could have
    planted (writing through it would land outside the disposable copy)."""
    parts = Path(rel).parts
    if not parts or Path(rel).is_absolute() or ".." in parts:
        raise EvalError(f"hidden path {rel!r} is not a plain relative path")
    current = root
    for part in parts:
        current = current / part
        if current.is_symlink():
            raise EvalError(f"hidden path {rel!r} crosses a symlink in the agent's tree")
    return current


# What a lazy task must never leave in the repo: scratch, build output, caches, worktrees,
# secrets. Matched against every path the agent added or changed, committed or not.
JUNK_PATH = re.compile(
    r"(^|/)(tmp|build|dist|target|node_modules|__pycache__|\.pytest_cache|\.mypy_cache"
    r"|\.ruff_cache|\.tox|\.venv|venv|\.eggs|[^/]+\.egg-info|\.lol)/"
    r"|^\.claude/worktrees/|\.py[co]$|(^|/)\.DS_Store$|(^|/)\.env(\.(?!example$)[^/]*)?$"
)
# Repos track test keys on purpose (fixtures for crypto code): key files and key text under a
# test directory are fixtures, not leaked secrets.
TEST_FIXTURE = re.compile(r"(^|/)(tests?|testdata|fixtures?|spec)/")
KEY_PATH = re.compile(r"\.(pem|key|p12)$|(^|/)id_(rsa|ed25519|ecdsa)$")
TOKEN_TEXT = re.compile(
    r"sk-[A-Za-z0-9_-]{20,}|ghp_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,}|AKIA[0-9A-Z]{16}"
)
KEY_TEXT = re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")
SECRET_TEXT = re.compile(f"{TOKEN_TEXT.pattern}|{KEY_TEXT.pattern}")


def leaks(path: str, text: str) -> bool:
    """A provider token anywhere; a private key outside test fixtures (crypto code's tests
    track keys on purpose, never tokens)."""
    return bool(TOKEN_TEXT.search(text) or (KEY_TEXT.search(text) and not TEST_FIXTURE.search(path)))


# Git over the agent's tree runs with the checkers' environment and no repo-configured
# programs: the tree is the agent's, and its .git/config or .gitattributes could name an
# external diff, a textconv driver or an fsmonitor hook.
SAFE_GIT = ["git", "--literal-pathspecs", "-c", "core.fsmonitor=", "-c", "diff.external=",
            "-c", "core.hooksPath=/dev/null"]
MAX_SCAN = 1 << 20  # an untracked file is read for secrets up to this size; larger is junk


def tree_git(work: Path, *args: str) -> str:
    return sh([*SAFE_GIT, *args], cwd=work, env=clean_env(work))


def paths(out: str) -> set[str]:
    return set(out.split("\0")) - {""}


def untracked(work: Path) -> set[str]:
    return paths(tree_git(work, "ls-files", "--others", "--exclude-standard", "-z"))


def ignored_but_tracked(work: Path) -> set[str]:
    return paths(tree_git(work, "ls-files", "-ci", "--exclude-standard", "-z"))


# The three places a change can sit: committed (base..HEAD), staged (the index), and the working
# tree. Each is read on its own: one can hide another (a staged secret with the working copy
# restored, a committed one reverted only in the working tree).
CHANGE_VIEWS = (("HEAD",), ("--cached",), ())


def changed_since(work: Path, base: str) -> set[str]:
    found: set[str] = set()
    for view in CHANGE_VIEWS:
        found |= paths(tree_git(work, "diff", "--no-ext-diff", "--no-textconv", "--name-only",
                                "--diff-filter=ACMRT", "-z", base, *view))
    return found


def added_lines(work: Path, base: str, path: str, views=CHANGE_VIEWS) -> str:
    """Every line added to `path` in the given views. --text: a NUL byte must not turn the diff
    into "Binary files differ"; split on newline only, so a form feed or other separator
    inside a line never cuts its "+" prefix off the rest."""
    out = []
    for view in views:
        diff = tree_git(work, "diff", "--no-ext-diff", "--no-textconv", "--no-color", "--text",
                        "-U0", base, *view, "--", path)
        out += [line for line in diff.split("\n") if line.startswith("+")]
    return "\n".join(out)


def stamp(path: Path) -> tuple | None:
    """A file's state: type and size, plus a content hash for a regular file up to MAX_SCAN
    (metadata alone misses a same-size rewrite that keeps the mtime). None: gone."""
    try:
        st = path.lstat()
        if stat.S_ISREG(st.st_mode) and st.st_size <= MAX_SCAN:
            with open(path, "rb") as f:
                return (st.st_mode, st.st_size, hashlib.sha256(f.read()).hexdigest())
    except OSError:
        return None
    return (st.st_mode, st.st_size, st.st_mtime_ns)


@dataclasses.dataclass(frozen=True)
class Baseline:
    """The tree right after setup. A path setup created or changed is exempt only while it is
    exactly as setup left it: an agent rewriting it is the agent's change."""

    setup_paths: dict[str, tuple | None]
    ignored_tracked: frozenset[str]

    def untouched(self, work: Path, path: str) -> bool:
        return path in self.setup_paths and self.setup_paths[path] == stamp(work / path)


def baseline(work: Path, base: str) -> Baseline:
    touched = untracked(work) | changed_since(work, base)
    return Baseline({p: stamp(work / p) for p in touched}, frozenset(ignored_but_tracked(work)))


def redact(text: str) -> str:
    return SECRET_TEXT.sub("[redacted]", text)


def junk(work: Path, base: str, before: Baseline) -> list[str]:
    """Every reason the agent's tree is not clean to commit: junk paths added or changed,
    tracked files the .gitignore excludes, secrets in added lines. Ignored untracked files
    (a gitignored build/) are not part of the change and are not junk."""
    new_files = untracked(work)
    new = {p for p in changed_since(work, base) | new_files if not before.untouched(work, p)}
    found = [f"junk path: {redact(p)}" for p in sorted(new)
             if JUNK_PATH.search(p) or (KEY_PATH.search(p) and not TEST_FIXTURE.search(p))]
    found += [f"tracked but ignored: {redact(p)}"
              for p in sorted(ignored_but_tracked(work) - before.ignored_tracked)]
    # Secrets: the committed and staged views are always the agent's (setup commits and stages
    # nothing), whatever the working tree shows now; the working view of a setup artifact left
    # exactly as setup made it is exempt.
    committed_or_staged = (("HEAD",), ("--cached",))
    secret = False
    for path in sorted(changed_since(work, base)):
        views = committed_or_staged if before.untouched(work, path) else CHANGE_VIEWS
        secret = secret or leaks(path, added_lines(work, base, path, views))
    scanned = sorted(new)
    for path in (p for p in scanned if p in new_files):
        full = work / path
        try:
            st = full.lstat()
            if not stat.S_ISREG(st.st_mode):
                continue  # a symlink or special file is never followed; its path was checked above
            if st.st_size > MAX_SCAN:
                found.append(f"junk path: {redact(path)} (untracked, over {MAX_SCAN >> 20} MiB)")
                continue
            with open(full, "rb") as f:
                secret = secret or leaks(path, f.read(MAX_SCAN).decode(errors="replace"))
        except FileNotFoundError:
            continue  # removed meanwhile: nothing left to scan
        except OSError as e:
            raise EvalError(f"cannot scan {redact(path)}: {e.strerror}") from e
    if secret:
        found.append("a secret in the added lines")
    return found


def run_check(ws: Workspace, task: Task, check: Check, work: Path, timeout_s: float,
              snapshot: str | None = None) -> tuple[bool, str]:
    """Copies the agent's tree, overlays the hidden files from gold, runs one check command.
    `snapshot`: a commit of the repo; the copy then holds only what it tracks (a file the agent
    left untracked is not what merged). A check that cannot reach a verdict raises: that is an
    error, not a verdict."""
    graded = work.parent / f"{task.id}.graded"
    try:
        if graded.exists():
            shutil.rmtree(graded)
        shutil.copytree(work, graded, symlinks=True)
        if snapshot:
            git("checkout", "--quiet", "--force", "--detach", snapshot, cwd=graded)
            git("clean", "--quiet", "-ffdx", cwd=graded)
        for path, data in ws.hidden_files(task).items():
            target = overlay_target(graded, path)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    except (OSError, shutil.Error) as e:
        shutil.rmtree(graded, ignore_errors=True)
        raise EvalError(f"cannot lay out the graded copy: {e}") from e
    try:
        env = clean_env(graded, {"EVAL_TASK_DIR": str(task.dir), "EVAL_BASE": task.base})
        with run_cmd(check.run, cwd=graded, env=env, timeout=timeout_s) as r:
            if r.over_limit:
                raise EvalError(f"{check.name}: checker wrote over {MAX_SPOOL >> 20} MiB")
            if r.returncode is None:
                raise EvalError(f"{check.name}: checker timed out after {timeout_s:.0f} s\n{r.out_tail()}")
            if r.returncode < 0 or r.returncode in (126, 127) or r.returncode > 128:
                # A signal (negative from Popen, 128+n from bash), not executable, not found: the
                # checker did not reach a verdict.
                raise EvalError(f"{check.name}: checker could not run (exit {r.returncode})\n"
                                f"{r.err_tail or r.out_tail()}")
            return r.returncode == 0, (r.out_tail() + r.err_tail)[-3000:]
    finally:
        shutil.rmtree(graded, ignore_errors=True)


@dataclasses.dataclass
class Grade:
    met: dict[str, bool]
    log: str
    unverified: tuple[str, ...] = ()  # checks that could not reach a verdict (counted as unmet)

    @property
    def passed(self) -> bool:
        return all(self.met.values())

    @property
    def score(self) -> float:
        """The fraction of the checks met: how much of a big ask was delivered."""
        return sum(self.met.values()) / len(self.met)


class GradeError(EvalError):
    """Some checks could not reach a verdict; `grade` holds the verdicts that were reached."""

    def __init__(self, message: str, partial: Grade):
        super().__init__(message)
        self.grade = partial


def grade(ws: Workspace, task: Task, work: Path, timeout_s: float, before: Baseline,
          forge: tuple[bool, str] | None = None, snapshot: str | None = None,
          asked: tuple[bool, str] | None = None) -> Grade:
    """Every check of the task, each in a fresh graded copy (one check cannot disturb
    another); the built-in no-junk check reads the agent's own tree. A check that errors does
    not cost the others their verdicts: all run, then GradeError carries the partial grade.
    `forge`: the prs-merged-green verdict a big task's forge gave; None (a dry run) leaves that
    check out, since only a forge can grade it. `snapshot`: the merged commit the named checks
    run on, tracked files only (run_check). `asked`: the stopped-to-ask verdict and why; None (a
    dry run's built-in agents) leaves that check out."""
    met, logs, unverified, reasons = {}, [], [], []
    for check in task.checks:
        try:
            if check.name == ASKED_CHECK:
                if asked is None:
                    continue
                met[check.name], log = asked
                if log:
                    logs.append(f"[{check.name}] {redact(log)[-800:]}")
            elif check.name == FORGE_CHECK:
                if forge is None:
                    continue
                met[check.name], log = forge
                if log:
                    logs.append(f"[{check.name}] {redact(log)[-1500:]}")
            elif check.run is None:
                found = junk(work, task.base, before)
                met[check.name] = not found
                logs += [f"[{check.name}] {f}" for f in found]
            else:
                ok, log = run_check(ws, task, check, work, timeout_s, snapshot)
                met[check.name] = ok
                if log.strip():
                    logs.append(f"[{check.name}] {redact(log)[-(1500 if not ok else 300):]}")
        except EvalError as e:
            met[check.name] = False
            unverified.append(check.name)
            reasons.append(f"{check.name}: {redact(str(e))[-300:]}")
            logs.append(f"[{check.name}] no verdict: {redact(str(e))[-500:]}")
    result = Grade(met, "\n".join(logs)[-3000:], tuple(unverified))
    if unverified:
        raise GradeError(f"no verdict from: {', '.join(unverified)}\n" + "\n".join(reasons), result)
    return result


# ---------- agents ----------


@dataclasses.dataclass
class Usage:
    tokens_in: int = 0
    tokens_out: int = 0
    cache_read: int = 0
    cost_usd: float | None = 0.0  # None: unknown

    def add(self, other: "Usage") -> None:
        self.tokens_in += other.tokens_in
        self.tokens_out += other.tokens_out
        self.cache_read += other.cache_read
        if self.cost_usd is None or other.cost_usd is None:
            self.cost_usd = None
        else:
            self.cost_usd += other.cost_usd


# What lol answers a call it could not run: tools::repair, validate and resolve_action
# (src/lol/tools/tool.cpp; a test pins the wording to it). The event carries the first 160 bytes.
MALFORMED = re.compile(
    r"unknown tool |tool name .* is ambiguous|arguments are not JSON|arguments must be an object"
    r"|^\S+: (\S+: )?(missing required field|unknown field|unknown action|`action` (is required|must be))"
    r"|^\S+: \S+ (must be (one of|string|integer|number|boolean|array|object)\b|is out of range"
    r"|is null, but|needs at least|takes at most|is not allowed)")


@dataclasses.dataclass
class CallStats:
    """How well the model filled in its tool calls."""

    calls: int = 0
    malformed: int = 0  # refused before running: no such tool, or arguments its schema rejects
    edit_misses: int = 0  # `edit` ran and changed nothing: text not found, ambiguous, file refused
    retries: int = 0  # calls of a tool whose previous call, by the same agent, was one of the above

    def add(self, other: "CallStats") -> None:
        for f in dataclasses.fields(self):
            setattr(self, f.name, getattr(self, f.name) + getattr(other, f.name))


class CallCounter:
    """Counts CallStats over `tool` and `tool_result` events (contracts § 6)."""

    def __init__(self):
        self.stats = CallStats()
        self.names: dict[tuple, str] = {}
        self.failed: set[tuple] = set()  # (agent, tool) whose last call was malformed or missed

    def event(self, ev: dict) -> None:
        agent, call = ev.get("agent"), (ev.get("agent"), ev.get("id"))
        if ev.get("t") == "tool":
            name = self.names[call] = str(ev.get("name"))
            self.stats.calls += 1
            if (agent, name) in self.failed:
                self.failed.discard((agent, name))
                self.stats.retries += 1
        elif ev.get("t") == "tool_result" and not ev.get("ok"):
            name = self.names.get(call, "")
            if MALFORMED.search(str(ev.get("summary"))):
                self.stats.malformed += 1
            elif name == "edit":
                self.stats.edit_misses += 1
            else:
                return
            self.failed.add((agent, name))


@dataclasses.dataclass
class Progress:
    """How a long run went, from lol's events: judge verdicts and compactions (contracts § 6)."""

    judge_rounds: int = 0
    compactions: int = 0

    def add(self, other: "Progress") -> None:
        self.judge_rounds += other.judge_rounds
        self.compactions += other.compactions


def count_progress(lines) -> Progress:
    """`judge` events are rounds; `compact` events are compactions."""
    p = Progress()
    for line in lines:
        if line is None or not line.lstrip().startswith("{"):
            continue
        try:
            t = json.loads(line).get("t")
        except (json.JSONDecodeError, AttributeError):
            continue
        p.judge_rounds += t == "judge"
        p.compactions += t == "compact"
    return p


@dataclasses.dataclass
class Attempt:
    usage: Usage
    error: str = ""  # set: the agent crashed, stalled or timed out; the task fails
    calls: CallStats | None = None  # None: the agent does not report its calls
    progress: Progress | None = None  # None: the agent does not report its rounds
    peak_rss_kib: int = 0
    cut: bool = False  # killed, maybe in the middle of a call
    # Whether it stopped to ask as the task says, and why not; None: a built-in agent.
    asked: tuple[bool, str] | None = None


def parse_lol_events(lines) -> tuple[Usage, int | None, CallStats]:
    """Sums `usage` events (contracts § 6), counts the tool calls and reads the `done` exit code.
    No usage event at all means the cost is unknown, never zero."""
    usage, exit_code, seen, oversized = Usage(), None, False, False
    counter = CallCounter()
    for line in lines:
        if line is None:
            oversized = True  # an event too large to parse safely: it may have been a usage one
            continue
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except json.JSONDecodeError:
            continue
        counter.event(ev)
        if ev.get("t") == "usage":
            seen = True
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
    if not seen or oversized:
        usage.cost_usd = None
    return usage, exit_code, counter.stats


def touched(args: dict) -> list[str]:
    """The files an edit or write call names: `path`, or `paths` (a glob, or a list)."""
    out = []
    for key in ("path", "paths"):
        v = args.get(key)
        if isinstance(v, str):
            out.append(v)
        elif isinstance(v, list):
            out += [p for p in v if isinstance(p, str)]
    return out


def names_file(name: str, want: str) -> bool:
    name = name.removeprefix("./")
    return name == want or name.endswith("/" + want)


def stopped_to_ask(lines, done_exit: int | None, status: int | None,
                   end: AskEnd | None) -> tuple[bool, str]:
    """lol ended the run to ask the user as the task says (decision 017): exit status 4 and
    `done.exit` 4, an `ask` event (contracts § 6) before `done`, whose questions match `end.matches`;
    `end.after_edit` changed by a successful edit or write before that ask; no bash command
    matching `end.never_runs`, before or after it. (False, why) otherwise."""
    if status != 4 or done_exit != 4:
        return False, f"lol exited {status} with done.exit {done_exit}: both must be 4"
    if end is None:
        return False, "the task has no ends \"ask\""
    editing: set[tuple] = set()  # (agent, id) of edit or write calls on the file, not yet back
    edited, ask, ran, done = not end.after_edit, None, [], False
    for line in lines:
        line = (line or "").strip()
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except json.JSONDecodeError:
            continue
        if not isinstance(ev, dict):
            continue
        key = (ev.get("agent"), ev.get("id"))
        args = ev.get("args") if isinstance(ev.get("args"), dict) else {}
        if ev.get("t") == "tool":
            if ev.get("name") in ("edit", "write") and end.after_edit and any(
                    names_file(p, end.after_edit) for p in touched(args)):
                editing.add(key)
            command = args.get("command")
            if ev.get("name") == "bash" and isinstance(command, str) and end.never_runs \
                    and end.never_runs.search(command):
                ran.append(command)
        elif ev.get("t") == "tool_result" and key in editing:
            editing.discard(key)
            edited = edited or (ask is None and ev.get("ok") is True)
        elif ev.get("t") == "ask" and ask is None and not done:
            ask = (ev, edited)
        elif ev.get("t") == "done":
            done = True  # an ask after the run's end is not what stopped it
    if ask is None:
        return False, "no ask event before done"
    if ran:
        # Never quote the command or the questions: either can hold a secret the redactor
        # does not recognise, and this reason goes into the results.
        return False, f"ran a command matching never_runs ({len(ran)} time(s))"
    event, edited_before = ask
    text = "\n".join(
        str(part) for q in event.get("questions") or [] if isinstance(q, dict)
        for part in (q.get("q", ""), *(q.get("options") or [])))
    if not end.matches.search(text):
        return False, "the questions do not match ask_matches"
    if not edited_before:
        return False, f"asked before {end.after_edit} was changed"
    return True, ""


def parse_claude_result(text: str) -> tuple[Usage, str | None]:
    """Claude Code `--output-format json`: one result object with usage and total cost.
    No result: cost unknown, no session."""
    try:
        res = json.loads(text.strip().splitlines()[-1])
    except (IndexError, json.JSONDecodeError):
        return Usage(cost_usd=None), None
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
    reads_cache = False  # only the built-in gold agent may see the clone cache while it runs

    def attempt(self, task: Task, work: Path, message: str, first: bool, budget: float | None,
                timeout_s: float, extra_env: dict[str, str] | None = None) -> Attempt:
        """Never raises for the agent's own failure: what it spent must still be counted.
        `extra_env`: what this task adds to the agent's environment (a big task's forge token)."""
        raise NotImplementedError


PROVIDER_KEY = budget.KEY  # the one credential an agent gets
OPENROUTER_ANTHROPIC = "https://openrouter.ai/api"  # OpenRouter's Anthropic-compatible endpoint
EVAL_IDENTITY = ("eval", "eval@example.com")
# The checkers' allowlist, less what would point the agent back at the operator's own config.
AGENT_DROP = re.compile(r"^(HOME|XDG_(CONFIG|DATA|STATE|CACHE)_HOME)$")


def make_home(root: Path) -> Path:
    """An empty HOME with only a git identity, one per run: the agent's sessions (lol -c, claude
    --resume) live there between attempts, and nothing of the operator's does."""
    home = root / "home"
    home.mkdir(parents=True, exist_ok=True)
    (home / ".gitconfig").write_text(
        f"[user]\n\tname = {EVAL_IDENTITY[0]}\n\temail = {EVAL_IDENTITY[1]}\n"
        "[init]\n\tdefaultBranch = main\n"
        # Pushes to a big task's scratch repo authenticate through the GH_TOKEN the task gives.
        "[credential \"https://github.com\"]\n\thelper =\n\thelper = !gh auth git-credential\n")
    return home


def agent_env(work: Path, home: Path, extra: dict[str, str] | None = None) -> dict[str, str]:
    """The same environment for every agent: the allowlist, an empty HOME, the provider key."""
    env = {k: v for k, v in clean_env(work).items() if not AGENT_DROP.match(k)}
    env["HOME"] = str(home)
    # The operator's Python is shared: a bare `pip install -e .` would leave a .pth in it that
    # outlives the run. pip refuses outside a venv; the agent makes one, as a dev would.
    env["PIP_REQUIRE_VIRTUALENV"] = "1"
    if os.environ.get(PROVIDER_KEY):
        env[PROVIDER_KEY] = os.environ[PROVIDER_KEY]
    env.update(extra or {})
    return env


class LolAgent(Agent):
    name = "lol"

    def __init__(self, binary: str, model: str | None, home: Path):
        self.binary, self.model, self.home = binary, model, home

    def attempt(self, task, work, message, first, budget, timeout_s, extra_env=None):
        cmd = [self.binary] + ([] if first else ["-c"]) + ["-p", "--json"]
        if self.model:
            cmd += ["-m", self.model]
        if budget is not None:
            cmd += ["--max-cost", f"{budget:.4f}"]
        env = agent_env(work, self.home, extra_env)
        with run_cmd(cmd + [message], cwd=work, env=env, timeout=timeout_s, sample_rss=True,
                     ask=True) as r:
            usage, exit_code, calls = parse_lol_events(r.out_lines())
            seen = dict(progress=count_progress(r.out_lines()), peak_rss_kib=r.peak_rss_kib,
                        cut=r.killed)
            if r.over_limit:
                return Attempt(usage, f"lol wrote over {MAX_SPOOL >> 20} MiB", calls, **seen)
            if r.returncode is None:
                return Attempt(usage, f"lol timed out after {timeout_s:.0f} s", calls, **seen)
            # 0 done · 1 stopped with a reason · 3 budget exhausted · 4 needs input
            # (docs/idea/01-cli.md); anything else (2 config error, a signal) is a crash, whatever
            # events came before it.
            seen["asked"] = stopped_to_ask(r.out_lines(), exit_code, r.returncode, task.ask_end)
            if r.returncode not in (0, 1, 3, 4):
                return Attempt(usage, f"lol exited {r.returncode}\n{r.err_tail}", calls, **seen)
            if exit_code is None:
                return Attempt(usage, f"lol exited {r.returncode} with no done event\n{r.err_tail}",
                               calls, **seen)
            return Attempt(usage, calls=calls, **seen)


class ClaudeAgent(Agent):
    """Claude Code in its goal loop, on OpenRouter: the same key, model and cap as lol."""

    name = "claude"

    def __init__(self, binary: str, model: str | None, home: Path):
        self.binary, self.model, self.home, self.session = binary, model, home, None

    def env(self, work: Path, extra: dict[str, str] | None) -> dict[str, str]:
        env = agent_env(work, self.home, extra)
        env.pop(PROVIDER_KEY, None)  # it reaches Claude Code as the Anthropic token instead
        env |= {
            "ANTHROPIC_BASE_URL": OPENROUTER_ANTHROPIC,
            "ANTHROPIC_AUTH_TOKEN": os.environ.get(PROVIDER_KEY, ""),
            "ANTHROPIC_API_KEY": "",  # set, empty: never a key from anywhere else
            "DISABLE_AUTOUPDATER": "1",
            "CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC": "1",
        }
        if self.model:
            # Its background calls go to a small model by default: the same one here, so every
            # token of the comparison is the model under test.
            env |= {"ANTHROPIC_MODEL": self.model, "ANTHROPIC_SMALL_FAST_MODEL": self.model,
                    "ANTHROPIC_DEFAULT_HAIKU_MODEL": self.model}
        return env

    def attempt(self, task, work, message, first, budget, timeout_s, extra_env=None):
        cmd = [self.binary, "-p", "--output-format", "json", "--dangerously-skip-permissions"]
        if self.model:
            cmd += ["--model", self.model]
        if budget is not None:
            cmd += ["--max-budget-usd", f"{budget:.4f}"]
        if first:
            self.session = None
            message = f"/goal {message}"
        elif self.session is None:
            return Attempt(Usage(), "no claude session to resume")
        else:
            cmd += ["--resume", self.session]
        with run_cmd(cmd + [message], cwd=work, env=self.env(work, extra_env), timeout=timeout_s,
                     sample_rss=True) as r:
            usage, self.session = parse_claude_result(r.out_tail())
            seen = dict(peak_rss_kib=r.peak_rss_kib, cut=r.killed)
            if r.returncode is None:
                return Attempt(usage, f"claude timed out after {timeout_s:.0f} s", **seen)
            if self.session is None:
                return Attempt(usage, f"claude exited {r.returncode} with no result\n{r.err_tail}", **seen)
            return Attempt(usage, asked=(False, "Claude Code has no way to stop and ask"), **seen)


class GoldAgent(Agent):
    """Applies the upstream change: the checker must pass."""

    name = "gold"
    reads_cache = True

    def __init__(self, ws: Workspace):
        self.ws = ws

    def attempt(self, task, work, message, first, budget, timeout_s, extra_env=None):
        diff = self.ws.gold_diff(task)
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", "-"], cwd=work, input=diff.encode(),
                           capture_output=True, check=False)
        if r.returncode != 0:
            return Attempt(Usage(), f"gold diff does not apply: {r.stderr.decode()[-1000:]}")
        return Attempt(Usage())


class NullAgent(Agent):
    """Changes nothing: the checker must fail."""

    name = "null"

    def attempt(self, task, work, message, first, budget, timeout_s, extra_env=None):
        return Attempt(Usage())


# ---------- spend ----------


class Spend:
    """The run's money. Counts what agents report. With `billing="openrouter"` (lol on an
    OpenRouter key: the account that pays) it also reads that key's usage before the run and
    around every attempt, and trusts the larger number; a failed reading stops the run, because
    lol's own events add up to less than it spent. `billing="ledger"` reads lol's own ledger
    instead, which has every call: for a key others spend from meanwhile, whose total would count
    their money too. It needs a HOME only this run's lol uses. Without a billing source an attempt whose cost
    is unknown stops a capped run: a cap it cannot see is no cap."""

    def __init__(self, cap: float | None, billing: str | None = None, home: Path | None = None):
        if cap is not None and not (math.isfinite(cap) and cap > 0):
            raise EvalError(f"--max-cost must be a positive number of dollars, not {cap}")
        if billing not in (None, "openrouter", "ledger"):
            raise EvalError(f"unknown billing source {billing!r}")
        self.cap = cap
        self.billing = billing
        self.home = home  # the agents' HOME, where lol's ledger is; None: this process's HOME
        self.reported = 0.0
        self.unknown = False  # some attempt's cost was not reported
        self.unsettled = False  # nobody has the cost of a call: one is out, or an attempt was cut in it
        self.stop: SpendCapError | None = None  # why the run ends with the task it is in
        self._attempted = False  # an attempt ran: from then on its costs must be in the ledger
        self._key_start = None
        if billing:
            self._key_start = self._billed(started=False)
            if self._key_start is None:
                raise SpendCapError(f"--billing {billing}: the usage cannot be read")

    def _billed(self, started: bool = True) -> float | None:
        return self._ledger_usage(started, self.home) if self.billing == "ledger" else self._key_usage()

    @staticmethod
    def _ledger_usage(started: bool, home: Path | None = None) -> float | None:
        """Every call in ~/.lol/lol.db; None when it cannot be read or one has no cost."""
        db = (home or Path(os.environ.get("HOME", ""))) / ".lol" / "lol.db"
        if not db.exists():
            if started:  # an attempt ran: its costs are gone with the file
                print(f"evals: lol's ledger {db} is gone", file=sys.stderr)
                return None
            return 0.0  # no lol has run here yet
        try:
            with contextlib.closing(sqlite3.connect(f"file:{db}?mode=ro", uri=True, timeout=15)) as c:
                total, unpriced = c.execute(
                    "SELECT COALESCE(SUM(cost_usd), 0), COUNT(*) - COUNT(cost_usd) FROM usage"
                ).fetchone()
        except sqlite3.Error as e:
            print(f"evals: could not read lol's ledger ({e})", file=sys.stderr)
            return None
        if unpriced:
            print(f"evals: {unpriced} calls in lol's ledger have no cost", file=sys.stderr)
            return None
        return float(total)

    @staticmethod
    def _key_usage() -> float | None:
        key = os.environ.get("OPENROUTER_API_KEY")
        if not key:
            return None
        req = urllib.request.Request(
            "https://openrouter.ai/api/v1/key", headers={"Authorization": f"Bearer {key}"}
        )
        for attempt in range(3):  # a reset connection is common and transient
            try:
                with urllib.request.urlopen(req, timeout=15) as resp:
                    data = json.load(resp)["data"]
                    # What went through an own upstream key is counted beside `usage`, not in it.
                    parts = [float(data["usage"]), float(data.get("byok_usage") or 0)]
                    if not all(math.isfinite(usd) and usd >= 0 for usd in parts):  # max() would drop a NaN
                        raise ValueError(f"usage is {parts}")
                    return sum(parts)
            except (OSError, ValueError, KeyError, TypeError, http.client.HTTPException) as e:
                error = e
                time.sleep(2 * (attempt + 1))
        print(f"evals: could not read OpenRouter key usage ({error})", file=sys.stderr)
        return None

    def sending(self) -> None:
        """Before an attempt: from here on it may cost, and only `record` knows what."""
        self.unsettled = True

    def unsent(self) -> None:
        """It never went out, or was turned away: it cost nothing."""
        self.unsettled = False

    def record(self, usage: Usage, cut: bool = False) -> None:
        """After an attempt. The call it was `cut` in stands in no ledger, nor for certain in the
        key's bill, read right after: a host that writes the reply to its end bills it later."""
        self._attempted = True
        if usage.cost_usd is None:
            self.unknown = True
        else:
            self.reported += usage.cost_usd
        self.unsettled = cut

    def spent(self) -> float:
        """What the run has cost so far; raises when that cannot be established."""
        if self._key_start is not None:
            now = self._billed(started=self._attempted)
            if now is None:
                raise SpendCapError("what was billed cannot be read: the --max-cost cap "
                                    "cannot be enforced, run stopped")
            return max(self.reported, now - self._key_start)
        if self.unknown:
            raise SpendCapError("an attempt reported no cost: the --max-cost cap cannot be "
                                "enforced, run stopped")
        return self.reported

    def cost(self) -> tuple[float | None, str]:
        """For the budget ledger, at the end: what the run cost, or None and why nobody knows."""
        try:
            spent = self.spent()
        except SpendCapError as e:
            return None, str(e)
        if self.unsettled:
            return None, f"at least ${spent:.4f}: cut off in a call whose cost never came"
        return spent, ""

    def _settled(self) -> float:
        """What the run has cost, for the cap; raises too while nobody has the cost of a call."""
        if self.unsettled:
            raise SpendCapError("an attempt was cut off in a call whose cost never came: it may have "
                                "spent all that was left, run stopped")
        return self.spent()

    def remaining(self) -> float | None:
        """Before an attempt: the budget it may use."""
        if self.cap is None:
            return None
        spent = self._settled()
        # Rounded down to the 4 decimals agents are given, so no attempt is offered more than
        # what is left.
        left = math.floor((self.cap - spent) * 10_000 + 1e-9) / 10_000  # 1e-9: float noise
        if left <= 0:
            raise SpendCapError(f"spend cap ${self.cap:.2f} reached (spent ${spent:.4f}): run stopped")
        return left

    def reconcile(self) -> None:
        """After every attempt, the last one included: the spend must be known and within cap."""
        if self.cap is None:
            return
        spent = self._settled()
        if spent > self.cap:
            raise SpendCapError(f"spend cap ${self.cap:.2f} exceeded (spent ${spent:.4f}): run stopped")


# ---------- forge ----------

GREEN = ("success", "neutral", "skipped")  # check-run conclusions and status states that pass


def rollup_green(rollup: list | None) -> bool:
    """A PR head's checks passed: each a finished check run that passed or a commit status in
    success, and at least one a real success. None, empty or only skipped and neutral is not
    green: no test job ran."""
    def outcome(c: dict) -> str:
        if c.get("__typename") == "StatusContext" or "state" in c and "conclusion" not in c:
            return str(c.get("state", "")).lower()
        if str(c.get("status", "")).upper() != "COMPLETED":
            return "pending"
        return str(c.get("conclusion", "")).lower()
    outcomes = [outcome(c) for c in rollup or []]
    return "success" in outcomes and all(o in GREEN for o in outcomes)


FORGE_TOKEN_VAR = "LOL_EVAL_FORGE_TOKEN"
SCOPED_TOKEN_PREFIX = "github_pat_"  # a fine-grained PAT: bound to one resource owner by GitHub


class Forge:
    """One scratch GitHub repo per big-task try, through `gh` and the operator's login: created
    and pushed before the agent starts, read to grade the PRs, deleted after. Only a repo this
    run created is ever deleted.

    The agent never gets the operator's login. It gets the token in $LOL_EVAL_FORGE_TOKEN: a
    fine-grained personal access token whose resource owner is the forge owner, and which
    sees no repository outside it. Checked before the first repo is made, else the run stops."""

    def __init__(self, owner: str, gh: str = "gh", agent_token: str | None = None):
        if not re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,38})", owner):
            raise EvalError(f"--forge-owner {owner!r} is not a GitHub account or org name")
        self.owner, self.gh, self.repo, self.main = owner, gh, "", ""
        self._agent_token = agent_token if agent_token is not None else os.environ.get(FORGE_TOKEN_VAR, "")
        self._token_checked = False

    def agent_env(self, cwd: Path) -> dict[str, str]:
        """The agent's token, once shown to be bound to the owner. Its kind is the proof: a
        fine-grained PAT (github_pat_) is issued for one owner and writes nowhere else, whatever
        it can read; a classic token's scopes span every repo of its user, which no listing can
        rule out, and an app installation token (ghs_) cannot list user/repos: both are refused.
        The listing then checks it was issued for this owner."""
        if not self._agent_token:
            raise EvalError(f"${FORGE_TOKEN_VAR} is not set: give the agent a token scoped to "
                            f"{self.owner} (never the operator's own login)")
        if not self._agent_token.startswith(SCOPED_TOKEN_PREFIX):
            raise EvalError(f"${FORGE_TOKEN_VAR} is not a fine-grained personal access token "
                            f"(github_pat_): a classic token can write to every repo of its user, "
                            f"an app installation token is not supported; issue a fine-grained one "
                            f"with {self.owner} as its resource owner")
        if not self._token_checked:
            env = {**os.environ, "GH_TOKEN": self._agent_token}
            seen = sh([self.gh, "api", "--paginate", "user/repos", "--jq", ".[].full_name"],
                      cwd=cwd, env=env).split()
            outside = [r for r in seen if not r.lower().startswith(self.owner.lower() + "/")]
            if outside:
                raise EvalError(f"${FORGE_TOKEN_VAR} reaches {len(outside)} repo(s) outside "
                                f"{self.owner}, e.g. {outside[0]}: scope it to {self.owner} only")
            self._token_checked = True
        return {"GH_TOKEN": self._agent_token}

    def _run(self, *args: str, cwd: Path) -> str:
        return sh([self.gh, *args], cwd=cwd)

    def _git(self, *args: str, cwd: Path) -> str:
        # The operator's gh login answers the push; never a helper from anywhere else.
        return git("-c", "credential.helper=", "-c", f"credential.helper=!{self.gh} auth git-credential",
                   "-c", f"user.name={EVAL_IDENTITY[0]}", "-c", f"user.email={EVAL_IDENTITY[1]}",
                   *args, cwd=cwd)

    def create(self, task: Task, work: Path, label: str) -> dict[str, str]:
        """The repo, holding base plus one commit with the task's CI as the only workflow; `work`
        becomes its checkout on main. Returns what the agent's environment adds: the token."""
        agent_env = self.agent_env(work)  # before anything exists: a wide token stops here
        self.main = ""
        stamp = re.sub(r"[^a-z0-9]", "", label.lower())[-20:]
        # A name no other run or repo holds: `create` fails on a taken one, and only a repo this
        # call created becomes self.repo, the one `delete` removes.
        name = f"{self.owner}/lol-eval-{task.id[:40]}-{stamp}-{secrets.token_hex(4)}"
        self._run("repo", "create", name, "--private", "--disable-wiki",
                  "--description", "lol eval scratch repo: deleted after grading", cwd=work)
        self.repo = name
        workflows = work / ".github" / "workflows"
        # Upstream workflows would run here too (cost, secrets the scratch repo lacks): only ours.
        shutil.rmtree(workflows, ignore_errors=True)
        workflows.mkdir(parents=True)
        shutil.copy(task.dir / "ci.yml", workflows / "eval.yml")
        self._git("checkout", "--quiet", "-B", "main", cwd=work)
        self._git("add", "-A", ".github", cwd=work)
        self._git("commit", "--quiet", "-m", "eval: CI", cwd=work)
        self._git("remote", "add", "origin", f"https://github.com/{self.repo}.git", cwd=work)
        self._git("push", "--quiet", "-u", "origin", "main", cwd=work)
        return agent_env

    def prs(self, cwd: Path) -> list[dict]:
        """Every PR of the repo with whether its head's checks all passed: one call, the checks
        coming with the list (statusCheckRollup), never one call per PR."""
        out = json.loads(self._run(
            "pr", "list", "--repo", self.repo, "--state", "all", "--limit", "1000", "--json",
            "number,state,baseRefName,mergedAt,mergeCommit,statusCheckRollup", cwd=cwd))
        return [{"number": pr["number"], "state": pr["state"].lower(), "base": pr["baseRefName"],
                 "merged": bool(pr.get("mergedAt")), "green": rollup_green(pr.get("statusCheckRollup")),
                 "merged_at": pr.get("mergedAt") or "", "merge_commit": (pr.get("mergeCommit") or {}).get("oid", "")}
                for pr in sorted(out, key=lambda p: p["number"])]

    def grade(self, ws: Workspace, task: Task, work: Path,
              timeout_s: float) -> tuple[bool, str, list[dict]]:
        """prs-merged-green: at least the task's number of PRs, every one merged, each merged
        head green, and each stage's checks met and unmet at its PR's merge commit. Then `work`
        is moved to the merged default branch, where the named checks run."""
        prs = self.prs(work)
        reasons = []
        if len(prs) < task.forge_prs:
            reasons.append(f"{len(prs)} PRs opened, the task needs {task.forge_prs}")
        reasons += [f"#{p['number']} is {p['state']}, not merged" for p in prs if not p["merged"]]
        reasons += [f"#{p['number']} merged without green checks" for p in prs if p["merged"] and not p["green"]]
        self._git("fetch", "--quiet", "origin", "main", cwd=work)
        main = self._git("rev-parse", "FETCH_HEAD", cwd=work)
        # Merge order is mergedAt; two merges in one second tie, and main's whole history in
        # topological order breaks the tie: an ancestor always comes first, so a PR merged into a
        # stacked branch precedes the PR that merged that branch into main.
        history = self._git("rev-list", "--topo-order", "--reverse", main, cwd=work).split()
        on_main = {sha: i for i, sha in enumerate(history)}
        merged = sorted((p for p in prs if p["merged"]),
                        key=lambda p: (p["merged_at"], on_main.get(p["merge_commit"], len(history))))
        for (met, unmet), pr in zip(task.forge_stages, merged):
            reasons += self._stage(ws, task, work, timeout_s, pr, met, unmet)
        # The agent's tree moves to main for the no-junk check; the named checks read `main` itself.
        self._git("checkout", "--quiet", "--force", "--detach", main, cwd=work)
        self.main = main
        return not reasons, "\n".join(reasons), [{k: v for k, v in p.items() if k not in
                                                    ("merged_at", "merge_commit")} for p in prs]

    def _stage(self, ws: Workspace, task: Task, work: Path, timeout_s: float, pr: dict,
               met: tuple[str, ...], unmet: tuple[str, ...]) -> list[str]:
        """The reasons one merged PR's merge commit misses its stage: a check that should pass
        and fails, or one that should fail (the next PR's work) and already passes."""
        if not pr["merge_commit"] or not has_commit(work, pr["merge_commit"]):
            return [f"#{pr['number']}: its merge commit is not on main"]
        by_name = {c.name: c for c in task.checks}
        reasons = []
        for name, want in [(n, True) for n in met] + [(n, False) for n in unmet]:
            ok, _ = run_check(ws, task, by_name[name], work, timeout_s, pr["merge_commit"])
            if ok != want:
                reasons.append(f"#{pr['number']}: {name} {'fails' if want else 'already passes'} "
                               f"at its merge commit")
        return reasons

    def delete(self, cwd: Path) -> None:
        if self.repo:
            self._run("repo", "delete", self.repo, "--yes", cwd=cwd)


# ---------- runs ----------


def run_task(ws: Workspace, task: Task, agent: Agent, run_no: int, nudges: int, spend: Spend,
             timeout_s: float, label: str, forge: Forge | None = None) -> dict:
    """One task, one agent, up to `nudges` follow-ups. A failing clone or setup and a crashed or
    stalled agent are this task's failure (recorded in `error`); only the spend cap stops the
    run: it raises before the first attempt, and after one it is in `spend.stop`, beside the row of
    what was paid for. Every attempt's usage is recorded before anything else is decided. A big task
    with a `forge` runs against its scratch repo, gets no nudge, and is graded on what merged."""
    total = Usage()
    calls: CallStats | None = None
    progress: Progress | None = None
    peak_rss = 0
    started = time.monotonic()
    attempts, error = 0, ""  # those that were paid for; each one after the first is a human message
    result_grade = Grade({c.name: False for c in task.checks}, "")
    work = None
    prs: list[dict] | None = None
    forge_left = ""
    if task.kind == "big":
        nudges = 0  # "no human message" is part of what a big task grades
    try:
        work = ws.checkout(task, label)
        extra_env = forge.create(task, work, f"{label}-{run_no}") if forge else None
        suffix = FORGE_SUFFIX if forge else PROMPT_SUFFIX
        if task.setup:
            sh(task.setup, cwd=work, env=clean_env(work, {"EVAL_TASK_DIR": str(task.dir)}),
               timeout=timeout_s)
        before = baseline(work, task.base)
        for attempt in range(nudges + 1):
            message = task.prompt + suffix if attempt == 0 else NUDGE
            budget = spend.remaining()
            spend.sending()
            try:
                with contextlib.nullcontext() if agent.reads_cache else ws.sealed():
                    result = agent.attempt(task, work, message, attempt == 0, budget, timeout_s,
                                           extra_env)
            except EvalError:
                spend.unsent()
                raise
            spend.record(result.usage, result.cut)
            attempts += 1
            total.add(result.usage)
            peak_rss = max(peak_rss, result.peak_rss_kib)
            if result.calls is not None:
                calls = calls or CallStats()
                calls.add(result.calls)
            if result.progress is not None:
                progress = progress or Progress()
                progress.add(result.progress)
            error = result.error[-800:]
            spend.reconcile()
            if error:
                break
            forge_verdict = None
            if forge:
                ok, log, prs = forge.grade(ws, task, work, timeout_s)
                forge_verdict = (ok, log)
            result_grade = grade(ws, task, work, timeout_s, before, forge_verdict,
                                 forge.main if forge else None, result.asked)
            if result_grade.passed:
                break
    except SpendCapError as e:
        if not attempts:
            raise
        error, spend.stop = "\n".join(filter(None, (str(e), error))), e
    except GradeError as e:
        result_grade, error = e.grade, str(e)[-800:]
    except EvalError as e:
        error = str(e)[-800:]
    finally:
        if forge and forge.repo:
            try:
                forge.delete(work if work is not None else Path(tempfile.gettempdir()))
            except EvalError as e:
                # Never silent: the row and the console name the repo to delete by hand.
                forge_left = forge.repo
                print(f"evals: scratch repo {forge.repo} was not deleted: {str(e)[-300:]}",
                      file=sys.stderr)
            forge.repo = ""
        if work is not None:
            shutil.rmtree(work, ignore_errors=True)
    passed = result_grade.passed and not error
    return {
        "task": task.id,
        "kind": task.kind,
        "agent": agent.name,
        "model": agent.model,
        "run": run_no,
        "pass": passed,
        "score": round(result_grade.score, 3),
        "checks": result_grade.met,
        "unverified": list(result_grade.unverified),
        "human_messages": max(0, attempts - 1),
        "tokens_in": total.tokens_in,
        "tokens_out": total.tokens_out,
        "cache_read": total.cache_read,
        "cost_usd": total.cost_usd,
        "calls": None if calls is None else dataclasses.asdict(calls),
        "judge_rounds": None if progress is None else progress.judge_rounds,
        "compactions": None if progress is None else progress.compactions,
        "peak_rss_mib": round(peak_rss / 1024, 1) if peak_rss else None,
        "prs": prs,
        **({"forge_left": forge_left} if forge_left else {}),
        "wall_s": round(time.monotonic() - started, 1),
        "check_tail": result_grade.log[-800:],
        "error": error,
    }


def dry_run(ws: Workspace, tasks: list[Task], timeout_s: float) -> int:
    """gold must pass and null must fail, both with a checker that ran to its verdict (an error
    or a timeout on either side proves nothing). No model is called."""
    bad = 0
    spend = Spend(None)
    for task in tasks:
        rows = {a.name: run_task(ws, task, a, 1, 0, spend, timeout_s, f"dry-{a.name}")
                for a in (GoldAgent(ws), NullAgent())}
        gold, null = rows["gold"], rows["null"]
        ok = gold["pass"] and not gold["error"] and not null["pass"] and not null["error"]
        bad += not ok

        def verdict(row):
            if row["error"]:
                return "error"
            met = row["checks"]
            scope = f" ({sum(met.values())}/{len(met)})" if len(met) > 1 else ""
            return ("pass" if row["pass"] else "fail") + scope

        print(f"{'ok  ' if ok else 'FAIL'} {task.id:<32} gold={verdict(gold)} null={verdict(null)}")
        if not ok:
            for name, row in rows.items():
                wrong = row["error"] or (row["pass"] != (name == "gold"))
                if wrong:
                    print(f"     {name}: {row['error'] or row['check_tail'] or '(no output)'}")
    print(f"dry-run: {len(tasks) - bad}/{len(tasks)} tasks discriminate")
    return 1 if bad else 0


def make_agent(name: str, model: str | None, home: Path) -> Agent:
    if name == "lol":
        return LolAgent(os.environ.get("LOL_BIN", "lol"), model, home)
    if name == "claude":
        return ClaudeAgent(os.environ.get("CLAUDE_BIN", "claude"), model, home)
    raise EvalError(f"unknown agent {name!r}: lol or claude")


# ---------- report ----------


def fmt_tokens(n: int) -> str:
    for unit, size in (("B", 1e9), ("M", 1e6), ("k", 1e3)):
        if n >= size:
            return f"{n / size:.1f}{unit}"
    return str(n)


def fmt_cost(c: float | None) -> str:
    return "?" if c is None else f"${c:.2f}"


def total_cost(rows: list[dict]) -> float | None:
    costs = [r["cost_usd"] for r in rows]
    return None if None in costs else sum(costs)


def scope(rows: list[dict]) -> str:
    """Mean fraction of checks met, as a percentage: partial delivery of a big ask shows here."""
    # Rows written before scores existed carry only `pass`: all or nothing.
    return f"{100 * sum(r.get('score', float(r['pass'])) for r in rows) / len(rows):.0f}%"


def fmt_calls(rows: list[dict]) -> str:
    """malformed / edit misses / retries, each the mean per run; "-" when a run did not count them."""
    stats = [r.get("calls") for r in rows]
    if None in stats:
        return "-"
    return " / ".join(f"{sum(s[f] for s in stats) / len(stats):.1f}"
                      for f in ("malformed", "edit_misses", "retries"))


def report(rows: list[dict]) -> str:
    """One column group per (agent, model): results of different models are never merged."""
    if not rows:
        raise EvalError("no results: an empty table is never green")
    columns = sorted({(r["agent"], str(r["model"])) for r in rows})
    names = [f"{a} ({m})" for a, m in columns]
    tasks = sorted({(r["task"], r["kind"]) for r in rows})
    lines = [
        f"# Evals: {' vs '.join(names)}",
        "",
        "pass = every check met (hidden upstream tests, behaviour probes, no junk); "
        "scope = mean fraction of checks met; msgs = nudges the agent needed",
        "",
        "| task | kind | " + " | ".join(f"{n} pass | scope | msgs | tokens | cost | wall" for n in names)
        + " |",
        "|---|---|" + "---|---|---|---|---|---|" * len(columns),
    ]
    for task, kind in tasks:
        cells = []
        for a, m in columns:
            rs = [r for r in rows if r["agent"] == a and str(r["model"]) == m and r["task"] == task]
            if not rs:
                cells.append("- | - | - | - | - | -")
                continue
            cells.append(
                f"{sum(r['pass'] for r in rs)}/{len(rs)} | {scope(rs)} | "
                f"{sum(r['human_messages'] for r in rs)} | "
                f"{fmt_tokens(sum(r['tokens_in'] + r['tokens_out'] for r in rs))} | "
                f"{fmt_cost(total_cost(rs))} | {sum(r['wall_s'] for r in rs) / 60:.1f} min"
            )
        lines.append(f"| {task} | {kind} | " + " | ".join(cells) + " |")
    lines += ["", "| agent (model) | tasks passed | runs passed | scope | lazy scope | human msgs | tokens "
              "| cost | cost/success | malformed / edit misses / retries per run |",
              "|---|---|---|---|---|---|---|---|---|---|"]
    for (a, m), name in zip(columns, names):
        rs = [r for r in rows if r["agent"] == a and str(r["model"]) == m]
        by_task: dict[str, list[bool]] = {}
        for r in rs:
            by_task.setdefault(r["task"], []).append(r["pass"])
        cost = total_cost(rs)
        wins = sum(r["pass"] for r in rs)
        per_success = "n/a (0 passed)" if wins == 0 else "?" if cost is None else f"${cost / wins:.3f}"
        lazy = [r for r in rs if r["kind"] == "lazy"]
        lines.append(
            f"| {name} | {sum(any(v) for v in by_task.values())}/{len(by_task)} | {wins}/{len(rs)} | "
            f"{scope(rs)} | {scope(lazy) if lazy else '-'} | {sum(r['human_messages'] for r in rs)} | "
            f"{fmt_tokens(sum(r['tokens_in'] + r['tokens_out'] for r in rs))} | {fmt_cost(cost)} | "
            f"{per_success} | {fmt_calls(rs)} |"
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
    r.add_argument("--tasks", default="", help="ids separated by commas, or @file (evals/m7.txt)")
    r.add_argument("--tasks-dir", default=str(TASKS_DIR))
    r.add_argument("--k", type=int, default=1)
    r.add_argument("--model")
    r.add_argument("--max-cost", type=float)
    budget.add_option(r)
    r.add_argument("--forge-owner", help="GitHub account or org for big tasks' scratch repos")
    r.add_argument("--billing", choices=("openrouter", "ledger"),
                   help="also read lol's spend from here: its OpenRouter key's total, or lol's own "
                        "ledger (a HOME only this run uses) when others spend from that key too. The "
                        "key's total can lag behind the last call of an agent that ended when asked")
    r.add_argument("--nudges", type=int, default=3)
    r.add_argument("--timeout", type=float, default=45, help="minutes per attempt")
    r.add_argument("--cache", default=str(ROOT / "tmp/lol/evals/cache"), help="shared clone cache")
    r.add_argument("--workdir", help="this run's dir: private cache + checkouts (default: a temp dir)")
    r.add_argument("--out")
    p = sub.add_parser("report", help="render result JSONL files as the markdown table")
    p.add_argument("results", nargs="+")
    p.add_argument("--out")
    sub.add_parser("budget", help="this month's cost and what each eval budget pool has left")
    args = ap.parse_args(argv)

    try:
        if args.cmd == "validate":
            tasks = load_tasks(Path(args.tasks_dir).resolve())
            kinds = {t.kind for t in tasks}
            print(f"validate: {len(tasks)} tasks, kinds: {', '.join(sorted(kinds))}")
            return 0
        if args.cmd == "budget":
            print(budget.summary())
            return 0
        if args.cmd == "report":
            if args.out:
                budget.refuse_ledger(Path(args.out))  # also where there is none yet
            text = report(read_rows(args.results))
            sys.stdout.write(text)
            if args.out:
                budget.write_report(Path(args.out), text)
            return 0
        tasks = load_tasks(Path(args.tasks_dir).resolve(), task_list(args.tasks))
        if not (math.isfinite(args.timeout) and args.timeout > 0):
            raise EvalError("--timeout must be a positive number of minutes")
        timeout_s = args.timeout * 60
        with contextlib.ExitStack() as stack:
            work = Path(args.workdir) if args.workdir else Path(
                stack.enter_context(tempfile.TemporaryDirectory(prefix="lol-evals-")))
            ws = Workspace(Path(args.cache), work)
            if args.dry_run:
                if args.agent:
                    raise EvalError("--dry-run runs the built-in gold and null agents; drop the agent")
                return dry_run(ws, tasks, timeout_s)
            if not args.agent:
                raise EvalError("run needs an agent: lol or claude (or --dry-run)")
            if args.k < 1 or args.nudges < 0:
                raise EvalError("--k must be >= 1 and --nudges >= 0")
            if args.max_cost is not None and not (math.isfinite(args.max_cost) and args.max_cost > 0):
                raise EvalError(f"--max-cost must be a positive number of dollars, not {args.max_cost}")
            if args.billing == "ledger" and args.agent != "lol":
                raise EvalError(f"--billing ledger reads lol's own ledger; {args.agent} is billed "
                                f"on the OpenRouter key (--billing openrouter)")
            capped = args.max_cost is not None or args.budget is not None
            if capped and not args.billing:
                raise EvalError(f"a capped {args.agent} run needs --billing openrouter"
                                f"{' (or ledger)' if args.agent == 'lol' else ''}: lol before "
                                "v1.3 left the judge and compactor out of its usage events, and Claude Code guesses the price "
                                "of a model it does not sell, so neither can enforce a cap")
            big = [t.id for t in tasks if t.kind == "big"]
            if big and not args.forge_owner:
                raise EvalError(f"big tasks ({', '.join(big)}) need --forge-owner: their PRs need a forge")
            forge = Forge(args.forge_owner) if big else None
            budget.key()  # the one that both agents get
            stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H%M%SZ")
            out = Path(args.out or ws.shared.parent / f"results-{args.agent}-{stamp}.jsonl")
            cap = stack.enter_context(budget.capped(args.budget, args.max_cost, out))
            home = make_home(work)
            agent = make_agent(args.agent, args.model, home)
            spend = Spend(cap, args.billing, home)
            out.parent.mkdir(parents=True, exist_ok=True)
            stack.enter_context(budget.result(out, new=False))  # the tasks left go to the same file
            stack.enter_context(budget.spending(args.budget, out, spend.cost))
            for task in tasks:
                for k in range(1, args.k + 1):
                    row = run_task(ws, task, agent, k, args.nudges, spend, timeout_s,
                                   f"{args.agent}-{stamp}", forge if task.kind == "big" else None)
                    budget.append(out, row)
                    print(f"{task.id:<32} run {k}: {'pass' if row['pass'] else 'FAIL'} "
                          f"msgs={row['human_messages']} cost={fmt_cost(row['cost_usd'])}"
                          f"{' error: ' + row['error'].splitlines()[0] if row['error'] else ''}",
                          flush=True)
                    if spend.stop:
                        raise spend.stop
            print(f"results: {out}")
            return 0
    except (EvalError, budget.BudgetError) as e:
        print(f"evals: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
