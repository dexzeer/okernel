// WebAssembly SIMD differential test: builds a probe module per 0xFD subop, runs it, and prints
// the resulting 16 memory bytes. Run under node to produce the expected output, then under the
// engine via test_wasm.sh. The probe shapes follow the verified opcode table (V8-derived).
'use strict';
function uleb(n) { const b = []; do { let x = n & 0x7f; n >>>= 7; if (n) x |= 0x80; b.push(x); } while (n); return b; }
function sleb(n) { const b = []; for (;;) { const x = n & 0x7f; n = n >> 7; if ((n === 0 && !(x & 0x40)) || (n === -1 && (x & 0x40))) { b.push(x); break; } b.push(x | 0x80); } return b; }
function sleb64(n) { n = BigInt.asIntN(64, n); const b = []; for (;;) { const x = Number(n & 0x7fn); n >>= 7n; if ((n === 0n && !(x & 0x40)) || (n === -1n && (x & 0x40))) { b.push(x); break; } b.push(x | 0x80); } return b; }
function section(id, body) { return [id].concat(uleb(body.length), body); }
function flat(arr) { return arr.reduce(function (a, x) { return a.concat(Array.isArray(x) ? flat(x) : x); }, []); }
function vec(items) { return uleb(items.length).concat(flat(items)); }
function str(s) { const b = []; for (let i = 0; i < s.length; i++) b.push(s.charCodeAt(i)); return uleb(b.length).concat(b); }
function f32bytes(v) { const dv = new DataView(new ArrayBuffer(4)); dv.setFloat32(0, v, true); return [dv.getUint8(0), dv.getUint8(1), dv.getUint8(2), dv.getUint8(3)]; }
function f64bytes(v) { const dv = new DataView(new ArrayBuffer(8)); dv.setFloat64(0, v, true); return Array.prototype.slice.call(new Uint8Array(dv.buffer)); }

// memory: A@0 B@16 C@32 D@48, results at 64
const A = [0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f];
const B = [0xf0,0xef,0xee,0xed,0xec,0xeb,0xea,0xe9,0xe8,0xe7,0xe6,0xe5,0xe4,0xe3,0xe2,0xe1];
const C = [0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33,0x33];
const D = [0x80,0x40,0x20,0x10,0x08,0x04,0x02,0x01,0xff,0x7f,0xc0,0x30,0x0f,0x11,0x22,0x99];
const MEMBYTES = A.concat(B, C, D);

const LOAD = [0xFD, 0, 4, 0];
const STORE32 = [0xFD, 11, 4, 0];
function memarg(al, off) { return uleb(al).concat(uleb(off)); }

