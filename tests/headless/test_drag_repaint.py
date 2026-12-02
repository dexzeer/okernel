#!/usr/bin/env python3
"""Dragging a pixel-surface window (the terminal) while the file manager is active.


The dragged window is a pixel-surface window that repaints itself on focus /

hover changes. While it was dirty, the drag path used to skip the blit and

only move the window coordinates, leaving the dragged window unpainted at

its new position and its old pixels on screen. Capture while the button is

still held, so the release-time repair cannot hide it.


    python3 tests/headless/test_drag_repaint.py

"""
import sys, os, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM, OUTDIR
from PIL import Image

results = []
def check(ok, name, info=""):
    results.append(bool(ok))
    print(f"    {'PASS' if ok else 'FAIL'}  {name}  {info}", flush=True)

def to(vm, x, y):
    # Park in the top-left corner first: relative HMP moves are 1:1, and the

    # corner clamp removes any accumulated drift from earlier tests/clicks.
    for _ in range(30):
        vm.mon("mouse_move -160 -160", 0.02)
    for _ in range(x // 120):
        vm.mon("mouse_move 120 0", 0.02)
    for _ in range(x % 120):
        vm.mon("mouse_move 1 0", 0.01)
    for _ in range(y // 120):
        vm.mon("mouse_move 0 120", 0.02)
    for _ in range(y % 120):
        vm.mon("mouse_move 0 1", 0.01)
    time.sleep(0.25)

def grab(vm, name):
    w, h, px = vm.dump(os.path.join(OUTDIR, name + ".ppm"))
    im = Image.frombytes("RGB", (w, h), px[:w * h * 3])
    im.save(os.path.join(OUTDIR, name + ".png"))
    return im

# The focused title bar is drawn in HDR_BG (0x2E2E33). Match that exact colour so
# the check does not depend on how dark the wallpaper behind the slice happens to be.
HDR = (0x2E, 0x2E, 0x33)

def hdr_fraction(im, box):
    c = im.crop(box)
    vals = list(c.getdata())
    return sum(1 for p in vals if abs(p[0]-HDR[0]) <= 4 and abs(p[1]-HDR[1]) <= 4 and abs(p[2]-HDR[2]) <= 4) / len(vals)

vm = OkVM("dragrepaint")
try:
    check(vm.wait_for("[mem] heap", timeout=60), "desktop boots")
    time.sleep(8)
    vm.type_string("files\n")
    check(vm.wait_for("[files] open win=", timeout=15), "file manager opens")
    time.sleep(2)

    # The file manager opens centered: x=(1920-980)/2=470, y=(1080-84-680)/2=158,
    # 980x680. Its dark title bar spans y 160..200; drag it by the left of the bar
    # (clear of the close/minimize buttons on the right) and move it +300 px.
    old_box = (700, 168, 790, 188)     # title bar slice at the start position
    new_box = (1000, 168, 1090, 188)   # +300 px after the drag
    before = grab(vm, "dragrepaint_before")
    old_before = hdr_fraction(before, old_box)

    to(vm, 700, 178)                   # file-manager title bar
    vm.mon("mouse_button 1", 0.25)
    for _ in range(30):
        vm.mon("mouse_move 10 0", 0.04)
    mid = grab(vm, "dragrepaint_mid")  # button still held
    old_mid = hdr_fraction(mid, old_box)
    new_mid = hdr_fraction(mid, new_box)
    vm.mon("mouse_button 0", 0.25)
    time.sleep(0.8)
    end = grab(vm, "dragrepaint_end")

    check(old_before > 0.6, "title bar starts in the old slice", f"{old_before:.2f}")
    check(old_mid < 0.2, "old slice is cleared while dragging", f"{old_mid:.2f}")
    check(new_mid > 0.6, "dragged window is painted at its new position", f"{new_mid:.2f}")
    check(hdr_fraction(end, new_box) > 0.6, "window stays painted after release",
          f"{hdr_fraction(end, new_box):.2f}")
finally:
    vm.kill()

faults = [l for l in vm.serial().splitlines()
          if "PAGE FAULT" in l.upper() or "[ISR] Exception" in l or "kmalloc FAIL" in l]
check(not faults, "no faults", str(faults[:3]))
ok = all(results)
print("DRAG_REPAINT", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)