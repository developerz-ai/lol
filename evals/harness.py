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

`"repo": "fixture"` names no upstream: the repo is built from the task's own `base/` tree, and
gold is `base/` with `gold/` laid over it. Both commits have a fixed author and date, so the shas
in task.json pin the files. For asks no public commit answers; such a task may carry a `rubric.md`
(yes/no criteria, graded by hand, blind to the version) next to its checks.

Two tracks. Precise tasks (bugfix, feature, refactor, test, docs) carry an issue-style prompt
and one `check`. Lazy tasks carry the one-line ask a busy dev actually types ("make it support
async") and `checks`: at least 3 named hidden checks (upstream tests the agent never saw,
behaviour probes such as running the CLI or mypy, the existing suite) plus the built-in no-junk
check (no scratch, build output, caches, worktrees or secrets added, .gitignore respected). A
task passes when every check is met; `score` is the fraction met, because partial delivery of a
big ask is the failure that matters.

Human messages: when the agent stops and the checker fails, the runner sends one neutral nudge
("not done, continue") and counts it, up to --nudges. Same rule for every agent.

--dry-run runs no model. Per task it applies two built-in agents: `gold` (the upstream diff)
must pass and `null` (no change) must fail. That proves the clone, the hidden-file overlay and
the checker discriminate before anyone spends a token.

Spend: --max-cost is a hard cap across the whole run. Each attempt gets the remaining budget
(lol --max-cost, claude --max-budget-usd); the runner stops before an attempt when the cap is
spent, reconciles after every attempt (the last included), and stops when the spend is unknown.
lol's `usage` events leave out its judge and compactor (contracts § 6), so their sum, the cost in
the report, is a lower bound: a capped lol run needs --billing openrouter, which reads the paying
key instead, and stops when that reading fails. A crashed or timed-out attempt is still charged.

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
import json
import math
import os
import re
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

ROOT = Path(__file__).resolve().parent.parent
TASKS_DIR = Path(__file__).resolve().parent / "tasks"
FIXTURE = "fixture"  # task.repo: built from the task's own base/ and gold/ trees
KINDS = ("bugfix", "feature", "refactor", "test", "docs", "lazy")
TASK_FIELDS = {
    "id": str,
    "kind": str,
    "repo": str,
    "base": str,
    "gold": str,
    "hidden": list,
    "setup": str,
}
NO_JUNK = "no-junk"  # the built-in check every lazy task gets
CHECK_NAME = re.compile(r"^[a-z0-9][a-z0-9-]*$")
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
class Check:
    """One graded requirement. `run` is a shell command in a graded copy (exit 0 = met); None
    is the built-in no-junk check, run against the agent's own tree."""

    name: str
    run: str | None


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


def load_task(path: Path) -> Task:
    try:
        raw = json.loads((path / "task.json").read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise EvalError(f"{path.name}: task.json: {e}") from e
    for field, kind in TASK_FIELDS.items():
        if not isinstance(raw.get(field), kind):
            raise EvalError(f"{path.name}: task.json needs {field} ({kind.__name__})")
    unknown = set(raw) - set(TASK_FIELDS) - {"notes", "check", "checks"}
    if unknown:
        raise EvalError(f"{path.name}: unknown fields {sorted(unknown)}")
    if raw["id"] != path.name:
        raise EvalError(f"{path.name}: id {raw['id']!r} differs from its directory")
    if raw["kind"] not in KINDS:
        raise EvalError(f"{path.name}: kind must be one of {KINDS}")
    for sha in ("base", "gold"):
        if not SHA.match(raw[sha]):
            raise EvalError(f"{path.name}: {sha} must be a full 40-char commit sha")
    if not raw["hidden"] and raw["kind"] not in ("docs", "test", "lazy"):
        raise EvalError(f"{path.name}: a {raw['kind']} task needs hidden tests")
    checks = load_checks(path.name, raw)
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
    )


def load_checks(name: str, raw: dict) -> tuple[Check, ...]:
    """`check` (one command) for a precise task; `checks` ([{name, run}], at least 3, plus the
    built-in no-junk) for a lazy one, whose score is the fraction met."""
    if raw["kind"] != "lazy":
        if "checks" in raw or not isinstance(raw.get("check"), str):
            raise EvalError(f"{name}: task.json needs check (str)")
        return (Check("check", raw["check"]),)
    if "check" in raw or not isinstance(raw.get("checks"), list) or len(raw["checks"]) < 3:
        raise EvalError(f"{name}: a lazy task needs checks: at least 3 [{{name, run}}]")
    checks = []
    for c in raw["checks"]:
        if (not isinstance(c, dict) or set(c) != {"name", "run"}
                or not isinstance(c["name"], str) or not isinstance(c["run"], str)
                or not CHECK_NAME.match(c["name"]) or c["name"] == NO_JUNK
                or not c["run"].strip()):
            raise EvalError(f"{name}: each check is {{name: lower-kebab, run: a non-blank command}}; "
                            f"{NO_JUNK!r} is built in")
        checks.append(Check(c["name"], c["run"]))
    if len({c.name for c in checks}) != len(checks):
        raise EvalError(f"{name}: check names must be unique")
    return (*checks, Check(NO_JUNK, None))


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


