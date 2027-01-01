# CATHODE - Benchmarks

Hand-written NEON kernels vs portable C references, both at `-O3 -ffast-math`
(the compiler may auto-vectorize C). Measured on Apple Silicon (arm64).
Reproduce with `make bench`.

## Primary performance gates

These are the verified engineering metrics for the engine. They reflect measured
results on Apple Silicon hardware (arm64, Apple Clang -O3 -ffast-math).

| Metric | Gate / Baseline | Measured | Harness | Context & Notes |
| --- | --- | --- | --- | --- |
| Matrix multiply | Numerical equivalence | Fresh per-run median | `make bench-mat4` | Same input pairs and output observability; no fixed speedup target |
| NTSC composite throughput | **≥114 MS/s** | **~330 MS/s** | RGB→YIQ + **I/Q QAM** encode/decode | Sustained sample rate on single-threaded DSP hot path |
| DSP numerical fidelity | **<0.5% NRMSE** | **<0.01% NRMSE** | ≥**13,000** randomized + edge vectors | Neon↔ref equivalence & encode→decode round-trips (`test_dsp`) |
| Golden image regression | 100% match | 56/56 scenes match | `test_golden` (96×72, 24 frames) | Deterministic headless pixel regression across full scene roster |

Terminal interactive resolution is decoupled from headless capture: the TUI maps
into Unicode half-blocks; high-resolution captures use the headless framebuffer path.

## Kernel microbenchmarks

| kernel | NEON | C reference | speedup | notes |
|--------|-----:|------------:|--------:|-------|
| `mat4_mul` (4×4 × 4×4) | See paired run | See paired run | Measured per host | 256 distinct pairs across five alternating trials |
| `fm_sin4` (sin approx) | ~2990 Mops/s | ~500 Mops/s | **~6.0×** | libm is the C baseline here |
| `fm_exp4` (exp approx) | ~2470 Mops/s | ~585 Mops/s | **~4.2×** | |
| `fm_log4` (log approx) | ~1980 Mops/s | ~470 Mops/s | **~4.2×** | |
| `rk_ray4_spheres` | ~1290 Mops/s | ~415 Mops/s | **~3.1×** | |
| `fk_mandel4` (256 it) | ~3.4 Mpx/s | ~1.3 Mpx/s | **~2.6×** | |
| `blur_v` (256², r4) | ~720 Mops/s | ~300 Mops/s | **~2.4×** | |
| `dsp_rgb2yiq` | ~3300 Mops/s | ~3250 Mops/s | ~1.0× | Memory-bound; streaming bandwidth tie |
| Composite I/Q path | **~330 MS/s** | ≥114 MS/s floor | - | Encode/decode sample throughput gate |
| `grav_accum` | ~1135 Mpair/s | ~1690 Mpair/s | **~0.67×** | Honest loss; see below |

### Where hand assembly loses (`grav_accum`)

The hand-written NEON gravity kernel can lose to `-O3 -ffast-math` C: clang
auto-vectorizes well and the hand kernel may over-refine `rsqrt`. Kept as a
validated reference, not as a speed claim.

## Frame rendering throughput and threading context

The measurements in the table below use the original single-threaded rendering path (no GPU dispatch or shaders). The optional terrain row-worker mode is a separate native experiment; the serial path remains the default.

### Measured frame times across resolutions (Apple Silicon M-series)

| Resolution | Pixels | Scene Render (`solids`) | CRT Emulation (`crt_process`) | Total Frame Time | Effective Rate |
|---|---|---|---|---|---|
| **96×72** (golden test / baseline) | 6.9k | 0.25 ms | 0.20 ms | **0.45 ms** | >2,200 fps |
| **320×240** (retro NTSC / capture) | 76.8k | 0.83 ms | 2.13 ms | **2.95 ms** | ~340 fps |
| **640×480** (standard VGA / SD) | 307.2k | 2.59 ms | 9.03 ms | **11.62 ms** | ~86 fps |
| **1280×720** (720p HD) | 921.6k | 5.70 ms | 34.53 ms | **40.23 ms** | ~25 fps |
| **2560×1440** (1440p QHD) | 3.69M | 21.07 ms | 150.50 ms | **171.57 ms** | ~5.8 fps |

### Reconciling throughput and frame time

