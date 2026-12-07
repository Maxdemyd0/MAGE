#!/usr/bin/env python3
"""Generates assets/city/showcase.json: the Cinematic Showcase camera paths for Project Metropolis
(day, sunset, night, rain). Deterministic; positions are world metres (x, height, z)."""
import json, math, os, sys

def aerial_orbit():
    keys = []
    for i in range(9):
        a = math.radians(200 + i * 25)
        keys.append({"t": i * 2.0, "pos": [250 + 300 * math.cos(a), 120 - i * 4, 210 + 300 * math.sin(a)], "target": [250, 8, 210], "fov": 55})
    return keys

def dolly(x0, z0, x1, z1, h, look_ahead, fov=62, t=14.0, bob=0.0):
    dx, dz = x1 - x0, z1 - z0
    L = math.hypot(dx, dz); dx, dz = dx / L, dz / L
    keys = []
    for i in range(5):
        u = i / 4
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * u
        keys.append({"t": t * u, "pos": [x, h + bob * math.sin(u * 6), z], "target": [x + dx * look_ahead, h * 0.45, z + dz * look_ahead], "fov": fov})
    return keys

shots = [
    {"name": "Ocean sunrise approach", "hour": 7.0, "hourEnd": 8.0, "rain": 0.0, "duration": 14, "fade": 1.5,
     "keys": dolly(425, 20, 425, 330, 6.0, 60)},
    {"name": "Main Street at noon", "hour": 12.0, "rain": 0.0, "duration": 14, "fade": 1.2,
     "keys": dolly(10, 196, 330, 190, 6.0, 80)},
    {"name": "District from above", "hour": 14.0, "hourEnd": 16.0, "rain": 0.0, "duration": 16, "fade": 1.2, "keys": aerial_orbit()},
    {"name": "Sunset on Ocean Avenue", "hour": 18.2, "hourEnd": 18.8, "rain": 0.0, "duration": 14, "fade": 1.2,
     "keys": dolly(424, 400, 424, 60, 4.5, 70, fov=58)},
    {"name": "Downtown at night", "hour": 21.5, "rain": 0.0, "duration": 14, "fade": 1.2,
     "keys": dolly(202.5, 20, 202.5, 380, 7.5, 60, fov=60)},
    {"name": "Rain on Main Street", "hour": 15.0, "rain": 0.9, "duration": 14, "fade": 1.5,
     "keys": dolly(330, 184, 20, 192, 5.5, 70, fov=60)},
]
doc = {"loop": True, "shots": shots}
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "assets", "city", "showcase.json")
with open(out, "w") as f:
    json.dump(doc, f, indent=1)
print(f"{out}: {len(shots)} shots")
