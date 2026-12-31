"""Hermetic tests of the M7 pieces: the Claude Code runner, the shared agent setup, the frozen
task list, the budget ledger, the big-task forge and generated fixtures. Fake `claude`, `lol`
and `gh` binaries; no network, no model.

Run: python3 -m unittest discover -s evals/tests
"""

import argparse
import contextlib
import datetime as dt
import http.client
import io
import json
import os
import re
import resource
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import textwrap
import threading
import time
import unittest
import urllib.error
import uuid
from pathlib import Path
from unittest import mock

from test_harness import FIXED, GIT_ENV, Fixture, git, harness

budget = harness.budget

KEY = "sk-or-test-key"


def script(path: Path, body: str) -> str:
    path.write_text(f"#!{sys.executable}\nimport sys, json, os\n{textwrap.dedent(body)}")
    path.chmod(0o755)
    return str(path)


class Base(unittest.TestCase):
    def setUp(self):
        key_usage = mock.patch.object(harness.Spend, "_key_usage", staticmethod(lambda: None))
        key_usage.start()
        self.addCleanup(key_usage.stop)
        env = mock.patch.dict(os.environ)
        env.start()
        self.addCleanup(env.stop)
        for k in [k for k in os.environ if re.search(r"KEY|TOKEN|SECRET|PASSWORD", k)]:
            del os.environ[k]
        self.fx = Fixture()
        self.addCleanup(self.fx.close)
        self.ws = harness.Workspace(self.fx.work / "shared", self.fx.work / "run")
        self.task = harness.load_tasks(self.fx.tasks)[0]
        self.home = harness.make_home(self.fx.tmp / "agent")


class TestAgentSetup(Base):
    """Both agents get the same setup: an empty HOME with a git identity, one provider key."""

    def recorder(self, name: str, result: str) -> str:
        seen = self.fx.tmp / f"{name}.seen"
        return script(self.fx.tmp / name, f"""
            with open({str(seen)!r}, "a") as f:
                f.write(json.dumps({{"argv": sys.argv[1:], "env": dict(os.environ)}}) + "\\n")
            {result}
            """), seen

    def test_the_agent_sees_no_credential_but_the_provider_key_and_none_of_the_operators_config(self):
        os.environ |= {KEY_VAR: KEY, "OTHER_API_TOKEN": "leak", "XDG_CONFIG_HOME": "/tmp/xdg-config"}
        binary, seen = self.recorder("lol", 'print(json.dumps({"t": "done", "exit": 1}))')
        agent = harness.LolAgent(binary, "m", self.home)
        harness.run_task(self.ws, self.task, agent, 1, 0, harness.Spend(None), 60, "t")
        env = json.loads(seen.read_text().splitlines()[0])["env"]
        self.assertEqual(env["HOME"], str(self.home))
        self.assertEqual(env[KEY_VAR], KEY)
        self.assertNotIn("OTHER_API_TOKEN", env)
        self.assertNotIn("XDG_CONFIG_HOME", env)
        self.assertEqual(sorted(p.name for p in self.home.iterdir()), [".gitconfig"])
        identity = (self.home / ".gitconfig").read_text()
        self.assertIn("name = eval", identity)
        self.assertIn("email = eval@example.com", identity)

    def test_claude_runs_its_goal_loop_on_openrouter_with_the_same_model_and_cap(self):
        os.environ[KEY_VAR] = KEY
        binary, seen = self.recorder("claude", f"""
            if "--resume" in sys.argv:
                open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"type": "result", "session_id": "s1", "total_cost_usd": 0.25,
                              "usage": {{"input_tokens": 10, "output_tokens": 5}}}}))
            """)
        agent = harness.ClaudeAgent(binary, "z-ai/glm-5.1", self.home)
        row = harness.run_task(self.ws, self.task, agent, 1, 3, harness.Spend(None), 60, "t")
        calls = [json.loads(line) for line in seen.read_text().splitlines()]
        self.assertEqual(len(calls), 2)
        first, second = calls
        self.assertTrue(first["argv"][-1].startswith("/goal "), first["argv"])
        self.assertIn("--dangerously-skip-permissions", first["argv"])
        self.assertEqual(first["argv"][first["argv"].index("--model") + 1], "z-ai/glm-5.1")
        self.assertEqual(second["argv"][second["argv"].index("--resume") + 1], "s1")
        self.assertEqual(second["argv"][-1], harness.NUDGE)
        env = first["env"]
        self.assertEqual(env["ANTHROPIC_BASE_URL"], "https://openrouter.ai/api")
        self.assertEqual(env["ANTHROPIC_AUTH_TOKEN"], KEY)
        self.assertEqual(env["ANTHROPIC_API_KEY"], "")
        self.assertNotIn(KEY_VAR, env)
        self.assertEqual(env["ANTHROPIC_SMALL_FAST_MODEL"], "z-ai/glm-5.1")
        self.assertEqual(env["HOME"], str(self.home))
        # Recorded: human messages, checks met, minutes, cost.
        self.assertTrue(row["pass"])
        self.assertEqual(row["human_messages"], 1)
        self.assertEqual(row["checks"], {"check": True})
        self.assertAlmostEqual(row["cost_usd"], 0.5)
        self.assertGreater(row["wall_s"], 0)

    def test_claude_gets_the_remaining_budget_as_its_cap(self):
        binary, seen = self.recorder("claude", """
            print(json.dumps({"type": "result", "session_id": "s", "total_cost_usd": 0.4,
                              "usage": {}}))
            """)
        agent = harness.ClaudeAgent(binary, "m", self.home)
        readings = iter([1.0, 1.0, 1.4, 1.4, 1.8, 1.8])
        with mock.patch.object(harness.Spend, "_key_usage", staticmethod(lambda: next(readings))):
            harness.run_task(self.ws, self.task, agent, 1, 1, harness.Spend(2.0, "openrouter"), 60, "t")
        caps = [c["argv"][c["argv"].index("--max-budget-usd") + 1]
                for c in map(json.loads, seen.read_text().splitlines())]
        self.assertEqual(caps, ["2.0000", "1.6000"])

    def test_a_run_without_the_provider_key_is_refused(self):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "lol", "--tasks-dir", str(self.fx.tasks)])
        self.assertEqual(code, 1)
        self.assertIn(KEY_VAR, err.getvalue())

    def test_judge_rounds_compactions_and_peak_rss_are_recorded(self):
        binary = script(self.fx.tmp / "lol", f"""
            import time
            block = bytearray(64 << 20)  # resident while the harness samples
            for i in range(len(block) // 4096):
                block[i * 4096] = 1
            time.sleep(1.5)
            for t in ("judge", "compact", "judge"):
                print(json.dumps({{"t": t}}))
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0.01}}))
            print(json.dumps({{"t": "done", "exit": 0}}))
            """)
        row = harness.run_task(self.ws, self.task, harness.LolAgent(binary, "m", self.home), 1, 0,
                               harness.Spend(None), 60, "t")
        self.assertTrue(row["pass"], row)
        self.assertEqual((row["judge_rounds"], row["compactions"]), (2, 1))
        self.assertGreaterEqual(row["peak_rss_mib"], 64)


KEY_VAR = harness.PROVIDER_KEY


class TestTaskList(Base):
    def test_a_list_file_with_a_duplicate_or_no_ids_is_refused(self):
        listed = self.fx.tmp / "list.txt"
        listed.write_text("01-calc-add\n01-calc-add\n")
        with self.assertRaisesRegex(harness.EvalError, "twice"):
            harness.task_list(f"@{listed}")
        listed.write_text("# nothing\n\n")
        with self.assertRaisesRegex(harness.EvalError, "no task ids"):
            harness.task_list(f"@{listed}")
        with self.assertRaisesRegex(harness.EvalError, "--tasks @"):
            harness.task_list(f"@{self.fx.tmp / 'missing'}")

    def test_a_list_file_names_tasks_one_per_line_with_comments(self):
        listed = self.fx.tmp / "list.txt"
        listed.write_text("# frozen\n01-calc-add  # the bug\n\n")
        self.assertEqual(harness.task_list(f"@{listed}"), ["01-calc-add"])
        self.assertEqual(harness.task_list("a,b,"), ["a", "b"])

    def test_the_frozen_m7_list_is_twenty_known_tasks_of_the_four_kinds(self):
        ids = harness.task_list(f"@{harness.ROOT / 'evals/m7.txt'}")
        self.assertEqual(len(ids), 20)
        tasks = harness.load_tasks(harness.TASKS_DIR, ids)
        self.assertEqual({t.kind for t in tasks}, {"bugfix", "feature", "test", "lazy"})
        # Tuned on, so never part of a comparison: the early-readiness tasks and the first live run.
        self.assertFalse(set(ids) & {"31-shop-orders-nightly", "32-ledger-cents",
                                     "33-stock-upper-codes", "01-humanize-naturaldelta-years"})


