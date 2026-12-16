# KAnarchy OS — Handoff

**KAnarchy OS** is a from-scratch x86-64 OS in C and assembly: kernel **okernel**, desktop **Okapi**, browser **okai**. No libc, no Linux, no third-party code except approved data/fonts (see below). Runs in QEMU (WHPX/KVM), with an optional real-laptop build. **Refreshed 2026-12-15.**

Docs: this file is the overview/orientation, `AGENTS.md` is the living rulebook (traps + per-file ownership), `lx/README.md` covers the Linux/Windows subsystem, `LAPTOP.md` the laptop image, `tests/headless/TESTING.md` the test harness. **Never create a README** (see `AGENTS.md`).

## Working agreements

- **From scratch only.** No third-party code. Approved exceptions: fonts; Realtek `rtw8821c_fw.bin` (firmware for the Wi-Fi chip); AAC Huffman tables from FAAD2; CELT written from the RFC 6716 reference source; EasyList/EasyPrivacy adblock lists; Unicode/CLDR data tables.
- **QEMU first.** The real-laptop port is optional and later. Never suggest flashing the stick. Never write power/clock MSRs without the full voltage-id path (a bare `PERF_CTL` write froze the laptop).
- **Test at normal speed** (WHPX/KVM), not throttled to the laptop.
- **Done means** built, tested, working in QEMU, and not blowing kernel memory.
- **No unrequested additions.** Don't add things without consent, and don't refer to the user as "owner".

## What exists

