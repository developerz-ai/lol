"""Hermetic tests of evals/early.py: a scripted event stream, no model, no network."""

import importlib.util
import json
import sys
import tempfile
import unittest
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


if __name__ == "__main__":
    unittest.main()
