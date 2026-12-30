#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage/pace.c (when work that can wait may use a card) on the host, under ASan + UBSan; then with deliberate
mistakes in it, each of which the test has to catch (tests/host/test_pace.c)."""

import concurrent.futures
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOSTCC = shutil.which("cc")
MISTAKES = [
    ("if (p->hand) ", ""),
    ("slow + slow / 4u", "slow / 4u"),
    ("+ 10000u", ""),
    ("least < PACE_LEAST_US", "0"),
    ("if (slow > 1000000u) slow = 1000000u;", ""),
    ("need < least) need", "0) need"),
    ("need > top", "0"),
    ("h->full_us / 8u", "0u"),
    ("need < least) return", "0) return"),
    ("h->us >= need", "h->us > need"),
    ("if (what == PACE_WRITE) need =", "if (what == PACE_READ) need ="),
    ("p->write_us ? p->write_us : PACE_WRITE_US", "PACE_WRITE_US"),
    ("what == PACE_WRITE ? p->known_us : 0u", "p->known_us"),
    ("if (b > a) a = b;", "if (0) a = b;"),
    ("k > a ? k : a", "k > a && 0 ? k : a"),
    ("d < 2u * PACE_KEEP_MS ? p->slow[i][0] : 0u", "p->slow[i][0]"),
    ("p->slow[i][0] = 0;", ""),
    ("    struct pace *p = pace;\n    age(p, now);", "    struct pace *p = pace;\n    (void)now;"),
    ("        age(p, now);\n", ""),
    ("n && n != who && now - p->next_ms < NEXT_MS", "0"),
    (" && !(p->next_low && what == PACE_READ)", ""),
    ("!(p->next_low && what == PACE_READ)", "!p->next_low"),
    ("!(p->next_low && what == PACE_READ)", "what != PACE_READ"),
    ("        low = 1;\n", ""),
    ("} else if (!other) {", "} else {"),
    (" && (now - had < PACE_LOST_MS || now - had >= 0x80000000u)", " && (now | 1u)"),
    ("< PACE_LOST_MS || now - had >= 0x80000000u", "< PACE_LOST_MS"),
    (" && now - p->next_ms < NEXT_MS", ""),
    ("now - had >= PACE_LOST_MS && ", "0 && "),
    ("now - had >= PACE_LOST_MS && ", ""),
    ("        p->next = who;", ""),
    (" && now - had < 0x80000000u", ""),
    ("            if (n == who) p->next = 0;\n            return r;", "            return r;"),
    ("    if (r == PACE_NEVER) {", "    if (0) {"),
    ("    if (r == PACE_NEVER) {\n        if (n == who) p->next = 0;", "    if (r == PACE_NEVER) {"),
    ("if (p->holder == who) {", "if (p->holder == who || 1) {"),
    ("if (p->holder == who) {", "if (p->holder == who && 0) {"),
    ("p->pieces++;", ""),
    ("us > p->slow[what][0]", "1"),
    ("    if (r != PACE_WAIT) return r;\n    p->waits++;", "    p->waits++;"),
    ("p->waits++;", ""),
    ("t->stop && t->stop()", "0"),
    ("t->stop && ", ""),
    ("< most_ms", "< 2u * most_ms"),
    ("s->has = pace_wait(s->p, s, PACE_WRITE, s->most_ms, s->t) == PACE_GO;", "s->has = pace_wait(s->p, s, PACE_WRITE, s->most_ms, s->t) + 1;"),
    ("else if (s->has) pace_done", "else if (0) pace_done"),
]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class PaceHost(unittest.TestCase):
    def run_it(self, source):
        with tempfile.TemporaryDirectory(prefix="munix-pace-") as tmp:
            c, exe = os.path.join(tmp, "pace.c"), os.path.join(tmp, "test_pace")
            with open(c, "w") as f:
                f.write(source)
            subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", c, "tests/host/test_pace.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            return r.returncode == 0 and r.stdout == "ok\n", r.stdout + r.stderr[-2000:]

    def test_pace(self):
        with open(os.path.join(ROOT, "services/storage/pace.c")) as f:
            source = f.read()
        ok, out = self.run_it(source)
        self.assertTrue(ok, out)
        for old, new in MISTAKES:
            self.assertEqual(source.count(old), 1, old)
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            runs = [pool.submit(self.run_it, source.replace(old, new)) for old, new in MISTAKES]
        for (old, new), run in zip(MISTAKES, runs):
            with self.subTest(old=old, new=new):
                self.assertFalse(run.result()[0], "not caught")


if __name__ == "__main__":
    unittest.main()
