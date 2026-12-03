# SPDX-License-Identifier: LGPL-3.0-or-later
# Copyright (C) 2026 Maxdemyd0 and MAGE contributors
"""Generates the environment demonstration world: assets/demo/environment/.

Four streamed 96 m sectors (2 x 2) around the origin:
  (0,0) main street (north-south), sidewalks, an enterable shop with a radio, tall buildings,
        lamp posts, crates, a park with trees, bushes, grass and a pond
  (1,0) cross street (east-west), a garage you can drive into, an office block with a chimney
  (0,1) a grassy hill (terrain elevation) with trees, a gravel path and a bench
  (1,1) a concrete plaza with a gravel lot, a fountain (mist) and a kiosk

Every position in a sector file is relative to the sector centre. Run from the repository root:
    python tools/make_environment_demo.py
"""
import json
import math
import os

SECTOR = 96.0
OUT = os.path.join("assets", "demo", "environment")


def box(name, center, size, color, surface, physics="static", rotation=(0, 0, 0), **extra):
    e = {"name": name, "mesh": "cube", "position": list(center), "scale": list(size), "rotation": list(rotation),
         "color": list(color), "roughness": extra.pop("roughness", 0.8), "physics": physics, "surface": surface}
    e.update(extra)
    return e


def ground(name, x0, x1, z0, z1, surface, color, top=0.0, depth=3.0):
    return box(name, ((x0 + x1) / 2, top - depth / 2, (z0 + z1) / 2), (x1 - x0, depth, z1 - z0), color, surface, roughness=0.9)


ASPHALT = (0.16, 0.16, 0.17)
CONCRETE = (0.55, 0.55, 0.53)
GRASS = (0.22, 0.34, 0.14)
BRICK = (0.55, 0.30, 0.22)
GRAVEL = (0.45, 0.43, 0.40)


def building(name, x0, x1, z0, z1, height, color, surface="brick"):
    return box(name, ((x0 + x1) / 2, height / 2, (z0 + z1) / 2), (x1 - x0, height, z1 - z0), color, surface, roughness=0.85)


def lamp(name, x, z):
    return [box(name + "Post", (x, 2.0, z), (0.18, 4.0, 0.18), (0.12, 0.12, 0.13), "metal", metallic=0.8, roughness=0.4),
            {"name": name + "Light", "mesh": "sphere", "position": [x, 4.15, z], "scale": [0.45, 0.45, 0.45], "color": [1, 1, 1],
             "emissive": [5.2, 5.0, 4.6], "physics": "none"}]


def shop(ox):
    """An enterable shop (walls, door gap, roof, wooden floor) with x0 = ox, door on the west wall."""
    x0, x1, z0, z1, h, t = ox, ox + 12.0, -6.0, 6.0, 4.0, 0.3
    e = []
    e.append(box("ShopFloor", ((x0 + x1) / 2, 0.165, 0), (x1 - x0, 0.03, z1 - z0), (0.45, 0.32, 0.2), "wood", roughness=0.6))
    e.append(box("ShopWallN", ((x0 + x1) / 2, h / 2, z1 - t / 2), (x1 - x0, h, t), BRICK, "brick"))
    e.append(box("ShopWallS", ((x0 + x1) / 2, h / 2, z0 + t / 2), (x1 - x0, h, t), BRICK, "brick"))
    e.append(box("ShopWallE", (x1 - t / 2, h / 2, 0), (t, h, z1 - z0), BRICK, "brick"))
    # West wall with a 2 m door (z -1..1) up to 2.6 m.
    e.append(box("ShopWallW1", (x0 + t / 2, h / 2, (z0 - 1.0) / 2), (t, h, -1.0 - z0), BRICK, "brick"))
    e.append(box("ShopWallW2", (x0 + t / 2, h / 2, (z1 + 1.0) / 2), (t, h, z1 - 1.0), BRICK, "brick"))
    e.append(box("ShopLintel", (x0 + t / 2, (h + 2.6) / 2, 0), (t, h - 2.6, 2.0), BRICK, "brick"))
    e.append(box("ShopRoof", ((x0 + x1) / 2, h + 0.15, 0), (x1 - x0 + 0.6, 0.3, z1 - z0 + 0.6), (0.3, 0.3, 0.32), "concrete"))
    e.append(box("ShopCounter", (x1 - 2.5, 0.6, 0), (1.0, 0.9, 5.0), (0.35, 0.22, 0.12), "wood"))
    e.append({"name": "ShopLamp", "mesh": "sphere", "position": [(x0 + x1) / 2, h - 0.4, 0], "scale": [0.5, 0.5, 0.5],
              "color": [1, 1, 1], "emissive": [6.0, 5.4, 4.6], "physics": "none"})
    e.append(box("Radio", (x1 - 2.5, 1.2, 1.5), (0.5, 0.3, 0.25), (0.1, 0.1, 0.1), "metal", sound="mage://radio_loop",
                 soundVolume=0.9, soundRange=35.0))
    return e


