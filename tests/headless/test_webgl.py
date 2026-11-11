#!/usr/bin/env python3
"""WebGL 2 smoke test in the kernel browser (okai), offline: local fixture server.

Boots the desktop, opens tests/web/js/webgl_basic.html through okai and waits for
"[js] RESULT ALLPASS" — shader compile (#version 300 es), program link, matrix uniform,
attribute fetch, draw, readPixels and the pixel asserts on the interpolated triangle.
PASS requires the RESULT line and no faults / allocator errors / realm aborts.
"""
import sys, os, time, re, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM, OUTDIR

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WWW = os.path.join(OUTDIR, "www-webgl")
os.makedirs(WWW, exist_ok=True)
for f in ("webgl_basic.html",):
    src = os.path.join(ROOT, "tests", "web", "js", f)
    open(os.path.join(WWW, f), "wb").write(open(src, "rb").read())

SRVLOG = os.path.join(OUTDIR, "www-webgl.log")
srvlog = open(SRVLOG, "w")
srv = subprocess.Popen([sys.executable, "-m", "http.server", "8002", "--directory", WWW],
                       stdout=srvlog, stderr=subprocess.STDOUT)
time.sleep(1)

tag = sys.argv[1] if len(sys.argv) > 1 else "webgl"
vm = OkVM(tag)
ok = False
try:
    vm.wait_for("[mem] heap", timeout=40)
    time.sleep(10)
    vm.type_string("okai http://10.0.2.2:8002/webgl_basic.html\n")
    ok = False
    for _ in range(100):
        time.sleep(3)
        if re.search(r"\[js\] RESULT ALLPASS", vm.serial()):
            ok = True
            break
    log = vm.serial()
    m = re.search(r"\[js\] WEBGL ([^\r\n]*)", log)
    print("webgl line:", m.group(0)[:220] if m else "none")
    for pat in ("kernel fault", "allocator", "realm abort"):
        if re.search(pat, log, re.I):
            print("FAIL: kernel log has", pat)
            ok = False
finally:
    vm.kill()
    srv.terminate()
print("test_webgl(kernel): " + ("PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
