#!/usr/bin/env python3
"""Run web-platform-tests CSS suites through the host engine (build-host/wbrowse).

Each testharness-based *.html test loads in wbrowse with a completion-callback
snippet (tests/web/wpt/report.js, via WB_EVAL) that logs every test result to the
console; the runner kills the browser when it sees WPT-DONE (sync tests finish in
~1-2 s), parses the results, and writes a baseline file.

Usage: python3 tests/web/wpt/run_th.py <suite-dir>... [--out FILE] [--jobs N]
Expects ~/wpt/wpt (sparse WPT checkout) and the repo's build-host/wbrowse.
"""
import sys, os, time, argparse, subprocess, threading, signal
from http.server import HTTPServer, SimpleHTTPRequestHandler

HOME = os.path.expanduser("~")
WPT_ROOT = os.path.join(HOME, "wpt", "wpt")
WORK = os.path.join(HOME, "wpt")          # /tmp is aggressively cleaned on this host
OK = os.environ.get("OKAI_REPO", "/mnt/d/projects/okernel")
WB = os.path.join(OK, "build-host", "wbrowse")
PORT = 8017

def find_tests(suite):
    out = []
    for root, _, files in os.walk(os.path.join(WPT_ROOT, suite)):
        for f in sorted(files):
            if not f.endswith(".html"):
                continue
            p = os.path.join(root, f)
            try:
                with open(p, encoding="utf-8", errors="replace") as fh:
                    head = fh.read(4096)
                if "testharness.js" in head:
                    out.append(os.path.relpath(p, WPT_ROOT))
            except OSError:
                pass
    return out

def run_one(url, wait_ms, out_ppm):
    env = dict(os.environ)
    env["WB_EVAL_WAIT"] = str(wait_ms)
    env["OJS_NOBUDGET"] = "1"
    p = subprocess.Popen([WB, url, "400", "300", out_ppm, "8"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         env=env, text=True, errors="replace")
    results, seen = [], set()
    def killer():
        deadline = time.time() + wait_ms / 1000.0 + 25
        while time.time() < deadline and p.poll() is None:
            time.sleep(0.2)
        if p.poll() is None:
            p.send_signal(signal.SIGKILL)
    t = threading.Thread(target=killer, daemon=True)
    t.start()
    for line in p.stdout:
        line = line.rstrip("\n")
        if line.startswith("[js] "):
            line = line[5:]           # console lines carry the realm prefix
        if line.startswith("WPT ") and " | " in line:
            name = line.split(" | ", 1)[1]
            if name not in seen:
                seen.add(name)
                results.append(line)
        if line.startswith("WPT-DONE") or line.startswith("WB "):
            break
    if p.poll() is None:
        p.kill()
    p.wait()
    return results

def classify(results):
    if not results:
        return "NORUN"
    st = [r.split()[1] for r in results if r.startswith("WPT ") and len(r.split()) > 1]
    if not st:
        return "NORUN"
    if any(s == "FAIL" for s in st):
        return "FAIL"
    if any(s == "TIMEOUT" for s in st):
        return "TIMEOUT"
    if any(s == "NOTRUN" for s in st):
        return "NOTRUN"
    return "PASS"

def worker(wid, base_url_port, jobs, wait_ms, results):
    srv = HTTPServer(("127.0.0.1", base_url_port + wid), WPT_HANDLER)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    for suite, rel in jobs:
        res = run_one("http://127.0.0.1:%d/%s" % (base_url_port + wid, rel), wait_ms,
                      os.path.join(WORK, "out%d.ppm" % wid))
        results.append((suite, rel, res))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("suites", nargs="+")
    ap.add_argument("--out", default=None)
    ap.add_argument("--wait", type=int, default=4000, help="kill delay ms per test")
    ap.add_argument("--limit", type=int, default=0, help="run at most N tests per suite")
    ap.add_argument("--jobs", type=int, default=6, help="parallel browsers")
    args = ap.parse_args()
    # serve the wrapped testharness: the real one + a reporter suffix, so result
    # callbacks register before any test runs (no snippet-timing dependency)
    th = os.path.join(WPT_ROOT, "resources", "testharness.js")
    suffix = os.path.join(OK, "tests", "web", "wpt", "report_th_suffix.js")
    global WPT_WRAPPED
    WPT_WRAPPED = os.path.join(WORK, "wrapped_testharness.js")
    with open(th, encoding="utf-8") as f:
        body = f.read()
    with open(suffix, encoding="utf-8") as f:
        body += "\n" + f.read()
    with open(WPT_WRAPPED, "w", encoding="utf-8") as f:
        f.write(body)
    class WptHandler(SimpleHTTPRequestHandler):
        def translate_path(self, path):
            if path.split("?")[0] == "/resources/testharness.js":
                return WPT_WRAPPED
            return SimpleHTTPRequestHandler.translate_path(self, path)
        def log_message(self, *a):
            pass
    globals()["WPT_HANDLER"] = WptHandler
    os.chdir(WPT_ROOT)
    out = open(args.out, "w") if args.out else sys.stdout
    tally = {}
    jobs = []
    for suite in args.suites:
        tests = find_tests(suite)
        out.write("# suite %s: %d tests\n" % (suite, len(tests)))
        for i, rel in enumerate(tests):
            if args.limit and i >= args.limit:
                break
            jobs.append((suite, rel))
    n = max(1, min(args.jobs, len(jobs)))
    per = [[] for _ in range(n)]
    for i, j in enumerate(jobs):
        per[i % n].append(j)
    results = []
    threads = []
    for w in range(n):
        t = threading.Thread(target=worker, args=(w, PORT, per[w], args.wait, results))
        t.start()
        threads.append(t)
    for t in threads:
        t.join()
    for suite in args.suites:
        tally = {}
        for (s, rel, res) in sorted(results, key=lambda x: x[1]):
            if s != suite:
                continue
            verdict = classify(res)
            tally[verdict] = tally.get(verdict, 0) + 1
            out.write("%s %s\n" % (verdict, rel))
            for r in res:
                if r.startswith("WPT FAIL") or r.startswith("WPT TIMEOUT"):
                    out.write("    " + r[4:] + "\n")
        out.flush()
        out.write("# %s summary: %s\n" % (suite, {k: v for k, v in sorted(tally.items())}))
    if out is not sys.stdout:
        out.close()

if __name__ == "__main__":
    main()