| Area | State |
|---|---|
| Kernel | x86-64 long mode (`-mcmodel=kernel`, direct map of RAM, layout in `src/memlayout.h`), paging, preemptive kernel threads, ring-3 processes (fork/exec/ELF/pipes, syscalls 0-18), KAnarchy VFS `/k:<folders>/<file>`, persistent OKPFS1 on ATA, spinlocks, segregated-fit heap. Crash records/panic screen and installed-disk recovery (`make disk`, `tests/headless/test_recovery.py`). |
| SMP | ACPI/MADT, LAPIC/x2APIC, APs only run `smp_parallel_for` jobs (never the scheduler, windows, serial or okai). LAPIC one-shot timer lets the idle loop sleep during fetches. |
| Display | Backbuffer with per-row dirty spans; cursor is on the framebuffer (moved in the mouse IRQ); write-combining mappings. Backends: GRUB framebuffer (`-vga std` fallback), virtio-gpu (zero-copy scanout + hardware cursor), i915 scanout takeover + hardware cursor on the laptop (`noi915` opts out). Runtime resolution from GRUB; virtio-gpu adopts the host GTK drawing-area height for 1:1 rendering. FP/SSE2 code runs only in thread context; ISR-reachable code is `-mno-sse`. |
| **Okapi** (desktop) | Window manager (`window.c`: cell-grid or pixel-surface windows), rounded corners + drop shadows + open/min/restore/close animations (`winfx.c`), GNOME-style title bars, JPEG wallpaper, `/k` desktop icons, floating dock (terminal/browser/files launchers, clock, FPS chip; minimized windows fly into their app slot), file manager (`fileman.c`), editor. `Ctrl+Alt+T` opens a terminal. |
| Input | PS/2 keyboard (IRQ queues, main loop dispatches with modifier state), PS/2 mouse + wheel, xHCI USB pointers/hubs/hot-plug with HID report-descriptor parser (USB tablet), I2C-HID touchpad (SYNA3602 on the laptop), USB mass-storage stick log. |
| Network | Polled e1000 or Realtek RTL8821C USB Wi-Fi (WPA2-PSK, `wifigui`). TCP socket table (window scaling, SACK, 64 OOO slots), DNS over HTTPS first then UDP fallback, DHCP, `src/net/fetch.c` (16 slots, keep-alive, cache, preload scanner, streaming bodies). TLS 1.3 + TLS 1.2 (ECDHE X25519/P-256/P-384, AEAD), Mozilla root store, OCSP staples, HTTP/1.1 + HTTP/2 (TCP only — no QUIC/HTTP-3). Adblocker `ablock` (EasyList + EasyPrivacy as a GRUB module; network + cosmetic + scriptlets + `$redirect=` + `:has-text()`, always on). Always-on **Blackwall** network policy (`src/bw.c`). Anti-DPI TCP desync (`src/net/desync.c`, `bw desync`). |
| Audio | Intel HD Audio (`hda.c`) or QEMU AC'97 (`ac97.c`), polled 48 kHz 16-bit stereo ring with dirty/underrun handling; `audio_clock()` is the A/V master clock; `audio_rate.c` observes card speed only. `/dev/dsp` (`src/lx_snd.c`) gives the newest opener the card, freezes older streams, and queues around the card's recent play-position burst (`audio_burst_frames() + 1440`, clamped 2400..16384). WASAPI/DirectSound feed it. `run-windows.bat` uses AC'97 + a 40 ms SDL buffer (QEMU's HD Audio model runs fast on Windows; 120 ms SDL buffered ahead and gave >0.5 s lag). |
| **okai** (browser) | Firefox-style chrome (`okai_ui.c`), tabs, forms incl. POST (no multipart), cookies, iframes + cross-frame `postMessage`/`MessagePort`, Shadow DOM, 8 KB URLs, ~9.8 KB cookies. Engine `src/web`: WHATWG parser, CSS cascade/layout (block/inline/flex/grid/table), 2D + 3D transforms (no `preserve-3d`), AA painter, TrueType + WOFF1 fonts, images, SVG, Canvas 2D, WebGL 2/1 (software rasterizer; three.js r128 verified), WebAssembly 2.0 subset + SIMD + baseline JIT, Workers, IndexedDB/Cache, SubtleCrypto, streams, MSE, Trusted Types surface, Intl (44 locales, CLDR 49). Built-in adblock. One realm per document. |
| **Linux/Windows (`lx`)** | x86-64 Linux ELF programs (static/PIE/dynamic `PT_INTERP`) run in ring 3 with their own syscall ABI, signals, futex/threads, sockets, epoll/eventfd/timerfd, tty, `/dev/fb0` + `/dev/input`, and freestanding X server `xokai` (`lx/xsrv/`; DOSBox 0.74 runs under it). `/dev/okwin` is the native window device. x86-64 Windows PE32+ programs run with our own DLLs in `lx/win/` (kernel32, msvcrt, user32, gdi32, comctl32, comdlg32, shell32, version; SEH; resources; D3D11, DXGI, WASAPI/DirectSound). Real x64 Windows games run in Okapi windows (`lx /k:games:deltarune/DELTARUNE.exe` or shell `deltarune`; D3D11/DXGI shader path, WASAPI/DirectSound audio). `tools/lx/build_root.sh` packs the product `lxroot.tar` as a GRUB module; `build_tests.sh` adds host test inputs. |
| **okai on Windows** (standalone) | `win32/`, `make win` → `build-host/okai.exe` (stripped) + `okai-debug.exe`: standalone hosted build of the same browser/engine/TLS/media (frameless window, DIB backbuffer, Winsock, waveOut; interpreter only, no JIT). See `win32/README.md`. Running Windows software inside KAnarchy is `lx` above. |
| JS | **ojs** (`src/ojs`, see `src/ojs/README`): ES2025, test262 **79936/79942** (remaining: TLA family), mark-sweep GC with conservative C-stack scan, parallel marking for heaps ≥ 24 MB, x86-64 baseline JIT (tiered, threshold 40 calls; off on host), Intl, one realm per document. |
| Media | Own decoders: VP9, H.264 Baseline/Main/High progressive 8-bit, Opus CELT (SILK/hybrid frames decode as silence), AAC-LC (no SBR); incremental WebM/MP4 demux; `meng` playback under `<video>`/MSE and shell `play`. VP9 decodes on worker CPUs (`-smp`; `run-windows.bat` uses `-smp 4`): 720p60 ~60 shown/s, 1080p60 30-60 under WHPX; SSE2 colour conversion/scaling/loop filter; `vidfps` overlay. |
| Game | `dmccl` (own language, reference in `src/dmccl/README.md`, rewritten in C) + 2D rigid-body physics + KAnarchy Wheels (`src/game/`, `src/gamewin.c`, `games/*.dmccl`; shell `game`). Tests: `sh tests/dmccl/run.sh`, `sh tests/game/run.sh`, `tests/headless/test_game.py`. |
| Text mode | Separate small VGA-text build (`make text`); also a framebuffer-text hardware report kernel (`make laptop` menu entry). |

