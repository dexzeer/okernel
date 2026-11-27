import subprocess, time, os, signal, sys
pid = int(sys.argv[1])
r = subprocess.run(["gdb", "-q", "-batch",
                    "-ex", "set pagination off",
                    "-ex", "bt 14",
                    "--pid", str(pid)],
                   cwd="/mnt/d/projects/okernel",
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
open("/home/dexzeer/okvm/long_bt.log", "wb").write(r.stdout or b"")
print("ok")
