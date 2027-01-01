<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) the MUNIX contributors -->
# apps/

Sample MUNIX apps (M10b), built on the SDK only (`sdk/include`, `sdk/src`, `sdk/app.ld`) into `.mapp` containers by
`sdk/tools/mkapp.py`; a product that lists them builds them to `build/<product>/apps/`. Copy them to `/APPS/` on the
microSD (M10b, M11a, M11b) or to its top or any folder there (firmwares that open apps from the card, [T29](../docs/t29.md)). MIT, like the SDK, so they can serve as templates.

| App | File | What it shows |
|---|---|---|
| Hello | `hello.mapp` | text, keys, the start block, a heap check, the time |
| Crash test | `crash.mapp` | faults, a stack overflow, a hang (stopped with Power + B), bad syscall arguments |
| Snake | `snake.mapp` | a small game: rectangles, a frame timer, input polling |
| Memory | `memory.mapp` | memory that is got while the app runs and given back when it is wanted elsewhere (app ABI 1.4, `pool = true`) |
| Snake safe | `snake_s.mapp` | Snake's own source as a confined app: checked native code, the kind for a card (`confined = true`) |
| Stuck safe, Stuck VM | `stuck_s.mapp`, `stuckvm.mapp` | for tests: draw without a stop, then hang, and never read a key. FN has to end them |
| App list | `appmenu.mapp` | a home screen: lists the apps on the card and opens one (`munix/svc_apps.h`). The firmware brings it in its own files; it isn't allowed to run from the card |
