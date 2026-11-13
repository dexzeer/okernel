#!/usr/bin/env python3
"""DuckDuckGo search in the kernel browser (online): the page that used to crash
the ojs GC within seconds (gc_wb bogus holder in the regexp cache) now loads fully.
PASS = the page parses + scripts run with no faults and no realm aborts."""
import sys, os, time, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM

results = []


def step(name, ok):
    results.append((name, bool(ok)))
    print(("PASS " if ok else "FAIL ") + name, flush=True)


tag = sys.argv[1] if len(sys.argv) > 1 else "ddg"
vm = OkVM(tag)
try:
    vm.wait_for("[mem] heap", timeout=40)
    time.sleep(15)
    vm.type_string("okai https://duckduckgo.com/?q=okernel\n")
    step("page parsed", vm.wait_for(r"parse: count=[0-9]+", timeout=180))
    log = vm.serial()
    step("DDG page loaded (title or results)", vm.wait_for(r"load event: scripts=[0-9]+ ran=[0-9]+", timeout=180))
    time.sleep(20)   # scripts + GC cycles
    log = vm.serial()
    # a script interrupted by the kernel's time budget is benign (TCG is slow);
    # anything else is not
    errs = re.findall(r"\[js\] error: (.*)", log)
    hard = [e for e in errs if "time budget" not in e and "interrupted" not in e]
    step("scripts ran without hard errors: " + (hard[0][:80] if hard else "ok"), not hard)
    step("no realm aborts / segfaults", "realm abort" not in log and "SEGV" not in log and "kernel panic" not in log)
    step("no allocator failures", "allocator" not in log and "out of memory" not in log)
finally:
    vm.kill()

failed = [n for n, ok in results if not ok]
print("DDG TEST: " + ("PASS" if not failed else "FAIL " + ", ".join(failed)), flush=True)
sys.exit(0 if not failed else 1)
