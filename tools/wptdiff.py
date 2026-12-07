import sys, os

def names(p):
    out = []
    for ln in open(p, encoding="utf-8", errors="replace"):
        parts = ln.split()
        if len(parts) >= 2 and parts[0] in ("F", "P", "S", "E"):
            out.append(parts[1])
    return out

a = names(os.path.join(sys.argv[1], "fails.txt"))
b = names(os.path.join(sys.argv[2], "fails.txt"))
sa, sb = set(a), set(b)
fixed = sorted(sa - sb)
broke = sorted(sb - sa)
print("fixed  %d:" % len(fixed))
for n in fixed[:40]:
    print("  +", n)
print("broke  %d:" % len(broke))
for n in broke[:40]:
    print("  -", n)
print("still failing:", len(sa & sb))
