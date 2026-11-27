// Which construct makes the compiler's linear maxsp under-count the CFG reach?
// Run with OJS_JAN_DEBUG=1: any "[jan] depth drift" line names a function where
// the flow analysis reaches deeper than stack_size covers.
var sinks = [];
function sink(x) { sinks.push(x); return x; }

// 1. early return inside a deep expression chain
function f1(a, b, c) {
  var t = a ? (b ? (c ? [a, b, c, [a, [b, [c, {p: a, q: b}]]]] : 1) : 2) : 3;
  if (a > b) return t;
  var u = [[a, b], [c, t], {x: a, y: b, z: c, w: [a, b, c]}];
  return u;
}

// 2. try/catch with deep operands in the body
function f2(a, b) {
  try {
    var v = [[a, b], {m: a, n: b}, a + b * (a - b) + (a | b)];
    if (v) return v;
  } catch (e) {
    sink(e);
  }
  return null;
}

// 3. with-chains: found-exit jumps out of a deep prefix
function f3(o, a, b) {
  with (o) {
    with (o) {
      var r = [[a, b], [name, a], {k: b, l: name, m: [a, name, b]}];
    }
  }
  return r;
}

// 4. with + try + deep
function f4(o, a) {
  try {
    with (o) {
      var q = [[a, x], [y, a], {p: a, r: x, s: y}];
      sink(q);
    }
  } catch (e) { sink(e); }
  return a;
}

// 5. switch with deep case bodies
function f5(a, b, c) {
  switch (a) {
  case 1: return [[b, c], [c, b], {a: b, b: c}];
  case 2: return [[c, a], {x: a}];
  default: return [[a, b, c]];
  }
}

// 6. loop with break out of a deep body
function f6(a) {
  for (var i = 0; i < 3; i++) {
    var w = [[a, i], [i, a], {v: a, u: i, t: [a, i, a]}];
    if (i === a) break;
    sink(w);
  }
  return w;
}

// 7. labeled break from nested loops with deep bodies
function f7(a, b) {
  outer:
  for (var i = 0; i < 3; i++) {
    for (var j = 0; j < 3; j++) {
      var z = [[a, b, i, j], {i: i, j: j, k: a, l: b}];
      if (i * j === a) break outer;
      sink(z);
    }
  }
  return z;
}

// 8. conditional expression chains (deep ternary)
function f8(a, b, c, d) {
  return a ? (b ? (c ? (d ? [a, [b, [c, [d, [a, {m: 1, n: 2}]]]]] : 4) : 3) : 2) : 1;
}

// 9. with-chain where the found exit carries a deep stack
function f9(o, a, b, c) {
  with (o) {
    var s = f8(a, b, c, a) + name.length + [[a, b], {q: c}][0][1];
  }
  return s;
}

// 10. finally with deep state
function f10(a, b) {
  try {
    return [[a, b], {e: a, f: b, g: [a, b, a]}];
  } finally {
    sink(a);
  }
}

// 11. for-in with deep body
function f11(o, a) {
  var acc = [];
  for (var k in o) {
    acc.push([k, a, [a, k], {key: k, val: o ? a : k}]);
    if (k === "stop") break;
  }
  return acc;
}

// 12. generator-ish: nested closures capturing deep temps
function f12(a, b, c) {
  var base = [[a, b], [b, c], {p: a, q: b, r: c}];
  return function () {
    return function () {
      return base.concat([[a, b], {s: c}]);
    };
  };
}

var o = { name: "nm", x: 1, y: 2, stop: 1 };
sink(f1(1, 2, 3)); sink(f2(1, 2)); sink(f3(o, 1, 2)); sink(f4(o, 1));
sink(f5(1, 2, 3)); sink(f6(2)); sink(f7(2, 3)); sink(f8(1, 1, 1, 1));
sink(f9(o, 1, 2, 3)); sink(f10(1, 2)); sink(f11(o, 9)); sink(f12(1, 2, 3)()());
if (sinks.length >= 12) print("jandrift ran 12"); else print("jandrift MISSING " + sinks.length);