## Layout

`boot/` asm entry, ISR/IRQ trampolines, AP trampoline · `src/` kernel (flat; `src/net`, `src/crypto`, `src/web`, `src/ojs`, `src/media`, `src/rtw`, `src/dmccl`, `src/game`) · `lx/` Linux/Windows runtime (`src/lx*.c`, `lx/win` DLLs, `lx/xsrv` X server, `lx/src` own programs) · `win32/` standalone okai Windows build · `userland/` ring-3 programs (generated headers included) · `fonts/`, `firmware/`, `filters/` (data) · `games/` levels · `tools/` generators, PE chain, disk/stick/lx scripts · `tests/` host/web/media/ojs/headless suites. Per-file ownership table: `AGENTS.md`.

## Build, run, test

```sh
make desktop            # kanarchy-desktop.iso (primary)
make text               # kanarchy-text.iso
make laptop             # BIOS+UEFI laptop ISO
make disk               # installed-disk image with recovery partitions
make win                # build-host/okai.exe (standalone okai Windows build; see win32/README.md)
make host-tests         # crypto/TLS/PKI, h2/hpack, ablock, bw, desync, acpi, hid, touch, rtw, i915...
make web-tests          # CSS/font/lazy, JS regression pages (basic.html ALLPASS), canvas, wasm, media, webgl
make media-tests        # decoders vs ffmpeg/RFC oracles + ASan/UBSan fuzz
make tls-interop        # OpenSSL + hostile TLS 1.2 server
```

Other kernels/images: `make kanarchy-highbar.iso`, `make kanarchy-x2apic.iso`, `make kanarchy-i915test.iso`, `make kanarchy-res.iso`, `make wpt-th`. `make clean` when unsure (headers are tracked with `-MMD -MP`).

