<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# The builder

Choose which parts of a firmware you want, see what that does to its limits, and build the image. Today it is a command
line for developers: it needs what [building.md](building.md) lists. It makes a file and never writes to a device.

```
builder/munix-builder.py firmwares                          what you can start from
builder/munix-builder.py parts  <firmware>                  its parts, their cost, which can be left out
builder/munix-builder.py show   <firmware> --without a,b    what each limit has left
builder/munix-builder.py choose <firmware> --save my.toml   switch parts on and off, limits after each step
builder/munix-builder.py image  my.toml --out MY.IMG        build it
builder/munix-builder.py pack   <firmware> ... --out DIR     compile once, to join choices without a compiler
```
Start it with `python3 -I`. The first use builds the firmware once, to measure it.

## A firmware in its own folder
Start the builder in that folder ([new-firmware.md](new-firmware.md)), or name it with `--project FOLDER`. It then works on the
`image.toml` there, with the parts of both folders, and builds into that folder's `build/`. With only one firmware there,
its name can be left out:
```
python3 -I munix/builder/munix-builder.py parts
python3 -I munix/builder/munix-builder.py image --without mod-opus --out MY.IMG
```
The part that `main` names in `[product]` can't be left out. For ready-made parts see `pack --with` below.

## A choice is a file
```toml
[choice]
name = "my-player"
base = "products/<firmware>/image.toml"    # in a folder of its own: "image.toml"
without = ["mod-opus"]
```
It can be kept, shared and built again. The same choice, source, compiler and `SOURCE_DATE_EPOCH` give the same image.

## The limits
They run out separately, so each is shown on its own: storage in the firmware slot, program code, permanent memory,
the memory an app gets while it runs, and the largest module while it is open.

| Word | Means |
|---|---|
| measured | read from a finished build of exactly this source |
| estimated | a part linked into the firmware is left out: the total less that part's share in the linker's map |
| unknown | nobody has measured it. Processing time is unknown for every part today |

## What "can be left out" means
The build's own checks (`tools/gen.py`) allow it. That does not yet show that the firmware *works* without the part:
such a firmware has to be run too. A part that others need, that the firmware starts itself, or that holds a part of the
hardware still (`held_by`, `tools/hardware.py`), is refused with the reason. A driver left out is named in the image's
`left_out`, so that the check can tell it from a forgotten one.

## When it doesn't fit
A build that is too large is refused with the limit, how much is too much, and what else could be left out:
```
It doesn't fit: 10.5 KB too much program code.
To make room, leave out this as well (estimated, only a build shows it for sure):
  Music library: frees 27.2 KB program code
```
The proposal is the smallest number of parts, at most three, whose shares in the failed build's map are enough. A part can
need more once another is gone, for example memory they shared; so a proposal is an estimate until it is built.

## Two ways to the same image
Parts that are files of their own (codec modules, apps in the resource store) can be left out without compiling again:
`tools/mkimage.py` joins what is there. The system's own code in the store (`[piece]`) comes and goes with the parts that call it. The tests check that the joined image and the compiled one are the same file.
A part linked into the firmware needs a build, or a folder of ready-made parts.

## Variants
A firmware made from another one (`variant_of`, [building.md](building.md)) can be a base like any other. A choice without anything
that the variant adds is the other firmware again: it gets that one's name, file name and `variation`. In what the browser
page reads, the parts that a variant adds are listed as `off`: they start switched off.

## Ready-made parts
`pack` compiles each firmware once and puts every compiled piece into a folder, with the manifests and tools the checks
read: `DIR/munix`. With `--root DIR/munix` (or from that folder itself) the builder then joins a choice instead of compiling it: about a
second, no compiler, the same file, and beside it the same `NOTICE.generated` (whose work is in the image, under what licence). That is how the builder can run in a browser, on the user's own computer.

`--with FOLDER`, as often as you like, takes along a firmware that lies outside MUNIX. Its own files go to
`DIR/projects/<its folder's name>/`; MUNIX's files and equal pieces are there once. To join from such a pack, name both:
`--root DIR/munix --project DIR/projects/<name>`. Two firmwares of one name are refused.

* `builder/link.py` does what the build's own link does, following the same linker scripts. A statement or a kind of
  relocation it doesn't know is an error, never a guess.
* Each piece is stored with the settings it was compiled for. If a choice needs a piece in a form that isn't there, the
  builder refuses it. Few pieces have more than one form: those that change with a part's `[without]` `ui`.
* Parts named in `[product] joined` and what they require are one object, packed as such. They can't be left out, and the
  list of parts shows their size together.
* A joined program gets the same checks as a compiled one: that every part of the hardware has its driver and every
  interrupt its handler (`tools/hardware.py`), and how much stack a system call needs (`tools/stackcheck.py`). There is no
  disassembler to ask then, so each piece is stored with what the stack check found in its functions, and each component
  with the hardware headers it includes. A function or component nobody knows this about stops the join.
* Figures are measured for every choice then, since joining gives the finished program's sizes.
* `--figures FILE` works out every combination for a page (`builder/web.py`), so that it can answer at once.

## For a part to show up well
Its `component.toml` is all the builder reads. An optional section gives it a name and a sentence in plain words:
```toml
[about]
title = "Opus"
text = "Plays .opus files with music. Without it these files can't be played."
```
The title has at most 40 characters. `helper = true` in `[component]` marks a part that is of no use by itself: it is left
out together with the last part that requires it, and listed as "comes with others" with its cost.

A part whose absence changes more than the component list says so in `[without]`: `stored` lists files of the image that
nobody reads then, `ui` sets keys of the product's `[ui]`. Such a choice can make the program larger, not smaller, so the
builder shows no figures for it until it is built.

## Tests
`python3 -I -m unittest discover -s builder/tests`; with `BUILDER_BUILD=1` they also build every firmware, and build
it without each part that is a file of its own. `test_ready.py` then packs every firmware and compares the joined images
with the compiled ones; without that setting it compares small programs with what GNU ld makes of them.

## Not there yet
Adding parts a firmware doesn't list, choosing by needs, options, and publishing the browser page.
