#!/usr/bin/env python3
"""DuckDuckGo result link end to end: type a query, click the Wikipedia result, and verify that the
post3.html frame route reaches the target. This is the regression for the user report that result
links did not activate (and that the browser could flash black while the route rendered)."""
import os, re, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM

results = []


def step(name, ok):
    results.append(bool(ok))
    print(("PASS " if ok else "FAIL ") + name, flush=True)


def last_render(lines, kind):
    """The last non-empty block of regions between '[okai] render tab=' lines."""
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


vm = None
try:
    vm = OkVM("ddgclick")
    vm.wait_for("[mem] heap", timeout=60)
    time.sleep(8)
    vm.type_string("okai https://duckduckgo.com/\n")
    step("home parsed", vm.wait_for("parse: count=", timeout=120))
    time.sleep(10)
    fields = last_render(vm.serial().splitlines(),
                         r"\[okai\] field\[(\d+)\] x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) node=(\d+) btn=(\d)")
    inputs = [tuple(int(v) for v in f.groups()) for f in fields if f.group(7) == "0"]
    step("search box rendered", bool(inputs))
    if not inputs: raise SystemExit(1)
    f = max(inputs, key=lambda v: v[3])
    vm.click_at(f[1] + f[3] // 2, f[2] + f[4] // 2,
                done=lambda lg: "[okai] focus input node=" in lg)
    time.sleep(0.5)
    vm.type_string("linux kernel", delay=0.08)
    time.sleep(0.8)
    vm.type_string("\n")
    step("results submitted", vm.wait_for("parse: count=", timeout=30))
    time.sleep(12)
    links = last_render(vm.serial().splitlines(),
                        r"\[okai\] link\[\d+\] x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) href=(\S+)")
    wiki = [tuple(int(v) for v in m.groups()[:4]) + (m.group(5),) for m in links
            if "en.wikipedia.org/wiki/Linux_kernel" in m.group(5) and int(m.group(3)) >= 80]
    step("Wikipedia result rendered", bool(wiki))
    if not wiki: raise SystemExit(1)
    x, y, w, h, href = wiki[0]
    before = vm.serial().count("[okai] LINK HIT")
    vm.click_at(x + min(w // 2, 24), y + h // 2, max_iters=10,
                done=lambda lg: "script navigation -> https://en.wikipedia.org/wiki/Linux_kernel" in lg)
    step("result click activated a navigation",
         vm.wait_for("script navigation -> https://en.wikipedia.org/wiki/Linux_kernel", timeout=30))
    time.sleep(2)
    log = vm.serial()
    # Real fault markers only: DDG's autocomplete suggestions legitimately contain
    # the literal phrase "kernel panic" ("phrase":"linux kernel panic"), so match the
    # kernel's own crash lines, never a bare substring anywhere in the page data.
    bad = [s for s in log.splitlines()
           if "[ISR] Exception" in s or "PAGE FAULT" in s.upper() or "triple fault" in s.lower()
           or "DEAD layout" in s or "[paint] MISMATCH" in s or s.startswith("KERNEL:" )]
    step("no faults after navigation", not bad)
    print("RESULT:", "PASS" if all(results) else "FAIL")
finally:
    if vm:
        vm.kill()
sys.exit(0 if all(results) else 1)

