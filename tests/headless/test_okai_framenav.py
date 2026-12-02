#!/usr/bin/env python3
"""A same-origin iframe navigating its parent (DDG's /post3.html route): parent.location.href from the child
must resolve to the parent tab, load the target document and leave the browser alive. Fixtures are in
tests/web/captcha/frames/pm_*."""
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PORT = 8004
BASE = "http://10.0.2.2:%d" % PORT
srv = subprocess.Popen([sys.executable, "-m", "http.server", str(PORT), "--directory",
                        os.path.join(ROOT, "tests", "web", "captcha", "frames")],
                       stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
time.sleep(1)
results = []


def step(name, ok):
    results.append(bool(ok))
    print(("PASS " if ok else "FAIL ") + name, flush=True)


vm = None
try:
    vm = OkVM("okaiframenav")
    vm.wait_for("[mem] heap", timeout=60)
    time.sleep(8)
    vm.type_string("okai " + BASE + "/pm_parent_nav.html\n")
    step("parent parsed", vm.wait_for("parse: count=", timeout=60))
    step("child navigated the parent tab",
         vm.wait_for("[okai] frame navigation -> " + BASE + "/pm_nav_target.html", timeout=30))
    step("target document ran", vm.wait_for("PAGENAV target loaded", timeout=30))
    log = vm.serial()
    bad = [l for l in log.splitlines() if "Exception " in l or "kernel panic" in l.lower() or "PAGE FAULT" in l.upper()]
    step("no faults", not bad)
    print("RESULT:", "PASS" if all(results) else "FAIL")
finally:
    if vm:
        vm.kill()
    srv.terminate()
sys.exit(0 if all(results) else 1)

