<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Bugs

Every confirmed or possible bug in MUNIX, found in review, in a test or on the device, with its fix. Since
2026-12-24; earlier ones are in each fix's commit message. Each area (`owners.md`) appends the bugs of its own code.

**How to add one:** read the file again, take the highest number + 1 (`M-001` for the first), append a row. Public
words only: what happened, where, how it was found, the fix and its commit (or "open").

| # | Date | Area | Where | What | Found by | Fix |
|---|---|---|---|---|---|---|
| M-001 | 2026-12-24 | media | `services/player/player.c` `player_head()` | Before a track's first sample is heard (the first output-on's 500 ms wait, a skip, a seek or a resume waiting for its first segment), the early answer gave frame 0 instead of the pending seek's target, so a second seek or a Previous in that window started from 0 and the resume point could be saved as 0 | review | 2f1c3fd: the target of a pending seek or resume, and the latest segment (also right after the seek is sent) |
| M-002 | 2026-12-24 | base | `services/storage/fs.c` | Every non-ASCII character of a long file name became `?` (names were kept ASCII), so Japanese and other names could not be shown or told apart | the device (the first night's player image) | UTF-8 names: the long name's UTF-16 into UTF-8 (surrogate pairs too, also split across exFAT name records), whole characters within 255 bytes; host-tested on FAT32 and exFAT (this commit) |
| M-003 | 2026-12-24 | media | `services/browser`, `services/player` | A folder of more than 256 entries listed only its first 256 in directory order: a folder of about 2,000 tracks hid most of them | the device (a large folder) | fixed: the folder pager (`services/library/pager.c`): a folder lists a chunk at a time, up to 4096 entries, any position about one directory pass away; the browser and the player page through it (781e121) |
| M-004 | 2026-12-24 | media | `services/browser`, `services/player` | Names were sorted on their first 47 (browser) or 39 (player) bytes: names that share a longer start (`Artist - Album - NN`, Japanese names past about 15 characters) were in an arbitrary order past it | review (while building F-005) | fixed: the pager sorts on the bytes after the prefix every name of the group shares (up to 63 bytes from there), so one album's long names sort by the part that differs (781e121) |
| M-005 | 2026-12-24 | media | `services/library/pager.c` `collect()` | The folder pager's heap of slot indices was one static array for all pagers: the browser's and the player's passes can interleave (each waits for the card mid-pass), and the other's slot numbers then indexed past the browser's 64 slots (memory corruption) | review of the F-005 change, before it landed | fixed: each pager gets its heap from its caller (`pg_open`'s `heap`); a host test runs a second pager's passes inside the first's reads (781e121) |
| M-006 | 2026-12-24 | UI | `apps/ui/ui_app.c` `item_at()` | Since BRS_READ copies from one chunk only (F-005), a list window read from two rows above the wanted row stopped at the chunk's end, so in folders larger than a chunk the one or two rows just past each chunk edge showed as `?` and could not be opened | review (of the F-005 change) | fixed: a reply that stops before the wanted row is read again from that row (F-006 step 2 commit). The same lookup re-enters the kept folder at start-up, which stopped at the first chunk edge too |
