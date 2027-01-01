# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for tools/hardware.py: every part of the hardware has a driver in the build or a written reason."""
import copy
import os
import sys
import tempfile
import tomllib
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import gen  # noqa: E402
import hardware  # noqa: E402

SOC = {"soc": {"irq_lines": 8},
       "block": [{"id": "timer", "base": 1, "irq": [1], "driver": "clock", "always": True},
                 {"id": "i2c", "base": 2, "irq": [2], "dma": [1], "driver": "bus"},
                 {"id": "spi", "base": 3, "none": "not wired", "kind": "unused"}]}
BOARD = {"board": {"never_touch": {"GPIO0_1": "why"}},
         "pin": [{"pin": "GPIO0_2", "role": "mute"}],
         "device": [{"id": "dac", "part": "X1", "on": ["i2c"], "addr7": 5, "roles": ["mute"], "driver": "dac"},
                    {"id": "switch", "part": "X2", "none": "never", "kind": "blocked", "blocked_pins": ["GPIO0_1"]}]}


def comp(name, layer, drives=(), irq=()):
    c = {"component": {"name": name, "layer": layer}}
    if drives:
        c["component"]["drives"] = list(drives)
    if irq:
        c["irq"] = [{"line": i} for i in irq]
    return c


COMPS = [comp("clock", "soc-driver", ["timer"], [1]), comp("bus", "soc-driver", ["i2c"], [2]),
         comp("dac", "device-driver", ["dac"]), comp("play", "service")]


