#!/bin/sh
# Build the host web-engine tools (run from the repo root inside WSL/Linux):
#   build-host/wrender  - corpus page -> PPM (no network, no scripts)
#   build-host/wbrowse  - live page + scripts (curl, cached) -> PPM + console
# ASan: SAN="-fsanitize=address,undefined" OPT=-O1 sh tests/web/build.sh
set -e
mkdir -p build-host tests/web/out
SAN=${SAN:-}
OPT=${OPT:--O2}
W="src/web/wdom.c src/web/html5.c src/web/charset.c src/web/css_values.c src/web/css_parse.c \
   src/web/css_select.c src/web/css_style.c src/web/wurl.c src/web/font.c src/web/raster.c \
   src/web/lay_tree.c src/web/lay_main.c src/web/lay_inline.c src/web/lay_flex.c src/web/lay_grid.c src/web/bidi.c src/web/cstyles.c src/web/ascript.c \
   src/web/lay_table.c src/web/lay_dl.c src/web/paint.c src/web/svg.c src/web/wdoc.c src/ablock.c src/cjk.c \
   src/web/wjs.c src/web/wjs_gl.c src/web/wjs_dom.c src/web/wgl.c src/web/wgl_sl.c src/web/wgl_ir.c src/web/wgl_exec.c src/web/wgl_tex.c src/web/wgl_rast.c src/web/wjs_media.c src/web/wjs_canvas.c src/web/wjs_crypto.c src/web/wjs_wasm.c src/web/wasm.c src/web/wasm_jit.c src/crypto/sha1.c src/crypto/sha256.c src/crypto/sha512.c src/web/wcanvas.c src/web/wjs_sys.c src/web/wcookie.c \
   src/media/meng.c src/media/webm.c src/media/opus_dec.c src/media/opus_packet.c src/media/celt.c src/media/celt_tables.c \
   src/media/ec.c src/media/vp9.c src/media/vp9_recon.c src/media/vp9_simd.c src/media/vcvt.c src/media/vp9_lf.c src/media/vp9_tables.c src/media/mp4.c src/media/aac.c src/media/aac_tables.c src/media/resample.c src/media/h264.c src/media/h264_slice.c src/media/h264_recon.c src/media/h264_cabac.c src/media/h264_inter.c src/media/h264_lf.c src/media/h264_tables.c"
[ -f src/web/image.c ] && W="$W src/web/image.c"
nasm -f elf64 src/web/fontdata.asm -o build-host/fontdata.o
nasm -f elf64 src/web/wjs_prelude.asm -o build-host/wjs_prelude.o
# the ojs JavaScript engine (src/ojs) + our libm; objects are cached per
# sanitizer flavour and rebuilt when their sources or headers change
QD=build-host/ojs-web64-nopie$(printf '%s' "$SAN$OPT" | tr -c 'a-zA-Z0-9' '_')
mkdir -p $QD
QOBJ=""
for f in gc str obj util conv num unicode unicode_data lex parse compile ops vm realm b_object b_function          b_error b_iter b_array b_string b_number b_global b_promise generator b_map b_proxy b_typed bigint          b_json b_date re b_regexp module api srctext intl intl_data b_intl; do
    if [ ! -f $QD/$f.o ] || [ -n "$(find src/ojs -newer $QD/$f.o -name '*.[ch]' | head -1)" ]; then
        X=""; [ $f = vm ] && X="--param max-goto-duplication-insns=64"   # interpreter dispatch
        gcc -m64 -fno-pie -fno-pic $OPT -g $SAN -fno-strict-aliasing -w $X -c src/ojs/$f.c -o $QD/$f.o
    fi
    QOBJ="$QOBJ $QD/$f.o"
done
if [ ! -f $QD/kmath.o ] || [ src/kmath.c -nt $QD/kmath.o ]; then
    gcc -m64 -fno-pie -fno-pic $OPT -g $SAN -DKMATH_NO_STD_NAMES -w -c src/kmath.c -o $QD/kmath.o
fi
QOBJ="$QOBJ $QD/kmath.o"
# non-PIE like the kernel (PIE costs a register on i386)
CF="-m64 -msse2 -fno-pie -fno-pic -no-pie $OPT -g $SAN -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -Isrc -Itests/web"
gcc $CF -o ${WR_OUT:-build-host/wrender} tests/web/render.c $W build-host/fontdata.o build-host/wjs_prelude.o $QOBJ -lm
echo built build-host/wrender
gcc $CF -o ${WB_OUT:-build-host/wbrowse} tests/web/wbrowse.c $W build-host/fontdata.o build-host/wjs_prelude.o $QOBJ -lm
echo built build-host/wbrowse
