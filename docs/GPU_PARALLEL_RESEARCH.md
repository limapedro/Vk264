# GPU-resident byte-exact H.264 encode: parallelization research (2027)

Goal: make Vk264's deterministic x264-parity path **faster than x264 on the same
machine** without changing a single output byte. Current state: veryfast CAVLC
120f 720×1280@24 QP30 = **13.3 fps (75 ms/frame)** vs x264 ~**167 fps (6 ms)**.

## 1. Where the time actually goes (measured)

- 13 GPU stages: `pyramid`, `halfpel`, `motion`, `spatial`, `older_references`,
  `residual`, `flat_intra`, `mb_flags`, `deblock`, `mb_entropy`, `entropy`,
  `scan`, `assemble`.
- Parity P path: `halfpel` → fused `parity_wave` (Motion+Residual in one 32-lane
  workgroup per MB, 203 skewed waves `w = 2y+x`) → `parity_counts` → GPU-
  conditional second wave pass → `mb_flags`/`entropy`/`scan`/`assemble`.
- `--timestamps` (fixed in `70548f1`): wavefront **72.4 ms/frame**, entropy
  0.28 ms, mb_entropy 0.18 ms.
- A/B with pass 2 removed: **62.0 ms/frame** → the GPU-conditional second pass
  costs only **14.5 ms** (conditional rendering suppresses most of it).
- With all wave barriers removed (measurement only): **~5–8 ms/frame**.
  So **~76% of frame time is the 203 pass-1 `vkCmdPipelineBarrier` calls**
  (~0.28 ms each on RX 7600), and actual shader compute is already near x264's
  entire frame budget.

**Conclusion:** further shader micro-optimization cannot close the 12.5× gap.
The bottleneck is *inter-workgroup synchronization granularity*.

## 2. How x264 gets 167 fps on this CPU

- x264 default threading is **frame-level**, not slice-level: `i_threads ≈
  1.5 × CPU cores`, capped at `mbHeight/2` rows (`encoder/encoder.c`).
- Multiple frames are encoded concurrently. Frame N+1 starts once frame N has
  encoded enough rows; `analyse.c::mb_analyse_init` calls
  `x264_frame_cond_wait(fref->orig, pix_y + i_mv_range_thread)` and clamps MV
  vertical range to the completed region of the reference (`X264_THREAD_HEIGHT
  = 24` pixels: 16 MB + 3 deblock + 3 MC filter + 2 safety).
- Handwritten SIMD assembly per primitive + in-frame raster scan on one thread
  per frame. **Frame parallelism is unavailable to us**: restricting MV range
  against an unfinished reference changes the bitstream and breaks byte-exact
  parity. Our GPU must extract parallelism *within* one frame.

## 3. Literature & hardware findings

### 3.1 Wavefront Parallel Processing (WPP) — the key pattern
- **HEVC WPP** (Sullivan et al., 2012; x265 docs): CTU rows run in parallel
  with a **2-CTU lag**. Each CTU depends only on left, top-left, top, and
  top-right; a 2-CTU lag on the row above guarantees all four are final.
  x265's `source/common/wavefront.cpp` implements this with per-row atomic
  bitmaps and `CTURow.completed` counters, plus a 2-CTU entropy-state carry
  between rows.
- **H.264 has the same four spatial dependencies at MB granularity**, so a
  **2-MB row lag** suffices for byte-exact x264 raster semantics: MB `(y,x)`
  needs only `done(y-1, x+1)` (top-right); left `(y,x-1)` is the previous MB
  in the same workgroup; top/top-left `(y-1,x)`/`(y-1,x-1)` and by induction
  *all* raster-earlier MBs are done once row `y-1` has reached `x+2`.
- H.264's single-slice CAVLC/CABAC entropy cannot transfer state across rows
  without changing bytes, but our entropy stage runs *after* all MB data is
  final — so WPP only changes the analysis/reconstruction schedule, not the
  bitstream.
