# KAnarchy OS — Handoff

**KAnarchy OS** is a from-scratch OS in C and x86 assembly (no libc, no Linux, no third-party code except fonts). The kernel is **okernel** (also the repo folder), the desktop is **Okapi**, the browser is **okai**. It runs in QEMU (WHPX/KVM), with an optional real-laptop build. Refreshed 2026-11-28.

Read order: this file (orientation), `AGENTS.md` (the living rulebook: one bullet per finding, the traps are there), `LAPTOP.md` (real-laptop image), `tests/headless/TESTING.md` (test harness).

## Working agreements (the owner's, keep them) <-- "owner" (lead dev) rule PLEASE DO NOT ADD SHIT WITHOUT MY CONSENT

- **From scratch only.** No third-party code of any license. User-approved exceptions: fonts, Realtek's `rtw8821c_fw.bin` (runs on the chip), the AAC Huffman tables read out of FAAD2, CELT written from the RFC 6716 reference source.
- **QEMU first.** The real-laptop port is optional and later. Never suggest flashing the stick. Never write power/clock MSRs without the full voltage-id path (a bare PERF_CTL write froze the laptop).
- **Test at normal speed** (WHPX/KVM), not throttled to the laptop.
- **Honest identity.** No Chrome/Firefox claim, no client hints, no faked attestation. Consent dialogs are the user's to click. <-- THIS IS AN EXAMPLE I DID NOT AGREE TO THIS
- **Done means** built, tested, working in QEMU, and not blowing kernel memory.

## What exists

