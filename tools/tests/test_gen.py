# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for tools/gen.py: conflict and placement checks."""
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
    for k in ("uses", "parks", "requires", "provides"):
        if k in kw:
            c["component"][k] = kw.pop(k)
    c.update(kw)
    return c


def irq(line, prio=0xA0, band="kernel"):
    return {"line": line, "prio": prio, "band": band}


def exc(name, prio=0xF8, band="kernel", **kw):
    return {"name": name, "prio": prio, "band": band, **kw}


PRODUCT = {"product": {"name": "p", "board": "x"}}


class GenChecks(unittest.TestCase):
    def resolve(self, comps, soc=SOC, board=BOARD, product=PRODUCT):
        return gen.resolve(copy.deepcopy(soc), copy.deepcopy(board), comps, copy.deepcopy(product))

    def assertGenError(self, comps, needle, **kw):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve(comps, **kw)
        self.assertTrue(any(needle in e for e in cm.exception.errors),
                        f"{needle!r} not in {cm.exception.errors}")

    def test_image_layout(self):
        self.resolve([], product={**PRODUCT, "image": {"stack_top": 0x03003000}})
        for img, needle in (({"stack_top": 0x03006000}, "overlaps the"), ({"stack_base": 0x03004000, "stack_top": 0x03000000}, "upside down"),
                            ({"stack_base": 0x02000000, "stack_top": 0x02001000}, "not inside one memory"),
                            ({"records": 4}, "image.records is fixed"), ({"slot_size": 0x100000}, "image.slot_size is fixed")):
            self.assertGenError([], needle, product={**PRODUCT, "image": img})

    def test_helper(self):
        for ok in (True, False):
            c = comp("a")
            c["component"]["helper"] = ok
            self.resolve([c])
        c["component"]["helper"] = "yes"
        self.assertGenError([c], "helper must be true or false")

    def test_without_section(self):
        self.resolve([comp("a", without={"stored": ["large.mfnt"], "ui": {"large_text": False}})])
        for bad, needle in (({"stored": "x"}, "without.stored must be"), ({"ui": {"large_text": 1}}, "a: without: ui.large_text"),
                            ({"options": {}}, "unknown without key 'options'"), ("x", "[without] must be a table")):
            self.assertGenError([comp("a", without=bad)], needle)

    def test_about_section(self):
        self.resolve([comp("a", about={"title": "Card", "text": "Reads files from the card."})])
        for bad, needle in (({"title": "Card"}, "about.text must be"), ({"title": " ", "text": "x"}, "about.title must be"),
                            ({"title": "x" * 41, "text": "x"}, "longer than 40"), ({"title": 1, "text": "x"}, "about.title must be"),
                            ({"title": "a", "text": "x\ny"}, "about.text must be"), ("Card", "[about] must be a table"),
                            ({"title": "a", "text": "x", "cost": "1"}, "unknown about key 'cost'")):
            self.assertGenError([comp("a", about=bad)], needle)

    def test_ui_section(self):
        ok = {"name": "Stopwatch", "themes": ["dark"], "styles": ["smooth"], "large_text": False,
              "chars": {"hero": "0123456789:.", "heading": ""}, "scene": {"nodes": 16, "arena": 512}}
        self.resolve([], product={**PRODUCT, "ui": ok})
        self.resolve([], product={**PRODUCT, "ui": {}})
        self.resolve([], product={**PRODUCT, "ui": {"scene": {"nodes": 16}}})
        for bad, needle in (({"theme": ["dark"]}, "unknown ui key 'theme'"), ({"themes": "dark"}, "ui.themes must be"),
                            ({"themes": []}, "at least one"), ({"styles": ["smooth", "smooth"]}, "none twice"),
                            ({"themes": [1]}, "ui.themes must be"), ({"large_text": 1}, "ui.large_text must be"),
                            ({"name": " "}, "can be shown"), ({"name": "a\nb"}, "can be shown"), ({"name": 3}, "ui.name must be"),
                            ({"chars": {"big": "1"}}, "unknown text role 'big'"), ({"chars": {"hero": 1}}, "ui.chars.hero"),
                            ({"chars": "12"}, "ui.chars must be"), ({"scene": 16}, "ui.scene must be"),
                            ({"scene": {"node": 16}}, "unknown ui.scene key 'node'"), ({"scene": {"nodes": "16"}}, "ui.scene.nodes must be"),
                            ({"scene": {"arena": True}}, "ui.scene.arena must be"), ([], "must be a table")):
            self.assertGenError([], needle, product={**PRODUCT, "ui": bad})

    def test_ui_reaches_only_generators_that_ask(self):
        def rules(ui, command):
            c = comp("u", generated=[{"files": ["a.c"], "command": command, "deps": ["tools/t.py"], "compile": ["a.c"]}])
            p = {**PRODUCT, **({"ui": ui} if ui is not None else {})}
            mk = gen.emit_sources_mk(self.resolve([c], product=p), ["u"], "/r", gen_out="/r/b/gen")
            return mk[mk.index("&:") if "&:" in mk else 0:].split("\n")[:2]
        asks, plain = "tools/t.py {tokens} {ui}", "tools/t.py {tokens}"
        dep, cmd = rules({"themes": ["dark"]}, asks)
        self.assertIn("b/gen/ui.toml", dep)
        self.assertTrue(cmd.endswith("--ui b/gen/ui.toml"), cmd)
        for ui, command in ((None, asks), ({"themes": ["dark"]}, plain), (None, plain)):
            dep, cmd = rules(ui, command)
            self.assertNotIn("ui.toml", dep + cmd)

    def test_ui_file(self):
        """the file those tools read says what the complete description says, a variant's with what it takes over"""
        ui = {"name": 'A "b" \\ é', "themes": ["dark", "light"], "large_text": False, "chars": {"hero": "0:.", "body": ""},
              "scene": {"nodes": 16, "arena": 512}}
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in (("a", '[product]\nname = "a"\nimage = "A.IMG"\n[ui]\nstyles = ["pixel"]\nlarge_text = false\n'),
                               ("b", '[product]\nvariant_of = "a/image.toml"\nname = "b"\nimage = "B.IMG"\n[ui]\nlarge_text = true\n')):
                os.makedirs(os.path.join(tmp, name))
                with open(os.path.join(tmp, name, "image.toml"), "w") as o:
                    o.write(text)
            took = gen.load_image(os.path.join(tmp, "b", "image.toml"), tmp)["ui"]
        self.assertEqual(took, {"styles": ["pixel"], "large_text": True})
        for want in (ui, took, {}):
            cfg = self.resolve([comp("a")])
            cfg.product = {**cfg.product, "ui": want}
            self.assertEqual(tomllib.loads(gen.emit_ui(cfg)), {"ui": want})

    def test_clean_config_resolves(self):
        cfg = self.resolve([comp("a", uses=["backlight"], pin=[{"pin": "GPIO2_8", "role": "x"}],
                                 irq=[irq(19)], dma=[{"controller": "dmac1", "channel": 0, "request": 2}],
                                 buffer=[{"name": "b", "region": "PMUSRAM", "size": 0x100}])])
        self.assertEqual(cfg.roles_used["backlight"], "a")
        self.assertEqual(cfg.buffers[0].base, 0x03090000)

    # ---- display shape
    def test_display_insets_ap30(self):
        ins = gen.display_insets({"w": 296, "h": 240, "corner_radius": 60, "corner_margin": 2})
        self.assertEqual(len(ins), 62)
        self.assertEqual(ins[0], 62)             # row 0: (62 - x)^2 + 62^2 <= 62^2 only at x = 62
        self.assertEqual(ins[-1], 1)             # row 61 still loses its edge pixel; row 62 is full
        self.assertTrue(all(a >= b for a, b in zip(ins, ins[1:])))
        # every pixel left of the inset is outside the circle, the first one kept is inside
        for y, x in enumerate(ins):
            self.assertLessEqual((62 - x) ** 2 + (62 - y) ** 2, 62 * 62)
            if x:
                self.assertGreater((62 - (x - 1)) ** 2 + (62 - y) ** 2, 62 * 62)
        self.assertEqual(gen.display_insets({"w": 10, "h": 10}), [])

    def test_display_corner_too_large(self):
        b = copy.deepcopy(BOARD)
        b["board"]["display"] = {"w": 100, "h": 80, "corner_radius": 39, "corner_margin": 2}
        self.assertGenError([], "larger than half the panel", board=b)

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

    def test_parked_role(self):
        self.assertGenError([comp("a", parks=["laser"])], "parks unknown board role")
        self.assertGenError([comp("a", parks=["backlight"])], "only a board component parks")

    def test_unknown_role(self):
        self.assertGenError([comp("a", uses=["laser"])], "unknown board role")

    # ---- IRQ
    def test_irq_conflict(self):
        self.assertGenError([comp("a", irq=[irq(19)]), comp("b", irq=[irq(19)])],
                            "IRQ 19 already claimed by a")

    def test_irq_out_of_range(self):
        self.assertGenError([comp("a", irq=[irq(41)])], "out of range")

    def test_irq_priority(self):
        for bad in ({"line": 19}, irq(19, 0x84), irq(19, 0x100), irq(19, "0x80"), irq(19, True)):
            self.assertGenError([comp("a", irq=[bad])], "prio must be a multiple of 8")
        self.assertGenError([comp("a", irq=[irq(19, 0x38, "kernel")])], 'needs band = "unaware"')
        self.assertGenError([comp("a", irq=[irq(19, 0x40, "unaware")])], 'needs band = "kernel"')
        self.assertGenError([comp("a", irq=[{"line": 19, "prio": 0x80}])], 'needs band = "kernel"')
        self.assertGenError([comp("a", irq=[dict(irq(19), level=1)])], "unknown key 'level'")
        cfg = self.resolve([comp("a", irq=[irq(19, 0x38, "unaware"), irq(20, 0x40)])])
        self.assertEqual(cfg.irqs, {19: ("a", 0x38, "unaware"), 20: ("a", 0x40, "kernel")})

    def test_exceptions(self):
        port = comp("port", exception=[exc("pendsv"), exc("systick", default=True)])
        self.assertEqual(self.resolve([port]).exceptions["systick"], ("port", 0xF8, "kernel"))
        tick = comp("keys", exception=[exc("systick", 0x20, "unaware")])
        for order in ([port, tick], [tick, port]):
            self.assertEqual(self.resolve(order).exceptions["systick"], ("keys", 0x20, "unaware"))
        self.assertGenError([port, tick, comp("b", exception=[exc("systick")])], "systick already claimed by keys")
        self.assertGenError([port, comp("b", exception=[exc("systick", default=True)])], "systick already claimed by port")
        self.assertGenError([comp("a", exception=[exc("hardfault")])], "unknown exception 'hardfault'")
        self.assertGenError([comp("a", exception=[exc("pendsv", 0xFC)])], "prio must be a multiple of 8")
        text = gen.emit_memory_report(self.resolve([port, tick, comp("a", irq=[irq(19)])]))
        rows = [line.split() for line in text.split("Interrupt priorities", 1)[1].splitlines()[1:]]
        self.assertEqual(rows, [["0x20", "systick", "unaware", "keys"], ["0xa0", "IRQ", "19", "kernel", "a"],
                                ["0xf8", "pendsv", "kernel", "port"]])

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

    def test_resources(self):
        app = comp("app-x")
        app["component"].update(layer="app", licence="MIT", ldscript="../../sdk/app.ld", sources=["x.c"])
        app["app"] = {"file": "x", "name": "X", "id": "org.munix.x", "perms": ["display"]}
        p = copy.deepcopy(PRODUCT)
        p["resource"] = [{"name": "x.mapp", "app": "x"}]
        cfg = self.resolve([app], product=p)
        mk = gen.emit_sources_mk(cfg, ["apps/x"], ".")
        self.assertIn("GEN_RES_APPS := x.mapp:x\n", mk)
        self.assertIn("GEN_RES_MODS := \n", mk)
        for bad, needle in (([{"name": "y.mapp", "app": "y"}], "no app 'y'"),
                            ([{"name": "m", "module": "wav"}], "no module 'wav'"),
                            ([{"name": "a b", "app": "x"}], "resource name"),
                            ([{"name": "x", "app": "x"}, {"name": "x", "app": "x"}], "unique"),
                            ([{"name": "z"}], "exactly one of app, module, piece or generated")):
            p["resource"] = bad
            self.assertGenError([app], needle, product=p)

    def test_piece(self):
        def part(piece=None, name="rare", **kw):
            c = comp(name, **{k: v for k, v in kw.items() if k not in ("layer", "sources", "fast", "uses")})
            c["component"].update({"layer": "service", "sources": ["r.c"], "include": ["include"],
                                   **{k: v for k, v in kw.items() if k in ("layer", "sources", "fast", "uses")}})
            c["piece"] = {"name": "rare", "entries": ["r_open", "r_do"]} if piece is None else piece
            return c
        p = copy.deepcopy(PRODUCT)
        p["resource"] = [{"name": "rare", "piece": "rare"}]
        mk = gen.emit_sources_mk(self.resolve([part()], product=p), ["services/rare"], ".")
        for line in ("GEN_RES_PIECES := rare:rare", "GEN_PIECES := rare", "GEN_PIECE_rare_SRCS := services/rare/r.c",
                     "GEN_PIECE_rare_ENTRIES := r_open,r_do", "GEN_SRCS := ", "GEN_INCS := services/rare/include"):
            self.assertIn(line + "\n", mk)
        help_ = comp("start")
        help_["component"].update(sources=["a.S", "libc.c"], helpers=["libc.c"])
        mk = gen.emit_sources_mk(self.resolve([part(), help_], product=p), ["services/rare", "soc/x"], ".")
        self.assertIn("GEN_PIECE_rare_SRCS := services/rare/r.c soc/x/libc.c\n", mk)
        self.assertIn("GEN_SRCS := soc/x/a.S soc/x/libc.c\n", mk)
        help_["component"]["helpers"] = ["b.c"]
        self.assertGenError([help_], "helpers are some of its sources")
        p["product"]["joined"] = ["rare"]        # (joined with what is always there it would be in the image)
        self.assertNotIn("GEN_JOINED_SRCS", gen.emit_sources_mk(self.resolve([part()], product=p), ["services/rare"], "."))
        self.assertGenError([comp("a")], "no piece 'rare'", product={**PRODUCT, "resource": p["resource"]})
        for bad, needle in ((part({"name": "Rare", "entries": ["a"]}), "name must be"), (part({"name": "r", "entries": []}), "lists its functions"),
                            (part({"name": "r", "entries": ["a", "a"]}), "each once"), (part({"name": "r", "entries": ["a b"]}), "each once"),
                            (part({"name": "r", "entries": ["a"], "size": 1}), "no key 'size'"), (part("r"), "is a table"),
                            (part(layer="kernel"), "a service of our own"), (part(sources=["r.S"]), "made of C files"), (part(fast=["r.c"]), "no fast files"),
                            (part(buffer=[{"name": "b", "region": "PMUSRAM", "size": 8}]), "can't have [[buffer]]"), (part(uses=["led"]), "board's pins")):
            self.assertGenError([bad], needle)
        self.assertGenError([part(), part(name="other")], "two pieces are called 'rare'")

    def test_app_lto(self):
        app = comp("app-x")
        app["component"].update(layer="app", licence="MIT", ldscript="../../sdk/app.ld", sources=["x.c"])
        app["app"] = {"file": "x", "name": "X", "id": "org.munix.x", "perms": ["display"]}
        self.assertNotIn("_LTO", gen.emit_sources_mk(self.resolve([app]), ["apps/x"], "."))
        app["app"]["lto"] = True
        self.assertIn("GEN_APP_x_LTO := 1\n", gen.emit_sources_mk(self.resolve([app]), ["apps/x"], "."))
        for change in ({"lto": 1}, {"confined": True}, {"vm": "wasm"}):
            with self.subTest(change):
                self.assertIn("lto = true is for", " ".join(gen.check_app_manifest({**app, "app": {**app["app"], **change}}, "x")))

    def test_resource_arena(self):
        """an app's arena: the buffer it is placed in, less the product's reserve, for tools/appfit.py"""
        base = comp("base", buffer=[{"name": "arena", "region": "PMUSRAM", "base": 0x03090000, "size": 0x1000}])
        app = comp("app-x")
        app["component"].update(layer="app", licence="MIT", ldscript="../../sdk/app.ld", sources=["x.c"])
        app["app"] = {"file": "x", "name": "X", "id": "org.munix.x", "perms": ["display"]}
        p = copy.deepcopy(PRODUCT)
        p["resource"] = [{"name": "x.mapp", "app": "x", "arena": "arena", "arena_reserve": 128}]
        mk = gen.emit_sources_mk(self.resolve([base, app], product=p), ["apps/x"], ".")
        self.assertIn("GEN_RES_FITS := x.mapp:x:3968\n", mk)
        p["resource"][0]["arena_pool"] = 2
        self.assertGenError([base, app], "pool = true", product=p)
        app["app"]["pool"] = True
        self.assertIn("GEN_RES_FITS := x.mapp:x:3968:2:128\n",
                      gen.emit_sources_mk(self.resolve([base, app], product=p), ["apps/x"], "."))
        p["resource"] = [{"name": "x.mapp", "app": "x"}]
        self.assertIn("GEN_RES_FITS := \n", gen.emit_sources_mk(self.resolve([base, app], product=p), ["apps/x"], "."))
        for bad, needle in (({"arena": "nope"}, "no buffer 'nope'"),
                            ({"arena": "arena", "arena_reserve": 0x1000}, "arena_reserve"),
                            ({"arena": "arena", "arena_reserve": -1}, "arena_reserve"),
                            ({"arena": "arena", "arena_pool": "2"}, "a number of KiB"),
                            ({"arena_reserve": 8}, "no buffer None")):
            p["resource"] = [dict({"name": "x.mapp", "app": "x"}, **bad)]
            self.assertGenError([base, app], needle, product=p)

    def test_resource_generated(self):
        """a file a component's [[generated]] rule writes for the product, put in the resource store by name"""
        res = comp("res")
        res["generated"] = [{"files": ["large.mfnt"], "command": "true {out}"}]
        p = copy.deepcopy(PRODUCT)
        p["resource"] = [{"name": "large.mfnt", "generated": "res:large.mfnt"}]
        mk = gen.emit_sources_mk(self.resolve([res], product=p), ["services/res"], "/r", gen_out="/r/build/p/gen")
        self.assertIn("GEN_RES_GENS := large.mfnt:build/p/gen/res/large.mfnt\n", mk)
        self.assertIn("GEN_GENERATED := build/p/gen/res/large.mfnt\n", mk)
        # an image that doesn't store it doesn't make it; what is compiled is always made
        res["generated"].append({"files": ["t.c"], "command": "true {out}", "compile": ["t.c"]})
        mk = gen.emit_sources_mk(self.resolve([res]), ["services/res"], "/r", gen_out="/r/build/p/gen")
        self.assertIn("GEN_GENERATED := build/p/gen/res/t.c\n", mk)
        self.assertNotIn("large.mfnt", mk)
        for bad, needle in (("nope:large.mfnt", "no component 'nope'"), ("res:other.mfnt", "generates no 'other.mfnt'")):
            p["resource"] = [{"name": "large.mfnt", "generated": bad}]
            self.assertGenError([res], needle, product=p)
        p["resource"] = [{"name": "x", "generated": "res:large.mfnt", "app": "x"}]
        self.assertGenError([res], "exactly one of app, module, piece or generated", product=p)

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

    # ---- a main image that starts higher (its first stage reads where), and a buffer that runs on below it
    HIGHER = {"product": {"name": "p", "board": "x", "first_stage": "f/image.toml"}, "image": {"code_base": 0x03051000}}

    def test_code_base_above_the_socs_needs_a_first_stage(self):
        self.assertEqual(self.resolve([], product=self.HIGHER).image["code_base"], 0x03051000)
        p = copy.deepcopy(self.HIGHER)
        del p["product"]["first_stage"]
        self.assertGenError([], "needs a first_stage", product=p)

    def test_buffer_alignment(self):
        for n in (0, -4, 3, 24):
            self.assertGenError([comp("a", buffer=[{"name": "x", "region": "PMUSRAM", "size": 4, "align": n}])], "power of two")

    def test_buffer_across_two_memories(self):
        def buf(**kw):
            return [comp("a", buffer=[dict({"name": "x", "region": "SYSRAM0", "base": 0x0304B000, "size": 0x6000,
                                            "across": True}, **kw)])]
        self.assertEqual(self.resolve(buf(), product=self.HIGHER).buffers[0].size, 0x6000)
        self.assertGenError(buf(), "overlaps the image code")                       # the code hasn't moved
        self.assertGenError(buf(size=0x6004), "overlaps the image code", product=self.HIGHER)
        self.assertGenError(buf(across=False), "outside region", product=self.HIGHER)
        self.assertGenError(buf(load=True), "stays in one memory", product=self.HIGHER)
        self.assertGenError(buf(region="PMUSRAM", base=0x0309F000, size=0x2000), "outside region", product=self.HIGHER)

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

    def test_test_only_option(self):
        a = comp("a", options={"poke": {"type": "bool", "default": False, "test_only": True}})
        p = copy.deepcopy(PRODUCT)
        self.resolve([a], product=p)                             # off: everybody may
        p["options"] = {"a.poke": True}
        self.assertGenError([a], "only for test images", product=p)
        p["product"]["test"] = True
        self.assertTrue(self.resolve([a], product=p).options["a.poke"])
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        self.assertTrue(gen.load_product(os.path.join(root, "tests/images/m3/image.toml"), root)[3]["product"]["test"])
        with tempfile.TemporaryDirectory() as tmp:               # a firmware can't call itself a test
            f = os.path.join(tmp, "image.toml")
            with open(f, "w") as o:
                o.write('[product]\ntest = true\nboard = "boards/ap30/board.toml"\n')
            with self.assertRaises(gen.GenError):
                gen.load_product(f, root)

    def test_variant_of(self):
        """an image made from another one: what it adds, what it replaces, what is refused"""
        with tempfile.TemporaryDirectory() as tmp:
            def put(name, text):
                os.makedirs(os.path.join(tmp, name), exist_ok=True)
                with open(os.path.join(tmp, name, "image.toml"), "w") as o:
                    o.write(text)
                return os.path.join(tmp, name, "image.toml")
            base = put("a", '[product]\nname = "a"\nimage = "A.IMG"\nversion = "1.2.3"\nboard = "b"\ncomponents = ["x", "y"]\n'
                            '[[resource]]\nname = "r"\npiece = "r"\n[options]\n"x.one" = 1\n"x.two" = 2\n[image]\ncode_base = 5\n')
            head = '[product]\nvariant_of = "a/image.toml"\n'
            got = gen.load_image(put("b", head + 'name = "b"\nimage = "B.IMG"\ncomponents = ["z"]\n[[resource]]\nname = "s"\npiece = "s"\n'
                                                 '[options]\n"x.two" = 3\n"z.new" = true\n'), tmp)
            self.assertEqual(got, {
                "product": {"name": "b", "image": "B.IMG", "version": "1.2.3", "board": "b", "components": ["x", "y", "z"]},
                "resource": [{"name": "r", "piece": "r"}, {"name": "s", "piece": "s"}],
                "options": {"x.one": 1, "x.two": 3, "z.new": True}, "image": {"code_base": 5}})
            self.assertEqual(gen.variant_adds(os.path.join(tmp, "b", "image.toml")), ("a/image.toml", ["z"]))
            self.assertIsNone(gen.variant_adds(base))
            self.assertEqual(gen.load_image(base, tmp), gen.load_toml(base))             # the other one is as it was
            mine = 'name = "b"\nimage = "B.IMG"\n'
            for text, why in ((head, "name"), (head + 'name = "b"\nimage = "A.IMG"\n', "image"),
                              (head + mine + 'components = ["y"]\n', "has these already: y"),
                              (head + mine + '[[resource]]\nname = "r"\npiece = "q"\n', "has these already: r"),
                              ('[product]\nvariant_of = "b/image.toml"\nname = "c"\nimage = "C.IMG"\n', "is a variant itself")):
                with self.assertRaises(gen.GenError) as cm:
                    gen.load_image(put("c", text), tmp)
                self.assertIn(why, " ".join(cm.exception.errors))

    def test_errors_are_collected(self):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve([comp("a", irq=[irq(99)], pin=[{"pin": "GPIO1_0", "role": "x"}])])
        self.assertGreaterEqual(len(cm.exception.errors), 2)