Build/test run in WSL: `MSYS_NO_PATHCONV=1 wsl -e bash -lc 'cd /mnt/d/projects/okernel && ...'`; Windows has node and Edge for reference comparisons. **Run accelerated**: Windows `run-windows.bat` (WHPX, fallback TCG; `-smp 4`, 8120 MB, virtio-gpu, xHCI USB tablet, e1000 slirp, AC'97 on a 40 ms SDL buffer). `-Ics` selects the TAP+ICS setup (UAC; for TCP desync testing); extra args pass to QEMU (e.g. `-serial file:serial.log`). Linux `-accel kvm`. TCG is ~10x slower. QEMU: `-vga virtio -device e1000`; `-vga std` is the GRUB framebuffer fallback; on the laptop i915 scans out at boot.

- **Headless**: `tests/headless/okvm.py` drives QEMU; the serial log is ground truth. `python3 tests/headless/run_suite.py -j3 test_*.py`. Core browser set: `test_okai_*.py`, `test_nav`, `test_errors`, `test_sites.py` (15 real HTTPS sites; plain-HTTP fallback counts as failure). Also `test_lx_*.py`, `test_winfx.py`, `test_recovery.py`, `test_bw.py`, `test_captcha.py` (online). Fixed-port suites clash in parallel: rerun a failing one alone.
- **Windows/WHPX**: `tests/headless/perf_win.ps1 -Accel whpx -Urls <url> -Settle N -Shot out.ppm` (flags: `-Mem`, `-Smp`, `-PreCmd`, `-ClickAt`, `-ShotAt`, `-Display`, `-Vga`, `-AudioWav`, `-AudioCard ac97|hda`, `-StampVid`, `-Prof`). Slow-CPU model `-icount shift=0` is only for the laptop case. Real-mouse hover repro: `hover_win.ps1`.
- **Host browser**: `sh tests/web/build.sh`, then `build-host/wbrowse URL|file W H out.ppm secs`. Env: `OJS_NOBUDGET=1`, `OJS_JSPROF=1`, `OJS_TRACE_THROW`, `OJS_TRACE_MISS`, `WB_BODY`, `WB_EVAL`/`WB_EVAL_WAIT`, `WB_DUMP`, `WB_QUIET`, `WB_NOMEMO`, `WB_OFFLINE`. Edge reference helpers: `tests/web/compare.py`, `tests/web/surface_make_cmp.py`, `tools/ui/edge_*.mjs`.
- **Shell**: `help` lists everyday commands (`okai`, `files`, `edit`, `lx`, `deltarune`, `wifigui`, `game`, `play`, `ls`/`cd`/`mkdir`/`mkfile`, `about`, `neofetch`...); `help --a` lists advanced ones (`gpu`, `bw`, `jit`, `gcpar`, `audio`/`beep`/`audiorate`, `cpu`, `smp`, `simd`, `damage`, `prof`, `disk`, `wifi`, `usb`...).

## Rules that bite (details and stories: `AGENTS.md`)

- Paging before the framebuffer; device registers/framebuffer go through `paging_map_mmio`, never a cast pointer. `pmm_alloc_page` may return RAM above 4 GB and is never for DMA; heap + image stay below 4 GB.
- The cursor lives on the framebuffer, moved in the mouse IRQ; never draw it into the backbuffer. Direct backbuffer writes must call `graphics_mark_dirty`/`graphics_mark_rect`.
- Never a bare `sti` in code reachable from an IRQ (save/restore IF). Keys are queued by IRQ1 and dispatched from the main loop; shell, navigation and page JS never run in an interrupt. ISR/IRQ stubs `cld` first.
- The main loop halts when idle (`okai_wants_cpu`); hardware is polled; per-iteration MMIO starves the PIT. Engine calls go through `run_job()`; the painter owns layout (`W_PROGRESS` pumps media; nested layout requests defer while `updating=2`).
- Compiler flags: `-m64 -mcmodel=kernel -fno-pic -fno-pie -mno-red-zone`; `.note.GNU-stack` must be the last section in `.asm`. XMM/SSE2 only in thread-context files (`FP_CFLAGS`/`OJS_CFLAGS`); interrupt handlers never touch XMM. Big tables on the heap, not BSS. `memcpy/memset/memmove` are inline `rep` asm.
- New `struct process` fields go at the tail. `sched_yield` on a trap stack only resets the slice; `process_switch` is for handoff points. Ring-3 programs use SYSCALL (ABI 0-18); every user pointer goes through `paging_user_range_valid` first.
- Web engine integer/fixed-point only (`LU = 1/64 px`, `w_div64`/`w_muldiv`; exceptions `wcanvas.c`, `wasm.c` use doubles). ojs: NaN-boxed values, pointers keep 48 bits, values kept in C heap memory must be GC roots (`ojs_add_root*`). Keep `tests/ojs/ic_semantics.js` passing under `OJS_GCSTRESS`; JIT changes must keep test262 failing set identical under all JIT configs.
- TCP: advertised window = ring free space; fast retransmit counts pure ACKs only; keep-alive reuse requires `tls_state_mark_complete()`. TLS: HKDF labels need `"tls13 "`; transcript hash covers handshake messages; nonce = IV xor sequence; 1.3 offers only X25519 key share (no HelloRetryRequest).
- SMP jobs may `kmalloc`/`kfree` and use SSE/x87; never take `pub_lock` inside an `smp_parallel_for` item on the boot CPU. Hardware QEMU cannot show gets a log path (`devlog`, stick log), not blind writes. Tooling traps (WSL/Windows paths, CRLF, Python patch scripts, mode 000): see `AGENTS.md`.

## QUIC / HTTP-3 is banned, permanently (2026-11-14)

Never implement QUIC, HTTP/3 or any UDP data transport — kernel and Windows/lx alike. Not as an experiment, not behind a flag, not "just the Alt-Svc part", not for speed, no scaffolding, no roadmap entries. `src/net` stays TCP-only: HTTP/1.1 + HTTP/2 is the ceiling. `alt-svc` headers are ignored; UDP is DNS fallback + DHCP only. A host that only answers over HTTP/3 is unreachable. Full rationale: `AGENTS.md`.

## The Blackwall (`src/bw.c`, always on, 2026-11-17)

Network-security layer below every consumer (okai, DoH, mplay, future userland sockets). RX gate at the top of `handle_packet` covers e1000 and Wi-Fi; TX audited in `nic_send`; fetch verdicts in `begin_request`/`conn_run`; DNS/ARP/DHCP/ICMP hooks in `network.c`. Blocked requests fail naturally (never return -1 where callers retry). Postures: dev (QEMU slirp), home (earned: ≥8 sessions over ≥4 days on one SSID/BSSID, unchanged RSN fingerprint, no alarms/portal), unknown (default: plain UDP DNS + plain HTTP documents refused, ARP/DHCP pinned), public (open or ever-portal networks; barred from trust forever), hostile (hard-alarm latch until next lease/session). Trust records persist in OKPFS1 `bw.db`; invariant: **egress hygiene never relaxes with trust — home only relaxes LAN-local rules**. Per-SSID MAC randomization; captive-portal + DNS divergence detection; TLS downgrade refusal. Shell `bw [log|tiers|trust reset [ssid]]`, `bw desync ...`. Tests: `tests/test_bw.c`, `tests/headless/test_bw.py`; full details/invariants in `AGENTS.md`.

## Real laptop (optional, later)

Cherry Trail Atom laptop (1.6 GHz, SYNA3602 I2C touchpad, RTL8821C-series USB Wi-Fi, 1366x768 panel). `make laptop` boots BIOS and UEFI (report kernel + desktop entries). Touchpad, USB mouse (incl. behind a USB 2 hub), Wi-Fi, stick logging, and Intel graphics scanout takeover + hardware cursor work on hardware (`noi915` / GRUB entry 2i restores the bootloader framebuffer). Audio is untested on hardware; no hard disk access there. Details: `LAPTOP.md` and `AGENTS.md`.

## Known limits

- TLS 1.3 + TLS 1.2 (AEAD + ECDHE only; no TLS 1.3 SHA-384 suite or HelloRetryRequest, no TLS 1.2 resumption/renegotiation). HTTP/2 without push; no real congestion control yet. No QUIC/HTTP-3, ever.
- Web APIs missing: WebAudio, WebRTC, EME, ServiceWorker, XPath, `navigator.userAgentData`, multipart uploads, cross-realm DOM access (in-engine reCAPTCHA v2 handshake fails; Turnstile passes; Google `/sorry` works through the host bridge when running). Trusted Types surface exists without CSP enforcement.
- CSS transforms cover translate/scale, general 2D rotate/skew/matrix, and 3D perspective()/rotateX/Y/rotate3d/matrix3d/translateZ (rendered via homography), but **not** `transform-style: preserve-3d`; individual `rotate` property missing; border triangles paint as rectangles; CJK glyphs beyond the bitmap table are tofu (line breaking works); WOFF1 yes, WOFF2/Brotli no.
- Wasm: 2.0 subset + SIMD + baseline JIT; no threads/atomics, exceptions, tail calls, GC, memory64. Opus CELT-only (SILK/hybrid silent); AAC-LC only (no SBR). Media with audio needs a sound card.
- Page JS is slow under TCG (use WHPX/KVM); one scheduler CPU (APs run jobs only). In-memory VFS: only PFS-synced files survive reboot.
- YouTube watch pages load and play VP9+Opus via MSE at ~28-31 fps under WHPX with few drops, but playback is cut after ~25-60 s: the server answers SABR with `PLAYBACK_START_POLICY`/`ATTESTATION_REQUIRED` and `youtubei/v1/player` returns 400 `FAILED_PRECONDITION` (open issue; see `AGENTS.md`). From EU exit IPs a cookie-consent lightbox pauses playback until clicked. Masthead/search vanishing after a real sign-in is most likely fixed but unverified while signed in; cosmetic leftovers (doubled consent buttons, Shorts titles overlap). Invidious instances play to the end.
- `win32/` standalone okai limits (H.264 empty-edit MP4s, no JIT, no taskbar etc.) are in `win32/README.md`. `lx/README.md` lists remaining Linux/X11/Windows-subsystem gaps.

## Bug classes worth remembering

Stale objects after a header change (keep `-MMD -MP`); 16-bit offsets/const indices and silently truncating URL/cookie buffers; stale buffers or owner races in fetch (now a request table with detached delivery); polled hardware starved by a spinning loop; interrupts re-enabled inside handlers; DF set when an IRQ lands in a backward `memmove`; PS/2 init reading replies out of order; clicks routed by slot instead of z-order; cached chrome re-rendered under a small clip; quadratic parser/const-table code; callbacks forcing layout while the painter walks it (`W_PROGRESS`; witness in `AGENTS.md`: `WLAY_MAGIC` + `wlay_check_all`, and `updating=2` defers nested updates).

## Next steps

1. **Web/WPT CSS** (`tests/web/wpt/README.md`): last full 44-area reftest baseline **12796/22757 (56.2%, 2026-11-06)**; css-transforms **497/798** after 3D transforms (2026-12-12). Also `make wpt-th` testharness pipeline (`run_th.py`). Biggest remaining families: grid-lanes/subgrid, ruby/text-emphasis, predefined `@counter-style` tables, text-decoration skip-ink/inset, WOFF2/Brotli, bidi reordering/brackets, multicol, preserve-3d/backface-behind-filter/individual `rotate`, border-triangle references.
2. **Net/TLS**: real congestion window for non-SLIRP networks; HelloRetryRequest and `TLS_AES_256_GCM_SHA384` on TLS 1.3 if a real server needs them.
3. **JS engine**: inline callee prologues + register-cached upvalues in JIT (`jit_call_fast`); finish opt-in lazy compilation / generational GC (`OJS_LAZY`, `OJS_GC_GEN`; minor-GC bug still reproducible); `using`/`DisposableStack`; remaining test262 TLA family.
4. **YouTube**: cut-after-25-60s server attestation issue above; cosmetic leftovers and signed-in masthead confirmation.
5. **Laptop** (only when asked): audio untested on hardware; i915 scanout/hardware cursor landed; open: a full modeset arc if the active stride ever needs changing (DSPSTRIDE is hard-latched at the GOP mode).
6. **lx**: real apps/games outside Deltarune; see `lx/README.md` for remaining Linux/X11/PE gaps (C++ exceptions, list/tree views, X11 grabs/XKB, Linux TCP servers, ...).

## History (condensed; details in commits, `AGENTS.md`, and git history)

- **2026-09**: high-half kernel, preemptive scheduler, ring-3 userland, PFS; TLS 1.3 + PKI hardened through four external reviews.
- **2026-09-26/10-07**: new web engine (DOM/CSS/layout/painter) replaces flat renderer; scripting starts with QuickJS; parallel networking, Mozilla roots, AES-GCM, Firefox-style chrome, taskbar/wallpaper.
- **2026-10-08/09**: cursor moved to framebuffer, idle halt, key queue; mouse/keyboard/clock/memmove fixes; SMP, SSE2, damage tracking, virtio-gpu, runtime resolution, i915 groundwork; **ojs from scratch replaces QuickJS**.
- **2026-10-10/15**: UEFI laptop image, ACPI power, HD Audio, Opus/VP9/H.264/AAC + media engine, Canvas 2D; xHCI pointer, I2C touchpad, stick log; Wi-Fi, slow-CPU model, idle LAPIC sleep, iframes/forms/POST, dmccl + game; page-load speed (cache/preload/HTTP2/preview), YouTube home/search/consent fixes, layout memo, A/V sync.
- **2026-10-16**: MSE ad hand-over, stale-wakeup/fetch-starvation fixes, Workers/IndexedDB/SubtleCrypto/Wasm/streams, streaming fetch, 8 KB URLs, WebIDL shapes, honest request metadata; desktop named **Okapi**.
- **2026-10-25/29**: **x86-64 long mode**, Linux subsystem `lx`, `xokai` X server, Windows PE32+ userland with SEH/GDI/USER32; **test262 79936/79942** after a V8-exactness wave (error stacks/messages, Trusted Types, with/eval capture, for-let environments, Atomics order, TypedArray with, static blocks, module edges).
- **2026-10-30/11-06**: WPT CSS reftest harness (`tests/web/wpt`, `.xht` discovery fix, area baselines, 12796/22757); **ablock** (EasyList+EasyPrivacy GRUB module, network + cosmetic, scriptlets, `$redirect=`, `:has-text()`).
- **2026-11-04/07**: 64-bit physical addresses/high MMIO >4 GB/47-bit user space/SYSCALL; **Intl from scratch** (CLDR-49, 44 locales, intl402 836/2520); Trusted Types surface; opt-in lazy-body and generational GC experiments (default unchanged).
- **2026-11-11/14**: **WebGL 2** wired into okai, three.js r128 verified; DDG dark mode + Private icon fixes; Shadow DOM kept honest; cross-frame sibling/MessagePort/cross-realm surface; second WPT testharness pipeline (`run_th.py`); GC-root/stack fixes.
- **2026-11-17**: **Blackwall** (`src/bw.c`) network policy layer, posture ladder, Wi-Fi trust DB, captive-portal/DNS divergence detection, ARP pinning, TLS downgrade refusal.
- **2026-11-19**: wasm baseline JIT + ojs inline global IC made live; test262 gate restored (79936/79942 under all JIT configs).
- **2026-11-28/29**: painter/layout fixes (leaked `DI_CLIP`, layout use-after-free under `W_PROGRESS`, grid auto-repeat, transforms as abspos containing block); dock overlay recomposite; click reentry guard; built-in status pages `okai:iwantacoffee` (418) / `okai:544` (544); bridge `/sorry` flow (host bridge solves reCAPTCHA v2 anchor).
- **2026-12-02**: **i915 scanout takeover + hardware cursor** on the real Cherry Trail laptop (previously ~45 boots of experiments; findings in `AGENTS.md`).
- **2026-12-07/12**: 2D raster transform stack (`rotate/skew/matrix` via layer buffers + inverse affine, hit-test inverse maps, css-matrix layout fix) and **3D transforms** (4x4/projective homography, backface culling, stress hardening); css-transforms 446→453→497/798.
- **2026-12-15**: x86-64 Windows games in `lx/win`: D3D11/DXGI shader/rasterizer path, WASAPI/DirectSound audio, `/dev/dsp` ownership + burst-adaptive queue, `deltarune` command and `/k:` launch paths, `run-windows.bat` AC'97 40 ms SDL buffer; DELTARUNE chapter 1 assets wired into `lxroot.tar` (uncommitted workspace state).
