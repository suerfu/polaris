#!/usr/bin/env python3
"""Convert legacy polaris .cfg configuration files to TOML.

The legacy format looked like this:

    # comment
    param : value,
    module {
        daq {
            lib : ./lib/librandom.so,
            values = 1 2 3,
            comment : "quoted string",
        }
    }
    $include "other.cfg"

and is converted to

    param = "value"

    [module.daq]
    lib = "./lib/librandom.so"
    values = [1, 2, 3]
    comment = "quoted string"

Conversion rules:
  * directories `name { ... }` become tables `[a.b.name]`; parameters always come
    before sub-tables, as TOML requires, but keep their relative order.
  * values are typed: integers (including 0x hex), floats, true/false
    (case-insensitive) and strings. Several space-separated values become an array.
  * a parameter given more than once in a directory is combined into one array,
    as the old parser did.
  * `$include "file.cfg"` becomes `include = "file.toml"`; with --recursive the
    included file is converted too.
  * comments are kept: full-line comments stay with the item that follows them,
    `#` after a value becomes an inline comment (the old parser would have treated
    it as more values), and the legacy style of describing a parameter on the
    indented lines below it becomes an inline comment (one line) or a comment
    above the parameter (several lines). Commented-out parameters such as
    `# port : 6400,` are rewritten as `# port = 6400`. The old "Rules of config
    file" header block is dropped because it describes the old syntax.
  * a missing comma between two parameters is detected and reported (the old
    parser silently merged the second parameter into the first one's values).

usage:
    cfg2toml.py old.cfg                 # writes old.toml next to it
    cfg2toml.py old.cfg -o new.toml
    cfg2toml.py old.cfg -o -            # print to standard output
    cfg2toml.py *.cfg --recursive --force
"""

import argparse
import os
import re
import sys


class ConversionError(Exception):
    pass


# --------------------------------------------------------------------------------------
# Tokenizer
# --------------------------------------------------------------------------------------

class Token:
    __slots__ = ("kind", "text", "line", "inline", "col", "gap")

    def __init__(self, kind, text, line, inline=False, col=0, gap=False):
        self.kind = kind        # WORD, STRING, COMMA, LBRACE, RBRACE, COMMENT
        self.text = text
        self.line = line
        self.inline = inline    # for COMMENT: something precedes it on the same line
        self.col = col          # column of the first character
        self.gap = gap          # a blank line precedes this token

    def __repr__(self):
        return f"{self.kind}({self.text!r}@{self.line})"


def tokenize(text, filename):
    tokens = []
    i, n, line = 0, len(text), 1
    last_line_with_token = 0
    last_token_line = 0     # line of the previous token of any kind (for blank-line detection)
    line_start = 0

    def add(kind, value, inline=False):
        nonlocal last_line_with_token, last_token_line
        gap = last_token_line > 0 and line - last_token_line > 1
        tokens.append(Token(kind, value, line, inline, i - line_start, gap))
        last_token_line = line
        if kind != "COMMENT":
            last_line_with_token = line

    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
            line_start = i
        elif c.isspace():
            i += 1
        elif c == "#":
            j = text.find("\n", i)
            j = n if j < 0 else j
            add("COMMENT", text[i + 1:j].rstrip(), inline=(last_line_with_token == line))
            i = j
        elif c == '"':
            # quoted string up to the next unescaped quote
            j, buf, start_line = i + 1, [], line
            while j < n and text[j] != '"':
                if text[j] == "\\" and j + 1 < n and text[j + 1] == '"':
                    buf.append('"')
                    j += 2
                    continue
                if text[j] == "\n":
                    line += 1
                    line_start = j + 1
                buf.append(text[j])
                j += 1
            if j >= n:
                raise ConversionError(f"{filename}:{start_line}: unterminated string")
            tokens.append(Token("STRING", "".join(buf), start_line, col=i - line_start))
            last_line_with_token = last_token_line = line
            i = j + 1
        elif c in "{},":
            add({"{": "LBRACE", "}": "RBRACE", ",": "COMMA"}[c], c)
            i += 1
        else:
            j = i
            while j < n and not text[j].isspace() and text[j] not in '{},#"':
                j += 1
            add("WORD", text[i:j])
            i = j
    return drop_legacy_rules(tokens)