class CoreB(unittest.TestCase):
    """Components with core = "b" build into their own ELF."""

    def resolve(self, comps):
        return gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), comps, copy.deepcopy(PRODUCT))

    def exec_comp(self, **kw):
        c = comp("ex", provides=["coreb-exec"], **kw)
        c["component"].update(layer="coreb-exec", core="b", ldscript="exec.ld", sources=["exec.c"])
        return c

    def errors(self, comps):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve(comps)
        return cm.exception.errors

    def test_core_b_component_resolves_and_is_split(self):
        cfg = self.resolve([self.exec_comp(), comp("a", requires=["coreb-exec"])])
        mk = gen.emit_sources_mk(cfg, ["coreb/exec", "tests/a"], ".")
        self.assertIn("GEN_COREB_SRCS := coreb/exec/exec.c\n", mk)
        self.assertIn("GEN_COREB_LD := coreb/exec/exec.ld\n", mk)
        self.assertNotIn("coreb/exec/exec.c", mk.split("GEN_SRCS := ")[1].split("\n")[0])

    def test_core_b_needs_coreb_layer_and_ldscript(self):
        c = self.exec_comp()
        c["component"]["layer"] = "test"
        self.assertTrue(any("go together" in e for e in self.errors([c])))
        c = self.exec_comp()
        del c["component"]["ldscript"]
        self.assertTrue(any("needs an ldscript" in e for e in self.errors([c])))
        c = comp("x")
        c["component"]["layer"] = "coreb-exec"
        self.assertTrue(any("go together" in e for e in self.errors([c])))

    def mod_comp(self, name="wav", formats=("WAVE",), **kw):
        c = comp("mod-" + name, provides=["mod-" + name], **kw)
        c["component"].update(layer="codec-module", core="b", ldscript="../module.ld", sources=["m.c"],
                              licence="GPL-2.0-only")
        c["module"] = {"name": name, "formats": list(formats)}
        return c

    def test_codec_module_gets_its_own_build(self):
        cfg = self.resolve([self.exec_comp(), self.mod_comp(), comp("a", requires=["coreb-exec", "mod-wav"])])
        mk = gen.emit_sources_mk(cfg, ["coreb/exec", "coreb/modules/wav", "tests/a"], ".")
        self.assertIn("GEN_MODULES := wav\n", mk)
        self.assertIn("GEN_MOD_wav_SRCS := coreb/modules/wav/m.c\n", mk)
        self.assertIn("GEN_MOD_wav_LD := coreb/modules/module.ld\n", mk)
        self.assertIn("GEN_MOD_wav_FORMATS := WAVE\n", mk)
        self.assertNotIn("m.c", mk.split("GEN_COREB_SRCS := ")[1].split("\n")[0])
        self.assertNotIn("m.c", mk.split("GEN_SRCS := ")[1].split("\n")[0])

    def part_comp(self, name="tables"):
        c = comp(name, provides=[name])
        c["component"].update(layer="codec-module", core="b", sources=["t.c"], include=["."],
                              origin="own", licence="GPL-2.0-only")
        return c

    def test_module_part_goes_into_the_module_that_requires_it(self):
        cfg = self.resolve([self.exec_comp(), self.mod_comp(requires=["tables"]), self.part_comp(),
                            comp("a", requires=["coreb-exec", "mod-wav"])])
        mk = gen.emit_sources_mk(cfg, ["coreb/exec", "coreb/modules/wav", "third_party/tables", "tests/a"], ".")
        self.assertIn("GEN_MODULES := wav\n", mk)
        self.assertIn("GEN_MOD_wav_SRCS := coreb/modules/wav/m.c third_party/tables/t.c\n", mk)
        self.assertIn("third_party/tables", mk.split("GEN_MOD_wav_INCS := ")[1].split("\n")[0])
        self.assertNotIn("t.c", mk.split("GEN_COREB_SRCS := ")[1].split("\n")[0])
        self.assertNotIn("t.c", mk.split("GEN_SRCS := ")[1].split("\n")[0])

    def test_module_part_must_be_required(self):
        self.assertTrue(any("no codec module requires" in e
                            for e in self.errors([self.exec_comp(), self.mod_comp(), self.part_comp()])))
        p = self.part_comp()
        p["component"]["requires"] = ["coreb-exec"]
        self.assertTrue(any("cannot require" in e
                            for e in self.errors([self.exec_comp(), self.mod_comp(requires=["tables"]), p])))

    def test_codec_module_manifest_checked(self):
        self.assertTrue(any("[module] name" in e for e in self.errors([self.mod_comp(name="Bad-Name")])))
        self.assertTrue(any("[module] formats" in e for e in self.errors([self.mod_comp(formats=("WAV",))])))
        self.assertTrue(any("[module] formats" in e for e in self.errors([self.mod_comp(formats=())])))

    def dsp_comp(self, name="peq", sid="PEQB"):
        c = comp("dsp-" + name, provides=["dsp-" + name])
        c["component"].update(layer="dsp-module", core="b", ldscript="../dsp.ld", sources=["s.c"],
                              licence="GPL-2.0-only")
        c["module"] = {"name": name, "id": sid}
        return c

    def test_dsp_stage_gets_its_own_build(self):
        cfg = self.resolve([self.exec_comp(), self.dsp_comp(), comp("a", requires=["coreb-exec", "dsp-peq"])])
        mk = gen.emit_sources_mk(cfg, ["coreb/exec", "coreb/dsp/peq", "tests/a"], ".")
        self.assertIn("GEN_MODULES := peq\n", mk)
        self.assertIn("GEN_MOD_peq_SRCS := coreb/dsp/peq/s.c\n", mk)
        self.assertIn("GEN_MOD_peq_LD := coreb/dsp/dsp.ld\n", mk)
        self.assertIn("GEN_MOD_peq_FORMATS := PEQB\n", mk)
        self.assertIn("GEN_MOD_peq_TYPE := dsp\n", mk)
        self.assertNotIn("s.c", mk.split("GEN_SRCS := ")[1].split("\n")[0])

    def test_dsp_stage_manifest_checked(self):
        self.assertTrue(any("[module] id" in e for e in self.errors([self.dsp_comp(sid="PEQ ")])))
        self.assertTrue(any("[module] name" in e for e in self.errors([self.dsp_comp(name="Peq")])))
        c = self.dsp_comp()
        c["component"]["core"] = "a"
        self.assertTrue(any("go together" in e for e in self.errors([c])))

    def app_comp(self, **app):
        c = comp("app-x")
        c["component"].update(layer="app", licence="MIT", ldscript="../../sdk/app.ld", sources=["x.c"])
        c["app"] = {"file": "x", "name": "X", "id": "org.munix.x", "perms": ["display"], **app}
        return c

    def test_app_gets_its_own_build(self):
        cfg = self.resolve([self.app_comp(fullscreen=True), comp("a")])
        mk = gen.emit_sources_mk(cfg, ["apps/x", "tests/a"], ".")
        self.assertIn("GEN_APPS := x\n", mk)
        self.assertIn("GEN_APP_x_SRCS := apps/x/x.c\n", mk)
        self.assertIn("GEN_APP_x_LD := sdk/app.ld\n", mk)
        self.assertIn("GEN_APP_x_FLAGS := --name 'X' --id org.munix.x --version 1.0.0 --stack 2048 --perms display "
                      "--fullscreen\n", mk)
        self.assertNotIn("x.c", mk.split("GEN_SRCS := ")[1].split("\n")[0])

    def test_wasm_app_gets_its_own_build(self):
        c = self.app_comp(vm="wasm")
        del c["component"]["ldscript"]
        cfg = self.resolve([c, comp("a")])
        mk = gen.emit_sources_mk(cfg, ["apps/x", "tests/a"], ".")
        self.assertIn("GEN_WASM_APPS := x\n", mk)
        self.assertIn("GEN_WAPP_x_SRCS := apps/x/x.c\n", mk)
        self.assertIn("GEN_WAPP_x_FLAGS := --name 'X' --id org.munix.x --version 1.0.0 --wasm --perms display\n", mk)
        self.assertIn("GEN_APPS := \n", mk)
        self.assertTrue(any("[app] vm" in e for e in self.errors([self.app_comp(vm="lua")])))

    def test_version_rule(self):
        """D-052; an app's version is read again by sdk/tools/mkapp.py, which has to say the same"""
        sys.path.insert(0, os.path.join(ROOT, "sdk", "tools"))
        import mkapp
        for v, out in (("1.2", "1.2.0"), ("1.2-beta", "1.2.0-beta"), ("1.2.3", "1.2.3"), ("1.0.20270102", "1.0.20270102"), ("0.0", "0.0.0"),
                       ("2027.01.02", "2027.01.02"), ("2027.12.31-beta.1", "2027.12.31-beta.1"), ("1.2+7", "1.2.0+7"), ("1.2.3-a+b", "1.2.3-a+b"),
                       ("1." + "9" * 27, "1." + "9" * 27 + ".0")):
            self.assertEqual((gen.version_text(v, "x"), mkapp.version_text(v)), (out, out))
        for v in ("1", "", "1.", "1.2.", "1.2.3.4", "v1.2", "1.2 ", "1.2-", "1.2_b", "1.\u0662", "1.2\n", "1." + "9" * 28):
            with self.assertRaises(gen.GenError, msg=v):
                gen.version_text(v, "x")
            with self.assertRaises(mkapp.AppError, msg=v):
                mkapp.version_text(v)
        with self.assertRaises(gen.GenError):
            gen.version_text(1.10, "x")
        self.assertEqual(gen.version_numbers("2027.01.02-b"), gen.version_numbers("2027.1.2"))
        self.assertLess(gen.version_numbers("1.9.0"), gen.version_numbers("1.10.0"))

    def test_app_manifest_checked(self):
        def errs(c):
            return self.errors([c])
        self.assertTrue(any("[app] file" in e for e in errs(self.app_comp(file="Too-Long-Name"))))
        self.assertTrue(any("[app] name" in e for e in errs(self.app_comp(name="x" * 17))))
        self.assertTrue(any("[app] id" in e for e in errs(self.app_comp(id="hello"))))
        self.assertTrue(any("version" in e for e in errs(self.app_comp(version="1"))))
        self.assertTrue(any("in quotes" in e for e in errs(self.app_comp(version=1.0))))
        self.resolve([self.app_comp(version="1.0")])
        self.assertTrue(any("permission" in e for e in errs(self.app_comp(perms=["network"]))))
        self.assertTrue(any("[app] stack" in e for e in errs(self.app_comp(stack=1000))))
        c = self.app_comp()
        c["irq"] = [{"line": 9}]
        self.assertTrue(any("cannot claim [irq]" in e for e in errs(c)))
        c = self.app_comp()
        c["component"]["uses"] = ["led"]
        self.assertTrue(any("board roles" in e for e in errs(c)))

    def test_core_b_claims_rejected(self):
        errs = self.errors([self.exec_comp(irq=[irq(9)])])
        self.assertTrue(any("not supported for core B" in e for e in errs), errs)

    def test_core_b_options_allowed(self):
        try:
            self.resolve([self.exec_comp(options={"rows": {"type": "bool", "default": False}})])
            errs = []
        except gen.GenError as e:
            errs = e.errors
        self.assertFalse(any("not supported for core B" in e for e in errs), errs)

    def test_text_option(self):
        spec = {"type": "str", "default": ".munix", "pattern": r"\.[a-z0-9_-]{1,12}", "form": "a dot and small letters"}
        own = comp("st", options={"folder": spec})
        for good in (".munix", ".a", ".my_player-01"):
            cfg = gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), [own], PRODUCT | {"options": {"st.folder": good}})
            self.assertIn(f'#define CFG_ST_FOLDER "{good}"\n', gen.emit_config_h(cfg))
        for wrong in ("munix", ".", ".Munix", ".a/b", ".12345678901234", ".a b", "", 5, True, '."', ".\\"):
            with self.assertRaises(gen.GenError) as e:
                gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), [own], PRODUCT | {"options": {"st.folder": wrong}})
            self.assertTrue(any("st.folder" in x for x in e.exception.errors), wrong)

    def test_bad_core_value(self):
        c = comp("x")
        c["component"]["core"] = "c"
        self.assertTrue(any("core must be" in e for e in self.errors([c])))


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

    def test_m3_product(self):
        soc, board, comps, product, dirs = gen.load_product(
            os.path.join(ROOT, "tests/images/m3/image.toml"), ROOT)
        cfg = gen.resolve(soc, board, comps, product)
        mk = gen.emit_sources_mk(cfg, dirs, ROOT)
        self.assertIn("GEN_COREB_SRCS := coreb/exec/exec.c coreb/exec/hifi.c coreb/exec/timeloop.S soc/rknanod/src/libc.c\n", mk)
        self.assertIn("soc/rknanod/coreb/exec_blob.S", mk)



