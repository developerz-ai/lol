"""The eval budget ledger: what was set aside for paid eval runs, and what they spent.

evals/results/budget.jsonl, one JSON object per line, append-only:
  {"t": "allocate", "pool": "m7", "usd": 20, "plan": "2026/12/18/101", "at": "2026-12-18"}
  {"t": "allocate", "pool": "month", "usd": 10, "per_run": 2, "plan": "…", "at": "…"}
  {"t": "spend", "pool": "m7", "usd": null, "run": "evals/results/….jsonl", "id": "1f0c9a2e…", "at": "…"}
  {"t": "spend", "pool": "m7", "usd": 1.234, "run": "evals/results/….jsonl", "id": "1f0c9a2e…", "at": "…"}

A paid run names its pool (`--budget m7`). Before it starts, the ledger gives what is left of
that pool and the run takes that as its --max-cost (or its own --max-cost when that is lower); a
pool with nothing left, or with a spend nobody could measure, refuses the run. Why: the plan's
money is spent by many runs on many days, and a cap per run alone lets them add up past it.

A run's row stands in the ledger before its first call goes out (`spending`), with `usd` null: not
measured. Its cost comes at the end in a second row of the same `id`, also when the run stopped on
an error or a signal ended it: the last row of an id is the one that counts. The null counts when
the cost of a call never came, and when the run was killed outright (SIGKILL, a power cut): that
pool refuses runs until someone writes in what it cost. By hand that is the same second row: copy
the last one of the id to the end of the file, with the cost in it. Why: a zero, or no row, offers
the next run money that is gone, and a row that is written over can take another one along.
`run` is the raw result (.jsonl) the row paid for, and nothing else says so: a note may name a file
whose cost is not in the row.

What no plan set money aside for is paid by the month (`--budget month`): each calendar month (UTC)
has a pool of its own, YYYY-MM, and all of them draw on the one `month` allocation, so the sum is
there again on the 1st and nobody has to allocate it. `per_run` is the most one run may take. A
plan's pool is counted by itself: its money is set aside beside the month's.

A paid run holds the ledger (`hold`, an exclusive flock on the file) from its check to its record:
two runs that both read $5 left would each get a $5 cap, so a second run in this checkout refuses
while one is on. Another checkout has a ledger of its own, and knows of this one's runs once their
rows are merged. The file a paid run's rows go to is held the same way (`result`), also without a
pool.
"""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import datetime as dt
import errno
import fcntl
import http.client
import json
import math
import os
import re
import signal
import threading
import urllib.error
import urllib.request
import uuid
from collections.abc import Callable, Iterator
from pathlib import Path
from typing import IO

ROOT = Path(__file__).resolve().parent.parent
LEDGER = ROOT / "evals" / "results" / "budget.jsonl"
KINDS = ("allocate", "spend")
MODELS = "https://openrouter.ai/api/v1/models"
MONTH = "month"  # the allocation every month's pool draws on
A_MONTH = re.compile(r"\d{4}-\d{2}")
KEY = "OPENROUTER_API_KEY"
ONE_ROW = threading.Lock()  # a run's threads append one at a time; other runs are kept out by `_alone`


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