def drop_legacy_rules(tokens):
    """Removes the 'Rules of config file for Polaris ConfigParser' comment block that the
    shipped .cfg files carried: it describes the old syntax and is wrong for TOML."""
    out, skipping = [], False
    for t in tokens:
        if t.kind == "COMMENT":
            if "Rules of config file for Polaris ConfigParser" in t.text:
                skipping = True
                continue
            if skipping and (re.match(r"^\s*\d+\)", t.text) or not t.text.strip()):
                continue
        skipping = False
        out.append(t)
    return out


# --------------------------------------------------------------------------------------
# Parser: builds a tree of Table objects that remember comments and order
# --------------------------------------------------------------------------------------

class Param:
    def __init__(self, key, line, col):
        self.key = key
        self.values = []        # list of (raw text, was_quoted)
        self.comments = []      # full-line comments before the parameter, as (text, gap)
        self.inline = []        # inline comments
        self.after = []         # indented comment lines right below the parameter (legacy style)
        self.line = line
        self.col = col


class Table:
    def __init__(self, name, line=0):
        self.name = name
        self.line = line
        self.comments = []      # full-line comments before the table
        self.params = {}        # key -> Param (insertion ordered)
        self.tables = {}        # name -> Table (insertion ordered)
        self.trailing = []      # comments before the closing brace
        self.includes = []      # (filename, comments, line)


class Parser:
    def __init__(self, tokens, filename, warn):
        self.toks = tokens
        self.pos = 0
        self.filename = filename
        self.warn = warn

    def peek(self, k=0):
        p = self.pos + k
        return self.toks[p] if p < len(self.toks) else None

    def next(self):
        t = self.peek()
        self.pos += 1
        return t

    def where(self, tok):
        return f"{self.filename}:{tok.line}" if tok else f"{self.filename}:EOF"

    def parse(self):
        root = Table("")
        self.parse_body(root, top=True)
        return root

    # A key is a WORD that ends with ':'/'=' or is followed by a WORD starting with ':'/'='.
    # At the start of an item, 'key:value' written as one word is accepted too (strict=False);
    # after a value it is not, so values such as http://host:80 are not mistaken for keys.
    def key_at(self, k=0, strict=False):
        t = self.peek(k)
        if t is None or t.kind != "WORD":
            return False
        if strict:
            if re.match(r"^[A-Za-z0-9_.-]+[:=]$", t.text):
                return True
        elif re.search(r"[:=]", t.text):
            return True
        nxt = self.peek(k + 1)
        return nxt is not None and nxt.kind == "WORD" and nxt.text[:1] in ":="

    def parse_body(self, table, top=False):
        pending = []    # full-line comments not yet attached to an item
        while True:
            t = self.peek()
            if t is None:
                if not top:
                    raise ConversionError(f"{self.where(t)}: directory '{table.name}' is not closed")
                table.trailing += pending
                return
            if t.kind == "COMMENT":
                self.next()
                pending.append((t.text, t.gap))
            elif t.kind == "RBRACE":
                self.next()
                if top:
                    raise ConversionError(f"{self.where(t)}: unmatched '}}'")
                table.trailing += pending
                return
            elif t.kind == "COMMA":
                self.next()     # stray comma, harmless
            elif t.kind == "WORD" and t.text == "$include":
                self.next()
                f = self.next()
                if f is None or f.kind not in ("WORD", "STRING"):
                    raise ConversionError(f"{self.where(t)}: $include needs a file name")
                table.includes.append((f.text, pending, t.line))
                pending = []
            elif t.kind == "WORD" and self.peek(1) is not None and self.peek(1).kind == "LBRACE" \
                    and not self.key_at():
                self.next()
                self.next()
                self.open_table(table, t, pending)
                pending = []
            elif t.kind == "WORD" and self.key_at():
                self.parse_param(table, pending)
                pending = []
            else:
                raise ConversionError(f"{self.where(t)}: expected a parameter or directory, found {t.text!r}")

    def open_table(self, parent, tok, comments):
        name = tok.text
        if name in parent.params:
            raise ConversionError(f"{self.where(tok)}: '{name}' is used both as parameter and directory, "
                                  "which TOML cannot represent")
        sub = parent.tables.get(name)
        if sub is None:
            sub = parent.tables[name] = Table(name, tok.line)
        sub.comments += comments
        self.parse_body(sub)

    def parse_param(self, table, comments):
        t = self.next()
        m = re.search(r"[:=]", t.text)
        if m:
            key, rest = t.text[:m.start()], t.text[m.end():]
        else:
            nxt = self.next()
            key, rest = t.text, nxt.text[1:]
        if not key:
            raise ConversionError(f"{self.where(t)}: missing parameter name")
        if key in table.tables:
            raise ConversionError(f"{self.where(t)}: '{key}' is used both as parameter and directory, "
                                  "which TOML cannot represent")

        p = table.params.get(key)
        if p is None:
            p = table.params[key] = Param(key, t.line, t.col)
        p.comments += comments
        if rest:
            p.values.append((rest, False))

        while True:
            v = self.peek()
            if v is None or v.kind == "RBRACE":
                return                              # closing brace ends the value list
            if v.kind == "COMMA":
                self.next()
                # attach a comment on the same line to this parameter
                c = self.peek()
                if c is not None and c.kind == "COMMENT" and c.inline:
                    p.inline.append(self.next().text)
                # legacy style: comments indented below a parameter describe it
                c = self.peek()
                while c is not None and c.kind == "COMMENT" and not c.gap and c.col > p.col:
                    p.after.append(self.next().text)
                    c = self.peek()
                return
            if v.kind == "COMMENT":
                self.next()
                if v.inline:
                    p.inline.append(v.text)
                else:
                    p.comments.append((v.text, v.gap))  # comment between values: keep it nearby
                continue
            if v.kind == "WORD" and self.key_at(strict=True):
                self.warn(f"{self.where(v)}: missing ',' after parameter '{key}'; "
                          f"treating '{v.text.rstrip(':=')}' as a new parameter "
                          "(the old parser merged it into the previous values)")
                return
            if v.kind == "LBRACE":
                raise ConversionError(f"{self.where(v)}: unexpected '{{' in value of '{key}'")
            self.next()
            p.values.append((v.text, v.kind == "STRING"))