class JoinedParts(unittest.TestCase):
    """[product] joined: the list of files depends on the parts named there, not on what else was chosen."""

    def joined(self, change=lambda comps, product: None):
        soc, board, comps, product, dirs = gen.load_product(os.path.join(ROOT, "products/ap30-player/image.toml"), ROOT)
        both = [(c, d) for c, d in zip(comps, dirs)]
        change(both, product)
        class Cfg:
            components = [c for c, d in both]
        Cfg.product = product
        return gen.joined_sources(Cfg, [d for c, d in both], ROOT)

    def test_list(self):
        srcs = self.joined()
        self.assertIn("products/ap30-player/main.c", srcs)
        self.assertIn("services/player/player.c", srcs)
        self.assertEqual(srcs, sorted(set(srcs)))
        for s in srcs:
            self.assertRegex(s, r"^(services|products)/.*\.c$")

    def test_a_part_left_out_changes_nothing(self):
        gone = ("ap30-player-bluetooth", "ap30-player-fonts", "ap30-player-usb", "ap30-player-search")
        def leave(both, product):
            both[:] = [(c, d) for c, d in both if c["component"]["name"] not in gone]
        self.assertEqual(self.joined(leave), self.joined())

    def test_off_and_wrong(self):
        self.assertEqual(self.joined(lambda b, p: p["product"].pop("joined")), [])
        for bad in ("ap30-player", ["nothing"], [5]):
            with self.assertRaises(gen.GenError, msg=repr(bad)):
                self.joined(lambda b, p: p["product"].update(joined=bad))