def _amount(value) -> float | None:
    """A number of dollars, or None when it is none."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) \
            or value < 0:
        return None
    return float(value)


def _usd(value, where: str, allow_none: bool) -> float | None:
    usd = _amount(value)
    if usd is None and not (value is None and allow_none):
        raise BudgetError(f"{where}: usd must be a non-negative number, not {value!r}")
    return usd


def read(path: Path | None = None) -> list[dict]:
    """Every row, validated, each spend as its last row has it: a ledger that cannot be read is no
    ledger, so it refuses runs."""
    path = path or LEDGER
    if not path.exists():
        return []
    rows: list[dict] = []
    spends: dict[str, int] = {}  # id -> where its spend stands in rows
    text = path.read_text()
    for i, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        where = f"{path.name}:{i}"
        try:
            row = json.loads(line)
        except json.JSONDecodeError as e:
            cut = not text.endswith("\n") and i == len(text.splitlines())
            raise BudgetError(f"{where}: {e}" + (" (cut off: a run that was killed as it wrote this row "
                                                 "leaves half of it; then delete the line)" if cut else "")
                              ) from e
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
        if row["t"] == "spend" and (row["usd"] is None or "id" in row):
            run_id = row.get("id")
            if not isinstance(run_id, str) or not run_id:
                raise BudgetError(f"{where}: a spend of null needs an `id`, for the row with its cost")
            if run_id in spends:
                first = rows[spends[run_id]]
                if (first["pool"], first["run"]) != (row["pool"], row["run"]):
                    raise BudgetError(f"{where}: the id {run_id!r} is of another pool or run")
                rows[spends[run_id]] = row
                continue
            spends[run_id] = len(rows)
        rows.append(row)
    return rows


def status(pool: str) -> tuple[float, float, list[dict], float | None]:
    """(allocated, the measured spends' sum, the rows nobody measured, the most one run may take) of
    one pool; the last is None when the pool names no such limit."""
    rows = read()
    source = MONTH if A_MONTH.fullmatch(pool) else pool
    allocations = [r for r in rows if r["t"] == "allocate" and r["pool"] == source]
    if not allocations:
        known = sorted({r["pool"] for r in rows if r["t"] == "allocate"})
        raise BudgetError(f"no allocation for pool {pool!r} (pools: {', '.join(known) or 'none'})")
    spends = [r for r in rows if r["t"] == "spend" and r["pool"] == pool]
    return (sum(r["usd"] for r in allocations), sum(r["usd"] or 0.0 for r in spends),
            [r for r in spends if r["usd"] is None],
            min((r["per_run"] for r in allocations if "per_run" in r), default=None))


@contextlib.contextmanager
def hold() -> Iterator[None]:
    """The ledger for one paid run, from check to record: released when the block exits, by the
    kernel if the process dies. Another run holding it is refused, never waited for."""
    try:
        lock = LEDGER.open()
    except FileNotFoundError:
        yield  # no ledger, no pool: check refuses the run
        return
    with lock:
        _alone(lock, "one budgeted run at a time, so two never share what is left")
        yield


def _alone(file: IO, why: str) -> None:
    """Holds an open file until it is closed, by the kernel if the process dies."""
    try:
        fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise BudgetError(f"another paid run holds {Path(file.name).name}: {why}") from None


def check(pool: str, asked: float | None) -> float:
    """Before a paid run: the cap it may use, never more than the pool has left or gives one run."""
    asked = _usd(asked, "--max-cost", allow_none=True)
    allocated, spent, unmeasured, per_run = status(pool)
    left = math.floor((allocated - spent) * 10_000 + 1e-9) / 10_000  # as Spend offers it
    if left <= 0:
        raise BudgetError(f"pool {pool!r} is spent: ${spent:.4f} of ${allocated:.2f}")
    if unmeasured:
        raise BudgetError(f"pool {pool!r} has a spend that was never measured. Add its row again at the "
                          f"end of {LEDGER.name}, with its cost for the null and the same id (without "
                          "that it is one spend more):\n" + "\n".join(map(json.dumps, unmeasured)))
    return min(cap for cap in (left, per_run, asked) if cap is not None)


@contextlib.contextmanager
def _ended_as_by_ctrl_c() -> Iterator[None]:
    """SIGTERM and SIGHUP raise in the block, as Ctrl-C does: a task run ends its agent, the judge and
    early wait for the cases and tries that are on, and the spend is recorded; then it exits with 128 +
    the signal. Only the first one raises: `timeout` and a terminal that closes send two, and the
    second would cut the record short."""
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


@dataclasses.dataclass(frozen=True)
class Prices:
    """A model's OpenRouter prices, USD per token and per request. `overrides` are those of some
    hours, or of a prompt of more tokens than the number beside them (0: of any prompt)."""
    prompt: float
    completion: float
    request: float
    overrides: tuple[tuple[float, Prices], ...] = ()

    def _dearest(self, size: int) -> tuple[float, float, float]:
        """What a request of so many bytes can meet: a token is at least one byte. The hour is not
        looked at, because a run can last into a dearer one."""
        met = [self, *(p for tokens, p in self.overrides if size > tokens)]
        return (max(p.prompt for p in met), max(p.completion for p in met),
                max(p.request for p in met))

    def bound(self, body: bytes, max_tokens: int) -> float:
        prompt, completion, request = self._dearest(len(body))
        return request + len(body) * prompt + max_tokens * completion

    def max_price(self, body: dict) -> dict:
        """OpenRouter's provider.max_price for this request (USD per million tokens, per request): no
        endpoint that charges more than these, which the bound assumed, may serve the call."""
        prompt, completion, request = self._dearest(len(json.dumps(body)))
        return {"prompt": prompt * 1e6, "completion": completion * 1e6, "request": request}


def key() -> str:
    """The key of a paid run, or no run. One that no request can carry (the line end of a file from
    Windows) fails in each call before it connects, and each would count as one of unknown cost."""
    value = os.environ.get(KEY, "")
    if not value:
        raise BudgetError(f"{KEY} is not set")
    if not re.fullmatch(r"[!-~]+", value):
        raise BudgetError(f"{KEY} holds a blank, a line end or another character that no key has")
    return value


def _priced(p: dict) -> Prices:
    """One `pricing` of the list; raises when a price is missing or is none."""
    got = [float(v) for v in (p["prompt"], p["completion"], p.get("internal_reasoning") or 0,
                              p.get("request") or 0)]
    if None in map(_amount, got):
        raise ValueError(f"no prices: {got}")
    prompt, completion, reasoning, request = got
    return Prices(prompt, max(completion, reasoning), request)


def prices(model: str, listing: dict) -> Prices:
    """The model's prices from OpenRouter's model list; refused when any is missing. What an override
    leaves out is the base price."""
    for m in listing.get("data", []):
        if m.get("id") != model:
            continue
        p = m.get("pricing") or {}
        try:
            each = [{**p, **o} for o in p.get("overrides") or []]
            return dataclasses.replace(_priced(p), overrides=tuple(
                (float(o.get("min_prompt_tokens") or 0), _priced(o)) for o in each))
        except (KeyError, TypeError, ValueError):
            break
    raise BudgetError(f"no prices for {model} on OpenRouter: its cost cannot be bounded")


def fetch_prices(model: str) -> Prices:
    try:
        with urllib.request.urlopen(MODELS, timeout=30) as r:  # sends no key
            return prices(model, json.load(r))
    except (OSError, ValueError, http.client.HTTPException) as e:
        raise BudgetError(f"OpenRouter's model list: {type(e).__name__}") from None


def billed(usage: dict) -> float | None:
    """What a reply's `usage` says the call cost, read as lol reads it (`billed_usd` in
    src/lol/provider/dialect_util.hpp); None: it does not say. With an own upstream key `cost` is
    OpenRouter's fee alone, and what the upstream took stands beside it."""
    cost, details = _amount(usage.get("cost")), usage.get("cost_details")
    if cost is None:
        return None
    upstream = _amount(details.get("upstream_inference_cost")) if isinstance(details, dict) else None
    own_key = usage.get("is_byok")
    if not isinstance(own_key, bool):  # not said: a part above the whole can only stand beside it
        own_key = (upstream or 0) > cost
    if not own_key:
        return cost
    return cost + upstream if upstream else None