- IWOCL 2017 (George & Ashbaugh, Intel): *Wavefront Parallel Processing on
  GPUs* — evaluated 4 persistent-thread WPP designs; **cyclic distribution
  with acquire-polling / acquire-release global counters** performed best and
  achieved up to 96% VME utilization. Key result: *"cost of sync is not as
  significant when compared to the efficiency of extracting parallelism."*
- IEEE ICCE 2013 (contiguous diagonal parallelization + fused MB processing):
  2× MB parallelism by relaxing weak dependencies (8.2% bitrate increase —
  not usable for byte-exact parity, but confirms dependency classification is
  the main lever).

### 3.2 GPU single-pass synchronization without pipeline barriers
- **Merrill & Garland, NVR 2016 — Single-pass Parallel Prefix Scan with
  Decoupled Look-back**: per-tile status/aggregate descriptors, ordered atomic
  ticket acquisition for forward progress, no global barrier.
- **SPAA 2025 — Decoupled Fallback** (Contini et al.): single-pass chained
  scan portable to GPUs *without forward-progress guarantees* (Apple M1/M3)
  using **relaxed atomics with state+value packed in one word** and workgroup
  fallback on spin timeout — no device-scoped memory barriers, near-memcpy
  throughput. Confirms the general principle: **fine-grained atomic message
  passing beats memory barriers on modern GPUs**.
- **Portable inter-workgroup barriers** (2016, doi:10.1145/2983990.2984032):
  occupancy-bound persistent kernels are deadlock-free only when launched with
  ≤ occupancy bound N; dynamic occupancy discovery protocol.
- **SCANBOX thesis (2024)**: on AMD and NVIDIA, decoupled look-back needed
  *ordered workgroup scheduling via an atomic global ticket counter* to avoid
  deadlock from arbitrary workgroup launch order.

### 3.3 Vulkan/RDNA3 synchronization specifics
- **`GL_KHR_memory_scope_semantics`** (Khronos GLSL extension) adds
  `atomicLoad(mem, gl_ScopeDevice, gl_StorageSemanticsBuffer,
  gl_SemanticsAcquire)` and `atomicStore(mem, val, gl_ScopeDevice,
  gl_StorageSemanticsBuffer, gl_SemanticsRelease)`.
  **Verified on this machine's glslc (Vulkan SDK 1.4.363)**: compiles to
  `OpAtomicLoad ... Device, Acquire|UniformMemory` and `OpAtomicStore ...
  Device, Release|UniformMemory` under `OpMemoryModel Logical GLSL450` —
  **no `VulkanMemoryModel` capability or Vulkan 1.3 required**.
  Combined with `coherent` SPIR-V decoration on the shared buffers, this is a
  complete release/acquire handoff between workgroups **without any
  `memoryBarrierBuffer()`**.
- **AMD GFX11/RDNA3 memory model** (LLVM AMDGPU docs, 2027;
  `docs/reference/amd/gpu/shader-memory.md`): producer release =
  `s_waitcnt vmcnt(0)&vscnt(0)` before control store; consumer acquire =
  `glc` load + `vmcnt(0)` + `buffer_gl1_inv` + `buffer_gl0_inv`. These are
  **local L0/L1 invalidations at the atomic handoff**, not full-device L2
  flushes. A full `memoryBarrierBuffer()` (`OpMemoryBarrier Device
  AcquireRelease UniformMemory`) is much more expensive (~15 µs measured here).