// probe table: sub -> [shape, extra]
const INVALID = [154,162,165,166,175,176,178,179,180,187,194,197,198,207,208,210,211,212,226,238];
const PROBE = {};
for (let i = 0; i <= 6; i++) PROBE[i] = ['ld', { al: i === 0 ? 4 : 3 }];
PROBE[7] = ['ld', { al: 0 }]; PROBE[8] = ['ld', { al: 1 }]; PROBE[9] = ['ld', { al: 2 }]; PROBE[10] = ['ld', { al: 3 }];
PROBE[11] = ['st', {}];
PROBE[12] = ['const', {}];
PROBE[13] = ['shuffle', { lanes: [0,17,2,19,4,21,6,23,8,25,10,27,12,29,14,31] }];
PROBE[14] = ['b', {}];
for (let i = 15; i <= 20; i++) PROBE[i] = ['splat', { st: i === 15 || i === 16 || i === 17 ? 'i32' : i === 18 ? 'i64' : i === 19 ? 'f32' : 'f64' }];
for (let i = 21; i <= 34; i++) {
  if (i === 23 || i === 26 || i === 28 || i === 30 || i === 32 || i === 34) PROBE[i] = ['rep', { st: i === 30 ? 'i64' : i === 32 ? 'f32' : i === 34 ? 'f64' : 'i32', lane: 1 }];
  else PROBE[i] = ['ext', { lane: 1, storeop: i === 29 ? 0x37 : i === 31 ? 0x38 : i === 33 ? 0x39 : 0x36 }];
}
for (let i = 35; i <= 76; i++) PROBE[i] = ['b', {}];
PROBE[77] = ['u', {}];
for (let i = 78; i <= 81; i++) PROBE[i] = ['b', {}];
PROBE[82] = ['bs', {}];
PROBE[83] = ['sc', {}];
for (let i = 84; i <= 87; i++) PROBE[i] = ['ldlane', { lane: i === 87 ? 1 : 3, al: i - 84 }];
for (let i = 88; i <= 91; i++) PROBE[i] = ['stlane', { lane: i === 91 ? 1 : 3, al: i - 88 }];
PROBE[92] = ['ld', { al: 2 }]; PROBE[93] = ['ld', { al: 3 }];
PROBE[94] = ['u', {}]; PROBE[95] = ['u', {}];
for (let i = 96; i <= 98; i++) PROBE[i] = ['u', {}];
PROBE[99] = ['sc', {}]; PROBE[100] = ['sc', {}];
for (let i = 101; i <= 106; i++) PROBE[i] = i <= 102 ? ['b', {}] : ['u', {}];
for (let i = 107; i <= 109; i++) PROBE[i] = ['sh', {}];
for (let i = 110; i <= 115; i++) PROBE[i] = ['b', {}];
PROBE[116] = ['u', {}]; PROBE[117] = ['u', {}];
for (let i = 118; i <= 121; i++) PROBE[i] = ['b', {}];
PROBE[122] = ['u', {}];
PROBE[123] = ['b', {}];
for (let i = 124; i <= 127; i++) PROBE[i] = ['u', {}];
PROBE[128] = ['u', {}]; PROBE[129] = ['u', {}]; PROBE[130] = ['b', {}];
PROBE[131] = ['sc', {}]; PROBE[132] = ['sc', {}];
PROBE[133] = ['b', {}]; PROBE[134] = ['b', {}];
for (let i = 135; i <= 138; i++) PROBE[i] = ['u', {}];
for (let i = 139; i <= 141; i++) PROBE[i] = ['sh', {}];
for (let i = 142; i <= 147; i++) PROBE[i] = ['b', {}];
PROBE[148] = ['u', {}];
for (let i = 149; i <= 153; i++) PROBE[i] = ['b', {}];
PROBE[155] = ['b', {}];
for (let i = 156; i <= 159; i++) PROBE[i] = ['b', {}];
PROBE[160] = ['u', {}]; PROBE[161] = ['u', {}];
PROBE[163] = ['sc', {}]; PROBE[164] = ['sc', {}];
for (let i = 167; i <= 170; i++) PROBE[i] = ['u', {}];
for (let i = 171; i <= 173; i++) PROBE[i] = ['sh', {}];
PROBE[174] = ['b', {}]; PROBE[177] = ['b', {}]; PROBE[181] = ['b', {}];
for (let i = 182; i <= 186; i++) PROBE[i] = ['b', {}];
for (let i = 188; i <= 191; i++) PROBE[i] = ['b', {}];
PROBE[192] = ['u', {}]; PROBE[193] = ['u', {}];
PROBE[195] = ['sc', {}]; PROBE[196] = ['sc', {}];
for (let i = 199; i <= 202; i++) PROBE[i] = ['u', {}];
for (let i = 203; i <= 205; i++) PROBE[i] = ['sh', {}];
PROBE[206] = ['b', {}]; PROBE[209] = ['b', {}]; PROBE[213] = ['b', {}];
for (let i = 214; i <= 219; i++) PROBE[i] = ['b', {}];
for (let i = 220; i <= 223; i++) PROBE[i] = ['b', {}];
PROBE[224] = ['u', {}]; PROBE[225] = ['u', {}]; PROBE[227] = ['u', {}];
for (let i = 228; i <= 235; i++) PROBE[i] = ['b', {}];
PROBE[236] = ['u', {}]; PROBE[237] = ['u', {}]; PROBE[239] = ['u', {}];
for (let i = 240; i <= 247; i++) PROBE[i] = ['b', {}];
for (let i = 248; i <= 255; i++) PROBE[i] = ['u', {}];

