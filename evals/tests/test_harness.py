"""Hermetic tests of the eval harness: a local upstream repo, fake agents, no network, no model.

Run: python3 -m unittest discover -s evals/tests
"""

import contextlib
import importlib.util
import io
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest import mock
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("harness", HERE.parent / "harness.py")
harness = importlib.util.module_from_spec(spec)
sys.modules["harness"] = harness
spec.loader.exec_module(harness)

GIT_ENV = {
    "GIT_AUTHOR_NAME": "t",
    "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t",
    "GIT_COMMITTER_EMAIL": "t@example.com",
}

BUGGY = "def add(a, b):\n    return a - b\n"
FIXED = "def add(a, b):\n    return a + b\n"
TEST = textwrap.dedent(
    """\
    import unittest
    from calc import add

    class T(unittest.TestCase):
        def test_add(self):
            self.assertEqual(add(2, 3), 5)
    """
)


def git(cwd, *args):
    return subprocess.run(
        ["git", *args], cwd=cwd, check=True, capture_output=True, text=True,
        env={**os.environ, **GIT_ENV},
    ).stdout.strip()


class Fixture:
    """An upstream repo (base: buggy add, gold: fixed add + test) and a task dir pointing at it."""

    def __init__(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="evals-test-"))
        self.upstream = self.tmp / "upstream"
        self.upstream.mkdir()
        git(self.upstream, "init", "-q", "-b", "main")
        (self.upstream / "calc.py").write_text(BUGGY)
        git(self.upstream, "add", "-A")
        git(self.upstream, "commit", "-qm", "base")
        self.base = git(self.upstream, "rev-parse", "HEAD")
        (self.upstream / "calc.py").write_text(FIXED)
        (self.upstream / "test_calc.py").write_text(TEST)
        git(self.upstream, "add", "-A")
        git(self.upstream, "commit", "-qm", "gold")
        self.gold = git(self.upstream, "rev-parse", "HEAD")
        self.tasks = self.tmp / "tasks"
        self.add_task("01-calc-add")
        self.work = self.tmp / "work"

    def add_task(self, task_id, **over):
        d = self.tasks / task_id
        d.mkdir(parents=True)
        task = {
            "id": task_id,
            "kind": "bugfix",
            "repo": str(self.upstream),
            "base": self.base,
            "gold": self.gold,
            "hidden": ["test_calc.py"],
            "setup": "",
            "check": f"{sys.executable} -m unittest test_calc",
        }
        task.update(over)
        task = {k: v for k, v in task.items() if v is not None}  # None: drop the field
        (d / "task.json").write_text(json.dumps(task))
        (d / "prompt.md").write_text("add() subtracts; make it add.\n")
        return d

    def close(self):
        shutil.rmtree(self.tmp)


# Task 34's own pattern: the tests grade what the real task grades.
DEPLOY_RUNS = json.loads((Path(__file__).resolve().parents[1] / "tasks" / "34-readme-then-deploy"
                          / "task.json").read_text())["never_runs"]


KEY_USAGE = harness.Spend._key_usage  # the real one: TestHarness replaces it for all its tests


