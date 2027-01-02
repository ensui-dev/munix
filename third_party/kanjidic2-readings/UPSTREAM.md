<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# kanjidic2-readings: how kanji can be read, from KANJIDIC2

| Item | Value |
|---|---|
| Source | KANJIDIC2, the kanji dictionary of the Electronic Dictionary Research and Development Group (EDRDG) |
| URL | https://www.edrdg.org/wiki/index.php/KANJIDIC_Project |
| Version | 2027-002, made on 2027-01-02; sha256 of the `kanjidic2.xml.gz` used: `c946fffdec17558abb3b6ab78ff6bc12db0fba0aa87af6dd921f174a78ad9e69` |
| Licence | CC BY-SA 4.0, with the Group's own terms: https://www.edrdg.org/edrdg/licence.html |
| Decision | D-053 (MUNIX specs decisions.md): data of its own in the image's store, under its own licence, with credit |
| Status | changed: `tools/kanjiread.py extract` keeps only the Japanese readings (`ja_on`, `ja_kun`, `nanori`), as they are written there, for the 12,270 kanji from U+4E00 to U+9FFF that have one |

## What is here, and why
`readings.txt` has one kanji a line with its readings. `tools/kanjiread.py build` makes `kanji.mkrd` from it, the table
that the library's search reads from the image to find a name written in kanji by the kana somebody types.

Nothing else of the dictionary is here: no meanings, no other languages' readings and no look-up codes, which partly
belong to other people.

## What its makers ask for
* **Credit** in the documentation, on the site and inside the firmware, on a page of its own such as About or Sources.
  `NOTICE` has the words; every image's `NOTICE.generated` carries it.
* **The licence and a link to the dictionary** go along: `LICENSE` and `NOTICE` here.
* **Bringing it up to date:** whoever uses the data has to have a way of doing that regularly. Ours: before each release
  of a firmware that has it, get the newest `kanjidic2.xml.gz` and run

      tools/kanjiread.py extract kanjidic2.xml.gz --out third_party/kanjidic2-readings/readings.txt

  If the text changed: update the version and sum above, `version` in `component.toml` and the entry in
  `third_party/APPROVED.toml` (`tools/gen.py --hash-vendor third_party/kanjidic2-readings`).

## Tests
`tools/tests/test_kanjiread_host.py` tests the tool and the code that reads the table, with a made-up dictionary;
`tools/tests/test_provenance.py` the rules for data.
