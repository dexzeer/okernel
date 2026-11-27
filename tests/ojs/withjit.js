// with-statement support in the JIT: jan fx + emission (one jit_step round trip per with lookup)
function mk(o) { return o; }
var c = 7;                     // a global the with-fall can resolve

function w1(o) {
  with (o) { return v; }                     // WITH_GET fall + WITH_GET jump
}
function w2(o) {
  var s = 0;
  with (o) { s = a + b; }                    // WITH_PUT jump path
  return s;
}
function w3(o, x) {
  var t = 0;
  with (o) {
    if (c !== undefined) t = x; else t = x + 1;    // WITH_GET fall + outer global lookup (c exists here)
    u = t * 2;                               // WITH_PUT jump
  }
  return t + o.u;
}
function w4(o) {
  var n = 0;
  with (o) {
    for (var i = 0; i < 3; i++) {            // the loop must not disturb the with chain
      with (inner) { n += q + z; }           // nested with
    }
  }
  return n;
}
function w5(o) {
  var r;
  with (o) { r = typeof missing_var; }       // WITH_TYPEOF
  return r;
}
function w6(o) {
  var d;
  with (o) { d = delete gone; }              // WITH_DELETE
  return d;
}
function w7(o) {                             // with around a call: WITH_CALL_THIS
  with (o) { return m(2); }
}

var hot = 50;
var acc = 0;
for (var i = 0; i < hot; i++) {
  acc += w1({ v: i });
  acc += w2({ a: 1, b: 2 });
  acc += w3({ u: 0, c: 1 }, i) + w3({ u: 0 }, i);
  acc += w4({ inner: { q: 1, z: 2 } });
  acc += w5({ x: 1 }).length;
  acc += w6({ gone: 7 }) ? 1 : 0;
  var obj = { m: function (k) { return k + 1; }, zz: 3 };
  with (obj) { acc += m(zz); }              // inline with in the compiled caller
}
// strict mode with: the fall paths throw there, the found paths work
function w8(o) {
  with (o) { return s; }                     // non-strict only; strict `with` is a SyntaxError (already tested)
}
for (var j = 0; j < hot; j++) acc += w8({ s: 5 });

var expect = 0;
for (var i = 0; i < hot; i++) {
  expect += i;                              // w1
  expect += 3;                              // w2
  expect += 6 * i;                          // w3 (found) + w3 (fall to the global): each 3*i
  expect += 9;                              // w4
  expect += 9;                              // w5: typeof "undefined" is 9 chars
  expect += 1;                              // w6
  expect += 4;                              // m(zz)
}
expect += hot * 5;
if (acc !== expect) { print("WITH-JIT FAIL acc=" + acc + " expect=" + expect); throw "WITH-JIT"; }
print("WITH-JIT ok " + acc);

// a with whose fall path throws: the WITH_GET in a with with a missing name must throw ReferenceError
function w9(o) {
  with (o) { return nosuchname; }            // falls through WITH_GET -> outer lookup -> throw
}
var threw = 0;
try { w9({}); } catch (e) { threw = e instanceof ReferenceError ? 1 : 0; }
if (!threw) { print("WITH-JIT no-throw-fall FAIL"); throw "WITH-JIT2"; }
print("WITH-JIT2 ok");