# --------------------------------------------------------------------------------------
# Value typing and TOML output
# --------------------------------------------------------------------------------------

BARE_KEY = re.compile(r"^[A-Za-z0-9_-]+$")
DEC_INT = re.compile(r"^[+-]?(0|[1-9][0-9]*)$")
HEX_INT = re.compile(r"^0[xX][0-9a-fA-F]+$")
TOML_FLOAT = re.compile(r"^[+-]?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?$")


def toml_key(k):
    return k if BARE_KEY.match(k) else toml_string(k)


def toml_string(s):
    out = ['"']
    for ch in s:
        if ch == '"':
            out.append('\\"')
        elif ch == "\\":
            out.append("\\\\")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "\n":
            out.append("\\n")
        elif ord(ch) < 0x20 or ord(ch) == 0x7f:
            out.append(f"\\u{ord(ch):04x}")
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def toml_value(raw, quoted, where, warn):
    """Returns (toml text, python value) for one legacy value."""
    if quoted:
        return toml_string(raw), raw
    low = raw.lower()
    if low in ("true", "false"):
        return low, low == "true"
    if HEX_INT.match(raw):
        return "0x" + raw[2:].lower(), int(raw, 16)
    if DEC_INT.match(raw):
        return raw.lstrip("+"), int(raw)
    if re.match(r"^[+-]?0[0-7]+$", raw):
        warn(f"{where}: '{raw}' has a leading zero (the old parser read it as octal "
             f"{int(raw, 8)}); kept as the string \"{raw}\" - write 0o{raw.lstrip('+-0')} for octal")
        return toml_string(raw), raw
    if TOML_FLOAT.match(raw) and ("." in raw or "e" in low):
        return raw.lstrip("+"), float(raw)
    try:
        f = float(raw)
        if re.match(r"^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$", raw):   # e.g. "1." or ".5"
            return repr(f), f
    except ValueError:
        pass
    return toml_string(raw), raw


