"""Hermetic tests of the eval harness: a local upstream repo, fake agents, no network, no model.

Run: python3 -m unittest discover -s evals/tests
"""

import contextlib
import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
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
        (d / "task.json").write_text(json.dumps(task))
        (d / "prompt.md").write_text("add() subtracts; make it add.\n")
        return d

    def close(self):
        shutil.rmtree(self.tmp)


class TestHarness(unittest.TestCase):
    def setUp(self):
        self.fx = Fixture()
        self.ws = harness.Workspace(self.fx.work)
        self.task = harness.load_tasks(self.fx.tasks)[0]

    def tearDown(self):
        self.fx.close()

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
        spend.record(harness.Usage(cost_usd=0.10), "lol")
        with self.assertRaisesRegex(harness.EvalError, "spend cap"):
            spend.remaining()

    def test_unknown_cost_under_a_cap_stops_the_run(self):
        os.environ.pop("OPENROUTER_API_KEY", None)
        spend = harness.Spend(5.0)
        with self.assertRaisesRegex(harness.EvalError, "cannot be enforced"):
            spend.record(harness.Usage(cost_usd=None), "lol")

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
        self.assertIn("null: always-ok", out.getvalue(), "an unexpected null pass shows its check output")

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

    def test_grading_does_not_leak_hidden_files_into_the_work_tree(self):
        work = self.ws.checkout(self.task, "t")
        harness.grade(self.ws, self.task, work, 60)
        self.assertFalse((work / "test_calc.py").exists())

    # -- agents through fake binaries --

    def fake_lol(self, body):
        path = self.fx.tmp / "fake-lol"
        path.write_text(f"#!{sys.executable}\nimport sys, json, os\n{textwrap.dedent(body)}")
        path.chmod(0o755)
        return harness.LolAgent(str(path), "cheap-model")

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

    def test_lol_agent_nudged_once_counts_one_message_and_gets_the_budget(self):
        agent = self.fake_lol(
            f"""
            args = sys.argv[1:]
            assert "--max-cost" in args, args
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

    # -- report --

    def test_report_table(self):
        rows = [
            {"task": "01-calc-add", "kind": "bugfix", "agent": "lol", "model": "m", "run": 1,
             "pass": True, "human_messages": 0, "tokens_in": 1500, "tokens_out": 500,
             "cache_read": 0, "cost_usd": 0.02, "wall_s": 60},
            {"task": "01-calc-add", "kind": "bugfix", "agent": "claude", "model": "m", "run": 1,
             "pass": False, "human_messages": 3, "tokens_in": 9000, "tokens_out": 1000,
             "cache_read": 0, "cost_usd": None, "wall_s": 120},
        ]
        text = harness.report(rows)
        self.assertIn("| 01-calc-add | bugfix | 0/1 | 3 | 10.0k | ? | 2.0 min | 1/1 | 0 | 2.0k | $0.02 | 1.0 min |", text)
        self.assertIn("| lol | 1/1 | 1/1 | 0 | 2.0k | $0.02 | $0.020 |", text)
        self.assertIn("| claude | 0/1 | 0/1 | 3 | 10.0k | ? | n/a (0 passed) |", text)


class TestCommittedTasks(unittest.TestCase):
    def test_the_task_set_is_valid(self):
        tasks = harness.load_tasks(harness.TASKS_DIR)
        self.assertEqual(len(tasks), 20)
        self.assertEqual({t.kind for t in tasks}, set(harness.KINDS))
        self.assertTrue(all(t.repo.startswith("https://github.com/") for t in tasks))


if __name__ == "__main__":
    unittest.main()
