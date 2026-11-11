#!/bin/sh
# WebGL 2 in the host browser: tests/web/js/webgl_basic.html — shader compile (300 es),
# program link, u_mvp matrix uniform, attribute fetch, draw, readPixels; the page asserts
# the exact interpolated triangle colors (pxok) + the varying gradient (grad) and ends
# with "RESULT ALLPASS".
cd "$(dirname "$0")/../.." || exit 2
[ -x build-host/wbrowse ] || { echo "test_webgl: FAIL (build-host/wbrowse missing; sh tests/web/build.sh)"; exit 2; }
out=$(OJS_NOBUDGET=1 timeout 60 ./build-host/wbrowse tests/web/js/webgl_basic.html 400 300 /tmp/test_webgl.ppm 6 2>&1)
if printf '%s\n' "$out" | grep -q 'RESULT ALLPASS'; then
    echo "test_webgl: PASS"
else
    echo "test_webgl: FAIL"
    printf '%s\n' "$out" | grep -E "WEBGL|RESULT|error" | head -10
    exit 1
fi
