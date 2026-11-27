"use strict";
{
  fetch("mod_fail.wasm").then(r => r.arrayBuffer()).then(buf => {
    try {
      const mod = new WebAssembly.Module(buf);
      const inst = new WebAssembly.Instance(mod);
      const ex = inst.exports;
      const names = ["a","b","c","d"];
      const ins = [0,1,3,10,100,12345,99999];
      for (const k of names) {
        const f = ex[k];
        const r = ins.map(x => { try { return f(x); } catch (e) { return "T:" + e.name; } });
        out(k, "[" + r.join(",") + "]");
      }
      done();
    } catch (e) { out("module error:", e && e.name, e && e.message); done(); }
  });
}
