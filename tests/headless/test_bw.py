# The blackwall end-to-end: boots, the wall comes up, the slirp gateway is
# pinned, the dev posture engages, and the `bw` shell surface answers.
# (Trust escalation itself is covered by the host test tests/test_bw.c — there
# is no Wi-Fi in QEMU.)
# NOTE: okvm.wait_for returns True/False and does NOT raise — every wait is
# checked. This test once hardcoded True and "passed" while the wall was
# stuck at unknown tier (slirp MAC shape changed); don't regress that.
import sys, time
sys.path.insert(0, 'tests/headless')
from okvm import OkVM

results = []
def check(name, ok, info=""):
    results.append(ok)
    print(("PASS " if ok else "FAIL ") + name + (" | " + info if info else ""))

tag = sys.argv[1] if len(sys.argv) > 1 else "bwtest"
vm = OkVM(tag)
try:
    check("wall up at boot", vm.wait_for("[bw] wall up", timeout=40))

    check("slirp gateway pinned", vm.wait_for("[bw] gateway 10.0.2.2 at", timeout=30))

    time.sleep(1)
    vm.type_string("bw\n")
    check("dev posture in QEMU", vm.wait_for("blackwall: tier dev", timeout=30))

    vm.type_string("bw tiers\n")
    check("tiers empty on first boot", vm.wait_for("no networks known", timeout=20))

    vm.type_string("bw log\n")
    check("wall log answers", vm.wait_for("wall log:", timeout=20))

    vm.type_string("bw trust reset\n")
    check("trust reset answers", vm.wait_for("reset 0", timeout=20))

    time.sleep(2)
    log = vm.serial()
    check("no wall drops on sane slirp traffic", "drop:" not in log,
          "drops would mean the sanity gate is eating legit frames")

finally:
    vm.kill()

sys.exit(0 if all(results) else 1)
