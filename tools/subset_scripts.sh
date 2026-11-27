#!/bin/bash
# Noto script faces for okai: one compact face per major script so every
# language renders. Stripped like the base subsets (no hinting, no layout
# tables) — Arabic shaping uses the presentation forms NotoSansArabic maps
# directly in its cmap, not GSUB.
set -e
cd "$(dirname "$0")/.."
mkdir -p fonts
SUB="python3 -m fontTools.subset"
S() { # name file unicodes
  $SUB "/usr/share/fonts/truetype/noto/$2" --unicodes="$3" --no-hinting --layout-features="" \
    --drop-tables+=GSUB,GPOS,GDEF,STAT,DSIG,gasp,prep,fpgm,cvt --output-file="fonts/$1.ttf"
  echo "$1: $(stat -c%s fonts/$1.ttf)"
}
S Arabic      NotoSansArabic-Regular.ttf       "U+0600-06FF,U+FB50-FDFF,U+FE70-FEFF,U+200C-200D"
S Hebrew      NotoSansHebrew-Regular.ttf       "U+0590-05FF,U+FB1D-FB4F"
S Thai        NotoSansThai-Regular.ttf         "U+0E00-0E7F,U+200C-200D"
S Lao         NotoSansLao-Regular.ttf          "U+0E80-0EFF,U+200C-200D"
S Devanagari  NotoSansDevanagari-Regular.ttf   "U+0900-097F,U+1CD0-1CFF,U+A8E0-A8FF,U+200C-200D"
S Bengali     NotoSansBengali-Regular.ttf      "U+0980-09FF,U+200C-200D"
S Gurmukhi    NotoSansGurmukhi-Regular.ttf     "U+0A00-0A7F,U+26A1-26A2,U+200C-200D"
S Gujarati    NotoSansGujarati-Regular.ttf     "U+0A80-0AFF,U+200C-200D"
S Oriya       NotoSansOriya-Regular.ttf        "U+0B00-0B7F,U+200C-200D"
S Tamil       NotoSansTamil-Regular.ttf        "U+0B80-0BFF,U+200C-200D"
S Telugu      NotoSansTelugu-Regular.ttf       "U+0C00-0C7F,U+200C-200D"
S Kannada     NotoSansKannada-Regular.ttf      "U+0C80-0CFF,U+200C-200D"
S Malayalam   NotoSansMalayalam-Regular.ttf    "U+0D00-0D7F,U+200C-200D"
S Sinhala     NotoSansSinhala-Regular.ttf      "U+0D80-0DFF,U+200C-200D"
S Syriac      NotoSansSyriac-Regular.ttf       "U+0700-074F,U+200C-200D"
S Thaana      NotoSansThaana-Regular.ttf       "U+0780-07BF,U+200C-200D"
S NKo         NotoSansNKo-Regular.ttf          "U+07C0-07FF"
S Ethiopic    NotoSansEthiopic-Regular.ttf     "U+1200-139F,U+2D80-2DDE,U+AB00-AB2F"
S Myanmar     NotoSansMyanmar-Regular.ttf      "U+1000-109F,U+A9E0-A9FF,U+AA60-AA7F"
S Khmer       NotoSansKhmer-Regular.ttf        "U+1780-17FF,U+19E0-19FF,U+200C-200D"
S Tibetan     NotoSerifTibetan-Regular.ttf     "U+0F00-0FFF,U+200C-200D"
S Mongolian   NotoSansMongolian-Regular.ttf    "U+1800-18AF"
S Tifinagh    NotoSansTifinagh-Regular.ttf     "U+2D30-2D7F"
S Vai         NotoSansVai-Regular.ttf          "U+A500-A63F"
S Cherokee    NotoSansCherokee-Regular.ttf     "U+13A0-13FF,U+AB70-ABBF"
S GeorgianMt  NotoSansGeorgian-Regular.ttf     "U+1C90-1CBF,U+2D00-2D2F"
