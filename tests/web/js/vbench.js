// Synthetic benchmark mimicking Cloudflare's obfuscated challenge VM code shape:
// giant if/else dispatch on XOR-decoded constants, array-based locals, bitwise ops,
// inner loops, nested closures. Prints elapsed ms for N iterations.
var _0x70d201 = 123456789;
var GW = new Array(64);
for (var i = 0; i < 64; i++) GW[i] = (i * 2654435761 >>> 0) ^ 167792921;

var b0cache = {};
function b0(s) { if (!(s in b0cache)) { var r = ''; for (var j = 0; j < s.length; j++) r += String.fromCharCode(s.charCodeAt(j) ^ 42); b0cache[s] = r; } return r || s; }

function qZ(Ge, Gk) {
  var w9 = [void 0, void 0, void 0, void 0];
  var wq = 167792921 ^ _0x70d201;
  var GH = 0, GD = 0, GT, GC, Gy, Gf, Gj, Gv, GF, Q7;
  w9[0] = GL(Ge, 7);
  Gf = function (x) { return x | 0; };
  Gj = [1, 2, 3, 4, 5, 6, 7, 8];
  GF = 2;
  Gv = 4242;
  GC = 0; Gy = 4096;
  var acc = 0;
  for (;;) {
    if (GD >= Gy) break;
    if ((GW[167792923 ^ _0x70d201], Jq)(GW[1], GW[167792926 ^ _0x70d201])) {
      for (GT = GC; GT < GW[1] && GD + GT + GW[167792915 ^ _0x70d201] <= Gy; N(513888, Gm, GD + GT), GT++);
      GD += GW[63088 ^ 60496 ^ 9323 ^ 53253 ^ 61007];
    } else if (GD & 1) {
      acc = (acc ^ GD) + (acc << 3) | 0;
      Gj[Gj[GF]] = (5005 ^ (46589 ^ ~-48628) ^ 7036) & Gv;
      GD += 7;
    } else {
      acc = acc + (GW[GD & 63] ^ 987) | 0;
      GD += 3;
    }
    if (Q7 || (Q7 = b0(`byhpLg==`))) acc = acc ^ Q7.charCodeAt(acc & 7) | 0;
  }
  return acc + GH;
  function Gm(w8) {
    var w9i = [void 0]; var wqi = 167792921 ^ _0x70d201;
    var wB = w9i[0] = GL(Ge, w8);
    var wN = (48801 ^ (38790 ^ 34778) ^ 44797, Bg)(GW[167792914 ^ _0x70d201], w9i[18118 ^ (~-50656 ^ 28138 ^ 61171)]) - wqi;
    GW[167792927 ^ _0x70d201][(0, Bz)(w8, 167784167 ^ _0x70d201)] = wN + wqi;
    GW[167792914 ^ _0x70d201][w9i[0]] = GZ(w8, wqi);
    return wN;
  }
}
function GL(a, b) { return (a ^ b) & 255; }
function Bg(a, b) { return a + b | 0; }
function Bz(a, b) { return (a ^ b) & 63; }
function GZ(a, b) { return (a * 31 + b) | 0; }
function Jq(a, b) { return a < b; }
function N(a, b, c) { return (b ^ a)(c) | 0; }

var t0 = Date.now();
var s = 0;
for (var k = 0; k < 3000; k++) s += qZ(k, 99);
var t1 = Date.now();
console.log('vmbench', s, (t1 - t0) | 0);
var _t0 = Date.now();
var _s = 0;
for (var k = 0; k < 3000; k++) _s += qZ(k, 99);
console.log("VBENCH ojs " + ((Date.now() - _t0) | 0) + "ms s=" + _s);
