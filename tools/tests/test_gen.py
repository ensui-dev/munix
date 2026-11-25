# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for tools/gen.py: conflict and placement checks."""
import copy
import os
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import gen  # noqa: E402

SOC = {
    "soc": {"name": "testsoc", "irq_lines": 41, "gpio_banks": 3},
    "memory": [
        {"name": "SYSRAM0", "base": 0x03000000, "size": 0x50000},
        {"name": "SYSRAM1", "base": 0x03050000, "size": 0x40000},
        {"name": "PMUSRAM", "base": 0x03090000, "size": 0x10000},
        {"name": "HIGHRAM0", "base": 0x01000000, "size": 0x20000, "loadable": False},
    ],
    "loader_owned": [
        {"name": "LOADER_CODE", "base": 0x0304A000, "end": 0x03050000},
        {"name": "LOADER_DATA", "base": 0x03088000, "end": 0x03090000},
    ],
    "forbidden": [{"name": "TOP", "base": 0x0309FFF0, "end": 0x030A0000}],
    "image": {"stage3_base": 0x03050000, "code_base": 0x03050000, "code_limit": 0x03088000,
              "vectors": 0x03004000, "data_base": 0x03004000, "data_limit": 0x0304A000,
              "stack_base": 0x03000000, "stack_top": 0x03004000, "slot_size": 0x1C00000,
              "records": 3},
    "dma": [{"controller": "dmac1", "channels": 6, "requests": 15}],
}

BOARD = {
    "board": {"name": "b", "soc": "testsoc", "bonded": {"gpio0": 26, "gpio1": 12, "gpio2": 18},
              "never_touch": {"GPIO0_14": "usb switch", "GPIO1_0": "charge"}},
    "pin": [{"pin": "GPIO2_6", "role": "powerhold", "active": "high"},
            {"pin": "GPIO2_4", "role": "backlight", "active": "high"}],
    "adc": [{"channel": 1, "role": "key_ladder"}],
    "keys": {"ladder": {"released": 950, "ranges": [[0, 69, "RIGHT"], [100, 183, "UP"]]},
             "loader_key": "RIGHT"},
}


def comp(name, **kw):
    c = {"component": {"name": name, "layer": "test", "origin": "own", "licence": "GPL-2.0-only",
                       "sources": []}}
    for k in ("uses", "requires", "provides"):
        if k in kw:
            c["component"][k] = kw.pop(k)
    c.update(kw)
    return c


PRODUCT = {"product": {"name": "p", "board": "x"}}


