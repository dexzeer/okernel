import subprocess, time, os, signal, sys
jit = sys.argv[1] if len(sys.argv) > 1 else "0"
wait = int(sys.argv[2]) if len(sys.argv) > 2 else 75
env = dict(os.environ)
env.update({
    "WB_BODY": "/home/dexzeer/ts/cap2/p01ts.html",
    "OJS_NOBUDGET": "1",
    "OJS_JIT": jit,
    "HOME": "/home/dexzeer",
})
cmd = ["gdb", "-q", "-batch",
       "-ex", "set pagination off", "-ex", "set confirm off",
       "-ex", "handle SIGPIPE nostop noprint pass",
       "-ex", "run", "-ex", "bt 22", "-ex", "info frame",
       "--args", "./build-host/wbrowse",
       "https://challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/turnstile/f/av0/rch/v3n5p/0x4AAAAAAD34uf1s_Z3rYLDK/light/fbE/new/normal?lang=auto",
       "800", "600", "/tmp/tsimg2.ppm", "150"]
p = subprocess.Popen(cmd, cwd="/mnt/d/projects/okernel", env=env,
                     stdout=open("/home/dexzeer/okvm/tsimgdb2.log", "w"), stderr=subprocess.STDOUT)
time.sleep(wait)
p.send_signal(signal.SIGINT)
try:
    p.wait(timeout=90)
except Exception:
    p.kill()
print("gdb done jit=" + jit)
