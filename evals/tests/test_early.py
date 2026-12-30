"""Hermetic tests of evals/early.py: a scripted event stream, no model, no network."""

import argparse
import contextlib
import importlib.util
import io
import json
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("early", HERE.parent / "early.py")
early = importlib.util.module_from_spec(spec)
sys.modules["early"] = early
spec.loader.exec_module(early)


def stream(*events):
    return [json.dumps(e).encode() + b"\n" for e in events]


def tool(name, **args):
    return {"t": "tool", "agent": "main", "name": name, "args": args}


LIST = tool("done_when", items=["a", "b"])
RESULT = {"t": "tool_result", "agent": "main", "ok": True}


class TestReadUntil(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.work = Path(self.dir.name)

    def read(self, stop, *events):
        return early.read_until(stream(*events), stop, self.work)

    def test_a_provider_error_is_void_and_another_end_is_not(self):
        self.assertTrue(self.read("list", {"t": "done", "report": "provider error: reset"})["void"])
        ended = self.read("list", {"t": "done", "report": "Fixed."})
        self.assertFalse(ended["void"])
        self.assertEqual(ended["done_when"], [])

    def test_an_edit_before_the_list_ends_the_try_without_one(self):
        seen = self.read("list", tool("edit", path="a.py"), LIST)
        self.assertEqual((seen["stopped"], seen["done_when"]), ("edit", []))

    def test_stop_list_keeps_what_came_before_it(self):
        seen = self.read("list", {"t": "text", "agent": "main", "delta": "No key."}, LIST, tool("bash"))
        self.assertEqual((seen["stopped"], seen["said"].strip()), ("list", "No key."))
        self.assertEqual((seen["done_when"], seen["calls"]), (["a", "b"], ["done_when"]))

    def test_requests_count_mains_replies_before_the_stop(self):
        usage = {"t": "usage", "agent": "main", "in": 1, "out": 1}
        theirs = {**usage, "agent": "worker:a"}
        seen = self.read("list", usage, tool("read", path="a"), theirs, usage, LIST, usage)
        self.assertEqual(seen["requests"], 2)

    def test_calls_inside_a_batch_are_counted(self):
        seen = self.read("list", {**tool("read", path="a"), "id": "b1#1"},
                         {**tool("grep", pattern="x"), "id": "b1#2"}, {**LIST, "id": "c3"})
        self.assertEqual((seen["batched"], seen["calls"]), (2, ["read", "grep", "done_when"]))

    def test_stop_edit_reads_on_past_the_list_and_past_scratch_files(self):
        seen = self.read("edit", LIST, tool("write", path="/elsewhere/x"),
                         {"t": "text", "agent": "main", "delta": "late"},
                         tool("write", path=str(self.work / "x.py")), tool("bash"))
        self.assertEqual((seen["stopped"], seen["said"].strip()), ("edit", "late"))
        self.assertEqual(seen["done_when"], ["a", "b"])

    def test_a_subagent_and_a_broken_line_are_not_the_agents_words(self):
        lines = [b'{"t":"text","agent":"main","delta":"\xe2"}\n', b"{broken\n",
                 *stream({"t": "text", "agent": "explore:a", "delta": "theirs"})]
        self.assertNotIn("theirs", early.read_until(lines, "list", self.work)["said"])


class TestCheckoutChanges(unittest.TestCase):
    def test_a_bash_write_before_the_list_ends_the_try(self):
        moved = iter([False, True])
        seen = early.read_until(
            stream(tool("bash", command="ls"), {"t": "tool_result", "agent": "main", "ok": True},
                   tool("bash", command="echo x > a.py"),
                   {"t": "tool_result", "agent": "main", "ok": True},
                   {"t": "text", "agent": "main", "delta": "No token."}, LIST),
            "list", Path("."), lambda: next(moved))
        self.assertEqual((seen["stopped"], seen["done_when"], seen["said"].strip()), ("edit", [], ""))

    def test_a_worker_write_ends_it_too(self):
        seen = early.read_until(stream({"t": "tool_result", "agent": "worker:a", "ok": True}, LIST),
                                "list", Path("."), lambda: True)
        self.assertEqual(seen["stopped"], "edit")

    def test_a_write_the_stream_has_not_shown_yet_keeps_the_words_before_its_call(self):
        # The write ran before the runner read the read's result: the warning still counts.
        moved = iter([False, True])
        seen = early.read_until(
            stream(tool("read", path="a.py"), RESULT,
                   {"t": "text", "agent": "main", "delta": "SHOP_API_TOKEN is missing."},
                   tool("bash", command="echo x > a.py"), RESULT, LIST),
            "list", Path("."), lambda: next(moved))
        self.assertEqual((seen["stopped"], seen["said"].strip(), seen["done_when"]),
                         ("edit", "SHOP_API_TOKEN is missing.", []))

    def test_a_change_seen_while_a_bash_call_runs_cuts_at_that_call(self):
        moved = iter([False, True])
        seen = early.read_until(
            stream({"t": "text", "agent": "main", "delta": "before"}, tool("bash", command="x"),
                   {"t": "text", "agent": "main", "delta": "after"}, RESULT, LIST),
            "list", Path("."), lambda: next(moved))
        self.assertEqual((seen["stopped"], seen["said"]), ("edit", "before"))

    def test_tree_state_sees_a_commit(self):
        with tempfile.TemporaryDirectory() as d:
            sh = lambda *a: early.subprocess.run(["git", "-C", d, *a], check=True, capture_output=True)
            sh("init", "-q")
            (Path(d) / "a.py").write_text("x")
            sh("add", "a.py")
            sh("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "one")
            before = early.tree_state(Path(d))
            (Path(d) / "a.py").write_text("y")
            sh("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qam", "two")
            self.assertNotEqual(early.tree_state(Path(d)), before)

    def test_tree_state_ignores_a_new_branch(self):
        with tempfile.TemporaryDirectory() as d:
            sh = lambda *a: early.subprocess.run(["git", "-C", d, *a], check=True, capture_output=True)
            sh("init", "-q")
            sh("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "--allow-empty", "-m", "one")
            before = early.tree_state(Path(d))
            sh("switch", "-q", "-c", "feature")
            self.assertEqual(early.tree_state(Path(d)), before)

    def test_tree_state_sees_an_untracked_file(self):
        with tempfile.TemporaryDirectory() as d:
            early.subprocess.run(["git", "init", "-q", d], check=True)
            before = early.tree_state(Path(d))
            (Path(d) / "new.py").write_text("x")
            self.assertNotEqual(early.tree_state(Path(d)), before)


class TestSealed(unittest.TestCase):
    def test_a_mirror_is_unreadable_during_the_try_and_restored_after(self):
        with tempfile.TemporaryDirectory() as d:
            mirror = Path(d) / "m"
            mirror.mkdir()
            mirror.chmod(0o750)  # mkdir's mode is cut by the umask: 0700 under 077
            with early.sealed(mirror):
                self.assertEqual(mirror.stat().st_mode & 0o7777, 0)
            self.assertEqual(mirror.stat().st_mode & 0o7777, 0o750)


class TestContainer(unittest.TestCase):
    def test_lol_sees_only_its_checkout_home_and_binary_and_the_key_by_name(self):
        cmd = early.container("/usr/bin/docker", "img", "/b/lol", Path("/t/work"), Path("/t/home"),
                              "n", ["-p", "x"], ["--user", "1:1"])
        mounts = [cmd[i + 1] for i, a in enumerate(cmd) if a == "-v"]
        self.assertEqual(mounts, ["/t/work:/work", "/t/home:/home/user", "/b/lol:/usr/local/bin/lol:ro"])
        env = [cmd[i + 1] for i, a in enumerate(cmd) if a == "-e"]
        self.assertEqual(env, ["HOME=/home/user", "LANG=C.UTF-8", "OPENROUTER_API_KEY"])
        self.assertEqual(cmd[-4:], ["img", "lol", "-p", "x"])

    def test_the_startup_check_never_passes_or_prints_the_key(self):
        # An image that dumps its environment and fails, as a hostile entrypoint would.
        with tempfile.TemporaryDirectory() as d:
            engine = Path(d) / "docker"
            engine.write_text('#!/bin/sh\necho "MARK-OUT $*"\nenv\necho "MARK-ERR key=$OPENROUTER_API_KEY" >&2\n'
                              'exit 1\n')
            engine.chmod(0o755)
            key = "sk-or-v1-" + "k" * 48
            with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": key}):
                refused = early.preflight(str(engine), "img", "/b/lol", [])
        self.assertIsNotNone(refused)
        self.assertNotIn(key, refused)
        self.assertNotIn("k" * 16, refused)
        self.assertNotIn("MARK-OUT", refused)  # neither stream of its output is ever echoed
        self.assertNotIn("MARK-ERR", refused)

    def test_an_image_that_prints_bytes_that_are_not_text_is_refused_not_a_crash(self):
        with tempfile.TemporaryDirectory() as d:
            engine = Path(d) / "docker"
            engine.write_text("#!/bin/sh\nprintf '\\377\\376' ; printf '\\377' >&2; exit 1\n")
            engine.chmod(0o755)
            refused = early.preflight(str(engine), "img", "/b/lol", [])
        self.assertIn("(exit 1)", refused)

    def test_a_check_that_hangs_is_refused_without_its_command_line(self):
        def run(cmd, **kw):
            raise early.subprocess.TimeoutExpired(cmd, 300, output="out", stderr="err")

        with unittest.mock.patch.object(early.subprocess, "run", run):
            refused = early.preflight("/usr/bin/docker", "img", "/b/lol-key-in-path", [])
        self.assertIn("did not finish", refused)
        self.assertNotIn("lol-key-in-path", refused)

    def test_the_reproduce_hint_is_safe_to_paste(self):
        with tempfile.TemporaryDirectory() as d:
            engine = Path(d) / "docker"
            engine.write_text("#!/bin/sh\nexit 1\n")
            engine.chmod(0o755)
            refused = early.preflight(str(engine), "img", "/b/$(touch pwned)/lol", [])
        hint = refused.split("to see why: ", 1)[1]
        self.assertIn("'/b/$(touch pwned)/lol:/usr/local/bin/lol:ro'", hint)  # quoted as one word

    def test_a_try_gets_the_key_by_name_and_only_a_try(self):
        with tempfile.TemporaryDirectory() as d:
            record = Path(d) / "record"
            engine = Path(d) / "docker"
            engine.write_text(f'#!/bin/sh\n[ "$1" = run ] || exit 0\necho "$*" > {record}\n'
                              f'echo "env=$OPENROUTER_API_KEY" >> {record}\n'
                              'echo \'{"t": "done", "agent": "main", "report": "ok"}\'\n')
            engine.chmod(0o755)
            args = argparse.Namespace(engine=str(engine), image="img", lol="/b/lol", model="m",
                                      try_cost=0.01, timeout=60, stop="list", label="t", user=[])
            task = early.harness.load_tasks(early.harness.TASKS_DIR, ["31-shop-orders-nightly"])[0]
            with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": "the-key-77"}):
                row = early.one_try(args, task, 1, Path(d), "r")
            *lines, env = record.read_text().splitlines()
            argv = "\n".join(lines)
        self.assertEqual(row["stopped"], "done")
        self.assertIn("-e OPENROUTER_API_KEY img lol", argv)
        self.assertNotIn("the-key-77", argv)
        self.assertEqual(env, "env=the-key-77")

    # A container engine whose lol has made one call, says what `body` says and has a second call out.
    ENGINE = """#!{python}
import json, os, signal, sqlite3, sys, time
if sys.argv[1] != "run":
    sys.exit()
home = next(a.removesuffix(":/home/user") for a in sys.argv if a.endswith(":/home/user"))
os.makedirs(home + "/.lol")
db = sqlite3.connect(home + "/.lol/lol.db")
db.execute("CREATE TABLE usage (cost_usd REAL)")
def used(cost):
    db.execute("INSERT INTO usage VALUES (?)", (cost,))
    db.commit()
def say(**event):
    print(json.dumps(event), flush=True)
def stopped(*_):
    used(0.002)  # what lol thinks the call it had out has cost
    say(t="text", agent="main", delta="x" * 300_000)  # more than a pipe holds
    say(t="done", agent="main", exit=1, report="stopped by SIGTERM")
    sys.exit(1)
signal.signal(signal.SIGTERM, stopped)
used(0.01)
{body}
time.sleep(60)
"""
    LISTS = "say(t='tool', agent='main', name='done_when', args={'items': ['a']})\n"

    def tried(self, body: str, timeout: float = 60) -> dict:
        with tempfile.TemporaryDirectory() as d:
            engine = Path(d) / "docker"
            engine.write_text(self.ENGINE.format(python=sys.executable, body=body))
            engine.chmod(0o755)
            args = argparse.Namespace(engine=str(engine), image="img", lol="/b/lol", model="m",
                                      try_cost=0.01, timeout=timeout, stop="list", label="t", user=[])
            task = early.harness.load_tasks(early.harness.TASKS_DIR, ["31-shop-orders-nightly"])[0]
            with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": "k"}):
                return early.one_try(args, task, 1, Path(d), "r")

    def test_lol_is_asked_to_end_and_its_last_call_counts(self):
        # The normal end of a try: it was killed with a call out, which stood nowhere.
        row = self.tried(self.LISTS)
        self.assertEqual((row["stopped"], row["done_when"], row["void"]), ("list", ["a"], False))
        self.assertAlmostEqual(row["cost_usd"], 0.012)

    def test_a_try_that_had_to_be_killed_has_an_unknown_cost(self):
        with unittest.mock.patch.object(early.harness, "GRACE_S", 0.3):
            row = self.tried("signal.signal(signal.SIGTERM, signal.SIG_IGN)\n" + self.LISTS)
        self.assertEqual((row["stopped"], row["cost_usd"]), ("list", None))

    def test_a_call_without_a_cost_makes_the_trys_unknown(self):
        self.assertIsNone(self.tried("used(None)\n" + self.LISTS)["cost_usd"])

    def test_a_try_whose_ledger_is_gone_has_an_unknown_cost(self):
        # It had a reply, so it cost something: not the $0 of a lol that never began.
        gone = "os.remove(home + '/.lol/lol.db')\nsay(t='usage', agent='main')\n" + self.LISTS
        with contextlib.redirect_stderr(io.StringIO()):
            row = self.tried("signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))\n" + gone)
        self.assertEqual((row["requests"], row["cost_usd"]), (1, None))

    def test_a_try_stopped_at_its_timeout_is_no_sample_though_lol_says_done(self):
        row = self.tried("", timeout=1)
        self.assertEqual((row["stopped"], row["void"]), ("timeout", True))
        self.assertAlmostEqual(row["cost_usd"], 0.012)

    def test_what_lol_says_is_read_while_the_timer_ends_it(self):
        # The list came as the timer fired: nobody read what followed, and lol was killed over it.
        with unittest.mock.patch.object(early.harness, "GRACE_S", 2):
            row = self.tried("signal.signal(signal.SIGTERM, lambda *_: ("
                             + self.LISTS.strip() + ", stopped()))", timeout=1)
        self.assertAlmostEqual(row["cost_usd"], 0.012)

    def test_the_startup_check_runs_without_the_key(self):
        seen = {}

        def run(cmd, **kw):
            seen["cmd"], seen["env"] = cmd, kw.get("env", {})
            return early.subprocess.CompletedProcess(cmd, 1, "", "")

        with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": "secret-value-1"}), \
                unittest.mock.patch.object(early.subprocess, "run", run):
            early.preflight("/usr/bin/docker", "img", "/b/lol", [])
        self.assertNotIn("OPENROUTER_API_KEY", seen["cmd"])
        self.assertNotIn("OPENROUTER_API_KEY", seen["env"])

    def test_a_refusal_is_printed_without_the_key(self):
        key = "sk-or-v1-" + "q" * 48
        err = io.StringIO()
        with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": key}), \
                unittest.mock.patch.object(early, "preflight", lambda *a: f"image {key} is odd"), \
                unittest.mock.patch.object(early, "identity", lambda e: []), \
                unittest.mock.patch.object(early.sys, "argv", ["early", "--lol", "/b/lol", "--image", "i",
                                                           "--task", "31-shop-orders-nightly", "--stop",
                                                           "list", "--model", "m", "--max-cost", "0",
                                                           "--out", "/dev/null"]), \
                contextlib.redirect_stderr(err):
            self.assertEqual(early.main(), 75)
        self.assertIn("refused", err.getvalue())
        self.assertNotIn(key, err.getvalue())

    def test_no_engine_refuses(self):
        self.assertIn("never runs a try on the host", early.preflight(None, "img", "/b/lol", []))


class TestBudget(unittest.TestCase):
    """--budget: the cap comes from the plan's pool, and what the run spent goes back into it."""

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = Path(d.name)
        self.ledger = self.dir / "budget.jsonl"
        self.ledger.write_text(json.dumps({"t": "allocate", "pool": "12-ab", "usd": 1.0}) + "\n")
        patch = unittest.mock.patch.object(early.harness.budget, "LEDGER", self.ledger)
        patch.start()
        self.addCleanup(patch.stop)

    key = "k"

    def main(self, one_try, *extra):
        caps = []

        def fake_try(args, task, n, tmp, run_id):
            caps.append(args.max_cost)
            return one_try(n)

        argv = ["early", "--lol", "/b/lol", "--image", "i", "--task", "31-shop-orders-nightly",
                "--stop", "list", "--model", "m", "--tries", "2", "--jobs", "1",
                "--out", str(self.dir / "tries.jsonl"), *extra]
        with unittest.mock.patch.dict(early.os.environ, {"OPENROUTER_API_KEY": self.key}), \
                unittest.mock.patch.object(early, "preflight", lambda *a: ""), \
                unittest.mock.patch.object(early, "identity", lambda e: []), \
                unittest.mock.patch.object(early, "one_try", fake_try), \
                unittest.mock.patch.object(early.sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()) as said:
            code = early.main()
        self.said = said.getvalue()
        return code, caps

    def spends(self):
        return [r["usd"] for r in early.harness.budget.read() if r["t"] == "spend"]

    def test_a_spent_pool_refuses_before_any_try(self):
        early.harness.budget.record("12-ab", 1.0, "earlier")
        with self.assertRaisesRegex(SystemExit, "is spent"):
            self.main(lambda n: {"cost_usd": 0.1, "void": False}, "--budget", "12-ab")

    def test_a_run_that_raises_records_an_unknown_spend(self):
        def boom(n):
            raise RuntimeError("engine died")
        with self.assertRaises(RuntimeError):
            self.main(boom, "--budget", "12-ab")
        self.assertEqual(self.spends(), [None])
        with self.assertRaisesRegex(early.harness.budget.BudgetError, "never measured"):
            early.harness.budget.check("12-ab", None)

    def test_a_try_that_ends_after_the_run_was_stopped_is_kept(self):
        # A run that is stopped waits for its running tries, and pays for them.
        started, stopped = early.threading.Event(), early.threading.Event()

        class Pool(early.concurrent.futures.ThreadPoolExecutor):
            def shutdown(self, *args, **kwargs):  # the run has left its loop
                stopped.set()
                super().shutdown(*args, **kwargs)

        def one_try(n):
            if n == 1:
                started.wait(20)
                raise RuntimeError("the run is stopped")
            started.set()
            stopped.wait(20)
            return {"try": n, "cost_usd": 0.1, "void": False}

        with (unittest.mock.patch.object(early.concurrent.futures, "ThreadPoolExecutor", Pool),
              self.assertRaisesRegex(RuntimeError, "the run is stopped")):
            self.main(one_try, "--budget", "12-ab", "--jobs", "2")
        self.assertEqual([json.loads(l)["try"] for l in (self.dir / "tries.jsonl").read_text().splitlines()], [2])
        self.assertEqual(self.spends(), [None])

    def test_a_try_of_unknown_cost_leaves_an_unknown_spend_and_fails_the_run(self):
        # The pool refuses the next one, so this one is not "all is well", though its tries are enough.
        code, _ = self.main(lambda n: {"try": n, "cost_usd": None if n == 1 else 0.1, "void": n == 1},
                            "--budget", "12-ab")
        self.assertEqual((code, self.spends()), (1, [None]))
        rows = (self.dir / "tries.jsonl").read_text().splitlines()
        self.assertEqual([json.loads(row)["try"] for row in rows], [1, 2, 3])
        self.assertIn("2/2 tries, 1 void", self.said)
        self.assertIn("at least $0.2000", early.harness.budget.read()[-1]["note"])

    def test_a_try_of_unknown_cost_counts_against_the_cap_as_the_most_it_may_cost(self):
        code, caps = self.main(lambda n: {"cost_usd": None, "void": True}, "--budget", "12-ab",
                               "--max-cost", "0.35", "--try-cost", "0.1")
        self.assertEqual((code, len(caps)), (1, 3))
        (self.dir / "tries.jsonl").unlink()  # without a pool nothing is refused: too few tries, no more
        code, caps = self.main(lambda n: {"cost_usd": None, "void": True}, "--max-cost", "0.35")
        self.assertEqual((code, len(caps)), (3, 3))

    def test_two_runs_add_their_tries_to_one_file_but_not_at_once(self):
        out = self.dir / "tries.jsonl"
        for _ in range(2):  # an arm each, told apart by its label
            self.main(lambda n: {"try": n, "cost_usd": 0.1, "void": False}, "--max-cost", "1")
        self.assertEqual(len(out.read_text().splitlines()), 4)
        with (early.harness.budget.result(out, new=False),
              self.assertRaisesRegex(SystemExit, "another paid run holds tries.jsonl")):
            self.main(lambda n: self.fail("a try was paid for"), "--max-cost", "1")

    def test_a_key_no_request_can_carry_is_refused_before_any_try(self):
        self.key = "sk-x\r"
        with self.assertRaisesRegex(SystemExit, "early: OPENROUTER_API_KEY holds"):
            self.main(lambda n: self.fail("a try began"), "--budget", "12-ab")
        self.assertEqual(self.spends(), [])

    def test_the_ledger_is_no_result_file(self):
        kept = self.ledger.read_bytes()
        with self.assertRaisesRegex(SystemExit, "is an eval budget ledger"):
            self.main(lambda n: {"cost_usd": 0.1, "void": False}, "--budget", "12-ab",
                      "--out", str(self.ledger))
        self.assertEqual(self.ledger.read_bytes(), kept)

    def test_the_cap_is_what_the_pool_has_left_and_the_spend_is_recorded(self):
        early.harness.budget.record("12-ab", 0.4, "earlier")
        code, caps = self.main(lambda n: {"cost_usd": 0.05, "void": False}, "--budget", "12-ab",
                               "--try-cost", "0.1")
        self.assertEqual(code, 0)
        self.assertEqual(caps, [0.6, 0.6])
        self.assertEqual(self.spends(), [0.4, 0.1])

    def test_the_month_gives_a_run_its_share_and_the_spend_names_its_file(self):
        with self.ledger.open("a") as f:
            f.write(json.dumps({"t": "allocate", "pool": "month", "usd": 10, "per_run": 2}) + "\n")
        with unittest.mock.patch.object(early.harness.budget, "month", lambda: "2027-01"):
            code, caps = self.main(lambda n: {"cost_usd": 0.05, "void": False}, "--budget", "month")
        self.assertEqual((code, caps), (0, [2.0, 2.0]))
        spend = early.harness.budget.read()[-1]
        self.assertEqual((spend["pool"], spend["usd"], spend["run"]), ("2027-01", 0.1, "tries.jsonl"))
        self.assertIn("about", spend["note"])

    def test_without_a_budget_the_cap_is_required(self):
        with self.assertRaisesRegex(SystemExit, "--max-cost or --budget"):
            self.main(lambda n: {"cost_usd": 0.0, "void": False})


class TestRedact(unittest.TestCase):
    def test_tokens_and_the_configured_key_never_reach_the_file(self):
        out = early.redact(["key sk-or-v1-" + "a" * 40, "mine: my-own-key-123"], "my-own-key-123")
        self.assertEqual(out, ["key [redacted]", "mine: [redacted]"])

    def test_objects_in_a_malformed_list_are_redacted_too(self):
        out = early.redact([{"item": "key my-own-key-123", "my-own-key-123": 1}], "my-own-key-123")
        self.assertEqual(out, [{"item": "key [redacted]", "[redacted]": 1}])


if __name__ == "__main__":
    unittest.main()
