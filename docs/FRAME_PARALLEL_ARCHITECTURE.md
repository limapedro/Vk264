# Homework: deterministic multi-frame GPU foundation (target 5/7/12 ms)

Goal: from current 15.9 fps veryfast CAVLC (60.7 ms/frame) to **~5 ms ultrafast,
~7 ms superfast, ~12 ms medium** while keeping all 17 byte-exact parity SHAs.

## 1. Verified facts about our x264 targets (source + experiments)

- `C:\Users\multi\AppData\Local\Temp\opencode\x264binsrc\config.h`:
  **`#define HAVE_THREAD 0`**. Every parity target was produced by
  **single-threaded x264**, so `--threads 1`, `--threads 24`, and auto all
  produce byte-identical output (verified: sha `232e3d3fee81`) and
  **`i_mv_range_thread` clamping is NOT part of our byte-exact contract**.
- Stock x264 on this 12-logical-CPU machine: **439.6 fps ultrafast CAVLC
  (2.27 ms/frame), 355.4 superfast (2.81 ms), 264.3 veryfast (3.78 ms)** —
  achieved on a **single CPU core** with AVX2.
- GPU ME vertical search range is the full `±i_me_range` (±16 MB rows for our
  presets, `motion.comp` `mny/mxy` from `i_mv_range=512` and frame borders),
  not x264's threaded `4*i_mv_range_thread` clamp. Adding that clamp broke
  parity (8/17) and was reverted.
- For reference, when x264 *is* built with `HAVE_THREAD=1` and
  `b_deterministic=1` (default), `encoder/encoder.c:1319-1340` computes a
  **fixed** `i_mv_range_thread` (24 px here) and `encoder/analyse.c:350-397`
  clamps positive vertical MVs to `4*i_mv_range_thread` qpel;
  `common/frame.c:683-699` `x264_frame_cond_wait(fref, pix_y +
  i_mv_range_thread)` gates each row on reference row progress. That fixed
  clamp is what makes threaded x264 byte-identical to single-threaded x264 —
  **but it changes our single-threaded target's bytes**, so we must use the
  *unrestricted* MV range with a larger row-progress lag instead.

## 2. Verified facts about the GPU pipeline

- Per-wave GPU timestamps: **99.9% shader execution** (60.18 / 60.26 ms),
  barriers ~0.3 µs each. Sync primitives are not the wall.
- Post-SATD-win ablation (veryfast 120f, frame 10): wave exec 50.96 ms =
  Motion 33.9 ms (66%) + Residual 17.1 ms (34%); SATD 15.0 ms,
  sub-partition SAD ~15 ms.
- **L1 cache is already working**: removing all `paritySadBlk` global loads
  saved only 1 ms (`nosad` 55.95 vs 56.9), and an explicit 64×64 coalesced
  LDS reference tile was *slower* (63.6 ms, parity break) — repeated candidate
  loads hit L1 (~30–100 cycles), not DRAM (~400 cycles). So the 16× per-MB gap
  vs a CPU core (16.9 µs/MB GPU vs 1.05 µs/MB CPU) is **instruction/barrier
  throughput and occupancy**, not memory bandwidth/latency:
  - 2.15 MB fused SPIR-V, ~1 warp/CU (10–23 workgroups across 28 CUs),
    ~350 dependent SAD/SATD evaluations/MB.
  - 32-lane SATD still performs **2 `barrier()` + LDS round-trip per 4
    pairs** (~34 workgroup barriers/MB of SATD alone).
  - CABAC entropy = 27.3 ms with `local_size_x=1`, one workgroup per frame
    slice coding 3600 MBs strictly serially (~57 cycles/bin — near-optimal
    for 1 thread; arithmetic carry forbids intra-slice parallelism).

## 3. Two-pillar architecture (both required)

