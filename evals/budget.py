"""The eval budget ledger: what was set aside for paid eval runs, and what they spent.

evals/results/budget.jsonl, one JSON object per line:
  {"t": "allocate", "pool": "m7", "usd": 20, "plan": "2026/12/18/101", "at": "2026-12-18"}
  {"t": "allocate", "pool": "month", "usd": 10, "per_run": 2, "plan": "…", "at": "…"}
  {"t": "spend", "pool": "m7", "usd": 1.234, "run": "evals/results/….jsonl", "at": "…"}

A paid run names its pool (`--budget m7`). Before it starts, the ledger gives what is left of
that pool and the run takes that as its --max-cost (or its own --max-cost when that is lower); a
pool with nothing left, or with a spend nobody could measure, refuses the run. Why: the plan's
money is spent by many runs on many days, and a cap per run alone lets them add up past it.

A run's row stands in the ledger before its first call goes out (`spending`), with `usd` null: not
measured. Its cost is written over the null at the end, also when the run stopped on an error or a
signal ended it. The null stays when the cost of a call never came, and when the run was killed
outright (SIGKILL, a power cut): that pool refuses runs until someone writes in what it cost. Why:
a zero, or no row, offers the next run money that is gone. `run` is the raw result (.jsonl) the
row paid for, and nothing else says so: a note may name a file whose cost is not in the row.

What no plan set money aside for is paid by the month (`--budget month`): each calendar month (UTC)
has a pool of its own, YYYY-MM, and all of them draw on the one `month` allocation, so the sum is
there again on the 1st and nobody has to allocate it. `per_run` is the most one run may take. A
plan's pool is counted by itself: its money is set aside beside the month's.

A paid run holds the ledger (`hold`, an exclusive flock on the file) from its check to its record:
two runs that both read $5 left would each get a $5 cap, so a second run in this checkout refuses
while one is on. Another checkout has a ledger of its own, and knows of this one's runs once their
rows are merged.
"""

from __future__ import annotations

import argparse
import contextlib
import datetime as dt
import fcntl
import json
import math
import os
import re
import signal
import threading
import urllib.error
from collections.abc import Callable, Iterator
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LEDGER = ROOT / "evals" / "results" / "budget.jsonl"
KINDS = ("allocate", "spend")
MONTH = "month"  # the allocation every month's pool draws on
A_MONTH = re.compile(r"\d{4}-\d{2}")


class BudgetError(Exception):
    """The ledger is unreadable, the pool is unknown or spent, or a spend was never measured."""


def month() -> str:
    """The pool of the month it is now."""
    return dt.datetime.now(dt.timezone.utc).strftime("%Y-%m")


def add_option(parser: argparse.ArgumentParser) -> None:
    """--budget POOL, the same in every suite."""
    def pool(name: str) -> str:
        if name == MONTH:
            return month()  # fixed here: a run past midnight is recorded where its cap came from
        if A_MONTH.fullmatch(name):
            raise argparse.ArgumentTypeError(f"say --budget {MONTH}: a run spends the money of the "
                                             "month it is, never another's")
        return name

    parser.add_argument("--budget", metavar="POOL", type=pool,
                        help="take the cap from this pool of evals/results/budget.jsonl (what it has "
                             "left, or --max-cost when lower; `month`: this month's) and record the "
                             "run's spend there")


def _usd(value, where: str, allow_none: bool) -> float | None:
    if value is None and allow_none:
        return None
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) \
            or value < 0:
        raise BudgetError(f"{where}: usd must be a non-negative number, not {value!r}")
    return float(value)


def read(path: Path | None = None) -> list[dict]:
    """Every row, validated: a ledger that cannot be read is no ledger, so it refuses runs."""
    path = path or LEDGER
    if not path.exists():
        return []
    rows = []
    for i, line in enumerate(path.read_text().splitlines(), 1):
        if not line.strip():
            continue
        where = f"{path.name}:{i}"
        try:
            row = json.loads(line)
        except json.JSONDecodeError as e:
            raise BudgetError(f"{where}: {e}") from e
        if not isinstance(row, dict) or row.get("t") not in KINDS \
                or not isinstance(row.get("pool"), str) or not row["pool"]:
            raise BudgetError(f"{where}: each row is {{t: allocate|spend, pool, usd, …}}")
        if row["t"] == "spend" and row["pool"] == MONTH:
            raise BudgetError(f"{where}: a spend stands under the month it was made in, YYYY-MM")
        if row["t"] == "spend" and not (isinstance(row.get("run"), str) and row["run"]):
            raise BudgetError(f"{where}: a spend names the result it paid for in `run`")
        # A spend of null is a run whose cost could not be measured: it stays in the ledger,
        # and the pool refuses runs until someone writes down what it cost.
        row["usd"] = _usd(row.get("usd"), where, allow_none=row["t"] == "spend")
        if "per_run" in row:
            row["per_run"] = _usd(row["per_run"], where, allow_none=False)
        rows.append(row)
    return rows