@dataclasses.dataclass
class Ran:
    """A finished command. stdout is a file (bounded memory however much it printed)."""

    returncode: int | None  # None: killed at the timeout or the output limit
    stdout: "tempfile._TemporaryFileWrapper"
    err_tail: str
    over_limit: bool = False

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


def run_cmd(cmd, cwd: Path, env=None, timeout: float | None = None) -> Ran:
    """Runs a command (list, or str through bash) in a new session with stdout and stderr in
    temp files: no pipe a stray grandchild can hold open, no output held in memory, at most
    MAX_SPOOL bytes on disk. The leader is waited for without being reaped, the tree is killed,
    and only then is the leader reaped."""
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
        try:
            while True:
                info = os.waitid(os.P_PID, proc.pid, os.WEXITED | os.WNOWAIT | os.WNOHANG)
                if info is not None:
                    finished = True
                    break
                if os.fstat(out.fileno()).st_size + os.fstat(err.fileno()).st_size > MAX_SPOOL:
                    over = True
                    break
                if deadline is not None and time.monotonic() >= deadline:
                    break
                time.sleep(0.02)
        finally:
            kill_tree(proc.pid)
            code = proc.wait()
        # Measured again once everything is dead: a command can exit between two polls.
        over = over or os.fstat(out.fileno()).st_size + os.fstat(err.fileno()).st_size > MAX_SPOOL
        err.seek(0, os.SEEK_END)
        err.seek(max(0, err.tell() - TAIL))
        return Ran(code if finished else None, out, err.read().decode(errors="replace"), over)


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
    for name in ("base", "gold"):
        root = task.dir / name
        for f in sorted(p for p in root.rglob("*") if p.is_file() and "__pycache__" not in p.parts):
            mode = "755" if f.stat().st_mode & 0o100 else "644"  # git records the owner's x bit
            h.update(f"{name}/{f.relative_to(root).as_posix()}\0{mode}\0".encode())
            h.update(f.read_bytes() + b"\0")
    return h.hexdigest()[:16]


def build_fixture(task: Task, dest: Path) -> None:
    """A bare repo at `dest` with the task's two commits. Deterministic, so a changed file shows
    up as a sha that no longer matches task.json."""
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
        for name in ("base", "gold"):
            if not (task.dir / name).is_dir():
                raise EvalError(f"{task.id}: a fixture task needs {name}/")
            # copy, not copy2: with the old mtimes kept, git's index can take a same-size edit
            # for an unchanged file.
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


def run_check(ws: Workspace, task: Task, check: Check, work: Path, timeout_s: float) -> tuple[bool, str]:
    """Copies the agent's tree, overlays the hidden files from gold, runs one check command.
    A check that cannot reach a verdict raises: that is an error, not a verdict."""
    graded = work.parent / f"{task.id}.graded"
    try:
        if graded.exists():
            shutil.rmtree(graded)
        shutil.copytree(work, graded, symlinks=True)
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


def grade(ws: Workspace, task: Task, work: Path, timeout_s: float, before: Baseline) -> Grade:
    """Every check of the task, each in a fresh graded copy (one check cannot disturb
    another); the built-in no-junk check reads the agent's own tree. A check that errors does
    not cost the others their verdicts: all run, then GradeError carries the partial grade."""
    met, logs, unverified, reasons = {}, [], [], []
    for check in task.checks:
        try:
            if check.run is None:
                found = junk(work, task.base, before)
                met[check.name] = not found
                logs += [f"[{check.name}] {f}" for f in found]
            else:
                ok, log = run_check(ws, task, check, work, timeout_s)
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
class Attempt:
    usage: Usage
    error: str = ""  # set: the agent crashed, stalled or timed out; the task fails
    calls: CallStats | None = None  # None: the agent does not report its calls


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
                timeout_s: float) -> Attempt:
        """Never raises for the agent's own failure: what it spent must still be counted."""
        raise NotImplementedError


