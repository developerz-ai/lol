#!/usr/bin/env python3
"""Tool selection: given a goal in a dev's own words, does the model reach for the right tool,
with plausible arguments, on its FIRST call?

It gates tool renames and consolidations (as forge -> pr/pr_write, fetch + web_search -> web and
the MCP gateway were): a rename that leaves models reaching for the old verb, or a merged tool whose
description no longer wins its goals, shows here before it ships.

Usage (through evals/run.sh):
  evals/run.sh tools --dry-run
  evals/run.sh tools --model REF [--k 3] [--max-cost USD] [--budget POOL] [--billing openrouter]
                                 [--out FILE]

The surface is evals/tool-selection/surface.json: the system prompt and tool definitions the
main agent of a judged run is really given, generated from lol's own code and checked against
it by tests/evals_surface_test.cpp (a stale snapshot fails the gate). Never a hand-written copy:
a smaller stub would measure selection over a surface no run has.

A case (evals/tool-selection/cases.jsonl): {id, prompt, expect: [target, ...], args?: {key:
regex}, must_not?: [target, ...]}. A target is a tool, or "tool:action" for a tool that takes an
`action` argument (e.g. "pr_write:merge"): the suite gates tool AND action, so consolidating
verbs into one tool keeps every goal scored. Passing = the first tool call hits one of `expect`
(expect [] = no tool call at all), every `args` regex matches the JSON of that argument (a key
"a|b" accepts either argument), and the call hits nothing in `must_not`. Hard negatives live in `must_not`: a read goal
must never pick a write verb (pr_write:merge, pr_write:reply, write). Only the first call is scored: a model
that looks around first and then picks right still pays the turn, and that is the judgement.

--dry-run calls no model. It validates every case against the surface (each named tool exists,
each args key is in that tool's schema) and scores two scripted models: an oracle answering each
case as specified must score 100%, and a contrarian picking a forbidden or wrong tool must fail
every case, which proves the scorer discriminates.

Paid runs go through OpenRouter's OpenAI-compatible endpoint (OPENROUTER_API_KEY) with the
existing spend cap (--max-cost, --billing openrouter; --budget POOL takes it from the eval budget
ledger and records the spend there, evals/budget.py), k samples per case; the report gives pass^k
per case and the overall first-call accuracy. No call goes out that may cost more than is left, at
the model's prices (budget.Prices, as in the judge suite); a model without prices is refused.
"""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import http.client
import importlib.util
import json
import os
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
SURFACE = HERE / "tool-selection" / "surface.json"
CASES = HERE / "tool-selection" / "cases.jsonl"
ENDPOINT = "https://openrouter.ai/api/v1/chat/completions"
NO_ANSWER = "(no answer)"  # neither a call nor text: passes no case, not even "no tool needed"
MAX_TOKENS = 512  # a first call needs no more; it also bounds the cost of a case

_spec = importlib.util.spec_from_file_location("harness", HERE / "harness.py")
harness = importlib.util.module_from_spec(_spec)
sys.modules.setdefault("harness", harness)
_spec.loader.exec_module(harness)
EvalError = harness.EvalError


class Refused(EvalError):
    """The request failed and cost nothing (budget.cost_nothing)."""


@dataclasses.dataclass(frozen=True)
class Case:
    id: str
    prompt: str
    expect: tuple[str, ...]
    args: dict[str, str]
    must_not: tuple[str, ...]


@dataclasses.dataclass(frozen=True)
class Call:
    """The model's first tool call; name None = it answered without calling a tool."""

    name: str | None
    args: dict


def load_surface(path: Path = SURFACE) -> dict:
    try:
        surface = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise EvalError(f"{path}: {e}") from e
    if not surface.get("tools") or not surface.get("system"):
        raise EvalError(f"{path}: no tools or no system prompt: an empty surface is never green")
    return surface


