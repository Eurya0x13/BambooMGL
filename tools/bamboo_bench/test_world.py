#!/usr/bin/env python3
# BambooMGL - tools/bamboo_bench/test_world.py
# Copyright (c) 2026 eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

import gzip
from importlib.util import find_spec
from io import BytesIO
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zipfile
import zlib

if find_spec("nbtlib") and find_spec("numpy"):
    import make_world as world
else:
    world = None


@unittest.skipIf(world is None, "Install nbtlib and numpy to test the map")
class WorldTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.path = Path(folder.name) / "world.zip"
        world.build(cls.path)
        cls.archive = zipfile.ZipFile(cls.path)
        cls.addClassCleanup(cls.archive.close)

    def function(self, name):
        return self.archive.read(f"BambooRange40/datapacks/bamboo/data/bamboo/functions/{name}.mcfunction").decode()

    def block(self, x, y, z):
        region = self.archive.read(f"BambooRange40/region/r.{x//512}.{z//512}.mca")
        slot = x//16 % 32 + 32 * (z//16 % 32)
        location = struct.unpack_from(">I", region, slot * 4)[0]
        offset = (location >> 8) * 4096
        length, compression = struct.unpack_from(">IB", region, offset)
        self.assertEqual(compression, 2)
        self.assertLessEqual(length + 4, (location & 255) * 4096)
        data = zlib.decompress(region[offset+5:offset+4+length])
        chunk = world.n.File.parse(BytesIO(data))
        self.assertEqual((chunk["xPos"], chunk["zPos"]), (x//16, z//16))
        states = next((s["block_states"] for s in chunk["sections"] if s["Y"] == y//16), None)
        if states is None:
            return "air"
        palette = states["palette"]
        bits = max(4, (len(palette)-1).bit_length())
        word, slot = divmod((y%16)*256 + (z%16)*16 + x%16, 64//bits)
        index = (int(states["data"][word]) >> (slot*bits)) & ((1 << bits)-1) if len(palette) > 1 else 0
        return palette[index]["Name"].split(":")[1]

    def test_bundle(self):
        level = world.n.File.parse(BytesIO(gzip.decompress(self.archive.read("BambooRange40/level.dat"))))
        self.assertEqual(level["Data"]["DataVersion"], 3465)
        self.assertIn("file/bamboo", level["Data"]["DataPacks"]["Enabled"])
        for name in self.archive.namelist():
            if name.endswith((".json", ".mcmeta")):
                json.loads(self.archive.read(name))
        self.assertIsNone(self.archive.testzip())

    def test_all_gates_and_camera_positions(self):
        self.assertEqual(len(world.SCENES), 40)
        for scene, (_, y, pitch) in enumerate(world.SCENES, 1):
            page, slot = divmod(scene-1, 8)
            gate = self.block(-512*page+14-4*slot, 64, 11)
            self.assertIn(f"matches {page} if block ~ ~-1 ~ {gate} run scoreboard players set @s bm {scene}\n",
                          self.function("gates"))
            self.assertIn(f"bm matches {scene} run function bamboo:go/{scene}\n", self.function("dispatch"))
            self.assertIn(f"tp @s {world.origin(scene)+.5} {y} 0.5 0 {pitch}\n", self.function(f"go/{scene}"))
            self.assertEqual(self.block(world.origin(scene), y-1, 0), "sea_lantern")

    def test_pressure_steps(self):
        for scene, count in [(17, 48), (5, 192), (18, 384), (19, 144), (20, 192), (21, 192), (22, 96)]:
            lines = self.function(f"setup/{scene}").splitlines()
            self.assertEqual(len(set(lines)), count)
            self.assertEqual(len(lines), count)
        for scene, count in [(23, 8), (6, 32), (24, 128)]:
            self.assertIn(f" {count} normal @s", self.function(f"run/{scene}"))
        for scene, layers in [(12, 8), (13, 48)]:
            self.assertEqual(sum(self.block(scene*512, 73, z).endswith("_stained_glass")
                                 for z in range(13, 109, 2)), layers)
        for scene, area in [(7, 3072), (25, 256), (26, 4096), (27, 4096)]:
            fills = [line.split("fill ")[1] for line in self.function(f"run/{scene}").splitlines()
                     if "run fill " in line]
            self.assertEqual(len(fills), 2)
            for fill in fills:
                x, y, z, u, v, w = map(int, fill.split()[:6])
                self.assertEqual((u-x+1)*(v-y+1)*(w-z+1), area)

    def test_mixed_scenes(self):
        for scene, count in [(35, 96), (36, 192)]:
            commands = self.function(f"setup/{scene}")
            for kind in ("chest[", "oak_sign[", "cyan_banner[", "summon item_frame", "summon armor_stand"):
                self.assertEqual(commands.count(kind), count)
            self.assertEqual(commands.count("summon sheep"), 48)
        for scene in (37, 38, 39):
            setup = self.function(f"setup/{scene}")
            self.assertEqual(setup.count(" beacon"), 2)
            self.assertEqual(setup.count(" campfire"), 13)
            self.assertIn("weather clear" if scene == 37 else "weather rain", self.function(f"go/{scene}"))
            self.assertEqual(self.block(scene*512, 67, 79), "water")
            self.assertEqual(self.block(scene*512+4, 74, 16), "light_blue_stained_glass")

    def test_shared_flight(self):
        archive = self.path.with_name("flight.zip")
        world.build(archive, True)
        catalog = world.catalog(archive, True)
        full = world.catalog(self.path)
        self.assertEqual(set(catalog), {"33", "34", "40"})
        for scene in catalog:
            self.assertEqual(catalog[scene]["player_position"], full["33"]["player_position"])
            self.assertEqual(catalog[scene]["camera"], full["33"]["camera"])
            self.assertEqual(catalog[scene]["game_version"], "26.4")
        with zipfile.ZipFile(archive) as flight:
            level = world.n.File.parse(BytesIO(gzip.decompress(flight.read("BambooFlight26/level.dat"))))
            self.assertEqual(level["Data"]["DataVersion"], 5136)
            route = flight.read("BambooFlight26/datapacks/bamboo/data/bamboo/function/run/34.mcfunction")
            self.assertEqual(route.decode(), self.function("run/34"))
            self.assertIn(b"601..1400 run tp @s ~ 142 ~1.5 0 25", route)
            self.assertIn(b"1401 run function bamboo:go/33", route)
            for z in (0, 600, 1200, 1456):
                for cx in (32, 33):
                    name = f"region/r.{cx}.{z//512}.mca"
                    a = flight.read("BambooFlight26/dimensions/minecraft/overworld/" + name)
                    b = self.archive.read("BambooRange40/" + name)
                    slot = (31 if cx == 32 else 0) + 32 * (z//16 % 32)

                    def record(data):
                        location = struct.unpack_from(">I", data, 4 * slot)[0]
                        offset = (location >> 8) * 4096
                        self.assertGreaterEqual(offset, 8192)
                        return data[offset:offset+(location & 255)*4096]

                    self.assertEqual(record(a), record(b))
