#!/usr/bin/env python3
# BambooMGL - tools/bamboo_bench/make_world.py
# Copyright (c) 2026 eurya0x13
# Licensed under the GNU Lesser General Public License v3.0:
#   https://www.gnu.org/licenses/gpl-3.0.txt
#   https://www.gnu.org/licenses/lgpl-3.0.txt
# SPDX-License-Identifier: LGPL-3.0-only
# End of Source File Header

"""Generate Bamboo Range, isolated Java Edition rendering test worlds."""

import argparse
from collections import defaultdict
import gzip
import hashlib
from io import BytesIO
import json
from pathlib import Path
import random
import struct
import tempfile
import zipfile
import zlib

import nbtlib as n
import numpy as np


NAME = "Bamboo Range 40"
VERSION = 3465
DARK = "polished_deepslate"
LIGHT = "sea_lantern"
TRIM = "dark_prismarine"
WOOD = "bamboo_planks"
COLORS = ["white", "orange", "cyan", "lime", "red", "purple", "yellow", "blue"]
SCENES = [
    ("Horizon", 65, 0), ("Lantern City", 91, 19), ("Glass Gallery", 71, 2),
    ("Forest", 69, 5), ("Armory", 70, 14), ("Fireflies", 65, 0),
    ("Light Grid", 77, 18), ("Transit", 73, 4),
    ("Solid", 73, 2), ("Lattice", 73, 2), ("Canopy", 73, 2),
    ("Glass x8", 73, 2), ("Glass x48", 73, 2), ("Aquarium", 73, 2),
    ("Stairs", 86, 22), ("Canyon", 94, 16),
    ("Guard x48", 70, 14), ("Guard x384", 70, 14), ("Herd", 70, 14),
    ("Vault", 76, 23), ("Gallery", 70, 11), ("Type", 70, 11),
    ("Sparks x8", 65, 0), ("Sparks x128", 65, 0),
    ("Local", 77, 22), ("Wide", 77, 22), ("Beacon", 77, 22),
    ("Rain", 91, 19), ("Day", 91, 19), ("Night", 91, 19),
    ("Express", 73, 4), ("Festival", 91, 19),
    ("Valley", 142, 25), ("Flight", 142, 25), ("Market", 78, 5), ("Rush", 78, 5),
    ("Clear", 72, 7), ("Shower", 72, 7), ("Snow", 72, 7), ("Dusk", 142, 25),
]


def nbt(value):
    if isinstance(value, dict):
        return n.Compound({key: nbt(v) for key, v in value.items()})
    if isinstance(value, list):
        return n.List([nbt(v) for v in value])
    if isinstance(value, n.Base):
        return value
    if isinstance(value, (int, str)):
        return n.Int(value) if isinstance(value, int) else n.String(value)
    return value


def encode(value):
    out = BytesIO()
    n.File(nbt(value)).write(out)
    return out.getvalue()


def write_level(root, route_only):
    dimensions = {}
    for kind in ("the_end", "nether"):
        key = "minecraft:the_" + kind.removeprefix("the_")
        source = dict(type="minecraft:the_end") if kind == "the_end" else dict(
            type="minecraft:multi_noise", preset="minecraft:nether")
        dimensions[key] = dict(type=key, generator=dict(type="minecraft:noise", biome_source=source,
                                                        settings="minecraft:" + kind.removeprefix("the_")))
    settings = dict(biome="minecraft:plains", features=n.Byte(0), lakes=n.Byte(0),
                    layers=[dict(block="minecraft:air", height=1)], structure_overrides=[])
    dimensions["minecraft:overworld"] = dict(type="minecraft:overworld",
                                            generator=dict(type="minecraft:flat", settings=settings))
    rules = {key: "false" for key in ("doDaylightCycle", "doWeatherCycle", "doMobSpawning",
                                      "doPatrolSpawning", "doTraderSpawning", "doFireTick",
                                      "doEntityDrops", "doMobLoot", "commandBlockOutput",
                                      "announceAdvancements", "sendCommandFeedback")}
    rules.update(randomTickSpeed="0", spawnRadius="0")
    data = dict(DataVersion=VERSION, version=19133, LevelName="Bamboo Flight 26.4" if route_only else NAME,
                Version=dict(Id=VERSION, Name="1.20.1", Series="main", Snapshot=n.Byte(0)),
                GameType=1, DragonFight={}, Difficulty=n.Byte(0), allowCommands=n.Byte(1), initialized=n.Byte(1),
                SpawnX=origin(33) if route_only else 0, SpawnY=142 if route_only else 65, SpawnZ=0, SpawnAngle=n.Float(0),
                Time=n.Long(6000), DayTime=n.Long(6000), GameRules=rules,
                DataPacks=dict(Enabled=["vanilla", "file/bamboo"], Disabled=[]),
                WorldGenSettings=dict(seed=n.Long(1313), generate_features=n.Byte(0),
                                      bonus_chest=n.Byte(0), dimensions=dimensions))
    if route_only:
        write_flight_data(root, data)
    (root / "level.dat").write_bytes(gzip.compress(encode(dict(Data=data)), mtime=0))


