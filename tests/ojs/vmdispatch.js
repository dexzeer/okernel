// VM-dispatch microbench mimicking the challenge's obfuscated dispatch:
// a big switch interpreter with XOR-decoded property keys, a string-decoder
// memo (a0-style), handler functions called per step, and for-of machinery.
var fails = 0;
var atobf = function(s) { var CH = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; var b = 0, bits = 0, out = ""; for (var i = 0; i < s.length; i++) { var c = s.charAt(i); if (c === "=" ) break; var v = CH.indexOf(c); if (v < 0) continue; b = (b << 6) | v; bits += 6; if (bits >= 8) { bits -= 8; out += String.fromCharCode((b >> bits) & 0xff); } } return out; };
var out_log = function(s) { if (typeof console_log === "function") out_log(s); else print(s); }; var out_log = (typeof console_log === "function" ? console_log : function(s){ print(s); });
function check(name, ok) { if (!ok) { fails++; out_log("FAIL " + name); } }

var A0MEMO = { __proto__: null };
function a0(x) {
  var U = A0MEMO[x];
  if (U === void 0) {
    var q = (typeof atob === "function" ? atob(x) : atobf(x)), V = 10469, u = 0, R = [];
    U = "";
    while (u < q.length) {
      V = ((V << 8) | (V >>> 8)) & 65535;
      var G = q.charCodeAt(u++) ^ (V >>> 8);
      if (G === 255) {
        V = ((V << 8) | (V >>> 8)) & 65535;
        G = q.charCodeAt(u++) ^ (V >>> 8);
        V = ((V << 8) | (V >>> 8)) & 65535;
        G |= (q.charCodeAt(u++) ^ (V >>> 8)) << 8;
      }
      R.push(G);
      if (R.length === 128) { U += String.fromCharCode.apply(String, R); R = []; }
    }
    U += String.fromCharCode.apply(String, R);
    A0MEMO[x] = U;
  }
  return U;
}
var tbl = {};
var keys = [];
for (var i = 0; i < 200; i++) {
  var k = "k" + i;
  keys.push(k);
  tbl[k] = { v: i, f: null, n: i * 7 };
}
function mkkey(i) { return keys[i % keys.length]; }

function handler(e, t) {          // a per-step handler: property traffic + math
  var o = { a: e.x, b: t };
  o.c = o.a * 3 + (o.b | 0);
  o.s = "" + o.c;
  return o.c + o.s.length;
}

// the dispatch: switch over an XOR-decoded selector, per case: XOR-keyed reads,
// handler calls, with-statement chains like the challenge's
var k0 = 1951561055, sel = 0;
function vm(state, steps) {
  var acc = 0, v = state;
  for (var it = 0; it < steps; it++) {
    sel = (k0 ^ (v & 0xffff)) % 7;
    switch (sel) {
    case 0:
      acc += tbl[mkkey(v % 200)].v + (tbl[mkkey((v + 1) % 200)] || tbl[mkkey(0)]).n;
      v = handler({ x: v }, it) ^ (v >>> 1);
      break;
    case 1:
      acc ^= tbl[mkkey(v % 200)].n;
      v = (v * 1103515245 + 12345) & 0x7fffffff;
      break;
    case 2:
      var u = a0("MzQ3NjU0MzIx");
      acc += u.length;
      v = (v + acc) & 0xffff;
      break;
    case 3:
      acc += handler({ x: v }, v) & 0xff;
      v = (v >>> 3) | (v << 13) & 0xffff;
      break;
    case 4:
      acc += tbl[mkkey(v % 200)].f === null ? 1 : 2;
      v = (v ^ 0x5a5a) & 0xffff;
      break;
    case 5:
      acc += handler({ x: v }, it * 3) & 0x3f;
      v = (v + 7919) & 0xffff;
      break;
    default:
      acc ^= it;
      v = (v * 31 + 17) & 0xffff;
      break;
    }
  }
  return acc + v;
}

var t0 = Date.now();
var r = vm(12345, 2000000);
var t1 = Date.now();
out_log("DISPATCH 2M steps in " + (t1 - t0) + "ms result=" + r);
check("dispatch", r !== 0);
out_log(fails ? "FAILURES " + fails : "ALL OK");