### Pillar 1 — single-frame efficiency: 60.7 ms → ~18 ms (3.4×)
1. **Register-only Hadamard SATD (no LDS, no barriers):** compute the 4×4
   Hadamard via `subgroupShuffleXor`/`subgroupShuffleDown` in registers across
   the 32 lanes, eliminating `satdTile` / `satdPairOut` shared arrays and the
   two `barrier()` calls per pair (~34 barriers/MB). Target: SATD 15 → ~4 ms.
2. **Higher occupancy / smaller pipelines:** split fused 2.15 MB shader back
   into `motion.spv` (0.58 MB) + `residual.spv` (1.58 MB) (unfused already
   measured ≈ fused, 61.26 vs 60.18 ms), and/or 64-thread workgroups handling
   2 MBs per wave with two 32-lane subgroups → 2× warps/CU to hide dependent
   instruction latency. Target: Motion 33.9 → ~10 ms.
3. **Residual:** keep 32-lane structure; avoid register pressure from large
   `probeCoef[384]` in the same pipeline as ME. Target: Residual 17.1 → ~6 ms.

### Pillar 2 — deterministic frame-level overlap: ~18 ms → ~5–7 ms (3×)
x264 single-threaded MVs are unrestricted vertically (±16 MB rows), so frame
N+1 row `y` may reference frame N up to `y*16 + 16*16 + 24` px (~18 MB rows).
That still allows **4 frames in flight** staggered by ~18 rows (80 rows/frame),
which is enough to raise GPU utilization from ~0.5 to ~2 warps/CU.

Design (GPU-resident, no host mid-frame sync — avoids the earlier AMD device
loss):
- **Persistent ring of K=4 `EncoderGpu` frame contexts** on one compute queue
  (or 2 queues: ME/residual + CABAC), each with its own command buffer,
  `VkEvent`/semaphore chain, and reference-slot assignment.
- **Row-progress flags in a shared `BAux`-style buffer**, spaced ≥256 B apart
  (AMD atomic-unit aliasing), written with
  `atomicStore(..., gl_ScopeDevice, gl_StorageSemanticsBuffer,
  gl_SemanticsRelease)` after each MB row, polled with
  `atomicLoad(..., gl_SemanticsAcquire)` by frame N+1 before its wave reads
  frame N's recon. This exact acquire/release pattern was **proven byte-exact**
  in the WPP experiment (all 17 SHAs).
- **Ordered frame-ticket acquisition** guarantees forward progress; each frame
  uses the existing 203-wave skewed front (hardware barriers) internally,
  with ONE cross-frame `vkCmdWaitEvents2`/semaphore + row-progress atomic gate.
- **CABAC overlap:** frame N's CABAC entropy (27.3 ms on 1 thread) can run
  concurrently with frame N+1's ME on a second compute queue once frame N's
  coefficients are final; CABAC's serial carry stays inside one invocation.
- **Fixed QP only** (parity target uses `--qp 30`), so no sequential
  rate-control state blocks frame overlap.

## 4. Staged roadmap (each stage gated by 17/17 exact + 29/29 ctest)

|stage|change|expected|gate|
|---|---|---|---|
|S1|register-only shuffle Hadamard SATD (Pillar 1.1)|60.7 → ~48 ms|17/17|
|S2|unfuse / 64-thread 2-MB workgroups (Pillar 1.2)|~48 → ~25 ms|17/17|
|S3|WPP-style row-progress flags between 2 frames (Pillar 2 prototype)|~25 → ~15 ms|17/17, repeat-identical|
|S4|K=4 frame ring + CABAC async queue (Pillar 2 full)|~15 → ~5–7 ms|17/17, decode-clean|
|S5|medium preset parity + same pipeline|~12 ms|new medium fixtures|

## 4b. Pillar-1 experiments (all byte-exact or reverted; ~60 ms floor)

Six independent Pillar-1 implementations were measured against the 60.7 ms
post-32-lane-SATD baseline; **none beat it**:

