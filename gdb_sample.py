import subprocess, time, os, signal, sys
wait0 = int(sys.argv[1]) if len(sys.argv) > 1 else 60
env = dict(os.environ)
env.update({
    "WB_BODY": "/home/dexzeer/ts/cap2/p01ts.html",
    "OJS_NOBUDGET": "1",
    "OJS_JIT": "1",
    "HOME": "/home/dexzeer",
})
exs = []
exs += ["-ex", "set pagination off", "-ex", "set confirm off",
        "-ex", "handle SIGPIPE nostop noprint pass", "-ex", "run"]
for k in range(6):
    exs += ["-ex", "bt 12", "-ex", "continue"]
exs += ["-ex", "bt 12"]
cmd = ["gdb", "-q", "-batch"] + exs + [
    "--args", "./build-host/wbrowse",
    "https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/v3n5p/0x4AAAAAAD34uf1s_Z3rYLDK/light/fbE/new/normal?lang=auto",
    "800", "600", "/tmp/tsims.ppm", "600"]
p = subprocess.Popen(cmd, cwd="/mnt/d/projects/okernel", env=env,
                     stdout=open("/home/dexzeer/okvm/tsimsamples.log", "w"), stderr=subprocess.STDOUT)
time.sleep(wait0)
for k in range(6):
    p.send_signal(signal.SIGINT)
    time.sleep(28)
try:
    p.wait(timeout=60)
except Exception:
    p.kill()
print("done")
