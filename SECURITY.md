<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Security

## Report a problem
**Privately:** on GitHub, the repository's **Security** tab, then **Report a vulnerability**. Only the maintainers see it. That is the right way
when somebody could be harmed before there is a fix, or when you're unsure.

**In the open:** an ordinary issue is fine for a weakness that is already described in our documentation, and for a dangerous mistake in
instructions (a step that could damage a player). Start the title of the second kind with `Safety:`.

Please write:
* the commit or the version, and whether you saw it on a player, in ap30emu or by reading the code;
* what an attacker needs (an app, a file on the card, a USB cable, a Bluetooth device nearby) and what they get;
* how to see it: the smallest input or program that shows it.

No firmware images of the manufacturer, flash backups or personal data, please.

## What counts
* An app from a card that gets at something it wasn't given: memory, hardware, files, or that outlives its end.
* A file (song, cover, playlist, font, theme, app) that does more than fail to open: a crash, a hang, a write outside its place.
* Anything from outside that reaches further than it should: USB, Bluetooth, a card from somebody else.
* A way to damage the boot loader, or to leave a player that can't be recovered.
* The build, the builder or the automatic checks accepting something they should refuse.

**What doesn't:** somebody who installs a harmful image on their own player. An image has the whole chip, and nothing in it can protect it from
itself. Use images you built, or from a source you trust. Faults in the manufacturer's firmware aren't ours to fix either; the public
[AP30 documentation](https://github.com/ensui-dev/hidizs-ap30-docs) takes reports about them.

## What happens next
* We aim to answer within **7 days** and to tell you what we plan.
* We fix it on `main`. There is no older version that gets fixes of its own.
* The problem and its fix are published together in [docs/bugs.md](docs/bugs.md), with your name if you want it. If a fix takes longer than
  **90 days**, we describe the problem without it, so that people can decide for themselves. We tell you before.
* What we find ourselves we may publish before it is fixed, marked as open.
* You may look for weaknesses on your own player and in ap30emu, and publish what you find. We'd like to hear it first.

This is a volunteer project. There is no reward for reports except thanks.

## How far the protection goes today
MUNIX is young. The processor has no memory protection unit, so protection against a harmful app depends on checks in software:

* **WebAssembly apps** run in a virtual machine that checks every access. From a card, the music player starts only these.
* **Checked apps** are native code that the kernel reads before every start and refuses if it could leave its own memory. The music player
  doesn't start them yet: apps that try to get past the check haven't been tried on a device so far.
* **Apps built into a firmware** aren't sealed off. So **only install firmware files from people you trust.**

A mistake in one of these checks would be a hole. Songs, covers and fonts are read by parts that aren't sealed off either; damaged ones were
tried on a computer. [docs/bugs.md](docs/bugs.md) lists the faults we know.