def sector_0_0():
    e = []
    e.append(ground("Street", -6, 6, -48, 48, "asphalt", ASPHALT))
    e.append(ground("SidewalkW", -10, -6, -48, 48, "concrete", CONCRETE, top=0.15))
    e.append(ground("SidewalkE", 6, 10, -48, 48, "concrete", CONCRETE, top=0.15))
    e.append(ground("PlazaE", 10, 48, -48, 48, "concrete", CONCRETE, top=0.15))
    # Park with a pond hole (x -34..-18, z 4..20).
    e.append(ground("ParkS", -48, -10, -48, 4, "grass", GRASS, top=0.1))
    e.append(ground("ParkN", -48, -10, 20, 48, "grass", GRASS, top=0.1))
    e.append(ground("ParkW", -48, -34, 4, 20, "grass", GRASS, top=0.1))
    e.append(ground("ParkE", -18, -10, 4, 20, "grass", GRASS, top=0.1))
    e.append(box("PondBed", (-26, -2.45, 12), (16, 0.5, 16), (0.25, 0.22, 0.16), "dirt"))
    e += shop(14.0)
    e.append(building("TowerS", 30, 46, -44, -16, 26, (0.62, 0.60, 0.56)))
    e.append(building("TowerN", 30, 46, 16, 44, 18, (0.42, 0.47, 0.55), "glass"))
    e.append(building("Kiosk", 14, 20, 26, 32, 3.2, (0.70, 0.66, 0.58)))
    for i, z in enumerate(range(-40, 48, 16)):
        e += lamp("LampE%d" % i, 7.0, z)
        e += lamp("LampW%d" % i, -7.0, z + 8)
    for i in range(6):
        e.append(box("Crate%d" % i, (12.0 + (i % 3) * 1.1, 0.7 + (i // 3) * 1.05, 10.0), (1.0, 1.0, 1.0), (0.55, 0.40, 0.22), "wood",
                     physics="dynamic", mass=40.0))
    e.append(box("Bench", (-12.0, 0.55, -10.0), (0.6, 0.9, 2.4), (0.35, 0.25, 0.15), "wood"))
    env = {
        "water": [{"name": "Pond", "type": "lake", "min": [-34, 4], "max": [-18, 20], "surfaceHeight": -0.35, "bottomHeight": -2.2,
                   "waveScale": 0.6, "catchment": 5.0, "maxRise": 0.3}],
        "vegetationAreas": [{"layer": "tree", "min": [-47, -46], "max": [-12, 2], "densityScale": 2.2},
                            {"layer": "tree", "min": [-47, 22], "max": [-12, 46], "densityScale": 1.8},
                            {"layer": "bush", "min": [-47, -46], "max": [-11, 46], "densityScale": 1.5}],
        "acousticZones": [{"name": "Shop", "min": [14.3, 0, -5.7], "max": [25.7, 4.0, 5.7], "preset": "auto", "fade": 0.8, "priority": 2, "indoor": True},
                          {"name": "Avenue", "min": [-10, 0, -48], "max": [10, 30, 48], "preset": "street", "fade": 6.0, "priority": 0, "indoor": False}],
        "fogVolumes": [{"name": "PondMist", "min": [-36, -0.5, 2], "max": [-16, 1.6, 22], "density": 0.02, "edgeFade": 2.5, "color": [0.85, 0.88, 0.92]}],
        "particles": [{"name": "PondMist", "kind": "mist", "position": [-26, 0.2, 12], "area": [7, 0.3, 7], "rate": 6, "lifetime": 7,
                       "velocity": [0, 0.08, 0], "jitter": 0.15, "size": 1.6, "sizeGrowth": 0.3, "color": [0.9, 0.92, 0.95, 0.12],
                       "gravity": 0, "wind": 0.6, "drag": 0.8, "weatherScaled": True}],
        "sounds": [{"name": "Birds", "file": "mage://birds_loop", "position": [-30, 6, -20], "area": [16, 4, 22], "volume": 0.5,
                    "maxDistance": 45, "outdoor": True, "timeOfDay": "day"},
                   {"name": "Crickets", "file": "mage://crickets_loop", "position": [-30, 0.5, -20], "area": [16, 1, 22], "volume": 0.4,
                    "maxDistance": 40, "outdoor": True, "timeOfDay": "night"}],
    }
    return e, env


def sector_1_0():
    e = []
    e.append(ground("CrossStreet", -48, 48, -6, 6, "asphalt", ASPHALT))
    e.append(ground("SidewalkS", -48, 48, -10, -6, "concrete", CONCRETE, top=0.15))
    e.append(ground("SidewalkN", -48, 48, 6, 10, "concrete", CONCRETE, top=0.15))
    e.append(ground("BlockS", -48, 48, -48, -10, "concrete", CONCRETE, top=0.15))
    e.append(ground("BlockN", -48, 48, 10, 48, "concrete", CONCRETE, top=0.15))
    # Garage: open to the street (south side at z 10), roof at 3.6 m.
    gx0, gx1, gz0, gz1 = -20.0, -6.0, 12.0, 30.0
    e.append(box("GarageWallW", (gx0 + 0.15, 1.8, (gz0 + gz1) / 2), (0.3, 3.6, gz1 - gz0), CONCRETE, "concrete"))
    e.append(box("GarageWallE", (gx1 - 0.15, 1.8, (gz0 + gz1) / 2), (0.3, 3.6, gz1 - gz0), CONCRETE, "concrete"))
    e.append(box("GarageWallN", ((gx0 + gx1) / 2, 1.8, gz1 - 0.15), (gx1 - gx0, 3.6, 0.3), CONCRETE, "concrete"))
    e.append(box("GarageRoof", ((gx0 + gx1) / 2, 3.75, (gz0 + gz1) / 2), (gx1 - gx0, 0.3, gz1 - gz0), (0.3, 0.3, 0.3), "concrete"))
    e.append(box("GarageRamp", ((gx0 + gx1) / 2, 0.075, 11.0), (gx1 - gx0, 0.3, 2.0), CONCRETE, "concrete", rotation=(-4, 0, 0)))
    e.append(building("Office", 6, 40, 14, 44, 22, (0.48, 0.52, 0.58)))
    e.append(building("Warehouse", -40, 20, -44, -16, 9, (0.58, 0.50, 0.44)))
    for i, x in enumerate(range(-40, 48, 16)):
        e += lamp("LampS%d" % i, x, -7.0)
        e += lamp("LampN%d" % i, x + 8, 7.0)
    env = {
        "acousticZones": [{"name": "Garage", "min": [gx0 + 0.3, 0, gz0], "max": [gx1 - 0.3, 3.6, gz1 - 0.3], "preset": "garage", "fade": 1.5, "priority": 2, "indoor": True}],
        "particles": [{"name": "Chimney", "kind": "smoke", "position": [30, 23, 30], "area": [0.4, 0.2, 0.4], "rate": 10, "lifetime": 9,
                       "velocity": [0, 1.6, 0], "jitter": 0.4, "size": 0.9, "sizeGrowth": 0.8, "color": [0.55, 0.55, 0.56, 0.35],
                       "gravity": -0.03, "wind": 1.0, "drag": 0.35}],
    }
    return e, env


def sector_0_1():
    e = []
    e.append(ground("HillBase", -48, 48, -48, 48, "grass", GRASS, top=0.1))
    # A hill: four ramps around a plateau 4 m up (terrain elevation, walkable 15 deg slopes).
    e.append(box("HillTop", (0, 2.0, 0), (20, 4.2, 20), GRASS, "grass"))
    run = 4.0 / math.tan(math.radians(15))
    for name, pos, rot, size in [("HillN", (0, 1.0, 10 + run / 2), (15, 0, 0), (20, 0.6, run / math.cos(math.radians(15)) + 0.5)),
                                 ("HillS", (0, 1.0, -10 - run / 2), (-15, 0, 0), (20, 0.6, run / math.cos(math.radians(15)) + 0.5)),
                                 ("HillE", (10 + run / 2, 1.0, 0), (0, 0, -15), (run / math.cos(math.radians(15)) + 0.5, 0.6, 20)),
                                 ("HillW", (-10 - run / 2, 1.0, 0), (0, 0, 15), (run / math.cos(math.radians(15)) + 0.5, 0.6, 20))]:
        e.append(box(name, pos, size, GRASS, "grass", rotation=rot))
    e.append(ground("GravelPath", -2, 2, -48, -24, "gravel", GRAVEL, top=0.12))
    e.append(box("Bench", (4, 4.55, 0), (2.4, 0.9, 0.6), (0.35, 0.25, 0.15), "wood"))
    env = {"vegetationAreas": [{"layer": "tree", "min": [-46, -46], "max": [46, 46], "densityScale": 1.2},
                               {"layer": "bush", "min": [-46, -46], "max": [46, 46], "densityScale": 1.0}],
           "sounds": [{"name": "HillBirds", "file": "mage://birds_loop", "position": [0, 8, 0], "area": [30, 5, 30], "volume": 0.4,
                       "maxDistance": 50, "outdoor": True, "timeOfDay": "day"}]}
    return e, env


def sector_1_1():
    e = []
    e.append(ground("Plaza", -48, 48, -48, 48, "concrete", CONCRETE, top=0.15))
    e.append(ground("GravelLot", -40, -10, -40, -10, "gravel", GRAVEL, top=0.18))
    e.append(box("FountainBasin", (10, 0.45, 10), (6, 0.6, 6), (0.6, 0.6, 0.62), "concrete"))
    e.append(box("FountainColumn", (10, 1.3, 10), (0.6, 2.0, 0.6), (0.6, 0.6, 0.62), "concrete", sound="mage://water_lap_loop",
                 soundVolume=0.7, soundRange=25.0))
    e.append(building("Gallery", 20, 44, -44, -20, 12, (0.80, 0.78, 0.74)))
    env = {"particles": [{"name": "Fountain", "kind": "splash", "position": [10, 2.4, 10], "area": [0.1, 0.1, 0.1], "rate": 120, "lifetime": 1.2,
                          "velocity": [0, 4.5, 0], "jitter": 1.0, "size": 0.06, "sizeGrowth": 0, "color": [0.8, 0.88, 0.95, 0.5],
                          "gravity": 1.0, "wind": 0.3, "drag": 0.2, "collide": True}]}
    return e, env


def main():
    os.makedirs(os.path.join(OUT, "sectors"), exist_ok=True)
    for (x, z), fn in {(0, 0): sector_0_0, (1, 0): sector_1_0, (0, 1): sector_0_1, (1, 1): sector_1_1}.items():
        entities, env = fn()
        doc = {"sector": [x, z], "entities": entities, "environment": env}
        with open(os.path.join(OUT, "sectors", "sector_%d_%d.json" % (x, z)), "w", newline="\n") as f:
            json.dump(doc, f, indent=1)
    config = {
        "climate": {"latitude": 40.0, "dayOfYear": 172, "meanTemperature": 17.0, "diurnalRange": 9.0, "altitude": 50.0},
        "clock": {"timeOfDay": 12.0, "timeScale": 30.0, "paused": False},
        "weather": "clear", "autoWeather": False, "transitionMinutes": 10.0, "haze": 1.0, "quality": "high", "autoGrass": True,
        "vegetationLayers": [{"name": "grass", "kind": "grass", "density": 3.0, "color": [0.27, 0.42, 0.14], "maxDistance": 70, "automatic": True, "seed": 1},
                             {"name": "tree", "kind": "tree", "density": 1.2, "color": [0.17, 0.33, 0.11], "minScale": 0.8, "maxScale": 1.35,
                              "maxDistance": 600, "collision": True, "seed": 3}],
        "materials": [{"name": "glass", "frictionWet": 0.6}],
    }
    with open(os.path.join(OUT, "environment.json"), "w", newline="\n") as f:
        json.dump(config, f, indent=1)
    print("wrote", OUT)


if __name__ == "__main__":
    main()