LEGACY_PARAM_COMMENT = re.compile(r"^(\s*)([A-Za-z0-9_.-]+)\s*[:=]\s*(\S.*?)\s*,\s*$")


def convert_commented_param(c):
    """'hostname : localhost,' (a commented-out legacy parameter) -> 'hostname = "localhost"'.
    Only lines ending with ',' are touched, so ordinary prose is left alone."""
    m = LEGACY_PARAM_COMMENT.match(c)
    if not m:
        return c
    try:
        toks = tokenize(m.group(3), "<comment>")
    except ConversionError:
        return c
    if not toks or any(t.kind not in ("WORD", "STRING") for t in toks):
        return c
    vals = [toml_value(t.text, t.kind == "STRING", "", lambda *_: None)[0] for t in toks]
    text = vals[0] if len(vals) == 1 else "[" + ", ".join(vals) + "]"
    return f"{m.group(1)}{toml_key(m.group(2))} = {text}"


def comment_line(c, indent=""):
    c = convert_commented_param(c)
    return f"{indent}#{c}" if c.startswith(" ") or not c else f"{indent}# {c}"


def comment_lines(comments, indent=""):
    """comments are (text, gap) pairs; gap means a blank line preceded the comment."""
    out = []
    for text, gap in comments:
        if gap and out and out[-1] != "":
            out.append("")
        out.append(comment_line(text, indent))
    return out


class Writer:
    def __init__(self, filename, warn, include_map):
        self.filename = filename
        self.warn = warn
        self.include_map = include_map
        self.lines = []

    def emit_table(self, table, path):
        # A directory holding only sub-directories needs no [header] of its own:
        # hand its comments down to the first sub-directory instead.
        if path and table.comments and table.tables and not (table.params or table.includes or table.trailing):
            first = next(iter(table.tables.values()))
            first.comments = table.comments + first.comments
            table.comments = []

        header_needed = bool(path) and (table.params or table.includes or table.comments
                                        or table.trailing or not table.tables)
        if path:
            if table.comments and not header_needed:
                header_needed = True
            if header_needed:
                if self.lines and self.lines[-1] != "":
                    self.lines.append("")
                self.lines += comment_lines(table.comments)
                self.lines.append("[" + ".".join(toml_key(p) for p in path) + "]")

        for inc, comments, line in table.includes:
            self.lines += comment_lines(comments)

            self.lines.append(f"include = {toml_string(self.include_map(inc))}")

        for p in table.params.values():
            if p.comments and p.comments[0][1] and self.lines and self.lines[-1] != "":
                self.lines.append("")
            self.lines += comment_lines(p.comments)
            where = f"{self.filename}:{p.line}"
            if not p.values:
                self.warn(f"{where}: parameter '{p.key}' has no value; written as an empty string")
                text = '""'
            else:
                vals = [toml_value(raw, q, where, self.warn)[0] for raw, q in p.values]
                text = vals[0] if len(vals) == 1 else "[" + ", ".join(vals) + "]"
            line = f"{toml_key(p.key)} = {text}"
            inline = [c.strip() for c in p.inline]
            after = [c.strip() for c in p.after]
            # Legacy files put the description on the lines below a parameter. TOML tools
            # (including toml11, which polaris uses to write configs back out) attach a comment
            # to the key that follows it, so use an inline comment for a one-line description
            # and move longer ones above the parameter.
            if len(after) == 1 and not inline and len(line) + len(after[0]) < 100:
                inline, after = after, []
            self.lines += [comment_line(c) for c in after]
            if inline:
                line += "   # " + " ".join(inline)
            self.lines.append(line)

        if table.trailing and path:
            self.lines += comment_lines(table.trailing)

        for name, sub in table.tables.items():
            self.emit_table(sub, path + [name])

        if table.trailing and not path:     # end of the root: keep at end of file
            self.lines.append("")
            self.lines += comment_lines(table.trailing)


