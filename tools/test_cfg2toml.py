#!/usr/bin/env python3
"""Unit tests for cfg2toml.py.  Run: python3 tools/test_cfg2toml.py"""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cfg2toml  # noqa: E402

try:
    import tomllib
except ModuleNotFoundError:     # pragma: no cover
    import tomli as tomllib


def convert(text):
    warnings = []
    out, includes, expected = cfg2toml.convert_text(text, "t.cfg", warnings.append)
    data = tomllib.loads(out)
    assert data == expected, (data, expected)
    return data, out, warnings, includes


class TestConvert(unittest.TestCase):

    def test_types(self):
        data, _, w, _ = convert("""
            i : 42,  neg : -3,  pos : +4,  hex = 0xFF,
            f : 3.14e-2,  g : 1.5,  h : 1.,  k : .5,
            b : TRUE,  c : false,
            s : hello,  q : "two words",  e : "say \\"hi\\"",
            arr : 1 2 3,  mixed : 1 two 3.0,
        """)
        self.assertEqual(data["i"], 42)
        self.assertEqual(data["neg"], -3)
        self.assertEqual(data["pos"], 4)
        self.assertEqual(data["hex"], 255)
        self.assertEqual(data["f"], 0.0314)
        self.assertEqual(data["h"], 1.0)
        self.assertEqual(data["k"], 0.5)
        self.assertIs(data["b"], True)
        self.assertIs(data["c"], False)
        self.assertEqual(data["s"], "hello")
        self.assertEqual(data["q"], "two words")
        self.assertEqual(data["e"], 'say "hi"')
        self.assertEqual(data["arr"], [1, 2, 3])
        self.assertEqual(data["mixed"], [1, "two", 3.0])
        self.assertEqual(w, [])

    def test_key_value_spellings(self):
        data, _, _, _ = convert("a:1,\nb :2,\nc= 3,\nd =4 5,\ne : 6 ,\nf:x:y,\n")
        self.assertEqual(data, {"a": 1, "b": 2, "c": 3, "d": [4, 5], "e": 6, "f": "x:y"})

    def test_values_with_colons_and_slashes(self):
        data, _, _, _ = convert("url : http://host:80/a,\npath : /tmp/x.sock,\n")
        self.assertEqual(data, {"url": "http://host:80/a", "path": "/tmp/x.sock"})

    def test_nested_directories(self):
        data, out, _, _ = convert("""
            top : 1,
            a{ x : 1,
               b { y : 2, }
               z : 3,
            }
            a { w : 4, }
            c {
                d { e { f : 5 } }
            }
        """)
        self.assertEqual(data, {"top": 1,
                                "a": {"x": 1, "z": 3, "w": 4, "b": {"y": 2}},
                                "c": {"d": {"e": {"f": 5}}}})
        self.assertIn("[c.d.e]", out)
        self.assertNotIn("[c]\n", out)      # directories holding only directories need no header

    def test_repeated_key_becomes_array(self):
        data, _, _, _ = convert("x : 1,\nx : 2 3,\n")
        self.assertEqual(data["x"], [1, 2, 3])

    def test_missing_comma_is_reported_and_fixed(self):
        data, _, w, _ = convert("d {\n  a : 1\n  b : 2 3\n  c : 4\n}\n")
        self.assertEqual(data, {"d": {"a": 1, "b": [2, 3], "c": 4}})
        self.assertEqual(len(w), 2)
        self.assertIn("missing ','", w[0])

    def test_leading_zero_kept_as_string(self):
        data, _, w, _ = convert("perm : 0755,\n")
        self.assertEqual(data["perm"], "0755")
        self.assertEqual(len(w), 1)
        self.assertIn("octal", w[0])

    def test_special_keys_are_quoted(self):
        data, out, _, _ = convert("no-header : true,\nweird.key : 1,\n")
        self.assertEqual(data, {"no-header": True, "weird.key": 1})
        self.assertIn('"weird.key" = 1', out)

    def test_comments(self):
        data, out, _, _ = convert(
            "# Rules of config file for Polaris ConfigParser:\n"
            "# 1) comments start with #.\n"
            "\n"
            "# about module\n"
            "module {\n"
            "    lib : a.so,  # inline\n"
            "        # describes lib\n"
            "    # about fcn\n"
            "    fcn : F,\n"
            "    # port : 6400,\n"
            "}\n"
            "# the end\n")
        self.assertEqual(data, {"module": {"lib": "a.so", "fcn": "F"}})
        self.assertNotIn("Rules of config file", out)
        self.assertIn('# describes lib\nlib = "a.so"   # inline\n# about fcn\nfcn = "F"', out)
        self.assertIn("# port = 6400", out)                 # commented-out parameter converted too
        self.assertTrue(out.rstrip().endswith("# the end"))
        self.assertLess(out.index("# about module"), out.index("[module]"))

    def test_description_below_parameter(self):
        _, out, _, _ = convert("d {\n  a : 1,\n      # one line\n  b : 2,\n      # first\n      # second\n}\n")
        self.assertIn("a = 1   # one line\n", out)
        self.assertIn("# first\n# second\nb = 2\n", out)

    def test_include(self):
        data, out, _, includes = convert('d {\n  $include "sub/other.cfg"\n  x : 1,\n}\n')
        self.assertEqual(data, {"d": {"include": "sub/other.toml", "x": 1}})
        self.assertEqual(includes, ["sub/other.cfg"])

    def test_errors(self):
        for text, msg in [("d { x : 1,\n", "not closed"),
                          ("x : 1,\n}\n", "unmatched"),
                          ("x : 1,\nx { y : 2 }\n", "both as parameter and directory"),
                          ('s : "open\n', "unterminated"),
                          ("justaword\n", "expected a parameter")]:
            with self.assertRaises(cfg2toml.ConversionError) as cm:
                cfg2toml.convert_text(text, "t.cfg", lambda m: None)
            self.assertIn(msg, str(cm.exception))


class TestCommandline(unittest.TestCase):

    def test_recursive_and_force(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "sub"))
            with open(os.path.join(d, "main.cfg"), "w") as f:
                f.write('module {\n  $include "sub/inc.cfg"\n  x : 1,\n}\n')
            with open(os.path.join(d, "sub", "inc.cfg"), "w") as f:
                f.write("y : 2,\n")

            main = os.path.join(d, "main.cfg")
            self.assertEqual(cfg2toml.main([main, "--recursive"]), 0)
            self.assertTrue(os.path.exists(os.path.join(d, "main.toml")))
            self.assertTrue(os.path.exists(os.path.join(d, "sub", "inc.toml")))

            self.assertEqual(cfg2toml.main([main]), 1)              # refuses to overwrite
            self.assertEqual(cfg2toml.main([main, "--force"]), 0)


if __name__ == "__main__":
    unittest.main()
