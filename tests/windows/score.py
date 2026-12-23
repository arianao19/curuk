# Scores fixture log against grid cell centres of scope (window rect clipped to its monitor).
import sys
keys = "qwertasdfgzxcvbnuiop"; log, seq, sx, sy, sw, sh = sys.argv[1], sys.argv[2].split(), *map(int, sys.argv[3:7])
L = [l.split()[1:] for l in open(log, encoding="utf-8-sig") if l.strip()]
r = next(l for l in L if l[0] == "rect"); x0, y0, x1, y1 = max(sx, int(r[1])), max(sy, int(r[2])), min(sx + sw, int(r[3])), min(sy + sh, int(r[4]))
ev = [l for l in L if l[0] in ("press", "release", "scroll")][2:]  # drop marker click
cw, ch = (x1 - x0) / 5, (y1 - y0) / 4; i = ok = 0
near = lambda a, b: abs(int(a[0]) - b[0]) <= 1 and abs(int(a[1]) - b[1]) <= 1
for it in seq:
    k, a = it.split(":"); row, col = divmod(keys.index(k), 5); p = (int(x0 + cw * col + cw / 2), int(y0 + ch * row + ch / 2))
    want = {"e": [("press", "Left", "1"), ("release", "Left")], "m": [("press", "Right", "1"), ("release", "Right")],
            "y": [("press", "Left", "1"), ("release", "Left"), ("press", "Left", "2"), ("release", "Left")],
            "j": [("scroll", "-")], "k": [("scroll", "+")]}[a]
    got = ev[i:i + len(want)]; i += len(want); good = len(got) == len(want)
    for w_, g in zip(want, got):
        if w_[0] == "scroll": good &= g[0] == "scroll" and (int(g[1]) < 0) == (w_[1] == "-") and near(g[2:4], p)
        else: good &= tuple(g[:len(w_)]) == w_ and near(g[-2:], p)
    ok += good
    if not good: print("BAD", it, "want", p, want, "got", got)
print("ok", ok, "/", len(seq))
sys.exit(ok != len(seq))