def load_cases(path: Path = CASES) -> list[Case]:
    cases = []
    for n, line in enumerate(path.read_text().splitlines(), 1):
        if not line.strip():
            continue
        try:
            raw = json.loads(line)
        except json.JSONDecodeError as e:
            raise EvalError(f"{path}:{n}: {e}") from e
        unknown = set(raw) - {"id", "prompt", "expect", "args", "must_not"}
        if unknown or not isinstance(raw.get("id"), str) or not isinstance(raw.get("prompt"), str) \
                or not isinstance(raw.get("expect"), list):
            raise EvalError(f"{path}:{n}: a case is {{id, prompt, expect: [], args?, must_not?}}")
        for pattern in raw.get("args", {}).values():
            try:
                re.compile(pattern)
            except re.error as e:
                raise EvalError(f"{path}:{n}: bad regex {pattern!r}: {e}") from e
        cases.append(Case(raw["id"], raw["prompt"], tuple(raw["expect"]), dict(raw.get("args", {})),
                          tuple(raw.get("must_not", []))))
    if not cases:
        raise EvalError(f"{path}: no cases: an empty suite is never green")
    if len({c.id for c in cases}) != len(cases):
        raise EvalError(f"{path}: case ids must be unique")
    return cases


def split_target(target: str) -> tuple[str, str | None]:
    name, _, action = target.partition(":")
    return name, action or None


def action_of(call: Call) -> str | None:
    """The action a call runs, with the tool's own default when it is left out (contracts § 3a,
    § 3b, § 9): `pr {}` is status, `mcp {}` lists and `mcp {handle}` fetches. A test pins these to
    the defaults the surface states."""
    action = call.args.get("action")
    if action is not None:
        return action if isinstance(action, str) else None
    if call.name == "pr":
        return "status"
    if call.name == "mcp":
        return "fetch" if call.args.get("handle") else "list"
    return None


def hits(target: str, call: Call) -> bool:
    name, action = split_target(target)
    return call.name == name and (action is None or action_of(call) == action)


def validate(cases: list[Case], surface: dict) -> list[str]:
    """Every tool (and action) a case names exists in the surface; every args key is in the
    schema of an expected tool."""
    tools = {t["name"]: t for t in surface["tools"]}
    problems = []
    for c in cases:
        for target in (*c.expect, *c.must_not):
            name, action = split_target(target)
            if name not in tools:
                problems.append(f"{c.id}: no tool {name!r} in the surface")
            elif action is not None:
                prop = tools[name].get("input_schema", {}).get("properties", {}).get("action", {})
                if action not in prop.get("enum", []):
                    problems.append(f"{c.id}: {name} has no action {action!r}")
        if set(c.expect) & set(c.must_not):
            problems.append(f"{c.id}: a target is both expected and forbidden")
        for keys in c.args:
            if not c.expect:
                problems.append(f"{c.id}: args given for a case that expects no call")
            for name in (split_target(t)[0] for t in c.expect):
                props = tools.get(name, {}).get("input_schema", {}).get("properties", {})
                if name in tools and not any(k in props for k in keys.split("|")) \
                        and name not in {"bash"}:
                    problems.append(f"{c.id}: none of {keys!r} is an argument of {name}")
    return problems


JSON_TYPES = {"string": str, "array": list, "object": dict, "boolean": bool, "integer": int}


def schemas_of(surface: dict) -> dict[str, dict]:
    return {t["name"]: t["input_schema"] for t in surface["tools"]}


def refused(call: Call, schema: dict) -> str | None:
    """Why the tool would refuse the call: a required argument is missing, or one has the wrong
    JSON type (cheap models send a list as a string)."""
    if missing := [a for a in schema.get("required", []) if a not in call.args]:
        return f"without required {', '.join(missing)}"
    for key, value in call.args.items():
        want = schema.get("properties", {}).get(key, {}).get("type")
        if want in JSON_TYPES and not isinstance(value, JSON_TYPES[want]):
            return f"with {key} not of type {want}"
    return None


BATCH_MAX = 10  # tools::kBatchMaxCalls


def _unquoted(value):
    """A JSON string that holds JSON is that value, as lol's batch reads it."""
    if isinstance(value, str):
        with contextlib.suppress(ValueError):
            return json.loads(value)
    return value


