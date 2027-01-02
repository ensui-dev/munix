# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Kanji found by their readings (services/library/kanjiread, tools/kanjiread.py) on the host, under ASan + UBSan,
with a made-up dictionary: every answer against the same rule written another way (every spelling of a name tried)."""
import contextlib
import io
import itertools
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import kanjiread  # noqa: E402

HOSTCC = shutil.which("cc") or shutil.which("gcc")
SOURCES = ["services/library/index/%s.c" % n for n in ("libread", "collate", "librec", "idxfile")]
SOURCES += ["services/library/pager.c", "services/library/search/search.c", "services/library/kanjiread/kanjiread.c", "services/storage/fs.c",
            "soc/rknanod/src/crc32.c", "tests/host/test_kanjiread.c"]
XML = """<?xml version="1.0"?><kanjidic2>%s</kanjidic2>"""
ONE = """<character><literal>%s</literal><reading_meaning><rmgroup>%s</rmgroup>%s</reading_meaning></character>"""
WORDS = {"中": (["チュウ"], ["なか", "あた.る"], []), "村": (["ソン"], ["むら"], []), "学": (["ガク"], ["まな.ぶ"], []), "校": (["コウ"], [], []),
         "渡": (["ト"], ["わた.る", "-わた.る"], ["わたり"]), "日": (["ニチ", "ジツ"], ["ひ", "-び"], ["あき"]), "本": (["ホン"], ["もと"], [])}


def like(c):
    return kanjiread.plain(c) if "ぁ" <= c <= "ヿ" else c


def spellings(name, table):
    """every way to read it: a list of pieces, one a character"""
    pieces, before = [], ""
    for c in name:
        k = before if c == "々" else c
        r = [like(c)]
        for x in table.get(ord(k) if k else 0, ()):
            r += [x] + ([x[:-1] + "つ"] if len(x) > 1 and x[-1] in "くきちつ" else [])
        pieces.append(r)
        before = k
    return itertools.product(*pieces)


def expect(letters, name, table):
    """2: read from where a word begins, 1: from a later character, 0"""
    q, best = "".join(map(like, letters)), 0
    words = name.split(" ")
    flat, starts = "".join(words), set(itertools.accumulate([0] + [len(w) for w in words]))
    for s in spellings(flat, table):
        for i in range(len(s)):
            if "".join(s[i:]).startswith(q):
                best = max(best, 2 if i in starts else 1)
    return best


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class KanjireadHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(prefix="munix-kanjiread-")
        cls.exe = os.path.join(cls.dir.name, "t")
        inc = ["services/library/include", "services/library/index/include", "services/storage/include", "soc/rknanod/include", "sdk/include",
               "services/library/search/include", "services/library/kanjiread/include"]
        subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        *["-I" + i for i in inc], *SOURCES, "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def table(self, words):
        src, out = os.path.join(self.dir.name, "k.xml"), os.path.join(self.dir.name, "k.mkrd")
        with open(src, "w", encoding="utf-8") as f:
            f.write(XML % "".join(ONE % (c, "".join('<reading r_type="ja_on">%s</reading>' % r for r in on) + "".join('<reading r_type="ja_kun">%s</reading>' % r for r in kun)
                                         + '<reading r_type="pinyin">x</reading>', "".join("<nanori>%s</nanori>" % r for r in nan)) for c, (on, kun, nan) in words.items()))
        text = os.path.join(self.dir.name, "k.txt")
        with contextlib.redirect_stdout(io.StringIO()):
            kanjiread.main(["extract", src, "--out", text])
        table = kanjiread.readings(text)
        with open(out, "wb") as f:
            f.write(kanjiread.build(table))
        return table, out

    def run_it(self, how, table, lines=""):
        r = subprocess.run([self.exe, how, table], input=lines, capture_output=True, text=True, timeout=600)
        self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout[-500:] + r.stderr[-2000:])
        return r.stdout.splitlines()[:-1]

    def check(self, table, path, asked):
        got = self.run_it("ask", path, "".join("%s\t%s\n" % a for a in asked))
        want = [str(expect(q, n, table)) for q, n in asked]
        self.assertEqual([(a, g) for a, g, w in zip(asked, got, want) if g != w][:5], [])
        return want

    def test_named(self):
        table, path = self.table(WORDS)
        self.assertEqual(table[ord("渡")], ["と", "わた", "わたる", "わたり"])
        cases = [("なか", "中村", 2), ("なかむ", "中村", 2), ("ナカムラ", "中村", 2), ("むら", "中村", 1), ("かむ", "中村", 0), ("がっこう", "学校", 2), ("がくこう", "学校", 2),
                 ("にっぽん", "日本", 2), ("わたる", "渡る", 2), ("ひび", "日々", 2), ("にほん", "日本", 0), ("ほん", "あの 本", 2), ("のほ", "あの 本", 1), ("な", "あな", 1), ("なかまな", "中 学", 2)]
        self.assertEqual(list(map(int, self.check(table, path, [c[:2] for c in cases]))), [c[2] for c in cases])
        self.assertEqual(self.run_it("ask", path, "abc\t中村\n中\t中村\n"), ["-", "-"])

    def test_many(self):
        rnd = random.Random(1)
        kana = "あいかきくけこさしすそたちつとなにのはひまむらりるわん"
        words = {chr(0x4E00 + i): ([], ["".join(rnd.choices(kana, k=rnd.randint(1, 4))) for _ in range(rnd.randint(1, 5))], []) for i in rnd.sample(range(0x5200), 3000)}
        table, path = self.table(words)
        few, asked = rnd.sample(sorted(words), 40), []
        for _ in range(6000):
            name = "".join(rnd.choice([rnd.choice(few), rnd.choice(few), rnd.choice(kana), "々", "龥"]) for _ in range(rnd.randint(1, 4)))
            if rnd.random() < .3:
                name = name[:1] + " " + name[1:]
            s = rnd.choice(list(itertools.islice(spellings(name.replace(" ", ""), table), 300)))
            s = "".join(c for c in "".join(s[rnd.randrange(len(s)):]) if "ぁ" <= c <= "ん")[:rnd.randint(1, 7)]
            asked.append((s + rnd.choice(["", "", "", "か"]) or "な", name.strip()))
        want = self.check(table, path, asked)
        self.assertTrue(min(want.count(x) for x in "012") > 300, want)

    def test_damaged(self):
        self.run_it("bad", self.table(WORDS)[1])


if __name__ == "__main__":
    unittest.main()