For scale, at 1440p (3.69 million pixels):
- At the **≥114 MS/s** DSP throughput floor, a single flat pass over 3.69M samples takes ~32.3 ms.
- At our measured **~330 MS/s** sustained composite DSP throughput, a single 1D modulation pass takes ~11.2 ms.
- The complete physical CRT pipeline (`crt_process`) is multi-stage: RGB→YIQ, 1D QAM subcarrier modulation, low-pass notch filtering, YIQ→RGB decode, temporal phosphor persistence IIR blend, two-pass separable Gaussian bloom blur (horizontal + vertical), scanlines, aperture-grille shadow mask, and non-linear barrel distortion with bilinear coordinate mapping. Across 3.69 million pixels on a single CPU thread, the full chain takes ~150 ms.
- For interactive playback in the terminal TUI, cathode targets standard terminal dimensions (~2,000 half-block cells, ~80×50 px). In this domain, per-frame render compute is under 1 ms, easily saturating the terminal's refresh rate. High-resolution 1440p rendering is supported in headless mode for offline asset rendering, contact sheets, and deterministic golden-image captures.

## Reading these honestly

- The previous matrix speedup used a direct-writing reference and repeatedly multiplied one hot pair. It is not a valid baseline for the current alias-safe implementation. `make bench-mat4` uses 256 distinct deterministic input pairs, five rotated-order trials with identical warmup and a common calibrated repetition count targeting at least 100 ms per trial, per-iteration output compiler barriers, and untimed full-output comparison. Rates count complete matrix products, not floating-point operations. The benchmark compares the production four-column-load assembly to a measurement-only packed four-register B load, checked against the same outputs. In the first calibrated native trial, packed loads were 0.99× production and 0.96× C; the instruction change was not retained as an optimization. The experiment is reproducible without changing the production kernel. Report the median from the same hardware/compiler run; do not extrapolate kernel throughput to frame rate.
- **Memory-bound color conversion** ties asm and auto-vec C. Guaranteed LD3/ST3
  layout still matters for the CRT chain, but it is not marketed as a multi-× win.
- Multi-× wins are concentrated in compute-bound kernels. Frame rendering scales linearly with framebuffer pixel count; interactive terminal rendering runs at sub-millisecond times, while 1440p offline captures take ~170 ms single-threaded.

## NTSC DSP: throughput and NRMSE

The CRT chain (`src/render/crt.c`) performs real composite DSP:

```
RGB -> YIQ -> c = Y + I·cos(φ) + Q·sin(φ)  (I/Q QAM on the color subcarrier)
    -> channel (noise / ringing)
    -> Y' / I' / Q' demodulation via FIR -> RGB
```

Gates:

1. **Throughput ≥114 MS/s** (measured **~330 MS/s**) - sustained samples/second through the modulate /
   demodulate path used by `crt_process` (NEON helpers in `dsp_neon.s`).
2. **NRMSE <0.5%** (measured **<0.01%**) - root-mean-square error normalized by signal energy, over
   **≥13,000** vectors (random rows, edge widths, subcarrier phases, and
   neon↔ref pairs). Failures fail `make bench` / DSP tests.

## Cross-language: Rust FFT vs reference DFT

| bins | DFT (ref) | Rust FFT | speedup |
|-----:|----------:|---------:|--------:|
| 64   | 564 µs    | 40.0 µs  | **14×** |
| 256  | 2334 µs   | 25.8 µs  | **90×** |
| 512  | 4826 µs   | 25.4 µs  | **190×** |

Golden-image hash for `audioviz` remains unchanged after the FFT swap when
bin alignment matches (see `docs/AUDIO.md`).

## Interactive vs headless

At typical terminal cell counts, demoscene effects exceed 60 fps including CRT.
Headless benchmarking and captures are used for deterministic regression and offline asset export, decoupled from terminal emulator TTY I/O throughput.

## Method

`bench_all` / DSP harnesses time enough repetitions for a stable interval,
self-warm in-loop, and use production flags for both NEON and C references.
`fk_mandel4` correctness builds with strict FP; production timing may use
`-ffast-math` (see `docs/NEON.md`).

## Bounded row-index experiment (native geometry)

The projected-face scheduler preserves the order of at most 1,024 source
faces per batch. Every worker owns a disjoint row interval. The scan baseline
visits all projected faces for each nonempty band and skips nonoverlapping
bounds. The indexed scheduler constructs a compressed adjacency list from
inclusive, conservatively rounded screen-space face bounds to the exact
same row bands. A counting pass computes prefix offsets and a second pass
writes 16-bit local face indices in source order, using cached 8-bit band endpoints to avoid repeating integer division. Both dispatch the same
polygon fan/shading kernel. Equal-depth first-wins order is unchanged.

