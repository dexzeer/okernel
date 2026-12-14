#!/usr/bin/env python3
"""Stress the 3D transform path (parser, matrix math, projection, blit, hit test).

Runs adversarial pages through build-host/wbrowse-san (ASan+UBSan) and reports
crashes, sanitizer reports and hangs.

  python3 build-host/stress3d.py [--seed N] [--rounds N] [--only cat,...]
"""
import os, random, re, subprocess, sys, time, glob

BIN = os.environ.get('BIN', 'build-host/wbrowse-san')
OUT = os.environ.get('OUT', 'build-host/stress')
TIMEOUT = float(os.environ.get('CASE_TIMEOUT', '60'))
ENV = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:abort_on_error=0',
           UBSAN_OPTIONS='print_stacktrace=1:halt_on_error=1')

CASES = []

def case(cat, name, body, w=400, h=300, secs=1.0):
    CASES.append((cat, name, body, w, h, secs))

def page(body, style='', script=''):
    return ('<!doctype html><html><head><meta charset="utf-8"><style>'
            'body{margin:0;background:#fff}%s</style></head><body>%s'
            '<script>%s</script></body></html>' % (style, body, script))

# ---------------------------------------------------------------- parser fuzz
FUNCS = ['translate', 'translate3d', 'translatex', 'translatey', 'translatez',
         'scale', 'scale3d', 'scalex', 'scaley', 'scalez', 'rotate', 'rotate3d',
         'rotatex', 'rotatey', 'rotatez', 'skew', 'skewx', 'skewy',
         'matrix', 'matrix3d', 'perspective']
NUMS = ['0', '1', '-1', '0.5', '-0.5', '1e9', '-1e9', '1e38', '-1e38', '3.4e38',
        '2147483647', '-2147483648', '0.0001', '1e-9', '999999999999999999999']
UNITS = ['', 'px', '%', 'deg', 'rad', 'turn', 'grad', 'em', 'rem', 'vh', 'vw',
         's', 'ms', 'fr', 'Q', 'dpi', 'nonsense']

def rnd_arg(rng):
    n = rng.choice(NUMS)
    u = rng.choice(UNITS) if rng.random() < 0.6 else ''
    v = n + u
    if rng.random() < 0.10:
        v = rng.choice(['calc(%s)', 'calc(%s + 1px)', 'calc(%s*2)']) % v
    return v

def rnd_transform(rng):
    nf = rng.choice([0, 1, 1, 1, 2, 2, 3, 5, 9, 20])
    parts = []
    for _ in range(nf):
        f = rng.choice(FUNCS)
        na = rng.choice([0, 1, 1, 2, 2, 3, 4, 6, 16, 17, 18])
        args = [rnd_arg(rng) for _ in range(na)]
        sep = rng.choice([', ', ',', ' , ', ' '])
        parts.append('%s(%s)' % (f, sep.join(args)))
    s = ' '.join(parts)
    r = rng.random()
    if r < 0.06:
        s = s[:rng.randrange(0, len(s) + 1)]           # truncation
    elif r < 0.10:
        s = s + ')' * rng.randrange(1, 3)              # extra parens
    elif r < 0.14:
        s = '(' * rng.randrange(1, 3) + s              # missing parens
    elif r < 0.18:
        s = 'none ' + s
    elif r < 0.20:
        s = '!important'
    return s

def gen_parser(seed, rounds):
    rng = random.Random(seed)
    for r in range(rounds):
        divs = []
        for i in range(120):
            t = rnd_transform(rng)
            extra = ''
            if rng.random() < 0.3:
                extra += ';perspective:%s' % rnd_arg(rng)
            if rng.random() < 0.3:
                extra += ';transform-origin:%s %s %s' % (rnd_arg(rng), rnd_arg(rng), rnd_arg(rng))
            if rng.random() < 0.2:
                extra += ';perspective-origin:%s %s' % (rnd_arg(rng), rnd_arg(rng))
            if rng.random() < 0.2:
                extra += ';transform-style:%s' % rng.choice(['flat', 'preserve-3d', 'bogus'])
            if rng.random() < 0.2:
                extra += ';backface-visibility:%s' % rng.choice(['visible', 'hidden', 'x'])
            divs.append('<div style="width:40px;height:30px;margin:2px;background:#8f8;'
                        'transform:%s%s"></div>' % (t.replace('"', ''), extra))
        case('parser', 'fuzz%d' % r, page(''.join(divs)), 900, 700, 1.0)