- **AMD atomic contention** (PLOS 2025, "Are Your GPU Atomics Secretly
  Contending?"): uncontended atomics are ~3–7 ns; place distinct atomic
  variables **≥256 B apart** (avoid power-of-two strides ≥4096 B, which alias
  onto the same atomic unit on AMD).
- **Split barriers** (`vkCmdSetEvent2` / `vkCmdWaitEvents2`, Khronos blog;
  zeux.io; RasterGrid 2026; NVIDIA Vulkan Dos & Don'ts): pipeline barriers
  *drain the entire compute queue*; split barriers let independent work
  execute between Set and Wait, and with `coherent` buffers + execution-only
  dependencies (empty access masks), the wait can become nearly free.
  `vkCmdPipelineBarrier2` / `VK_DEPENDENCY_BY_REGION_BIT` measured on our RX
  7600: 74.6 / 75.3 vs 75.2 ms/frame for legacy — **no gain**.
- **Vulkan 1.4 execution graphs** (`VK_AMDX_shader_enqueue`, AMD SIGGRAPH Asia
  2024; D3D12 Work Graphs): hardware-scheduled producer/consumer compute nodes
  with dependency-aware scheduling and no drains between nodes. `vulkaninfo`
  confirms **not available on this RX 7600 driver**; `VK_EXT_device_generated_
  commands` is available but has no pipeline-barrier token, so it cannot
  replace wave barriers.

## 4. Ranked plan to beat x264 byte-exactly

### Plan A (primary): WPP row-wavefront single dispatch + acquire/release atomics
1. Generate `parity_wpp.comp` from `motion.comp` + `residual.comp`:
   - `coherent` on the 4 cross-MB buffers: `Reconstruction` (binding 2),
     `Residual` (3), `Motion` (9), `BAux` (14); normal cacheable qualifiers on
     the other 13.
   - Persistent dispatch of **G = 28–56 workgroups** (≤ occupancy);
     each workgroup atomically acquires the next **row index** in order
     (`atomicAdd` on `nextRow`) → guarantees forward progress.
   - Row `y` iterates `x = 0..mbWidth-1` in raster order. Before MB `(y,x)`,
     lane 0 polls `atomicLoad(rowProgress[y-1], ..., Acquire)` until
     `>= x+2` (for `y>0`), then `barrier()`.
   - Exact intra prefix count: `shared uint intraPrefix` seeded from
     `rowIntraTotal[0..y-1]` once per row, incremented by lane 0 after each
     intra MB; write `bWords[16+mb] = intraPrefix` and set aq bit 23 →
     **O(1), exact, single pass — `parity_counts` and pass 2 eliminated**.
   - After `processMb`, lane 0 does `atomicStore(rowProgress[y], x+1, ...,
     Release)` and `atomicStore(rowIntraWord[y], intraPrefix, ..., Release)`.
   - Place progress counters for consecutive rows **≥256 B apart** to avoid
     AMD atomic-unit aliasing.
2. Host: one `vkCmdDispatch(G,1,1)` for parity P, one pipeline barrier before
   entropy, no `parity_counts`, no conditional second pass.
3. Expected critical path: ~45 MBs + 80 rows × 2 MB lag ≈ 205 dependent MB
   steps at ~1–3 µs/MB ≈ **1–5 ms compute**, plus ~1 ms entropy/overhead →
   potentially **30–100 fps**, beating x264's 167 fps if per-MB handoff stays
   below ~4 µs. Even 25–35 fps would be a 2–3× jump over today.
4. Verify: 17/17 byte-exact SHAs, repeat-identical ×3, FFmpeg decode clean.

### Plan B (complementary): split events between skewed waves
If Plan A's acquire-polling stalls on AMD (e.g. L1 invalidation cost too high),
keep the 203-wave skewed front but replace `vkCmdPipelineBarrier` with
`vkCmdSetEvent2` after wave `w` and `vkCmdWaitEvents2` before wave `w+1`,
using `coherent` buffers + execution-only dependencies. Tests whether AMD can
overlap availability ops with the next wave's compute.

### Plan C (future hardware): execution graphs / work graphs
Revisit `VK_AMDX_shader_enqueue` when available on AMD Windows drivers; it is
the hardware answer to "fine-grained dependency graph without draining".

## 4b. Implemented Plan A & B experiments (2027-01-02, all byte-exact)

**Plan A — WPP row-wavefront (`gen_parity_wpp.py`, env `VK264_WPP`):**
Persistent G workgroups acquire ordered row tickets; row `y` polls
`atomicLoad(rowProgress[y-1], Device, Buffer, Acquire) >= x+2` before each MB
and publishes `atomicStore(rowProgress[y], x+1, Device, Buffer, Release)`;
`coherent` on bindings 2/3/9/14; intra flags via release `atomicOr`.
Exactly matches all 17 parity SHAs. Measured on vf120 CAVLC:

|variant|ms/frame|
|---|---|
|baseline (203 skewed waves + scoped barriers)|75.2|
|WPP, G=28, per-MB handoff|**72.7** (3% faster)|
|WPP, G=56, per-MB handoff|80.2|
|WPP, G=28, batch 4 MBs/handoff|206.0|
|WPP, G=28, no workgroup buffer fences|100.9|

Key debugging lesson: the first WPP version grabbed one row ticket at shader
entry (not in a loop), so G=28 processed only rows 0–27 — first divergence
exactly at row 28. Fixing the persistent outer loop made all fixtures exact.
Per-MB acquire/release on AMD costs ~9 µs/MB (L0/L1 invalidation via `glc` +
`buffer_gl0_inv`/`gl1_inv`), so WPP roughly matches hardware barriers rather
than beating them. Batching reduces handoffs but increases causal lag and
idle polling, making it 3× slower.

**Plan B — split events (`gen_parity_split.py`, env `VK264_SPLIT`):**
Vulkan 1.3 `vkCmdSetEvent2` / `vkCmdWaitEvents2` between the 203 skewed waves,
execution-only `VkMemoryBarrier2` (stage masks set, access masks 0),
`coherent` on the 4 cross-wave buffers, device-only events per pass.
Byte-exact, **75.8 ms/frame** — no gain over the 75.2 ms baseline.

**Conclusion:** on RX 7600 the ~0.28 ms per-wave serialization floor holds
across pipeline barriers, split events, and acquire/release atomics. Beating
x264's 6 ms/frame requires *fewer serialized dependency steps*, not a cheaper
primitive — e.g. emulating x264's deterministic frame-level threading
(`i_mv_range_thread` fixed MV clamping, multiple frames in flight) or using
fixed-function Vulkan Video encode for non-parity workloads.

## 4c. Root-cause investigation: per-wave GPU timestamps (2027-01-02)

The earlier "barrier-dominated" conclusion was **wrong**. Instrumenting
`VkQueryPool` timestamps around every one of the 203 wave dispatches (pass 1,
frame 10, `VK264_WAVE_PROF`) gave:

|measurement|value|
|---|---|
|wavefront total|60.256 ms|
|**sum of wave shader execution**|**60.181 ms (99.9%)**|
|sum of inter-wave gaps (barriers + dispatch)|~0.06 ms total (~0.3 µs/barrier)|
|mean wave execution|0.296 ms (~15 workgroups × 32 lanes)|

Barriers are effectively free. Unfusing Motion/Residual into two dispatches
per wave gave 61.26 ms exec vs 60.18 ms fused — fusion was not the problem
either. Compile-time ablation of the fused shader (same wave timestamps):

|variant|wave exec|attributed cost|
|---|---:|---:|
|base|57.8 ms|—|
|skip HEX loop|56.7 ms|1.1 ms (2%)|
|skip `parityRefineQpel`|55.4 ms|2.4 ms (4%)|
|skip `paritySubme()==2` hpel+SATD|46.6 ms|11.2 ms (19%)|
|skip entire `paritySubme()>=2` sub-partition search|38.0 ms|19.8 ms (34%)|
|skip `motion_main()`|15.5 ms|Motion = 42.3 ms (73%), Residual = 15.5 ms (27%)|

**True root cause:** veryfast sub-partition search (`parityDiaSearch` × 4
8x8 blocks + halves + subpel) performs **~350 sequential, candidate-dependent
SAD/SATD evaluations per MB**. Each evaluation issues dependent global loads
(`source`, `previous`, `halfPel`) at ~400-cycle latency, and each skewed wave
has only ~10–23 workgroups = **<1 warp per CU on a 28-CU GPU**, so there is
no other warp to switch to and no latency hiding. ~350 × ~400–800 cycles ≈
450k cycles/MB ≈ 0.3 ms/wave, matching measurement. With all wave barriers
removed (measurement only), all 203 waves overlap and the same work finishes
in **14.8 ms/frame** — 5× faster — confirming this is a latency/occupancy
problem, not a compute-throughput or barrier problem.

**Why x264 hits ~200 fps:** ~16 CPU cores running **frame-level threads**
(many frames in flight simultaneously, each with 4-cycle L1 cache and OoO
execution), ≈1.6M MB/s aggregate. Our GPU runs one frame at a time with
≤15 MBs in flight, so per-MB efficiency (~16 µs/MB across 28 CUs) is only
~1.6× worse than a single CPU core (~10 µs/MB), but we expose ~1/16 of the
concurrency.

**LDS-caching attempt (reverted):** loading source 16×16 + a 144×144 fullpel
reference window into shared memory once per MB made it *slower* (81.4 ms)
and broke parity: filling 5184 window words costs 162 uncoalesced loads/lane
(stride 180 words/row), more than the ~22 loads/lane the ~350 SAD calls
perform, and the LDS path did not cover halfpel planes.

**Path to actually beat x264 byte-exactly:** increase in-flight MBs by
**deterministic frame-level parallelism** — replicate x264's fixed
`i_mv_range_thread` MV clamping and DPB/row-progress synchronization so
multiple frames can be encoded concurrently on the GPU with identical bytes.
Within one frame, exact raster-causal MV prediction cannot be bypassed
(speculative fixed-point ME can oscillate to a different local minimum than
x264's raster scan). Relaxing byte-exactness (multi-slice, speculative ME,
or reduced search precision) would allow ~15 ms/frame today.

## 4d. Implementation-inefficiency hunt (2027-01-02)

Systematic per-function hunt for poorly optimized pieces (all measured with
per-wave GPU timestamps + compile-time variant SPV loading):

**WIN — 32-lane SATD (`2f2cbb0`, committed):** `paritySatdBlk` originally ran
only `(bh/4)*(bw/8)` = 2–8 active lanes out of 32 (6–25% utilization) and
performed 32 scalar pixel loads on each active lane; `nosatd` ablation showed
it was the single largest function (~26.2 ms of 57.8 ms wave exec). Rewrote
it so 8 lanes cooperate on each pair of 4x4 sub-blocks (4 pairs/pass, all 32
lanes active, 4 pixel loads/lane + LDS Hadamard). **Byte-exact 17/17**;
wave exec 57.8 → 45.8 ms, veryfast 120f CAVLC **75.2 → 60.7 ms/frame**
(13.20 → 15.93 fps), ultrafast CABAC 59.8 → 57.8 ms, superfast CAVLC
43.6 → 41.7 ms. Post-change ablation: Motion = 33.9 ms (66%), Residual =
17.1 ms (34%), SATD = 15.0 ms (down from 26.2), sub-partition search = 14.9 ms.

**Negative results (do not repeat):**
- *Packed 4-pixel SATD loads*: 63.4 ms (slower). Per-pixel loads coalesce
  better across a 32-lane wave than 4-row packed word loads.
- *4-way candidate SAD batching (`paritySad4`, 8 lanes/candidate)*: 60.9 ms,
  broke parity (unclamped ref reads at frame borders); even with bounds
  fallback, shuffle+barrier overhead cancels the latency overlap.
- *Explicit ILP batching of spatial/temporal candidate SADs*: 65.1 ms (slower)
  from extra live registers in the already-large 2.15 MB fused shader.
- *CABAC LDS lookup tables*: `cabacRangeLps`/`cabacTransition`/
  `cabacRenormShift` already live in fast constant storage; copying them to
  LDS gave 67.9 vs 59.8 ms and broke parity. CABAC entropy's 27.3 ms is
  inherent: `cabac.comp` has `local_size_x=1` and one workgroup per frame
  slice, coding 3600 MBs strictly serially (arithmetic-carry dependency),
  i.e. 7.6 µs/MB ≈ 57 cycles/bin on one thread — near-optimal for 1 warp.
- *Residual phase ablations* are confounded by decision changes: removing
  I16 luma scoring / transform / I4x4 changes MB types and makes the frame
  slower elsewhere. Residual is 17.1 ms (34%) with no obvious defect.

**Current exact-parity speeds** (120f 720×1280@24 QP30, median of 3):

|config|x264|Vk264 exact|gap|
|---|---:|---:|---:|
|ultrafast CAVLC|439.6 fps|41.45 fps|10.6×|
|ultrafast CABAC|394.4 fps|17.28 fps|22.8×|
|superfast CAVLC|355.4 fps|23.98 fps|14.8×|
|superfast CABAC|327.2 fps|14.00 fps|23.4×|
|veryfast CAVLC|264.3 fps|15.93 fps|16.6×|

## 5. Negative results already established (do not repeat)

|Experiment|Result|Reason|
|---|---|---|
|Packed fullpel/halfpel SAD, subgroup SAD, bitmask intra scan|17/17 exact, 7.00 → 13.31 fps|Kept|
|Fused `parity_wave` + scoped `vectorBarrier` + conditional pass 2|17/17 exact, +33%|Kept|
|Persistent global wave barrier (`memoryBarrierBuffer`, 28 WGs)|9.36 fps|28× more device-scope L2 flushes than 203 hardware barriers|
|Persistent kernel with all buffers `coherent`|9.17 fps, 55 s driver compile|L1 bypass on pixel loads; huge compile|
|Row-serial 1 WG/row, O(1) exact prefix count|1.30 fps (exact)|1 active CU; 3 `memoryBarrierBuffer()` per MB|
|`vkCmdPipelineBarrier2` / `BY_REGION_BIT`|no gain (<1%)|AMD driver path equivalent|
|`atomicAnd(counter,0)` spin read|`VK_ERROR_DEVICE_LOST`|AND with 0 zeroed the barrier counter (use `atomicOr(...,0)` or `atomicLoad` Acquire)|

## 6. References

- Khronos, *Understanding Vulkan Synchronization* (2021); *Vulkan
  Synchronization2 / Events* spec; `GL_KHR_memory_scope_semantics` (2018).
- RasterGrid, *Vulkan memory barriers and image layouts explained* (2026-03);
  zeux.io, *Writing an efficient Vulkan renderer* (2020).
- AMD GPUOpen, *RDNA Performance Guide* (2023); AMD *RDNA3 ISA Reference*;
  LLVM *AMDGPU Memory Model* (2027); `ROCm/hrx-system` shader-memory notes.
- George & Ashbaugh, *Wavefront Parallel Processing on GPUs with an
  Application to Video Encoding Algorithms*, IWOCL 2017.
- Merrill & Garland, *Single-pass Parallel Prefix Scan with Decoupled
  Look-back*, NVIDIA Research NVR-2016-002.
- Contini et al., *Decoupled Fallback: A Portable Single-Pass GPU Scan*, SPAA
  2025.
- *Portable inter-workgroup barrier synchronisation for GPUs*, PPoPP 2016.
- *Are Your GPU Atomics Secretly Contending?*, PLOS 2025.
- x264 source (`encoder/analyse.c`, `encoder/encoder.c`, `common/common.h`) and
  `akuvian.org/src/x264/sliceless_threads.txt`; x265 docs *Threading* and
  `source/common/wavefront.cpp`; SVT-AV1 `Docs/svt-av1-encoder-design.md`.
- AMD, *GPU-driven Rendering in Vulkan* (`VK_AMDX_shader_enqueue`), SIGGRAPH
  Asia 2024; Khronos *Video Encoding and Decoding with Vulkan Compute Shaders
  in FFmpeg* (2026-03).
