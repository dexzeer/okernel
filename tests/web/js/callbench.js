// pure call overhead: tiny callees, argument passing, integer returns
function a1(x) { return x | 0; }
function a2(x) { return (x + 1) | 0; }
function a3(x) { return (x ^ 3) | 0; }
var s = 0;
var t0 = Date.now();
for (var i = 0; i < 3000000; i++) {
  s = a1(s);
  s = a2(s);
  s = a3(s);
}
console.log("CALLBENCH s=" + s + " " + ((Date.now() - t0) | 0) + "ms");
