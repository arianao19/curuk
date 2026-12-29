# Scores the fixture log against the cell centres of the display's grid.
import sys
keys = "qwertasdfgzxcvbnuiop"; log, seq, sx, sy, sw, sh = sys.argv[1], sys.argv[2].split(), *map(int, sys.argv[3:7])
L = [l.split()[1:] for l in open(log, encoding="utf-8-sig") if l.strip()]
ev = [l for l in L if l[0] in ("press", "release", "scroll")][2:]  # drop marker click
cw, ch = sw / 5, sh / 4; i = ok = 0
cell = lambda k: (int(sx + cw * (keys.index(k) % 5) + cw / 2), int(sy + ch * (keys.index(k) // 5) + ch / 2))
click = [("press", "Left", "1"), ("release", "Left")]
near = lambda a, b: abs(int(a[0]) - b[0]) <= 1 and abs(int(a[1]) - b[1]) <= 1
for it in seq:
    k, a = it.split(":"); p = cell(k)
    want = {"e": click, "r": click, "s": click * 2, "d": click, "c": [("scroll", "-")], "m": [("press", "Right", "1"), ("release", "Right")],
            "y": [("press", "Left", "1"), ("release", "Left"), ("press", "Left", "2"), ("release", "Left")],
            "j": [("scroll", "-")], "k": [("scroll", "+")]}[a]
    got = ev[i:i + len(want)]; i += len(want); good = len(got) == len(want)
    for w_, g in zip(want, got):
        if w_[0] == "scroll": good &= g[0] == "scroll" and (int(g[1]) < 0) == (w_[1] == "-") and near(g[2:4], p)
        else: good &= tuple(g[:len(w_)]) == w_ and near(g[-2:], cell("t") if a == "d" and w_[0] == "release" else p)
    ok += good
    if not good: print("BAD", it, "want", p, want, "got", got)
print("ok", ok, "/", len(seq))
print("wheel deltas", [l[1] for l in ev if l[0] == "scroll"], "held moves", [l[1:] for l in L if l[0] == "drag"])
menus = max([int(l[1]) for l in L if l[0] == "menus"] or [0]); print("menu activations", menus)
sys.exit(ok != len(seq))