class Rules(unittest.TestCase):
    def run_check(self, change=None, debt=None, kind="firmware", source=None, headers=None, **product):
        s = {"soc": copy.deepcopy(SOC), "board": copy.deepcopy(BOARD), "comps": copy.deepcopy(COMPS)}
        if change:
            change(s)
        with tempfile.TemporaryDirectory() as top:
            dirs = []
            for c in s["comps"]:
                d = os.path.join(top, c["component"]["name"])
                os.mkdir(d)
                dirs.append(d)
            if source:
                with open(os.path.join(top, "play", "play.c"), "w", encoding="utf-8") as f:
                    f.write(source)
            return hardware.check(s["soc"], s["board"], s["comps"], dirs, {"product": {"name": "p", "kind": kind, **product}}, debt or {},
                                  headers)

    def bad(self, needle, change=None, **kw):
        errors, _ = self.run_check(change, **kw)
        self.assertTrue(any(needle in e for e in errors), f"{needle!r} not in {errors}")

    def test_good(self):
        errors, text = self.run_check()
        self.assertEqual(errors, [])
        self.assertIn("NO DRIVER (unused): not wired", text)
        self.assertIn("irq 2 bus", text)

    def test_description(self):
        def block(i, **kw):
            return lambda s: s["soc"]["block"][i].update(kw)

        def dev(i, **kw):
            return lambda s: s["board"]["device"][i].update(kw)
        self.bad("needs either a driver or none", block(0, none="x"))
        self.bad("needs either a driver or none", lambda s: s["soc"]["block"][2].pop("none"))
        self.bad("must give the reason", block(2, none=" "))
        self.bad("kind must be one of", block(2, kind="later"))
        self.bad("safe must be one of", block(2, master=True))
        self.bad("safe must be one of", dev(1, power=True))
        self.bad("held_by goes with", block(2, safe="held"))
        self.bad("base 1 belongs to 'timer'", block(1, base=1))
        self.bad("interrupt 1 belongs to 'timer'", block(1, irq=[1]))
        self.bad("DMA request 1 belongs to 'i2c'", block(2, dma=[1]))
        self.bad("no interrupt 8", block(2, irq=[8]))
        self.bad("listed twice", dev(1, id="dac"))
        self.bad("unknown key 'colour'", dev(1, colour=1))
        self.bad("needs a part", dev(1, part=""))
        self.bad("no block of this SoC", dev(0, on=["i3c"]))
        self.bad("same address on i2c", dev(1, on=["i2c"], addr7=5))
        self.bad("mute belongs to 'dac' and 'switch'", dev(1, roles=["mute"]))
        self.bad("mute belongs to no device", dev(0, roles=[]))
        self.bad("GPIO0_1 belongs to no device", dev(1, blocked_pins=[]))
        self.bad("names led, which the board doesn't have", dev(1, roles=["led"]))

    def test_drivers(self):
        self.bad("whose driver is 'bus'", lambda s: s["comps"][0]["component"]["drives"].append("i2c"))
        self.bad("neither the SoC nor the board has", lambda s: s["comps"][0]["component"]["drives"].append("led"))
        self.bad("doesn't list it in drives", lambda s: s["comps"][2]["component"].pop("drives"))
        self.bad("that is a driver's work", lambda s: s["comps"][2]["component"].update(layer="service"))
        debt = {"layer": [{"component": "dac", "reason": "x"}]}
        self.assertEqual(self.run_check(lambda s: s["comps"][2]["component"].update(layer="service"), debt)[0], [])
        self.bad("no longer true", debt=debt)
        self.bad("needs a reason", debt={"layer": [{"component": "dac"}]})

    def test_a_firmware_has_them_all(self):
        def gone(s):
            del s["comps"][2]
        self.bad("no dac, the driver of dac", gone)
        self.bad("no bus, the driver of dac (through i2c)", lambda s: s["comps"].pop(1))
        self.bad("no clock, the driver of timer", lambda s: s["comps"].pop(0))
        for kind in ("stage", "test"):
            errors, text = self.run_check(gone, kind=kind)
            self.assertEqual(errors, [])
            self.assertIn("NOT IN THIS BUILD", text)
        debt = {"absent": [{"product": "p", "drivers": ["dac"], "reason": "x"}]}
        self.assertEqual(self.run_check(gone, debt)[0], [])
        self.bad("absent 'dac' of p is no longer true", debt=debt)
        self.bad("which holds 'spi' still", lambda s: s["soc"]["block"][2].update(safe="held", held_by="dma"))
        self.bad("on spi, which has no driver", lambda s: s["board"]["device"][0].update(on=["spi"]))
        self.assertEqual(set(hardware.needed(SOC, BOARD)), {"clock", "bus", "dac"})

    def test_a_choice_keeps_its_firmwares_exceptions(self):
        def choice(s):
            s["comps"][2] = comp("base", "product")
        self.assertEqual(self.run_check(choice, {"absent": [{"product": "base", "drivers": ["dac"], "reason": "x"}]})[0], [])

    def test_left_out_on_purpose(self):
        """a choice without a part: its driver may be missing when the choice says so, nothing else may"""
        def gone(s):
            del s["comps"][2]
        self.assertEqual(self.run_check(gone, left_out=["dac"])[0], [])
        self.bad("no bus, the driver of dac", lambda s: s["comps"].pop(1), left_out=["dac"])
        self.bad("left_out 'dac' is in it", left_out=["dac"])
        self.bad("which holds 'spi' still", lambda s: s["soc"]["block"][2].update(safe="held", held_by="dma"), left_out=["dma"])

    def test_reach(self):
        self.bad("interrupt 2 is i2c's", lambda s: s["comps"][3].update(irq=[{"line": 2}]))
        self.bad("interrupt 5 belongs to no block", lambda s: s["comps"][3].update(irq=[{"line": 5}]))
        src = '#include "munix/kernel.h"\n#  include <rknanod/gpio.h>\n'
        self.bad("play: includes rknanod/gpio.h", source=src)
        debt = {"reach": [{"component": "play", "headers": ["rknanod/gpio.h"], "reason": "x"}]}
        self.assertEqual(self.run_check(debt=debt, source=src)[0], [])
        self.bad("rknanod/gpio.h is no longer true", debt=debt)

    def test_headers_from_a_list(self):
        debt = {"reach": [{"component": "play", "headers": ["rknanod/gpio.h"], "reason": "x"}]}
        self.assertEqual(self.run_check(debt=debt, headers={"play": ["rknanod/gpio.h"]})[0], [])
        self.bad("play: includes rknanod/gpio.h", headers={"play": ["rknanod/gpio.h"]})
        self.bad("rknanod/gpio.h is no longer true", debt=debt, headers={"play": []})
        self.bad("play: nothing tells which hardware headers", headers={})

    def test_elf(self):
        nm = "08000000 W rk_irq0_handler\n08000010 T rk_irq1_handler\n08000020 T rk_irq2_handler\n"
        text = self.run_check()[1]
        self.assertEqual(hardware.check_elf(nm, text), [])
        self.assertIn("no component claims it", hardware.check_elf(nm + "08000030 T rk_irq5_handler\n", text)[0])
        self.assertIn("has no handler", hardware.check_elf(nm.replace("20 T", "20 W"), text)[0])
        self.assertEqual(hardware.check_elf("", self.run_check(kind="stage")[1]), [])


class Repository(unittest.TestCase):
    def check(self, path, drop=None):
        soc, board, comps, product, dirs = gen.load_product(os.path.join(ROOT, path), ROOT)
        keep = [i for i, c in enumerate(comps) if c["component"]["name"] != drop]
        return hardware.check(soc, board, [comps[i] for i in keep], [dirs[i] for i in keep], product, gen.load_debt(ROOT))

    def test_every_image(self):
        for top in ("products", "tests/images"):
            for d in sorted(os.listdir(os.path.join(ROOT, top))):
                p = f"{top}/{d}/image.toml"
                if os.path.exists(os.path.join(ROOT, p)):
                    with self.subTest(p):
                        self.assertEqual(self.check(p)[0], [])

    def test_no_product_leaves_drivers_out(self):
        """a product in the repository is complete: only a choice made with the builder may leave drivers out"""
        for d in sorted(os.listdir(os.path.join(ROOT, "products"))):
            p = os.path.join(ROOT, "products", d, "image.toml")
            if os.path.exists(p):
                with self.subTest(d), open(p, "rb") as f:
                    self.assertNotIn("left_out", tomllib.load(f)["product"])

    def test_the_player_without_its_dac(self):
        errors, _ = self.check("products/ap30-player/image.toml", drop="cs43198")
        self.assertTrue(any("no cs43198, the driver of dac" in e for e in errors), errors)


if __name__ == "__main__":
    unittest.main()