def expected_model(table, include_map):
    """Python representation of the converted data, used to verify the written TOML."""
    d = {}
    for inc, _, _ in table.includes:
        d["include"] = include_map(inc)
    for p in table.params.values():
        vals = [toml_value(raw, q, "", lambda *_: None)[1] for raw, q in p.values] or [""]
        d[p.key] = vals[0] if len(vals) == 1 else vals
    for name, sub in table.tables.items():
        d[name] = expected_model(sub, include_map)
    return d


def convert_text(text, filename="<input>", warn=None, include_map=None):
    """Converts legacy config text. Returns (toml_text, includes, expected_data)."""
    warn = warn or (lambda msg: print("warning: " + msg, file=sys.stderr))
    include_map = include_map or (lambda f: re.sub(r"\.cfg$", ".toml", f))

    root = Parser(tokenize(text, filename), filename, warn).parse()

    if len(root.includes) > 1:
        raise ConversionError(f"{filename}: several $include in one directory; "
                              "TOML needs them merged into one include = [...] array - please edit by hand")

    def collect(t, out):
        out += [i[0] for i in t.includes]
        for s in t.tables.values():
            if len(s.includes) > 1:
                raise ConversionError(f"{filename}: several $include in directory '{s.name}'; "
                                      "please merge them into one include = [...] array by hand")
            collect(s, out)
        return out
    includes = collect(root, [])

    w = Writer(filename, warn, include_map)
    w.lines.append(f"# Converted from {os.path.basename(filename)} by cfg2toml.py")
    w.lines.append("")
    w.emit_table(root, [])
    out = "\n".join(w.lines).rstrip("\n") + "\n"
    out = re.sub(r"\n{3,}", "\n\n", out)
    return out, includes, expected_model(root, include_map)


def verify(toml_text, expected, filename):
    try:
        import tomllib
    except ModuleNotFoundError:
        try:
            import tomli as tomllib
        except ModuleNotFoundError:
            return None
    try:
        data = tomllib.loads(toml_text)
    except Exception as e:      # noqa: BLE001 - report any parser error
        raise ConversionError(f"{filename}: generated TOML does not parse: {e}")
    if data != expected:
        raise ConversionError(f"{filename}: generated TOML does not match the input "
                              f"(got {data!r}, expected {expected!r})")
    return True


# --------------------------------------------------------------------------------------
# Commandline
# --------------------------------------------------------------------------------------

def convert_file(path, output, args, done):
    path = os.path.normpath(path)
    if path in done:
        return
    done.add(path)

    with open(path, encoding="utf-8") as f:
        text = f.read()

    warnings = []

    def warn(msg):
        warnings.append(msg)
        print("warning: " + msg, file=sys.stderr)

    toml_text, includes, expected = convert_text(text, path, warn)
    checked = verify(toml_text, expected, path)

    if output == "-":
        sys.stdout.write(toml_text)
    else:
        if output is None:
            output = re.sub(r"\.cfg$", "", path) + ".toml"
        if os.path.exists(output) and not args.force:
            raise ConversionError(f"{output} exists; use --force to overwrite")
        with open(output, "w", encoding="utf-8") as f:
            f.write(toml_text)
        status = "verified" if checked else "not verified (needs Python 3.11+ or tomli)"
        print(f"{path} -> {output} ({status}"
              + (f", {len(warnings)} warning(s)" if warnings else "") + ")", file=sys.stderr)

    base = os.path.dirname(path)
    for inc in includes:
        inc_path = inc if os.path.isabs(inc) else os.path.join(base, inc)
        if args.recursive and output != "-":
            convert_file(inc_path, None, args, done)
        elif inc.endswith(".cfg"):
            print(f"note: {path} includes {inc}; convert it too (or use --recursive)", file=sys.stderr)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", help="legacy .cfg file(s)")
    ap.add_argument("-o", "--output", help="output file, or - for standard output (only with one input)")
    ap.add_argument("-r", "--recursive", action="store_true", help="also convert files pulled in with $include")
    ap.add_argument("-f", "--force", action="store_true", help="overwrite existing output files")
    args = ap.parse_args(argv)

    if args.output and len(args.inputs) > 1:
        ap.error("-o can only be used with a single input file")

    done = set()
    status = 0
    for path in args.inputs:
        try:
            convert_file(path, args.output, args, done)
        except (ConversionError, OSError) as e:
            print(f"error: {e}", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
