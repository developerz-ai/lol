"""The eval budget ledger: what each plan set aside for paid eval runs, and what they spent.

evals/results/budget.jsonl, one JSON object per line, append-only:
  {"t": "allocate", "pool": "m7", "usd": 20, "plan": "2026/12/18/101", "at": "2026-12-18"}
  {"t": "spend", "pool": "m7", "usd": 1.234, "run": "evals/results/….jsonl", "at": "…"}

A paid run names its pool (`--budget m7`). Before it starts, the ledger gives what is left of
that pool and the run takes that as its --max-cost (or its own --max-cost when that is lower); a
pool with nothing left, or with a spend nobody could measure, refuses the run. After the run its
measured spend is appended, also when it stopped on an error. Why: the plan's money is spent by
many runs on many days, and a cap per run alone lets them add up past it.

A paid run holds the ledger (`hold`, an exclusive flock on the file) from its check to its record: two runs that both read $5 left would each get a $5 cap, so a
second run on this machine refuses while one is on.
"""

from __future__ import annotations

import contextlib
import datetime as dt
import fcntl
import json
import math
from collections.abc import Iterator
from pathlib import Path

LEDGER = Path(__file__).resolve().parent / "results" / "budget.jsonl"
KINDS = ("allocate", "spend")


class BudgetError(Exception):
    """The ledger is unreadable, the pool is unknown or spent, or a spend was never measured."""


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
        # A spend of null is a run whose cost could not be measured: it stays in the ledger,
        # and the pool refuses runs until someone writes down what it cost.
        row["usd"] = _usd(row.get("usd"), where, allow_none=row["t"] == "spend")
        rows.append(row)
    return rows


def status(pool: str, path: Path | None = None) -> tuple[float, float | None]:
    """(allocated, spent) of one pool; spent is None when a spend was never measured."""
    path = path or LEDGER
    every = read(path)
    rows = [r for r in every if r["pool"] == pool]
    allocated = sum(r["usd"] for r in rows if r["t"] == "allocate")
    if not any(r["t"] == "allocate" for r in rows):
        known = sorted({r["pool"] for r in every if r["t"] == "allocate"})
        raise BudgetError(f"no allocation for pool {pool!r} (pools: {', '.join(known) or 'none'})")
    spends = [r["usd"] for r in rows if r["t"] == "spend"]
    return allocated, None if None in spends else sum(spends)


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
    """Before a paid run: the cap it may use, never more than the pool has left."""
    path = path or LEDGER
    allocated, spent = status(pool, path)
    if spent is None:
        raise BudgetError(f"pool {pool!r} has a spend that was never measured: write its cost "
                          f"into {path.name} before another run")
    left = math.floor((allocated - spent) * 10_000 + 1e-9) / 10_000  # as Spend offers it
    if left <= 0:
        raise BudgetError(f"pool {pool!r} is spent: ${spent:.4f} of ${allocated:.2f}")
    return left if asked is None else min(asked, left)


def record(pool: str, usd: float | None, run: str, path: Path | None = None, note: str = "") -> dict:
    """After a paid run, its measured spend (None: it could not be measured)."""
    path = path or LEDGER
    row = {"t": "spend", "pool": pool, "usd": None if usd is None else round(usd, 6), "run": run,
           "at": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}
    if note:
        row["note"] = note
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a") as f:
        f.write(json.dumps(row) + "\n")
    return row


def summary(path: Path | None = None) -> str:
    """One line per pool: allocated, spent, left."""
    path = path or LEDGER
    rows = read(path)
    pools = sorted({r["pool"] for r in rows})
    if not pools:
        return f"{path.name}: no pools"
    lines = []
    for pool in pools:
        try:
            allocated, spent = status(pool, path)
        except BudgetError as e:
            lines.append(f"{pool}: {e}")
            continue
        if spent is None:
            lines.append(f"{pool}: ${allocated:.2f} allocated, a spend never measured: refuses runs")
        else:
            lines.append(f"{pool}: ${allocated:.2f} allocated, ${spent:.4f} spent, "
                         f"${max(0.0, allocated - spent):.4f} left")
    return "\n".join(lines)