def status(pool: str, path: Path | None = None) -> tuple[float, float, list[str], float | None]:
    """(allocated, the measured spends' sum, the runs nobody measured, the most one run may take) of
    one pool; the last is None when the pool names no such limit."""
    path = path or LEDGER
    rows = read(path)
    source = MONTH if A_MONTH.fullmatch(pool) else pool
    allocations = [r for r in rows if r["t"] == "allocate" and r["pool"] == source]
    if not allocations:
        known = sorted({r["pool"] for r in rows if r["t"] == "allocate"})
        raise BudgetError(f"no allocation for pool {pool!r} (pools: {', '.join(known) or 'none'})")
    spends = [r for r in rows if r["t"] == "spend" and r["pool"] == pool]
    return (sum(r["usd"] for r in allocations), sum(r["usd"] or 0.0 for r in spends),
            [r["run"] for r in spends if r["usd"] is None],
            min((r["per_run"] for r in allocations if "per_run" in r), default=None))


@contextlib.contextmanager
def hold(path: Path | None = None) -> Iterator[None]:
    """The ledger for one paid run, from check to record: released when the block exits, by the
    kernel if the process dies. Another run holding it is refused, never waited for."""
    path = path or LEDGER
    try:
        lock = path.open()
    except FileNotFoundError:
        yield  # no ledger, no pool: check refuses the run
        return
    with lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise BudgetError(f"another paid run holds {path.name}: one budgeted run at a time, "
                              "so two never share what is left") from None
        yield


def check(pool: str, asked: float | None, path: Path | None = None) -> float:
    """Before a paid run: the cap it may use, never more than the pool has left or gives one run."""
    path = path or LEDGER
    asked = _usd(asked, "--max-cost", allow_none=True)
    allocated, spent, unmeasured, per_run = status(pool, path)
    left = math.floor((allocated - spent) * 10_000 + 1e-9) / 10_000  # as Spend offers it
    if left <= 0:
        raise BudgetError(f"pool {pool!r} is spent: ${spent:.4f} of ${allocated:.2f}")
    if unmeasured:
        raise BudgetError(f"pool {pool!r} has a spend that was never measured "
                          f"({', '.join(unmeasured)}): write its cost into {path.name} before "
                          "another run")
    return min(cap for cap in (left, per_run, asked) if cap is not None)


@contextlib.contextmanager
def _ended_as_by_ctrl_c() -> Iterator[None]:
    """SIGTERM and SIGHUP raise in the block, as Ctrl-C does: the run ends its children and records
    its spend, then exits with 128 + the signal. Only the first one raises: `timeout` and a terminal
    that closes send two, and the second would cut the record short."""
    if threading.current_thread() is not threading.main_thread():
        yield  # only the main thread may set a handler
        return

    def end(number, frame):
        for each in before:
            signal.signal(each, lambda *_: None)  # not SIG_IGN: a child would inherit it
        raise SystemExit(128 + number)

    # An ignored one stays ignored (nohup); None is a handler that could not be put back.
    before = {each: handler for each in (signal.SIGTERM, signal.SIGHUP)
              if (handler := signal.getsignal(each)) not in (signal.SIG_IGN, None)}
    try:
        for each in before:
            signal.signal(each, end)
        yield
    finally:
        for each, handler in before.items():
            signal.signal(each, handler)


def refuse_ledger(*files: Path) -> None:
    """None of the files about to be written may be a ledger: opening it as a result erases or
    garbles every allocation and spend. By its name too: another checkout's is one as well."""
    for file in files:
        if file.resolve().name == LEDGER.name or (
                file.exists() and LEDGER.exists() and file.samefile(LEDGER)):
            raise BudgetError(f"{file} is an eval budget ledger, never a result: name another --out")