# ------------------------------------------------------- numeric extremes
EXTREME = [
    'matrix3d(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1)',
    'matrix3d(0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0)',
    'matrix3d(1e9,0,0,0, 0,1e9,0,0, 0,0,1e9,0, 0,0,0,1e9)',
    'matrix3d(1,0,0,1e9, 0,1,0,0, 0,0,1,0, 0,0,0,1)',
    'matrix3d(1,0,0,0, 0,1,0,0, 0,0,1,0, 1e9,0,0,1)',
    'matrix3d(-1,0,0,0, 0,-1,0,0, 0,0,-1,0, 0,0,0,-1)',
    'matrix3d(1,0,0,0, 0,1,0,0, 0,0,0,0, 0,0,0,1)',
    'perspective(0)', 'perspective(0px)', 'perspective(-100px)', 'perspective(1px)',
    'perspective(0.001px)', 'perspective(1e9px)', 'perspective(2147483647px)',
    'perspective(calc(1px))', 'perspective(calc(1e9px))', 'perspective(50%)',
    'translatez(1e9px)', 'translatez(-1e9px)', 'translate3d(1e9px,1e9px,1e9px)',
    'translate3d(-1e9px,-1e9px,-1e9px)',
    'rotate3d(0,0,0,45deg)', 'rotate3d(1e9,1e9,1e9,45deg)',
    'rotate3d(1e9,0,0,45deg)', 'rotate3d(0.0001,0,0,1e9deg)',
    'rotatex(1e9deg)', 'rotatey(-1e9deg)', 'rotate3d(1,2,3,0.0001deg)',
    'scale3d(0,0,0)', 'scale3d(1e9,1e9,1e9)', 'scalez(0)', 'scalez(-1)',
    'perspective(100px) translatez(-1e9px)',
    'perspective(100px) rotatex(90deg)', 'perspective(100px) rotatey(90deg)',
    'perspective(100px) rotatex(-90deg) perspective(1px)',
    'matrix(1,2,3,4,5,6) rotatey(30deg) matrix3d(1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1)',
]

def gen_extremes(seed, rounds):
    for i, t in enumerate(EXTREME):
        body = ''.join(
            '<div style="width:60px;height:60px;margin:4px;background:#4a4;'
            'transform:%s"></div>' % t
            for _ in range(3))
        case('extreme', 'x%02d' % i, page(body), 500, 400, 1.0)
    # the same values through a parent perspective + 3-value origin
    for i, t in enumerate(EXTREME):
        body = ('<div style="perspective:100px;perspective-origin:%s %s">%s</div>'
                % (rnd_arg(random.Random(i)), rnd_arg(random.Random(i + 1)),
                   ''.join('<div style="width:50px;height:50px;background:#4a4;'
                           'transform-origin:%s %s %s;transform:%s"></div>'
                           % (rnd_arg(random.Random(i + 2)), rnd_arg(random.Random(i + 3)),
                              rnd_arg(random.Random(i + 4)), t) for _ in range(2))))
        case('extreme', 'p%02d' % i, page(body), 500, 400, 1.0)

# ------------------------------------------------------- degenerate geometry
GEOM = [
    ('behind', 'perspective:100px', 'translatez(-500px)'),
    ('behind2', 'perspective:100px', 'translatez(-100px)'),
    ('straddle', 'perspective:100px', 'rotatex(89.9deg)'),
    ('edgeon', 'perspective:100px', 'rotatex(90deg)'),
    ('edgeon2', 'perspective:100px', 'rotatey(90deg)'),
    ('edgeon3', 'perspective:100px', 'rotate3d(1,1,0,90deg)'),
    ('tiny', 'perspective:1px', 'rotatey(20deg)'),
    ('flip', 'perspective:100px', 'rotatey(180deg)'),
    ('huge-persp', 'perspective:100000px', 'rotatey(80deg)'),
    ('nested', 'perspective:200px', 'perspective(100px) rotatey(30deg)'),
    ('deep-z', 'perspective:50px', 'translatez(49px)'),
    ('deep-z2', 'perspective:50px', 'translatez(50px)'),
    ('deep-z3', 'perspective:50px', 'translatez(51px)'),
]

def gen_geom(seed, rounds):
    for name, prop, tf in GEOM:
        body = ('<div style="%s"><div style="width:100px;height:100px;background:#4a4;'
                'transform:%s;backface-visibility:hidden"></div>'
                '<div style="width:100px;height:100px;background:#a44;'
                'transform:%s;backface-visibility:visible"></div></div>' % (prop, tf, tf))
        case('geom', name, page(body), 400, 300, 1.0)
        # same, with a hit-test sweep over and beyond the box
        script = ("var out=[];for(var y=-40;y<340;y+=7){for(var x=-40;x<440;x+=7){"
                  "var e=document.elementFromPoint(x,y);out.push(e?e.tagName:'-');}}"
                  "console.log('HITS '+out.join(''));")
        case('geom', name + '-hit', page(body, script=script), 400, 300, 1.0)