def agent_env(work: Path) -> dict[str, str]:
    env = dict(os.environ)  # the agent needs its provider credentials
    env["EVAL_WORK"] = str(work)
    return env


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
        with run_cmd(cmd + [message], cwd=work, env=agent_env(work), timeout=timeout_s) as r:
            usage, exit_code, calls = parse_lol_events(r.out_lines())
            if r.over_limit:
                return Attempt(usage, f"lol wrote over {MAX_SPOOL >> 20} MiB", calls)
            if r.returncode is None:
                return Attempt(usage, f"lol timed out after {timeout_s:.0f} s", calls)
            # 0 done · 1 stopped with a reason · 3 budget exhausted (docs/idea/01-cli.md); anything
            # else (2 config error, a signal) is a crash, whatever events came before it.
            if r.returncode not in (0, 1, 3):
                return Attempt(usage, f"lol exited {r.returncode}\n{r.err_tail}", calls)
            if exit_code is None:
                return Attempt(usage, f"lol exited {r.returncode} with no done event\n{r.err_tail}", calls)
            return Attempt(usage, calls=calls)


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
        elif self.session is None:
            return Attempt(Usage(), "no claude session to resume")
        else:
            cmd += ["--resume", self.session]
        with run_cmd(cmd + [message], cwd=work, env=agent_env(work), timeout=timeout_s) as r:
            usage, self.session = parse_claude_result(r.out_tail())
            if r.returncode is None:
                return Attempt(usage, f"claude timed out after {timeout_s:.0f} s")
            if self.session is None:
                return Attempt(usage, f"claude exited {r.returncode} with no result\n{r.err_tail}")
            return Attempt(usage)


class GoldAgent(Agent):
    """Applies the upstream change: the checker must pass."""

    name = "gold"
    reads_cache = True

    def __init__(self, ws: Workspace):
        self.ws = ws

    def attempt(self, task, work, message, first, budget, timeout_s):
        diff = self.ws.gold_diff(task)
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", "-"], cwd=work, input=diff.encode(),
                           capture_output=True, check=False)
        if r.returncode != 0:
            return Attempt(Usage(), f"gold diff does not apply: {r.stderr.decode()[-1000:]}")
        return Attempt(Usage())


class NullAgent(Agent):
    """Changes nothing: the checker must fail."""

    name = "null"

    def attempt(self, task, work, message, first, budget, timeout_s):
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

    def __init__(self, cap: float | None, billing: str | None = None):
        if cap is not None and not (math.isfinite(cap) and cap > 0):
            raise EvalError(f"--max-cost must be a positive number of dollars, not {cap}")
        if billing not in (None, "openrouter", "ledger"):
            raise EvalError(f"unknown billing source {billing!r}")
        self.cap = cap
        self.billing = billing
        self.reported = 0.0
        self.unknown = False  # some attempt's cost was not reported
        self._attempted = False  # an attempt ran: from then on its costs must be in the ledger
        self._key_start = None
        if billing:
            self._key_start = self._billed(started=False)
            if self._key_start is None:
                raise SpendCapError(f"--billing {billing}: the usage cannot be read")

    def _billed(self, started: bool = True) -> float | None:
        return self._ledger_usage(started) if self.billing == "ledger" else self._key_usage()

    @staticmethod
    def _ledger_usage(started: bool) -> float | None:
        """Every call in ~/.lol/lol.db; None when it cannot be read or one has no cost."""
        db = Path(os.environ.get("HOME", "")) / ".lol" / "lol.db"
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
                    usage = float(json.load(resp)["data"]["usage"])
                    if not (math.isfinite(usage) and usage >= 0):  # max() would drop a NaN
                        raise ValueError(f"usage is {usage}")
                    return usage
            except (OSError, ValueError, KeyError, TypeError) as e:
                error = e
                time.sleep(2 * (attempt + 1))
        print(f"evals: could not read OpenRouter key usage ({error})", file=sys.stderr)
        return None

    def record(self, usage: Usage) -> None:
        self._attempted = True
        if usage.cost_usd is None:
            self.unknown = True
        else:
            self.reported += usage.cost_usd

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

    def remaining(self) -> float | None:
        """Before an attempt: the budget it may use."""
        if self.cap is None:
            return None
        spent = self.spent()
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
        spent = self.spent()
        if spent > self.cap:
            raise SpendCapError(f"spend cap ${self.cap:.2f} exceeded (spent ${spent:.4f}): run stopped")


# ---------- runs ----------


