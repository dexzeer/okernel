// Challenge-shaped compute: the obfuscated Cloudflare VM is a dispatch loop that calls one
// plain compiled handler per step, wrapped in swc-style generator state machines, with
// try/catch probes inside the hot path. If a call path leaks vstack chunk slots, the chunk
// top grows without bound and conservative marking retains everything (the live set only
// ever rises). A/B with OJS_NO_DIRECT=1.
var fails = 0;
function check(name, ok) { if (!ok) { fails++; console.log("FAIL " + name); } }

function handler(a, b) {            // per-step work: arithmetic + property traffic
  var o = { x: a, y: b };
  o.z = o.x * 3 + (o.y | 0);
  o.s = "" + o.z;
  return o.z + o.s.length;
}

function* sm(body, seed) {          // swc $n shape: a switch over the sent value, label state;
                                    // the VM yields at every await point, so each next is one state
  var state = 0, val = seed;
  for (;;) {
    try {
      switch (state) {
      case 0: state = 2; val = yield body(val); continue;
      case 2: state = 4; val = yield body(val + 1); continue;
      case 4: state = 6; val = yield body(val + 2); continue;
      case 6: return val;
      default: return -1;
      }
    } catch (e) {
      state = 0;                    // the VM's probes throw and are caught inside the machine
      val = val | 1;
    }
  }
}

function runVM(steps, seed) {       // the dispatch loop: one generator step + a call per iteration
  var acc = seed | 0;
  for (var i = 0; i < steps; i++) {
    var g = sm(handler, acc);
    acc = (acc + g.next().value + g.next().value + g.next().value) | 0;
    if ((i & 1023) === 0) acc |= probe(i);
    // a deeper plain-call chain (the VM recurses into handlers)
    acc = (acc + d1(acc, d2(acc, d3(acc, handler(acc, i))))) | 0;
    if ((i & 524287) === 0) console.log("step " + i + " acc=" + acc);
  }
  return acc;
}
function d1(a, b) { return (a + b + bigframe(b)) | 0; }
function d2(a, b) { return (a * 3 + b) | 0; }
function d3(a, b) { return (a ^ b) + bigframe(b) | 0; }
function bigframe(x) {              // a bigger frame: scratch locals like the VM's op dispatchers
  var q = x, w = x + 1, e = x + 2, r = x + 3, t = x + 4, y = x + 5, u = x + 6, s = x + 7;
  var o1 = { a: q }, o2 = { a: w }, o3 = { a: e }, o4 = { a: r };
  o1.b = o2.a + t; o2.b = o3.a + y; o3.b = o4.a + u; o4.b = o1.b + s;
  return (o1.b + o2.b + o3.b + o4.b) | 0;
}
function probe(i) {
  try { null.x; return 0; } catch (e) { return ("" + e).length & 1; }   // a throw per 1024 steps
}

var r = runVM(2000000, 7);
check("vm result", typeof r === "number");
console.log("ALL " + (fails ? "FAIL" : "OK"));
