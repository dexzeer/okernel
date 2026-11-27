import os
p = os.path.join(r"\\wsl$\Ubuntu-24.04\home\dexzeer\okvm", "tsw5_serial.log")
lines = open(p, encoding="utf-8", errors="replace").read().splitlines()
out = [(i, ln) for i, ln in enumerate(lines, 1) if "[CW" in ln or "CW.get" in ln or "CW.call" in ln or "CW.ret" in ln]
for i, ln in out[:40]:
    print(i, ln[:200])
print("total", len(out))