def write_flight_data(root, data):
    # Keep the shared region records at their original version for the chunk data fixer.
    version = 5136
    data.update(DataVersion=version, Version=dict(Id=version, Name="26.4", Series="main", Snapshot=n.Byte(0)),
                difficulty_settings=dict(difficulty="peaceful", hardcore=n.Byte(0), locked=n.Byte(0)),
                spawn=dict(pos=n.IntArray([origin(33), 142, 0]), pitch=n.Float(25),
                           dimension="minecraft:overworld", yaw=n.Float(0)))
    for key in ("Difficulty", "SpawnX", "SpawnY", "SpawnZ", "SpawnAngle", "DayTime", "GameRules"):
        del data[key]
    generator = data.pop("WorldGenSettings")
    generator["generate_structures"] = generator.pop("generate_features")
    rules = {"minecraft:" + key: n.Byte(0) for key in (
        "advance_time", "advance_weather", "spawn_mobs", "spawn_patrols", "spawn_wandering_traders",
        "send_command_feedback", "show_advancement_messages")}
    rules.update({"minecraft:random_tick_speed": 0, "minecraft:respawn_radius": 0})
    folder = root / "data/minecraft"
    folder.mkdir(parents=True)
    for key, value in (
        ("world_gen_settings", generator), ("game_rules", rules),
        ("world_clocks", {"minecraft:overworld": dict(total_ticks=n.Long(6000), paused=n.Byte(1))}),
        ("weather", dict(raining=n.Byte(0), thundering=n.Byte(0), clear_weather_time=0, rain_time=0, thunder_time=0)),
    ):
        payload = encode(dict(DataVersion=version, data=value))
        (folder / (key + ".dat")).write_bytes(gzip.compress(payload, mtime=0))


