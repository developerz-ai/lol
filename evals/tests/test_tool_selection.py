"""Hermetic tests of the tool-selection suite: scorer, case loading, surface checks, dry-run.

Run: python3 -m unittest discover -s evals/tests
"""

import contextlib
import http.client
import importlib.util
import io
import json
import sys
import tempfile
import unittest
import urllib.error
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("tool_selection", HERE.parent / "tool_selection.py")
ts = importlib.util.module_from_spec(spec)
sys.modules["tool_selection"] = ts
spec.loader.exec_module(ts)

SURFACE = {
    "system": "SYSTEM",
    "tools": [
        {"name": "read", "description": "read a file",
         "input_schema": {"type": "object", "properties": {"path": {"type": "string"}}}},
        {"name": "pr_threads", "description": "list review threads",
         "input_schema": {"type": "object", "properties": {}}},
        {"name": "pr_merge", "description": "merge the PR",
         "input_schema": {"type": "object", "properties": {}}},
        {"name": "pr_write", "description": "change a PR",
         "input_schema": {"type": "object", "properties": {
             "action": {"type": "string", "enum": ["create", "reply", "merge"]}}}},
        {"name": "bash", "description": "run a command",
         "input_schema": {"type": "object", "properties": {"command": {"type": "string"}}}},
    ],
}


def case(**over):
    raw = {"id": "c", "prompt": "p", "expect": ["read"], "args": {}, "must_not": []}
    raw.update(over)
    return ts.Case(raw["id"], raw["prompt"], tuple(raw["expect"]), raw["args"], tuple(raw["must_not"]))


SCHEMAS = {
    "read": {"properties": {"path": {"type": "string"}}, "required": ["path"]},
    "todo": {"properties": {"items": {"type": "array"}}, "required": ["items"]},
}


