function f(o, x) {
  var t = 0;
  with (o) {
    if (k) t = x; else { with (o2) { t = x + 2; } }
    t += inner;
  }
  return t;
}
var k = 1, inner = 10, o2 = {};
var a = 0;
for (var i = 0; i < 50; i++) a += f({ k: i % 2, inner: i }, 5);
print('B3w ' + a);