class GenChecks(unittest.TestCase):
    def resolve(self, comps, soc=SOC, board=BOARD, product=PRODUCT):
        return gen.resolve(copy.deepcopy(soc), copy.deepcopy(board), comps, copy.deepcopy(product))

    def assertGenError(self, comps, needle, **kw):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve(comps, **kw)
        self.assertTrue(any(needle in e for e in cm.exception.errors),
                        f"{needle!r} not in {cm.exception.errors}")

    def test_clean_config_resolves(self):
        cfg = self.resolve([comp("a", uses=["backlight"], pin=[{"pin": "GPIO2_8", "role": "x"}],
                                 irq=[{"line": 19}], dma=[{"controller": "dmac1", "channel": 0, "request": 2}],
                                 buffer=[{"name": "b", "region": "PMUSRAM", "size": 0x100}])])
        self.assertEqual(cfg.roles_used["backlight"], "a")
        self.assertEqual(cfg.buffers[0].base, 0x03090000)

    # ---- pins
    def test_pin_conflict_between_components(self):
        self.assertGenError([comp("a", pin=[{"pin": "GPIO2_8", "role": "x"}]),
                             comp("b", pin=[{"pin": "GPIO2_B0", "role": "y"}])],  # same pin, port notation
                            "already claimed by a")

    def test_pin_conflict_with_board_role(self):
        self.assertGenError([comp("a", pin=[{"pin": "GPIO2_6", "role": "mine"}])], "already claimed by board")

    def test_never_touch_pin(self):
        self.assertGenError([comp("a", pin=[{"pin": "GPIO0_14", "role": "x"}])], "never-touch")

    def test_unbonded_pin(self):
        self.assertGenError([comp("a", pin=[{"pin": "GPIO1_20", "role": "x"}])], "not bonded")

    def test_bad_pin_name(self):
        self.assertGenError([comp("a", pin=[{"pin": "GPIO2_E1", "role": "x"}])], "bad pin name")

    def test_board_pin_with_two_roles(self):
        b = copy.deepcopy(BOARD)
        b["pin"].append({"pin": "GPIO2_A6", "role": "other"})
        self.assertGenError([], "has two roles", board=b)

    def test_role_used_twice(self):
        self.assertGenError([comp("a", uses=["backlight"]), comp("b", uses=["backlight"])],
                            "already used by a")

    def test_unknown_role(self):
        self.assertGenError([comp("a", uses=["laser"])], "unknown board role")

    # ---- IRQ
    def test_irq_conflict(self):
        self.assertGenError([comp("a", irq=[{"line": 19}]), comp("b", irq=[{"line": 19}])],
                            "IRQ 19 already claimed by a")

    def test_irq_out_of_range(self):
        self.assertGenError([comp("a", irq=[{"line": 41}])], "out of range")

    # ---- DMA
    def test_dma_channel_conflict(self):
        self.assertGenError([comp("a", dma=[{"controller": "dmac1", "channel": 5}]),
                             comp("b", dma=[{"controller": "dmac1", "channel": 5}])],
                            "channel 5 already claimed by a")

    def test_dma_request_conflict(self):
        self.assertGenError([comp("a", dma=[{"controller": "dmac1", "channel": 0, "request": 2}]),
                             comp("b", dma=[{"controller": "dmac1", "channel": 1, "request": 2}])],
                            "request 2 already claimed by a")

    def test_dma_unknown_controller_and_range(self):
        self.assertGenError([comp("a", dma=[{"controller": "dmac9", "channel": 0}])], "unknown DMA controller")
        self.assertGenError([comp("a", dma=[{"controller": "dmac1", "channel": 6}])], "channel 6 out of range")

    # ---- memory: loader-owned RAM
    def test_loaded_buffer_in_loader_code_area(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "SYSRAM0", "base": 0x0304A000,
                                                "size": 0x100, "load": True}])],
                            "overlaps loader-owned LOADER_CODE")

    def test_loaded_buffer_straddling_loader_data_area(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "SYSRAM1", "base": 0x03087F00,
                                                "size": 0x200, "load": True}])],
                            "overlaps loader-owned LOADER_DATA")

    def test_noload_buffer_in_loader_area_is_allowed(self):
        cfg = self.resolve([comp("a", buffer=[{"name": "fb_top", "region": "SYSRAM1", "base": 0x03088000,
                                               "size": 0x8000}])])
        self.assertEqual(cfg.buffers[0].base, 0x03088000)

    def test_image_data_limit_override_into_loader_area(self):
        p = copy.deepcopy(PRODUCT)
        p["image"] = {"data_limit": 0x0304C000}
        self.assertGenError([], "exceeds the SoC limit", product=p)

    def test_soc_image_range_overlapping_loader_area(self):
        s = copy.deepcopy(SOC)
        s["image"]["code_limit"] = 0x03089000
        self.assertGenError([], "overlaps loader-owned LOADER_DATA", soc=s)

    def test_noload_buffer_over_image_range(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "SYSRAM0", "base": 0x03004000,
                                                "size": 0x100}])], "overlaps the image")

    def test_buffer_overlap(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "PMUSRAM", "base": 0x03090000, "size": 0x200}]),
                             comp("b", buffer=[{"name": "y", "region": "PMUSRAM", "base": 0x03090100, "size": 0x100}])],
                            "overlap")

    def test_buffer_in_forbidden_range(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "PMUSRAM", "base": 0x0309FF00, "size": 0x100}])],
                            "forbidden")

    def test_buffer_outside_region(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "PMUSRAM", "base": 0x030A0000, "size": 4}])],
                            "outside region")

    def test_loaded_buffer_in_non_loadable_region(self):
        self.assertGenError([comp("a", buffer=[{"name": "x", "region": "HIGHRAM0", "size": 4, "load": True}])],
                            "cannot hold loaded data")

    # ---- dependencies and options
    def test_missing_provider(self):
        self.assertGenError([comp("a", requires=["startup"])], "no component provides")

    def test_unknown_option_override(self):
        p = copy.deepcopy(PRODUCT)
        p["options"] = {"a.nope": True}
        self.assertGenError([comp("a")], "matches no component option", product=p)

    def test_errors_are_collected(self):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve([comp("a", irq=[{"line": 99}], pin=[{"pin": "GPIO1_0", "role": "x"}])])
        self.assertGreaterEqual(len(cm.exception.errors), 2)


class RealManifests(unittest.TestCase):
    """The checked-in T0 product must resolve, and its outputs must hold the
    loader rules."""

    def test_t0_product(self):
        soc, board, comps, product, dirs = gen.load_product(
            os.path.join(ROOT, "tests/images/t0/image.toml"), ROOT)
        cfg = gen.resolve(soc, board, comps, product)
        ld = gen.emit_linker(cfg, "soc/rknanod/ld/sections.ld")
        self.assertIn("ORIGIN = 0x03004000", ld)
        self.assertIn("__bss_end <= 0x304a000", ld)
        h = gen.emit_config_h(cfg)
        self.assertIn("BOARD_PIN_POWERHOLD ((2u << 5) | 6u)", h)
        self.assertIn("#define CFG_T0_LOADER_REBOOT 0", h)


if __name__ == "__main__":
    unittest.main()