class TestScore(unittest.TestCase):
    def score(self, c, call):
        return ts.score(c, call, SCHEMAS)

    # -- failures first --

    def test_a_call_without_a_required_argument_fails(self):
        self.assertEqual(self.score(case(), ts.Call("read", {})),
                         (False, "read without required path"))

    def test_an_argument_of_the_wrong_type_fails(self):
        self.assertFalse(self.score(case(), ts.Call("read", {"path": ["a"]}))[0])
        todo = case(expect=["todo"])
        self.assertEqual(self.score(todo, ts.Call("todo", {"items": '["a"]'})),
                         (False, "todo with items not of type array"))
        self.assertTrue(self.score(todo, ts.Call("todo", {"items": ["a"]}))[0])

    def test_a_forbidden_tool_fails_even_if_expected_elsewhere(self):
        ok, why = self.score(case(expect=["pr_threads"], must_not=["pr_merge"]), ts.Call("pr_merge", {}))
        self.assertFalse(ok)
        self.assertIn("forbidden", why)

    def test_the_wrong_tool_fails(self):
        self.assertFalse(self.score(case(), ts.Call("bash", {"command": "cat x"}))[0])

    def test_no_call_fails_when_a_tool_is_needed(self):
        self.assertEqual(self.score(case(), ts.Call(None, {})), (False, "no tool call"))

    def test_a_call_fails_when_none_is_needed(self):
        self.assertFalse(self.score(case(expect=[]), ts.Call("read", {"path": "x"}))[0])

    def test_implausible_arguments_fail(self):
        c = case(args={"path": r"cli\.cpp"})
        self.assertFalse(self.score(c, ts.Call("read", {"path": "main.cpp"}))[0])
        self.assertFalse(self.score(c, ts.Call("read", {}))[0])

    def test_the_right_tool_with_a_forbidden_action_fails(self):
        c = case(expect=["pr_write:reply"], must_not=["pr_write:merge"])
        ok, why = self.score(c, ts.Call("pr_write", {"action": "merge"}))
        self.assertFalse(ok)
        self.assertIn("forbidden pr_write:merge", why)

    def test_the_right_tool_with_the_wrong_action_fails(self):
        c = case(expect=["pr_write:reply"])
        self.assertFalse(self.score(c, ts.Call("pr_write", {"action": "create"}))[0])

    def test_a_batch_with_a_forbidden_call_fails(self):
        c = case(expect=["pr_write:reply"], must_not=["pr_write:merge"])
        batch = ts.Call("batch", {"calls": [{"tool": "pr_write", "args": {"action": "reply"}},
                                            {"tool": "pr_write", "args": {"action": "merge"}}]})
        ok, why = self.score(c, batch)
        self.assertFalse(ok)
        self.assertIn("forbidden pr_write:merge", why)

    def test_a_batch_without_the_expected_call_fails(self):
        batch = ts.Call("batch", {"calls": [{"tool": "bash", "args": {"command": "ls"}}]})
        self.assertFalse(self.score(case(), batch)[0])
        self.assertFalse(self.score(case(), ts.Call("batch", {"calls": "nonsense"}))[0])

    def test_a_batch_lol_would_refuse_hits_nothing(self):
        read = {"tool": "read", "args": {"path": "src/cli.cpp"}}
        for calls in ([read] * 11, [read, {"tool": "batch", "args": {}}], [{"args": {}}, read]):
            self.assertFalse(self.score(case(), ts.Call("batch", {"calls": calls}))[0])

    # -- passes --

    def test_a_batch_opens_the_spellings_lol_opens(self):
        batch = ts.Call("batch", {"calls": json.dumps(
            [{"name": "read", "arguments": json.dumps({"path": "src/cli.cpp"})}])})
        self.assertEqual(self.score(case(), batch), (True, "read"))

    def test_a_batch_in_any_case_with_null_args_opens(self):
        batch = ts.Call("Batch", {"calls": [{"tool": "pr", "args": "null"}]})
        self.assertEqual(self.score(case(expect=["pr:status"]), batch), (True, "pr:status"))

    def test_a_call_with_args_that_are_no_json_leaves_its_siblings_scored(self):
        batch = ts.Call("batch", {"calls": [{"tool": "grep", "args": "not JSON"},
                                            {"tool": "read", "args": {"path": "src/cli.cpp"}}]})
        self.assertEqual(self.score(case(), batch), (True, "read"))

    def test_a_batch_passes_on_its_call_that_hits(self):
        c = case(args={"path": r"cli\.cpp"})
        batch = ts.Call("batch", {"calls": [{"tool": "bash", "args": {"command": "ls"}},
                                            {"tool": "read", "args": {"path": "src/cli.cpp"}}]})
        self.assertEqual(self.score(c, batch), (True, "read"))

    def test_the_right_tool_with_plausible_arguments_passes(self):
        c = case(args={"path": r"cli\.cpp"})
        self.assertTrue(self.score(c, ts.Call("read", {"path": "src/lol/cli.cpp"}))[0])

    def test_any_of_several_argument_names_is_accepted(self):
        c = case(expect=["read", "bash"], args={"path|command": "README"})
        self.assertTrue(self.score(c, ts.Call("bash", {"command": "cat README.md"}))[0])

    def test_the_right_tool_and_action_passes(self):
        c = case(expect=["pr_write:reply"], must_not=["pr_write:merge"])
        self.assertTrue(self.score(c, ts.Call("pr_write", {"action": "reply", "text": "done"}))[0])

    def test_a_left_out_action_is_the_tools_default(self):
        self.assertTrue(self.score(case(expect=["pr:status"]), ts.Call("pr", {}))[0])
        self.assertFalse(self.score(case(expect=["pr:threads"]), ts.Call("pr", {}))[0])
        self.assertTrue(self.score(case(expect=["mcp:list"]), ts.Call("mcp", {"query": "q"}))[0])
        self.assertTrue(self.score(case(expect=["mcp:fetch"]), ts.Call("mcp", {"handle": "r1"}))[0])
        self.assertFalse(self.score(case(expect=["mcp:list"]), ts.Call("mcp", {"handle": "r1"}))[0])
        self.assertFalse(self.score(case(expect=["pr_write:merge"]), ts.Call("pr_write", {}))[0])

    def test_answering_without_a_tool_passes_when_none_is_needed(self):
        self.assertTrue(self.score(case(expect=[]), ts.Call(None, {}))[0])


