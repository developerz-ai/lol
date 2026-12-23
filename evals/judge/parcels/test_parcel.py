import unittest

from parcel import code, tags


class TestParcel(unittest.TestCase):
    def test_a_code_has_five_digits(self):
        self.assertEqual(len(code()), 5)

    def test_each_tag_is_there_once(self):
        self.assertEqual(tags(["Fragile", "cold", "fragile "]), "cold, fragile")
