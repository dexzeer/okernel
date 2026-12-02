#!/usr/bin/env python3
"""Dock + window focus regressions for the three-app Okapi desktop.

    python3 tests/headless/test_desktop_ui.py

Covers: the centred terminal/browser/files dock, its time-gated hover
breathing (and that it settles back), each launcher, click-to-focus through
overlapping windows, and a window dragged under the floating dock.
"""
import sys, os, time, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM, OUTDIR
from PIL import Image

results = []
def check(ok, name, info=""):
    results.append(bool(ok))
    print(f"    {'PASS' if ok else 'FAIL'}  {name}  {info}", flush=True)

def shot(vm, name):
    w, h, px = vm.dump(os.path.join(OUTDIR, f"dui_{name}.ppm"))
    im = Image.frombytes("RGB", (w, h), px[:w * h * 3])
    im.save(os.path.join(OUTDIR, f"dui_{name}.png"))
    return im

def app_widths(vm, app, mark):
    pat = re.compile(r"\[taskbar\] app=%d name=\S+ \d+,\d+,(\d+),\d+" % app)
    return [int(m.group(1)) for l in vm.serial().splitlines()[mark:]
            for m in [pat.search(l)] if m]

def app_icons(vm, app, mark):
    pat = re.compile(r"\[taskbar\] icon=%d size=(\d+)" % app)
    return [int(m.group(1)) for l in vm.serial().splitlines()[mark:]
            for m in [pat.search(l)] if m]

vm = OkVM("dui")
try:
    check(vm.wait_for("[mem] heap", timeout=60), "desktop boots")
    time.sleep(8)
    log = vm.serial()
    check("[taskbar] layout n=3" in log, "three-app dock laid out")
    check("[taskbar] layout n=" in log and "[taskbar] start" not in log,
          "no old launcher button")

    # -- hover breathing: expand on entry, settle shut on leave --------------
    base = vm.taskbar_app_rect(0)
    check(base is not None and base[2] == 96, "terminal slot is closed at rest", str(base))
    mark = len(vm.serial().splitlines())
    vm.premove(base[0] + base[2] // 2, base[1] + base[3] // 2)
    time.sleep(1.0)
    opened = app_widths(vm, 0, mark)
    icons_open = app_icons(vm, 0, mark)
    check(len(opened) >= 6 and all(w == 96 for w in opened),
          "hover keeps every dock slot fixed and centred", str(opened))
    check(len(icons_open) >= 6 and icons_open[-1] == 52,
          "hover grows the terminal icon over several frames", str(icons_open))
    check(all(a <= b for a, b in zip(icons_open, icons_open[1:])),
          "icon growth is monotonic (no flicker)")
    mark = len(vm.serial().splitlines())
    vm.burst(0, -100, 5)
    time.sleep(1.0)
    closed = app_widths(vm, 0, mark)
    icons_closed = app_icons(vm, 0, mark)
    check(len(closed) >= 6 and all(w == 96 for w in closed),
          "slots stay put after leaving", str(closed))
    check(len(icons_closed) >= 6 and icons_closed[-1] == 42,
          "leaving settles the icon back to 42 px", str(icons_closed))
    check(all(a >= b for a, b in zip(icons_closed, icons_closed[1:])),
          "icon collapse is monotonic (no flicker)")

    # -- dock focus: type only reaches the shell when the terminal is on top --
    before = vm.serial().count("[gfx] verify")
    tb = vm.taskbar_app_rect(0)
    vm.click_screen(tb[0] + tb[2] // 2, tb[1] + tb[3] // 2, r"\[dock\] click app=0")
    vm.type_string("gfxcheck\n")
    check(vm.wait_for("[gfx] verify", timeout=15) and
          vm.serial().count("[gfx] verify") > before,
          "terminal dock click focuses the shell")

    # -- windows may slide under the dock: it is an overlay, not a work area --
    # Drag the terminal down until the bottom of the screen clamps it. The
    # window must still be visible across the old dock-band rows, and the dock
    # itself must remain painted on top of it.
    pressed = None
    for attempt in range(4):
        if attempt == 0:
            vm.premove(80, 145)
        vm.mon("mouse_button 1", 0.25)
        pressed = vm.mse_presses()[-1] if vm.mse_presses() else None
        if pressed and 130 <= pressed[1] <= 154:
            break
        vm.mon("mouse_button 0", 0.3)       # missed the titlebar: correct
        if pressed:
            vm.burst(0, -5 if pressed[1] > 154 else 5, 3)
        time.sleep(0.2)
    check(pressed is not None and 130 <= pressed[1] <= 154,
          "grabbed the terminal titlebar", str(pressed))
    vm.burst(0, 40, 10)
    time.sleep(0.4)
    vm.mon("mouse_button 0", 0.35)
    time.sleep(1.0)
    im = shot(vm, "under_dock")
    # x=300 is left of the floating dock, inside the dragged terminal.
    under = im.getpixel((300, 1050))
    check(sum(under) < 60, "window stays visible under the dock band", str(under))
    slot = vm.taskbar_app_rect(1)
    # A plate pixel: dark slate when the dock is painted, terminal-black if the
    # overlay is missing, wallpaper-white if the old banner came back.
    top = im.getpixel((slot[0] + 4, slot[1] + 4))
    check(60 < sum(top) < 200, "dock remains painted above the window", str(top))

    # -- browser launch -------------------------------------------------------
    tb = vm.taskbar_app_rect(1)
    vm.click_screen(tb[0] + tb[2] // 2, tb[1] + tb[3] // 2, r"\[dock\] click app=1")
    check(vm.wait_for("home rendered", timeout=40), "browser dock click launches okai")

    # -- files launch ---------------------------------------------------------
    tb = vm.taskbar_app_rect(2)
    vm.click_screen(tb[0] + tb[2] // 2, tb[1] + tb[3] // 2, r"\[dock\] click app=2")
    check(vm.wait_for("[files] open win=", timeout=15), "files dock click opens the file manager")
    time.sleep(0.8)

    # -- clicking the terminal through the overlapping windows refocuses it ---
    before = vm.serial().count("[gfx] verify")
    tb = vm.taskbar_app_rect(0)
    vm.click_screen(tb[0] + tb[2] // 2, tb[1] + tb[3] // 2, r"\[dock\] click app=0")
    vm.type_string("gfxcheck\n")
    check(vm.wait_for("[gfx] verify", timeout=15) and
          vm.serial().count("[gfx] verify") > before,
          "terminal dock click raises it above the browser/files")

    shot(vm, "final")
finally:
    vm.kill()

faults = [l for l in vm.serial().splitlines()
          if "PAGE FAULT" in l.upper() or "[ISR] Exception" in l or "kmalloc FAIL" in l]
check(not faults, "no faults", str(faults[:3]))
ok = all(results)
print("DESKTOP_UI", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
