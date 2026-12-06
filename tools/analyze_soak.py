#!/usr/bin/env python3
"""Validate and summarise a --city-soak CSV (private memory, heap, stalls, rebuild steps)."""
import csv, sys, statistics as st

rows = list(csv.DictReader(open(sys.argv[1])))
if not rows: sys.exit("empty csv")
f = lambda r, k: float(r[k])
t = [f(r, "seconds") for r in rows]
issues = []
for a, b in zip(t, t[1:]):
    if b <= a: issues.append(f"non-monotonic time {a}->{b}")
    elif b - a > 15: issues.append(f"gap {a}->{b} s (stall or paused process)")
for k in ("private_mb", "heap_live_mb", "fps", "entities"):
    for r in rows:
        if not (f(r, k) == f(r, k)) or f(r, k) <= 0: issues.append(f"bad {k} at {r['seconds']}")
priv = [f(r, "private_mb") for r in rows]; heap = [f(r, "heap_live_mb") for r in rows]; fps = [f(r, "fps") for r in rows]
print(f"samples {len(rows)}  span {t[0]:.0f}-{t[-1]:.0f} s")
print(f"private MB  first {priv[0]:.1f} last {priv[-1]:.1f} min {min(priv):.1f} max {max(priv):.1f} growth {priv[-1]-priv[0]:+.1f}")
print(f"heap live MB first {heap[0]:.1f} last {heap[-1]:.1f} growth {heap[-1]-heap[0]:+.1f}")
print(f"fps min {min(fps):.0f} median {st.median(fps):.0f} max {max(fps):.0f}")
rb = [r for r in rows]
prev = 0
for r in rows:
    n = int(f(r, "rebuilds"))
    if n != prev:
        i = rows.index(r)
        d = priv[min(i + 2, len(priv) - 1)] - priv[max(0, i - 1)]
        print(f"rebuild #{n} at {r['seconds']} s: private {d:+.1f} MB across the step")
        prev = n
# slope between rebuilds (steady state), least squares MB/hour
n = len(t); mt = sum(t) / n; mp = sum(priv) / n
slope = sum((a - mt) * (b - mp) for a, b in zip(t, priv)) / max(1e-9, sum((a - mt) ** 2 for a in t))
print(f"private-memory trend {slope*3600:+.1f} MB/hour (least squares over the whole run)")
modes = {}
for r in rows: modes.setdefault(r['mode'], []).append(f(r, 'fps'))
for m, v in sorted(modes.items()): print(f"mode {m}: {len(v)} samples, fps median {st.median(v):.0f} min {min(v):.0f}")
print("renderers:", sorted({r['renderer'] for r in rows}))
print("issues:", issues if issues else "none")
