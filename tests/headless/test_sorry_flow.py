"""Google's /sorry captcha end-to-end through the WebKit bridge (owner request,
2026-11-29): a flagged search lands on /sorry, the kernel asks the bridge, the
bridge's WebKitGTK loads the same page, CLICKS the v2 checkbox and mints a
token, the kernel delivers it into g-recaptcha-response and fires the page's
own submitCallback, whose form POST Google verifies (302 to the results URL).

Needs the bridge running on the host (build-host/webkitbridge.py, port 8011) —
skips if it is not — and online Google; it FAILS while Google rate-limits the
whole IP (429 variants show no widget and the kernel never asks).
"""
import sys, os, time, re
sys.path.insert(0, 'tests/headless')
from okvm import OkVM

# skip unless the bridge is reachable (127.0.0.1:8011 /health)
import socket
try:
    s = socket.create_connection(('127.0.0.1', 8011), timeout=2)
    s.sendall(b"GET /health HTTP/1.0\r\n\r\n")
    s.recv(64); s.close()
    print("bridge: up")
except Exception:
    print("SKIP: bridge not running (build-host/webkitbridge.py)")
    sys.exit(0)

vm = OkVM("sorryflow")
vm.wait_for("[mem] heap", timeout=40)
time.sleep(10)
vm.type_string("okai https://www.google.com/\n")
loaded = vm.wait_for("parse: count=", timeout=150, fail_pats=["[okai] error page:"])
time.sleep(6)

# proven interaction from test_google_search.py
fs = []
for line in vm.serial().splitlines():
    m = re.search(r"\[okai\] field\[\d+\] x=(\d+) y=(-?\d+) w=(\d+) h=(\d+) node=(\d+) btn=(\d)", line)
    if m:
        fs.append(tuple(int(v) for v in m.groups()))
inputs = [f for f in fs if f[5] == 0]
print(f"loaded={loaded} inputs={len(inputs)}")
focused = False
if inputs:
    x, y, w, h, node, _ = max(inputs, key=lambda f: f[2])
    vm.click_at(x + min(w // 2, 120), y + h // 2, done=lambda lg: "[okai] focus input node=" in lg)
    focused = "[okai] focus input node=" in vm.serial()
print("focus:", focused)
vm.type_string("okernel")
time.sleep(2)
vm.type_string("\n")
submitted = vm.wait_for("submit form ->", timeout=15)
time.sleep(5)
sorry = "google.com/sorry" in vm.serial()
print("sorry page:", sorry)
if not sorry:
    vm.dump(path=os.path.expanduser("~/okvm/sorry_final.ppm"))
    vm.kill()
    print("SORRY_FLOW FAIL (no captcha shown)")
    sys.exit(1)

# the captcha page is up; the kernel asks the bridge; wait for solve + submit + results
end = time.time() + 300
final = False
while time.time() < end:
    time.sleep(10)
    s = vm.serial()
    if "[turnstile] token delivered" in s:
        print("TOKEN DELIVERED")
    posts = re.findall(r"\[okai\] submit form -> (\S+)", s)
    if len(posts) >= 2:
        print("FORM SUBMITTED:", posts[-1][:110])
    urls = re.findall(r"\[okai\] navigate (\S+)", s)
    if urls and "/search" in urls[-1] and "/sorry/" not in urls[-1]:
        print("BACK ON RESULTS:", urls[-1][:110])
        final = True
        break
print("final:", final)
time.sleep(12)
vm.dump(path=os.path.expanduser("~/okvm/sorry_final.ppm"))
vm.kill()
print("SORRY_FLOW", "PASS" if final else "FAIL")
sys.exit(0 if final else 1)