# ------------------------------------------------------- nesting / volume
def gen_nest(seed, rounds):
    for depth in (4, 9, 40, 120):
        open_tags = ''.join('<div style="perspective:400px;transform:rotatey(3deg)">'
                            for _ in range(depth))
        close = '</div>' * depth
        case('nest', 'd%d' % depth,
             page(open_tags + '<div style="width:80px;height:80px;background:#4a4"></div>' + close),
             600, 400, 1.0)
    for depth in (8, 60):
        open_tags = ''.join('<div style="transform:rotatex(1deg) rotatey(1deg)">'
                            for _ in range(depth))
        close = '</div>' * depth
        case('nest', 'flat%d' % depth,
             page(open_tags + '<div style="width:60px;height:60px;background:#4a4"></div>' + close),
             600, 400, 1.0)

def gen_volume(seed, rounds):
    body = ''.join('<div style="position:absolute;left:%dpx;top:%dpx;width:8px;height:8px;'
                   'background:#4a4;transform:perspective(300px) rotatey(%ddeg) '
                   'translatez(%dpx)"></div>'
                   % ((i % 60) * 9, (i // 60) * 9, i % 360, (i % 20) - 10)
                   for i in range(600))
    case('volume', 'many', page(body), 700, 500, 2.0)
    # 40000 distinct matrices in one style pass: tf3d is an int16 index
    body = ''.join('<div style="width:1px;height:1px;transform:rotatey(%ddeg) '
                   'translatez(%dpx)"></div>' % (i % 360, i) for i in range(34000))
    case('volume', 'intern-overflow', page(body), 400, 300, 8.0)

# ------------------------------------------------------- dynamic / hit test
def gen_dynamic(seed, rounds):
    script = """
var el = document.getElementById('t');
var ok = 0, bad = 0;
for (var i = 0; i < 400; i++) {
  el.style.transform = 'rotatey(' + (i * 7 % 360) + 'deg) perspective(' + (50 + i) + 'px)';
  var r = el.getBoundingClientRect();
  var e = document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2);
  if (e === el) ok++; else bad++;
}
console.log('CHURN ok=' + ok + ' bad=' + bad);
"""
    body = ('<div style="perspective:200px"><div id="t" style="width:100px;height:100px;'
            'background:#4a4"></div></div>')
    case('dyn', 'churn', page(body, script=script), 400, 300, 6.0)

    script = """
var el = document.getElementById('t');
var hits = 0, self = 0, none = 0;
for (var y = -60; y < 360; y += 5) for (var x = -60; x < 460; x += 5) {
  var e = document.elementFromPoint(x, y);
  if (!e) none++; else { hits++; if (e === el) self++; }
}
console.log('SWEEP hits=' + hits + ' self=' + self + ' none=' + none);
"""
    for name, tf, prop in (('persp', 'rotatey(35deg)', 'perspective:120px'),
                           ('behind', 'translatez(-400px)', 'perspective:120px'),
                           ('edgeon', 'rotatex(90deg)', 'perspective:120px'),
                           ('zero', 'scale3d(0,0,0)', 'perspective:120px')):
        body = ('<div style="%s"><div id="t" style="width:120px;height:120px;'
                'background:#4a4;transform:%s"></div></div>' % (prop, tf))
        case('dyn', 'sweep-' + name, page(body, script=script), 400, 300, 6.0)

# ------------------------------------------------------- animation
def gen_anim(seed, rounds):
    style = ('@keyframes k{0%{transform:rotatey(0deg) translatez(-200px)}'
             '50%{transform:perspective(100px) rotatey(180deg)}'
             '100%{transform:rotatex(360deg)}}'
             '.a{animation:k 1s infinite;width:80px;height:80px;background:#4a4}')
    body = '<div style="perspective:300px">%s</div>' % (
        ''.join('<div class="a" style="animation-delay:%dms"></div>' % (i * 20)
                for i in range(20)))
    case('anim', 'keyframes', page(body, style=style), 500, 400, 3.0)

# ------------------------------------------------------- repaint / clipping / svg
def gen_repaint(seed, rounds):
    # mutate the transform every frame: the incremental painter's damage rect and the
    # layer's incremental-repaint signature (which now carries g/h/i/cull) are exercised
    script = """
var el = document.getElementById('t'), n = 0;
function tick() {
  el.style.transform = 'rotatey(' + (n * 11 % 360) + 'deg) translatez(' + ((n % 50) - 25) + 'px)';
  el.style.transformOrigin = (n % 100) + '% ' + ((n * 7) % 100) + '%';
  if (++n < 120) requestAnimationFrame(tick);
  else console.log('REPAINT frames=' + n);
}
requestAnimationFrame(tick);
"""
    body = ('<div style="perspective:300px"><div id="t" style="width:120px;height:120px;'
            'background:#4a4"></div></div>')
    case('repaint', 'raf', page(body, script=script), 500, 400, 8.0)

    # the layer is clipped by an ancestor's overflow:hidden while it projects outside it
    body = ('<div style="width:150px;height:150px;overflow:hidden;border:1px solid #000">'
            '<div style="perspective:100px"><div style="width:140px;height:140px;'
            'background:#4a4;transform:rotatey(55deg) translatez(40px)"></div></div></div>')
    case('repaint', 'clip', page(body), 400, 300, 1.0)

    # a 3D transform on an <svg> (the transform attribute path) and on a table cell
    body = ('<svg width="200" height="200" style="transform:rotatey(40deg);'
            'perspective:200px"><rect x="10" y="10" width="100" height="100" fill="#4a4"/></svg>'
            '<table style="perspective:200px"><tr><td style="width:80px;height:80px;'
            'background:#4a4;transform:rotatex(30deg)">x</td></tr></table>')
    case('repaint', 'svg-table', page(body), 400, 400, 1.0)

def gen_bytes(seed, rounds):
    rng = random.Random(seed)
    for i in range(rounds):
        junk = ''.join(chr(rng.randrange(1, 255)) for _ in range(400))
        junk = junk.replace('<', '').replace('>', '').replace('"', '')
        body = ('<div style="width:50px;height:50px;transform:rotatey(%s)">x</div>'
                '<div style="transform:%s;perspective:%s">y</div>' % (junk, junk, junk))
        case('bytes', 'b%d' % i, page(body), 300, 200, 1.0)

GENS = {'parser': gen_parser, 'extreme': gen_extremes, 'geom': gen_geom,
        'nest': gen_nest, 'volume': gen_volume, 'dyn': gen_dynamic,
        'anim': gen_anim, 'bytes': gen_bytes, 'repaint': gen_repaint}

def main():
    seed = 1234
    rounds = 6
    only = None
    a = sys.argv[1:]
    i = 0
    while i < len(a):
        if a[i] == '--seed': seed = int(a[i + 1]); i += 2
        elif a[i] == '--rounds': rounds = int(a[i + 1]); i += 2
        elif a[i] == '--only': only = a[i + 1].split(','); i += 2
        else: print('bad arg', a[i]); return 2
    os.makedirs(OUT, exist_ok=True)
    for cat, gen in GENS.items():
        if only and cat not in only: continue
        gen(seed, rounds)

    print('%d cases, binary %s' % (len(CASES), BIN))
    fails = []
    t0 = time.time()
    for n, (cat, name, body, w, h, secs) in enumerate(CASES):
        path = os.path.join(OUT, '%s-%s.html' % (cat, name))
        with open(path, 'w', encoding='utf-8', errors='surrogateescape') as f:
            f.write(body)
        ppm = path[:-5] + '.ppm'
        if os.path.exists(ppm): os.unlink(ppm)
        t = time.time()
        try:
            r = subprocess.run([BIN, path, str(w), str(h), ppm, str(secs)],
                               capture_output=True, timeout=TIMEOUT, env=ENV)
            out = (r.stdout + r.stderr).decode('utf-8', 'replace')
            rc = r.returncode
        except subprocess.TimeoutExpired as e:
            out = ((e.stdout or b'') + (e.stderr or b'')).decode('utf-8', 'replace')
            rc = 'TIMEOUT'
        dt = time.time() - t
        bad = []
        if rc == 'TIMEOUT': bad.append('HANG')
        elif rc != 0: bad.append('rc=%s' % rc)
        for pat in ('AddressSanitizer', 'runtime error:', 'SEGV', 'assert'):
            if pat in out: bad.append(pat)
        if not os.path.exists(ppm): bad.append('no-ppm')
        status = 'FAIL' if bad else 'ok'
        print('%-4s %-10s %-22s %5.1fs %s' % (status, cat, name, dt, ','.join(bad)))
        if bad:
            fails.append((cat, name, bad, out))
            tail = [l for l in out.splitlines() if any(
                k in l for k in ('runtime error', 'ERROR: AddressSanitizer', 'SUMMARY',
                                 'SEGV', '#'))][:12]
            for l in tail: print('      | ' + l[:200])
    print('\n%d/%d failed in %.0fs' % (len(fails), len(CASES), time.time() - t0))
    if fails:
        print('failing cases:')
        for cat, name, bad, _ in fails: print('  %s-%s %s' % (cat, name, ','.join(bad)))
    return 1 if fails else 0

if __name__ == '__main__':
    sys.exit(main())
