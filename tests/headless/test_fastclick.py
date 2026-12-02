#!/usr/bin/env python3
"""Fast clicks: a press+release that lands entirely inside one main-loop poll
gap used to leave no polled edge — the click vanished (the tip sat on the
button, nothing happened; moving away and back "fixed" it; real panel
2026-12-02). The mouse IRQ now latches every button transition with its exact
position and the main loop replays them through the normal press/release logic.
Clicks okai's minimize caption button and the dock's taskbar restore with
~1 ms holds — durations the polled edge detection could miss.

    python3 tests/headless/test_fastclick.py
"""
import sys, os, time, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM

vm = OkVM("fastclick")
ok = True
try:
    vm.wait_for("[mem] heap", timeout=60)
    time.sleep(8)
    # QEMU under TCG sometimes stalls the guest at boot and the PS/2 queue
    # drops keystrokes: retry the launch once with a slower typing rate.
    vm.type_string("okai https://example.com/\n")
    if not vm.wait_for("https parse: count=", timeout=90):
        print("  retrying the okai launch (slow typing)")
        vm.type_string("okai https://example.com/\n", delay=0.09)
        if not vm.wait_for("https parse: count=", timeout=90):
            print("FAIL page load"); ok = False
    time.sleep(3)
    if not ok:
        vm.kill()
        print("FASTCLICK", "FAIL")
        sys.exit(1)

    def fast_click():
        """Press and release in ONE HMP write: QEMU executes both commands
        back-to-back, so the guest sees the transitions ~1 ms apart — well
        inside one main-loop poll gap. The socket must stay open long enough
        for both lines to execute."""
        vm.mon("mouse_button 1\nmouse_button 0", 0.3)

    def fast_click_closed(tx, ty, expect, tries=8, gain=4.8):
        """Closed loop: aim with bursts (correcting from the kernel-logged
        press position), then a fast click, until `expect` gains a match."""
        vm.premove(tx, ty)
        for _ in range(tries):
            before = len(re.findall(expect, vm.serial()))
            fast_click()
            time.sleep(1.0)
            if len(re.findall(expect, vm.serial())) > before:
                return True
            ps = vm.mse_presses()
            if not ps:
                vm.burst(0, 10)
                continue
            cx, cy = ps[-1]
            dx, dy = tx - cx, ty - cy
            if abs(dx) <= 3 and abs(dy) <= 3:
                continue
            vm.burst(max(-60, min(60, int(dx / gain))), max(-60, min(60, int(dy / gain))))
            for _ in range(5):
                vm.mon("mouse_move 0 0", 0.05)
            time.sleep(0.3)
        return False

    mx, my = vm.ui_center("min")
    got = fast_click_closed(mx, my, r"\[winfx\] minimize win=")
    print("fast minimize click:", "OK" if got else "FAIL")
    ok = ok and got

    # the dock's taskbar button restores the minimized window — also fast
    wid = int(re.findall(r"\[win\] (\d+) minimized", vm.serial())[-1])
    tb = vm.taskbar_rect(wid)
    if not tb:
        print("FAIL no taskbar button rect for win", wid); ok = False
    else:
        tx, ty = tb[0] + tb[2] // 2, tb[1] + tb[3] // 2
        got2 = fast_click_closed(tx, ty, r"\[winfx\] restore win=")
        print("fast taskbar restore click:", "OK" if got2 else "FAIL")
        ok = ok and got2
finally:
    vm.kill()
print("FASTCLICK", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