def run_task(ws: Workspace, task: Task, agent: Agent, run_no: int, nudges: int, spend: Spend,
             timeout_s: float, label: str) -> dict:
    """One task, one agent, up to `nudges` follow-ups. A failing clone or setup and a crashed or
    stalled agent are this task's failure (recorded in `error`); only the spend cap stops the
    run. Every attempt's usage is recorded before anything else is decided."""
    total = Usage()
    calls: CallStats | None = None
    started = time.monotonic()
    human, error = 0, ""
    result_grade = Grade({c.name: False for c in task.checks}, "")
    work = None
    try:
        work = ws.checkout(task, label)
        if task.setup:
            sh(task.setup, cwd=work, env=clean_env(work, {"EVAL_TASK_DIR": str(task.dir)}),
               timeout=timeout_s)
        before = baseline(work, task.base)
        for attempt in range(nudges + 1):
            message = task.prompt + PROMPT_SUFFIX if attempt == 0 else NUDGE
            budget = spend.remaining()
            with contextlib.nullcontext() if agent.reads_cache else ws.sealed():
                result = agent.attempt(task, work, message, attempt == 0, budget, timeout_s)
            spend.record(result.usage)
            total.add(result.usage)
            if result.calls is not None:
                calls = calls or CallStats()
                calls.add(result.calls)
            spend.reconcile()
            if result.error:
                error = result.error[-800:]
                break
            result_grade = grade(ws, task, work, timeout_s, before)
            if result_grade.passed:
                break
            if attempt < nudges:
                human += 1
    except SpendCapError:
        raise
    except GradeError as e:
        result_grade, error = e.grade, str(e)[-800:]
    except EvalError as e:
        error = str(e)[-800:]
    finally:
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
        "human_messages": human,
        "tokens_in": total.tokens_in,
        "tokens_out": total.tokens_out,
        "cache_read": total.cache_read,
        "cost_usd": total.cost_usd,
        "calls": None if calls is None else dataclasses.asdict(calls),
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


def make_agent(name: str, model: str | None) -> Agent:
    if name == "lol":
        return LolAgent(os.environ.get("LOL_BIN", "lol"), model)
    if name == "claude":
        return ClaudeAgent(os.environ.get("CLAUDE_BIN", "claude"), model)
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
    r.add_argument("--tasks", default="")
    r.add_argument("--tasks-dir", default=str(TASKS_DIR))
    r.add_argument("--k", type=int, default=1)
    r.add_argument("--model")
    r.add_argument("--max-cost", type=float)
    r.add_argument("--billing", choices=("openrouter", "ledger"),
                   help="also read lol's spend from here: its OpenRouter key's total, or lol's own "
                        "ledger (a HOME only this run uses) when others spend from that key too")
    r.add_argument("--nudges", type=int, default=3)
    r.add_argument("--timeout", type=float, default=45, help="minutes per attempt")
    r.add_argument("--cache", default=str(ROOT / "tmp/lol/evals/cache"), help="shared clone cache")
    r.add_argument("--workdir", help="this run's dir: private cache + checkouts (default: a temp dir)")
    r.add_argument("--out")
    p = sub.add_parser("report", help="render result JSONL files as the markdown table")
    p.add_argument("results", nargs="+")
    p.add_argument("--out")
    args = ap.parse_args(argv)

    try:
        if args.cmd == "validate":
            tasks = load_tasks(Path(args.tasks_dir).resolve())
            kinds = {t.kind for t in tasks}
            print(f"validate: {len(tasks)} tasks, kinds: {', '.join(sorted(kinds))}")
            return 0
        if args.cmd == "report":
            text = report(read_rows(args.results))
            if args.out:
                Path(args.out).write_text(text)
            sys.stdout.write(text)
            return 0
        tasks = load_tasks(Path(args.tasks_dir).resolve(), [t for t in args.tasks.split(",") if t])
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
            agent = make_agent(args.agent, args.model)
            if args.billing and args.agent != "lol":
                raise EvalError(f"--billing {args.billing} reads what lol spends; "
                                f"{args.agent} is billed elsewhere")
            spend = Spend(args.max_cost, args.billing)
            if args.agent == "lol" and args.max_cost is not None and not args.billing:
                raise EvalError("a capped lol run needs --billing openrouter (or ledger): lol's usage events "
                                "leave out the judge and compactor, so they cannot enforce a cap")
            stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H%M%SZ")
            out = Path(args.out or ws.shared.parent / f"results-{args.agent}-{stamp}.jsonl")
            out.parent.mkdir(parents=True, exist_ok=True)
            with out.open("a") as f:
                for task in tasks:
                    for k in range(1, args.k + 1):
                        row = run_task(ws, task, agent, k, args.nudges, spend, timeout_s,
                                       f"{args.agent}-{stamp}")
                        f.write(json.dumps(row) + "\n")
                        f.flush()
                        print(f"{task.id:<32} run {k}: {'pass' if row['pass'] else 'FAIL'} "
                              f"msgs={row['human_messages']} cost={fmt_cost(row['cost_usd'])}"
                              f"{' error: ' + row['error'].splitlines()[0] if row['error'] else ''}",
                              flush=True)
            print(f"results: {out}")
            return 0
    except EvalError as e:
        print(f"evals: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