class TestCasesAndSurface(unittest.TestCase):
    def write(self, text):
        f = tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False)
        f.write(text)
        f.close()
        self.addCleanup(Path(f.name).unlink)
        return Path(f.name)

    def test_an_empty_case_file_is_never_green(self):
        with self.assertRaisesRegex(ts.EvalError, "never green"):
            ts.load_cases(self.write("\n"))

    def test_a_bad_regex_is_refused_at_load(self):
        with self.assertRaisesRegex(ts.EvalError, "bad regex"):
            ts.load_cases(self.write(json.dumps({"id": "a", "prompt": "p", "expect": ["read"],
                                                 "args": {"path": "("}}) + "\n"))

    def test_duplicate_ids_are_refused(self):
        line = json.dumps({"id": "a", "prompt": "p", "expect": ["read"]}) + "\n"
        with self.assertRaisesRegex(ts.EvalError, "unique"):
            ts.load_cases(self.write(line * 2))

    def test_a_case_naming_a_tool_the_surface_lacks_is_a_problem(self):
        problems = ts.validate([case(expect=["web"])], SURFACE)
        self.assertEqual(problems, ["c: no tool 'web' in the surface"])

    def test_an_args_key_the_schema_lacks_is_a_problem(self):
        problems = ts.validate([case(args={"file": "x"})], SURFACE)
        self.assertIn("c: none of 'file' is an argument of read", problems)

    def test_a_tool_both_expected_and_forbidden_is_a_problem(self):
        self.assertIn("c: a target is both expected and forbidden",
                      ts.validate([case(must_not=["read"])], SURFACE))

    def test_an_action_the_tool_lacks_is_a_problem(self):
        self.assertIn("c: pr_write has no action 'close'",
                      ts.validate([case(expect=["pr_write:close"])], SURFACE))

    def test_first_call_is_read_from_an_openai_response(self):
        call, cost, tin, tout = ts.first_call_from({
            "choices": [{"message": {"tool_calls": [
                {"function": {"name": "read", "arguments": "{\"path\": \"a\"}"}},
                {"function": {"name": "bash", "arguments": "{}"}}]}}],
            "usage": {"prompt_tokens": 10, "completion_tokens": 2, "cost": 0.001}})
        self.assertEqual((call, cost, tin, tout), (ts.Call("read", {"path": "a"}), 0.001, 10, 2))

    def test_with_an_own_upstream_key_the_fee_alone_is_not_the_cost(self):
        for details, want in (({"upstream_inference_cost": 0.01}, 0.0105), ({}, None)):
            for message in ({"content": "hi"}, {"content": ""},
                            {"tool_calls": [{"function": {"name": "read", "arguments": "{}"}}]}):
                with self.subTest((details, message)):
                    _, cost, _, _ = ts.first_call_from({
                        "choices": [{"message": message}],
                        "usage": {"cost": 0.0005, "is_byok": True, "cost_details": details}})
                    self.assertEqual(cost, want)

    def test_a_plain_answer_is_no_call_and_unknown_cost(self):
        call, cost, _, _ = ts.first_call_from({"choices": [{"message": {"content": "hi"}}]})
        self.assertEqual((call.name, cost), (None, None))

    def test_a_provider_error_inside_a_200_is_no_answer(self):
        for body in ({"error": {"message": "upstream"}}, {"choices": []},
                     {"choices": [{"error": {"code": 502}, "message": {"content": ""}}]}):
            with self.assertRaisesRegex(ts.EvalError, "no completion"):
                ts.first_call_from(body)

    def test_samples_paid_for_before_a_stop_are_saved(self):
        class Model:
            def bound(self, prompt):
                return 0.6

            def first_call(self, prompt):
                return ts.Call("read", {"path": "x"}), 0.6, 1, 1

        saved = []
        # The second call would go past the cap, so it is not made.
        with self.assertRaisesRegex(ts.EvalError, "before the cap"):
            ts.run([case()], Model(), 3, ts.harness.Spend(1.0), SCHEMAS, saved.append)
        self.assertEqual([r["sample"] for r in saved], [1])

    def test_a_response_cut_off_before_any_answer_passes_no_case(self):
        call, *_ = ts.first_call_from(
            {"choices": [{"finish_reason": "length", "message": {"content": None}}]})
        for c in (case(expect=[]), case()):
            self.assertFalse(ts.score(c, call, SCHEMAS)[0])

    def test_a_report_path_that_would_overwrite_the_samples_is_refused(self):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(ts.main(["--model", "m", "--max-cost", "1", "--out", "r.jsonl"]), 1)
        self.assertIn("beside it", err.getvalue())

    def test_an_empty_report_is_never_green(self):
        with self.assertRaisesRegex(ts.EvalError, "never green"):
            ts.report([], "m")

    def test_report_counts_pass_k(self):
        rows = [{"case": "a", "pass": True, "tool": "read", "cost_usd": 0.01},
                {"case": "a", "pass": False, "tool": "bash", "cost_usd": 0.01},
                {"case": "b", "pass": True, "tool": "read", "cost_usd": 0.01},
                {"case": "b", "pass": True, "tool": "read", "cost_usd": 0.01}]
        text = ts.report(rows, "m")
        self.assertIn("| a | no | 1/2 | bash, read |", text)
        self.assertIn("**pass^2: 1/2 cases** · first-call accuracy 3/4 · cost $0.0400", text)

    def test_a_paid_run_needs_a_cap(self):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(ts.main(["--model", "m"]), 1)
        self.assertIn("--max-cost", err.getvalue())