def cost_nothing(error: Exception) -> bool:
    """A failed request that cost nothing for certain: turned away for its key, its credit, a budget, a
    guardrail, its model or a rate limit, which OpenRouter does not charge for, or never sent whole
    (urllib's URLError; what is lost after that is raised as it is). Any other may be billed: a 408 or
    a 5xx can come from a host in between, and a reply can be cut off or lost on the way."""
    if isinstance(error, urllib.error.HTTPError):
        return error.code in (401, 402, 403, 404, 429)
    return isinstance(error, urllib.error.URLError)


def taken(path: Path) -> BudgetError:
    return BudgetError(f"{path} is there: a result is never written over, name another --out")


def _open(path: Path, how: str) -> IO:
    try:
        return path.open(how)
    except FileExistsError:
        raise taken(path) from None
    except OSError as e:
        raise BudgetError(f"{path} cannot be written: {e}") from e


@contextlib.contextmanager
def result(path: Path, new: bool) -> Iterator[IO]:
    """The file a paid run's rows go to, opened before anything is paid for and held until the block
    exits: a second run onto it is refused, or both pay for one result. `new`: no row may be there, as
    the rows do not say which run they are of. Else they go behind those of earlier runs."""
    if path.exists() and not path.is_file():  # asked first: to open a pipe is to wait for its reader
        raise BudgetError(f"{path} is no regular file: what is paid for would not be kept")
    with _open(path, "a") as file:
        _alone(file, "one run at a time writes a result, name another --out")
        # Behind the lock, or another run ends in between. An empty one is of a run that was refused; it
        # is never deleted: a run that has it open would write into a file that has no name any more.
        if new and os.fstat(file.fileno()).st_size:
            raise taken(path)
        yield file


