#!/usr/bin/env python3
"""Deterministic black-flash probe: a local page whose input handler rebuilds a
suggestion list on every keystroke (like DuckDuckGo). No live-site variance.
Spams keys while sampling frames on a dedicated screendump monitor.

    python3 tests/headless/flash_local.py [--accel kvm] [--tag flashlocal]
"""
import argparse, os, re, socket, subprocess, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM, OUTDIR, PROJECT

FIXTURES = os.path.join(PROJECT, "tests", "web", "js")
PORT = 8133


def sig(px, w, h, box, step=32):
    x0, y0, x1, y1 = box
    x0 = max(0, x0); y0 = max(0, y0); x1 = min(w, x1); y1 = min(h, y1)
    out = []
    bx = (x1 - x0) // 4 or 1
    by = (y1 - y0) // 4 or 1
    for j in range(4):
        for i in range(4):
            sx0, sy0 = x0 + i * bx, y0 + j * by
            r = g = b = n = 0
            for y in range(sy0, sy0 + by, step):
                row = y * w * 3
                for x in range(sx0, sx0 + bx, step):
                    k = row + x * 3
                    r += px[k]; g += px[k+1]; b += px[k+2]; n += 1
            out.append((r//n, g//n, b//n) if n else (0, 0, 0))
    return tuple(out)


def diff(a, b):
    return sum(abs(x[0]-y[0]) + abs(x[1]-y[1]) + abs(x[2]-y[2]) for x, y in zip(a, b))


class DumpMon:
    def __init__(self, path): self.path = path; self.ppm = path + ".ppm"
    def dump(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(self.path); s.sendall(("screendump %s\n" % self.ppm).encode()); time.sleep(0.03); s.close()
        with open(self.ppm, "rb") as f: data = f.read()
        parts = data.split(b"\n", 3)
        w, h = map(int, parts[1].split())
        return w, h, parts[3]


def last_render(lines, kind):
    blocks, cur = [], []
    for s in lines:
        if "[okai] render tab=" in s:
            if cur: blocks.append(cur)
            cur = []
            continue
        m = re.search(kind, s)
        if m: cur.append(m)
    if cur: blocks.append(cur)
    return blocks[-1] if blocks else []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--accel", default="kvm")
    ap.add_argument("--tag", default="flashlocal")
    ap.add_argument("--keys", type=float, default=10.0)
    ap.add_argument("--secs", type=float, default=8.0)
    a = ap.parse_args()

    srv = subprocess.Popen([sys.executable, "-m", "http.server", str(PORT), "--directory", FIXTURES],
                           stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    tag = a.tag
    mon2 = os.path.join(OUTDIR, tag + "_dump.sock")
    try: os.unlink(mon2)
    except FileNotFoundError: pass
    if a.accel: os.environ["OKVM_ACCEL"] = a.accel
    os.environ["OKVM_EXTRA"] = "-monitor unix:%s,server,nowait" % mon2

    stop = threading.Event(); frames = []
    vm = OkVM(tag)
    try:
        for _ in range(60):
            if os.path.exists(mon2): break
            time.sleep(0.25)
        dm = DumpMon(mon2)

        def sampler():
            while not stop.is_set():
                try:
                    w, h, px = dm.dump()
                    frames.append((time.time(), sig(px, w, h, (6, 110, w - 6, h - 92))))
                except Exception:
                    pass

        if not vm.wait_for("[mem] heap", timeout=90):
            print("boot failed"); return
        time.sleep(8)
        url = "http://10.0.2.2:%d/ac_input.html" % PORT
        vm.type_string("okai " + url + "\n")
        vm.wait_for("parse: count=", timeout=60); time.sleep(3)

        fields = last_render(vm.serial().splitlines(),
                             r"\[okai\] field\[(\d+)\] x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) node=(\d+) btn=(\d)")
        inputs = [tuple(int(v) for v in f.groups()) for f in fields if f.group(7) == "0"]
        print("fields:", inputs[:2], flush=True)
        if not inputs:
            print("no input"); return
        f = max(inputs, key=lambda v: v[3])
        vm.click_at(f[1] + f[3] // 2, f[2] + f[4] // 2,
                    done=lambda lg: "[okai] focus input node=" in lg)
        time.sleep(0.4)

        th = threading.Thread(target=sampler, daemon=True); th.start()
        t0 = time.time()
        n = 0
        letters = "asdfjklqwertyuiop"
        nk0 = vm.serial().count("[okai] key ")
        while time.time() - t0 < a.secs:
            vm.type_string(letters[n % len(letters)], delay=0.02)
            n += 1
            time.sleep(max(0.0, 1.0 / a.keys - 0.02))
        time.sleep(0.5)
        stop.set(); th.join(3)
        print("keys delivered:", vm.serial().count("[okai] key ") - nk0, flush=True)
    finally:
        stop.set(); vm.kill(); srv.terminate()

    log = open(os.path.join(OUTDIR, tag + "_serial.log"), errors="replace").read()
    print("doc_h values:", sorted(set(re.findall(r"doc_h=(\d+)", log)), key=int))
    print("renders:", len(re.findall(r"render tab=0 doc_h", log)))
    print("full-surface (>1500Kpx):", len([m for m in re.findall(r"painted (\d+)Kpx", log) if int(m) > 1500]))
    flashes = []
    for i in range(1, len(frames)):
        d = diff(frames[i][1], frames[i-1][1])
        if d > 600: flashes.append((i, round(frames[i][0]-t0, 2), d))
    print("frames:", len(frames), "anomalous:", len(flashes))
    for fl in flashes[:30]: print("FLASH", fl)


if __name__ == "__main__":
    main()
