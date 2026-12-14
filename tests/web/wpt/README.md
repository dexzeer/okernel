# WPT CSS reftests for the okernel web engine

Runs the [Web Platform Tests](https://web-platform-tests.org) CSS reftest
corpus against the host build of the engine (`build-host/wbrowse`), the same
sources that ship in okai/okernel. A reftest passes when our rendering of the
test page and our rendering of its reference page are pixel-identical (or
deliberately different, for `rel=mismatch`), within the tolerance a test may
declare via `<meta name=fuzzy>`.

## One-time setup

The WPT tree is big; sparse-clone it into WSL (not in the repo):

```bash
git clone --depth 1 --filter=blob:none --sparse \
    https://github.com/web-platform-tests/wpt.git ~/wpt
cd ~/wpt && git sparse-checkout set css fonts tools
```

Build the host browser: `sh tests/web/build.sh` (repo root, WSL). `WB_OUT=build-host/wbrowse2 sh tests/web/build.sh`
builds to another file, so a run that is in progress keeps its binary.

## Running

```bash
# count what an area would run
python3 tests/web/wpt/run_wpt.py --list css-flexbox

# run areas (800x600 viewport, wbrowse, threaded local server)
python3 tests/web/wpt/run_wpt.py -j8 CSS2 css-box css-display selectors

# the 38 areas of the baseline table below
python3 tests/web/wpt/run_wpt.py -j8 -o build-host/wpt_full CSS2 css-align css-backgrounds css-borders css-box css-break \
    css-cascade css-color css-conditional css-contain css-counter-styles css-display css-flexbox css-fonts css-grid \
    css-image-animation css-images css-inline css-lists css-masking css-multicol css-overflow css-page css-position \
    css-pseudo css-ruby css-scrollbars css-sizing css-syntax css-tables css-text css-text-decor css-ui css-values \
    css-variables css-view-transitions css-writing-modes selectors

# results land in build-host/wpt_out/:
#   summary.txt   per-area pass/fail/error/skip
#   results.json  every test + reason
#   fails.txt     one line per failure
python3 tests/web/wpt/run_wpt.py -o build-host/wpt_out_big <areas>
```

An area can be a sub-directory (`css-text/white-space`) or one test file. Environment: `WBROWSE=path` picks the binary,
`WPT_PORT=n` the local server port (two runs at the same time need two ports). `.xht`/`.xhtml`/`.htm` tests are discovered
and their references rendered by default now (until 2026-11-01 they were skipped, which hid ~6.5k reftests — CSS2 alone
went 378 -> 6275); `WPT_XHT=0` restores the old `.html`-only mode. `-j8` is fine on 12 cores; much more makes renders miss
their 2.5 s budget. Rebuild before a measuring run: the runner honors `WBROWSE` and a stale binary silently produces
wrong numbers (that bit us once: a mid-debugging `wbrowse2` cost counter-styles 65 passes).

`error` = the engine crashed or a page failed to render/compare (runner
problem; a failed render is tried three times); `fail` = rendered but differs from the reference
(engine bug or unimplemented feature); `skip` = non-HTML reference (a handful of svg/png refs; with `WPT_XHT=0`
that includes the 952 tests whose reference is an `.xht` file).

## Eyeballing a failure

```bash
python3 tests/web/wpt/wpt_diff.py <test/path/rel.html>   # test | ref | diff -> build-host/diff.png, prints the differing bbox
python3 tests/web/wpt/compare_runs.py <old_out> <new_out> [prefix [n]]   # gains and losses between two runs
python3 tests/web/wpt/by_dir.py <out> [prefix]           # failures per test-name family, biggest first
WB_DUMP=1 build-host/wbrowse <url> 800 600 out.ppm 2.5   # prints every text fragment of the layout (FR x y w "text")
```

## Baselines

| date       | areas                                                  | result                          |
|------------|--------------------------------------------------------|---------------------------------|
| 2026-10-29 | CSS2, css-box, css-display, selectors (648 rendered)   | 303 pass (46.8%)                |
| 2026-10-29 | 16 areas, clean wide pass (5646 rendered, 957 skipped) | 2050 pass (36.3%)               |
| 2026-10-30 | 16 areas after named globals / BFC / margin-trim /     | 2207 pass (39.0%)               |
|            | display:contents fixes                                 |                                 |
| 2026-10-30 | 16 areas, HTML refs only (5666 rendered)               | 3450 pass (60.9%)      |
| 2026-10-30 | same, `WPT_XHT=1` (6618 rendered: + the 952 tests with | 4000 pass (60.4%)        |
|            | an .xht reference)                                     |                                 |
| 2026-10-31 | 44 areas (the 38 + css-transforms, mediaqueries,       | 7445 pass (48.3%)               |
|            | printing, css-transitions, cssom, cssom-view;          |                                 |
|            | 15415 rendered, `WPT_XHT=1`)                           |                                 |
| 2026-11-01 | same 44 areas, after bidi + predefined counter styles  | **7540 pass (48.9%)**           |
| 2026-11-01 | same 44 areas, `.xht` tests discovered (22742 rendered, | **12093 pass (53.1%)**          |
|            | fresh build; Servo's css score for scale: 67.8%)       |                                 |
| 2026-11-01 | same 44 areas, after ::first-letter + ::first-line     | **12474 pass (54.8%)**          |
| 2026-11-04 | same 44 areas, CDATA strip + min/max clamps + bidi box | **12662 pass (55.6%)**          |
| 2026-11-05 | same 44 areas, svg css transforms + gradient fills     | **12721 pass (55.9%)**          |
| 2026-11-06 | same 44 areas, @counter-style at-rules                 | **12725 pass (55.9%)**          |
| 2026-11-06 | same 44 areas, abspos 10.3.7 + svg: prefixes + escapes | **12796 pass (56.2%)**          |
|            | + grid 8.5 placement + rotate(180) painting            |                                 |

The first three rows were measured before backgrounds loaded their images (see below), so some of their passes were two
equally broken pages that happened to match.

Per-area (2026-11-06, full28): CSS2 76.1%, css-align 38.7%, css-backgrounds 67.0%, css-borders 29.4%,
css-box 87.5%, css-break 12.8%, css-cascade 40.0%, css-color 78.2%, css-conditional 56.6%, css-contain 56.9%,
css-counter-styles 41.4%, css-display 53.2%, css-flexbox 61.2%, css-fonts 35.0%, css-grid 28.3%, css-image-animation 100%,
css-images 59.5%, css-inline 19.9%, css-lists 70.2%, css-masking 31.8%, css-multicol 24.8%, css-overflow 50.2%,
css-page 44.5%, css-position 48.6%, css-pseudo 42.8%, css-ruby 22.4%, css-scrollbars 100%, css-sizing 58.8%,
css-syntax 100% (1 test), css-tables 48.5%, css-text 61.2%, css-text-decor 56.3%, css-transforms 49.2%, css-ui 93.1%,
css-values 36.9%, css-variables 53.0%, css-view-transitions 21.1%, css-writing-modes 40.5%,
css-transitions 100%, cssom 41.7%, cssom-view 54.5%, mediaqueries 50.0%, printing 71.8%, selectors 76.7%.

Areas probed and left out (net-negative or feature-less): css-logical (0), css-scroll-snap (1), css-anchor-position 7.4%,
css-gaps 5.8%, css-shapes 3.9%, css-shadow 14%, css-will-change 14%, css-nesting 17.6%, css-forms 20%, css-viewport 13.9%,
css-content 12.5%, css-highlight-api 12.6%, motion 8.2%, compositing 8.5%, css-layout-api 4.4%, css-paint-api 1.7%.

## What changed on 2026-12-12 (3D transforms: perspective, rotateX/Y, matrix3d)

- **3D transform lists build a 4x4** (`css_style.c`): once a list contains rotateX/rotateY/rotateZ/
  rotate3d/matrix3d/perspective()/translate3d/translateZ/scale3d/scaleZ, the whole list composes in a
  row-major 16.16 `int64_t` matrix (kept in a per-styleset pool, `wstyle.tf3d` indexes it, interned by
  value). `matrix3d()` is column-major with its translation column in px and its w row scaled for the
  painter's LU coordinates; `perspective(d)` is `w = 1 - z/d`; `rotate3d` uses Rodrigues' formula.
  The 2D `tf_a..tf_f` path is untouched for lists without a 3D function.
- **Projection** (`css_tf_flatten`): the element's `transform-origin` (including the 3-value z form)
  conjugates the matrix, the parent's `perspective`/`perspective-origin` applies as
  `T(po)·P·T(-po)·A`, and the z = 0 plane reduces to a homography `(a..f, g,h,i)` plus a facing sign
  for `backface-visibility: hidden`. The origin conjugation must be a full `T(o)·A·T(-o)` — a
  translation-only shortcut leaves the vanishing point at the element's corner when the matrix already
  carries a perspective row.
- **Painting** (`paint.c`): a projective layer pre-fills the buffer through the forward map and blits
  by solving the 2x2 inverse per destination pixel; a back-facing `backface-visibility: hidden` layer
  is culled. Hit testing (`lay_main.c`) inverse-maps through the same homography.
- **Stress hardening** (`tests/web/stress3d.py` under `SAN=-fsanitize=address,undefined`, 129
  adversarial pages × several seeds): the 2x2 inverse is solved by `tf_solve2` (layout.h), which
  shifts the terms down together first — with `perspective(1px)` the coefficients reach 2^34 and a
  plain determinant overflows int64. `m4_mul` clamps its inputs/outputs, `rotate3d`'s axis is
  clamped before squaring, and the paint-transform arithmetic (`di_add`, `emit_tf_push`, `item_rect`)
  is int64 + clamped: `scale(1e9)` / `translate(-1e9px)` used to hit signed-overflow UB. Negative
  left shifts in the blit became `* 65536`. A zero-area transform (`rotateX(90deg)`) now paints
  nothing instead of the untransformed rect (that alone fixed 8 tests: `transform-singular-001`,
  `rotateY`, `transform-table-006/007/008`, `3d-rendering-context-and-inline`). The 4x4 pool is
  hashed: 32k distinct matrices cost 1.4 s linearly-scanned vs 0.24 s hashed.
- css-transforms 453 -> 497 of 798 (62.4%). 59 tests fixed, 15 flipped. The flipped ones are almost
  all `transform-style: preserve-3d` (nested 3D transforms are still flattened per layer, so e.g. four
  `rotateX(45deg)` no longer compose to `rotateX(180deg)`) plus `backface-visibility` behind a
  filter/blend, the individual `rotate` property, and a couple of 1-LU rounding near-misses
  (`translate3d` 3px, `perspective` 1px) that exact reftests reject. `perspective()/rotateX/Y/
  matrix3d/translateZ` themselves render correctly.

## What changed on 2026-12-07 (raster transform stack: HTML rotate/skew/matrix)

- **General 2D transforms paint** (`lay_dl.c` + `paint.c`): a box whose styled matrix has `b`/`c`
  nonzero (rotate, skew, matrix, rotate3D around z, rotateZ) emits `DI_TF_PUSH`/`DI_TF_POP`; the
  painter renders the subtree into a layer buffer pre-filled with the *warped destination* (every
  layer pixel holds the backdrop sampled from where that pixel will land), so the subtree
  composites over the right background and the blit is a straight copy through the inverse affine —
  antialiased edges and transparency stay correct without an alpha channel in the surface. The
  blit works in LU with pixel-centre sampling and exact layer origins.
- **Stacking**: a general transform makes the box a stacking context (`is_layer`/`creates_ctx`), so
  hoisted positioned descendants (dropdowns, fixed headers) rotate with their ancestor.
  `emit_layer` opens the layer; `emit_atomic_or_block` must not open a second one for the same box
  (`L->tf_ctx_bi`).
- **Hit testing**: hit regions carry the active layer index (`dhit.tfi`) and `wdoc_hit` inverse-maps
  the pointer through the chain, so links/buttons inside rotated content still hit.
- **Parsing**: `skew(ax[, ay])`, `rotate3d(x,y,z,a)` when x = y = 0, `rotateZ(a)`. The matrix
  composition now uses the css layout (`x' = a*x + c*y + e`) like `svg.c` always did; composing in
  row-major order had transposed every rotation and swapped `skewX` with `skewY`.
- **Found on the way**: `clip` with every side still auto was treated as `rect(0 0 0 0)`, clipping
  every absolute box to its own border box (and making every transformed absolute box's content
  vanish); `w_div64` needs a positive divisor, so a reflection (det < 0) has to negate both sides;
  a layer origin rounded to whole pixels shifted the blit by one.
- css-transforms 446 -> 453 of 798 (56.9%). 21 tests fixed, 14 flipped. The remaining failures are
  dominated by real 3D (perspective, rotateX/Y, preserve-3d, backface-visibility, matrix3d) and by
  reftest references built from border triangles (our border painter draws them as rectangles).

## What changed on 2026-11-06 (overnight batch: @counter-style, abspos 10.3.7, grid placement, svg: prefixes, escapes)

- **@counter-style at-rules** (`css_parse.c` + `cstyles.c/h` + `lay_tree.c` + `css_style.c`): custom counter styles now
  parse (system: cyclic/fixed/numeric/alphabetic/symbolic/additive/extends, symbols, additive-symbols, prefix, suffix,
  pad, negative, range, fallback; speak-as ignored) into the sheet (`wsheet->dyns`) and format markers through the
  document's sheets first, then the predefined table, then the fallback chain. `list-style-type: <custom-ident>` keeps
  the name (LS_CUSTOM) instead of dropping the declaration. Extends of "decimal" synthesizes the digits (the predefined
  table has no plain decimal row). Pad counts characters on the final string (sign included), matching Chrome.
  Caveats: combining-diacritic symbols render tofu (no mark shaping), `extends hiragana`-style bases missing from the
  predefined table fall back, shadow-DOM access tests unsupported.
- **abspos §10.3.7/§10.6.4** (`lay_main.c`): auto width/height solved from left+right (top+bottom) now participates in
  auto-margin centering (the old code only centered a specified size), a single auto margin takes the leftover, and
  forced heights now obey min/max-height. The 34px-box-over-red class of css-position tests.
- **XHTML namespace prefixes** (`html5.c`): `<svg:rect>`/`<math:mi>` split the prefix and switch the element namespace —
  the CSS2 suite uses `<svg:svg>` images in sizing tests, which parsed as unknown elements before.
- **CSS escapes in declarations** (`css_parse.c`): escaped identifiers as property names (`\63\6F...` = color) and in
  unescaped-string values (`\67\72\65\65\6E` = green) unescape before matching (selectors already did).
- **Grid item placement per css-grid-1 8.5** (`lay_grid.c`): the placement is now three phases (definite, one-axis-locked,
  cursor walk) instead of a single row-flow pass; grid-auto-flow: column and dense parse through; abspos children with
  definite grid lines get their grid area as the containing block and static position.
- Diagnosed and parked: multicol pagination into column rows; inline-block replaced img intrinsic width.

## What changed on 2026-11-05 (svg transforms + gradients)

- **CSS transforms on svg elements** (`svg.c` + `css_style.c`): the transform property now parses rotate()/skewx()/skewy()/
  general matrix() into a 16.16 matrix on wstyle (html painting still skips those; svg composes them), transform-box
  (view-box default, fill-box = the element's own geometry) and transform-origin (css property or presentation attribute,
  0 0 svg default) resolve and wrap the transform; the css transform overrides the transform attribute (cascade).
- **linearGradient fills**: `fill="url(#g)"` renders real gradients (stop offsets/colors/opacity, objectBoundingBox or
  userSpaceOnUse units, gradient line mapped through the element transform, per-pixel evaluation in the span callback).
  First-stop approximation remains the fallback for <pattern>/radialGradient (the svg-matrix family waits on patterns).
  css-transforms 333 -> 392 (49.2%).

## What changed on 2026-11-04 (CDATA + clamps + bidi box model)

- **CDATA strip** (`html5.c`): `<script><![CDATA[ ... ]]></script>` / `<style>` in XHTML tests leaked the markers into the
  script text (`SyntaxError: unexpected <`), killing every `dom`-flagged test that used them (~4.5k files). The parser now
  strips the wrapper at rawtext completion. CSS2 4545 -> 4707 (table-anonymous-objects 137 -> 81 fails, css-display +19).
- **min/max clamps on specified sizes** (`lay_main.c`): `max-height` never clamped a specified `height` (and `max-width`
  never clamped a forced width) — the clamps only ran on the content-sized path. normal-flow 571 -> 632, css-sizing +3,
  css-flexbox +2.
- **Bidi box model, first half** (`lay_inline.c`): an inline box's padding+border+margin sides now consume space on bidi
  lines (walk 1 of the bidi emitter). bidi-text +8. A fuller version (stream markers for every inline box) was tried and
  reverted: the extra neutrals perturb UAX#9 level resolution (-22). What remains: box-model markers that participate in
  reordering correctly, ruby on bidi lines.
- Fixed-table-layout (67 tests) parked: needs the CSS2.1 17.5.2.1 algorithm (first-row-only widths, auto table width);
  current misses are ~1px distribution details. `::selection` styling and first-letter background-image sizing parked too.

## What changed on 2026-11-01 (corpus + ::first-letter/::first-line)

- **Corpus fix**: `.xht` test files were never discovered (only rendered as references) — `WPT_XHT=2` (now the default) unlocked ~6.5k reftests: CSS2 378 -> 6275 (66.7%), css-writing-modes 394 -> 1152, css-flexbox/multicol/display +130 each. 15415 -> 22742 rendered.
- **::first-letter** (CSS2.1): the run — leading punctuation, one typographic letter unit, trailing punctuation — becomes its own inline box with the pseudo style. Selection works on the collapsed text: white space the formatter would collapse is skipped, preserved spaces (nbsp, em space...) prevent the box. Punctuation categories (Ps/Pe/Pi/Pf/Po) and spaces (Zs) come from a generated table (`src/web/gcat.h`, `build-host/gengcat.py`). The pseudo style lives in two new `node_pseudo` slots (stride 3 -> 5). CSS2/selectors 174 -> 440 pass (91.9%).
- **::first-line** (CSS2.1): pieces of the block's first formatted line carry an override style (`psty()`), measured with it on the not-yet-broken first line and painted with it everywhere (plain + bidi paths, marks, spans). It propagates down the first-child chain to descendant blocks whose first line is also the ancestor's, stops at floats, abspos and flex/grid containers, and does not override a box's own declared color (`color_set` flag on wstyle; declared `inherit` follows the first-line box). Net ~+20 across CSS2/css-pseudo/css-display (the CSS2 first-line reftests mostly use color, which was already right).
- Costs/limits: `::selection` styling is still unsupported (text-decoration-color-selection tests regressed from pass to fail because their *reference* uses ::first-line), first-letter with a background image paints at the wrong size, first-letter inside inline descendants (nested/quote tests) is not absorbed, first-line vertical-align/font-relative-unit stragglers remain.

## What changed on 2026-11-01 (bidi + counter styles)

- **Bidi (UAX #9)**: `src/web/bidi.c` — X/W/N/I rules over an isolated-run split, L2 reordering and L4 mirroring, with the
  per-codepoint class table generated from Python's unicodedata (`bdata.h`). The inline formatter engages it only when the
  paragraph or some content needs it (rtl base, formatting characters, `unicode-bidi` elements): pure-ltr lines keep the
  plain path. `direction: rtl` lines are now laid out visually (frag order + rtl runs reversed with mirrored brackets)
  instead of the old whole-line mirror. `unicode-bidi: embed/isolate/bidi-override/isolate-override/plaintext` parse and
  inject synthetic controls; `dir` attributes map to direction+isolate in the UA sheet. css-writing-modes 24.4% -> 35.0%.
  Known limits: per-line (not per-paragraph) embedding state across lines, span backgrounds keep approximate positions,
  ruby annotations are skipped on bidi lines.
- **Predefined counter styles** (css-counter-styles-3): `src/web/cstyles.c` + a generated table (`cstyles_data.h`, from
  Firefox's counterstyles.css plus hand-coded hebrew/ethiopic/CJK specials) — 50 named styles for `list-style-type` and
  `counter(name, style)` via the numeric/alphabetic/symbolic/additive/fixed systems and the hebrew/ethiopic/CJK
  algorithms. css-counter-styles 22.5% -> 40.2%, css-lists 68.4% -> 70.1%.

## What changed on 2026-10-31 (fourth session: scale, more areas)

- Six more areas adopted after probing: css-transforms (41.7% — the `transform: translate*()` functions already worked),
  printing (71.8%), css-transitions, cssom, cssom-view and mediaqueries. Suites probed and left out: css-viewport 13.9%,
  css-content 12.5%, css-highlight-api 12.6%, motion 8.2%, compositing 8.5%, css-layout-api 4.4%, css-paint-api 1.7%.
- `transform: scale()` / `scaleX/Y` / `scale3d` (z = 1 only) / pure-scale `matrix` and the standalone `scale` property
  now render: a paint-time transform (origin from `transform-origin`) scales every display item's geometry and the text
  runs (font size, letter/word spacing) — layout is untouched, as transforms require. Percentage scale arguments are
  supported. Rotation/skew/3d remain unsupported (those ops are skipped).

## What changed on 2026-10-31 (later: ruby, emphasis, containment)

- `contain: paint` and `contain: layout`: paint containment clips descendants to the padding box (also positioned ones,
  which it now contains) and both establish an independent formatting context; `contain: content/strict` inherit both.
  css-contain 52.1% -> 56.9%.
- Ruby: `display: ruby` / `ruby-text` are real now — `<rt>` text becomes a zero-width ruby annotation centered over the
  base run it follows, extending the line box above (or below, `ruby-position: under`; left/right in vertical modes) by
  the annotation font's line. `text-emphasis-style` / `-position` / shorthand parse to a mark codepoint that paints per
  glyph at half the font size over (or beside, in vertical writing) the text, with the same line-box extent the rt gets —
  so the emphasis tests match their ruby-based refs pixel for pixel, horizontal and vertical. css-text-decor 29.2% ->
  44.0%.

## What changed on 2026-10-31 (third session)

The corpus grew from 16 to 31 areas (every area whose probe pass rate was net-positive was adopted; css-logical and
css-scroll-snap were probed and left out at 0/1 passes). Engine fixes this session:

- `:lang()` rewritten: RFC 4647 extended filtering (wildcard ranges, subtag skipping with the singleton rule),
  comma-separated range lists, quoted-string arguments, CSS escape processing (`:lang(\*-FR)`), and range validation
  (an invalid range invalidates the selector). Selectors area 72.3% -> 77.2%, all 25 lang tests pass.
- Flex column containers: the automatic minimum size (content size suggestion) is now measured even when flex-basis is a
  definite length (the item used to collapse to 0: `flex-basis: 0` + `min-height: auto` + tall content).
- aspect-ratio: min/max block sizes transfer through the ratio to the inline size (`max-height` clamps a
  `width: max-content`); a grid item's transferred size beats align/justify stretch in both axes.
- Gradient stop lengths are clamped to +/- 2^30 LU at parse time (a `calc()` product like 131070000px used to overflow
  the int32 stop encoding).
- Legacy `-webkit-line-clamp`: lines inside BFC descendants are skipped — they render in full and do not count toward N
  (`L->clamp_skip`; verified +6 / 0 losses on the area before the final run).

## What changed on 2026-10-30 (second session)

Counters (`counter-reset/increment/set`, `counter()` in `content`, list markers), CJK/UAX 14 line breaking, `ch`/`ex`/`lh`
units measured from the element's font, `text-transform` (case tables in `wcase.h`), `line-break`, `hyphens`, `text-align-last`,
`tab-size`, `text-overflow` (also strings), `line-clamp` / `-webkit-line-clamp` (incl. a custom block ellipsis string),
`overflow-clip-margin`, `object-position`, `contain: size`, CSS color functions (`lab`, `oklab`, `hwb`, `color()`),
background images/tiling/`background-origin`/`-clip` and SVG backgrounds, `aspect-ratio` (width from a definite height, flex items,
abspos, intrinsic sizes, min-content minimum), `fit-content(<length-percentage>)` and `min-width`/`max-width` with
`min-content`/`max-content`/`fit-content`, a canvas's `width`/`height` attributes are no longer CSS sizes, percentage heights of
replaced elements look through auto-height ancestors, soft wrap opportunities next to atomic inlines (GL/WJ/ZWJ/CM neighbours),
ideographic spaces hang at the line end in every `white-space` mode, `word-space-transform: space | ideographic-space`,
flex auto minimum size from the content, flex stretch of form controls, offsetWidth of inline elements, inline abspos containing
blocks. Harness: `wbrowse` lays out in its wait loop (CSS background images load), script `focus()`, per-process fetch cache key
(parallel runs no longer race), render retries, `WPT_XHT`, `WPT_PORT`, `WBROWSE`, `wpt_diff.py` / `compare_runs.py` / `by_dir.py`.

Writing modes (`writing-mode`, `text-orientation`; logical properties `inline-size`, `margin-inline-start`, ... resolve against the
element's own mode and direction): every box in a vertical mode is laid out by the horizontal code in its own logical frame, against
a copy of its style with width/height and the four-sided properties swapped (`wm_style` in `lay_main.c`); where a box's frame differs
from its parent's, the finished subtree is transformed into the parent's frame (`wm_xform`). `lbox.pst` is the physical style (paint,
finalize), `st` what the parent's layout sees, `st_in` the box's own. Vertical text is painted upright, one glyph per cell (sideways
Latin is not rotated). `direction: rtl`: flex rows, line mirroring in inline formatting contexts (each text fragment keeps its order),
static positions of abspos boxes. `border-image` (source url, slice, width, outset, repeat; not gradients as source) paints nine pieces
as clipped display items (`emit_border_image` in `lay_dl.c`).

Later the same day: element scrolling (`scrollTop` / `scrollLeft` / `scrollTo` / `scrollBy` on scroll containers: offsets live in
`wdom.scr`, `finalize` shifts what a scroll container holds, `wlay_scroll_info` gives the scrollable overflow; `position: sticky` is
resolved there against the nearest scroll container; `background-attachment: local`), WOFF 1.0 web fonts (`woff_to_sfnt` in `font.c`;
WOFF2 / Brotli is not done), `<object data>` / `<embed src>` images, the root background of an SVG image, no-dictionary fallback
breaking for Thai / Lao / Khmer / Myanmar / Javanese / Balinese, `word-break: manual`, `text-overflow` in text fields, Turkic
`text-transform`, the intrinsic width of inline content no longer counts trailing collapsible spaces, percentage heights of replaced
elements resolve through auto-height ancestors, stretched flex items and percentage / aspect-ratio heights, abspos children of a flex
container are aligned like a lone flex item. `text-wrap: balance` is implemented (`lay_ifc` re-lays each paragraph with a narrower
measure) but off (`lay_balance_enabled = 0` in `lay_inline.c`): it lost more WPT tests than it won.
Known gaps worth a look next (biggest reftest counts in brackets): `display: grid-lanes` (css-grid's largest test families:
subgrid 254, track-sizing 160, alignment 138 — a separate display type, not our grid), subgrid (~40 classic-grid tests),
ruby layout + text-emphasis (~200 combined across css-ruby/css-text-decor; the emphasis refs are ruby-based, so ruby has to
land first), predefined @counter-style tables (214), text-decoration skip-ink/inset (~40), WOFF2/Brotli (blocks ic-unit 13,
ch-unit 13 and many css-fonts), bidi reordering + bracket mirroring (blocks pre-wrap-align-center), textarea pre-wrap
alignment, `::selection`/custom highlights (~25), multicol, 2D transforms, real `::first-letter`/`::first-line` styling,
line-clamp with floats / abspos (the BFC-counting case is done), `white-space: break-spaces` details, tab stops after
atomic inlines.

## Notes

- WPT assumes an 800x600 viewport with overlay scrollbars; our engine does
  not reserve scrollbar space, so that matches.
- Ahem (the block font most reftests rely on) loads through our real
  `@font-face` implementation (`font.c` webfont registry, `css_parse.c` @font-face, `wdoc.c` RES_FONT). Units in
  `ch` / `ex` are measured with the element's own font (they were fixed at 0.572 / 0.5 em before: that alone fixed ~100 tests).
- Tests that need `wptserve` dynamic responses or `.any.js` harness files
  are not part of the reftest discovery; only static reftests run. Tests that report through testharness.js
  (`/resources/testharness.js` is not in the sparse clone) only count when they also have a reference.
- `.xht` files are XHTML: the HTML parser takes them (the CDATA wrapper of an XHTML `<style>` is stripped when the sheet is
  added); anything that needs XML well-formedness semantics (`<div/>` closing a div) renders as in HTML.
- wbrowse (the harness binary, not the engine) now lays the page out inside its wait loop, so images that only a layout
  discovers (CSS `background-image`) are fetched before the screenshot, and script `focus()` sets the `:focus` /
  `:focus-within` flags the way the shell does. Before this every CSS background image of every test was missing from both
  the test and its reference.

## Testharness tests (`run_th.py`, 2026-11-14)

This file documents the REFTEST pipeline above. A second, complementary
pipeline runs the tests the reftest discovery excludes by design: tests that
report through **testharness.js** (assert_*/computed-style checks, no
reference page — `resources/` was not in this checkout's sparse set until
2026-11-14, which is why `run_wpt.py` never saw them).

```
# one-time: a second sparse checkout that HAS resources (the reftest one at ~/wpt keeps css fonts tools)
git clone --depth 1 --filter=blob:none --sparse https://github.com/web-platform-tests/wpt.git ~/wpt/wpt
cd ~/wpt/wpt && git sparse-checkout set resources css/support css/css-flexbox css/css-grid css/selectors css/css-values css/css-backgrounds

python3 tests/web/wpt/run_th.py css/css-flexbox css/selectors css/css-values css/css-backgrounds css/css-grid \
    --jobs 6 --out build-host/night/wpt_th_base.txt        # or: make wpt-css
```

How it works: the in-process server (port 8017) serves the checkout with
`/resources/testharness.js` **wrapped** — the real harness plus
`report_th_suffix.js`, which registers result/completion callbacks before any
test runs and prints `WPT PASS|FAIL|TIMEOUT|NOTRUN | <name> :: <message>` to
the console (the harness alone only renders results into the DOM). One browser
per test, killed at `WPT-DONE`; console lines carry the `[js] ` realm prefix,
the parser strips it. One-time gotchas, all hit: wbrowse runs its full
`seconds` page budget per test, so tests cost `seconds` each unless killed at
WPT-DONE; a bare `;` after a method in an object literal is a SyntaxError (the
suffix must parse); this host cleans /tmp aggressively and /mnt/d mtime lag
makes make skip a fresh prelude — keep the checkout in ~ and touch sources
after Windows-side edits.

First pass, 2026-11-14 (baseline `build-host/night/wpt_th_base.txt`):
**1578 tests, 377 pass / 1162 fail / 39 norun** — css-flexbox 37%,
selectors 49%, css-values 13%, css-backgrounds 26%, css-grid 10%. Fixed from
it the same night: computed align-*/justify-*/flex-*/order in getComputedStyle
(CSS Box Alignment names: flex-start → flow-start; justify-content keeps
flex-*), put_len percent rendering ("N%" instead of "0px"; `flex-basis: 0%`
stays a known edge — struct wlen cannot distinguish 0% from 0px, a WL_PCT
type is the real fix), a live indexed CSSRuleList (the old getter built a
fresh array per access, so `const {cssRules} = sheet` went stale after
insertRule — this invalidated ~190 selector parse tests that are otherwise
fine), LayoutUnit-exact getBoundingClientRect (LU/64 floats via
`wdoc_layout_rect_lu`), and the flexbox align/justify space-distribution
remainder (first gaps +1 LU so the last line/item ends at the container edge).
Weakest suites for the next session: css-grid (grid-template-* computed
styles missing, track sizing), css-values (value forms + calc serialization),
css-backgrounds.
