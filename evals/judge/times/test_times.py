import unittest

from times import at


class TestAt(unittest.TestCase):
    def test_times(self):
        self.assertEqual(at("7:30"), 27000)
        self.assertEqual(at("07:30:15"), 27015)

    def test_what_is_no_time_is_refused(self):
        self.assertRaises(AssertionError, at, None)
        self.assertRaises(AssertionError, at, "7")
        self.assertRaises(AssertionError, at, "24:00")
        self.assertRaises(AssertionError, at, "7:60")
        self.assertRaises(AssertionError, at, "7:30:60")
        self.assertRaises(AssertionError, at, "a:30")