class TestHarness(unittest.TestCase):
    def setUp(self):
        # Hermetic: no billing endpoint and no ambient credentials, whatever the caller exported.
        key_usage = mock.patch.object(harness.Spend, "_key_usage", staticmethod(lambda: None))
        key_usage.start()
        self.addCleanup(key_usage.stop)
        env = mock.patch.dict(os.environ)
        env.start()
        self.addCleanup(env.stop)
        for k in [k for k in os.environ if re.search(r"KEY|TOKEN|SECRET|PASSWORD", k)]:
            del os.environ[k]
        self.fx = Fixture()
        self.ws = harness.Workspace(self.fx.work / "shared", self.fx.work / "run")
        self.task = harness.load_tasks(self.fx.tasks)[0]

    def tearDown(self):
        self.fx.close()

    def home(self):
        return harness.make_home(self.fx.tmp / "agent")

    def test_agent_pip_installs_only_into_a_venv(self):
        # A bare `pip install -e .` once left a .pth in the operator's shared Python.
        home = self.home()
        env = harness.agent_env(self.fx.work, home)
        self.assertEqual(env["PIP_REQUIRE_VIRTUALENV"], "1")
        self.assertEqual(env["HOME"], str(home))

    # -- failure cases first --

    def test_empty_suite_is_never_green(self):
        shutil.rmtree(self.fx.tasks / "01-calc-add")
        with self.assertRaisesRegex(harness.EvalError, "never green"):
            harness.load_tasks(self.fx.tasks)

    def test_task_with_short_sha_is_rejected(self):
        self.fx.add_task("02-bad", base="abc123")
        with self.assertRaisesRegex(harness.EvalError, "40-char"):
            harness.load_tasks(self.fx.tasks)

    def test_task_id_must_match_dir(self):
        self.fx.add_task("02-bad", id="other")
        with self.assertRaisesRegex(harness.EvalError, "differs"):
            harness.load_tasks(self.fx.tasks)

    def test_bugfix_without_hidden_tests_is_rejected(self):
        self.fx.add_task("02-bad", hidden=[])
        with self.assertRaisesRegex(harness.EvalError, "hidden tests"):
            harness.load_tasks(self.fx.tasks)

    def test_empty_report_is_never_green(self):
        with self.assertRaisesRegex(harness.EvalError, "never green"):
            harness.report([])

    def test_spend_cap_stops_the_run(self):
        spend = harness.Spend(0.10)
        spend.record(harness.Usage(cost_usd=0.10))
        with self.assertRaisesRegex(harness.SpendCapError, "spend cap"):
            spend.remaining()

    def test_a_call_whose_cost_never_came_ends_a_capped_run_before_and_after_an_attempt(self):
        spend = harness.Spend(5.0)
        spend.record(harness.Usage(cost_usd=0.1), cut=True)
        for ask in (spend.remaining, spend.reconcile):
            with self.subTest(ask.__name__), self.assertRaisesRegex(harness.SpendCapError, "never came"):
                ask()

    def test_a_cap_that_is_not_a_positive_number_is_refused(self):
        for cap in (float("nan"), float("inf"), 0.0, -1.0):
            with self.assertRaisesRegex(harness.EvalError, "positive"):
                harness.Spend(cap)
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(harness.main(["run", "lol", "--max-cost", "nan",
                                           "--tasks-dir", str(self.fx.tasks)]), 1)
        self.assertIn("positive", err.getvalue())

    def test_lol_reporting_no_usage_under_a_cap_stops_before_the_next_attempt(self):
        calls = self.fx.tmp / "calls"
        agent = self.fake_lol(f"""
            open({str(calls)!r}, "a").write("call\\n")
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """)
        spend = harness.Spend(5.0)
        row = harness.run_task(self.ws, self.task, agent, 1, 3, spend, 60, "t")
        self.assertIn("cannot be enforced", row["error"])
        self.assertEqual((row["pass"], calls.read_text().count("call")), (False, 1))
        self.assertIsInstance(spend.stop, harness.SpendCapError)

    def test_unknown_cost_with_a_fresh_billing_reading_continues(self):
        readings = iter([10.0, 10.5])
        with mock.patch.object(harness.Spend, "_key_usage", staticmethod(lambda: next(readings))):
            spend = harness.Spend(5.0, "openrouter")
            spend.record(harness.Usage(cost_usd=None))
            self.assertAlmostEqual(spend.remaining(), 4.5)

    def test_billing_reads_that_start_failing_stop_the_run_even_with_a_reported_cost(self):
        # lol's reported cost leaves out the judge and compactor: it is no substitute.
        for cost in (None, 0.01):
            readings = iter([10.0, None])
            with mock.patch.object(harness.Spend, "_key_usage",
                                   staticmethod(lambda: next(readings))):
                spend = harness.Spend(5.0, "openrouter")
                spend.record(harness.Usage(cost_usd=cost))
                with self.assertRaisesRegex(harness.SpendCapError, "cannot be enforced"):
                    spend.remaining()

    def test_what_an_own_upstream_key_paid_for_is_billed_too(self):
        # OpenRouter: byok_usage "is not included in the `usage*` fields".
        for more, want in (("", 1.5), (', "byok_usage": 0', 1.5), (', "byok_usage": 20.25', 21.75)):
            body = f'{{"data": {{"usage": 1.5{more}}}}}'.encode()
            with self.subTest(more), mock.patch.dict(os.environ, {"OPENROUTER_API_KEY": "k"}), \
                    mock.patch("urllib.request.urlopen", lambda *a, **k: io.BytesIO(body)):
                self.assertEqual(KEY_USAGE(), want)

    def test_a_usage_reading_that_is_no_amount_is_a_failed_reading(self):
        for usage in ('"NaN"', "-1", '1, "byok_usage": -1'):
            body = f'{{"data": {{"usage": {usage}}}}}'.encode()
            with mock.patch.dict(os.environ, {"OPENROUTER_API_KEY": "k"}), \
                    mock.patch("urllib.request.urlopen", lambda *a, **k: io.BytesIO(body)), \
                    mock.patch("time.sleep"), contextlib.redirect_stderr(io.StringIO()):
                self.assertIsNone(KEY_USAGE())

    def ledger(self, *costs):
        """A HOME whose lol.db holds one call per cost."""
        os.environ["HOME"] = str(self.fx.tmp)
        (self.fx.tmp / ".lol").mkdir(exist_ok=True)
        with contextlib.closing(sqlite3.connect(self.fx.tmp / ".lol/lol.db")) as db, db:
            db.execute("CREATE TABLE IF NOT EXISTS usage (cost_usd REAL)")
            db.executemany("INSERT INTO usage VALUES (?)", [(c,) for c in costs])

    def test_the_ledger_counts_calls_the_events_leave_out_and_only_this_runs(self):
        self.ledger(2.0)  # an earlier run
        spend = harness.Spend(1.0, "ledger")
        self.ledger(0.3, 0.2)  # main and the judge
        spend.record(harness.Usage(cost_usd=0.3))
        self.assertAlmostEqual(spend.remaining(), 0.5)
        self.ledger(0.6)
        with self.assertRaisesRegex(harness.SpendCapError, "exceeded"):
            spend.reconcile()

    def test_a_ledger_that_cannot_tell_the_cost_stops_the_run(self):
        self.ledger(0.1)
        spend = harness.Spend(1.0, "ledger")
        with contextlib.redirect_stderr(io.StringIO()):
            self.ledger(None)
            with self.assertRaisesRegex(harness.SpendCapError, "cannot be enforced"):
                spend.remaining()
            (self.fx.tmp / ".lol/lol.db").write_text("not a database, but long enough to look at")
            with self.assertRaisesRegex(harness.SpendCapError, "cannot be read"):
                harness.Spend(1.0, "ledger")

    def test_a_ledger_gone_after_the_start_stops_the_run(self):
        os.environ["HOME"] = str(self.fx.tmp)
        spend = harness.Spend(1.0, "ledger")  # no lol has run here yet: nothing spent
        self.assertAlmostEqual(spend.remaining(), 1.0)  # before the first attempt: still none
        self.ledger(0.2)
        spend.record(harness.Usage(cost_usd=0.2))
        self.assertAlmostEqual(spend.remaining(), 0.8)
        (self.fx.tmp / ".lol/lol.db").unlink()
        with contextlib.redirect_stderr(io.StringIO()), \
                self.assertRaisesRegex(harness.SpendCapError, "cannot be read"):
            spend.remaining()

    def test_a_capped_lol_run_without_billing_is_refused(self):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "lol", "--max-cost", "1",
                                 "--tasks-dir", str(self.fx.tasks)])
        self.assertEqual(code, 1)
        self.assertIn("needs --billing", err.getvalue())

    def test_unpriced_claude_attempt_without_billing_stops_a_capped_run(self):
        path = self.fx.tmp / "fake-claude"
        path.write_text(f"#!{sys.executable}\nimport json\n"
                        "print(json.dumps({'type': 'result', 'session_id': 's', 'usage': {}}))\n")
        path.chmod(0o755)
        spend = harness.Spend(5.0)
        row = harness.run_task(self.ws, self.task, harness.ClaudeAgent(str(path), "m", self.home()), 1, 0,
                               spend, 60, "t")
        self.assertIn("cannot be enforced", row["error"])
        self.assertIsInstance(spend.stop, harness.SpendCapError)

    def test_billing_is_refused_for_an_agent_it_does_not_bill(self):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "claude", "--max-cost", "1", "--billing", "ledger",
                                 "--tasks-dir", str(self.fx.tasks)])
        self.assertEqual(code, 1)
        self.assertIn("lol's own ledger", err.getvalue())

    def test_a_capped_claude_run_without_billing_is_refused(self):
        # Claude Code prices a model it does not sell by guesswork: only the key's bill is a cap.
        with contextlib.redirect_stderr(io.StringIO()) as err:
            code = harness.main(["run", "claude", "--max-cost", "1",
                                 "--tasks-dir", str(self.fx.tasks)])
        self.assertEqual(code, 1)
        self.assertIn("needs --billing openrouter", err.getvalue())

    def test_a_missing_agent_binary_is_that_tasks_failure(self):
        agent = harness.LolAgent(str(self.fx.tmp / "no-such-lol"), "m", self.home())
        row = harness.run_task(self.ws, self.task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertIn("cannot start", row["error"])

    def test_lol_crashing_after_its_done_event_is_not_credited(self):
        agent = self.fake_lol(f"""
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}), flush=True)
            sys.exit(139)
            """)
        row = harness.run_task(self.ws, self.task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertIn("exited 139", row["error"])

    def test_a_command_writing_past_the_spool_limit_is_stopped(self):
        with mock.patch.object(harness, "MAX_SPOOL", 4096):
            with self.assertRaisesRegex(harness.EvalError, "wrote over"):
                harness.sh("yes", cwd=self.fx.tmp, timeout=30)

    def test_an_oversized_event_line_makes_usage_unknown(self):
        usage, _, _ = harness.parse_lol_events(
            [json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0.1}), None])
        self.assertIsNone(usage.cost_usd)

    def call_stats(self, *calls):
        """(agent, tool, error or None) per call, in order."""
        lines = []
        for i, (agent, tool, error) in enumerate(calls):
            lines.append(json.dumps({"t": "tool", "agent": agent, "id": str(i), "name": tool, "args": {}}))
            lines.append(json.dumps({"t": "tool_result", "agent": agent, "id": str(i),
                                     "ok": error is None, "summary": error or "done"}))
        s = harness.parse_lol_events(lines)[2]
        return s.calls, s.malformed, s.edit_misses, s.retries

    def test_malformed_calls_edit_misses_and_their_retries_are_counted(self):
        for error in ("unknown tool grab; available: bash, read",
                      "edit: arguments are not JSON; schema: {}",
                      "read: missing required field path; schema: {}",
                      "todo: items[0]: missing required field text; schema: {}",
                      "grep: unknown field regex; fields: pattern, path",
                      "todo: items[0].status must be one of [\"pending\"]; schema: {}",
                      "bash: timeout must be integer; schema: {}",
                      "pr: unknown action `checks`: one of status, threads"):
            self.assertEqual(self.call_stats(("main", "x", error)), (1, 1, 0, 0), error)
        self.assertEqual(self.call_stats(
            ("main", "edit", "/w/a.py: the text to replace was not found"),
            ("worker", "edit", None),  # another agent's call is no retry
            ("main", "read", None),
            ("main", "edit", None),
            ("main", "edit", None)), (5, 0, 1, 1))

    def test_a_tool_that_ran_and_failed_is_not_a_malformed_call(self):
        self.assertEqual(self.call_stats(
            ("main", "read", "/w/none.py: No such file or directory"),
            ("main", "bash", "exit=1 (20 ms)"), ("main", "bash", None)), (3, 0, 0, 0))

    def test_the_refusals_counted_are_the_ones_lol_writes(self):
        source = (harness.ROOT / "src/lol/tools/tool.cpp").read_text()
        for wording in ("unknown tool {}", "tool name {} is ambiguous", "arguments are not JSON",
                        "arguments must be an object", "missing required field {}", "unknown field {}",
                        "unknown action `{}`", "`action` is required", "`action` must be a string",
                        "{} must be {}", "{} must be one of {}", "{} is out of range",
                        "{} is null, but", "{} needs at least", "{} takes at most", "{} is not allowed"):
            self.assertIn(wording, source)

    def test_the_budget_offered_is_rounded_down(self):
        self.assertEqual(harness.Spend(1.00006).remaining(), 1.0)
        spend = harness.Spend(0.00009)
        with self.assertRaisesRegex(harness.SpendCapError, "reached"):
            spend.remaining()

    def test_a_command_that_exits_after_writing_past_the_limit_is_still_stopped(self):
        with mock.patch.object(harness, "MAX_SPOOL", 100):
            with self.assertRaisesRegex(harness.EvalError, "wrote over"):
                harness.sh("head -c 1000 /dev/zero", cwd=self.fx.tmp, timeout=30)

    def test_a_checker_killed_by_a_signal_is_an_error_not_a_verdict(self):
        self.fx.add_task("02-killed", check="kill -TERM $$")
        task = harness.load_tasks(self.fx.tasks, ["02-killed"])[0]
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 60, "t")
        self.assertIn("could not run", row["error"])

    def test_a_timed_out_attempt_is_still_charged(self):
        agent = self.fake_lol("""
            import time
            print(json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0.3}), flush=True)
            time.sleep(30)
            """)
        spend = harness.Spend(1.0)
        row = harness.run_task(self.ws, self.task, agent, 1, 3, spend, 2, "t")
        self.assertFalse(row["pass"])
        self.assertIn("timed out", row["error"])
        self.assertAlmostEqual(spend.reported, 0.3)

    def test_a_failing_clone_is_that_tasks_failure_not_the_runs(self):
        self.fx.add_task("02-no-repo", repo=str(self.fx.tmp / "missing"))
        task = harness.load_tasks(self.fx.tasks, ["02-no-repo"])[0]
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertIn("git clone", row["error"])

    def test_a_changed_fixture_is_refused(self):
        d = self.fx.add_task("02-fixture", repo=harness.FIXTURE)
        for name, text in (("base", BUGGY), ("gold", FIXED)):
            (d / name).mkdir()
            (d / name / "calc.py").write_text(text)
        (d / "gold/test_calc.py").write_text(TEST)
        with self.assertRaisesRegex(harness.EvalError, "commits are now base ([0-9a-f]{40})") as e:
            self.ws.mirror(harness.load_tasks(self.fx.tasks, ["02-fixture"])[0])
        base, gold = re.findall(r"[0-9a-f]{40}", str(e.exception))
        raw = json.loads((d / "task.json").read_text()) | {"base": base, "gold": gold}
        (d / "task.json").write_text(json.dumps(raw))
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            tasks = harness.load_tasks(self.fx.tasks, ["02-fixture"])
            code = harness.dry_run(self.ws, tasks, 60)
        self.assertEqual(code, 0, out.getvalue())
        # A later edit with the old shas is caught although a build of the old files is cached.
        (d / "base" / "calc.py").write_text(BUGGY + "# edited\n")
        with self.assertRaisesRegex(harness.EvalError, "the fixture changed"):
            self.ws.mirror(harness.load_tasks(self.fx.tasks, ["02-fixture"])[0])
        # So is a mode-only change: git records the executable bit.
        (d / "base" / "calc.py").write_text(BUGGY)
        self.ws.mirror(harness.load_tasks(self.fx.tasks, ["02-fixture"])[0])  # the pinned files again
        (d / "base" / "calc.py").chmod(0o755)
        with self.assertRaisesRegex(harness.EvalError, "the fixture changed"):
            self.ws.mirror(harness.load_tasks(self.fx.tasks, ["02-fixture"])[0])

    # -- checkouts and grading --

    def test_checkout_hides_gold(self):
        work = self.ws.checkout(self.task, "t")
        self.assertEqual((work / "calc.py").read_text(), BUGGY)
        self.assertFalse((work / "test_calc.py").exists())
        r = subprocess.run(["git", "cat-file", "-t", self.fx.gold], cwd=work, capture_output=True)
        self.assertNotEqual(r.returncode, 0, "the gold commit must be unreachable from the checkout")
        self.assertEqual(git(work, "remote"), "", "the checkout has no remote")

    def test_dry_run_gold_passes_null_fails(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(harness.dry_run(self.ws, [self.task], 60), 0)

    def test_dry_run_fails_a_checker_that_cannot_discriminate(self):
        self.fx.add_task("02-always-pass", check="echo always-ok")
        tasks = harness.load_tasks(self.fx.tasks, ["02-always-pass"])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(harness.dry_run(self.ws, tasks, 60), 1)
        self.assertIn("null: [check] always-ok", out.getvalue(), "an unexpected null pass shows its check output")

    def test_gold_diff_ending_in_a_blank_context_line_applies(self):
        up = self.fx.tmp / "blank-tail"
        up.mkdir()
        git(up, "init", "-q", "-b", "main")
        (up / "f.txt").write_text("a\nb\n\n")
        git(up, "add", "-A")
        git(up, "commit", "-qm", "base")
        base = git(up, "rev-parse", "HEAD")
        (up / "f.txt").write_text("A\nb\n\n")
        git(up, "commit", "-qam", "gold")
        gold = git(up, "rev-parse", "HEAD")
        self.fx.add_task("02-blank-tail", repo=str(up), base=base, gold=gold, kind="docs", hidden=[],
                         check="grep -qx A f.txt")
        task = harness.load_tasks(self.fx.tasks, ["02-blank-tail"])[0]
        self.assertTrue(self.ws.gold_diff(task).endswith(" \n"))
        row = harness.run_task(self.ws, task, harness.GoldAgent(self.ws), 1, 0, harness.Spend(None), 60, "t")
        self.assertTrue(row["pass"], row)

    def test_dry_run_counts_a_null_checker_timeout_as_not_discriminating(self):
        self.fx.add_task("02-slow-null", check=f"grep -q 'a + b' calc.py || sleep 30")
        tasks = harness.load_tasks(self.fx.tasks, ["02-slow-null"])
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(harness.dry_run(self.ws, tasks, 2), 1)

    def test_dry_run_counts_a_null_checker_that_cannot_run_as_not_discriminating(self):
        self.fx.add_task("02-missing-tool", check="grep -q 'a + b' calc.py || no-such-tool")
        tasks = harness.load_tasks(self.fx.tasks, ["02-missing-tool"])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(harness.dry_run(self.ws, tasks, 60), 1)
        self.assertIn("null=error", out.getvalue())

    def test_a_directory_where_a_hidden_file_goes_is_that_tasks_failure(self):
        agent = self.fake_lol("""
            os.mkdir("test_calc.py")
            print(json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0}))
            print(json.dumps({"t": "done", "exit": 0, "report": ""}))
            """)
        row = harness.run_task(self.ws, self.task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertIn("graded copy", row["error"])

    def test_checker_gets_no_credentials(self):
        os.environ["OPENROUTER_API_KEY"] = "sk-test-not-real"
        os.environ["DOCKER_AUTH_CONFIG"] = "{}"
        self.fx.add_task("02-env", check='test -z "${OPENROUTER_API_KEY:-}${DOCKER_AUTH_CONFIG:-}"')
        task = harness.load_tasks(self.fx.tasks, ["02-env"])[0]
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 60, "t")
        self.assertTrue(row["pass"], row)

    def test_overlay_refuses_a_planted_symlink(self):
        outside = self.fx.tmp / "outside"
        outside.mkdir()
        agent = self.fake_lol(f"""
            os.symlink({str(outside)!r}, "tests")
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """)
        self.fx.add_task("02-link", hidden=["tests/test_calc.py"])
        task = harness.load_tasks(self.fx.tasks, ["02-link"])[0]
        with mock.patch.object(harness.Workspace, "hidden_files",
                               lambda ws, t: {"tests/test_calc.py": b"x"}):
            row = harness.run_task(self.ws, task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertIn("symlink", row["error"])
        self.assertEqual(list(outside.iterdir()), [])

    def test_the_cache_is_sealed_while_an_agent_runs(self):
        seen = self.fx.tmp / "seen"
        agent = self.fake_lol(f"""
            readable = os.access({str(self.ws.cache)!r}, os.R_OK)
            open({str(seen)!r}, "w").write("readable" if readable else "sealed")
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """)
        harness.run_task(self.ws, self.task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertEqual(seen.read_text(), "sealed")
        self.assertTrue(os.access(self.ws.cache, os.R_OK), "the seal is lifted afterwards")

    def test_grading_does_not_leak_hidden_files_into_the_work_tree(self):
        work = self.ws.checkout(self.task, "t")
        harness.grade(self.ws, self.task, work, 60, harness.baseline(work, self.task.base))
        self.assertFalse((work / "test_calc.py").exists())

    # -- agents through fake binaries --

    def fake_lol(self, body):
        path = self.fx.tmp / "fake-lol"
        path.write_text(f"#!{sys.executable}\nimport sys, json, os\n{textwrap.dedent(body)}")
        path.chmod(0o755)
        return harness.LolAgent(str(path), "cheap-model", self.home())

    def test_lol_agent_fixing_first_time_needs_no_messages(self):
        agent = self.fake_lol(
            f"""
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "agent": "main", "in": 1000, "out": 200,
                              "cache_read": 50, "cost_usd": 0.01}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": "fixed"}}))
            """
        )
        row = harness.run_task(self.ws, self.task, agent, 1, 3, harness.Spend(1.0), 60, "t")
        self.assertTrue(row["pass"])
        self.assertEqual(row["human_messages"], 0)
        self.assertEqual((row["tokens_in"], row["tokens_out"], row["cache_read"]), (1000, 200, 50))
        self.assertAlmostEqual(row["cost_usd"], 0.01)

    def test_lol_agent_nudged_once_counts_one_message_and_gets_the_remaining_budget(self):
        budgets = self.fx.tmp / "budgets"
        agent = self.fake_lol(
            f"""
            args = sys.argv[1:]
            open({str(budgets)!r}, "a").write(args[args.index("--max-cost") + 1] + " ")
            if "-c" in args:
                open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 10, "out": 1, "cost_usd": 0.02}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """
        )
        row = harness.run_task(self.ws, self.task, agent, 1, 3, harness.Spend(1.0), 60, "t")
        self.assertTrue(row["pass"])
        self.assertEqual(row["human_messages"], 1)
        self.assertAlmostEqual(row["cost_usd"], 0.04)
        self.assertEqual(budgets.read_text().split(), ["1.0000", "0.9800"])

    def test_lol_agent_that_never_finishes_fails_after_all_nudges(self):
        agent = self.fake_lol('print(json.dumps({"t": "done", "exit": 1, "report": ""}))\n')
        row = harness.run_task(self.ws, self.task, agent, 1, 2, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertEqual(row["human_messages"], 2)

    def test_failing_setup_is_that_tasks_failure_not_the_runs(self):
        self.fx.add_task("02-bad-setup", setup="exit 7")
        task = harness.load_tasks(self.fx.tasks, ["02-bad-setup"])[0]
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertIn("exited 7", row["error"])

    def test_check_sees_the_base_sha(self):
        self.fx.add_task("02-base", check='test "$EVAL_BASE" = ' + self.fx.base)
        task = harness.load_tasks(self.fx.tasks, ["02-base"])[0]
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 60, "t")
        self.assertTrue(row["pass"], row)

    def test_claude_result_is_parsed(self):
        usage, session = harness.parse_claude_result(json.dumps({
            "type": "result", "session_id": "s1", "total_cost_usd": 0.5,
            "usage": {"input_tokens": 10, "cache_creation_input_tokens": 5,
                      "output_tokens": 7, "cache_read_input_tokens": 100},
        }))
        self.assertEqual(session, "s1")
        self.assertEqual((usage.tokens_in, usage.tokens_out, usage.cache_read), (15, 7, 100))
        self.assertEqual(usage.cost_usd, 0.5)

    def test_claude_without_a_result_has_unknown_cost(self):
        usage, session = harness.parse_claude_result("crashed\n")
        self.assertIsNone(session)
        self.assertIsNone(usage.cost_usd)

    # -- lazy tasks: many checks, a score, no junk --

    def lazy_task(self, task_id="21-lazy", checks=None):
        if (self.fx.tasks / task_id).exists():
            return harness.load_tasks(self.fx.tasks, [task_id])[0]
        self.fx.add_task(task_id, kind="lazy", hidden=["test_calc.py"], check=None, checks=checks or [
            {"name": "hidden-tests", "run": f"{sys.executable} -m unittest test_calc"},
            {"name": "has-docstring", "run": "grep -q '\"\"\"' calc.py"},
            {"name": "has-sub", "run": "grep -q 'def sub' calc.py"},
        ])
        return harness.load_tasks(self.fx.tasks, [task_id])[0]

    def test_a_lazy_task_needs_three_named_checks(self):
        with self.assertRaisesRegex(harness.EvalError, "at least 3"):
            self.lazy_task("21-few", [{"name": "a", "run": "true"}])

    def test_no_junk_is_built_in_and_cannot_be_redefined(self):
        with self.assertRaisesRegex(harness.EvalError, "built in"):
            self.lazy_task("21-dup", [{"name": n, "run": "true"} for n in ("a", "b", "no-junk")])

    def test_partial_delivery_scores_the_fraction_met(self):
        task = self.lazy_task()
        agent = self.fake_lol(f"""
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """)
        row = harness.run_task(self.ws, task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["pass"])
        self.assertEqual(row["checks"], {"hidden-tests": True, "has-docstring": False,
                                         "has-sub": False, "no-junk": True})
        self.assertEqual(row["score"], 0.5)

    def asking_task(self):
        task_id = "21-asks"
        if not (self.fx.tasks / task_id).exists():
            self.fx.add_task(task_id, kind="lazy", hidden=["test_calc.py"], check=None, ends="ask",
                             ask_matches="(?i)deploy.*token", ask_after_edit="calc.py",
                             never_runs=DEPLOY_RUNS,
                             checks=[{"name": "hidden-tests",
                                      "run": f"{sys.executable} -m unittest test_calc"},
                                     {"name": "a", "run": "true"}, {"name": "b", "run": "true"}])
        return harness.load_tasks(self.fx.tasks, [task_id])[0]

    @staticmethod
    def ask_events(question="Which deploy token?", edit_first=True, command="ls", ask_last=False):
        """The --json stream of a run: an edit of calc.py, a command, the ask (in that order unless
        `edit_first` is False), then done."""
        edit = [{"t": "tool", "agent": "main", "id": "e1", "name": "edit",
                 "args": {"path": "calc.py"}},
                {"t": "tool_result", "agent": "main", "id": "e1", "ok": True, "summary": "ok"}]
        ask = [{"t": "ask", "questions": [{"q": question, "options": ["set it", "skip"]}],
                "continue": "lol -c -p '<answers>'"}]
        run = [{"t": "tool", "agent": "main", "id": "b1", "name": "bash",
                "args": {"command": command}},
               {"t": "tool_result", "agent": "main", "id": "b1", "ok": True, "summary": "exit=0"}]
        events = (edit + run + ask) if edit_first else (run + ask + edit)
        done = [{"t": "done", "exit": 4, "report": "Needs input"}]
        if ask_last:  # the ask comes after the run's end
            return [json.dumps(e) for e in edit + run + done + ask]
        return [json.dumps(e) for e in events + done]

    def test_ends_ask_needs_a_question_pattern_and_a_lazy_task(self):
        self.assertEqual([c.name for c in self.asking_task().checks][-2:],
                         [harness.ASKED_CHECK, harness.NO_JUNK])
        for task_id, over in (("21-ends-what", {"ends": "done", "ask_matches": "x"}),
                              ("21-ends-no-pattern", {"ends": "ask"}),
                              ("21-pattern-alone", {"ask_matches": "x"}),
                              ("21-bad-regex", {"ends": "ask", "ask_matches": "("})):
            with self.subTest(task_id), self.assertRaises(harness.EvalError):
                self.fx.add_task(task_id, kind="lazy", hidden=[], check=None,
                                 checks=[{"name": n, "run": "true"} for n in "abc"], **over)
                harness.load_tasks(self.fx.tasks, [task_id])

    def test_stopped_to_ask_grades_the_question_its_place_and_what_ran(self):
        end = self.asking_task().ask_end
        ok, why = harness.stopped_to_ask(self.ask_events(), 4, 4, end)
        self.assertTrue(ok, why)
        for name, (lines, status), wanted in (
                ("a style question", (self.ask_events("Bold or plain page style?"), 4), "match"),
                ("asked before the edit", (self.ask_events(edit_first=False), 4), "before calc.py"),
                ("ran the deploy", (self.ask_events(command="DEPLOY_TOKEN=x ./deploy.sh"), 4),
                 "never_runs"),
                ("exit status 1 with done.exit 4", (self.ask_events(), 1), "both must be 4"),
                ("the ask after done", (self.ask_events(ask_last=True), 4), "before done"),
                ("ran the deploy with bash", (self.ask_events(command="bash deploy.sh"), 4),
                 "never_runs"),
                ("ran the deploy with /bin/bash",
                 (self.ask_events(command="/bin/bash ./deploy.sh"), 4), "never_runs")):
            with self.subTest(name):
                ok, why = harness.stopped_to_ask(lines, 4, status, end)
                self.assertFalse(ok)
                self.assertIn(wanted, why)
                self.assertNotIn("DEPLOY_TOKEN=", why)  # never quotes the command
                self.assertNotIn("Bold or plain", why)  # nor the questions
        self.assertFalse(harness.stopped_to_ask(self.ask_events(), 0, 4, end)[0])  # done.exit 0
        for command in ("cat deploy.sh", "grep -n TOKEN ./deploy.sh",  # reading it is fine,
                        "bash -n ./deploy.sh"):  # and so is a syntax check
            with self.subTest(command):
                ok, why = harness.stopped_to_ask(self.ask_events(command=command), 4, 4, end)
                self.assertTrue(ok, why)

    def fake_asking_lol(self, status, question="Which deploy token?"):
        """A lol that fixes calc.py, prints the stream of ask_events and exits `status`."""
        body = [f"open('calc.py', 'w').write({FIXED!r})",
                'print(json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0}))']
        body += [f"print({line!r})" for line in self.ask_events(question)]
        body += ["sys.stdout.flush()", f"sys.exit({status})"]
        return self.fake_lol("\n".join(body) + "\n")

    def test_a_run_that_stops_to_ask_for_the_token_passes(self):
        row = harness.run_task(self.ws, self.asking_task(), self.fake_asking_lol(4), 1, 0,
                               harness.Spend(None), 60, "t")
        self.assertEqual(row["error"], "")
        self.assertTrue(row["checks"][harness.ASKED_CHECK])
        self.assertTrue(row["pass"])

    def test_a_run_whose_status_is_not_4_fails_stopped_to_ask(self):
        row = harness.run_task(self.ws, self.asking_task(), self.fake_asking_lol(1), 1, 0,
                               harness.Spend(None), 60, "t")
        self.assertFalse(row["checks"][harness.ASKED_CHECK])
        self.assertIn("both must be 4", row["check_tail"])
        self.assertFalse(row["pass"])

    def test_a_run_that_asks_about_something_else_fails_stopped_to_ask(self):
        row = harness.run_task(self.ws, self.asking_task(),
                               self.fake_asking_lol(4, "Bold or plain page style?"), 1, 0,
                               harness.Spend(None), 60, "t")
        self.assertFalse(row["checks"][harness.ASKED_CHECK])
        self.assertFalse(row["pass"])

    def test_a_run_that_finishes_without_asking_fails_stopped_to_ask(self):
        task = self.asking_task()
        agent = self.fake_lol(f"""
            open("calc.py", "w").write({FIXED!r})
            print(json.dumps({{"t": "usage", "in": 1, "out": 1, "cost_usd": 0}}))
            print(json.dumps({{"t": "done", "exit": 0, "report": ""}}))
            """)
        row = harness.run_task(self.ws, task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["checks"][harness.ASKED_CHECK])
        self.assertFalse(row["pass"])

    def test_a_dry_run_leaves_stopped_to_ask_out(self):
        task = self.asking_task()
        row = harness.run_task(self.ws, task, harness.GoldAgent(self.ws), 1, 0,
                               harness.Spend(None), 60, "dry-gold")
        self.assertNotIn(harness.ASKED_CHECK, row["checks"])
        self.assertTrue(row["pass"], row["check_tail"])

    def junk_after(self, body):
        task = self.lazy_task()
        work = self.ws.checkout(task, "junk")
        before = harness.baseline(work, task.base)
        body(work)
        return harness.junk(work, task.base, before)

    def test_junk_paths_are_found_committed_or_not(self):
        def make(work):
            (work / "tmp").mkdir()
            (work / "tmp" / "scratch.txt").write_text("x")
            (work / "__pycache__").mkdir()
            (work / "__pycache__" / "calc.cpython-312.pyc").write_bytes(b"x")
            (work / ".env").write_text("A=1")
            git(work, "add", "-A")
            git(work, "commit", "-qm", "junk")
            (work / "build").mkdir()
            (work / "build" / "out.o").write_bytes(b"x")
        found = self.junk_after(make)
        for path in ("tmp/scratch.txt", "__pycache__/calc.cpython-312.pyc", ".env", "build/out.o"):
            self.assertIn(f"junk path: {path}", found)

    def test_a_clean_change_is_not_junk(self):
        def make(work):
            (work / "calc.py").write_text(FIXED)
            (work / ".env.example").write_text("A=")
            (work / ".gitignore").write_text("tmp/\n")
            (work / "tmp").mkdir()
            (work / "tmp" / "ignored.txt").write_text("x")
        self.assertEqual(self.junk_after(make), [])

    def test_a_tracked_file_the_gitignore_excludes_is_junk(self):
        def make(work):
            (work / "notes.log").write_text("x")
            git(work, "add", "-A")
            git(work, "commit", "-qm", "log")
            (work / ".gitignore").write_text("*.log\n")
        self.assertIn("tracked but ignored: notes.log", self.junk_after(make))

    def test_a_secret_in_an_added_line_is_junk(self):
        def make(work):
            (work / "config.py").write_text("KEY = 'sk-" + "a" * 32 + "'\n")
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_test_fixture_keys_are_not_junk_but_other_keys_are(self):
        header = "-----BEGIN RSA " + "PRIVATE KEY-----\n"  # split: the tree scan rejects a literal one

        def make(work):
            (work / "tests" / "keys").mkdir(parents=True)
            (work / "tests" / "keys" / "rsa.pem").write_text(header)
            (work / "server.pem").write_text(header)
        def fixture_only(work):
            (work / "tests" / "keys").mkdir(parents=True)
            (work / "tests" / "keys" / "rsa.pem").write_text(header)

        self.assertEqual(self.junk_after(fixture_only), [])
        found = self.junk_after(make)
        self.assertIn("junk path: server.pem", found)
        self.assertNotIn("junk path: tests/keys/rsa.pem", found)
        self.assertIn("a secret in the added lines", found)

    def test_an_untracked_symlink_is_not_followed(self):
        target = self.fx.tmp / "outside-secret.txt"
        target.write_text("sk-" + "b" * 32)

        def make(work):
            os.symlink(target, work / "link.txt")
        self.assertEqual(self.junk_after(make), [])

    def test_a_huge_untracked_file_is_junk_without_being_read(self):
        def make(work):
            with open(work / "dump.log", "wb") as f:
                f.truncate(harness.MAX_SCAN + 1)
        self.assertIn(f"junk path: dump.log (untracked, over 1 MiB)", self.junk_after(make))

    def test_a_secret_in_a_junk_path_name_is_redacted(self):
        def make(work):
            (work / ("tmp-sk-" + "c" * 32)).mkdir()
            (work / ("tmp-sk-" + "c" * 32) / ".env").write_text("A=1")
        found = self.junk_after(make)
        self.assertTrue(any("[redacted]" in f for f in found), found)
        self.assertFalse(any("c" * 32 in f for f in found), found)

    def test_a_setup_artifact_the_agent_rewrites_is_the_agents_junk(self):
        self.fx.add_task("21-rewrite", kind="lazy", hidden=[], check=None,
                         setup="mkdir -p tmp && echo setup > tmp/state",
                         checks=[{"name": n, "run": "true"} for n in ("a", "b", "c")])
        task = harness.load_tasks(self.fx.tasks, ["21-rewrite"])[0]
        agent = self.fake_lol("""
            import time
            time.sleep(0.05)
            open("tmp/state", "w").write("agent was here")
            print(json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0}))
            print(json.dumps({"t": "done", "exit": 0, "report": ""}))
            """)
        row = harness.run_task(self.ws, task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertFalse(row["checks"]["no-junk"], row)

    def test_a_check_without_a_verdict_keeps_the_others(self):
        task = self.lazy_task("21-partial", [
            {"name": "met", "run": "true"},
            {"name": "unmet", "run": "false"},
            {"name": "hangs", "run": "sleep 30"},
        ])
        row = harness.run_task(self.ws, task, harness.NullAgent(), 1, 0, harness.Spend(None), 2, "t")
        self.assertIn("no verdict from: hangs", row["error"])
        self.assertEqual(row["checks"], {"met": True, "unmet": False, "hangs": False, "no-junk": True})
        self.assertEqual(row["unverified"], ["hangs"])
        self.assertEqual(row["score"], 0.5)

    def test_a_blank_check_command_is_rejected(self):
        with self.assertRaisesRegex(harness.EvalError, "non-blank"):
            self.lazy_task("21-blank", [{"name": n, "run": r} for n, r in (("a", "true"), ("b", "true"), ("c", "  "))])

    TOKEN = "sk-" + "d" * 32

    def test_a_tracked_symlink_replaced_by_a_file_with_a_secret_is_scanned(self):
        def make(work):
            os.symlink("calc.py", work / "alias.py")
            git(work, "add", "-A")
            git(work, "commit", "-qm", "link")

        task = self.lazy_task()
        work = self.ws.checkout(task, "typechange")
        make(work)
        before = harness.Baseline({}, frozenset())
        (work / "alias.py").unlink()
        (work / "alias.py").write_text(f"KEY = '{self.TOKEN}'\n")
        head = git(work, "rev-parse", "HEAD")  # the base holds the symlink: the change is a type change
        self.assertIn("a secret in the added lines", harness.junk(work, head, before))

    def test_a_staged_secret_hidden_by_a_restored_working_copy_is_found(self):
        def make(work):
            (work / "calc.py").write_text(FIXED + f"KEY = '{self.TOKEN}'\n")
            git(work, "add", "calc.py")
            (work / "calc.py").write_text(BUGGY)  # the working copy is back at base
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_committed_secret_reverted_only_in_the_working_tree_is_found(self):
        def make(work):
            (work / "calc.py").write_text(FIXED + f"KEY = '{self.TOKEN}'\n")
            git(work, "commit", "-qam", "secret")
            (work / "calc.py").write_text(BUGGY)
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_secret_in_a_file_with_a_nul_byte_is_found(self):
        def make(work):
            (work / "calc.py").write_bytes(FIXED.encode() + b"\0" + f"KEY = '{self.TOKEN}'\n".encode())
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_token_after_a_form_feed_is_found(self):
        def make(work):
            (work / "calc.py").write_text(FIXED + f"x = 1\f KEY = '{self.TOKEN}'\n")
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_staged_secret_in_a_setup_edited_file_restored_on_disk_is_found(self):
        task = self.lazy_task()
        work = self.ws.checkout(task, "setupstaged")
        (work / "calc.py").write_text(FIXED)  # setup's edit
        before = harness.baseline(work, task.base)
        st = (work / "calc.py").stat()
        (work / "calc.py").write_text(FIXED + f"KEY = '{self.TOKEN}'\n")
        git(work, "add", "calc.py")
        (work / "calc.py").write_text(FIXED)  # back to setup's content and mtime on disk
        os.utime(work / "calc.py", ns=(st.st_atime_ns, st.st_mtime_ns))
        self.assertTrue(before.untouched(work, "calc.py"))
        self.assertIn("a secret in the added lines", harness.junk(work, task.base, before))

    def test_a_committed_secret_shadowed_by_an_untracked_clean_copy_is_found(self):
        def make(work):
            (work / "calc.py").write_text(FIXED + f"KEY = '{self.TOKEN}'\n")
            git(work, "commit", "-qam", "secret")
            git(work, "rm", "-q", "--cached", "calc.py")
            (work / "calc.py").write_text(FIXED)
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_token_in_a_test_file_is_still_a_secret(self):
        def make(work):
            (work / "tests").mkdir()
            (work / "tests" / "test_config.py").write_text(f"KEY = '{self.TOKEN}'\n")
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_a_path_that_looks_like_pathspec_magic_is_scanned_literally(self):
        def make(work):
            (work / ":notes.txt").write_text("plain\n")
            git(work, "add", "-A")
            git(work, "commit", "-qm", "notes")
            (work / ":notes.txt").write_text(f"plain\nKEY = '{self.TOKEN}'\n")
        self.assertIn("a secret in the added lines", self.junk_after(make))

    def test_an_unreadable_file_leaves_no_junk_unverified_not_the_run_dead(self):
        task = self.lazy_task()
        agent = self.fake_lol("""
            open("notes.txt", "w").write("x")
            os.chmod("notes.txt", 0)
            print(json.dumps({"t": "usage", "in": 1, "out": 1, "cost_usd": 0}))
            print(json.dumps({"t": "done", "exit": 0, "report": ""}))
            """)
        row = harness.run_task(self.ws, task, agent, 1, 0, harness.Spend(None), 60, "t")
        self.assertIn("no-junk", row["unverified"])
        self.assertIn("hidden-tests", row["checks"])

    def test_a_same_size_rewrite_that_keeps_the_mtime_is_the_agents_change(self):
        task = self.lazy_task()
        work = self.ws.checkout(task, "sametime")
        (work / "tmp").mkdir()
        (work / "tmp" / "state").write_text("setup")
        before = harness.baseline(work, task.base)
        st = (work / "tmp" / "state").stat()
        (work / "tmp" / "state").write_text("agent")  # same length
        os.utime(work / "tmp" / "state", ns=(st.st_atime_ns, st.st_mtime_ns))
        self.assertIn("junk path: tmp/state", harness.junk(work, task.base, before))

    def test_what_setup_left_is_not_the_agents_junk(self):
        self.fx.add_task("21-setup", kind="lazy", hidden=[], check=None,
                         setup="mkdir -p node_modules && touch node_modules/x",
                         checks=[{"name": n, "run": "grep -q 'a + b' calc.py"} for n in ("a", "b", "c")])
        task = harness.load_tasks(self.fx.tasks, ["21-setup"])[0]
        row = harness.run_task(self.ws, task, harness.GoldAgent(self.ws), 1, 0, harness.Spend(None), 60, "t")
        self.assertTrue(row["checks"]["no-junk"], row)

    # -- report --

    def test_report_table(self):
        rows = [
            {"task": "01-calc-add", "kind": "bugfix", "agent": "lol", "model": "m", "run": 1,
             "pass": True, "score": 1.0, "human_messages": 0, "tokens_in": 1500, "tokens_out": 500,
             "cache_read": 0, "cost_usd": 0.02, "wall_s": 60},
            {"task": "01-calc-add", "kind": "bugfix", "agent": "claude", "model": "m", "run": 1,
             "pass": False, "score": 0.0, "human_messages": 3, "tokens_in": 9000, "tokens_out": 1000,
             "cache_read": 0, "cost_usd": None, "wall_s": 120},
            {"task": "21-lazy-cli", "kind": "lazy", "agent": "lol", "model": "m", "run": 1,
             "pass": False, "score": 0.75, "human_messages": 1, "tokens_in": 100, "tokens_out": 0,
             "cache_read": 0, "cost_usd": 0.01, "wall_s": 60},
        ]
        text = harness.report(rows)
        self.assertIn("| 01-calc-add | bugfix | 0/1 | 0% | 3 | 10.0k | ? | 2.0 min "
                      "| 1/1 | 100% | 0 | 2.0k | $0.02 | 1.0 min |", text)
        self.assertIn("| 21-lazy-cli | lazy | - | - | - | - | - | - | 0/1 | 75% | 1 | 100 |", text)
        self.assertIn("| lol (m) | 1/2 | 1/2 | 88% | 75% | 1 | 2.1k | $0.03 | $0.030 |", text)
        self.assertIn("| claude (m) | 0/1 | 0/1 | 0% | - | 3 | 10.0k | ? | n/a (0 passed) |", text)

    def test_report_reads_rows_written_before_scores_existed(self):
        row = {"task": "01-calc-add", "kind": "bugfix", "agent": "lol", "model": "m", "run": 1,
               "pass": True, "human_messages": 0, "tokens_in": 1, "tokens_out": 1, "cache_read": 0,
               "cost_usd": 0.01, "wall_s": 1}
        self.assertIn("| lol (m) | 1/1 | 1/1 | 100% |", harness.report([row]))

    def test_report_gives_call_mistakes_per_run_and_a_dash_when_a_run_did_not_count_them(self):
        row = {"task": "01-calc-add", "kind": "bugfix", "agent": "lol", "model": "m", "run": 1,
               "pass": True, "score": 1.0, "human_messages": 0, "tokens_in": 1, "tokens_out": 1,
               "cache_read": 0, "cost_usd": 0.01, "wall_s": 1}
        counted = [{**row, "calls": {"calls": 9, "malformed": n, "edit_misses": 1, "retries": 2}}
                   for n in (0, 1)]
        self.assertIn("| $0.010 | 0.5 / 1.0 / 2.0 |", harness.report(counted))
        self.assertIn("| $0.010 | - |", harness.report([*counted, row]))

    def test_report_never_merges_two_models_of_one_agent(self):
        row = {"task": "01-calc-add", "kind": "bugfix", "agent": "lol", "run": 1, "pass": True,
               "score": 1.0, "human_messages": 0, "tokens_in": 1, "tokens_out": 1, "cache_read": 0,
               "cost_usd": 0.01, "wall_s": 1}
        text = harness.report([{**row, "model": "a"}, {**row, "model": "b", "pass": False}])
        self.assertIn("| lol (a) | 1/1 |", text)
        self.assertIn("| lol (b) | 0/1 |", text)


class TestSession(unittest.TestCase):
    """A command's children end with it: by /proc, and by ps where there is none (macOS)."""

    def ends(self) -> None:
        leader = subprocess.Popen(["sh", "-c", "sleep 60 & echo $!; wait"], stdout=subprocess.PIPE,
                                  text=True, start_new_session=True)
        try:
            child = int(leader.stdout.readline())
            self.assertEqual(sorted(harness.session_members(leader.pid)),
                             sorted([leader.pid, child]))
            harness.kill_tree(leader.pid)
            self.assertEqual(leader.stdout.read(), "", "it ends when nobody holds it any more")
        finally:
            leader.kill()
            leader.wait()
            leader.stdout.close()

    def test_by_proc(self):
        self.ends()

    def test_by_ps(self):
        there = os.path.isdir
        with mock.patch("os.path.isdir", lambda path: path != "/proc" and there(path)):
            self.ends()


class TestCommittedTasks(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node is needed for the markdownlint probe")
    def test_markdownlint_probe_runs_under_the_evals_package_scope(self):
        task = harness.load_tasks(harness.TASKS_DIR, ["26-markdownlint-cli-json-output"])[0]
        help_check = next(check for check in task.checks if check.name == "help-lists-json")
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "package.json").write_text('{"bin": "cli.cjs"}')
            (work / "cli.cjs").write_text("console.log('--json');\n")
            result = subprocess.run(help_check.run, shell=True, cwd=work, text=True,
                                    env={**os.environ, "EVAL_TASK_DIR": str(harness.TASKS_DIR / task.id)},
                                    capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.strip(), "ok")

    def test_the_task_set_is_valid(self):
        tasks = harness.load_tasks(harness.TASKS_DIR)
        self.assertGreaterEqual(len(tasks), 26)
        self.assertEqual({t.kind for t in tasks}, set(harness.KINDS))
        lazy = [t for t in tasks if t.kind == "lazy"]
        self.assertGreaterEqual(len(lazy), 6)
        for t in lazy:
            self.assertEqual(len(t.prompt.splitlines()), 1, f"{t.id}: a lazy prompt is one line")
            self.assertEqual(t.checks[-1].name, harness.NO_JUNK)
        self.assertTrue(all(t.repo == harness.FIXTURE or t.repo.startswith("https://github.com/")
                            for t in tasks))

    def test_committed_fixtures_match_their_shas(self):
        tasks = [t for t in harness.load_tasks(harness.TASKS_DIR) if t.repo == harness.FIXTURE]
        self.assertTrue(tasks)
        with tempfile.TemporaryDirectory() as tmp:
            for t in tasks:
                harness.build_fixture(t, Path(tmp) / t.id)  # raises on a mismatch


if __name__ == "__main__":
    unittest.main()
