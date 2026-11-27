function f(o, x) {
  var t = 0;
  with (o) {
    if (k) t = x; else { with (o2) { t = x + 2; } }
    t += inner;
  }
  return t;
}
var a = 0, o2 = {};
for (var i = 0; i < 50; i++) { try { a += f({ k: i % 2, inner: i, o2: 0 }, 5); } catch (e) { a -= 1; } }
print('B3t ' + a);