@contextlib.contextmanager
def capped(pool: str | None, asked: float | None, *files: Path) -> Iterator[float | None]:
    """The cap of a paid run that writes `files`: from its pool, with the ledger held until the block
    exits and a signal that ends the run raised in it, so its `spending` belongs inside. Without a
    pool it is the --max-cost it asked for."""
    refuse_ledger(*files)
    if pool is None:
        yield asked
        return
    with hold(), _ended_as_by_ctrl_c():
        cap = check(pool, asked)
        print(f"budget {pool}: this run may spend ${cap:.4f}", flush=True)
        yield cap


def proof(out: Path) -> str:
    """How a spend row names a run's result file."""
    try:
        return str(out.resolve().relative_to(ROOT))
    except ValueError:
        return out.name  # outside the repo: a path of this machine says nothing in the ledger


def cost_nothing(error: Exception) -> bool:
    """A failed request that cost nothing for certain: turned away for its key, its credit or its
    model (401, 402, 404), or never sent whole (urllib's URLError; what is lost after that is raised
    as it is). Any other may be billed: a reply that was refused, cut off, or lost on the way."""
    if isinstance(error, urllib.error.HTTPError):
        return error.code in (401, 402, 404)
    return isinstance(error, urllib.error.URLError)


def _append(row: dict, path: Path) -> None:
    """A line of its own, also behind one that was written in by hand without its newline."""
    text = path.read_bytes() if path.exists() else b""
    with path.open("ab") as f:
        f.write((b"\n" if text and not text.endswith(b"\n") else b"") + json.dumps(row).encode() + b"\n")
        f.flush()
        os.fsync(f.fileno())  # a power cut must not take back what a run is about to spend


def record(pool: str, usd: float | None, run: str, path: Path | None = None) -> dict:
    """Appends a spend (None: not measured)."""
    row = {"t": "spend", "pool": pool, "usd": None if usd is None else round(usd, 6), "run": run,
           "at": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}
    _append(row, path or LEDGER)
    return row


@contextlib.contextmanager
def spending(pool: str | None, out: Path, cost: Callable[[], tuple[float | None, str]]) -> Iterator[None]:
    """The part of a paid run that calls a model: its row stands before the block with null, and gets
    after it what `cost` says, (USD or None when nobody knows, a note). Without a pool: nothing."""
    if pool is None:
        yield
        return
    row = record(pool, None, proof(out))
    try:
        yield
    finally:
        usd, note = cost()  # raises: the null stays
        settled = row | {"usd": None if usd is None else round(usd, 6)} | ({"note": note} if note else {})
        old, text = json.dumps(row).encode(), LEDGER.read_bytes()
        if (at := text.rfind(old)) < 0:  # the file was put back meanwhile
            _append(settled, LEDGER)
        else:  # one write: killed before the cut, the file ends in a blank line, never half a row
            with LEDGER.open("r+b") as f:
                f.seek(at)
                f.write(json.dumps(settled).encode() + text[at + len(old):])
                f.truncate()
        print(f"budget {pool}: this run spent " + (
            f"${usd:.4f}" if usd is not None else f"an unknown amount ({note}): the pool refuses runs "
            "until it is written in"), flush=True)


def summary(path: Path | None = None) -> str:
    """One line per pool: allocated, spent, left. This month's is the first."""
    path = path or LEDGER
    now = month()
    pools = {now if r["pool"] == MONTH else r["pool"] for r in read(path)}
    if not pools:
        return f"{path.name}: no pools"
    lines = []
    for pool in sorted(pools, key=lambda p: (p != now, p)):
        name = f"{pool}, this month" if pool == now else pool
        try:
            allocated, spent, unmeasured, per_run = status(pool, path)
        except BudgetError as e:
            lines.append(f"{name}: {e}")
            continue
        if unmeasured:
            lines.append(f"{name}: ${allocated:.2f} allocated, at least ${spent:.4f} spent, "
                         f"{len(unmeasured)} spend(s) not measured: refuses runs")
        else:
            lines.append(f"{name}: ${allocated:.2f} allocated, ${spent:.4f} spent, "
                         f"${max(0.0, allocated - spent):.4f} left"
                         + (f", at most ${per_run:.2f} a run" if per_run is not None else ""))
    return "\n".join(lines)
