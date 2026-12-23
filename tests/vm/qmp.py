#!/usr/bin/env python3
# qmp.py PORT shot OUT.png | keys "ctrl-alt-t" ... | type "text\n" | cmd JSON
import json, os, socket, subprocess, sys, time

port = int(sys.argv[1]); op = sys.argv[2]; args = sys.argv[3:]
s = socket.create_connection(("127.0.0.1", port), timeout=10)
f = s.makefile("rw")
f.readline()
def call(cmd, **a):
    f.write(json.dumps({"execute": cmd, "arguments": a} if a else {"execute": cmd}) + "\n"); f.flush()
    while True:
        r = json.loads(f.readline())
        if "return" in r or "error" in r: return r
call("qmp_capabilities")

KEYMAP = {" ": "spc", "\n": "ret", "-": "minus", "/": "slash", ".": "dot", "_": ("shift", "minus"),
          "=": "equal", ":": ("shift", "semicolon"), ";": "semicolon", "'": "apostrophe",
          '"': ("shift", "apostrophe"), "|": ("shift", "backslash"), "&": ("shift", "7"),
          ">": ("shift", "dot"), "<": ("shift", "comma"), ",": "comma", "$": ("shift", "4"),
          "*": ("shift", "8"), "~": ("shift", "grave_accent"), "\t": "tab", "+": ("shift", "equal"),
          "(": ("shift", "9"), ")": ("shift", "0"), "!": ("shift", "1"), "#": ("shift", "3"),
          "\\": "backslash", "{": ("shift", "bracket_left"), "}": ("shift", "bracket_right"),
          "[": "bracket_left", "]": "bracket_right", "@": ("shift", "2"), "%": ("shift", "5")}
def send(keys):
    call("send-key", keys=[{"type": "qcode", "data": k} for k in keys]); time.sleep(0.04)

if op == "shot":
    ppm = os.environ.get("QMP_PPM", args[0] + ".ppm")  # sandboxed QEMU: bundle Data dir
    print(call("screendump", filename=os.path.abspath(ppm)))
    subprocess.check_call(["sips", "-s", "format", "png", ppm, "--out", args[0]], stdout=subprocess.DEVNULL)
    os.remove(ppm)
elif op == "keys":
    for combo in args: send(combo.split("-")); time.sleep(0.15)
elif op == "type":
    for ch in args[0]:
        k = KEYMAP.get(ch)
        if k is None: k = ("shift", ch.lower()) if ch.isupper() else ch
        send(list(k) if isinstance(k, tuple) else [k])
elif op == "click":  # click X Y [W H [left|right|double]]: screen pixels -> tablet 0..32767
    x, y = int(args[0]), int(args[1]); W, H = (int(args[2]), int(args[3])) if len(args) > 3 else (1280, 800)
    mode = args[4] if len(args) > 4 else "left"
    ax = lambda a, v: {"type": "abs", "data": {"axis": a, "value": v}}
    call("input-send-event", events=[ax("x", x * 32767 // (W - 1)), ax("y", y * 32767 // (H - 1))]); time.sleep(0.1)
    for _ in range(2 if mode == "double" else 1):
        for down in (True, False):
            call("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "right" if mode == "right" else "left"}}]); time.sleep(0.08)
elif op == "cmd":
    print(json.dumps(call(**json.loads(args[0]))))
