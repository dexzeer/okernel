import subprocess, time, os, signal, sys
# absolute sample times (seconds since start)
times = [int(x) for x in sys.argv[1:]] or [100, 250, 400, 550]
env = dict(os.environ)
env.update({
    "WB_BODY": "/home/dexzeer/ts/cap2/p01ts.html",
    "OJS_NOBUDGET": "1",
    "OJS_JIT": "1",
    "HOME": "/home/dexzeer",
})
exs = ["-ex", "set pagination off", "-ex", "set confirm off",
       "-ex", "handle SIGPIPE nostop noprint pass", "-ex", "run"]
for k in range(len(times) - 1):
    exs += ["-ex", "bt 12", "-ex", "continue"]
exs += ["-ex", "bt 12", "-ex", "kill"]
cmd = ["gdb", "-q", "-batch"] + exs + [
    "--args", "./build-host/wbrowse",
    "https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/v3n5p/0x4AAAAAAD34uf1s_Z3rYLDK/light/fbE/new/normal?lang=auto",
    "800", "600", "/tmp/tsims2.ppm", "900"]
p = subprocess.Popen(cmd, cwd="/mnt/d/projects/okernel", env=env,
                     stdout=open("/home/dexzeer/okvm/tsims2.log", "w"), stderr=subprocess.STDOUT)
t0 = time.time()
for t in times:
    d = t - (time.time() - t0)
    if d > 0:
        time.sleep(d)
    p.send_signal(signal.SIGINT)
    time.sleep(3)
try:
    p.wait(timeout=60)
except Exception:
    p.kill()
print("done")
