import sys, os, time, re
sys.path.insert(0, "tests/headless")
from okvm import OkVM

ok = True
vm = OkVM("fcprobe")
try:
    vm.wait_for("[mem] heap", timeout=60)
    time.sleep(8)
    vm.type_string("okai https://example.com/\n")
    ok &= bool(vm.wait_for("https parse: count=", timeout=90))
    time.sleep(3)

    def fast_click_closed(name, expect, tries=8, gain=4.8):
        """Closed loop: re-read the button's geometry every attempt (the
        layout follows the window state), aim with bursts correcting from the
        kernel-logged press, then a ~1 ms hold (both transitions in one HMP
        write)."""
        for _ in range(tries):
            r = vm.ui_rect(name)
            if not r:
                time.sleep(1); continue
            tx, ty = r[0] + r[2] // 2, r[1] + r[3] // 2
            vm.premove(tx, ty)
            before = len(re.findall(expect, vm.serial()))
            vm.mon("mouse_button 1\nmouse_button 0", 0.3)
            time.sleep(1.2)
            if len(re.findall(expect, vm.serial())) > before:
                return True
            ps = vm.mse_presses()
            if ps:
                cx, cy = ps[-1]
                dx, dy = tx - cx, ty - cy
                if abs(dx) > 3 or abs(dy) > 3:
                    vm.burst(max(-60, min(60, int(dx / gain))), max(-60, min(60, int(dy / gain))))
                    for _ in range(5):
                        vm.mon("mouse_move 0 0", 0.05)
                    time.sleep(0.3)
        return False

    got = fast_click_closed("min", r"\[winfx\] minimize win=")
    print("fast minimize click:", "OK" if got else "FAIL")
    ok &= got

    wid = int(re.findall(r"\[win\] (\d+) minimized", vm.serial())[-1])
    tb = vm.taskbar_rect(wid)
    if tb:
        tx, ty = tb[0] + tb[2] // 2, tb[1] + tb[3] // 2
        gain = 4.8
        vm.premove(tx, ty)
        got2 = False
        for _ in range(6):
            before = len(re.findall(r"\[winfx\] restore win=", vm.serial()))
            vm.mon("mouse_button 1\nmouse_button 0", 0.3)
            time.sleep(1.2)
            if len(re.findall(r"\[winfx\] restore win=", vm.serial())) > before:
                got2 = True
                break
            ps = vm.mse_presses()
            if ps:
                cx, cy = ps[-1]
                dx, dy = tx - cx, ty - cy
                if abs(dx) > 3 or abs(dy) > 3:
                    vm.burst(max(-60, min(60, int(dx / gain))), max(-60, min(60, int(dy / gain))))
                    for _ in range(5):
                        vm.mon("mouse_move 0 0", 0.05)
                    time.sleep(0.3)
        print("fast taskbar restore click:", "OK" if got2 else "FAIL")
        ok &= got2
    else:
        print("no taskbar rect for win", wid); ok = False

    # cursor off with a hardware cursor active: the state machine must fall
    # back to the software sprite without faulting (the 2026-12-02 panic)
    n = len(re.findall(r"\[ISR\]|PAGE FAULT", vm.serial()))
    # the restored okai has focus: raise the terminal through its dock button
    tbr = vm.taskbar_rect(0)
    if tbr:
        vm.premove(tbr[0] + tbr[2] // 2, tbr[1] + tbr[3] // 2)
        vm.mon("mouse_button 1", 0.15)
        vm.mon("mouse_button 0", 0.3)
        time.sleep(1.0)
    vm.type_string("gpu cursor off\n", delay=0.03)
    time.sleep(2.5)
    vm.type_string("echo still-alive\n", delay=0.03)
    alive = bool(vm.wait_for(r"\[sh\] exec: echo", timeout=6))
    faults = len(re.findall(r"\[ISR\]|PAGE FAULT", vm.serial()))
    print("cursor off: faults %d -> %d, shell alive %s" % (n, faults, alive))
    ok &= (faults == n and alive)
finally:
    vm.kill()
print("FCPROBE", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