class ProductTitle(unittest.TestCase):
    def test_title(self):
        class Cfg:
            product = {"product": {"name": "x"}}
        self.assertEqual(gen.product_title(Cfg), "")
        self.assertEqual(gen.product_title(Cfg, "variation"), "")
        Cfg.product["product"]["variation"] = "Japanese"
        self.assertEqual((gen.product_title(Cfg), gen.product_title(Cfg, "variation")), ("", "Japanese"))
        for ok in ("My player", "a", "123456789012345", "R-2 (beta)"):
            Cfg.product["product"]["title"] = ok
            self.assertEqual(gen.product_title(Cfg), ok)
        for bad in ("1234567890123456", " a", "a ", 'a"b', "a\\b", "a\nb", "\u00e9", "a\n", 5):
            Cfg.product["product"]["title"] = bad
            with self.assertRaises(SystemExit, msg=repr(bad)):
                gen.product_title(Cfg)


class RelinkOnFewerSources(unittest.TestCase):
    """A part left out may change nothing but the list of sources: every program must be linked again then (M-079)."""

    def test_every_link_rule_needs_the_list(self):
        with open(os.path.join(ROOT, "Makefile"), encoding="utf-8") as f:
            rules = [line for line in f if line.rstrip().endswith("tools/linkcheck.py") and ":" in line]
        self.assertEqual(len(rules), 5, rules)      # the firmware, core B, its modules, pieces, apps
        for r in rules:
            self.assertIn("$(GEN)/sources.mk", r)

    def test_generated_files_need_the_list(self):
        with open(os.path.join(ROOT, "Makefile"), encoding="utf-8") as f:
            self.assertIn("\n$(GEN_GENERATED): $(GEN)/sources.mk\n", f.read())     # their command may be all that changed

if __name__ == "__main__":
    unittest.main()