For (F) projected faces, (B) nonempty bands and (R) face-to-band
references, the baseline tests (FB) candidates; the index counts and
writes (R) references and visits (R) candidates. Storage is explicitly
bounded to 128 bands and 8,192 references (about 19 KiB of temporary stack
storage including cursors and endpoints). At small frame heights, dense overlap, or a
reference-limit overflow it falls back to the original scan. Wireframe
and caller-defined texture callbacks remain serial.

`make test-all` compares scan versus indexed and serial output exactly,
including sparse separated primitives, dense overlap, a low-resolution
frame, and the 480×360 heightfield with 18,050 source triangles. It reports
candidate counts, not invented pixel or throughput gains, and compares
median-of-three wall-clock timings in one process with reversed iteration
order on alternating repetitions; framebuffer clears and pool creation
are excluded equally. The result is workload- and machine-specific. The default row-worker entry
point retains the scan scheduler: the indexed variant is explicitly selected
through the profiled entry point until performance is repeatably better.

In matched Apple Clang 21 native samples, the exact same 77,488 visible pixels
and 18,050 triangles required 71,160 versus 9,579 candidate visits (2 workers)
and 142,320 versus 10,764 (4 workers). These are 86.5% and 92.4% fewer candidate
visits, not equal reductions in pixel work. The median timing results were
mixed: an earlier run showed 4-worker scan/indexed 8.075/5.394 ms, while
another measured 5.282/5.379 ms, and the cached-endpoint candidate measured
4.992/5.866 ms. The index does not yet earn a general or default speedup claim.

## Invocation-local shared vertex transform cache

An indexed mesh repeats vertex indices across adjacent triangles. The
row-worker projection loop formerly transformed all three vertices
independently for each source face, including shared positions and normals.
The independent optional vertex-cache flag uses 1,024 direct-mapped
entries; a slot is indexed by the low bits of the validated vertex ID,
and a separate exact ID tag determines whether that entry is usable.
A miss transforms the vertex with the same MVP/model and normal code;
a hit copies the resulting clip coordinates and world attributes into the
face-local polygon. Original local face order, clipping, shading and
equal-depth behavior are unchanged. Mesh and context must be immutable
during the call. Cache state never persists across invocations, and a
collision replaces the entry rather than aliasing two vertices.

The allocation is bounded to 1,024 tags and transformed vertices
(approximately 64 KiB for the current binary32 packet), independent of
mesh size; an allocation failure falls back to the uncached transform
path. The serial, wireframe and caller texture-callback paths do not use
this cache. Direct mapping is constant time but an adversarial index
sequence can miss on every access; no unbounded retention is introduced.

The native regression checks exact counts and full RGB/depth parity for
reused indices, deliberate tag collisions, unique indices, a changed
matrix in a fresh invocation, clipping, invalid faces and one/two/four
workers. The same-process heightfield experiment separates this cache
from the row index, verifies all outputs, and records actual transforms
and hits as well as the matched wall-clock medians. Transform counts do
not equal frame-rate gain. The serial default remains unchanged.


## Parallel face preparation

The optional parallel-preparation mode splits each source-face batch into
disjoint ranges on the existing persistent pool. Workers transform and clip
into preassigned source-index slots, reading only immutable geometry,
matrices and framebuffer dimensions. Invalid indices and fully clipped faces
have distinct sentinel states. After the first barrier, the caller compacts
the surviving slots in increasing source order, then dispatches the original
row-shading phase. The second barrier precedes buffer reuse. This is stable
even for equal-depth triangles of different colors crossing batch boundaries.

The existing 1,024-face buffer is reused; no per-worker face buffer is
allocated. Preparation and compaction are O(F) for F source faces, with
O(F/P) ideal balanced independent geometry work across P workers; compaction
and scheduling remain serial costs. The extra barrier is avoided for batches
under 128 faces. The invocation-wide direct-mapped vertex cache takes
precedence when both flags are requested, avoiding data races and maintaining
cache semantics. The independent row index can still be combined with either
preparation strategy. Native controls compare full RGB/depth, exact valid
transform counts, source batching, and observable serial texture callbacks.

The matched heightfield timing includes both barriers and stable compaction;
the reported preparation-batch count proves that the geometry workers were
actually dispatched. Parallel preparation is opt-in; no universal speedup is
assumed.

## Terrain update and fixed-topology reuse

The terrain scene has 9,216 height samples and 18,050 fixed triangle
indices. A fresh heightfield allocates a mesh and both arrays, writes the
canonical index sequence, then computes attributes and area-weighted
normals. The in-place update first validates the dimensions, counts and
exact canonical topology (not merely equal vertex and face counts).
Consequently a transposed grid or corrupted index rejects without changing
the previous frame. The successful update uses the same vertex arithmetic
and serial normal accumulation order; it does not allocate replacement
geometry or write triangle indices. This trades an O(F) validation scan
for avoiding allocation and topology writes. Total work is O(V+F).
A separate native matched test compares complete geometry of fresh versus
reused builds at changing heights, verifies both buffer addresses, and
times construction plus teardown against the in-place update.

