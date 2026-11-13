#!/usr/bin/env python3
"""Captcha widgets in the kernel browser (okai), online.

  1. captcha_turnstile.html: Cloudflare Turnstile api.js loads, turnstile.render()
     works with the always-passes test sitekey (1x00000000000000000000AA) and the
     token callback fires without interaction.
  2. captcha_recaptcha.html: Google's reCAPTCHA api.js loads, grecaptcha.render()
     works with the always-passes test sitekey (6LeIxAcTAAAAAJcZVRqyHh71UMIEGNQ_MXjiZKhI)
     and grecaptcha.execute() delivers a token.

Both widgets live in cross-origin <iframe>s created by script: the kernel browser's
frame slots must follow script-inserted iframes (frames_sync). PASS requires the
page's own RESULT ALLPASS on serial for both, with no faults.
"""
import sys, os, time, re, subprocess, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from okvm import OkVM, OUTDIR

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WWW = os.path.join(OUTDIR, "www-captcha")
os.makedirs(WWW, exist_ok=True)
shutil.copy(os.path.join(ROOT, "tests", "web", "js", "captcha_turnstile.html"), os.path.join(WWW, "captcha_turnstile.html"))
shutil.copy(os.path.join(ROOT, "tests", "web", "js", "captcha_recaptcha.html"), os.path.join(WWW, "captcha_recaptcha.html"))
shutil.copy(os.path.join(ROOT, "tests", "web", "js", "frame_shadow.html"), os.path.join(WWW, "frame_shadow.html"))
open(os.path.join(WWW, "index.html"), "w").write("<!doctype html><title>captcha test</title><p>fixture")

SRVLOG = os.path.join(OUTDIR, "www-captcha.log")
srvlog = open(SRVLOG, "w")
srv = subprocess.Popen([sys.executable, "-m", "http.server", "8001", "--directory", WWW],
                       stdout=srvlog, stderr=subprocess.STDOUT)
time.sleep(1)
results = []


def step(name, ok):
    results.append((name, bool(ok)))
    print(("PASS " if ok else "FAIL ") + name, flush=True)


tag = sys.argv[1] if len(sys.argv) > 1 else "captcha"
vm = OkVM(tag)
try:
    vm.wait_for("[mem] heap", timeout=40)
    time.sleep(10)

    # 0. the widget's DOM structure (iframe inside a closed-shadow-root host inside a
    #    detached wrapper, attached last) survives and the frame slot is created
    vm.type_string("okai http://10.0.2.2:8001/frame_shadow.html\n")
    ok = vm.wait_for(r"\[js\] SHADOWTEST", timeout=120)
    log = vm.serial()
    m = re.search(r"\[js\] SHADOWTEST (.*)", log)
    step("shadow-host iframe structure: " + (m.group(1)[:100] if m else "no result"),
         m and "qsa=1" in m.group(1) and "ce_conn=true" in m.group(1))
    if m and "qsa=1" not in m.group(1):
        print("    details:", m.group(1)[:220])
    step("shadow-host frame slot created", vm.wait_for(r"\[okai\] frame [0-9]+: http://10.0.2.2:8001/frame_shadow", timeout=60)
         or "frame_shadow" in vm.serial())
    time.sleep(2)

    # 1. Turnstile (loads fast; the challenge iframe answers on its own).
    #    The address bar is clicked explicitly: an <iframe> in the loaded page
    #    holds the keyboard focus, so the "g" address-bar shortcut is unsafe here.
    u = vm.ui_center("url")
    if u: vm.click_screen(u[0], u[1], r"\[okai\]", tries=1)
    vm.type_string("http://10.0.2.2:8001/captcha_turnstile.html\n")
    ok = vm.wait_for(r"\[js\] RESULT (ALLPASS|FAIL) TURNSTILE", timeout=180)
    log = vm.serial()
    m = re.search(r"\[js\] RESULT (\w+) TURNSTILE (.*)", log)
    step("turnstile render + token callback: " + (m.group(0)[:110] if m else "no result"),
         m and m.group(1) == "ALLPASS")
    if m and m.group(1) != "ALLPASS":
        print("    details:", m.group(2)[:220])

    # 2. reCAPTCHA v2 (heavier: api.js + anchor iframe + execute())
    time.sleep(2)
    u = vm.ui_center("url")
    if u: vm.click_screen(u[0], u[1], r"\[okai\]", tries=1)
    vm.type_string("http://10.0.2.2:8001/captcha_recaptcha.html\n")
    ok = vm.wait_for(r"\[js\] RESULT (ALLPASS|FAIL) RECAPTCHA", timeout=240)
    log = vm.serial()
    m = re.search(r"\[js\] RESULT (\w+) RECAPTCHA (.*)", log)
    step("recaptcha render + execute token: " + (m.group(0)[:110] if m else "no result"),
         m and m.group(1) == "ALLPASS")
    if m and m.group(1) != "ALLPASS":
        print("    details:", m.group(2)[:220])

    log = vm.serial()
    step("no kernel faults during the captcha runs",
         not any(k in log for k in ("PAGE FAULT", "kernel panic", "bad or double free", "kmalloc FAIL", "allocator:")))
finally:
    srv.terminate()
    vm.kill()

failed = [n for n, okk in results if not okk]
print("CAPTCHA TEST: " + ("PASS" if not failed else "FAIL " + ", ".join(failed)), flush=True)
sys.exit(0 if not failed else 1)
