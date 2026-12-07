import sys, os

# Print the fails.txt lines of the given dirs that contain any of the given needles.
dirs = sys.argv[1::2]
needles = sys.argv[2::2] if len(sys.argv) % 2 == 0 else []
# simpler: usage: wptfind.py dir needle1 needle2 ...
d = sys.argv[1]
needles = sys.argv[2:]
p = os.path.join(d, "fails.txt")
for ln in open(p, encoding="utf-8", errors="replace"):
    parts = ln.split()
    if len(parts) >= 2 and any(n in parts[1] for n in needles):
        print(ln.rstrip())