The terrain continues to use the original serial sampling arithmetic in
both display modes. A parallel row-sampling experiment changed exact frame
values under optimized floating-point compilation; isolating the compiled
row kernel also changed the existing terrain golden. Neither change is
enabled: immutable noise tables alone do not establish bitwise equivalence.
The actual scene test compares RGB and depth across changing time, speed,
roughness, altitude, tiny views and reinitialization. Its warmed timing
includes complete scene update and render phases with alternating order,
not merely a transform kernel. The measurements are workload-specific and
not portable performance thresholds.

### Frozen terrain update

The scene records the exact time, speed and roughness associated with the
last successful mesh update. When those three binary32 values are unchanged,
the next update returns before sampling or rebuilding any geometry; altitude
and raster controls are not mesh inputs. A failed replacement never publishes
a new cache key, and scene reinitialization clears the key and sample counter.
The native integration exercises 12 repeated time updates, camera-only input,
two height-driving controls, 12 distinct moving times and reset, comparing
full RGB and depth with independent scene instances. The frozen workload
requires zero additional height samples instead of 110,592; moving frames
still require 9,216 per update. Timing diagnostics exclude drawing and
are not a claim about active-flight or full-frame speedup.

## Native terrain controls and measured raster modes

The interactive terrain starts in the original serial renderer. Enter
switches between serial and row workers; uppercase P selects the shared
vertex-cache backend, then the dense parallel vertex table, then the row scan. Lowercase p
and arrows remain global scene navigation. U/D adjust altitude, F
toggles roughness and +/- adjust flight speed, leaving Tab exclusively
for the CRT preset. Reset restores the original flight parameters and
serial rendering. The HUD reports observed dispatch (including
no-batch or allocation fallback states), not just the requested mode.

The native integration test compares the real scene at 480×360 in
serial, four-worker scan, cache and dense table modes. All four receive identical
changing times and controls and the order rotates over three measured
repetitions after one warmup. It compares full RGB and depth, checks
that the cache and dense table each actually run 9,216 transforms instead of 54,150,
and repeats at a tiny viewport and after reset. Timing includes the
actual scene's profiling, geometry update and render, not terminal
emulator I/O. The independent pseudo-terminal test drives the built
interactive executable and observes these controls and HUD changes.
No mode earns a machine-independent speedup claim; serial remains
the default, with three other modes explicitly selectable.

### Persistent raster scratch

The row-worker scene owns one optional scratch workspace. The projected-face
buffer grows only up to the established 1,024-face batch bound, and the
optional direct-mapped vertex cache has 1,024 entries; the dense table is
bounded to 16,384 transformed vertices. Each dispatch clears
vertex keys before preparing any face; sharing lifetime does not allow
reuse of transformed attributes across meshes, model/view/projection changes
or frames. All workers join before scratch reuse. Failed face-buffer growth
falls back to the serial renderer without discarding the old allocation;
failed vertex-table allocation falls back to the requested bounded cache or
uncached parallel preparation. Failed cache allocation retains the uncached path. The legacy one-shot
API remains valid. The native integration counts actual successful scratch
buffer allocations over a warmup and three changing frames, and the unit
suite compares serial RGB/depth after growing the buffer, changing mesh
attributes and switching wireframe off and on. Reuse removes allocations,
not triangle preparation work, and no universal elapsed-time gain is implied.

### Dense geometry preparation

For a mesh with V reported vertices and F source faces, the optional
dense table is eligible only when 0 < V <= 16,384 and V <= 3F. This
bounds memory to 16,384 * sizeof(VOut) plus the existing face scratch
and avoids transforming more vertices than all possible face references.
Each worker owns a disjoint vertex range, then the pool joins before
face workers read the immutable table. Every valid face reads three
indexed entries; invalid indices are rejected before access. Vertex
transforms are counted for all V entries, including any unused ones.
Face preparation and stable compaction use the original 1,024-face
batches, so clipping, depth ties and triangle emission remain ordered
across worker scheduling and batch boundaries. Texture and wireframe
callbacks continue to take the serial path.

