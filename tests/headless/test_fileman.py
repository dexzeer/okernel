import sys, time
sys.path.insert(0, 'tests/headless')
from okvm import OkVM

vm = OkVM("fmtest5")
vm.wait_for("[mem] heap", timeout=40)
time.sleep(10)
vm.type_string("edit /docs/notes.txt\n")
time.sleep(2)
vm.type_string("tree test line\n")
time.sleep(1)
vm.mon("sendkey ctrl-x", 0.3)      # Ctrl+X: save + close the editor
time.sleep(2)
vm.type_string("files\n")
ok = vm.wait_for("[files] open win=", timeout=30)
time.sleep(3)
w, h, px = vm.dump("/tmp/fm.ppm")
open("/tmp/fm.ppm", "wb").write(b"P6\n%d %d\n255\n" % (w, h) + px)
# navigate into the docs folder: the file manager sorts dirs first; click the first row
vm.kill()
print("FILEMAN PASS" if ok is not False else "FILEMAN FAIL")