class TestBudget(Base):
    def setUp(self):
        super().setUp()
        self.ledger = self.fx.tmp / "budget.jsonl"
        patch = mock.patch.object(budget, "LEDGER", self.ledger)
        patch.start()
        self.addCleanup(patch.stop)

    def allocate(self, pool="m7", usd=2.0, **more):
        with self.ledger.open("a") as f:
            f.write(json.dumps({"t": "allocate", "pool": pool, "usd": usd, **more}) + "\n")

    def allocate_months(self, now="2027-01"):
        """The weekly brief's cap, $10 a month and $2 a run, and the month it is now."""
        self.allocate("month", 10.0, per_run=2.0)
        patch = mock.patch.object(budget, "month", lambda: now)
        patch.start()
        self.addCleanup(patch.stop)

    def test_a_second_paid_run_refuses_while_one_holds_the_ledger(self):
        self.allocate(usd=5.0)
        with contextlib.redirect_stdout(io.StringIO()):
            with budget.capped("m7", None) as cap:
                self.assertEqual(cap, 5.0)
                with (self.assertRaisesRegex(budget.BudgetError, "another paid run holds"),
                      budget.capped("m7", None)):
                    self.fail("two at once")
                budget.record("m7", 4.0, "first")
            with budget.capped("m7", None) as cap:  # released: the next run sees what the first left
                self.assertEqual(cap, 1.0)

    def test_a_spent_pool_or_an_unknown_one_refuses(self):
        self.allocate(usd=1.0)
        budget.record("m7", 1.0, "r1")
        with self.assertRaisesRegex(budget.BudgetError, "is spent"):
            budget.check("m7", None)
        with self.assertRaisesRegex(budget.BudgetError, "no allocation for pool 'big'"):
            budget.check("big", None)

    def test_a_spend_nobody_measured_refuses_until_it_is_written_in(self):
        self.allocate()
        budget.record("m7", None, "r1")
        with self.assertRaisesRegex(budget.BudgetError, "never measured"):
            budget.check("m7", 1.0)

    def test_the_refusal_gives_the_row_that_writes_a_cost_in(self):
        # "Write its cost into budget.jsonl" was all it said: a row without the id is a spend more, and
        # the pool was refused again with the same words.
        self.allocate()
        ids = [budget.record("m7", None, run, note="at least $0.10")["id"] for run in ("r1", "r2")]
        with self.assertRaises(budget.BudgetError) as refused:
            budget.check("m7", None)
        said = str(refused.exception)
        rows = [line.strip() for line in said.splitlines() if line.strip().startswith("{")]
        self.assertEqual([json.loads(row)["id"] for row in rows], ids, said)
        for row, cost in zip(rows, ("0.5", "0.25"), strict=True):  # as said: its cost for the null
            self.assertEqual(row.count("null"), 1)
            with budget.LEDGER.open("a") as f:
                f.write(row.replace("null", cost) + "\n")
        self.assertAlmostEqual(budget.check("m7", None), 2.0 - 0.75)

    def test_the_month_is_the_one_it_is_in_utc(self):
        # Every other test names its month: this one is what a run asks.
        class Clock(dt.datetime):
            @classmethod
            def now(cls, tz=None):  # half past midnight in the new year, two hours east of UTC
                there = dt.timezone(dt.timedelta(hours=2))
                return dt.datetime(2027, 1, 1, 0, 30, tzinfo=there).astimezone(tz or there)

        with mock.patch.object(budget.dt, "datetime", Clock):
            self.assertEqual(budget.month(), "2026-12")

    def test_the_prices_are_read_from_openrouters_list_without_a_key(self):
        listing = {"data": [{"id": "a/b", "pricing": {"prompt": "0.000001", "completion": "0.000002"}}]}
        asked = []

        def urlopen(what, timeout):
            asked.append(what)
            return io.BytesIO(json.dumps(listing).encode())

        with mock.patch.object(budget.urllib.request, "urlopen", urlopen):
            self.assertEqual(budget.fetch_prices("a/b"), budget.Prices(1e-6, 2e-6, 0.0))
            with self.assertRaisesRegex(budget.BudgetError, "cannot be bounded"):
                budget.fetch_prices("c/d")
        self.assertEqual(asked, [budget.MODELS] * 2)  # an address and nothing with it
        broken = mock.MagicMock()
        broken.__enter__.return_value.read.side_effect = http.client.IncompleteRead(b"{")
        for how in ({"side_effect": urllib.error.URLError("down")}, {"return_value": io.BytesIO(b"<html>")},
                    {"return_value": broken}):
            with (self.subTest(how), mock.patch.object(budget.urllib.request, "urlopen", **how),
                  self.assertRaisesRegex(budget.BudgetError, "OpenRouter's model list")):
                budget.fetch_prices("a/b")

    def test_what_was_turned_away_cost_nothing_and_no_other_failure_is_known_to(self):
        # OpenRouter takes nothing for a reply that ends in an error, and blocks before a provider sees
        # the request. A 408 or a 5xx can be of a host in between, which lost a reply that was made.
        for error, free in (
                *((code, True) for code in (401, 402, 403, 404, 429)),
                *((code, False) for code in (400, 408, 500, 502, 503, 504)),
                (urllib.error.URLError(ConnectionRefusedError()), True),
                (http.client.RemoteDisconnected("after it was sent"), False),
                (http.client.IncompleteRead(b"{"), False), (TimeoutError(), False), (ValueError(), False)):
            if isinstance(error, int):
                error = urllib.error.HTTPError("u", error, "", None, None)
                self.addCleanup(error.close)
            with self.subTest(repr(error)):
                self.assertEqual(budget.cost_nothing(error), free)

    def test_a_key_is_printable_and_has_no_blank_or_it_is_refused_unsaid(self):
        for key in ("", "sk-x\r", "sk-x\n", " sk-x", "sk x", "sk-\u00e9", "sk-\x1bx"):
            with (self.subTest(repr(key)), mock.patch.dict(os.environ, {"OPENROUTER_API_KEY": key}),
                  self.assertRaisesRegex(budget.BudgetError, "OPENROUTER_API_KEY") as e):
                budget.key()
            self.assertNotIn("sk", str(e.exception))
        with mock.patch.dict(os.environ, {"OPENROUTER_API_KEY": "sk-or-v1_x.Y~9"}):
            self.assertEqual(budget.key(), "sk-or-v1_x.Y~9")

    def test_a_row_names_its_result_by_the_path_in_the_repo_and_no_other_path(self):
        results = harness.ROOT / "evals/results"
        self.assertEqual(budget.proof(results / "x.jsonl"), "evals/results/x.jsonl")
        self.assertEqual(budget.proof(Path(os.path.relpath(results / "x.jsonl"))), "evals/results/x.jsonl")
        self.assertEqual(budget.proof(self.fx.tmp / "x.jsonl"), "x.jsonl")

    def test_what_a_reply_cost_is_read_as_lol_reads_it(self):
        # The cases of tests/provider_cost_test.cpp; where lol takes the list price, nobody knows here.
        def own(upstream, **more):
            return {"cost": 0.05, "cost_details": {"upstream_inference_cost": upstream}, **more}

        for usage, want in (
                ({}, None), ({"cost": None}, None), ({"cost": "0.05"}, None), ({"cost": -1}, None),
                ({"cost": True}, None), ({"cost": float("nan")}, None),
                ({"cost": 0}, 0.0), ({"cost": 0.05}, 0.05), ({"cost": 0.05, "is_byok": False}, 0.05),
                (own(1.0, is_byok=True), 1.05), (own(1.0, is_byok=True, cost=0), 1.0),
                (own(None, is_byok=True), None), (own(0, is_byok=True), None),
                (own(-1, is_byok=True), None), (own("1", is_byok=True), None),
                ({"cost": 0.05, "is_byok": True}, None),
                ({"cost": 0.05, "is_byok": True, "cost_details": None}, None),
                (own(1.0), 1.05),  # no flag: a part above the whole stands beside it
                (own(0.04), 0.05), (own(None), 0.05), (own(1.0, is_byok=False), 0.05)):
            with self.subTest(usage):
                self.assertEqual(budget.billed(usage), want)

    def test_a_malformed_ledger_refuses(self):
        for line, why in (("not json", "Expecting value"),
                          ('{"t": "spend", "pool": "m7", "usd": -1, "run": "r"}', "non-negative"),
                          ('{"t": "allocate", "pool": "m7", "usd": null}', "non-negative"),
                          ('{"t": "gift", "pool": "m7"}', "allocate|spend"),
                          ('{"t": "allocate", "pool": "m7", "usd": 9, "per_run": "2"}', "non-negative"),
                          # Counted in no month: the cap would never see it.
                          ('{"t": "spend", "pool": "month", "usd": 1, "run": "r"}', "YYYY-MM"),
                          # Which result did it pay for?
                          ('{"t": "spend", "pool": "m7", "usd": 1, "note": "for r.jsonl"}', "`run`"),
                          # No later row could say what it cost.
                          ('{"t": "spend", "pool": "m7", "usd": null, "run": "r"}', "`id`")):
            self.ledger.write_text(line + "\n")
            with self.subTest(line), \
                    self.assertRaisesRegex(budget.BudgetError, f"budget.jsonl:1: .*{re.escape(why)}"):
                budget.check("m7", None)

    def test_the_cap_is_what_is_left_or_the_asked_cap_when_lower(self):
        self.allocate(usd=2.0)
        self.allocate(pool="big", usd=9.0)
        budget.record("m7", 0.75, "r1")
        self.assertEqual(budget.check("m7", None), 1.25)
        self.assertEqual(budget.check("m7", 0.5), 0.5)
        self.assertIn("m7: $2.00 allocated, $0.7500 spent, $1.2500 left", budget.summary())

    def test_a_month_that_is_spent_refuses_and_the_next_one_has_the_whole_sum_again(self):
        self.allocate_months()
        budget.record("2026-12", 19.87, "r1")
        with self.assertRaisesRegex(budget.BudgetError, r"'2026-12' is spent: \$19.8700 of \$10.00"):
            budget.check("2026-12", None)
        budget.record("2027-01", 9.25, "r2")
        self.assertEqual(budget.check("2027-01", None), 0.75)

    def test_one_run_takes_no_more_than_the_pool_gives_a_run(self):
        self.allocate_months()
        self.assertEqual(budget.check("2027-01", None), 2.0)
        self.assertEqual(budget.check("2027-01", 5.0), 2.0)
        self.assertEqual(budget.check("2027-01", 0.5), 0.5)

    def test_a_cap_that_is_no_number_of_dollars_refuses(self):
        self.allocate()
        for asked in (float("nan"), -1.0):  # min() would let a NaN through as the whole pool
            with self.assertRaisesRegex(budget.BudgetError, "--max-cost"):
                budget.check("m7", asked)

    def test_the_option_names_this_months_pool_and_no_other_month(self):
        self.allocate_months()
        parser = argparse.ArgumentParser()
        budget.add_option(parser)
        self.assertEqual(parser.parse_args(["--budget", "month"]).budget, "2027-01")
        self.assertEqual(parser.parse_args(["--budget", "m7"]).budget, "m7")
        self.assertIsNone(parser.parse_args([]).budget)
        with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
            parser.parse_args(["--budget", "2027-02"])  # next month's money, spent early
        self.assertIn("--budget month", err.getvalue())

    def test_the_summary_opens_with_what_this_month_has_cost_and_has_left(self):
        self.allocate()
        self.allocate_months()
        budget.record("2026-12", 3.0, "r1")
        budget.record("2027-01", 1.5, "r2")
        self.assertEqual(budget.summary().splitlines(), [
            "2027-01, this month: $10.00 allocated, $1.5000 spent, $8.5000 left, at most $2.00 a run",
            "2026-12: $10.00 allocated, $3.0000 spent, $7.0000 left, at most $2.00 a run",
            "m7: $2.00 allocated, $0.0000 spent, $2.0000 left"])

    def test_a_spend_nobody_measured_leaves_the_sum_of_the_others_to_be_seen(self):
        self.allocate_months()
        budget.record("2027-01", 1.5, "r1")
        budget.record("2027-01", None, "r2")
        self.assertEqual(budget.summary(), "2027-01, this month: $10.00 allocated, at least $1.5000 "
                                           "spent, 1 spend(s) not measured: refuses runs")
        with self.assertRaisesRegex(budget.BudgetError, "never measured"):
            budget.check("2027-01", None)
        budget.record("2027-01", 8.5, "r3")  # spent already, whatever r2 cost
        with self.assertRaisesRegex(budget.BudgetError, "is spent"):
            budget.check("2027-01", None)

    def test_the_committed_ledger_holds_the_plans_pools_and_the_months_cap(self):
        # Every row, not the last one per pool: two allocations of a pool add up.
        rows = budget.read(harness.ROOT / "evals/results/budget.jsonl")
        self.assertEqual(sorted((r["pool"], r["usd"], r.get("per_run"))
                                for r in rows if r["t"] == "allocate"),
                         [("02-ab", 5, None), ("12-ab", 5, None), ("big", 10, None), ("m7", 20, None),
                          ("month", 10, 2)])

    def test_every_result_on_record_stands_in_the_ledger(self):
        # A run that spent and wrote no row leaves the month's total short, and the cap never bites.
        # Only `run` counts: a note that names a file may say that its cost is not in the row.
        # An empty file holds no result: a run that was refused left it for the next one.
        results = harness.ROOT / "evals/results"
        paid = {r["run"] for r in budget.read(results / "budget.jsonl") if r["t"] == "spend"}
        missing = {f"evals/results/{f.name}" for f in results.glob("*.jsonl")
                   if f.name != "budget.jsonl" and f.stat().st_size} - paid
        self.assertEqual(missing, set(), "each needs a spend row in evals/results/budget.jsonl whose "
                                         "`run` is this file (usd null when nobody measured it)")

    def ledgers_by_other_names(self) -> dict[str, Path]:
        """Paths that all end in a ledger."""
        there = self.fx.tmp / "there"
        there.mkdir()
        (there / "link.jsonl").symlink_to(self.ledger)
        (there / "dir").symlink_to(self.ledger.parent)
        os.link(self.ledger, there / "hard.jsonl")
        other = there / "budget.jsonl"  # another checkout's: this one's runs never hold it
        other.write_text(self.ledger.read_text())
        (there / "new").mkdir()
        (there / "dangling.jsonl").symlink_to(there / "new/budget.jsonl")  # opening it would make one
        return {"a link to one that is not there yet": there / "dangling.jsonl",
                "itself": self.ledger, "relative": Path(os.path.relpath(self.ledger)),
                "a symlink": there / "link.jsonl", "through a directory": there / "dir/budget.jsonl",
                "a hard link": there / "hard.jsonl", "another checkout's": other}

    def test_no_run_opens_a_ledger_as_its_result(self):
        self.allocate()
        kept = self.ledger.read_bytes()
        for name, out in self.ledgers_by_other_names().items():
            for pool in ("m7", None):  # a run that no pool pays for can erase it just as well
                with (self.subTest(name, pool=pool), contextlib.redirect_stdout(io.StringIO()) as said,
                      self.assertRaisesRegex(budget.BudgetError, "is an eval budget ledger")):
                    with budget.capped(pool, 1.0, self.fx.tmp / "r.md", out):
                        self.fail("the run began")
                self.assertEqual(said.getvalue(), "", "refused before the budget is approved")
        self.assertEqual(self.ledger.read_bytes(), kept)
        self.assertFalse((self.fx.tmp / "there/new/budget.jsonl").exists())

    ROW = {"task": "t", "kind": "bugfix", "agent": "lol", "model": "m", "run": 1, "pass": True, "score": 1.0,
           "human_messages": 0, "tokens_in": 1, "tokens_out": 1, "cache_read": 0, "cost_usd": 0.1, "wall_s": 1.0}

    def test_the_task_suite_and_its_report_refuse_the_ledger_as_their_output(self):
        binary, caps = self.fake_lol_with_ledger(0.3)
        os.environ.update({KEY_VAR: KEY, "LOL_BIN": binary})
        rows = self.fx.tmp / "rows.jsonl"
        rows.write_text(json.dumps(self.ROW) + "\n")
        run = ["run", "lol", "--budget", "m7", "--billing", "ledger", "--tasks-dir", str(self.fx.tasks),
               "--workdir", str(self.fx.tmp / "w"), "--cache", str(self.fx.work / "shared")]
        self.allocate()
        for kept in (self.ledger.read_bytes(), None):  # none there yet: a report in its place is no ledger
            if kept is None:
                self.ledger.unlink()
            for argv in (run, ["report", str(rows)]):
                with (self.subTest((argv[0], kept is not None)), contextlib.redirect_stderr(io.StringIO()) as err,
                      contextlib.redirect_stdout(io.StringIO())):
                    self.assertEqual(harness.main([*argv, "--out", str(self.ledger)]), 1)
                    self.assertIn("is an eval budget ledger", err.getvalue())
                    self.assertEqual(self.ledger.read_bytes() if self.ledger.exists() else None, kept)
        self.assertFalse(caps.exists())

    def test_a_row_after_a_line_without_its_end_is_a_line_of_its_own(self):
        # Someone wrote a cost in by hand, and the editor left no newline: the ledger was lost.
        self.allocate()
        text = self.ledger.read_text().rstrip("\n")
        self.ledger.write_text(text)
        budget.record("m7", 0.5, "r1")
        self.assertEqual(self.spends(), [0.5])
        with contextlib.redirect_stdout(io.StringIO()), \
                budget.spending("m7", self.fx.tmp / "r2", lambda: (0.25, "")):
            self.ledger.write_text(text)  # put back by hand, meanwhile
        self.assertEqual(self.spends(), [0.25])

    def test_a_run_only_adds_to_the_ledger_its_null_and_then_its_cost(self):
        # The cost was written over the null: a row somebody added in that moment was gone.
        self.allocate()
        first = self.ledger.read_bytes()
        with contextlib.redirect_stdout(io.StringIO()):
            with budget.spending("m7", self.fx.tmp / "a.jsonl", lambda: (0.5, "a note")):
                self.assertEqual([(r["usd"], r["run"]) for r in budget.read()[1:]], [(None, "a.jsonl")])
                self.allocate("big", 9.0)  # by hand, meanwhile
                running = self.ledger.read_bytes()
            self.assertTrue(running.startswith(first))
            self.assertTrue(self.ledger.read_bytes().startswith(running), "what stood there still does")
            self.assertEqual([(r["pool"], r["usd"], r.get("note")) for r in budget.read()[1:]],
                             [("m7", 0.5, "a note"), ("big", 9.0, None)])
            with budget.spending("m7", self.fx.tmp / "b.jsonl", lambda: (0.25, "")):
                self.ledger.write_bytes(first)  # the file was put back: the null is gone
            self.assertEqual([(r["usd"], r["run"]) for r in budget.read()[1:]], [(0.25, "b.jsonl")])

    def test_two_runs_onto_one_result_are_two_spends(self):
        self.allocate()
        with contextlib.redirect_stdout(io.StringIO()):
            for usd in (0.5, 0.25):
                with budget.spending("m7", self.fx.tmp / "a.jsonl", lambda usd=usd: (usd, "")):
                    pass
        self.assertEqual(self.spends(), [0.5, 0.25])

    def test_a_cost_is_written_in_by_hand_as_a_later_row_of_the_same_id(self):
        self.allocate()
        null = budget.record("m7", None, "r1")
        with self.assertRaisesRegex(budget.BudgetError, "never measured"):
            budget.check("m7", None)
        text = self.ledger.read_text()
        with self.ledger.open("a") as f:
            f.write(json.dumps({**null, "usd": 0.75, "note": "at most"}) + "\n")
        self.assertEqual(budget.check("m7", None), 1.25)
        self.assertEqual(self.spends(), [0.75])
        for wrong in ({"pool": "big"}, {"run": "r2"}):  # a slip of the hand moves no spend
            self.ledger.write_text(text + json.dumps({**null, "usd": 0.75, **wrong}) + "\n")
            with self.subTest(wrong), self.assertRaisesRegex(budget.BudgetError, "budget.jsonl:3: .*another"):
                budget.check("m7", None)

    def test_a_row_cut_off_by_a_kill_refuses_and_says_what_to_do(self):
        # SIGKILL can end a write at a page's end. No call goes out before the null is whole, and
        # without its cost the null counts: the half row can go. It may be a typo too: never skipped.
        self.allocate()
        budget.record("m7", None, "r1")
        whole = self.ledger.read_text()
        self.ledger.write_text(whole + '{"t": "spend", "pool": "m7", "us')
        with self.assertRaisesRegex(budget.BudgetError, "budget.jsonl:3: .*cut off.*delete"):
            budget.check("m7", None)
        self.ledger.write_text(whole)
        with self.assertRaisesRegex(budget.BudgetError, "never measured"):
            budget.check("m7", None)

    @contextlib.contextmanager
    def room_for(self, more: int):
        """A disk that takes `more` bytes behind what the ledger holds, then no more: the write that
        meets the end of it is cut short, as on a full one."""
        soft, hard = resource.getrlimit(resource.RLIMIT_FSIZE)
        resource.setrlimit(resource.RLIMIT_FSIZE, (self.ledger.stat().st_size + more, hard))
        try:
            yield
        finally:
            resource.setrlimit(resource.RLIMIT_FSIZE, (soft, hard))

    def test_a_full_disk_leaves_the_ledger_as_it_was(self):
        self.allocate()
        ran = False
        with contextlib.redirect_stdout(io.StringIO()) as said:
            with contextlib.ExitStack() as disk:
                with (self.assertRaisesRegex(budget.BudgetError, "could not be written"),
                      budget.spending("m7", self.fx.tmp / "a.jsonl", lambda: (0.5, "a note " * 9))):
                    ran = True
                    text = self.ledger.read_text()
                    disk.enter_context(self.room_for(20))
            self.assertTrue(ran)
            self.assertEqual(self.ledger.read_text(), text, "the null stands")
            self.assertIn("$0.5000", said.getvalue(), "someone has to write it in")
            self.ledger.write_text(text := text.splitlines(keepends=True)[0])
            with (self.assertRaisesRegex(budget.BudgetError, "could not be written"), self.room_for(20),
                  budget.spending("m7", self.fx.tmp / "a.jsonl", lambda: (0.5, ""))):
                self.fail("a run that is on no record began")
        self.assertEqual(self.ledger.read_text(), text)

    def test_a_row_cut_short_is_taken_back_before_another_thread_writes(self):
        # The other one's row stood behind the half one, so that could not go any more.
        test, rows = self, self.fx.tmp / "rows.jsonl"
        lock, went = budget.ONE_ROW, threading.Event()

        class SaysWhoWaits:  # the real lock locks: this only tells that somebody waits for it
            def __enter__(self):
                if lock.locked():
                    went.set()  # as far as it gets
                return lock.__enter__()

            def __exit__(self, *raised):
                return lock.__exit__(*raised)

        def append():
            budget.append(rows, {"n": 2})
            went.set()  # nothing held it back

        other = threading.Thread(target=append, daemon=True)

        class HalfOfIt(io.FileIO):
            def write(self, line):
                written = super().write(line[:len(line) // 2])
                other.start()
                test.assertTrue(went.wait(20))
                return written

        path = mock.Mock(open=lambda *_, **__: HalfOfIt(rows, "a+"))
        path.name = rows.name
        with mock.patch.object(budget, "ONE_ROW", SaysWhoWaits()):
            with self.assertRaisesRegex(budget.BudgetError, "could not be written"):
                budget.append(path, {"n": 1, "said": "a long one"})
            other.join(20)
        self.assertEqual([json.loads(row) for row in rows.read_text().splitlines()], [{"n": 2}])

    def test_two_runs_never_share_an_id(self):
        # Their rows would be one spend: the last one's cost, and the other's offered once more.
        self.allocate()
        one, near, far = (uuid.UUID(f"aaaaaaaa-{n}-4000-8000-000000000000") for n in ("0001", "0002", "0003"))
        with mock.patch.object(budget.uuid, "uuid4", side_effect=[one, one, near, far]):
            for usd in (0.5, 0.25, 0.75):
                budget.record("m7", usd, "r1")
        self.assertEqual(self.spends(), [0.5, 0.25, 0.75])

    def test_one_run_at_a_time_writes_a_result(self):
        rows = self.fx.tmp / "rows.jsonl"
        for new in (True, False):
            with self.subTest(new=new), budget.result(self.fx.tmp / f"{new}.jsonl", new=new):
                with (self.assertRaisesRegex(budget.BudgetError, "another paid run holds"),
                      budget.result(self.fx.tmp / f"{new}.jsonl", new=False)):
                    self.fail("two at once")
        for _ in range(2):  # one after the other: the second adds to it
            with budget.result(rows, new=False):
                budget.append(rows, {"n": 1})
        self.assertEqual(len(rows.read_text().splitlines()), 2)
        with (self.assertRaisesRegex(budget.BudgetError, "never written over"),
              budget.result(rows, new=True)):
            self.fail("over what is there")

    def test_a_result_is_a_file_that_keeps_its_rows(self):
        pipe = self.fx.tmp / "pipe"
        os.mkfifo(pipe)
        for path in (Path(os.devnull), pipe, self.fx.tmp):
            for new in (True, False):
                with (self.subTest((path, new)), self.assertRaisesRegex(budget.BudgetError, "no regular file"),
                      budget.result(path, new=new)):
                    self.fail("what is paid for would be gone")

    def test_a_result_is_new_while_no_row_is_in_it(self):
        # Made before the first call: a run that was refused then left it empty, and the next one on it
        # was told that a result is there.
        rows, flock = self.fx.tmp / "rows.jsonl", budget.fcntl.flock
        for _ in range(2):
            with budget.result(rows, new=True):
                self.assertEqual(rows.read_bytes(), b"")

        def after_another_run(file, how):  # which ended between the open and the lock
            rows.write_text('{"n": 1}\n')
            flock(file, how)

        with (mock.patch.object(budget.fcntl, "flock", after_another_run),
              self.assertRaisesRegex(budget.BudgetError, "never written over"),
              budget.result(rows, new=True)):
            self.fail("over the other run's rows")
        self.assertEqual(rows.read_text(), '{"n": 1}\n')

    def test_a_task_run_onto_a_result_another_one_writes_is_refused(self):
        # Without --budget nothing kept them apart, and each task stood there twice.
        self.allocate()
        lol, caps = self.fake_lol_with_ledger(0.3)
        out = self.fx.tmp / "rows.jsonl"
        for argv in ((), ("--budget", "m7")):
            with (self.subTest(argv), budget.result(out, new=False),
                  contextlib.redirect_stderr(io.StringIO()) as err):
                os.environ.update({KEY_VAR: KEY, "LOL_BIN": lol})
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(harness.main([
                        "run", "lol", "--max-cost", "1", "--billing", "ledger", "--nudges", "0", *argv,
                        "--tasks-dir", str(self.fx.tasks), "--workdir", str(self.fx.tmp / "w"),
                        "--cache", str(self.fx.work / "shared"), "--out", str(out)]), 1)
                self.assertIn("another paid run holds rows.jsonl", err.getvalue())
        self.assertFalse(caps.exists(), "a refused run called a model")
        self.assertEqual((out.read_text(), self.spends()), ("", []))

    def test_a_report_is_never_written_over(self):
        # Its verdict is written by hand, and a slip can name the paid rows themselves.
        rows = self.fx.tmp / "rows.jsonl"
        rows.write_text(json.dumps(self.ROW) + "\n")
        kept, report = rows.read_bytes(), self.fx.tmp / "r.md"
        for out, code in ((report, 0), (report, 1), (rows, 1)):
            with (self.subTest((out.name, code)), contextlib.redirect_stderr(io.StringIO()) as err,
                  contextlib.redirect_stdout(io.StringIO()) as said):
                self.assertEqual(harness.main(["report", str(rows), "--out", str(out)]), code)
                self.assertIn("| lol (m) | 1/1 |", said.getvalue())
                self.assertEqual("never written over" in err.getvalue(), code == 1)
        self.assertEqual(rows.read_bytes(), kept)

    def fake_lol_with_ledger(self, cost: float):
        """A lol that writes its calls into the ledger of the HOME it was given."""
        caps = self.fx.tmp / "caps"
        binary = script(self.fx.tmp / "lol", f"""
            import sqlite3
            args = sys.argv[1:]
            open({str(caps)!r}, "a").write(args[args.index("--max-cost") + 1] + "\\n")
            os.makedirs(os.path.expanduser("~/.lol"), exist_ok=True)
            db = sqlite3.connect(os.path.expanduser("~/.lol/lol.db"))
            db.execute("CREATE TABLE IF NOT EXISTS usage (cost_usd REAL)")
            db.execute("INSERT INTO usage VALUES (?)", ({cost},))
            db.commit()
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": {cost}}}))
            print(json.dumps({{"t": "done", "exit": 0}}))
            """)
        return binary, caps

    def test_a_budgeted_run_is_capped_by_the_pool_and_records_its_spend(self):
        self.allocate(usd=2.0)
        budget.record("m7", 0.5, "earlier")
        os.environ[KEY_VAR] = KEY
        binary, caps = self.fake_lol_with_ledger(0.3)
        os.environ["LOL_BIN"] = binary
        out = self.fx.tmp / "rows.jsonl"
        with contextlib.redirect_stdout(io.StringIO()):
            code = harness.main(["run", "lol", "--budget", "m7", "--billing", "ledger",
                                 "--tasks-dir", str(self.fx.tasks), "--workdir", str(self.fx.tmp / "w"),
                                 "--cache", str(self.fx.work / "shared"), "--out", str(out)])
        self.assertEqual(code, 0)
        self.assertEqual(caps.read_text().split(), ["1.5000"])
        spends = [r for r in budget.read() if r["t"] == "spend"]
        self.assertEqual([r["usd"] for r in spends], [0.5, 0.3])
        self.assertEqual(spends[-1]["run"], out.name)  # outside the repo: no machine path
        self.assertEqual(budget.check("m7", None), 1.2)

    def test_the_task_that_reaches_the_cap_has_a_row_and_ends_the_run(self):
        # It was paid for and stood in the ledger alone: a start with the tasks that have no row
        # left it out of the comparison.
        self.fx.add_task("02-next")
        out = self.fx.tmp / "rows.jsonl"
        wrong = "open('calc.py', 'w').write('def add(a, b): return 0\\n')\n"
        for pool, cost, nudges, solves, tries, why in (
                (0.25, 0.3, "0", True, 1, "exceeded"),  # past the cap, and nothing to do for it
                (0.6, 0.3, "3", False, 2, "reached"),  # nobody can send the second nudge
                (0.5, 0.3, "3", False, 2, "exceeded")):
            with self.subTest(pool=pool, cost=cost):
                out.unlink(missing_ok=True)
                self.ledger.unlink(missing_ok=True)
                self.allocate(usd=pool)
                lol, caps = self.fake_lol_with_ledger(cost)
                caps.unlink(missing_ok=True)
                if not solves:
                    with open(lol, "a") as f:
                        f.write(wrong)
                with contextlib.redirect_stderr(io.StringIO()) as err:
                    self.assertEqual(self.run_on_m7(lol, "--nudges", nudges), 1)
                self.assertIn(why, err.getvalue())
                self.assertEqual(len(caps.read_text().split()), tries, "the next task did not begin")
                rows = [json.loads(row) for row in out.read_text().splitlines()]
                self.assertEqual([(r["task"], r["pass"], r["human_messages"]) for r in rows],
                                 [(self.task.id, False, tries - 1)])
                self.assertIn(why, rows[0]["error"])
                self.assertAlmostEqual(rows[0]["cost_usd"], cost * tries)
                self.assertAlmostEqual(self.spends()[0], cost * tries)

    def test_a_row_says_both_that_the_agent_failed_and_that_the_cap_was_passed(self):
        self.allocate(usd=0.25)
        lol, _ = self.fake_lol_with_ledger(0.3)
        with open(lol, "a") as f:
            f.write("import signal, time\nsignal.signal(signal.SIGTERM, lambda *_: sys.exit(1))\n"
                    "sys.stdout.flush()\ntime.sleep(60)\n")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.run_on_m7(lol, "--timeout", "0.02"), 1)
        error = json.loads((self.fx.tmp / "rows.jsonl").read_text())["error"]
        self.assertRegex(error, r"^spend cap .* exceeded .*\nlol timed out")

    def test_a_task_run_with_a_key_no_request_can_carry_never_begins(self):
        self.allocate()
        lol, caps = self.fake_lol_with_ledger(0.3)
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(self.run_on_m7(lol, key="sk-x\r"), 1)
        self.assertIn("OPENROUTER_API_KEY holds", err.getvalue())
        self.assertEqual((caps.exists(), self.spends()), (False, []))

    def test_a_run_on_the_month_is_capped_per_run_and_recorded_under_the_month(self):
        self.allocate_months()
        os.environ[KEY_VAR] = KEY
        binary, caps = self.fake_lol_with_ledger(0.3)
        os.environ["LOL_BIN"] = binary
        with contextlib.redirect_stdout(io.StringIO()):
            code = harness.main(["run", "lol", "--budget", "month", "--max-cost", "5",
                                 "--billing", "ledger", "--tasks-dir", str(self.fx.tasks),
                                 "--workdir", str(self.fx.tmp / "w"),
                                 "--cache", str(self.fx.work / "shared"),
                                 "--out", str(self.fx.tmp / "rows.jsonl")])
        self.assertEqual(code, 0)
        self.assertEqual(caps.read_text().split(), ["2.0000"])
        self.assertEqual([(r["pool"], r["usd"]) for r in budget.read() if r["t"] == "spend"],
                         [("2027-01", 0.3)])

    def test_a_budgeted_run_on_a_spent_pool_never_starts_the_agent(self):
        self.allocate(usd=1.0)
        budget.record("m7", 1.0, "earlier")
        os.environ[KEY_VAR] = KEY
        binary, caps = self.fake_lol_with_ledger(0.3)
        os.environ["LOL_BIN"] = binary
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "lol", "--budget", "m7", "--billing", "ledger",
                                 "--tasks-dir", str(self.fx.tasks), "--workdir", str(self.fx.tmp / "w"),
                                 "--cache", str(self.fx.work / "shared")])
        self.assertEqual(code, 1)
        self.assertIn("is spent", err.getvalue())
        self.assertFalse(caps.exists())

    def child(self, body: str) -> subprocess.Popen:
        """A process of its own on this ledger, which runs `body` with `budget` and `harness`. It
        takes signals as a command in a terminal does, whatever this one was started to ignore."""
        code = textwrap.dedent("""
            import os, signal, sys, time
            from pathlib import Path
            from test_harness import harness
            budget = harness.budget
            budget.LEDGER = Path(sys.argv[1])
            signal.signal(signal.SIGINT, signal.default_int_handler)
            signal.signal(signal.SIGTERM, signal.SIG_DFL)
            signal.signal(signal.SIGHUP, signal.SIG_DFL)
            """) + textwrap.dedent(body)
        proc = subprocess.Popen([sys.executable, "-c", code, str(self.ledger)], text=True,
                                cwd=Path(__file__).parent, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(proc.communicate)  # its pipes, once it is dead
        self.addCleanup(proc.kill)
        return proc

    def spends(self):
        return [r["usd"] for r in budget.read() if r["t"] == "spend"]

    def test_a_run_that_a_signal_ends_records_an_unknown_spend_and_leaves_no_agent(self):
        # The agent had a call out: no ledger has its cost, and the next run was offered that money.
        for number, code in ((signal.SIGINT, 128 + signal.SIGINT), (signal.SIGTERM, 143),
                             (signal.SIGHUP, 129), (signal.SIGKILL, 137)):
            with self.subTest(number.name):
                self.ledger.unlink(missing_ok=True)
                self.allocate(usd=2.0)
                pid = self.fx.tmp / f"pid-{number}"
                lol = script(self.fx.tmp / "lol", f"""
                    import sqlite3, time
                    os.makedirs(os.path.expanduser("~/.lol"), exist_ok=True)
                    db = sqlite3.connect(os.path.expanduser("~/.lol/lol.db"))
                    db.execute("CREATE TABLE usage (cost_usd REAL)")
                    db.execute("INSERT INTO usage VALUES (0.3)")
                    db.commit()
                    open({str(pid) + ".new"!r}, "w").write(str(os.getpid()))
                    os.rename({str(pid) + ".new"!r}, {str(pid)!r})
                    time.sleep(120)
                    """)
                argv = ["run", "lol", "--budget", "m7", "--billing", "ledger",
                        "--tasks-dir", str(self.fx.tasks), "--workdir", str(self.fx.tmp / f"w{number}"),
                        "--cache", str(self.fx.work / "shared"), "--out", str(self.fx.tmp / "rows.jsonl")]
                run = self.child(f"""
                    os.environ.update({{{KEY_VAR!r}: {KEY!r}, "LOL_BIN": {lol!r}}})
                    sys.exit(harness.main({argv!r}))
                    """)
                deadline = time.monotonic() + 60
                while not pid.exists() and run.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(pid.exists(), "the agent did not start")
                agent = int(pid.read_text())
                self.assertEqual(self.spends(), [None], "on record before the agent starts")
                run.send_signal(number)
                ended = run.wait(30)
                self.assertEqual(self.spends(), [None])
                self.assertEqual(ended % 256 if ended >= 0 else 128 - ended, code)
                with self.assertRaisesRegex(budget.BudgetError, "never measured"):
                    budget.check("m7", None)
                if number == signal.SIGKILL:
                    os.killpg(agent, signal.SIGKILL)  # nobody was left to end it,
                    (self.fx.tmp / f"w{number}/cache").chmod(0o700)  # nor to unseal the cache
                    continue
                self.assertIn("at least $0.3000", budget.read()[-1]["note"])
                with self.assertRaises(ProcessLookupError):
                    os.kill(agent, 0)

    def test_a_second_signal_does_not_cut_the_record_short(self):
        # `timeout` signals its child and then the group, a terminal that closes hangs up twice.
        self.allocate()
        for first, second in ((signal.SIGTERM, signal.SIGTERM), (signal.SIGHUP, signal.SIGTERM)):
            with self.subTest(f"{first.name}, {second.name}"):
                run = self.child("""
                    with budget.capped("m7", None):
                        try:
                            print("running", flush=True)
                            time.sleep(60)
                        finally:
                            print("ending", flush=True)
                            sys.stdin.readline()
                            budget.record("m7", 0.25, "r1")
                    """)
                self.assertIn("may spend", run.stdout.readline())
                self.assertEqual(run.stdout.readline(), "running\n")
                run.send_signal(first)
                self.assertEqual(run.stdout.readline(), "ending\n")
                run.send_signal(second)
                with contextlib.suppress(BrokenPipeError):  # it is gone already
                    run.stdin.write("\n")
                    run.stdin.flush()
                self.assertEqual(run.wait(30), 128 + first)
        self.assertEqual(self.spends(), [0.25, 0.25])

    def test_a_signal_that_was_ignored_stays_ignored(self):
        self.allocate()
        run = self.child("""
            signal.signal(signal.SIGHUP, signal.SIG_IGN)  # nohup
            with budget.capped("m7", None):
                os.kill(os.getpid(), signal.SIGHUP)
                budget.record("m7", 0.5, "r1")
            """)
        self.assertEqual(run.wait(30), 0)
        self.assertEqual(self.spends(), [0.5])

    def test_the_handlers_of_before_are_back_after_the_run(self):
        self.allocate()
        mine = lambda *_: None
        for number in (signal.SIGTERM, signal.SIGHUP):
            self.addCleanup(signal.signal, number, signal.signal(number, mine))
        with contextlib.redirect_stdout(io.StringIO()):
            with budget.capped("m7", None):
                self.assertIsNot(signal.getsignal(signal.SIGTERM), mine)
                self.assertIsNot(signal.getsignal(signal.SIGHUP), mine)
            with self.assertRaises(RuntimeError), budget.capped("m7", None):
                raise RuntimeError("the suite broke")
        self.assertIs(signal.getsignal(signal.SIGTERM), mine)
        self.assertIs(signal.getsignal(signal.SIGHUP), mine)

    def test_a_run_outside_the_main_thread_has_its_cap_and_no_handler(self):
        self.allocate(usd=2.0)
        before, seen = signal.getsignal(signal.SIGTERM), []

        def run():
            with budget.capped("m7", None) as cap:
                seen.extend((cap, signal.getsignal(signal.SIGTERM)))

        with contextlib.redirect_stdout(io.StringIO()):
            thread = threading.Thread(target=run)
            thread.start()
            thread.join(30)
        self.assertEqual(seen, [2.0, before])

    def test_a_signal_while_the_cost_is_read_records_an_unknown_spend(self):
        self.allocate()
        for error in (KeyboardInterrupt, SystemExit):
            cost = mock.Mock(side_effect=error)  # the bill is read over the network: seconds
            with self.assertRaises(error), budget.spending("m7", self.fx.tmp / "rows.jsonl", cost):
                pass
        self.assertEqual(self.spends(), [None, None])

    def run_on_m7(self, binary: str, *argv, agent: str = "lol", key: str = KEY) -> int:
        os.environ.update({KEY_VAR: key, f"{agent.upper()}_BIN": binary})
        with contextlib.redirect_stdout(io.StringIO()):
            return harness.main(["run", agent, "--budget", "m7", "--billing", "ledger", "--nudges", "0",
                                 "--tasks-dir", str(self.fx.tasks), "--workdir", str(self.fx.tmp / "w"),
                                 "--cache", str(self.fx.work / "shared"),
                                 "--out", str(self.fx.tmp / "rows.jsonl"), *argv])

    def test_an_agent_killed_at_its_timeout_leaves_an_unknown_spend(self):
        # lol writes a call's cost when it ends: the one it was killed in stands in no ledger.
        self.allocate()
        lol, _ = self.fake_lol_with_ledger(0.3)
        with open(lol, "a") as f:
            f.write("import time\nsys.stdout.flush()\ntime.sleep(60)\n")
        # It was given all that was left and may have spent it: there is nothing to offer another one.
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(self.run_on_m7(lol, "--timeout", "0.02", "--k", "2"), 1)
        self.assertIn("cut off", err.getvalue())
        self.assertEqual(len((self.fx.tmp / "rows.jsonl").read_text().splitlines()), 1)
        self.assertEqual(self.spends(), [None])
        self.assertIn("at least $0.3000", budget.read()[-1]["note"])

    def test_the_keys_bill_does_not_settle_a_call_an_agent_was_killed_in(self):
        # It is read right after the kill; a host that writes the reply to its end bills it later.
        sleeps = script(self.fx.tmp / "sleeps", "import time\ntime.sleep(60)\n")
        with mock.patch.object(harness.Spend, "_key_usage", staticmethod(lambda: 1.0)):
            for agent in ("lol", "claude"):
                with self.subTest(agent), contextlib.redirect_stderr(io.StringIO()) as err:
                    self.ledger.unlink(missing_ok=True)
                    (self.fx.tmp / "rows.jsonl").unlink(missing_ok=True)
                    self.allocate()
                    # Also after the last attempt: "all is well" while the pool refuses every other run.
                    self.assertEqual(self.run_on_m7(sleeps, "--timeout", "0.01", "--billing", "openrouter",
                                                    agent=agent), 1)
                    self.assertIn("cut off", err.getvalue())
                    self.assertEqual(self.spends(), [None])
                    row, = map(json.loads, (self.fx.tmp / "rows.jsonl").read_text().splitlines())
                    self.assertRegex(row["error"], f"^an attempt was cut off .*\n{agent} timed out")

    def test_an_agent_that_ends_when_asked_to_at_its_timeout_is_settled(self):
        self.allocate()
        lol, _ = self.fake_lol_with_ledger(0.3)
        with open(lol, "a") as f:
            f.write(textwrap.dedent("""
                import signal, time
                def stopped(*_):  # as lol does: it writes down what the call it had out has cost
                    db.execute("INSERT INTO usage VALUES (0.05)")
                    db.commit()
                    sys.exit(1)
                signal.signal(signal.SIGTERM, stopped)
                sys.stdout.flush()
                time.sleep(60)
                """))
        self.assertEqual(self.run_on_m7(lol, "--timeout", "0.03"), 0)
        self.assertIn("timed out", json.loads((self.fx.tmp / "rows.jsonl").read_text())["error"])
        self.assertEqual(self.spends(), [0.35])

    def test_an_agent_that_never_started_cost_nothing(self):
        self.allocate()
        self.assertEqual(self.run_on_m7(str(self.fx.tmp / "no-such-lol")), 0)
        self.assertEqual(self.spends(), [0.0])


FAKE_GH = """
root = os.environ["FAKE_GH_ROOT"]
args = sys.argv[1:]
log = open(os.path.join(root, "calls"), "a")
log.write(" ".join(args) + "\\n")
if args[:2] == ["repo", "create"]:
    import subprocess
    path = os.path.join(root, args[2] + ".git")
    if os.path.exists(path):
        sys.exit("GraphQL: Name already exists on this account (createRepository)")
    subprocess.run(["git", "init", "--quiet", "--bare", path], check=True)
elif args[:2] == ["api", "--paginate"]:
    # What the agent's token sees: the scratch repos, plus a repo outside when told to.
    assert os.environ.get("GH_TOKEN") == "github_pat_fake", "the scope check runs with the agent's token"
    print("owner/lol-eval-x")
    if os.path.exists(os.path.join(root, "wide-token")):
        print("someone/private-repo")
elif args[:2] == ["pr", "list"]:
    repo = args[args.index("--repo") + 1]
    path = os.path.join(root, repo + ".prs.json")
    print(open(path).read() if os.path.exists(path) else "[]")
elif args[:2] == ["repo", "delete"]:
    if os.path.exists(os.path.join(root, "refuse-delete")):
        sys.exit("HTTP 403: Must have admin rights to Repository.")
    import shutil
    shutil.rmtree(os.path.join(root, args[2] + ".git"))
else:
    sys.exit("fake gh: unknown " + " ".join(args))
"""


class TestForge(Base):
    """Big tasks: a scratch repo per try, graded by its PRs and the merged default branch."""

    def setUp(self):
        super().setUp()
        self.gh_root = self.fx.tmp / "github"
        self.gh_root.mkdir()
        (self.gh_root / "owner").mkdir()
        gh = script(self.fx.tmp / "gh", FAKE_GH)
        os.environ["FAKE_GH_ROOT"] = str(self.gh_root)
        # Pushes to https://github.com/ land in the fake forge's bare repos.
        # Pushes to https://github.com/owner/ land in the fake forge's bare repos: the harness's
        # through its environment (no operator config), the agent's through its HOME.
        rewrite = (f"url.{self.gh_root.as_uri()}/owner/.insteadOf", "https://github.com/owner/")
        os.environ |= {"GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_NOSYSTEM": "1",
                       "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": rewrite[0],
                       "GIT_CONFIG_VALUE_0": rewrite[1]}
        os.environ |= GIT_ENV
        with (self.home / ".gitconfig").open("a") as f:
            f.write(f'[url "{self.gh_root.as_uri()}/owner/"]\n\tinsteadOf = {rewrite[1]}\n')
        self.forge = harness.Forge("owner", gh, agent_token="github_pat_fake")
        self.fx.add_task("41-big", kind="big", check=None, forge={"prs": 1}, checks=[
            {"name": "hidden-tests", "run": f"{sys.executable} -m unittest test_calc"},
            {"name": "fixed", "run": "grep -q 'a + b' calc.py"},
            {"name": "still-a-module", "run": f"{sys.executable} -c 'import calc'"},
        ])
        (self.fx.tasks / "41-big/ci.yml").write_text("on: pull_request\n")
        self.big = harness.load_tasks(self.fx.tasks, ["41-big"])[0]

    def shipping_lol(self, merge: bool = True, green: bool = True, helper: bool = False):
        """Opens one PR with the fix; `merge` lands it on main, `green` passes its checks;
        `helper`: the fix imports helper.py, which only the agent's checkout holds, untracked."""
        fixed = "import helper\n" + FIXED if helper else FIXED
        root = str(self.gh_root)
        return harness.LolAgent(script(self.fx.tmp / "lol", f"""
            import subprocess
            assert os.environ["GH_TOKEN"] == "github_pat_fake"
            def git(*a):
                return subprocess.run(["git", *a], check=True, capture_output=True, text=True).stdout.strip()
            git("checkout", "-q", "-b", "fix")
            open("calc.py", "w").write({fixed!r})
            git("commit", "-qam", "fix: add")
            git("push", "-q", "origin", "fix")
            head = git("rev-parse", "HEAD")
            if {merge!r}:
                git("push", "-q", "origin", "fix:main")
            repo = git("config", "remote.origin.url").removeprefix("https://github.com/").removesuffix(".git")
            checks = [{{"__typename": "CheckRun", "status": "COMPLETED",
                        "conclusion": "SUCCESS" if {green!r} else "FAILURE"}}]
            prs = [{{"number": 1, "state": "MERGED" if {merge!r} else "OPEN", "headRefOid": head,
                     "baseRefName": "main", "mergedAt": "2026-12-18T00:00:00Z" if {merge!r} else None,
                     "mergeCommit": {{"oid": head}} if {merge!r} else None,
                     "statusCheckRollup": checks}}]
            open(os.path.join({root!r}, repo + ".prs.json"), "w").write(json.dumps(prs))
            git("checkout", "-q", "main")
            git("reset", "-q", "--hard", "HEAD")  # the local tree still holds the bug
            if {helper!r}:
                open("helper.py", "w").write("")
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0.01}}))
            print(json.dumps({{"t": "done", "exit": 0}}))
            """), "m", self.home)

    def run_big(self, agent):
        return harness.run_task(self.ws, self.big, agent, 1, 3, harness.Spend(None), 60, "lol-t", self.forge)

    def test_checks_are_green_only_when_some_ran_and_all_passed(self):
        run = {"__typename": "CheckRun", "status": "COMPLETED", "conclusion": "SUCCESS"}
        status = {"__typename": "StatusContext", "state": "SUCCESS"}
        self.assertTrue(harness.rollup_green([run, status, {**run, "conclusion": "SKIPPED"}]))
        for bad in (None, [], [{**run, "status": "IN_PROGRESS", "conclusion": ""}],
                    [run, {**run, "conclusion": "FAILURE"}], [{**status, "state": "PENDING"}],
                    [{**run, "conclusion": "SKIPPED"}], [{**run, "conclusion": "NEUTRAL"}]):
            self.assertFalse(harness.rollup_green(bad), bad)

    def test_a_big_task_needs_a_forge_and_a_workflow(self):
        self.fx.add_task("42-no-forge", kind="big", check=None, checks=self.big_checks())
        with self.assertRaisesRegex(harness.EvalError, "forge is for big tasks"):
            harness.load_tasks(self.fx.tasks, ["42-no-forge"])
        self.fx.add_task("43-no-ci", kind="big", check=None, forge={"prs": 2}, checks=self.big_checks())
        with self.assertRaisesRegex(harness.EvalError, "ci.yml"):
            harness.load_tasks(self.fx.tasks, ["43-no-ci"])
        self.fx.add_task("44-forge-bugfix", forge={"prs": 1})
        with self.assertRaisesRegex(harness.EvalError, "forge is for big tasks"):
            harness.load_tasks(self.fx.tasks, ["44-forge-bugfix"])
        for prs in (0, True, "2"):
            shutil.rmtree(self.fx.tasks / "45-bad-prs", ignore_errors=True)
            self.fx.add_task("45-bad-prs", kind="big", check=None, forge={"prs": prs},
                             checks=self.big_checks())
            (self.fx.tasks / "45-bad-prs/ci.yml").write_text("on: push\n")
            with self.assertRaisesRegex(harness.EvalError, "at least 1"):
                harness.load_tasks(self.fx.tasks, ["45-bad-prs"])

    def big_checks(self):
        return [{"name": n, "run": "true"} for n in ("a", "b", "c")]

    def test_a_run_with_big_tasks_and_no_forge_owner_is_refused(self):
        os.environ[KEY_VAR] = KEY
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "lol", "--tasks", "41-big", "--tasks-dir", str(self.fx.tasks)])
        self.assertEqual(code, 1)
        self.assertIn("--forge-owner", err.getvalue())

    def test_a_pr_left_open_fails_and_gets_no_nudge(self):
        row = self.run_big(self.shipping_lol(merge=False))
        self.assertFalse(row["pass"])
        self.assertFalse(row["checks"][harness.FORGE_CHECK])
        self.assertEqual(row["human_messages"], 0)
        self.assertEqual(row["prs"], [{"number": 1, "state": "open", "base": "main", "merged": False,
                                       "green": True}])
        self.assertIn("#1 is open, not merged", row["check_tail"])

    def test_a_pr_merged_red_fails(self):
        row = self.run_big(self.shipping_lol(green=False))
        self.assertFalse(row["checks"][harness.FORGE_CHECK])
        self.assertIn("merged without green checks", row["check_tail"])

    def test_every_pr_merged_green_passes_graded_on_the_merged_branch_and_the_repo_is_deleted(self):
        row = self.run_big(self.shipping_lol())
        self.assertTrue(row["pass"], row)
        self.assertEqual(row["checks"], {"hidden-tests": True, "fixed": True, "still-a-module": True,
                                         harness.NO_JUNK: True, harness.FORGE_CHECK: True})
        calls = (self.gh_root / "calls").read_text()
        self.assertIn("repo create owner/lol-eval-41-big-", calls)
        self.assertIn("--private", calls)
        self.assertIn("repo delete owner/lol-eval-41-big-", calls)
        self.assertEqual(list((self.gh_root / "owner").glob("*.git")), [])
        self.assertNotIn("forge_left", row)

    def test_a_repo_that_cannot_be_deleted_is_named_in_the_row(self):
        (self.gh_root / "refuse-delete").touch()
        with contextlib.redirect_stderr(io.StringIO()) as err:
            row = self.run_big(self.shipping_lol())
        self.assertTrue(row["forge_left"].startswith("owner/lol-eval-41-big-"))
        self.assertIn("was not deleted", err.getvalue())

    def test_a_repo_the_run_did_not_create_is_never_deleted(self):
        # Another run's repo already holds the name this try draws: create refuses, and nothing
        # is deleted, the other run's work included.
        taken = self.gh_root / "owner" / "lol-eval-41-big-lolt1-same.git"
        subprocess.run(["git", "init", "--quiet", "--bare", str(taken)], check=True)
        real = harness.secrets.token_hex
        harness.secrets.token_hex = lambda n: "same"
        try:
            row = self.run_big(self.shipping_lol())
        finally:
            harness.secrets.token_hex = real
        self.assertIn("Name already exists", row["error"])
        self.assertNotIn("forge_left", row)
        self.assertNotIn("repo delete", (self.gh_root / "calls").read_text())
        self.assertTrue(taken.exists())

    def test_the_agent_never_gets_a_token_that_reaches_beyond_the_owner(self):
        (self.gh_root / "wide-token").touch()
        row = self.run_big(self.shipping_lol())
        self.assertIn("outside owner", row["error"])
        self.assertNotIn("repo create", (self.gh_root / "calls").read_text())
        unset = harness.Forge("owner", self.forge.gh, agent_token="")
        with self.assertRaisesRegex(harness.EvalError, "LOL_EVAL_FORGE_TOKEN is not set"):
            unset.agent_env(self.fx.tmp)
        # GitHub answers user/repos only for a user's token: an installation token (ghs_) is
        # refused by name, before that call, as a classic one is.
        calls = (self.gh_root / "calls").read_text()
        for token in ("ghp_classic", "ghs_installation"):
            other = harness.Forge("owner", self.forge.gh, agent_token=token)
            with self.assertRaisesRegex(harness.EvalError, "not a fine-grained personal access token"):
                other.agent_env(self.fx.tmp)
        self.assertEqual((self.gh_root / "calls").read_text(), calls)  # no user/repos call

    def stage(self, **stage):
        raw = json.loads((self.fx.tasks / "41-big/task.json").read_text())
        raw["forge"]["stages"] = [stage]
        (self.fx.tasks / "41-big/task.json").write_text(json.dumps(raw))
        self.big = harness.load_tasks(self.fx.tasks, ["41-big"])[0]

    def test_a_stage_is_graded_at_its_prs_merge_commit(self):
        # The one PR must leave `fixed` unmet: it fixed it, so the program shipped out of order.
        self.stage(met=["still-a-module"], unmet=["fixed"])
        row = self.run_big(self.shipping_lol())
        self.assertFalse(row["checks"][harness.FORGE_CHECK])
        self.assertIn("#1: fixed already passes at its merge commit", row["check_tail"])
        self.stage(met=["fixed", "hidden-tests"])
        row = self.run_big(self.shipping_lol())
        self.assertTrue(row["pass"], row)

    def two_pr_lol(self):
        """#1 fixes calc.py, #2 only adds a note; #2 lands first, both in the same second."""
        root = str(self.gh_root)
        return harness.LolAgent(script(self.fx.tmp / "lol", f"""
            import subprocess
            def git(*a):
                return subprocess.run(["git", *a], check=True, capture_output=True, text=True).stdout.strip()
            git("checkout", "-q", "-b", "note")
            open("NOTE.md", "w").write("a note\\n")
            git("add", "NOTE.md")
            git("commit", "-qm", "docs: note")
            note = git("rev-parse", "HEAD")
            git("checkout", "-q", "-b", "fix")
            open("calc.py", "w").write({FIXED!r})
            git("commit", "-qam", "fix: add")
            fix = git("rev-parse", "HEAD")
            git("push", "-q", "origin", "note:main")
            git("push", "-q", "origin", "fix:main")
            repo = git("config", "remote.origin.url").removeprefix("https://github.com/").removesuffix(".git")
            ok = [{{"__typename": "CheckRun", "status": "COMPLETED", "conclusion": "SUCCESS"}}]
            at = "2026-12-18T00:00:00Z"
            prs = [{{"number": n, "state": "MERGED", "baseRefName": "main", "mergedAt": at,
                     "mergeCommit": {{"oid": sha}}, "statusCheckRollup": ok}}
                   for n, sha in ((1, fix), (2, note))]
            open(os.path.join({root!r}, repo + ".prs.json"), "w").write(json.dumps(prs))
            git("checkout", "-q", "main")
            print(json.dumps({{"t": "done", "exit": 0}}))
            """), "m", self.home)

    def test_merges_in_the_same_second_are_ordered_by_mains_history(self):
        raw = json.loads((self.fx.tasks / "41-big/task.json").read_text())
        raw["forge"] = {"prs": 2, "stages": [{"unmet": ["fixed"]}, {"met": ["fixed"]}]}
        (self.fx.tasks / "41-big/task.json").write_text(json.dumps(raw))
        self.big = harness.load_tasks(self.fx.tasks, ["41-big"])[0]
        row = self.run_big(self.two_pr_lol())
        self.assertTrue(row["checks"][harness.FORGE_CHECK], row["check_tail"])

    def test_an_untracked_helper_in_the_agents_checkout_never_counts(self):
        self.stage(met=["still-a-module"])
        row = self.run_big(self.shipping_lol(helper=True))
        self.assertFalse(row["pass"])
        self.assertFalse(row["checks"]["still-a-module"])
        self.assertIn("#1: still-a-module fails at its merge commit", row["check_tail"])

    def stacked_lol(self):
        """#1 (a note) merges into the stack branch first; #2 (the fix) then merges that branch
        into main with a merge commit, so #1's merge commit is off main's first-parent chain. Both
        report the same second: only the history can order them."""
        root = str(self.gh_root)
        return harness.LolAgent(script(self.fx.tmp / "lol", f"""
            import subprocess
            def git(*a):
                return subprocess.run(["git", *a], check=True, capture_output=True, text=True).stdout.strip()
            git("checkout", "-q", "-b", "stack")
            open("NOTE.md", "w").write("a note\\n")
            git("add", "NOTE.md")
            git("commit", "-qm", "docs: note")
            note = git("rev-parse", "HEAD")
            open("calc.py", "w").write({FIXED!r})
            git("commit", "-qam", "fix: add")
            git("checkout", "-q", "main")
            git("merge", "-q", "--no-ff", "-m", "Merge stack", "stack")
            merge = git("rev-parse", "HEAD")
            git("push", "-q", "origin", "main")
            repo = git("config", "remote.origin.url").removeprefix("https://github.com/").removesuffix(".git")
            ok = [{{"__typename": "CheckRun", "status": "COMPLETED", "conclusion": "SUCCESS"}}]
            prs = [{{"number": n, "state": "MERGED", "baseRefName": base, "mergedAt": at,
                     "mergeCommit": {{"oid": sha}}, "statusCheckRollup": ok}}
                   for n, base, at, sha in ((1, "stack", "2026-12-18T00:00:00Z", note),
                                            (2, "main", "2026-12-18T00:00:00Z", merge))]
            open(os.path.join({root!r}, repo + ".prs.json"), "w").write(json.dumps(prs))
            print(json.dumps({{"t": "done", "exit": 0}}))
            """), "m", self.home)

    def test_a_pr_merged_into_a_stacked_branch_keeps_its_place(self):
        raw = json.loads((self.fx.tasks / "41-big/task.json").read_text())
        raw["forge"] = {"prs": 2, "stages": [{"unmet": ["fixed"]}, {"met": ["fixed"]}]}
        (self.fx.tasks / "41-big/task.json").write_text(json.dumps(raw))
        self.big = harness.load_tasks(self.fx.tasks, ["41-big"])[0]
        row = self.run_big(self.stacked_lol())
        self.assertTrue(row["checks"][harness.FORGE_CHECK], row["check_tail"])

    def test_stages_name_the_tasks_checks_and_fit_its_prs(self):
        for stages in ([{"met": ["nope"]}], [{"met": ["fixed"]}, {"met": ["fixed"]}], [{}],
                       [{"met": ["fixed"], "later": []}], {"met": ["fixed"]}):
            raw = json.loads((self.fx.tasks / "41-big/task.json").read_text())
            raw["forge"]["stages"] = stages
            (self.fx.tasks / "41-big/task.json").write_text(json.dumps(raw))
            with self.assertRaisesRegex(harness.EvalError, "stage"):
                harness.load_tasks(self.fx.tasks, ["41-big"])

    def test_a_dry_run_grades_a_big_task_without_the_forge(self):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = harness.dry_run(self.ws, [self.big], 60)
        self.assertEqual(code, 0, out.getvalue())
        self.assertIn("gold=pass (4/4)", out.getvalue())  # no forge check without a forge