def section(y, blocks, names):
    types, indices = np.unique(blocks.ravel(), return_inverse=True)
    palette = []
    for index in types:
        name = names[index]
        state = dict(Name="minecraft:" + name)
        if name.endswith("_leaves"):
            state["Properties"] = dict(persistent="true", distance="1", waterlogged="false")
        palette.append(state)
    states = dict(palette=palette)
    if len(types) > 1:
        # Anvil never splits a block index across two 64-bit words.
        bits = max(4, (len(types) - 1).bit_length())
        width = 64 // bits
        packed = np.zeros((4096 + width - 1) // width, dtype=np.uint64)
        for slot in range(width):
            values = indices[slot::width].astype(np.uint64)
            packed[:len(values)] |= values << (slot * bits)
        states["data"] = n.LongArray(packed.view(np.int64))
    return dict(Y=n.Byte(y), block_states=states, biomes=dict(palette=["minecraft:plains"]))


class Terrain:
    def __init__(self):
        self.chunks = defaultdict(dict)
        self.ids = {"air": 0}

    def box(self, x, y, z, w, h, d, block):
        index = self.ids.setdefault(block, len(self.ids))
        for cx in range(x // 16, (x + w - 1) // 16 + 1):
            for cz in range(z // 16, (z + d - 1) // 16 + 1):
                chunk = self.chunks[cx, cz]
                for cy in range(y // 16, (y + h - 1) // 16 + 1):
                    if cy not in chunk:
                        chunk[cy] = np.zeros((16, 16, 16), dtype=np.uint16)
                    u, v, t = x - 16 * cx, y - 16 * cy, z - 16 * cz
                    chunk[cy][max(0, v):v+h, max(0, t):t+d, max(0, u):u+w] = index

    def write(self, root):
        regions = defaultdict(list)
        for x, z in self.chunks:
            regions[x // 32, z // 32].append((x, z))
        names = list(self.ids)
        (root / "region").mkdir()
        for (rx, rz), coords in regions.items():
            data = bytearray(8192)
            for x, z in sorted(coords):
                sections = [section(y, b, names) for y, b in sorted(self.chunks[x, z].items())]
                if abs(x - 39*32) <= 6:
                    for part in sections:
                        part["biomes"]["palette"] = ["minecraft:snowy_plains"]
                chunk = dict(DataVersion=VERSION, xPos=x, zPos=z, yPos=-4, LastUpdate=n.Long(0),
                             InhabitedTime=n.Long(0), Status="minecraft:full", sections=sections,
                             isLightOn=n.Byte(0), structures=dict(starts={}, References={}),
                             block_entities=[], block_ticks=[], fluid_ticks=[])
                body = zlib.compress(encode(chunk))
                record = struct.pack(">IB", len(body) + 1, 2) + body
                size = (len(record) + 4095) // 4096
                slot = (x % 32) + (z % 32) * 32
                struct.pack_into(">I", data, slot * 4, (len(data) // 4096) * 256 + size)
                data.extend(record.ljust(size * 4096, b"\0"))
            (root / f"region/r.{rx}.{rz}.mca").write_bytes(data)


def origin(scene):
    return 512 * (33 if scene in (34, 40) else scene)


def valley(world):
    """Seeded river corridor with a 256-block margin beyond the flight endpoint."""
    x = origin(33)
    rng = random.Random(1313)
    u = np.arange(-256, 256)[None, :]
    z = np.arange(-64, 1472)[:, None]
    river = 32*np.sin(z/69) + 14*np.sin(z/35)
    bank = np.abs(u-river)
    ridge = 42 + 17*np.cos(z/27 + u/38) + 10*np.sin(u/15) + 8*np.sin(z/11-u/19)
    height = (61 + np.minimum(1, bank/115)*ridge + 2*np.sin(u/6 + z/9)
              + 1.5*np.cos(z/4-u/7)).astype(int)
    box = world.box
    for dz in range(-64, 1472):
        for dx in range(-256, 256):
            h = int(height[dz+64, dx+256])
            box(x+dx, 54, dz, 1, h-54, 1, "stone")
            top = "sand" if h <= 66 else "grass_block" if h < 103 else "stone" if h < 119 else "snow_block"
            box(x+dx, h, dz, 1, 1, 1, top)
            if h < 65:
                box(x+dx, h+1, dz, 1, 65-h, 1, "water")
    for dz in range(-60, 1464, 5):
        for dx in range(-252, 248, 5):
            a, b = dx+rng.randrange(4), dz+rng.randrange(4)
            h = int(height[b+64, a+256])
            if not 68 <= h <= 99 or rng.random() < .35:
                continue
            trunk = rng.randrange(5, 12)
            for dy, r in enumerate((2, 1, 2, 1, 1, 0)):
                box(x+a-r, h+trunk-4+dy, b-r, 2*r+1, 1, 2*r+1, "spruce_leaves")
            box(x+a, h+1, b, 1, trunk, 1, "spruce_log")
    box(x-2, 141, -3, 5, 1, 4, TRIM)
    box(x, 141, 0, 1, 1, 1, LIGHT)


def mixed_props(scene):
    # Keep the front rows inside the short render distance of item frames.
    x = origin(scene)
    for row in range(12):
        y, z = 65 + 2*row, 13 + 3*row
        for col in range(16):
            if scene == 35 and (col + row) % 2:
                continue
            a = x - 32 + 4*col
            yield f"setblock {a} {y} {z} chest[facing=north]"
            sign = """{front_text:{messages:['"Bamboo"','"Range"','"1313"','"GL"']}}"""
            yield f"setblock {a+1} {y} {z} oak_sign[rotation=8]{sign}"
            yield f"setblock {a+2} {y} {z} cyan_banner[rotation=8]"
            yield (f"summon item_frame {a} {y+1} {z+1} "
                   '{Tags:["bm_prop"],Facing:2b,Fixed:1b,Item:{id:"minecraft:compass",Count:1b}}')
            yield (f"summon armor_stand {a+3.5} {y} {z+.5} "
                   '{Tags:["bm_prop"],NoGravity:1b,Rotation:[180f,0f],ShowArms:1b,'
                   'ArmorItems:[{},{},{id:"minecraft:iron_chestplate",Count:1b},{id:"minecraft:golden_helmet",Count:1b}]}')
            if col % 4 == row % 2:
                yield (f"summon sheep {a+1.5} {y} {z+1.5} "
                       '{Tags:["bm_prop"],Silent:1b,NoAI:1b,NoGravity:1b,Rotation:[180f,0f]}')


def composite(world):
    box = world.box
    for scene in (35, 36):
        for row in range(12):
            box(origin(scene)-33, 64, 12+3*row, 67, 1+2*row, 3, (TRIM, DARK)[row%2])
    for scene in (37, 38, 39):
        x = origin(scene)
        for layer in range(12):
            z = 16+layer*5
            box(x-42, 64, z, 85, 25, 1, ("light_blue", "pink")[layer%2]+"_stained_glass")
            for a in range(-40, 41, 5):
                box(x+a, 64, z+1, 3, 14+(a*layer)%9, 2, "oak_leaves")
            box(x-3, 66, z, 7, 13, 3, "air")
        box(x-39, 64, 77, 79, 17, 6, "glass")
        box(x-38, 65, 78, 77, 15, 4, "water")
        for d in (-8, 8):
            box(x+d-1, 64, 11, 3, 1, 3, "iron_block")


def terrain(route_only=False):
    # Seed the block palette in the same order for both editions.
    world = Terrain()
    valley(world)
    if route_only:
        return world
    box = world.box
    rng = random.Random(1313)

    def tower(x, z, floors, color):
        for i in range(floors):
            y = 64 + i * 6
            box(x-4, y, z-4, 9, 5, 9, color)
            for side in (-4, 4):
                for j in range(-4, 5, 2):
                    box(x+j, y, z+side, 1, 5, 1, "stripped_dark_oak_log")
                    box(x+side, y, z+j, 1, 5, 1, "stripped_dark_oak_log")
                for j in (-3, -1, 1, 3):
                    box(x+j, y+2, z+side, 1, 2, 1, "ochre_froglight")
                    box(x+side, y+2, z+j, 1, 2, 1, "ochre_froglight")
            box(x-5, y+5, z-5, 11, 1, 11, TRIM)
            for u in (-5, 5):
                for v in (-5, 5):
                    box(x+u, y+6, z+v, 1, 1, 1, "oxidized_cut_copper")
        for r in range(4, -1, -1):
            box(x-r, y+10-r, z-r, 2*r+1, 1, 2*r+1, TRIM)
        box(x, y+11, z, 1, 2, 1, "gold_block")

    # Eight color-coded gates around an open pavilion.
    box(-22, 63, -10, 45, 2, 32, DARK)
    box(-20, 64, -8, 41, 1, 28, WOOD)
    for i, color in enumerate(COLORS):
        x = 14 - 4*i
        box(x-1, 64, 3, 3, 1, 10, color + "_concrete")
        box(x-1, 64, 11, 3, 1, 2, color + "_glazed_terracotta")
        box(x-1, 69, 13, 3, 1, 1, color + "_concrete")
        for u in (-2, 2):
            box(x+u, 65, 13, 1, 5, 1, "stripped_dark_oak_log")
            box(x+u, 68, 13, 1, 1, 1, LIGHT)
    box(-17, 70, 12, 35, 1, 3, TRIM)
    for x in (-17, 17):
        tower(x, -3, 2, "white_terracotta")
    for i, (_, y, _) in enumerate(SCENES, 1):
        if i in (33, 34, 40):
            continue
        x = 512*i
        box(x-4, y-2, -4, 9, 2, 9, DARK)
        box(x-3, y-1, -3, 7, 1, 7, TRIM)
        box(x, y-1, 0, 1, 1, 1, LIGHT)
        if i != 1:
            box(x-80, 62, 5, 161, 2, 121, DARK)
    x = 512
    box(x-2, 62, 44, 5, 5, 5, "quartz_block")
    box(x-1, 63, 43, 3, 3, 1, TRIM)

    x = 1024
    box(x-80, 63, 5, 161, 1, 121, "stone_bricks")
    for u in range(-70, 71, 14):
        box(x+u-1, 63, 5, 3, 1, 121, "cyan_terracotta")
        for z in range(15, 120, 14):
            height = rng.randint(1, min(9, 2 + z // 15))
            tower(x+u+7, z, height, rng.choice(["red_terracotta", "white_terracotta", WOOD]))

    x = 1536
    for i in range(32):
        z = 8 + 3*i
        box(x-42, 64, z, 85, 26, 1, COLORS[(i*3) % 8] + "_stained_glass")
        for u in range(-40, 41, 8):
            box(x+u, 65+i%5, z, 2, 17, 1, "air")
        box(x-2, 65, z, 5, 9, 1, "air")
    for u in range(-36, 37, 4):
        box(x+u, 64, 108, 2, 24, 1, LIGHT)

    x = 2048
    box(x-80, 63, 5, 161, 1, 121, "moss_block")
    for u in range(-76, 77, 4):
        for z in range(8, 121, 4):
            if abs(u) < 4 or rng.random() < .16:
                continue
            a, b = x+u+rng.randint(-1, 1), z+rng.randint(-1, 1)
            h = rng.randint(6, 19)
            box(a, 64, b, 1, h, 1, "spruce_log")
            for dy, r in enumerate((2, 1, 2, 1, 1, 0)):
                box(a-r, 60+h+dy, b-r, 2*r+1, 1, 2*r+1, "spruce_leaves")
    box(x-2, 63, 5, 5, 1, 121, "dirt_path")
    for z in range(9, 118, 6):
        for u in (-3, 3):
            box(x+u, 64, z, 1, 2, 1, TRIM)
            box(x+u, 66, z, 1, 1, 1, "ochre_froglight")

    for i in range(12):
        box(2560-18, 64, 10+i*2, 37, i+1, 2, (DARK, TRIM)[i % 2])
    for z in range(10, 96, 8):
        for side in (-1, 1):
            box(3072+side*10, 64, z, 1, 12, 1, TRIM)
        box(3062, 76, z, 21, 1, 1, "amethyst_block")
    box(3584-32, 64, 12, 64, 1, 48, TRIM)
    x = 4096
    box(x-4, 71, 3, 9, 2, 524, DARK)
    box(x, 72, 3, 1, 1, 524, "yellow_concrete")
    for z in range(10, 520, 14):
        for side in (-1, 1):
            tower(x+side*15, z, rng.randint(2, 5), WOOD)
        box(x-5, 79, z, 11, 1, 1, TRIM)
        for side in (-5, 5):
            box(x+side, 70, z, 1, 10, 1, LIGHT)

    # Identical geometry under different weather, density and camera schedules.
    def copy_zone(src, dst):
        for (cx, cz), sections in list(world.chunks.items()):
            if abs(cx - 32*src) < 10:
                world.chunks[cx+32*(dst-src), cz] = sections

    for dst in (28, 29, 30, 32):
        copy_zone(2, dst)
    for dst in (17, 18, 19):
        copy_zone(5, dst)
    for dst in (23, 24):
        copy_zone(6, dst)
    copy_zone(8, 31)

    for i in range(9, 15):
        x = 512*i
        for z in (12, 108):
            box(x-42, 64, z, 85, 1, 1, LIGHT)
        box(x-42, 64, 111, 85, 26, 1, "quartz_block")
        for u in range(-40, 41, 4):
            box(x+u, 64, 110, 2, 26, 1, TRIM)
        if i == 9:
            box(x-42, 64, 13, 85, 26, 1, TRIM)
        if i == 10:
            for z in range(14, 108, 5):
                for u in range(-42, 43, 3):
                    box(x+u, 64, z, 1, 26, 1, TRIM)
                for y in range(65, 90, 3):
                    box(x-42, y, z, 85, 1, 1, "cut_copper")
        if i == 11:
            for z in range(14, 108, 8):
                box(x-42, 64, z, 85, 26, 1, "oak_leaves")
        if i in (12, 13):
            for layer in range(8 if i == 12 else 48):
                box(x-42, 64, 13+layer*2, 85, 26, 1, ("cyan", "blue")[layer%2]+"_stained_glass")
        if i == 14:
            for z in range(12, 100, 12):
                box(x-39, 64, z, 79, 20, 5, "glass")
                box(x-38, 65, z+1, 77, 18, 3, "water")
                for u in range(-36, 37, 6):
                    box(x+u, 65, z+2, 1, 15, 1, "sea_lantern")

    x = 15*512
    for u in range(-63, 64, 2):
        for z in range(9, 118, 2):
            box(x+u, 64, z, 1, 1+(u*z)%6, 1, ("quartz_stairs", "prismarine_stairs")[z//2%2])
    x = 16*512
    for u in range(-80, 81, 4):
        for z in range(8, 121, 4):
            h = min(90, int(abs(u)*.65)+rng.randint(2, 24))
            box(x+u, 64, z, 4, h, 4, "terracotta")
            box(x+u, 64+h, z, 4, 2, 4, "red_sandstone")
    for i in (20, 21, 22):
        x = 512*i
        for row in range(12):
            box(x-19, 64, 11+row*3, 39, row+1, 3, (TRIM, DARK)[row%2])
    for i in (25, 26, 27):
        box(512*i-32, 64, 16, 64, 1, 64, "polished_andesite")
    for u, material in ((-5, "lapis_block"), (5, "emerald_block")):
        box(u-1, 64, -1, 3, 1, 3, material)
    composite(world)
    for page in range(1, len(SCENES)//8):
        copy_zone(0, -page)
    return world


def props(scene):
    if scene in (35, 36):
        yield from mixed_props(scene)
    if scene in (37, 38, 39):
        for d in (-8, 8):
            yield f"setblock {origin(scene)+d} 65 12 beacon"
        for d in range(-12, 13, 2):
            yield f"setblock {origin(scene)+d} 64 9 campfire[lit=true]"
    x = 512 * scene
    columns = {5: 16, 17: 4, 18: 32, 19: 12, 20: 16, 21: 16, 22: 8}.get(scene, 0)
    armor = ",".join('{id:"minecraft:iron_' + part + '",Count:1b}'
                     for part in ("boots", "leggings", "chestplate", "helmet"))
    flags = 'Tags:["bm_prop"],NoGravity:1b,Invulnerable:1b,Silent:1b'
    for row in range(12):
        for col in range(columns):
            u = x + .5 + (col - (columns-1)/2) * 32/columns
            pos = f"{u} {65+row} {11+2*row if scene < 20 else 12+3*row}"
            if scene == 20:
                yield f"setblock {int(u)} {65+row} {12+3*row} chest[facing=north]"
                continue
            if scene == 21:
                kind = "item_display"
                extra = 'item:{id:"minecraft:diamond_sword",Count:1b},item_display:"fixed",billboard:"center"'
            elif scene == 22:
                kind = "text_display"
                extra = f"""billboard:"center",alignment:"center",text:'{{"text":"Range {row:02}-{col:02}","color":"aqua"}}'"""
            elif scene == 19:
                kind, extra = "cow", "NoAI:1b,Rotation:[180f,0f]"
            else:
                kind = "armor_stand"
                extra = f"Rotation:[180f,0f],ShowArms:1b,ArmorItems:[{armor}]"
            yield f"summon {kind} {pos} {{{flags},{extra}}}"


def activity(scene):
    if scene == 34:
        yield "execute if score @s bm_time matches 601..1400 run tp @s ~ 142 ~1.5 0 25"
        yield "execute if score @s bm_time matches 1401 run function bamboo:go/33"
    if scene in (37, 38, 39):
        yield f"particle end_rod {origin(scene)} 72 14 6 3 3 0.01 64 normal @s"
    x = scene * 512
    if scene in (6, 23, 24, 32):
        count = {23: 8, 24: 128}.get(scene, 32)
        y = 87 if scene == 32 else 68
        yield f"particle end_rod {x} {y} 17 5 3 4 0.01 {count} normal @s"
    if scene in (7, 25, 26, 27):
        start, end = (12, 59) if scene == 7 else (16, 79)
        left, right = x-32, x+31
        if scene == 25:
            left, right, end = x, x+15, 31
        area = f"{left} 64 {start} {right} 64 {end}"
        block = LIGHT if scene in (7, 27) else "stone"
        base = TRIM if scene == 7 else "polished_andesite"
        yield "scoreboard players add @s bm_phase 1"
        yield f"execute if score @s bm_phase matches 10 run fill {area} {block}"
        yield f"execute if score @s bm_phase matches 20 run fill {area} {base}"
        yield "execute if score @s bm_phase matches 20 run scoreboard players set @s bm_phase 0"
    if scene in (8, 31):
        step = "0.2" if scene == 8 else "0.4"
        yield f"execute if score @s bm_time matches 101..1300 run tp @s ~ ~ ~{step} 0 4"
        yield f"execute if score @s bm_time matches 1301 run tp @s {x+.5} 73 0.5 0 4"
        yield "execute if score @s bm_time matches 1301 run scoreboard players set @s bm_time 0"


def flight_pack(function):
    # The route edition uses the current function directories and clock commands.
    function("load", ["scoreboard objectives add bm trigger", "scoreboard objectives add bm_time dummy",
                      "scoreboard objectives add bm_scene dummy"])
    function("tick", ["execute as @a at @s run function bamboo:player"])
    function("player", [
        "scoreboard players enable @s bm",
        "scoreboard players add @s bm_time 1",
        "execute unless score @s bm_scene matches 33..40 run function bamboo:go/33",
        "execute if score @s bm_scene matches 34 run function bamboo:run/34",
        "execute if score @s bm matches 33 run function bamboo:go/33",
        "execute if score @s bm matches 34 run function bamboo:go/34",
        "execute if score @s bm matches 40 run function bamboo:go/40",
        "execute if score @s bm matches 99 run function bamboo:go/33",
    ])
    function("run/34", activity(34))
    for scene in (33, 34, 40):
        _, y, pitch = SCENES[scene-1]
        function(f"go/{scene}", [
            "scoreboard players set @s bm 0", "scoreboard players set @s bm_time 0",
            f"scoreboard players set @s bm_scene {scene}",
            "gamemode spectator @s" if scene == 34 else "gamemode creative @s",
            "weather clear", "time pause", "time set " + ("12000" if scene == 40 else "6000"),
            f"tp @s {origin(scene)+.5} {y} 0.5 0 {pitch}",
            'tellraw @s "Bamboo Flight | /trigger bm set 34 for flight, 33 for noon, 40 for dusk."',
        ])


def pack(root, route_only=False):
    base = root / "datapacks/bamboo"
    base.mkdir(parents=True)

    def write(path, content):
        file = base / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(content + "\n", encoding="utf-8", newline="\n")

    directory = "function" if route_only else "functions"

    def function(path, lines):
        write(f"data/bamboo/{directory}/{path}.mcfunction", "\n".join(lines))

    formats = dict(min_format=129, max_format=129) if route_only else dict(pack_format=15)
    write("pack.mcmeta", json.dumps(dict(pack=dict(**formats, description=NAME + " (c) 2026 eurya0x13"))))
    for name in ("tick", "load"):
        write(f"data/minecraft/tags/{directory}/{name}.json", json.dumps(dict(values=["bamboo:" + name])))
    if route_only:
        flight_pack(function)
        return
    write("data/bamboo/predicates/sneaking.json", json.dumps(dict(
        condition="minecraft:entity_properties", entity="this", predicate=dict(flags=dict(is_sneaking=True)))))
    function("load", ["scoreboard objectives add bm trigger"] + [
        f"scoreboard objectives add bm_{key} dummy" for key in ("scene", "page", "back", "time", "phase")])
    function("tick", ["execute as @a at @s run function bamboo:player"])
    player = [
        "scoreboard players enable @s bm",
        "scoreboard players add @s bm_time 1",
        "execute if predicate bamboo:sneaking run scoreboard players add @s bm_back 1",
        "execute unless predicate bamboo:sneaking run scoreboard players set @s bm_back 0",
        "execute unless score @s bm_scene matches 0..40 run scoreboard players set @s bm 101",
        "execute if score @s bm_back matches 10 run scoreboard players set @s bm 99",
        "execute if entity @s[y=-64,dy=121] run scoreboard players set @s bm 99",
        "execute if score @s bm_scene matches 0 run function bamboo:gates",
    ]
    gates = []
    dispatch = []
    reset = ["gamemode creative @s", "kill @e[tag=bm_prop]", "scoreboard players set @s bm 0",
             "scoreboard players set @s bm_time 0", "scoreboard players set @s bm_phase 0"]
    groups = ["Overview", "Geometry", "Objects", "Updates and weather", "Combined loads"]
    for page, group in enumerate(groups):
        test = f"execute if score @s bm_page matches {page}"
        dispatch.append(test + f" if score @s bm matches 99 run function bamboo:hub/{page}")
        dispatch.append(f"execute if score @s bm matches {101+page} run function bamboo:hub/{page}")
        x = -512 * page
        function(f"hub/{page}", reset + [
            "scoreboard players set @s bm_scene 0", f"scoreboard players set @s bm_page {page}",
            "weather clear", "time set noon", f"tp @s {x+.5} 65 -4.5 0 5",
            'tellraw @s ' + json.dumps(dict(color="aqua", text=(
                f"{page+1}/{len(groups)}  {group} | Emerald = next, lapis = previous. "
                "Walk to a gate or /trigger bm set 1..40. Hold sneak to return.")))])
        for block, delta in (("emerald_block", 1), ("lapis_block", -1)):
            gates.append(test + f" if block ~ ~-1 ~ {block} run scoreboard players set @s bm {101+(page+delta)%len(groups)}")
        transform = ("{scale:[1.6f,1.6f,1.6f],translation:[0f,0f,0f],"
                     "left_rotation:[0f,0f,0f,1f],right_rotation:[0f,0f,0f,1f]}")
        labels = []
        for slot, color in enumerate(COLORS):
            scene = page*8 + slot + 1
            gates.append(test + f" if block ~ ~-1 ~ {color}_glazed_terracotta run scoreboard players set @s bm {scene}")
            label = json.dumps(dict(text=f"{scene:02}\n{SCENES[scene-1][0]}", color="white")).replace("\\n", "\\\\n")
            labels.append(f"summon text_display {x+14.5-4*slot} 67 11 "
                          f"""{{Tags:["bm_prop"],background:-1442840576,transformation:{transform},"""
                          f"""billboard:"center",alignment:"center",text:'{label}'}}""")
        function(f"labels/{page}", labels)
        gates.append(test + f" if score @s bm_time matches 20 run function bamboo:labels/{page}")

    for scene, (name, y, pitch) in enumerate(SCENES, 1):
        dispatch.append(f"execute if score @s bm matches {scene} run function bamboo:go/{scene}")
        function(f"go/{scene}", reset + (["gamemode spectator @s"] if scene == 34 else []) + [
            f"scoreboard players set @s bm_scene {scene}", f"scoreboard players set @s bm_page {(scene-1)//8}",
            "weather " + ("rain" if scene in (28, 32, 38, 39) else "clear"),
            "time set " + ("midnight" if scene in (30, 32) else "12000" if scene in (2, 40) else "noon"),
            f"tp @s {origin(scene)+.5} {y} 0.5 0 {pitch}",
            "title @s actionbar " + json.dumps(dict(text=f"{scene:02}  {name}", color="gold"))])
        test = f"execute if score @s bm_scene matches {scene} if score @s bm_time matches "
        for prefix, when, lines in (("setup", "40", list(props(scene))), ("run", "41..", list(activity(scene)))):
            if lines:
                function(f"{prefix}/{scene}", lines)
                player.append(test + when + f" run function bamboo:{prefix}/{scene}")
    function("gates", gates)
    function("player", player + ["execute unless score @s bm matches 0 run function bamboo:dispatch"])
    function("dispatch", dispatch + ["scoreboard players set @s bm 0"])


def build(output, route_only=False):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write_level(root, route_only)
        destination = root / "dimensions/minecraft/overworld" if route_only else root
        destination.mkdir(parents=True, exist_ok=True)
        terrain(route_only).write(destination)
        pack(root, route_only)
        folder = "BambooFlight26" if route_only else "BambooRange40"
        with zipfile.ZipFile(output, "x") as archive:
            for path in sorted(root.rglob("*")):
                if path.is_file():
                    info = zipfile.ZipInfo(folder + "/" + path.relative_to(root).as_posix())
                    archive.writestr(info, path.read_bytes(), compress_type=zipfile.ZIP_DEFLATED)


def catalog(archive, route_only=False):
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    return {str(scene): dict(workload=f"{NAME} {scene:02} {name}", game_version="26.4" if route_only else "1.20.1",
                             world_archive_sha256=digest, player_position=[origin(scene)+.5, y, .5],
                             camera=[0, pitch])
            for scene, (name, y, pitch) in enumerate(SCENES, 1) if not route_only or scene in (33, 34, 40)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--catalog", type=Path, help="write initial scenario fields by gate number")
    parser.add_argument("--flight-26", action="store_true", help="build the standalone 26.4 valley edition")
    args = parser.parse_args()
    build(args.output, args.flight_26)
    if args.catalog:
        with args.catalog.open("x", encoding="utf-8") as stream:
            json.dump(catalog(args.output, args.flight_26), stream, indent=2)
            stream.write("\n")