def opened(call: Call) -> list[Call]:
    """The calls a `batch` carries, opened by agent/batch.cpp's rules: `tool` or `name`, `args`,
    `arguments`, `parameters` or `input`, strings that hold JSON parsed. lol runs them as if sent
    one by one. Any other call is itself, and so is a batch lol would refuse (empty, over
    BATCH_MAX, nested, a call without a tool or with args that are no object): it hits nothing."""
    items = _unquoted(call.args.get("calls")) if (call.name or "").lower() == "batch" else None
    if not isinstance(items, list) or not 0 < len(items) <= BATCH_MAX:
        return [call]
    out = []
    for raw in items:
        item = _unquoted(raw)
        name = next((item[k] for k in ("tool", "name") if isinstance(item, dict)
                     and item.get(k) is not None), None)
        if not isinstance(name, str) or not name or name.lower() == "batch":
            return [call]
        args = next((_unquoted(item[k]) for k in ("args", "arguments", "parameters", "input")
                     if item.get(k) is not None), None)
        args = {} if args is None else args  # "null" parsed: no arguments, as lol reads it
        if isinstance(args, str):
            args = {}  # no JSON: lol runs the batch and the toolbox refuses this call alone
        if not isinstance(args, dict):
            return [call]
        out.append(Call(name, args))
    return out


def score(case: Case, call: Call, schemas: dict[str, dict]) -> tuple[bool, str]:
    """Pass/fail of one first call, with the reason. `schemas`: each tool's input schema. A batch
    passes on its first call that hits `expect`, and fails on any that hits `must_not`."""
    if not case.expect:
        return (call.name is None, "answered without a tool" if call.name is None
                else f"called {call.name} where no tool was needed")
    if call.name is None:
        return False, "no tool call"
    inner = opened(call)
    if len(inner) > 1 or inner[0] is not call:
        if bad := next((c for c in inner if any(hits(t, c) for t in case.must_not)), None):
            return score(case, bad, schemas)
        call = next((c for c in inner if any(hits(t, c) for t in case.expect)), inner[0])
    shown = call.name + (f":{action}" if (action := action_of(call)) else "")
    if any(hits(t, call) for t in case.must_not):
        return False, f"called forbidden {shown}"
    if not any(hits(t, call) for t in case.expect):
        return False, f"called {shown}, expected {'/'.join(case.expect)}"
    if why := refused(call, schemas.get(call.name, {})):
        return False, f"{shown} {why}"
    for keys, pattern in case.args.items():
        present = [k for k in keys.split("|") if k in call.args]
        if not present:
            if call.name == "bash" and "command" in call.args:
                present = ["command"]  # bash carries every intent in its command
            else:
                return False, f"{call.name} without {keys}"
        if not any(re.search(pattern, json.dumps(call.args[k]), re.I) for k in present):
            return False, f"{call.name} {keys} does not match /{pattern}/"
    return True, shown


# ---------- models ----------


def openai_tools(surface: dict) -> list[dict]:
    return [{"type": "function", "function": {"name": t["name"], "description": t["description"],
                                              "parameters": t["input_schema"]}}
            for t in surface["tools"]]


def first_call_from(response: dict) -> tuple[Call, float | None, int, int]:
    """(first call, cost in USD or None, prompt tokens, completion tokens) of a chat response.
    OpenRouter reports an upstream failure inside a 200, on the response or on the choice: that is
    no answer, and must not score as "called no tool"."""
    choices = response.get("choices") or []
    error = response.get("error") or (choices[0].get("error") if choices else "no choices")
    if error:
        raise EvalError(f"provider sent no completion: {str(error)[:300]}")
    message = choices[0].get("message") or {}
    calls = message.get("tool_calls") or []
    usage = response.get("usage") or {}
    cost = harness.budget.billed(usage)
    tokens = (int(usage.get("prompt_tokens") or 0), int(usage.get("completion_tokens") or 0))
    if not calls and not message.get("content"):  # cut off while still reasoning, say
        return Call(NO_ANSWER, {}), cost, *tokens
    if not calls:
        return Call(None, {}), cost, *tokens
    fn = calls[0].get("function", {})
    try:
        args = json.loads(fn.get("arguments") or "{}")
    except json.JSONDecodeError:
        args = {"_unparsed": fn.get("arguments")}
    return Call(fn.get("name"), args if isinstance(args, dict) else {}), cost, *tokens


