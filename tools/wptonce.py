import os, re, subprocess, sys
import importlib.util

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WPT = os.path.expanduser("~/wpt")
sys.path.insert(0, REPO)
spec = importlib.util.spec_from_file_location("ppmdiff", os.path.join(REPO, "tools", "ppmdiff.py"))
ppmdiff = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ppmdiff)

def refs(path):
    txt = open(path, encoding="utf-8", errors="replace").read(262144)
    out = []
    for m in re.finditer(r'<link[^>]+rel="?match"?[^>]*>', txt, re.I):
        h = re.search(r'href="([^"]+)"', m.group(0))
        if h:
            out.append(h.group(1))
    return out

def render(rel, out):
    env = dict(os.environ, WB_QUIET="1")
    subprocess.run([os.path.join(REPO, "build-host", "wbrowse"), os.path.join(WPT, "css", rel),
                    "800", "600", out, "2.5"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)

for rel in sys.argv[1:]:
    tp = os.path.join(WPT, "css", rel)
    rs = refs(tp)
    if not rs:
        print(rel, "no match ref")
        continue
    r = os.path.normpath(os.path.join(os.path.dirname(rel), rs[0]))
    render(rel, "/tmp/_a.ppm")
    render(r, "/tmp/_b.ppm")
    w, h, a = ppmdiff.read_ppm("/tmp/_a.ppm")
    w2, h2, b = ppmdiff.read_ppm("/tmp/_b.ppm")
    n = 0
    for y in range(min(h, h2)):
        for x in range(min(w, w2)):
            i = (y * w + x) * 3
            j = (y * w2 + x) * 3
            if a[i:i + 3] != b[j:j + 3]:
                n += 1
    print(f"{rel}: {n} differing px vs {r}")
