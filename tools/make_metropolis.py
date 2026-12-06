#!/usr/bin/env python3
"""Generates assets/city/metropolis.json: the Project Metropolis district description
(road graph + parking + crossings + POIs + a `district` section for procedural construction).
The runtime never contains this layout; it only loads the JSON. Deterministic."""
import json, math, random, sys, os

random.seed(2026)
xs = [0, 95, 200, 310, 420]          # west -> east (Ocean Avenue is the last column)
zs = [0, 90, 190, 300, 410]          # north -> south (Main Street is z = 190)
nodes, idx = [], {}
for j, z in enumerate(zs):
    for i, x in enumerate(xs):
        idx[(i, j)] = len(nodes)
        nodes.append({"pos": [x, z], "offset": float((i * 7 + j * 11) % 17)})
roads, parking, crossings, pois = [], [], [], []

def add_road(a, b, lanes=1, sidewalk=2.8, speed=11.1, lane_width=3.4):
    r = {"a": a, "b": b, "lanes": lanes, "laneWidth": lane_width, "speed": speed, "sidewalk": sidewalk}
    roads.append(r)
    rid = len(roads) - 1
    if lanes <= 1:
        for side in (1, -1):
            for t in (0.28, 0.72):
                parking.append({"road": rid, "side": side, "t": t, "length": 6.0})
    crossings.append({"road": rid, "t": 0.5})
    return rid

park = (1, 2)   # the block with columns 1..2 and rows 2..3 is a park: no interior streets
for j in range(len(zs)):
    for i in range(len(xs) - 1):
        main = (j == 2)
        add_road(idx[(i, j)], idx[(i + 1, j)], lanes=2 if main else 1, sidewalk=3.6 if main else 2.8, speed=13.9 if main else 11.1)
for i in range(len(xs)):
    for j in range(len(zs) - 1):
        ocean = (i == len(xs) - 1)
        add_road(idx[(i, j)], idx[(i, j + 1)], lanes=2 if ocean else 1, sidewalk=4.5 if ocean else 2.8, speed=13.9 if ocean else 11.1)
# pier road: dead end into the sand
nodes.append({"pos": [545, 372], "signal": "off"})
pier = add_road(idx[(4, 3)], len(nodes) - 1, lanes=1, sidewalk=2.5, speed=8.3)
roads[pier]["via"] = [[475, 318], [512, 352]]   # curved beach drive ending at the pier head

def road_pt(r, t, off):
    a, b = nodes[r["a"]]["pos"], nodes[r["b"]]["pos"]
    dx, dz = b[0] - a[0], b[1] - a[1]
    L = math.hypot(dx, dz)
    dx, dz = dx / L, dz / L
    rx, rz = dz, -dx
    return [a[0] + (b[0] - a[0]) * t + rx * off, a[1] + (b[1] - a[1]) * t + rz * off]

cx, cz = 200.0, 190.0
for rid, r in enumerate(roads):
    for k, t in enumerate((0.3, 0.7)):
        side = 1 if (rid + k) % 2 == 0 else -1
        p = road_pt(r, t, side * 15.0)
        d = math.hypot(p[0] - cx, p[1] - cz)
        if 95 <= p[0] <= 205 and 195 <= p[1] <= 295:
            kind = "park"
        elif p[0] > 400:
            kind = ["shop", "transit", "park", "shop"][(rid + k) % 4]
        elif d < 150:
            kind = ["work", "shop", "work", "shop", "work"][(rid * 2 + k) % 5]
        else:
            kind = ["home", "home", "shop", "home"][(rid * 2 + k) % 4]
        pois.append({"pos": [round(p[0], 2), round(p[1], 2)], "kind": kind, "shelter": kind in ("shop", "work", "home", "transit")})

district = {
    "seed": 2026,
    "downtownCenter": [cx, cz],
    "downtownRadius": 140,
    "groundSize": 520,
    "palms": True,
    "storefronts": True,
    "lampSpacing": 30,
    "treeSpacing": 16,
    "water": [[540, -420, 1100, 900]],
    "sand": [[450, -420, 540, 900]],
    "parks": [[104, 198, 191, 292]],
    "plazas": [],
}
doc = {"version": 1, "signalTiming": {"green": 22, "yellow": 3, "allRed": 2}, "nodes": nodes, "roads": roads,
       "parking": parking, "crossings": crossings, "pois": pois, "district": district}
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "assets", "city", "metropolis.json")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "w") as f:
    json.dump(doc, f, indent=1)
print(f"{out}: {len(nodes)} nodes, {len(roads)} roads, {len(parking)} parking, {len(crossings)} crossings, {len(pois)} pois")
