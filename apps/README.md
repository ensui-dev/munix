<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) the MUNIX contributors -->
# apps/

Sample MUNIX apps (M10b), built on the SDK only (`sdk/include`, `sdk/src`, `sdk/app.ld`) into `.mapp` containers by
`sdk/tools/mkapp.py`; a product that lists them builds them to `build/<product>/apps/`. Copy them to `/APPS/` on the
microSD. MIT, like the SDK, so they can serve as templates.

| App | File | What it shows |
|---|---|---|
| Hello | `hello.mapp` | text, keys, the start block, a heap check, the time |
| Crash test | `crash.mapp` | faults, a stack overflow, a hang (stopped with Power + B), bad syscall arguments |
| Snake | `snake.mapp` | a small game: rectangles, a frame timer, input polling |