function buildProbe(sub, shape, opt) {
  const body = [];
  const push = function () { const a = flat(Array.prototype.slice.call(arguments)); for (let i = 0; i < a.length; i++) body.push(a[i]); };
  if (shape === 'ld') {
    push(0x41, 0xC0, 0x00);                                  // result addr 64
    push(0x41, 0x00, 0xFD, uleb(sub), memarg(opt.al, 0));    // load from 0
    push(STORE32);
  } else if (shape === 'st') {
    push(0x41, 0xC0, 0x00);                            // addr 64 (store is [addr, value])
    push(0x41, 0x00, LOAD);                            // value from 0
    push(STORE32.slice());
  } else if (shape === 'ldlane') {
    push(0x41, 0xE0, 0x00);                            // result addr 96
    push(0x41, 0xC0, 0x00);                            // lane-load addr 64
    push(0x41, 0x00, LOAD);                            // v
    push(0xFD, uleb(sub), memarg(opt.al, 0), uleb(opt.lane));   // load lane from 64
    push(STORE32.slice());                             // result at 96
  } else if (shape === 'stlane') {
    push(0x41, 0xC0, 0x00);                            // store-lane addr 64
    push(0x41, 0x00, LOAD);                            // v
    push(0xFD, uleb(sub), memarg(opt.al, 0), uleb(opt.lane));   // writes into mem at 64
    push(0x41, 0xE0, 0x00);                            // copy addr 96
    push(0x41, 0x00, LOAD);                            // v again
    push(STORE32.slice());                             // copy of the vector at 96
  } else if (shape === 'const') {
    push(0x41, 0xC0, 0x00);
    push(0xFD, uleb(sub), A.slice());
    push(STORE32.slice());
  } else if (shape === 'u' || shape === 'b' || shape === 'sh' || shape === 'bs') {
    push(0x41, 0xC0, 0x00);
    push(0x41, 0x00, LOAD);
    if (shape === 'b') push(0x41, 0x10, LOAD);
    if (shape === 'sh') push(0x41, 0x01);
    if (shape === 'bs') { push(0x41, 0x10, LOAD); push(0x41, 0x20, LOAD); }
    push(0xFD, uleb(sub));
    push(STORE32);
  } else if (shape === 'splat') {
    push(0x41, 0xC0, 0x00);
    if (opt.st === 'i32') push(0x41, 0x07);
    else if (opt.st === 'i64') push(0x42, sleb64(7n));
    else if (opt.st === 'f32') push(0x43, f32bytes(1.5));
    else push(0x44, f64bytes(1.5));
    push(0xFD, uleb(sub));
    push(STORE32);
  } else if (shape === 'ext') {
    push(0x41, 0xC0, 0x00);                     // scalar store at 64
    push(0x41, 0x00, LOAD, 0xFD, uleb(sub), uleb(opt.lane), opt.storeop, opt.storeop === 0x37 || opt.storeop === 0x39 ? 3 : 2, 0);
  } else if (shape === 'rep') {
    push(0x41, 0xC0, 0x00);
    push(0x41, 0x00, LOAD);
    if (opt.st === 'i32') push(0x41, 0x07);
    else if (opt.st === 'i64') push(0x42, sleb64(7n));
    else if (opt.st === 'f32') push(0x43, f32bytes(1.5));
    else push(0x44, f64bytes(1.5));
    push(0xFD, uleb(sub), uleb(opt.lane));
    push(STORE32);
  } else if (shape === 'sc') {
    push(0x41, 0xC0, 0x00);
    push(0x41, 0x00, LOAD, 0xFD, uleb(sub));
    push(0x36, 2, 0);
  } else if (shape === 'shuffle') {
    push(0x41, 0xC0, 0x00);
    push(0x41, 0x00, LOAD, 0x41, 0x10, LOAD, 0xFD, uleb(sub), opt.lanes);
    push(STORE32);
  }
  const fbody = uleb(body.length + 2).concat([0x00], body, [0x0B]);
  const typesec = section(1, vec([[0x60, 0, 0]]));
  const funcsec = section(3, vec([[0]]));
  const memsec = section(5, vec([[0, 1]]));
  const expsec = section(7, vec([[str('f'), 0x00, 0x00], [str('mem'), 0x02, 0x00]]));
  const codesec = section(10, vec([[fbody]]));
  const datasec = section(11, vec([[0x00, 0x41, 0x00, 0x0B, MEMBYTES.length, MEMBYTES]]));
  const all = [0, 0x61, 0x73, 0x6D, 1, 0, 0, 0].concat(typesec, funcsec, memsec, expsec, codesec, datasec);
  return new Uint8Array(all);
}

function hex(u, o, n) { let s = ''; for (let i = 0; i < n; i++) s += (u[o + i] | 0x100).toString(16).slice(1); return s; }

const lines = [];
for (let sub = 0; sub < 256; sub++) {
  const p = PROBE[sub];
  if (!p) { if (INVALID.indexOf(sub) >= 0) lines.push('S' + sub + ':E'); continue; }
  let bytes;
  try { bytes = buildProbe(sub, p[0], p[1]); } catch (e) { lines.push('S' + sub + ':X'); continue; }
  try {
    const m = new WebAssembly.Module(bytes);
    const inst = new WebAssembly.Instance(m, {});
    inst.exports.f();
    const mem = new Uint8Array(inst.exports.mem.buffer);
    const outAt = p[0] === 'ldlane' || p[0] === 'stlane' ? 96 : 64;
    const n = p[0] === 'ext' ? 8 : 16;
    lines.push('S' + sub + ':' + hex(mem, outAt, n));
  } catch (e) {
    lines.push('S' + sub + ':T ' + (e && e.message ? e.message.slice(0, 90) : ''));
  }
}