|experiment|ms/frame|verdict|
|---|---:|---|
|32-lane LDS SATD (committed `2f2cbb0`)|60.7|**win** (from 75.2)|
|packed 4-pixel SATD loads|63.4|reverted|
|explicit spatial/temporal candidate ILP|65.1|reverted|
|64×64 coalesced LDS reference tile + 32-lane LDS SATD|63.6|reverted|
|barrier-free register shuffle-Hadamard SATD|62.6|reverted|
|4-way batched `paritySad4`|60.9|reverted|

This is strong evidence that the ~60 ms single-frame floor is **not** barrier
count, L1/LDS latency, or SATD lane utilization (all fixed/tested), but the
combined instruction/occupancy efficiency of a 2.15 MB shader running ~1
warp/CU against a single-core AVX2 x264 at ~1 µs/MB. Pillar 2 (multi-frame
overlap, ~3–4× → ~15–20 ms) is the only measured path to a large jump;
reaching 5/7/12 ms additionally requires a ~3–4× per-MB efficiency gain
(smaller specialized shaders / 2-MB-per-workgroup 64-thread occupancy or a
different ME algorithm), or relaxing byte-exact parity.

## 4c. S3 row-progress prototype (attempted, reverted)

Implemented `VK264_OVERLAP` behind a separate `parity_wave_overlap.spv`
(`coherent` Reconstruction + BAux, `GL_KHR_memory_scope_semantics` release
atomicStore of per-row MB progress into a 256 B-spaced Reconstruction tail,
acquire atomicLoad 26-row gate on the previous frame's progress):
- **Publication only (no acquire gate): byte-exact 17/17**, 40.17 fps, ~57 s
  AMD driver compile for the coherent 2 MB shader.
- **Acquire gate enabled: `VK_ERROR_DEVICE_LOST` (-4)**. First cause: frame 1's
  predecessor is the IDR, which never publishes progress → infinite spin
  (fixed with `frameIndex <= 1` bypass). Still device-lost on frame ≥2, likely
  cross-submission memory visibility of transfer-written/atomic flags or AMD
  spin-ordering on `coherent` buffer atomics across submissions. Requires an
  explicit cross-submission memory barrier/semaphore and a bounded spin with
  fallback before retrying; do not ship an unbounded cross-frame spin gate.

This confirms the row-progress *publication* primitive is exact and cheap,
but cross-submission synchronization needs proper Vulkan semaphore/barrier
plumbing (not just coherent atomics) on this driver.

## 4d. S3 ring double-buffering attempt (reverted)

Tried activating the pre-existing `WX_RING` deferred-submission path with
`ringSlots=2`, duplicate scratch buffers for slot 1 (`pairBufs[1]`),
ring-indexed descriptor sets, and a serializing wait on the previous frame's
fence (Stage 1 correctness gate before enabling overlap):
- n=1 byte-exact; n≥2 crashed with `STATUS_HEAP_CORRUPTION` in destructor while
  freeing `pairBufs[1][Coefficients]` (fresh, non-duplicate VkDeviceMemory —
  driver heap corruption after frame 1's GPU execution).
- Reverting scratch duplication and using shared scratch still crashed
  (`STATUS_ACCESS_VIOLATION`), proving the pre-existing ring command/descriptor
  path itself is incomplete/broken, not just our duplication.

Conclusion: `WX_RING` cannot be enabled as a shortcut; a clean from-scratch
multi-frame submission path (dedicated command buffers/fences/descriptor sets,
no reliance on the old ring code) is required for S3.

## 5. Why earlier shortcuts failed (all measured)

- Persistent global software wave barrier: 9.36 fps (28× more device-scope
  `memoryBarrierBuffer()` flushes than 203 hardware barriers).
- WPP per-MB acquire/release atomics: 72.7 ms (byte-exact, ~3% gain only —
  needed Pillar 1 first).
- Split events with coherent buffers: 75.8 ms; sync2 / BY_REGION: 75.2 ms.
- LDS source+reference window (144×144 and 64×64): slower + parity break —
  L1 already caches candidate loads.
- CABAC LDS tables: slower + parity break — const tables already fast.
- `i_mv_range_thread` clamp: broke parity (our x264 is HAVE_THREAD=0).