class OpenRouter:
    """One real request per sample, on the provider path lol uses for OpenRouter."""

    def __init__(self, model: str, surface: dict):
        self.model = model
        self.key = harness.budget.key()
        self.system = surface["system"]
        self.tools = openai_tools(surface)
        self.price = harness.budget.fetch_prices(model)

    def body(self, prompt: str) -> bytes:
        body = {
            "model": self.model, "max_tokens": MAX_TOKENS, "tool_choice": "auto",
            "messages": [{"role": "system", "content": self.system},
                         {"role": "user", "content": prompt}],
            "tools": self.tools, "usage": {"include": True},
        }
        return json.dumps({**body, "provider": {"max_price": self.price.max_price(body)}}).encode()

    def bound(self, prompt: str) -> float:
        """The most the call can cost."""
        return self.price.bound(self.body(prompt), MAX_TOKENS)

    def first_call(self, prompt: str) -> tuple[Call, float | None, int, int]:
        req = urllib.request.Request(ENDPOINT, data=self.body(prompt), headers={
            "Authorization": f"Bearer {self.key}", "Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=120) as resp:
                return first_call_from(json.load(resp))
        except (OSError, ValueError, http.client.HTTPException) as e:
            said = f"provider request failed: {e}"
            if isinstance(e, urllib.error.HTTPError):
                with contextlib.suppress(OSError, http.client.HTTPException):
                    said += f" {e.read()[:300]!r}"
            raise (Refused if harness.budget.cost_nothing(e) else EvalError)(said) from e


class Scripted:
    """A model that answers from a function of the case: for the dry-run."""

    def __init__(self, answer):
        self.answer = answer
        self.cases: dict[str, Case] = {}

    def first_call(self, prompt: str) -> tuple[Call, float | None, int, int]:
        return self.answer(self.cases[prompt]), 0.0, 0, 0


def oracle(case: Case, schemas: dict[str, dict]) -> Call:
    if not case.expect:
        return Call(None, {})
    name, action = split_target(case.expect[0])
    schema = schemas.get(name, {})
    args = {a: JSON_TYPES[schema["properties"][a]["type"]]() for a in schema.get("required", [])}
    if action is not None:
        args["action"] = action
    for keys, pattern in case.args.items():
        sample = re.sub(r"\\(.)|[\^$\"]", r"\1", pattern.split("|")[0])
        key = keys.split("|")[0]
        is_list = schema.get("properties", {}).get(key, {}).get("type") == "array"
        args[key] = [sample] if is_list else sample
    return Call(name, args)


def contrarian(case: Case) -> Call:
    if case.must_not:
        name, action = split_target(case.must_not[0])
        return Call(name, {} if action is None else {"action": action})
    if not case.expect:
        return Call("bash", {"command": "true"})
    return Call(None, {})  # a goal that needs a tool, answered without one


# ---------- runs ----------


def run(cases: list[Case], model, k: int, spend, schemas: dict[str, dict],
        save=lambda row: None) -> list[dict]:
    """`save` gets each row as soon as it is paid for: a later failure must not lose it."""
    rows = []
    for c in cases:
        for sample in range(1, k + 1):
            if spend is not None:
                left, most = spend.remaining(), model.bound(c.prompt)
                if left is not None and left < most:
                    raise harness.SpendCapError(f"${left:.4f} left, and a call can cost "
                                                f"${most:.4f}: run stopped before the cap")
                spend.sending()
            try:
                call, cost, tin, tout = model.first_call(c.prompt)
            except Refused:
                if spend is not None:
                    spend.unsent()
                raise
            if spend is not None:
                spend.record(harness.Usage(tin, tout, 0, cost), cut=cost is None)
            ok, why = score(c, call, schemas)
            rows.append({"case": c.id, "sample": sample, "pass": ok, "why": why, "tool": call.name,
                         "args": call.args, "cost_usd": cost, "tokens_in": tin, "tokens_out": tout})
            save(rows[-1])
            if spend is not None:
                spend.reconcile()
    return rows


def report(rows: list[dict], model: str) -> str:
    if not rows:
        raise EvalError("no results: an empty table is never green")
    by_case: dict[str, list[dict]] = {}
    for r in rows:
        by_case.setdefault(r["case"], []).append(r)
    k = max(len(v) for v in by_case.values())
    costs = [r["cost_usd"] for r in rows]
    cost = "?" if None in costs else f"${sum(costs):.4f}"
    lines = [f"# Tool selection: {model}", "",
             f"first call only; pass^{k} = every one of {k} samples passed", "",
             "| case | pass^k | samples | first calls |", "|---|---|---|---|"]
    for case, rs in by_case.items():
        tools = ", ".join(sorted({str(r["tool"]) for r in rs}))
        lines.append(f"| {case} | {'yes' if all(r['pass'] for r in rs) else 'no'} | "
                     f"{sum(r['pass'] for r in rs)}/{len(rs)} | {tools} |")
    passed = sum(all(r["pass"] for r in rs) for rs in by_case.values())
    lines += ["", f"**pass^{k}: {passed}/{len(by_case)} cases** · first-call accuracy "
              f"{sum(r['pass'] for r in rows)}/{len(rows)} · cost {cost}"]
    return "\n".join(lines) + "\n"


def dry_run(cases: list[Case], surface: dict) -> int:
    problems = validate(cases, surface)
    for p in problems:
        print(f"FAIL {p}")
    verdicts = {}
    schemas = schemas_of(surface)
    for name, fn in (("oracle", lambda c: oracle(c, schemas)), ("contrarian", contrarian)):
        model = Scripted(fn)
        model.cases = {c.prompt: c for c in cases}
        verdicts[name] = run(cases, model, 1, None, schemas)
    oracle_misses = [r for r in verdicts["oracle"] if not r["pass"]]
    contrarian_hits = [r for r in verdicts["contrarian"] if r["pass"]]
    for r in oracle_misses:
        print(f"FAIL {r['case']}: the oracle answer does not pass its own case ({r['why']})")
    for r in contrarian_hits:
        print(f"FAIL {r['case']}: a wrong answer passes ({r['tool']})")
    bad = len(problems) + len(oracle_misses) + len(contrarian_hits)
    print(f"tools dry-run: {len(cases)} cases over {len(surface['tools'])} tools; "
          f"oracle {len(cases) - len(oracle_misses)}/{len(cases)}, "
          f"contrarian {len(contrarian_hits)}/{len(cases)}; {'green' if not bad else f'{bad} problem(s)'}")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog="evals/run.sh tools")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--model")
    ap.add_argument("--k", type=int, default=3)
    ap.add_argument("--max-cost", type=float)
    harness.budget.add_option(ap)
    ap.add_argument("--billing", choices=("openrouter",))
    ap.add_argument("--surface", default=str(SURFACE))
    ap.add_argument("--cases", default=str(CASES))
    ap.add_argument("--out")
    args = ap.parse_args(argv)
    try:
        surface = load_surface(Path(args.surface))
        cases = load_cases(Path(args.cases))
        if args.dry_run:
            return dry_run(cases, surface)
        if not args.model:
            raise EvalError("a paid run needs --model (or --dry-run)")
        if args.k < 1:
            raise EvalError("--k must be >= 1")
        if args.max_cost is None and args.budget is None:
            raise EvalError("a paid run needs --max-cost or --budget")
        if args.budget is not None and not args.out:
            raise EvalError("--budget needs --out: the ledger names the file that proves the spend")
        if args.out and Path(args.out).suffix == ".jsonl":
            raise EvalError("--out names the report (.md); the samples go to a .jsonl beside it")
        problems = validate(cases, surface)
        if problems:
            raise EvalError("cases do not match the surface:\n" + "\n".join(problems))
        files = [Path(args.out), Path(args.out).with_suffix(".jsonl")] if args.out else []
        with contextlib.ExitStack() as stack:
            cap = stack.enter_context(harness.budget.capped(args.budget, args.max_cost, *files))
            # The report is written at the end, where even a link to nothing would be in its way.
            if files and os.path.lexists(files[0]):
                raise harness.budget.taken(files[0])
            model = OpenRouter(args.model, surface)
            spend = harness.Spend(cap, args.billing)
            if files:
                stack.enter_context(harness.budget.result(files[1], new=True))
            stack.enter_context(harness.budget.spending(args.budget, files[-1] if files else None,
                                                        spend.cost))

            def save(row: dict) -> None:
                if files:
                    harness.budget.append(files[1], row)
            # A run that stops early leaves its samples and no report: a table over some of the
            # cases would read like a score.
            rows = run(cases, model, args.k, spend, schemas_of(surface), save)
        text = report(rows, args.model)
        sys.stdout.write(text)
        if files:
            harness.budget.write_report(files[0], text)
        return 0
    except (EvalError, harness.budget.BudgetError) as e:
        print(f"evals tools: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
