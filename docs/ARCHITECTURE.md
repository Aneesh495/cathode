# CATHODE - Architecture

Map of the system. Read this before changing hot paths.

## One-sentence summary

CATHODE is an **AArch64 NEON CPU graphics engine**: scenes render into a
linear-RGB framebuffer (including **1440p** headless), pass through a software
**NTSC composite DSP** path with **I/Q (QAM) modulation**, and present either
in a truecolor terminal or via PNG/GIF/WAV capture - with C, Rust, and C++
linked over a frozen C ABI.

## The frame pipeline

```
   Scene (C / C++ / Rust-backed)
        |  linear-RGB, scene-referred, HDR (may exceed 1.0)
        |  interactive: terminal-sized FB
        |  headless / bench: arbitrary capture resolution (up to 1440p+)
        v
   Framebuffer  (include/cathode/framebuffer.h)
        |
        v
   CPU renderers
        |  triangle rasterizer (NEON mat4 / project) - ~6.7x vs C on mat4_mul
        |  SDF marcher, N-body, fluids, demoscene kernels, ...
        v
   CRT / NTSC signal chain  (src/render/crt.c + src/asm/dsp_neon.s)
        |  RGB->YIQ
        |  I/Q QAM composite: c = Y + I cos(phi) + Q sin(phi)
        |  channel noise / ringing / dot-crawl
        |  comb/notch demodulate -> YIQ->RGB
        |  phosphor IIR, bloom, geometry (scanlines, mask, barrel, vignette)
        |  DSP gates: ~330 MS/s measured (floor >=114 MS/s), <0.01% NRMSE over >=13K vectors
        v
   Display Framebuffer
        |
        +--> TUI (Reinhard+sRGB, U+2580 half-blocks, diff presenter)
        +--> image.c / capture (PNG, GIF89a) / wav.h
```

Interactive main (`src/app/main.c`) paces input and rebuilds buffers on resize.
Headless capture (`src/app/capture.c`) runs the same pipeline without a TTY -
this is how high-resolution captures and golden images are produced.

## Languages and why

| Language | Where | Why |
|----------|-------|-----|
| **C11** | core, renderers, physics, TUI, app, scenes | Shared ABI backbone |
| **AArch64 asm** | `src/asm/*.s` | Hand-tuned NEON; bit-level / NRMSE-checked vs C refs |
| **Rust** | `rustsrc/` | Memory-safe compute (RD, cloth, DLA, WFC, FFT, ...) |
| **C++20** | `src/cpp/*.cpp` | BVH path tracer, synth, CSG, softbody, ... |

FFI is always a **C ABI** (`rustcore.h` / `cppcore.h`). No Rust/C++ types cross
the boundary. See `docs/ABI.md`.

## Module map

```
include/cathode/     frozen contracts (do not break casually)
  simd.h             NEON mat4 / project / saxpy - rasterizer hot path
  dsp.h              RGB<->YIQ, FIR, IIR - NTSC I/Q helpers
  crt.h              NTSC/CRT chain config + process
  raster.h           CPU triangle rasterizer
  ...
src/asm/             NEON implementations (+ C refs under src/core/)
src/render/          rasterizer, SDF, crt.c (composite I/Q encode/decode)
src/scenes/          50+ demo scenes
test/                equivalence, NRMSE, golden, integration, benches
```

## Invariants

1. **`include/` headers are contracts.** Prefer additive APIs.
2. **Framebuffer is linear-RGB HDR.** Tonemap only at TUI / image output.
3. **Column-major 4×4.** Required by NEON layout.
4. **Apple AArch64 ABI** for asm (separate GP/FP banks; v8-v15 low 64 callee-saved).
5. **FFI never unwinds** (`panic=abort`; no C++ exceptions across `extern "C"`).

## Verification strategy

- Unit / property / golden / integration: `docs/TESTING.md`
- NEON equivalence: `docs/NEON.md`
- Throughput, resolution scaling, DSP MS/s + NRMSE: `docs/BENCHMARKS.md`
- Sanitizers across scenes: `docs/BUILD.md`

### Homogeneous viewing-frustum clipping

Before dividing by w, the raster entrypoints intersect each triangle with
the positive-w guard and all six OpenGL-style viewing half-spaces:
`w >= epsilon`, `-w <= x <= w`, `-w <= y <= w`, and `-w <= z <= w`.
The guard excludes the singular projective denominator. Nonfinite input
clip coordinates are rejected before any viewport integer conversion. The guard checks IEEE-754 binary32 exponent bits rather than relying on floating-point classification, which the fast-math build can optimize away.

For an edge a to b crossing a plane with signed linear distance d, the
intersection parameter is `t = d(a) / (d(a) - d(b))`. Interpolate clip
coordinates, world position, normal, color and UV with the same t; snap
the relevant coordinate to that plane to eliminate boundary roundoff.
The later perspective-correct interpolation is unchanged. Clip the
convex polygon in encounter order, then fan-triangulate it (or draw its
boundary for mesh wireframe mode).

Each convex half-space intersection inserts at most two intersections
while removing at least one outside vertex, so a triangle grows by at
most one vertex per plane. Seven planes require at most ten vertices;
two fixed buffers suffice, with an explicit capacity guard for
degenerate floating-point input. Fully inside triangles keep the
original vertex values. NDC values are clamped only after clipping to
contain floating-point roundoff at the bounds, not as a substitute for
geometric clipping.

The headless C regression compares near, far and side crossings to
literal independently specified clipped polygons, including a far
intersection with non-unit w. It checks both depth bounds, rejects
fully outside geometry, tests extreme finite side coordinates and
rejects nonfinite clip positions. This bounds projection coordinates
before rasterization; it is not a guarantee about arbitrary nonfinite
shading attributes or a parallel rendering implementation. No
frame-rate claim follows from this correctness fix.


### Mesh vertex-span boundary

Mesh consumers use one shared index predicate before taking vertex addresses.
A face referencing an index outside the declared nverts range is ignored
by both the rasterizer and area-weighted normal computation. Valid faces
keep their input order and unchanged interpolation/accumulation. A missing
required buffer is treated as an empty/invalid submission rather than
dereferenced. The API cannot verify how much memory the caller actually
allocated behind a non-null pointer; its contract is the reported span.

The native fixture uses a real allocated vertex just outside the logical
span. It detects old writes to the sentinel and rasterization of an
invalid-only face without needing an out-of-bounds allocation crash.
It also verifies mixed geometry against a valid-only framebuffer and
normal oracle, with an extreme index and null-face control.