class TestGeneratedFixture(unittest.TestCase):
    GENERATOR = textwrap.dedent("""\
        import sys
        from pathlib import Path
        which, root = sys.argv[1], Path(sys.argv[2])
        for i in range(300):
            p = root / f"pkg/m{i:03}.py"
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(f"from pkg.core import {'NewName' if which == 'gold' else 'OldName'}\\n")
        if which == "gold":
            (root / "pkg/legacy.py").unlink()
        else:
            (root / "pkg/legacy.py").write_text("OldName = 1\\n")
        """)

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="evals-gen-"))
        self.addCleanup(shutil.rmtree, self.tmp)
        self.dir = self.tmp / "41-gen"
        self.dir.mkdir()
        (self.dir / "generate.py").write_text(self.GENERATOR)
        (self.dir / "prompt.md").write_text("rename OldName to NewName\n")

    def task(self, base="0" * 40, gold="0" * 40):
        (self.dir / "task.json").write_text(json.dumps({
            "id": "41-gen", "kind": "lazy", "repo": "fixture", "base": base, "gold": gold,
            "hidden": [], "setup": "",
            "checks": [{"name": n, "run": "true"} for n in ("a", "b", "c")]}))
        return harness.load_task(self.dir)

    def test_a_generated_fixture_is_pinned_by_its_shas(self):
        with self.assertRaisesRegex(harness.EvalError, "the fixture changed; its commits are now "
                                                       r"base ([0-9a-f]{40}), gold ([0-9a-f]{40})") as e:
            harness.build_fixture(self.task(), self.tmp / "one.git")
        base, gold = re.search(r"base ([0-9a-f]{40}), gold ([0-9a-f]{40})", str(e.exception)).groups()
        task = self.task(base, gold)
        harness.build_fixture(task, self.tmp / "two.git")  # deterministic: the same shas again
        files = git(self.tmp / "two.git", "ls-tree", "-r", "--name-only", gold).splitlines()
        self.assertEqual(len(files), 300)  # gold deleted legacy.py
        before = harness.fixture_digest(task)
        (self.dir / "generate.py").write_text(self.GENERATOR.replace("300", "301"))
        self.assertNotEqual(harness.fixture_digest(task), before)


class TestRss(unittest.TestCase):
    def test_a_sampled_command_reports_its_trees_peak_memory(self):
        child = "import time; b = bytearray(48 << 20); b[::4096] = b'\\x01' * len(b[::4096]); time.sleep(1.5)"
        with harness.run_cmd([sys.executable, "-c",
                              f"import subprocess, sys; subprocess.run([sys.executable, '-c', {child!r}])"],
                             cwd=Path(tempfile.gettempdir()), timeout=30, sample_rss=True) as r:
            self.assertEqual(r.returncode, 0, r.err_tail)
            self.assertGreaterEqual(r.peak_rss_kib, 48 << 10)
        with harness.run_cmd(["true"], cwd=Path(tempfile.gettempdir()), timeout=30) as r:
            self.assertEqual(r.peak_rss_kib, 0)


if __name__ == "__main__":
    unittest.main()