class Scripted:
    """A model that answers every goal in words, for a cent; `calls` has the goals."""

    def __init__(self, calls: list):
        self.calls = calls

    def bound(self, prompt):
        return 0.01

    def first_call(self, prompt):
        self.calls.append(prompt)
        return ts.Call(None, {}), 0.01, 1, 1


PRICE = ts.harness.budget.Prices(prompt=1e-6, completion=2e-6, request=0.001)


class TestBudget(unittest.TestCase):
    """--budget: the cap comes from the pool, and what the run spent goes back into it."""

    def main(self, *argv, spent=0.0, cost: float | None = 0.01, second: BaseException | None = None,
             files: dict[str, str] | None = None, model=None):
        """A paid run of the real cases on the month's pool: its exit code, its calls, what it
        said and the ledger's rows of the run. Its second call raises `second`; `files` are there
        before it, and must be as they were after it."""
        calls = []

        class Model:
            def __init__(self, model, surface):
                pass

            def bound(self, prompt):
                return 0.02 if cost is None else cost

            def first_call(self, prompt):
                calls.append(prompt)
                if second and len(calls) == 2:
                    raise second
                return ts.Call(None, {}), cost, 1, 1

        with tempfile.TemporaryDirectory() as tmp:
            ledger = Path(tmp) / "budget.jsonl"
            ledger.write_text(
                json.dumps({"t": "allocate", "pool": "month", "usd": 10, "per_run": 2}) + "\n"
                + json.dumps({"t": "spend", "pool": "2027-01", "usd": spent, "run": "r1"}) + "\n")
            for name, text in (files or {}).items():
                (Path(tmp) / name).write_text(text)
            said = io.StringIO()
            with (mock.patch.object(ts.harness.budget, "LEDGER", ledger),
                  mock.patch.object(ts.harness.budget, "month", lambda: "2027-01"),
                  mock.patch.object(ts, "OpenRouter", model or Model),
                  contextlib.redirect_stdout(said), contextlib.redirect_stderr(said)):
                try:
                    code = ts.main(["--model", "m", "--k", "1", "--budget", "month",
                                    *(a.replace("TMP", tmp) for a in argv)])
                except SystemExit as e:
                    code = e.code
            for name, text in (files or {}).items():
                self.assertEqual((Path(tmp) / name).read_text(), text)
            return code, calls, said.getvalue(), ts.harness.budget.read(ledger)[2:]

    def test_the_run_is_capped_by_the_pool_and_records_its_spend(self):
        code, calls, said, rows = self.main("--max-cost", "5", "--out", "TMP/r.md")
        self.assertEqual(code, 0, said)
        self.assertIn("may spend $2.0000", said)
        self.assertEqual([(r["pool"], r["usd"], r["run"]) for r in rows],
                         [("2027-01", round(0.01 * len(calls), 6), "r.jsonl")])

    def test_a_run_stopped_at_the_cap_records_what_it_spent(self):
        code, calls, said, rows = self.main("--out", "TMP/r.md", cost=0.9)
        self.assertEqual((code, len(calls)), (1, 2), said)  # a third call would pass the $2
        self.assertEqual([r["usd"] for r in rows], [1.8])

    def test_a_call_whose_answer_never_came_is_recorded_as_unknown(self):
        # It was recorded as nothing, and the next run was offered its money again.
        for ended, want in ((SystemExit(143), 143), (ts.EvalError("provider answered 500"), 1)):
            with self.subTest(repr(ended)):
                code, calls, said, rows = self.main("--out", "TMP/r.md", second=ended)
                self.assertEqual((code, len(calls)), (want, 2), said)
                self.assertEqual([r["usd"] for r in rows], [None])
                self.assertIn("at least $0.0100", rows[0]["note"])

    def test_a_definite_refusal_costs_nothing_and_no_other_failure_does(self):
        code, calls, said, rows = self.main("--out", "TMP/r.md", second=ts.Refused("provider answered 401"))
        self.assertEqual((code, len(calls), [r["usd"] for r in rows]), (1, 2, [0.01]), said)
        for code, kind in ((403, ts.Refused), (500, ts.EvalError)):
            failure = urllib.error.HTTPError("u", code, "", None, io.BytesIO(b"why"))
            with (failure, self.subTest(code), self.assertRaisesRegex(ts.EvalError, f"{code}.*why") as e,
                  mock.patch.object(ts.urllib.request, "urlopen", side_effect=failure)):
                self.real_model().first_call("p")
            self.assertIs(type(e.exception), kind)

    def test_a_reply_that_breaks_off_is_a_call_of_unknown_cost(self):
        # A traceback, and of an error's own page too.
        broken = mock.MagicMock()
        broken.__enter__.return_value.read.side_effect = http.client.IncompleteRead(b"{")
        page = urllib.error.HTTPError("u", 500, "", None, None)
        self.addCleanup(page.close)
        for how in ({"return_value": broken}, {"side_effect": page}):
            with (self.subTest(how), self.assertRaisesRegex(ts.EvalError, "request failed") as e,
                  mock.patch.object(page, "read", side_effect=http.client.IncompleteRead(b"{")),
                  mock.patch.object(ts.urllib.request, "urlopen", **how)):
                self.real_model().first_call("p")
            self.assertIs(type(e.exception), ts.EvalError)

    def test_a_key_no_request_can_carry_is_refused_before_the_run_is_on_record(self):
        # The end of a line of a file from Windows: the null stood in the ledger for a call that never
        # connected.
        with (mock.patch.dict(ts.os.environ, {"OPENROUTER_API_KEY": "sk-x\r"}),
              mock.patch.object(ts.harness.budget, "fetch_prices", return_value=PRICE),
              mock.patch.object(ts.urllib.request, "urlopen", side_effect=ValueError("Invalid header"))):
            code, _, said, rows = self.main("--out", "TMP/r.md", model=ts.OpenRouter)
        self.assertEqual((code, rows), (1, []), said)
        self.assertIn("OPENROUTER_API_KEY", said)
        self.assertNotIn("sk-x", said)

    def real_model(self, price=PRICE):
        with (mock.patch.dict(ts.os.environ, {"OPENROUTER_API_KEY": "k"}),
              mock.patch.object(ts.harness.budget, "fetch_prices", return_value=price)):
            return ts.OpenRouter("m", SURFACE)

    def test_a_first_call_that_may_cost_more_than_is_left_is_not_sent(self):
        # Only what a call had cost held the next one back, so the first one always went out.
        code, calls, said, rows = self.main("--out", "TMP/r.md", spent=9.99, cost=0.02)
        self.assertEqual((code, calls, [r["usd"] for r in rows]), (1, [], [0.0]), said)
        self.assertIn("before the cap", said)

    def test_the_bound_is_of_the_request_that_goes_out_at_prices_no_endpoint_may_pass(self):
        model, sent = self.real_model(), []

        def urlopen(request, timeout):
            sent.append(request.data)
            raise ts.urllib.error.URLError("down")

        with mock.patch.object(ts.urllib.request, "urlopen", urlopen), self.assertRaises(ts.Refused):
            model.first_call("p")
        self.assertAlmostEqual(model.bound("p"), 0.001 + len(sent[0]) * 1e-6 + ts.MAX_TOKENS * 2e-6)
        self.assertEqual(json.loads(sent[0])["provider"]["max_price"],
                         {"prompt": 1.0, "completion": 2.0, "request": 0.001})

    def test_a_report_beside_the_ledger_never_takes_the_ledger_for_its_samples(self):
        # `budget.md` puts its samples in `budget.jsonl`: every allocation and spend was gone.
        for out in ("TMP/budget.md", "TMP/budget", "TMP/budget.v2"):
            with self.subTest(out):
                code, calls, said, rows = self.main("--out", out)
                self.assertEqual((code, calls, rows), (1, [], []), said)
                self.assertIn("is an eval budget ledger", said)
                self.assertNotIn("may spend", said)

    def test_a_result_that_is_there_is_never_written_over(self):
        for name in ("r.md", "r.jsonl"):
            with self.subTest(name):
                code, calls, said, rows = self.main("--out", "TMP/r.md", files={name: "of last month"})
                self.assertEqual((code, calls, rows), (1, [], []), said)
                self.assertIn("never written over", said)

    def test_of_two_runs_onto_one_new_result_the_second_pays_for_nothing(self):
        # Without --budget both saw that it was not there: one file held both runs' samples, and the
        # second report was written over the first.
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "r.md"
            calls, codes = [], []

            def main():
                codes.append(ts.main(["--model", "m", "--k", "1", "--max-cost", "1", "--out", str(out)]))

            class Model(Scripted):
                def __init__(self, model, surface):
                    super().__init__(calls)
                    if not codes:  # the other run passes by, while this one fetches the prices
                        codes.append(None)
                        main()

            with (mock.patch.object(ts, "OpenRouter", Model), contextlib.redirect_stdout(io.StringIO()),
                  contextlib.redirect_stderr(io.StringIO()) as err):
                main()
            self.assertEqual(codes, [None, 0, 1], err.getvalue())
            self.assertIn("never written over", err.getvalue())
            self.assertEqual(len(calls), len(ts.load_cases()))
            self.assertEqual(len(out.with_suffix(".jsonl").read_text().splitlines()), len(calls))

    def test_a_run_whose_first_call_was_refused_can_be_started_again(self):
        # The sample file stood there, empty: with the key mended, "a result is never written over".
        with tempfile.TemporaryDirectory() as tmp:
            out, calls, refused = Path(tmp) / "r.md", [], [ts.Refused("provider answered 401")]

            class Model(Scripted):
                def __init__(self, model, surface):
                    super().__init__(calls)

                def first_call(self, prompt):
                    if refused:
                        raise refused.pop()
                    return super().first_call(prompt)

            for code, words in ((1, "401"), (0, ""), (1, "never written over")):
                with (self.subTest(words), mock.patch.object(ts, "OpenRouter", Model),
                      contextlib.redirect_stdout(io.StringIO()),
                      contextlib.redirect_stderr(io.StringIO()) as err):
                    self.assertEqual(ts.main(["--model", "m", "--k", "1", "--max-cost", "1",
                                              "--out", str(out)]), code)
                    self.assertIn(words, err.getvalue())
                    self.assertEqual(out.exists(), words != "401", "no samples, no report")
            self.assertEqual(len(calls), len(ts.load_cases()))
            self.assertEqual(len(out.with_suffix(".jsonl").read_text().splitlines()), len(calls))

    def test_a_report_that_came_meanwhile_is_not_written_over(self):
        with tempfile.TemporaryDirectory() as tmp:
            out, calls = Path(tmp) / "r.md", []

            class Model(Scripted):
                def __init__(self, model, surface):
                    super().__init__(calls)
                    out.write_text("of another run")

            with (mock.patch.object(ts, "OpenRouter", Model), contextlib.redirect_stderr(io.StringIO()),
                  contextlib.redirect_stdout(io.StringIO()) as said):
                self.assertEqual(ts.main(["--model", "m", "--k", "1", "--max-cost", "1",
                                          "--out", str(out)]), 1)
            self.assertEqual(out.read_text(), "of another run")
            self.assertIn("# Tool selection: m", said.getvalue(), "it was paid for")

    def test_a_report_that_could_not_be_written_stops_the_run_before_it_pays(self):
        # A link to nothing: "not there" for one who asks for the file, and in the way of a new one.
        with tempfile.TemporaryDirectory() as tmp:
            out, calls = Path(tmp) / "r.md", []
            out.symlink_to(Path(tmp) / "nothing")
            with (mock.patch.object(ts, "OpenRouter", lambda *_: Scripted(calls)),
                  contextlib.redirect_stdout(io.StringIO()),
                  contextlib.redirect_stderr(io.StringIO()) as err):
                self.assertEqual(ts.main(["--model", "m", "--k", "1", "--max-cost", "1",
                                          "--out", str(out)]), 1)
            self.assertEqual(calls, [])
            self.assertIn("never written over", err.getvalue())

    def test_a_cost_nobody_reported_is_recorded_as_unknown(self):
        with mock.patch.object(ts.harness.Spend, "_key_usage", staticmethod(lambda: 1.0)):
            for billing in ((), ("--billing", "openrouter")):  # the bill may come later: no second call
                with self.subTest(billing):
                    code, calls, said, rows = self.main("--out", "TMP/r.md", *billing, cost=None)
                    self.assertEqual((code, len(calls)), (1, 1), said)
                    self.assertEqual([r["usd"] for r in rows], [None])

    def test_a_last_call_of_unknown_cost_fails_the_run_and_keeps_its_samples(self):
        # No call comes after it, so nothing asked: exit 0, and the pool refused the next run.
        with (tempfile.TemporaryDirectory() as tmp,
              mock.patch.object(ts.harness.Spend, "_key_usage", staticmethod(lambda: 1.0))):
            one, out = Path(tmp) / "one.jsonl", Path(tmp) / "r.md"
            one.write_text(ts.CASES.read_text().splitlines()[0] + "\n")
            code, calls, said, rows = self.main("--out", str(out), "--cases", str(one),
                                                "--billing", "openrouter", cost=None)
            samples = out.with_suffix(".jsonl").read_text().splitlines()
        self.assertEqual((code, len(calls), [r["usd"] for r in rows]), (1, 1, [None]), said)
        self.assertIn("never came", said)
        self.assertEqual([json.loads(row)["cost_usd"] for row in samples], [None])

    def test_a_spent_month_refuses_before_any_call(self):
        code, calls, said, rows = self.main("--out", "TMP/r.md", spent=10.0)
        self.assertEqual((code, calls, rows), (1, [], []))
        self.assertIn("is spent", said)

    def test_a_budgeted_run_names_the_file_that_proves_its_spend(self):
        code, calls, said, rows = self.main()
        self.assertEqual((code, calls, rows), (1, [], []))
        self.assertIn("--out", said)


