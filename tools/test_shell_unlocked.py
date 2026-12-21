#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: this project's own code.
"""No shell output under the component's lock (apps/equipment, apps/remote).

shell_print() blocks while the console's host does not read (a USB CDC port
closed mid-output), and the radio's thread takes the same lock for every slot
or event: a print under it froze the bench fan Feather (2026-12-21). Every
shell command copies what it shows under the lock and prints after unlocking.
This scans the sources, function by function, for a shell output call (or a
call handing the shell `sh` on) between a lock and its unlock.

    python -m unittest tools/test_shell_unlocked.py
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIRS = ("apps/equipment/src", "apps/remote/src")

LOCK = re.compile(r"\b(?:eq_lock|rm_lock|rm_multi_lock)\s*\(\s*\)|\bk_mutex_lock\s*\(")
UNLOCK = re.compile(r"\b(?:eq_unlock|rm_unlock)\s*\(\s*\)|\bk_mutex_unlock\s*\(")
# shell output, or a helper given the shell (print_link(sh, ...))
OUTPUT = re.compile(r"\bshell_(?:print|error|warn|info|fprintf|hexdump\w*)\s*\("
                    r"|\b\w+\s*\(\s*sh\s*,")
# the arg parsers run before any lock; they print only a refusal
PARSERS = re.compile(r"\b(?:num_arg|number_arg|on_off|percent_arg|hex_key|u16_arg"
                     r"|byte_arg)\s*\(\s*sh\s*,")


def _strip(text):
    """Comments and string/char literals blanked, lines kept."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            out.append(c + " " * (j - i - 1) + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _functions(text):
    """(name, first line, body lines) per top-level function body."""
    lines = _strip(text).split("\n")
    funcs = []
    name, start, body = None, 0, None
    for no, line in enumerate(lines, 1):
        if body is None:
            m = re.match(r"^[A-Za-z_].*?\b(\w+)\s*\(", line)
            if m and not line.rstrip().endswith(";"):
                name = m.group(1)
            if line.startswith("{") and name is not None:
                body, start = [], no
            continue
        if line.startswith("}"):
            funcs.append((name, start, body))
            name, body = None, None
            continue
        body.append((no, line))
    return funcs


def violations(text, path="<text>"):
    found = []
    locked_funcs = 0
    for name, _, body in _functions(text):
        depth = 0
        had_lock = False
        for no, line in body:
            events = [(m.start(), "lock") for m in LOCK.finditer(line)]
            events += [(m.start(), "unlock") for m in UNLOCK.finditer(line)]
            events += [(m.start(), "out") for m in OUTPUT.finditer(line)
                       if not PARSERS.match(line, m.start())]
            for _, kind in sorted(events):
                if kind == "lock":
                    depth += 1
                    had_lock = True
                elif kind == "unlock":
                    depth = max(0, depth - 1)
                elif depth > 0:
                    found.append(f"{path}:{no}: {name}: {line.strip()}")
        locked_funcs += had_lock
    return found, locked_funcs


class ShellUnlocked(unittest.TestCase):
    def test_no_shell_output_under_lock(self):
        bad = []
        sources = 0
        locked = 0
        for d in DIRS:
            files = sorted((ROOT / d).glob("*.c"))
            self.assertTrue(files, f"{d}: no sources (moved?)")
            for f in files:
                v, n = violations(f.read_text(encoding="utf-8"),
                                  f.relative_to(ROOT).as_posix())
                bad += v
                locked += n
                sources += 1
        # the scan must still see the lock (a renamed lock would pass silently)
        self.assertGreater(locked, 40, "lock calls not found: renamed?")
        self.assertEqual(bad, [], "shell output under the lock:\n" + "\n".join(bad))

    def test_scanner_flags_a_print_under_the_lock(self):
        bad = """
static int cmd_x(const struct shell *sh, size_t argc, char **argv)
{
	struct eq_glue *g = eq_lock();
	shell_print(sh, "%u", g->period);
	eq_unlock();
	return 0;
}
static int cmd_y(const struct shell *sh, size_t argc, char **argv)
{
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	print_link(sh, &l);
	k_mutex_unlock(&rm_mutex);
	return 0;
}
static int cmd_z(const struct shell *sh, size_t argc, char **argv)
{
	struct rm_multi *m = rm_multi_lock();
	if (m->n) {
		shell_error(sh, "no");
	}
	rm_unlock();
	return 0;
}
"""
        v, n = violations(bad)
        self.assertEqual(n, 3)
        self.assertEqual(len(v), 3, v)

    def test_scanner_passes_a_print_after_unlock(self):
        good = """
static int cmd_x(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long v;
	uint16_t p;
	struct eq_glue *g;

	if (num_arg(sh, argv[1], 9, &v) != 0) {
		return -EINVAL;
	}
	g = eq_lock();
	p = g->period;   /* shell_print(sh, "in a comment") */
	eq_unlock();
	shell_print(sh, "%u eq_lock()", p);
	return 0;
}
"""
        v, n = violations(good)
        self.assertEqual(n, 1)
        self.assertEqual(v, [])


if __name__ == "__main__":
    unittest.main()