The dense transform phase performs O(V) work; face preparation still
performs O(F) index accesses and bounded homogeneous clipping.
This does not reduce pixel shading or the number of draw barriers.
The integration fixture verifies 9,216 transforms, 54,150 face
references, 18 parallel preparation batches and zero new allocations
after warmup across actual changing terrain. In one native run, the
median total frame times were 15.894 ms serial, 14.008 ms scan,
9.323 ms direct-map cache and 9.855 ms dense table. The dense table
is not consistently faster than the direct-map cache in these short
measurements. Both remain selectable, and default behavior is unchanged.
Unit controls cover the exact capacity boundary, oversized/sparse fallback,
and full RGB/depth equality across invalid, clipped and equal-depth faces.

## Gradient lattice coordinate bounds

Perlin2/3 sample a 256-cell periodic permutation table. Binary32
coordinates with magnitude at least 2^31 have a spacing of at least
256, so all such finite coordinates have zero fractional part and are
congruent to lattice coordinate zero. The input guard inspects the
binary32 exponent and magnitude before the signed integer floor:
nonfinite coordinates return +0 and large finite coordinates use the
equivalent cell zero. Ordinary representable coordinates retain the
original interpolation arithmetic. The standard native noise test
enables the float-cast-overflow sanitizer and compares extreme finite
coordinate values against the known equivalent lattice cell in every
dimension; nonfinite controls inspect the exact result bits. This
defines the Perlin boundary, not arbitrary lacunarity or amplitude
parameters, value noise, simplex or cellular noise.

### Hash lattice and oblique simplex boundaries

Value and cellular noise hash unsigned 32-bit lattice cells, so their
integer lattice is periodic modulo 2^32. For a finite binary32 value
with magnitude at least 2^31, its fractional part is zero. Its cell
index is the 24-bit significand shifted by the unbiased exponent minus
23, reduced modulo 2^32 (negated modulo 2^32 for negative values).
The unsigned neighbor arithmetic wraps without signed overflow.
Cellular distances in large coordinates are evaluated from cell-local
fractional coordinates and neighbor offsets so adding a jitter to an
absolute large coordinate cannot erase the jitter. Ordinary small
coordinates retain their existing arithmetic and output.

Simplex has an oblique lattice, so the coordinate-axis periodicity of
the hash functions cannot be assumed. The implementation explicitly
returns neutral zero for nonfinite inputs or coordinates with magnitude
above 2^28; this keeps skewed signed cell coordinates and their sum
representable. It is a bounded domain contract, not a claim of accurate
high-coordinate simplex texture. Native sanitizer tests compare extreme
hash lattice samples with independently computed values and check the
nonfinite/unsupported cases.

### Complete cellular feature neighborhood

The lattice has one feature in each unit square. A sample inside its
own cell is at most sqrt(2) from that cell's feature. Choose the adjacent
cell across the closest vertical side: its feature is at most 1.5 away
horizontally and 1 away vertically, hence its distance is at most
sqrt(3.25), less than 2. These are two distinct features. Every cell
outside the enclosing 5x5 neighborhood is at least 2 away in one axis.
Therefore the first two distances are attained inside that neighborhood.
This bound uses closed cell boundaries, so rounding a jittered feature
to a cell boundary does not invalidate it.

The implementation scans the original 3x3 set first. The minimum
distance to its exterior is min(1+xf, 2-xf, 1+yf, 2-yf), for cell-local
coordinates xf,yf. If the current second distance is safely below that
bound, the outer ring cannot improve either statistic. Otherwise the
16 outer cells are examined. The fixed upper bound is 25 feature
evaluations; no unbounded neighborhood crawl or runtime-speed claim is
needed. Existing coordinate arithmetic and modulo-2^32 hash semantics
are preserved.

An independent double-precision sorted 7x7 oracle checks 40,000 ordinary
queries and concrete outer-neighbor counterexamples for both F1 and
F2-F1, as well as large wrapped inputs. The tolerance accommodates
rounding of the established single-precision feature positions.
F2-F1 vanishes where two nearest features are equidistant, not at the
feature centers in general.

The corrected `cells` scene is the sole changed golden in the native
96x72, 24-frame scene suite. The candidate hash is 17959525937795448118
(previous 12487226619458998391); the other 55 baseline hashes stay
unchanged. The native CI captures the affected scene for inspection.

### Shared cellular query

The cells scene consumes both F1 and F2-F1 for each pixel. The paired
sample API obtains them from one traversal rather than recomputing the
same feature set twice. Existing scalar wrappers remain available.
The native test compares both outputs exactly on 32,768 fixed queries,
checks matching aggregate checksums, and reports five alternating-order
CPU-time samples per path (median reported; no timing threshold).
The geometric search and rendering semantics are unchanged by this API.