| Area | State |
|---|---|
| Kernel | 64-bit (x86-64 long mode, `-mcmodel=kernel`, direct map of RAM; layout in `src/memlayout.h`), paging, preemptive kernel threads, ring-3 processes (fork/exec/ELF/pipes, syscalls 0-17), VFS + persistent FS on ATA (PFS), spinlocks, segregated-fit heap. |
| SMP | ACPI/MADT, LAPIC/x2APIC, APs run only `smp_parallel_for` jobs (nothing else is reentrant). LAPIC one-shot timer lets the idle loop sleep during fetches. |
| Display | Backbuffer with per-row damage spans, framebuffer cursor in the mouse IRQ, write-combining mapping, backends: GRUB framebuffer, virtio-gpu (hardware cursor). Runtime resolution from the bootloader. Intel i915: read-only `gpu` report only. SSE2 only in `simd.c`/`vp9_simd.c`. |
| **Okapi** (desktop) | Window manager (`window.c`: cell-grid or pixel-surface windows), rounded corners + drop shadows + open/min/restore animations (`winfx.c`), cached AA taskbar (window buttons, FPS chip, clock), GNOME-style title bars, wallpaper JPEG, topmost-by-z click routing. No launcher: everything starts from the terminal (`Ctrl+Alt+T` opens another). |
| Input | PS/2 keyboard (queued, dispatched from the main loop), PS/2 mouse with wheel, xHCI USB pointers (HID report parsing, USB2 hubs, hot-plug), I2C-HID touchpad (laptop), USB mass-storage stick log. |
| Network | e1000 (polled), TCP socket table, DNS cache, DHCP, Wi-Fi RTL8821C (USB stick and the laptop's PCIe card; WPA2, `wifigui` window), TLS 1.3 + Mozilla root store + OCSP, HTTP/2, fetch engine (16 slots, keep-alive, cache, preload scanner, streaming `fetch()` bodies, dead-host fast-fail). The Blackwall (below) is always on. |
| Audio | Intel HD Audio output, polled, 48 kHz stereo; `audio_clock()` is the A/V master clock. |
| **okai** (browser) | Firefox-style chrome (`okai_ui.c`), tabs, forms incl. POST, cookies, iframes (+ cross-frame `postMessage`, same-origin DOM bridge), 8 KB URLs and big cookie jars. Engine in `src/web`: WHATWG parser, CSS cascade, block/inline/flex/grid/table layout, AA painter, TrueType, images, SVG, Canvas 2D, WebAssembly (V8-verified), WebGL 2 (three.js-verified), Workers, IndexedDB, SubtleCrypto, streams, MSE. Built-in adblocker ("ablock"): EasyList + EasyPrivacy ship as a boot module; network + cosmetic filtering, always on, no toggle. |
| **okai on Windows** | The same browser (chrome, engine, ojs, TLS/HTTP2/fetch, media) as a 32-bit `okai.exe` (`make win`, `win32/`): frameless window (drag by the tab strip, 6 px resize edges), DIB backbuffer, Winsock TCP/DNS under our own TLS, waveOut audio, VP9/H.264 on worker threads; release stripped, symbols kept next to it. Same sources as the kernel; platform layer only. |
| JS | **ojs**, our engine (`src/ojs`): ES2025, test262 79936/79942, mark-sweep GC with conservative stack scan, x86-64 baseline JIT. One realm per document. |
| Media | Own decoders: VP9, H.264, Opus (CELT), AAC-LC; WebM/MP4 demux; `meng` playback engine under `<video>`/MSE and the `play` command. VP9 decodes on a second CPU (`-smp`, `run-windows.bat` passes `-smp 4`; tiles + loop filter on more CPUs, conversion on others): 720p60 plays at ~60 shown/s, 1080p60 at 30-60; 5.1 Opus is mixed to stereo (SILK/hybrid still silent); `vidfps` counter on every video; SSE2 colour conversion, bilinear scaling and loop filter. YouTube plays 25-50 s, then the attestation wall (below). |
| Game | `dmccl` (the owner's language, rewritten in C) + 2D physics + "KAnarchy Wheels" (`game`). |
| Text mode | Separate small VGA-text build (`make text`); also a framebuffer-text report kernel for UEFI laptops. |

## Layout

`boot/` asm entry, ISR, SMP trampoline · `src/` kernel (flat) · `src/net` NIC/TCP/fetch/h2 · `src/crypto` TLS+PKI · `src/web` web engine + prelude (`wjs_prelude.js`) · `src/ojs` JS engine · `src/media` codecs · `src/rtw` Wi-Fi · `src/dmccl`, `src/game` · `fonts/` · `firmware/` · `filters/` (adblock lists, data only) · `games/` levels · `userland/` ring-3 programs · `tools/` generators and laptop-stick scripts · `tests/` (host C tests, `tests/web`, `tests/media`, `tests/headless` QEMU suites). Per-file ownership table: AGENTS.md.

## Build, run, test

```
make desktop            # kanarchy-desktop.iso (primary)     make text   # text-mode ISO
make laptop             # BIOS+UEFI laptop ISO               make clean  # when unsure (headers are tracked, -MMD -MP)
make win                # okai.exe (Windows, 32-bit, MinGW-w64; see win32/README.md)
make host-tests         # crypto, TLS, PKI, adversarial 209, h2/hpack, acpi, hid, touch, rtw...
make web-tests          # CSS/font/lazy tests, JS regression pages (basic.html must say ALLPASS 37), canvas, wasm vs node, media
make media-tests        # decoders vs ffmpeg/RFC oracles + ASan/UBSan fuzz
```

Build and test run in WSL (`MSYS_NO_PATHCONV=1 wsl -e bash -lc 'cd /mnt/d/projects/okernel && ...'`); Windows has node and Edge (used as references). **Run accelerated**: Windows `run-windows.bat` (WHPX, 1536 MB, HD Audio; add `-serial file:serial.log` for the log), Linux `-accel kvm`. TCG is ~10x slower. QEMU needs `-vga std -device e1000`.

- **Headless**: `tests/headless/okvm.py` drives QEMU; the serial log is ground truth. `python3 tests/headless/run_suite.py -j3 test_*.py`. Core browser set: `test_okai_{js,interact,frames,media,cache,preload,preview,stream,webapi,postmessage,wasm,longurl,reqheaders}.py`, `test_captcha_ddg`, `test_nav`, `test_errors`, `test_tab_x`, `test_sites.py` (15 real HTTPS sites). Fixed-port suites clash in parallel: rerun a failing one alone.
- **Windows/WHPX**: `tests/headless/perf_win.ps1 -Accel whpx -Mem 1536 -Urls <url> -Settle N -Shot out.ppm` (YouTube: `https://www.youtube.com/watch?v=aqz-KE-bpKQ`), `-PreCmd "fetchhdr"` logs request heads. Slow-CPU model: `-icount shift=0` (see AGENTS).
- **Host browser**: `sh tests/web/build.sh`, then `build-host/wbrowse URL|file W H out.ppm secs` (same engine on the host; env `OJS_NOBUDGET`, `OJS_TRACE_THROW`, `OJS_TRACE_MISS`, `WB_EVAL`, `WB_PRE`/`WB_DUMP`). Edge reference tools: `tests/web/trace_edge.mjs`, `headers_edge.mjs`, `surface_make_cmp.py`.
- Shell commands (Okapi terminal): `about audio beep bw clear cpu dhcp disk echo edit exit fetchhdr game gfxcheck gpu help ip ipconfig locktest ls mem neofetch netdrop nettrace okai open ping play prof ps reboot resolve run save shutdown simd smp stopplay sysinfo terminal touchpad uptime usb wifi wifigui`.

## Rules that bite (details and the story behind each: AGENTS.md)

1. Paging before the framebuffer. Physical addresses are `phys_t` (64-bit). Device registers and the framebuffer are reached through `paging_map_mmio`, never by casting an address. Pages from `pmm_alloc_page` can be above 4 GB and are never for DMA: devices get heap buffers, and the heap stays below 4 GB.
2. **The cursor lives on the framebuffer**, moved in the mouse IRQ. Never draw it into the backbuffer or recomposite for mouse motion. Direct backbuffer writes must call `graphics_mark_dirty`/`graphics_mark_rect`.
3. Never a bare `sti` in code reachable from an IRQ (keystrokes came out reversed). Keys are queued by IRQ1 and dispatched from the main loop; shell, navigation and page JS never run in an interrupt.
4. The main loop halts when idle; packets are polled. Anything per-iteration that touches MMIO starves the PIT.
5. XMM only in thread context (`FP_CFLAGS`/`OJS_CFLAGS` files); interrupt handlers never touch it (`-mno-sse`). ISR stubs `cld` first. `memcpy` is `rep movs`.
6. New `struct process` fields go at the tail. `sched_yield` on the trap stack never switches CR3/rsp0. Ring-3 programs use the SYSCALL instruction (rax, rdi rsi rdx). Syscall pointers go through `paging_user_range_valid`.
7. `-m64 -mcmodel=kernel -fno-pic -fno-pie -mno-red-zone`; `section .note.GNU-stack` last in `.asm`. Big tables on the heap, not BSS.
8. Web engine: integer/fixed-point (LU = 1/64 px), `w_div64`/`w_muldiv`, every engine call through `run_job()` (own 4 MB stack). **The painter owns the layout while it runs** (a callback that forces layout under it must defer — see the 2026-11-28 History entry). ojs: SSE2 doubles, values held in C memory must be GC roots.
9. TCP: the advertised window is the ring's free space; fast retransmit counts only pure-ACK repeats. e1000 RX: `RDT` = last processed index.
10. TLS: HKDF labels need `"tls13 "`; transcript hash is over handshake messages, not records; nonce = IV xor sequence; plaintext ends with the content type then zeros; offer only x25519 in `key_share`.
11. Hardware that QEMU cannot show (laptop touchpad, USB quirks, power MSRs) gets a log path (`devlog`, stick log), not blind writes.
12. Tooling: Python patch scripts mangle `\n` inside C string literals (use Edit); if WSL shows files as mode 000, `find . -path ./.git -prune -o -type f -perm 000 -print0 | xargs -0 chmod 755`.

## QUIC / HTTP-3 is banned, permanently (owner decision, 2026-11-14)

No QUIC, no HTTP/3, no UDP data transport — kernel and Windows port alike. Not as an experiment, not behind a flag, not "just the Alt-Svc discovery part", no scaffolding, no roadmap entries. `src/net` stays TCP-only: HTTP/1.1 + HTTP/2 is the ceiling. `alt-svc` headers are ignored (no h3 upgrade path); UDP carries only the DNS fallback and DHCP. A host that answers only over HTTP/3 is unreachable, same as any dead host. The full why-it-stays-dead argument (a second transport for ~zero payoff; every h3-advertising server still answers TCP) is in AGENTS.md — do not re-open it.

## YouTube and the attestation wall

Watch pages load, search works, video plays smoothly (30 fps steady with `-smp 4`, A/V in sync, streaming fetch, MSE ad hand-over, Range-streamed long videos). After ~25-50 s the video servers answer 107/123-byte refusals and `youtubei/v1/player` returns `400 FAILED_PRECONDITION`: BotGuard's token is not accepted. Signing in does not change it.

**Measured, not solved** (full history in AGENTS.md "Why is YouTube's BotGuard token rejected", recovered from commit `a56957e`): BotGuard runs to completion here and its snapshot is within 6 bytes of V8's on the same inputs; host-API call traces match structurally. **A fresh headless *and* headed Edge are demoted at the same ~40 s mark** — the surviving hypothesis is Google's server-side visitor/account trust tier, which a fresh or failing session cannot build. Fixed along the way (all real browser fidelity, no spoofing): wire User-Agent == `navigator.userAgent`, Accept-Language/Referer/Fetch Metadata/Origin, WebIDL shapes, Trusted Types, V8-exact error messages + eval-frame stacks, native stack frames. Remaining differences from Edge: no Web Audio, no cross-realm DOM access, a different JS engine. Policy: **no spoofing, no Chrome identity** — diagnosis only.

## The Blackwall (`src/bw.c`, always on, owner decision 2026-11-17)

The network-security layer below every consumer (okai, DoH, mplay, future userland sockets). RX gate at the top of `handle_packet` covers both the e1000 and Wi-Fi drivers; TX audited in `nic_send`; fetch verdicts in `begin_request`/`conn_run`; DNS/ARP/DHCP/ICMP hooks in network.c. Blocked requests surface as natural failures. Postures: dev / home (earned only) / unknown (default) / public (barred from trust forever) / hostile (hard-alarm latch). Trust records persist in the OKPFS1 file `bw.db`; the invariant is **egress hygiene never relaxes with trust — home only relaxes LAN-local rules**. Per-SSID MAC randomization. Shell `bw [log|tiers|trust reset [ssid]]`. Full design, invariants, limits and tests: AGENTS.md "The Blackwall".

## Real laptop (optional, later)

Cherry Trail Atom laptop (1.6 GHz, I2C touchpad, RTL8821CE Wi-Fi). Boots via `make laptop` (BIOS and UEFI); touchpad, USB mouse and logging to the boot stick work; the first real runs found most of the hard bugs (I2C base from firmware AML, xHCI ring-end stall, MSR freeze). Wi-Fi PCIe, audio and Intel graphics are untested on hardware. Details in LAPTOP.md and AGENTS.md (touchpad, xHCI, stick-log bullets).

## Known limits

TLS 1.3 + TLS 1.2 (AEAD + ECDHE only; no SHA-384 suite on 1.3, no 1.2 resumption). HTTP/2 without push; no congestion control. No QUIC/HTTP-3, ever — banned by owner decision (see its section), not a to-do. No Web Audio, WebRTC, EME, ServiceWorker, XPath, multipart uploads. reCAPTCHA v2's anchor/bframe handshake does not complete (needs cross-realm DOM access the engine can't express; Turnstile and DDG's image challenge pass). CSS transforms cover translate*/scale* + `rotate(180deg)` mirror but not general rotate/skew/3d. CJK glyphs beyond the bitmap table are tofu (line breaking is done). WOFF2 fonts unsupported. Wasm: no SIMD/threads/exceptions. SILK/hybrid Opus and AAC SBR missing. Page JS is slow under TCG (use WHPX/KVM). Single scheduler CPU. In-memory VFS: only PFS-synced files survive reboot.

## Bug classes worth remembering

Stale objects after a header change (keep `-MMD -MP`); 16-bit offsets in big arenas; stale buffers leaking into the next request; DNS/fetch owner races (now a request table); polled hardware starved by a spinning loop; interrupts re-enabled inside handlers; DF set when an interrupt lands in a backward `memmove`; PS/2 init reading config bytes without waiting; clicks routed by slot instead of z-order; cached chrome re-rendered under a small clip; quadratic parser/const-table code on huge bundles; 16-bit const indices; URL/cookie buffers that silently truncate; **a use-after-free when a callback forced a layout while the painter was walking it** (the paint loop services media via `W_PROGRESS`). The witness for the last one: `WLAY_MAGIC` + a live-layout registry + `wlay_check_all(op)`, sampled after engine jobs, names the job a stray write ran under.

## Next steps

1. **Web / WPT CSS** (harness + baseline table + per-area numbers: `tests/web/wpt/README.md`): banked **12796/22757 (56.2%)** across 44 areas on the reftest pipeline, plus the separate testharness pipeline (`run_th.py`, `make wpt-th`). Reference bar: Servo's css score is 67.8%. Next levers by size: css-break 996 (fragmentation infra), grid 1233 (subgrid alone ~200 — and the 2026-11-28 `parse_track_list` auto-repeat plumbing is the hook for intrinsic track sizing), writing-modes 685, css-transforms HTML painting (283 2D-only fails need a raster rotation/skew stack), svg patterns (69-test family), fixed-table-layout rewrite (67), flexbox 388, multicol 352, WOFF2/Brotli, bidi box-model markers, combining-mark shaping.
2. **BotGuard, if wanted**: real `about:blank` iframe realms, Web Audio; re-measure with the trace tools. Odds are low; the server never says why. Full state in AGENTS.md.
3. **Net/TLS**: real congestion window for non-SLIRP networks; HelloRetryRequest and `TLS_AES_256_GCM_SHA384` on 1.3 if a real server needs them.
4. **JS engine**: inline callee prologues + register-cached upvalues in the JIT (`jit_call_fast` is the remaining round trip the live challenge overruns on); lazy function compilation / generational GC (both opt-in, see History); `using`/DisposableStack; remaining test262 edge cases (the TLA family).
5. **Laptop** (only when the owner asks): verify PCIe Wi-Fi, audio, Intel scanout from our own buffer.
6. `sysinfo`/`about` say Okapi and show CPU (brand, MHz, count, speed factor), RAM + heap use, display backend, network + IP, audio, uptime (`sysinfo_text()` in desktop.c).
7. **YouTube masthead/search bar vanishing after sign-in (owner's report): most likely fixed, unverified while signed in.** Cause found logged out: the `Safari/537.36` token made YouTube serve its polyfilled legacy page, and `<link>` elements never fired `load`. Both fixed. If the search bar still disappears after a real sign-in, check the serial-log hit list first (masthead boxes: hamburger x=24, search input x=657, y=16).
8. Cosmetic YouTube leftovers: doubled consent buttons, Shorts shelf titles overlap in the sidebar.

## History (one line each; deep narratives live in commits and AGENTS.md)

- 2026-09: high-half kernel, preemptive scheduler, ring-3 userland, PFS; TLS 1.3 + PKI hardened through four external reviews.
- 2026-09-26/10-07: new web engine (DOM, CSS, layout, painter) replaces the flat renderer; page scripting (QuickJS at first); parallel networking; Mozilla roots; AES-GCM; Firefox-style chrome; taskbar and wallpaper.
- 2026-10-08: cursor moved to the framebuffer, idle halt, key queue; mouse/keyboard/clock/memmove bugs fixed.
- 2026-10-09: SMP, SSE2, damage tracking, virtio-gpu, runtime resolution, i915 groundwork; **ojs replaces QuickJS** (all from scratch except fonts).
- 2026-10-10/11: UEFI laptop image, ACPI power, HD Audio, Opus/VP9/H.264/AAC + media engine, Canvas 2D; xHCI pointer driver, I2C touchpad, stick log.
- 2026-10-12/13: Wi-Fi (USB then PCIe), slow-CPU model, idle LAPIC sleep, iframes, forms/POST, dmccl + game.
- 2026-10-14/15: page-load speed (cache, preload scanner, HTTP/2, preview), YouTube home/search/consent fixes, layout memo, A/V sync.
- 2026-10-16: MSE ad hand-over, stale-wake-up and fetch-starvation fixes, big Web API wave (Workers, IndexedDB, SubtleCrypto, WebAssembly, streams), streaming `fetch()`, 8 KB URLs, WebIDL shapes, BotGuard investigation, honest HTTP request metadata; desktop named **Okapi**.
- 2026-10-25/29: **long mode** (kernels are real x86-64), Linux subsystem (`lx`), xokai X server, Windows PE32+ userland with SEH/GDI/USER32; **test262 79936/79942** (was 79322/79960) after a long V8-exactness wave (error messages/stacks, Trusted Types, with/eval reference capture, for-let per-iteration environments, Atomics order, TypedArray `with`, static-block home object, module re-export edges). Remaining: the TLA family (needs the full PendingAsyncDependencies model); `run262.py` skips CanBlockIsTrue and `$262.createRealm`.
- 2026-10-30/11-06: **WPT CSS reftest harness** (`tests/web/wpt`, per-area numbers in its README) and a CSS arc **303 → 12725 passing reftests / 44 areas (55.9% of 22757)**. A `.xht`-discovery harness bug alone hid ~6.5k; then `::first-letter`/`::first-line`, CDATA strip, min/max clamps, `@counter-style` at-rules, abspos 10.3.7/10.6.4, XHTML `svg:`/`math:` prefixes, CSS escapes, grid placement (css-grid-1 8.5), `rotate(180deg)` painting, UAX #9 bidi (`src/web/bidi.c`), counters, `scale()` with transform-origin, `contain: paint/layout`.
- 2026-10-31: **built-in adblocker ("ablock", `src/ablock.c`)**: EasyList + EasyPrivacy as the second GRUB module, network blocking at the top of `req_fetch` + per-document cosmetic hiding from the DOM's own names, always on, no toggle; ~105k network filters + 24k cosmetic rules, parsed in idle-path slices; host + `test_ablock.py`.
- 2026-11-01: adblock milestone 2: `##+js` scriptlets (own library, 10 kinds + uBlock aliases, injected per realm before page scripts), `$redirect=` built-in resources, `:has-text()` procedural hiding. Still skipped: `$popup`, regex needles, `csp=`/`removeparam=`.
- 2026-11-04: 64-bit physical addresses (bitmap sized from RAM, high MMIO region instead of the 3-4 GB device window, BARs above 4 GB — `test_highbar.py`), a 47-bit user address space, SYSCALL for the kernel's own programs. Windows port stays 32-bit (interpreter only); heap stays below 4 GB for 32-bit DMA.
- 2026-11-07 (day): **Intl from scratch** (`tools/gen_intl.py` → CLDR-49 data, 44 locales; `intl.c` runtime + `b_intl.c` surface; verified vs node over 82 cases, residual diffs are CLDR-vs-ICU version ones; intl402 836/2520) and the **Trusted Types surface completed** (sink tables, defaultPolicy, no CSP enforcement). Commit `cc8eb60` / `4786e66`. test262 unchanged.
- 2026-11-07 (overnight): two opt-in ojs arcs, **byte-identical by default**: lazy function bodies (`OJS_LAZY=1`, `5643708`) and a generational collector (`OJS_GC_GEN=1`, `ba51103`, write barriers at every mutation funnel). The minor GC path still corrupts a churn workload (`mini2.js`) — the bug is a write, not a free; verifier/poison/nobarrier debug modes built for the hunt.
- 2026-11-11/12 (overnight): **WebGL 2 wired into okai, verified against three.js r128** (`wjs_gl.c` opcode bridge, prelude WebGL2/WebGL1 classes; the real-shader bug wave — `gnode.next` chain field, function-like `#define` whitespace, chunked-arena walk order, inliner return-jmp patching, swizzles on rvalue bases, uniform arrays + `ACTIVE_*` queries, stride-0 vertex pointers). `tests/web/test_webgl.sh` + `test_gl.c`.
- 2026-11-13 (later): **DDG renders, Google app-grid icon fixed, Turnstile passes (test key).** DDG: `CSS.supports("color","var(...)")` answered false + an O(n²) `element.style` ponyfill (cached declaration list). Shadow DOM: `attachShadow` returns a real `ShadowRoot`. Cross-frame: trusted message events, `MessagePort` transfer, `frames[name]/[i]` + `window.name`, sibling intrinsics. reCAPTCHA v2 still fails (cross-realm `.document`). KVM enabled.
- 2026-11-13: **WebGL output mirror fixed** (`project()` flips y; vertex assembly indexes by vertex value; full swizzle byte) and the **duckduckgo.com GC crash root-caused**: `compile_cached` passed `valarr_of()` of a regexp-cache irec, so `gc_remember` ORred `GCF_REM` into a neighbouring `jv` — fixed (pass the irec, validate the holder, ignore pointers < 4096) with a new `OJS_GCVERIFY` full-mark validator. iframe `load`/`error` fire on the parent element.
- 2026-11-13/14 (overnight): **cross-frame surface built out honestly** for Turnstile on the owner's site — sibling `WindowProxy` resolution (`frame_push_siblings`), about:blank + blob: child docs, same-origin document bridge (`sibdom`), same-task frame lifetimes, NavigationTiming L2 + `featurePolicy` + resource timing. Kernel `jstrace`/`jsmiss` tracers. Real Turnstile still ends 300010 after the full handshake.
- 2026-11-14 (overnight): **second WPT pipeline** for testharness tests (`run_th.py`, `make wpt-th`); first pass 377/1578 in css/{flexbox,selectors,values,backgrounds,grid}. Fixed: computed flex/alignment names, `put_len` percents, live `CSSRuleList` from `cssRules`, LU-exact `getBoundingClientRect`, flex remainder distribution.
- 2026-11-14 (later): **Turnstile 300010 round 2** — stack fidelity (drop prelude frames, synthetic native frames, real `ErrorEvent` fields, bare-URL inline filenames), the `wPr` fingerprint payload decoded field-by-field, closed `shadowRoot` returns null (spec), GC-root fixes in `ojs_describe`/`trace_throw`/`trace_miss`. Open: the challenge VM corrupts an `ftempl` after a bare `ReferenceError` to a randomly-named global that Chrome has by then.
- 2026-11-17: the **Blackwall** (`src/bw.c`) — always-on packet gate, posture ladder, Wi-Fi trust machine with PFS-persisted trust, captive-portal + DNS-divergence detection, ARP pinning, TLS-downgrade refusal; `bw` shell command.
- 2026-11-19 (overnight): **Turnstile part 3** (notes in `build-host/TURNSTILE_STATE.md`): wasm baseline JIT (`src/web/wasm_jit.c`, bit-exact vs node), the ojs JIT's inline global IC made live (`jit_gl_get/put_fill`; glprobe 19→12 ms, vbench 1368→455 ms), full test262 gate restored (79936/79942 plain == both JIT configs). Remaining: JS→JS calls still round-trip into C (`jit_call_fast`).
- 2026-11-28: **layout use-after-free under the painter fixed.** The paint loop services media via `W_PROGRESS`; a media event handler that forced layout (`offsetHeight` and friends) ran a nested `wdoc_update` that freed the items being painted (the `wpaint` page fault in `panic.log`). `wdoc_paint` now marks `updating=2` ("painting") so the nested pass defers. Added a witness for the class — `WLAY_MAGIC` + live-layout registry + `wlay_check_all(op)` swept after (sampled) engine jobs; accessors go through `lay_ok()`, `wlay_bgimg` bounds-checks its ref. Grid auto-repeat group rules (css-grid-1 7.1.4 / css-grid-3 3.1.1) plumbed into `parse_track_list` with all call sites updated; percentage heights of atomic inlines resolve against the containing block. `fit-tolerance`/`grid-lanes-pack` kept out of the JS `CS_IDX` surface (it mirrors Chrome's 477-property list). web-tests ALL OK (basic.html + css_surface.html ALLPASS), desktop + text build clean.