// integration probes: v128 globals with const init, locals, internal calls, typed select
function buildInteg(kind) {
  let body, typesec;
  if (kind === 1) {
    // global v128 = const; f: global.get -> store @64
    const gsec = [0x7B, 0x00, 0xFD, 0x0C].concat(A, [0x0B]);   // one immutable v128 global initialised to A   // immutable v128 global, init = A
    typesec = section(1, vec([[0x60, 0, 0]]));
    body = [0x41, 0xC0, 0x00, 0x23, 0x00, STORE32.slice()];
    return finish(body, typesec, [gsec], [0x00]);
  }
  if (kind === 2) {
    // local v128: const A; local.set; local.get; store @64 (via second local)
    typesec = section(1, vec([[0x60, 0, 0]]));
    body = [0xFD, 12, A.slice(), 0x21, 0x00, 0x41, 0xC0, 0x00, 0x20, 0x00, STORE32.slice()];
    return finish(body, typesec, [], [0x01, 0x01, 0x7B]);
  }
  if (kind === 3) {
    // two functions: f(param v128) -> v128 does i8x16.add(p, const B); g calls f with const A, stores @64
    typesec = section(1, vec([[0x60, 1, 0x7B, 1, 0x7B], [0x60, 0, 0]]));
    body = [0x20, 0x00, 0xFD, 12, B.slice(), 0xFD, 110];
    const gbody = [0x41, 0xC0, 0x00, 0xFD, 12, A.slice(), 0x10, 0x00, STORE32.slice()];
    return finish2(body, gbody, typesec, []);
  }
  if (kind === 4) {
    // typed select on v128: (A, C, 1) -> store @64
    typesec = section(1, vec([[0x60, 0, 0]]));
    body = [0x41, 0xC0, 0x00, 0x41, 0x00, LOAD, 0x41, 0x20, LOAD, 0x41, 0x01, 0x1C, 0x01, 0x7B, STORE32.slice()];
    return finish(body, typesec, []);
  }
  return null;
}
function finish(body, typesec, extra, locals) {
  body = flat(body);
  locals = locals || [0x00];
  const fbody = uleb(locals.length + body.length + 1).concat(locals, body, [0x0B]);
  const funcsec = section(3, vec([[0]]));
  const memsec = section(5, vec([[0, 1]]));
  const gsec = extra.length ? section(6, vec([extra[0]])) : [];
  const expsec = section(7, vec([[str('f'), 0x00, 0x00], [str('mem'), 0x02, 0x00]]));
  const codesec = section(10, vec([[fbody]]));
  const datasec = section(11, vec([[0x00, 0x41, 0x00, 0x0B, MEMBYTES.length, MEMBYTES]]));
  const all = [0, 0x61, 0x73, 0x6D, 1, 0, 0, 0].concat(typesec, funcsec, memsec, gsec, expsec, codesec, datasec);
  return new Uint8Array(all);
}
function finish2(body, gbody, typesec, extra) {
  body = flat(body); gbody = flat(gbody);
  const fb0 = uleb(body.length + 2).concat([0x00], body, [0x0B]);
  const fb1 = uleb(gbody.length + 2).concat([0x00], gbody, [0x0B]);
  const funcsec = section(3, vec([[0], [1]]));
  const memsec = section(5, vec([[0, 1]]));
  const expsec = section(7, vec([[str('g'), 0x00, 0x01], [str('mem'), 0x02, 0x00]]));
  const codesec = section(10, vec([[fb0], [fb1]]));
  const datasec = section(11, vec([[0x00, 0x41, 0x00, 0x0B, MEMBYTES.length, MEMBYTES]]));
  const all = [0, 0x61, 0x73, 0x6D, 1, 0, 0, 0].concat(typesec, funcsec, memsec, expsec, codesec, datasec);
  return new Uint8Array(all);
}
for (let k = 1; k <= 4; k++) {
  try {
    const inst = new WebAssembly.Instance(new WebAssembly.Module(buildInteg(k)), {});
    const which = k === 3 ? 'g' : 'f';
    inst.exports[which]();
    const mem = new Uint8Array(inst.exports.mem.buffer);
    lines.push('I' + k + ':' + hex(mem, 64, 16));
  } catch (e) {
    lines.push('I' + k + ':T ' + (e && e.message ? e.message.slice(0, 80) : ''));
  }
}
for (let i = 0; i < lines.length; i++) console.log(lines[i]);
console.log('simd-probe-done');
if (typeof require === 'function') {
    try { require('fs').writeFileSync(__dirname + '/t_simd.expected', lines.join('\n') + '\nsimd-probe-done\n'); } catch (e) {}
}