def write_report(path: Path, text: str) -> None:
    """The report, never over one that is there: its verdict is written by hand."""
    with _open(path, "x") as file:
        file.write(text)


def append(path: Path, row: dict) -> None:
    """One row more, in one write behind whatever is there by then. One that is cut short (a full disk)
    is taken back before another thread writes, or nothing could be read; only a SIGKILL in the middle
    of the write leaves half a row, which `read` then names."""
    try:
        with ONE_ROW, path.open("a+b", buffering=0) as f:
            f.seek(max(0, f.seek(0, os.SEEK_END) - 1))
            joined = f.read(1) not in (b"", b"\n")  # someone's last line has no end of its own
            line = b"\n" * joined + json.dumps(row).encode() + b"\n"
            written = 0
            try:
                written = f.write(line)
                if written < len(line):
                    raise OSError(errno.ENOSPC, "only a part of it fits")
                os.fsync(f.fileno())  # a power cut must not take back what a run is about to spend
            except OSError:
                if written and f.tell() == os.fstat(f.fileno()).st_size:  # it is still the last
                    f.truncate(f.tell() - written)
                raise
    except OSError as e:
        raise BudgetError(f"{path.name}: a row could not be written: {e}") from e


def _new_id() -> str:
    """One that no row of the ledger has: two runs with one id would count as one."""
    known = {row.get("id") for row in read()}
    while (run_id := uuid.uuid4().hex) in known:
        pass
    return run_id


def record(pool: str, usd: float | None, run: str, run_id: str = "", note: str = "") -> dict:
    """Appends a spend (None: not measured); with the id of an earlier one, what counts for it now."""
    row = {"t": "spend", "pool": pool, "usd": None if usd is None else round(usd, 6), "run": run,
           "id": run_id or _new_id(),
           "at": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}
    if note:
        row["note"] = note
    append(LEDGER, row)
    return row


@contextlib.contextmanager
def spending(pool: str | None, out: Path | None,
             cost: Callable[[], tuple[float | None, str]]) -> Iterator[None]:
    """The part of a paid run that calls a model: its null stands in the ledger before the block, and
    after it comes what `cost` says, (USD or None when nobody knows, a note). Without a pool: nothing."""
    if pool is None:
        yield
        return
    run = proof(out)
    run_id = record(pool, None, run)["id"]
    try:
        yield
    finally:
        usd, note = cost()  # raises: the null counts
        try:
            record(pool, usd, run, run_id=run_id, note=note)
        finally:
            print(f"budget {pool}: this run spent " + (
                f"${usd:.4f}" if usd is not None else f"an unknown amount ({note}): the pool refuses "
                "runs until it is written in"), flush=True)


def summary() -> str:
    """One line per pool: allocated, spent, left. This month's is the first."""
    now = month()
    pools = {now if r["pool"] == MONTH else r["pool"] for r in read()}
    if not pools:
        return f"{LEDGER.name}: no pools"
    lines = []
    for pool in sorted(pools, key=lambda p: (p != now, p)):
        name = f"{pool}, this month" if pool == now else pool
        try:
            allocated, spent, unmeasured, per_run = status(pool)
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