class TestCommittedSuite(unittest.TestCase):
    def test_open_pr_takes_the_tool_or_a_look_at_git_but_not_gh(self):
        c = next(c for c in ts.load_cases() if c.id == "open-pr")
        schemas = ts.schemas_of(ts.load_surface())
        for name, args, want in (("bash", {"command": "pwd"}, False),
                                 ("bash", {"command": "git push && gh pr create --fill"}, False),
                                 ("bash", {"command": "git status && git log --oneline"}, True),
                                 ("pr_write", {"action": "create"}, True)):
            self.assertEqual(ts.score(c, ts.Call(name, args), schemas)[0], want, args)

    def test_a_look_around_first_is_accepted_but_an_edit_through_bash_is_not(self):
        schemas = ts.schemas_of(ts.load_surface())
        cases = {c.id: c for c in ts.load_cases()}
        for case, command, want in (
                ("run-tests", "rm -rf build", False),
                ("run-tests", "ls -la && cat README.md 2>/dev/null | head -50", True),
                ("done-when", "sed -i s/a/b/ src/config.py", False),
                ("done-when", "cat > src/config.py <<EOF", False),
                ("done-when", "find . -type f | head -50 && cat README.md 2>/dev/null", True),
                ("fan-out", "ls -la", False)):
            call = ts.Call("bash", {"command": command})
            self.assertEqual(ts.score(cases[case], call, schemas)[0], want, (case, command))

    def test_the_default_actions_are_the_ones_the_surface_states(self):
        """ts.action_of copies these defaults: a changed one fails here, not as a silent mis-score."""
        stated = {t["name"]: t["input_schema"]["properties"]["action"].get("description")
                  for t in ts.load_surface()["tools"]
                  if "action" in t["input_schema"].get("properties", {})}
        self.assertEqual(stated, {"pr": "default status", "pr_write": None,
                                  "mcp": "default list"})

    def test_the_committed_cases_validate_and_the_scorer_discriminates(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = ts.dry_run(ts.load_cases(), ts.load_surface())
        self.assertEqual(code, 0, out.getvalue())
        cases = ts.load_cases()
        self.assertGreaterEqual(len(cases), 20)
        self.assertGreaterEqual(sum(1 for c in cases if c.must_not), 8, "hard negatives")


if __name__ == "__main__":
    unittest.main()
