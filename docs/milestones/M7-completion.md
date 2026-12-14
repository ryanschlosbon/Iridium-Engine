# M7 Completion (M7.9–M7.12) Execution Plan

## Header

- **Milestone:** M7 — GPU Scene and Indirect Visibility, completion slices M7.9–M7.12
- **Status:** **Accepted by the owner 2026-12-14.** M7.9–M7.12 done; M7.8 carried to
  its post-M8 resumption. See "Completion report". Phase-1 report:
  `docs/performance/M7C-owner-cases-phase1-2026-10-07.md`.
- **Lead:** one Claude Code lead session for all four slices
  (`docs/milestones/M7-completion-task-lead-prompt.md`)
- **Branch / PR:** `m7-completion` from `main` (`8a9a601`); one PR into `main`
- **Last updated:** 2026-12-14
- **Parent plan:** `docs/milestones/M7-gpu-scene-indirect-visibility.md`. This document
  supersedes that plan's M7.9–M7.12 slice text, which is linked from its header. The
  parent keeps the candidate register, invariants, M7.0–M7.8 history and decision log.
- **Entry hand-off:** `docs/milestones/M9-to-M7.9-handoff.md`
- **Exit hand-off:** `docs/milestones/M7-to-M9c-handoff.md`
- **Governing ADRs:** ADR-0003, ADR-0005/0012 (transparency), ADR-0006, ADR-0007
  (photometric lights), ADR-0014, ADR-0015, ADR-0016, ADR-0017. ADR-0008/0009 apply
  where local shadows change.
- **Budgets and evidence tiers:** `docs/performance/FRAME_BUDGET.md`,
  `docs/performance/M7-performance-fidelity-contract.md`
- **Reference system:** RTX 4090, i9-14900K, 64 GB DDR5-6000, native 3840x2160. The
  raster target is 144 FPS (6.94 ms).

## Objective and user-visible outcome

When M7 is accepted:

- adding model instances costs CPU and GPU time in proportion to *visible* work. An
  off-screen car records no transparent work, sorts nothing and shades nothing;
- moving the camera close to glass costs only the shading the glass actually needs,
  and the cost is attributed, bounded and reported;
- a very bright point light costs no more than its authored or perceptually bounded
  influence requires, and editing it does not re-render work that its edit cannot
  change;
- a geometry-only, material-only, one-primitive or one-texture edit recooks only its
  dependent products. Oversized models appear progressively without an upload hitch;
- standard opaque surfaces have a measured indexed visibility/material-resolve
  experiment with a recorded production decision against packed deferred;
- the M7 acceptance gate passes, M7.8 is explicitly carried to its post-M8
  resumption, and M9c can start from a written hand-off.

## Current context (audit 2026-10-07, source `8a9a601`)

Four read-only audits re-inspected the source. Findings that correct or sharpen the
lead prompt and earlier plans are marked **[correction]**.

### Transparency (owner case 1)

- Transparent packets get **no side-plane frustum test**. The only cull is a
  view-space near/far interval test in `prepareTransparentWorkInterval`
  (`src/renderer/rhi/DrawPacket.h:129-200`), applied only to Classified packets at
  `src/extraction/RenderExtractor.cpp:1190-1198`. An off-screen car inside the depth
  range is fully requested, sorted, previous-transform-resolved and recorded.
- **[correction]** The 26,910 "ambiguous sort intervals" is a diagnostic *pair*
  count from an O(n log n) Fenwick sweep (`DrawPacket.h:303-375`) on a worker task.
  It is a symptom of work volume, not itself the cost. The costs are the sort
  (`ParallelDrawSort.cpp`), per-packet previous-transform binary searches,
  `submitForwardQueues` observation scans (`VulkanVertexBackend.cpp:2286-2403`),
  per-packet recording (`VulkanForwardFeature.cpp:134-260`), and the refraction
  pyramid, which is built whenever the compatibility queue is non-empty
  (`VulkanVertexBackend.cpp:2338`).
- Transparent packets are always direct; GPU-scene observation skips transparent
  submeshes (`GpuSceneObservation.cpp:61-62`), so instance bounds cannot reject them.
- The opaque frustum helper (`GpuSceneFrustum`, `GpuSceneVisibility.cpp:28-88`) is
  reusable but internal. Main-view classification uses the unjittered `projMatrix_`
  (`RenderExtractor.cpp:914-938, 1034`); the jittered matrix lives only in
  `viewTransport.jitteredProjection`.
- Culling is order-safe. Sorted and Classified compatibility orders are total
  pairwise orders with an identity tie-break, so removing packets does not reorder
  survivors. The atlas planner breaks ties by work identity. Side effects to handle:
  the previous-transform cache keeps only keys resolved this frame, so a re-entering
  packet would get zero motion for one frame. Layered/OIT residency hysteresis
  observes the queue. Layered `isPacketResolved` indexes the queue, so culling must
  happen in extraction.

### Glass close to the camera (owner case 2)

- The complex-forward light loop evaluates directional/spot/point shadow visibility
  for every listed light **before** any `noL` test
  (`assets/shaders/include/complex_material_body.glsl:904-986`; deferred tests `noL`
  first). Glass with a PCSS point light pays up to 96 taps per light per pixel.
- Every coat/sheen/iridescence lobe repeats probe-cluster selection
  (`environment_ibl.glsl:125-201`); transmission repeats it again.
- The compatibility forward pass draws back to front and writes depth, so nested
  glass is fully shaded with no early-Z benefit (`VulkanProductionRenderGraph.cpp:886-901`).
- Layered tiers return `NearPlaneFallback` for near-clipped or camera-intersecting
  packets (`Ordinary2Atlas.h:133-136`), and `AtlasCapacityExceeded` beyond their area
  caps (Ordinary2 1/4 screen, Hero4 1/2, Cinematic8 full). A close camera therefore
  likely pushes layered glass back into compatibility forward.
- Deep tiers re-rasterize every draw N+1 times over the island rect
  (`VulkanLayeredTransparencyFeature.cpp:837-961`).
- The refraction pyramid is full-resolution RGBA16F + R32F with a full mip chain, one
  dispatch per mip, and its cost does not depend on glass coverage.
- M9.8e reactive coverage adds no passes: a dual-source output, a velocity fetch and
  a push-constant previous matrix.

### Bright point light (owner case 3)

- **[correction]** No code derives a light's influence radius from intensity. Range is
  the authored `rangeMeters` (default 10 m), copied unchanged by `LightExtractor.cpp:315`.
  Shading applies `W(d,r) = clamp(1-(d/r)^4,0,1)^2` (`direct_lighting.glsl:18-23,
  56-64`), consistent with ADR-0007 item 6. Steady-state GPU cost does not depend on
  candela.
- Intensity does reach cost through **invalidation**:
  - Any light-record change (including intensity or colour) dirties the local shadow
    as `LightChanged` (`LocalShadow.cpp:475`). A point light re-renders all six faces,
    even though shadow depth does not depend on radiometry.
  - `reflectionProbeLightingRevision` hashes every light's record revision
    (`RenderExtractor.cpp:75-82, 740-759`). Any light edit anywhere can therefore
    request every realtime probe capture.
  - So dragging the intensity slider re-renders the cube and may recapture probes
    every frame.
- Range drives steady cost: cluster count/fill loop over each light's cluster AABB
  volume (O(r^3)); a light whose sphere crosses the near plane covers every tile of
  its slices (`clustered_lighting.glsl:97-154`). The point-cube far plane is the
  range, so caster sets grow with it. A user who raises intensity and sees the light
  clip at its range will raise range too.
- All five cluster passes share one timestamp (`gpu.lighting.cluster`); there are no
  per-face point-shadow scopes.
- Exposure: manual EV is known on the CPU per view; auto-exposure is GPU-resident with
  no readback (`VulkanExposureFeature.h`).

### Backend, CPU frame, cooking and visibility (M7.9–M7.11)

- `VulkanVertexBackend.cpp` is **2,496** lines. Cheap code-motion candidates (about
  600 lines in total): runtime-info and string helpers (34-124, 1392-1539),
  `applyTransparencyPyramidTopologyChange` and `prepareFrameTopology` (976-1091,
  1540-1644), TAA/exposure staging (1967-2003), cluster setup in `submitLightingPass`
  (2243-2262, which computes `clusterGridDimensions` twice), transparency staging in
  `submitForwardQueues`, qualification observer blocks, and probe rebind lambdas.
- Command recording is serial: one primary buffer per frame slot and no secondary
  buffers. The heaviest loop is `VulkanOpaqueFeature::recordGBuffer`. Parallel
  recording was deferred from M7R (about 3.1 ms of GBuffer recording on H-stress).
- Per-view derived math is recomputed in at least six places: inverses in
  `VulkanDeferredLightingFeature.cpp:284-285`, `ClusteredReflectionProbes.cpp:203-204`
  and `VulkanReflectionProbeFeature.cpp:559`, and `proj*view` three times.
- R5c.4e main-opaque CPU classification uses unjittered matrices and is kept by
  decision for production counters (about 0.23 ms on T-F7).
- **[correction]** In current source, embedded texture CookKeys
  (`GltfModelImporter.cpp:1002-1025`) do **not** hash model geometry/LOD settings.
  The parent model CookKey hashes all settings bytes (`CookKey.cpp:38-67`), and
  texture payloads are embedded in the one parent artifact (MTX1), so any setting
  edit re-serializes and re-hashes every texture. The 2026-09-01 "76 texture misses"
  report may reflect a cold or different DDC root or a different target; it must be
  re-measured before designing the fix.
- Schema-7 "LOD children" are primitives inside the parent manifest, not independent
  artifacts. Geometry and LOD cooking are serial; only embedded textures use a
  `Background` `parallelFor`. Reimport and preparation run on `Background` strands.
  There is no editor priority.
- Runtime publication is whole-model and atomic (`AssetIntegration.cpp:727-760`). An
  oversized model publishes as the first upload of a tick (1 GiB cap) on top of a
  128 MiB per-tick budget and a 64 MiB staging ring. Last-known-good is whole-asset.
- Debug/Release texture codec payloads differ under one CookKey (41 of 76); build
  configuration is not part of the key.
- No visibility-buffer code exists. The GBuffer (Reference layout default) is
  4x RGBA16F + R32_UINT + RG16F velocity; deferred lighting writes alpha 1.

### Tooling constraints

- Runners take fixtures only from the tables in `tools/m7r/M7RFixtures.ps1`
  (`$M7RModels`, `$M7RFrozenSet`, `$M7RTimingRoutes`); admission rejects unknown routes.
- A benchmark fixture loaded exactly **one** cooked model artifact
  (`BenchmarkScene.cpp:64`). M7.P1 resolved this: see the decision log, 2026-10-07.
- Fixture lights are static; there is no scripted light animation.
- The Porsche Carrera (`models/porsche_911_carrera4s`) is not in `$M7RModels`.

## Invariants

The lead prompt's invariants are authoritative. In summary:

- **Identity:** scene UUID and asset/subasset GUIDs persist; GPU slots, offsets and
  indices are transient (ADR-0014). Material-only edits never recook geometry.
- **Visibility:** main, shadow, probe and selection visibility are independent.
  Main-camera culling never removes a shadow caster or reflection participant.
  Uncertain culling or residency fails visible. Transparent culling is per view and
  conservative over each primitive's world AABB. Culling never reorders visible
  transparent work.
- **M9 contracts:** scene-colour alpha is revealage and opaque writers output 1.
  Opaque writers also write velocity. Jittered matrices never reach culling, Hi-Z,
  clustering, LOD, shadows, probes or layered atlas rects. Temporal state goes through
  `createHistory`.
- **Shading:** one clustered-light representation (ADR-0006/0007); shared BSDFs;
  scene-linear AP1 until the single output transform; ADR-0007 inverse-square
  photometrics stay, and range remains a fade/culling boundary.
- **Graph and frame:** declared passes and resources; barriers from usages; no render
  passes, `waitForAllFrames`, blocking uploads or `std::function` frame callbacks;
  zero steady-frame allocations on timing routes.
- **Fallbacks:** LOD and Hi-Z workload-selectable; conventional shadows and direct
  submission available; VSM default-off, compiling and tested.
- **Layering:** qualification code stays in `iridium_qualification`, with no test
  hooks in core interfaces. New code goes into feature owners; files stay under 2,500
  lines (`GltfModelImporter.cpp` and `AssetBrowserPanel.cpp` remain the recorded
  exceptions).
- **Kept behaviour:** ADR-0013 live transport switching, ADR-0017 history across
  rebuilds, and resize/zero-extent safety.

## Scope and non-goals

**In scope:** the three owner performance cases and the M7.10 fixes they motivate;
the rest of M7.10; M7.9; M7.11; M7.12 including the acceptance report and the
M7-to-M9c hand-off.

**Out of scope:** the lead prompt's list. That is M9c, M8, M7.8 VSM resumption,
M10, M9b, M11, the M9 TAA open items and the material editor follow-ups. The Porsche
mixed-class glass ordering defect is also out, unless a performance case proves it
is the same code path; in that case the lead raises it with the owner first.

## Measurement policy for this plan

- **Two routes per owner case.**
  - *Product route*: TAA, auto-exposure and bloom on, matching what the owner sees.
    It is used for attribution and the phase-1 before/after report, passed as
    `-ExtraArgs "--anti-aliasing taa --exposure auto --bloom on"`; a later flag wins
    over `Get-M7REngineBaseArgs`.
  - *Measurement route*: the pinned M7R route, used for refactor-tier identity and
    timing pairs.
- **Report, per fixture:**
  - GPU pass medians, p95 and p99;
  - non-wait CPU, split by stage critical path and aggregate worker time;
  - `acquire`, `present` and `frame_fence_wait`, reported separately;
  - requested, visible and recorded counts per queue;
  - committed memory by category, and steady allocations.
- **Attribution runs** are single-process diagnostics (500 + 2,000 frames). Fix
  evidence uses the tier in the slice.
- **Machine state:** ask the owner before any timing or admission run, and record
  the state with every pair.
- **Editor gap:** fixtures run headless, without the editor UI. If a case does not
  reproduce in fixtures, ask the owner for the scene document and the exact
  interaction.

## Vertical slices

Only one slice is `In Progress` at a time. Each slice states its evidence tier. A
fix that changes pixels is feature tier; a fix that must not is refactor tier, and
any byte-identity exception is explained.

### Phase 1 — owner performance cases

#### M7.10.0 — Backend headroom (refactor tier) — first, because phase-1 fixes touch forward submission

- **Move:**
  - runtime-info and string helpers into `VulkanRuntimeInfo.cpp`;
  - transparency-pyramid topology and frame-topology preparation into the forward
    or layered owners;
  - TAA/exposure staging into `VulkanTemporalAntiAliasingFeature` and
    `VulkanExposureFeature`;
  - cluster setup, computed once, into `VulkanClusterLightingFeature`;
  - the qualification observer blocks into `VulkanExtensionHooks`.
- **Target:** the backend under 2,000 lines, with no behaviour change.
- **Evidence:** Debug and Release tests; byte-identical frozen set (`m9-g8`) with
  `-SyncValidation`; one matched T-F1/T-F7 timing pair.

#### M7.P1 — Owner-case fixtures and baseline attribution (no engine behaviour change)

- **Fixtures** (new manifest `assets/m7c-owner-cases-manifest.v1.json`; Porsche
  Carrera added to `$M7RModels` and cooked; routes added to `$M7RTimingRoutes`):
  - **PC1 many objects:**
    - Porsche composition with N = 1, 4 and 16 instances, each in three states:
      all visible, half off-frustum, and all off-frustum (camera turned away);
    - Alfa composition with N = 16, all visible;
    - the existing 256-instance stress fixture, `m7_many_instance_stress_v1`.
  - **PC2 close to glass:** Porsche with one directional and one shadowed point
    light. A camera series puts glass at about 5%, 25%, 60% and about 100% of the
    screen (windshield close-up). Coverage comes from a separate
    `--profile-transparent-overdraw` run, because that counter costs time.
  - **PC3 point-light cost** (re-scoped from the owner's answer, 2026-10-07):
    - **Owner observation:** the camera sits between the 930 and the 911 in the
      editor. With no point light it runs at about 300 FPS (3.33 ms); adding one point
      light drops it to about 220 FPS (4.55 ms), roughly +1.2 ms wall time,
      **regardless of intensity**. Range scales the cost; source radius barely
      matters. Spot and directional lights cost less.
    - **Fixture:** the 930 and the 911 with the camera between them. This needs the
      multi-model harness (below), pulled forward from M7.12.
    - **Variants:**
      - no light;
      - one point light, with range 5, 10, 20 and 40 m;
      - unshadowed, High (hard) and Ultra (PCSS);
      - the same scene with one spot light and with one directional light, for the
        relative cost;
      - one intensity point at 1e3 and at 1e6 cd, confirming independence.
    - **Attribution targets:**
      - the point-cube shadow raster: is the cube re-rendered in steady frames, for
        example by the global caster revision?
      - shadow sampling taps in deferred and complex forward;
      - cluster assignment against range;
      - deferred and forward light-loop cost.
  - **Multi-model harness (qualification-only, pulled forward from M7.12):** a
    composition fixture may name several source assets, each with its own
    `--cooked-model-artifact`. It lives in `src/qualification/harness/BenchmarkScene`
    and the manifest parser; core interfaces are unchanged.
- **Attribution:** product and measurement routes, single process, with the full
  counter and pass breakdown. Captures (`scene`, `scene-resolved`, `final-sdr`) of
  each fixture for visual reference, inspected by eye.
- **Deliverable:** `docs/performance/M7C-owner-cases-baseline-2026-10.md`, with the
  attribution table per case and the fix candidates ranked by measured cost.

#### M7.10.1 — Conservative transparent frustum culling (refactor tier target)

- **Culling:** build one `GpuSceneFrustum` per `extract` from the unjittered
  `projMatrix * viewMatrix`, for the scene and preview views. Expose the AABB-plane
  test from `GpuSceneVisibility` as a public RHI helper. Reject a transparent packet
  whose world AABB is outside any plane. Keep invalid-bounds packets (fail visible).
  Apply the existing depth cull to every execution mode.
- **Skip whole models:** a per-model union of transparent submesh bounds, cached
  beside `TransparentSubmeshList`. Its whole-model rejection skips the per-submesh
  8-corner transform for off-screen models.
- **Keep previous transforms of culled keys alive** in `PreviousTransformCache`, so
  a re-entering packet keeps correct motion under TAA (contract 3 spirit).
- **Counters:** `transparent.work.requested`, `transparent.work.frustum_rejected`,
  `transparent.work.visible`, and `transparent.model.frustum_rejected`.
  `draw.requested.transparent` stays meaning queue size, now documented as
  post-cull.
- **Evidence:**
  - the TAA-off frozen set byte-identical. Off-screen packets contribute no pixels;
    the pyramid build is skipped only when no compatibility packet survives, and
    then nothing samples it;
  - PC1 before/after on both routes;
  - TF-pan and TF-disocclude motion evaluation, to show no re-entry regression;
  - a matched timing pair.

#### M7.10.2–M7.10.4 — Fixes chosen by attribution (tier per fix)

Candidates. The P1 baseline decides which proceed and in what order; anything
unmotivated by measurement is dropped from phase 1.

- **Bright light, invalidation (refactor tier; low priority).** The owner's
  steady-state case does not depend on intensity, so this item is not motivated by
  that case. It removes real edit-time waste and is exact, so it is kept as an
  optional cheap fix:
  - split the light record revision into a *shadow-geometry* revision (type,
    position, orientation, range, cone, source radius, shadow settings) and a
    radiometric revision. Local shadows go dirty only on the former;
  - scope `reflectionProbeLightingRevision` per probe to lights whose range sphere
    intersects the probe's capture sphere.
  - Both are exact: shadow depth does not depend on radiometry, and a light outside
    a capture sphere contributes `W = 0`.
- **Bright light, range cost (refactor tier if light lists change only by
  zero-contribution entries):**
  - a tighter sphere-vs-cluster-AABB test in count/fill;
  - per-pass cluster timestamps for attribution;
  - near-plane-crossing lights limited to their projected screen rect.
- **Bright light, perceptual bound (feature tier).** Owner decision 2026-10-07: do it
  only if measurement shows the "barely visible" part of the authored range is
  substantial *and* costly. Otherwise it is not built.
  - an optional *Auto* range mode that bounds the effective culling radius where
    exposed luminance falls below a threshold, using manual EV or EV compensation
    (auto-exposure is GPU-resident; any readback lags 2–3 frames);
  - authored range stays authoritative unless the light opts in.
  - It would be measured on PC3 as the fraction of the range sphere's shaded pixels
    whose exposed contribution is below threshold.
- **Glass:**
  - skip shadow evaluation for a light when every BSDF lobe for that light
    (reflection and transmission) is provably zero. Refactor tier only if exact,
    because transmission lights back faces;
  - hoist probe-cluster selection once per pixel across lobes (refactor tier if
    exact);
  - measure layered near-plane and capacity fallback rates; if the fallback
    dominates, a near-plane-tolerant rect is a feature-tier change;
  - measure the refraction pyramid against coverage.
- **Many objects beyond transparency:** extraction per entity, opaque CPU
  classification (R5c.4e), GBuffer recording (parallel recording is M7.10.6; it is
  pulled forward if attribution shows it dominating; renumbered M7.10.8), shadow caster and probe
  membership.

#### Owner checkpoint (stop)

Report to the owner:
- fixtures and attribution;
- fixes, with each one's tier classification;
- before/after tables on both routes;
- images.

Wait for the owner to verify by eye in the editor, and continue to phase 2 only after
the owner replies.

### Phase 2

Order: M7.10 remainder → M7.9 → M7.11 → M7.12. (2026-10-07: slices renumbered after
phase 1 used M7.10.0–M7.10.6.) M7.10 comes first because parallel
recording and per-view caching change frame structure that M7.11's resolve passes
then build on. M7.9 is mostly asset-pipeline work, so it can overlap with M7.10
kernel benchmarks run as isolated subagent lanes.

#### M7.10.7 — Per-view derived math (refactor tier)

- Add `ViewDerived` to the per-view record, computed once in `finalizeView`. It holds
  unjittered `viewProjection`, both inverses, frustum planes and cluster-grid
  dimensions; jittered fields stay raster-only.
- Replace the six recomputation sites.
- Evidence: byte-identical frozen set and one timing pair.

#### M7.10.8 — Parallel command recording (refactor tier)

- Record GBuffer bins (then shadows and forward, if measured) into secondary command
  buffers. Use per-worker, per-frame-slot pools on `FrameCritical` tasks, with no
  steady allocation. Execute them in the original order inside the dynamic-rendering
  scope (`VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT`).
- Draw order is unchanged, so output is byte-identical.
- Gate it on the H-stress and T-F7 CPU wins against the serial path, with a
  tiny-workload serial fallback.
- **Rescoped 2026-12-02 (see the decision log):** recording is about 0.1 ms; the
  culler's CPU plan is the cost. The telemetry pass was removed. Parallel recording is
  deferred until a workload shows recording as the bottleneck.

#### M7.10.8b — Opaque plan cost (refactor tier)

- Profile `VulkanOpaqueIndirectCuller::plan`/`buildBins` (per-primitive asset
  resolution through function pointers, candidate build, resident-LOD prefix) on
  F3-stress and F7-lod.
- Reduce what the evidence shows. Candidates: reuse bins and candidates while the
  submission's membership revision and residency are unchanged; resolve assets once
  per bin. Byte-identical captures, candidate host bytes (digest) and counters.

#### M7.10.9 — Cluster assignment reprofile (tier per change)

- Per-pass timestamps on current workloads (PC3, T-F5, a cluster-stress route).
- Reduce only the passes evidence identifies. Keep one shared product for deferred
  and forward.

#### M7.10.10 — R5c.4e revisit

- Once GPU counters cover visibility, move the CPU classification into the
  qualification oracle; otherwise re-record the decision with current numbers.

#### M7.10.11 — Benchmark-gated candidates

Each candidate gets an experiment record using the contract template, and is
classified production, workload-selectable, experimental or rejected:
- DirectXMath, GLM SIMD and SoA kernels behind an internal boundary (frustum, AABB
  transform, affine compose, view derivation);
- LTCG and PGO (a toolchain change: owner approval);
- an AVX2 tier;
- a conditional depth prepass;
- async compute, gated on the timeline.

#### M7.9.0 — Recook re-measurement (no behaviour change)

Re-run the 2026-09-01 geometry-only edit against a warm DDC on the current importer,
and measure the material-only, one-primitive, one-texture, unchanged and superseded
edits. Record:
- per-stage time, cache hits and parent bytes;
- whether textures are re-encoded, or only re-serialized inside the parent.

This replaces the assumed defect with a measured one.

#### M7.9.1 — Child products and CookKeys

- **Children:** texture views, per-primitive geometry and LOD levels become
  independent DDC artifacts, each with its own CookKey. A key hashes only its
  inputs:
  - the texture key: image hash, semantic and colour space, codec identity, and
    build-configuration identity, which closes the Debug/Release key gap;
  - the primitive key: primitive source hash plus geometry and LOD settings.
- **Parent:** a deterministic manifest of child keys and payload hashes in fixed
  slot order. Its bytes do not depend on worker order.
- **Compatibility and future hooks:** schema advance with explicit migration; frozen
  products remain readable. Meshlet and RT attachment points are reserved.
- **Library check:** if geometry processing would benefit from meshoptimizer,
  explain it to the owner first (library policy).

#### M7.9.2 — Bounded cook job graph

- A deterministic DAG on the M7R task system at `Background` priority: per-texture,
  per-primitive and per-LOD jobs with memory and worker limits, newest-revision
  cancellation, and editor priority (the asset being viewed is admitted first).
- Telemetry: stage, worker, cache hits and cancellation latency.

#### M7.9.3 — Progressive, budgeted publication

- Publish child products by visible demand within per-frame byte and time budgets.
  Missing textures use semantic fallbacks; missing geometry uses a bounds proxy or a
  resident coarser LOD. Last-known-good is per child; a parent revision is never
  mixed.
- M9 contract 3: content swaps keep the instance's previous transforms. Check with
  TF-teleport and TF-disocclude, and confirm no streaming swap ghosts.

#### M7.9.4 — Edit-case acceptance matrix

Prove the material-only, one-primitive, one-texture, unchanged, superseded and
oversized-model cases (FRAME_BUDGET "Import, cooking, and publication").

#### M7.11 — Indexed visibility/material-resolve experiment (feature tier)

- **Payload:** depth plus an R32G32_UINT visibility payload holding the
  instantiated-primitive handle and the triangle id. Emitted by an indexed GPU-scene
  pass now, and by M8 mesh shaders later through the same encoding.
- **Resolve:**
  - a compute or full-screen resolve reconstructs barycentrics and analytic
    derivatives (ray-differential or barycentric-derivative), fetches attributes
    through ADR-0014 records, and evaluates the standard material;
  - it writes the M2 canonical cache and velocity (from previous transforms) and
    reuses deferred lighting, which writes alpha 1.
- **Scope:** standard opaque materials only. Alpha-clip uses the explicit forward
  class unless restricted opacity is sufficient.
- **Identity expectation:** analytic derivatives will not reproduce hardware quad
  derivatives bit for bit, so texture LOD may differ. The expected classification is
  feature tier with a stated reason; the TAA-off identity route stays on packed
  deferred, the default.
- **Compare the complete chain:** images, GPU time, bandwidth and attachment memory,
  material coherence and divergence. Run it on representative scenes: the three-asset
  fixture, PC1 and the 256-instance stress.
- **Decision:** production, workload-selectable, experimental or rejected. Packed
  deferred remains the fallback.

- **Slices (lead, 2026-12-13, from the current-source survey):**
  - **11a, foundations (refactor tier, no image change):**
    - `--opaque-path gbuffer|visibility` (enum, CLI, config chain, report
      field). The default stays `gbuffer`.
    - Buffer device addresses (Vulkan 1.2 core feature, no library).
      Geometry arenas gain storage/device-address usage.
    - A Vulkan-owned geometry address table indexed by the legacy geometry
      handle the ADR-0014 geometry record already carries
      (`storage.x`). It holds the vertex address, the index address and
      the index type. The ADR-0014 records are unchanged.
    - The payload ABI (`visibility_payload.glsl` with a C++ mirror):
      - `x` = dense instantiated-primitive index;
      - `y` = LOD ordinal (high 4 bits) plus the triangle index within the
        selected geometry (low 28 bits);
      - all ones = no surface.
      A mesh-shader emitter can write the same pair.
  - **11b, visibility raster plus resolve (feature tier, Reference
    layout, LOD off):**
    - `visibility.raster` writes `depth.opaque` and the R32G32_UINT
      payload. The vertex shader is a GPU-scene shader; the fragment
      shader has no texture work.
    - `visibility.resolve` is a full-screen fragment pass. It writes the
      six GBuffer attachments with the same clear values and discards
      empty pixels.
      - It reconstructs perspective-correct barycentrics and their
        screen derivatives from the three clip-space vertices.
      - It fetches vertices through the address table.
      - It evaluates the standard material through a shared
        surface-evaluation include (factored out of
        `canonical_gbuffer_body.glsl` with byte-identical GBuffer
        output), using `textureGrad`. Gradients are pushed through each
        texture's UV transform.
      - Velocity comes from the current and previous transforms of the
        same instance.
    - Deferred lighting is unchanged and writes alpha 1.
  - **11c, coverage:**
    - GPU LOD (the selected ordinal travels in the payload).
    - Alpha-mask materials (the visibility fragment samples opacity only).
    - The packed layouts.
    - The direct-submission fallback.
    - The editor selection masks and debug views.
  - **11d, per-vertex payload** (added 2026-12-13, see its entry).
  - **11e, measurement and decision** (was 11d):
    - The complete chain against packed deferred on the three-asset
      fixture, PC1 and the 256-instance stress. It covers:
      - images (scene-linear and output);
      - GPU time per pass;
      - attachment memory and estimated bandwidth;
      - material coherence (distinct materials per 8×8 tile).
    - Classification and record.
  - **11f, promotion** (added 2026-12-13, owner decision after 11e):
    `--opaque-path auto` becomes the default, selecting visibility when the
    device supports it and the G-buffer path otherwise; see its entry.

#### M7.12 — Production qualification and hand-off

- **Harness:** the multi-model composition built in M7.P1 lets the fixed native-4K
  three-high-fidelity-asset scene mix Porsche, Alfa and a third asset.
- **Acceptance gate:** run the roadmap M7 gate, covering:
  - static, moving, off-screen, occluded and LOD cases, with presentation wait
    separated;
  - the recook and residency matrix;
  - the visibility-path decision.
- **TAA-on fixtures:** add them to the qualification sweep in the `scene-resolved`
  domain, with measured envelopes.
- **Before/after:** re-run the owner cases as evidence.
- **Reports and documents:**
  - the M7 acceptance report, accepting M7 with M7.8 carried to its post-M8
    resumption;
  - `docs/milestones/M7-to-M9c-handoff.md`;
  - updates to ROADMAP (M7 `Accepted`, M9c `Ready`), FRAME_BUDGET and
    PROJECT_CONTEXT "Current direction".

## Delegation and integration

- The lead owns integration, shared headers and shaders, the graph, the executor,
  CMake and the model schemas. No two concurrent writers touch those.
- **Subagents** (each writer in its own worktree, built under the disk rules):
  - read-only audits;
  - fixture and manifest authoring;
  - metric tooling (`Summarize-*` extensions);
  - CPU kernel benchmarks (M7.10.11), as isolated targets;
  - the cooker child-product work (M7.9.1–2), after the lead fixes the schema;
  - the visibility resolve shader, once its ABI is frozen.
- C: has about 153 GB free (2026-10-07). A lane worktree costs about 25 GB, so run at
  most two lanes at once and delete build directories when a lane ends. Scan for
  junctions and symlinks before any recursive delete. Worktree removal needs the
  owner's approval.

## Verification

- Always build with `tools/m7r/Build.ps1` (`-Preset x64-debug` and `x64-release`, `-Test`).
- **Refactor tier:**
  - `tools/m7r/Run-FrozenCaptures.ps1 -SyncValidation`, then
    `Compare-FrozenCaptures.ps1` against `out/m7r/captures/m9-g8`;
  - one `Run-TimingPair.ps1` pair on a quiet machine.
- **Feature tier:**
  - `tools/m9/Run-FeatureAdmission.ps1 -RequireQuiet`, with per-fixture envelopes;
  - `Run-MotionEvaluation.ps1` where motion or streaming is involved;
  - memory and counters.
- **Every slice:** `--qualification-allocation-trace` on the timing routes; image
  inspection by eye (`--require-capture-signal`); resize and transport-switch smoke
  when the graph changes.

## Risks, fallback and rollback

| Risk | Mitigation |
|---|---|
| Transparent culling drops visible glass (bad bounds, instance batches) | Conservative world AABB; invalid bounds fail visible; instance batches use the union bound; capture comparison on PC1/PC2 and the frozen set |
| Re-entering glass loses motion for a frame | Keep previous-transform entries for culled keys; motion evaluation |
| Shadow-revision split misses a geometry-affecting field | Enumerate fields from `PackedGpuLight`; test each field's dirty reason |
| Perceptual cutoff visibly clips lights | Opt-in Auto mode only; authored range default; feature-tier image gate; owner judges by eye |
| Owner cases do not reproduce headless | Ask for the editor scene and interaction; add an editor-route measurement |
| Parallel recording costs more than it saves on small scenes | Workload threshold and serial fallback |
| Child-product schema churn invalidates caches | Explicit schema advance; frozen products readable; recook measured |
| Visibility resolve loses derivative or material fidelity | Packed deferred stays default; feature-tier gate on representative scenes |
| Disk exhaustion on C: | At most two lanes; transient references deleted; usage checked before runs |

## Open questions for the owner

None open. Answered at M7.12 (2026-12-14):

1. **Gate accepted** with its frame-time criterion partly met (the visibility default is
   3.8–7.9% slower on GPU than the direct CPU route on the three-car gate scene, and wins
   on the owner cases and dense scenes).
2. **bc7e eye check done:** looks fine. Owner note: the 930's ground text gets blurry
   quickly at steep angles and distance; not very noticeable, revisit if larger scenes
   look too soft. Lead finding: no material sampler enables anisotropic filtering
   (`SamplerDesc::maxAnisotropy` defaults to 1 and nothing raises it, although the device
   enables `samplerAnisotropy`), so grazing-angle textures use trilinear filtering only.
   Follow-up: enable anisotropic filtering (feature tier).
3. **Progressive-publication budgets admitted** (64 MiB, 1 ms), on the lead's
   recommendation: measured neutral, they bound the upload hitch, and a starved stream
   is only softer for a few frames.

Earlier: none open. The two-car scene was never saved, so PC3 is the reference approximation
(owner, 2026-10-07).

## Decision log

- **2026-10-07 — Plan audit corrections.** The intensity-derived light radius does
  not exist (range is authored); intensity reaches cost through shadow and probe
  invalidation. Ambiguous intervals are a diagnostic pair count. Embedded texture
  keys do not hash geometry settings in current source, so M7.9 re-measures first.
  Fixtures support one model each, and mixed-asset scenes need a qualification-side
  harness extension (M7.12). Recorded so later slices do not design against stale
  descriptions.
- **2026-10-07 — Slice order.** M7.10.0 backend headroom precedes the phase-1 fixes,
  because they touch `submitForwardQueues`. Phase 1 fixes are chosen by measured
  attribution, not by the candidate list.
- **2026-10-07 — Owner answers (plan approved).**
  - The point-light case is the steady cost of one point light, about +1.2 ms, in
    the two-car editor scene. It is independent of intensity, scales with range and
    barely depends on source radius; spot and directional lights cost less. PC3 is
    re-scoped and the multi-model harness moves to phase 1.
  - The perceptual Auto range is built only if measurement shows substantial cost
    for barely visible contribution.
  - The owner asked for testing that does not consume unnecessary disk space; the
    retention proposal is pending approval.

- **2026-10-07 — M7.10.0 code motion landed (refactor tier; timing pair pending).**
  - `VulkanVertexBackend.cpp` went from 2,496 to 1,906 lines. What moved:
    - runtime info, capabilities, telemetry and memory snapshot went to the new
      `VulkanRuntimeInfo.cpp` (344 lines);
    - TAA staging went to `VulkanTemporalAntiAliasingFeature::stageFrame`;
    - cluster setup went to `VulkanClusterLightingFeature::recordFrame`, with the grid
      computed once (a pure function of unchanged inputs);
    - caster-revision observer forwarding went to
      `VulkanExtensionHooks::observeCasterRevision`, still guarded by
      `kQualificationBuild`;
    - transparency topology change and preparation went to the layered owner, which
      reaches the pyramid and WeightedOIT residencies and the frame-target
      callbacks through plain function pointers.
  - Profiler scope names, counters and the failure-restore path are unchanged.
  - **Evidence:**
    - Debug and Release each pass 118/118 tests;
    - the shipping `iridium_vulkan` target compiles;
    - frozen set `m7c-1000` against `m9-g8` with `-SyncValidation`: 22 of 24
      byte-identical, F4-woit within its `woit-order` envelope, zero validation and
      synchronization messages.
  - **Still owed:** the matched native-4K timing pair, which needs the owner's
    machine-state approval.
  - The Release build was produced in `out/build/x64-release-m7c`, because the owner's
    running editor locked `out/build/x64-release`.

- **2026-10-07 — M7.P1 fixtures landed (qualification-only; no runtime change).**
  - **Multi-model mechanism:**
    - composition entities may name their own `source_asset`, and `node` is optional
      (whole model);
    - each extra model's artifact goes in a repeatable, qualification-only
      `--benchmark-model-artifact`;
    - the harness matches artifacts to sources by the asset GUID recorded in the
      artifact, never by argument order. It checks dependency files for staleness and
      fails clearly on any ambiguity;
    - multi-model fixtures get a startup-only topology prewarm.
  - **New models:**
    - `porsche911` (cook key `37049427…`);
    - `porsche930` is `porsche911930t/porsche911930t.gltf` (cook key `1f6d625d…`,
      245 MB). It carries the owner's material overrides; the `free_1975` copy has no
      sidecar and cannot be cooked.
  - **Fixtures:** 25 owner-case fixtures in `assets/m7c-owner-cases-manifest.v1.json`,
    regenerated by `tools/m7r/Generate-OwnerCaseManifest.py`. They run through
    `$M7COwnerCases` / `$M7CTimingRoutes`, `Run-OwnerCaseCaptures.ps1` captures them,
    and preview PNGs were inspected.
  - **Evidence:**
    - Debug and Release each pass 119/119 tests;
    - zero validation messages on PC1-n16 and PC3-r10;
    - the frozen set and the M9 composition set are unchanged.
  - **Note:** the all-off PC1 states are constant images, verified as uniform instead
    of passing `--require-capture-signal`.

- **2026-10-07 — M7.10.1 transparent frustum culling landed (refactor tier; timing
  pair and the both-route PC1 before/after pending).**
  - **Culling:** one unjittered frustum per `extract`, shared with main-view
    classification. Per-packet AABB rejection uses the new public helper
    `gpuSceneFrustumRejectsAabb`, plus the depth-interval cull, now applied in every
    execution mode. Invalid bounds fail visible. Whole-model rejection tests a
    cached local union in `TransparentSubmeshList` (instance batches use the union of
    their per-instance bounds), in `src/extraction/TransparentFrustumCulling.*`.
  - **Previous transforms:** `PreviousTransformCache::touch` keeps culled keys alive
    with their current transform, so re-entering glass keeps exact motion. Visible
    packets keep the original path byte for byte.
  - **Lead decision, residency:** the refraction-pyramid, layered-tier and
    WeightedOIT residency observe the demand of culled work through
    `RenderFrame::culledTransparentDemand`, so turning away from glass does not
    release and rebuild targets after 120 frames. The pyramid *build* still runs only
    for surviving compatibility work. As a consequence, Classified depth-culled work
    now also keeps residency and motion history; before, it dropped out.
  - **Counters:** `transparent.work.{requested,visible,frustum_rejected}` and
    `transparent.model.frustum_rejected`.
  - **Evidence:**
    - Debug and Release pass 120/120 tests;
    - frozen set `m7c-1010` with sync validation: 22 of 24 byte-identical, F4-woit
      within its envelope, zero messages;
    - owner cases 50/50 identical;
    - TAA-on composition set 88/88 identical;
    - a scratch TF-glass that leaves and re-enters the frustum: 30/30 frames
      identical. With touches disabled it diverges, which proves the check is
      sensitive.
  - **Diagnostic counters on PC1-911-n16-half:**
    - recorded transparent draws: 4,376 → 1,967;
    - ambiguous intervals: 146,536 → 34,429;
    - transparent sort: 0.241 → 0.129 ms;
    - intervals: 0.326 → 0.167 ms;
    - forward recording: 0.571 → 0.285 ms.

    These are single short runs, diagnostic only.

- **2026-10-07 — Evidence retention policy (owner-approved).**
  - Added `tools/Prune-Evidence.ps1` and the policy in PROJECT_CONTEXT "Evidence
    retention and disk use" and AGENTS.md.
  - The first prune removed 152.7 GB of raw pre-completion evidence (summaries kept)
    and the four `out/m7r/worktrees` baselines (11 GB). C: free space went from 153 to
    304 GB.
  - This milestone's `m7c-*` labels stay until their slices are accepted. Each later
    slice prunes its own evidence on acceptance.
- **2026-10-07 — PC3 diagnostic attribution (single process; machine not verified
  quiet).** One 10 m point light with the camera inside its sphere:
  - `gpu.lighting.cluster` rises from 0.020 to 4.160 ms, with 138,720 of 195,840
    clusters used;
  - `gpu.transparency.sorted.forward` rises from 1.314 to 3.657 ms;
  - deferred lighting rises from 0.200 to 0.398 ms.

  The point cube is a cache hit, so shadow raster is not the cost. Root cause of the
  cluster cost: `cluster_count`/`cluster_fill` run one 64-lane workgroup per light
  over the light's whole cluster AABB, which serializes large lights. That is fixed
  as M7.10.2 (parallel assignment, refactor tier). The sorted-forward increase is the
  next PC3 attribution item.

- **2026-10-07 — M7.10.2 parallel clustered-light assignment landed (refactor tier;
  timing pair pending).**
  - **New pass:** `cluster_light_bounds.comp` evaluates each active light once:
    directional list, local diagnostic, cluster AABB and reference reservation. It
    writes a 32-byte record to the new graph transient `lighting.cluster.light-bounds`
    (2 MiB per slot, sized to the 65,536-light bound).
  - **Count and fill:** they dispatch (light, chunk), with
    K = clamp(16384 / lights, 1, 64), and grid-stride the light's AABB. Their
    per-cluster atomics and enable conditions are unchanged; fill's overflow gate is
    equivalent because overflow is monotonic within a frame.
  - **Placement:** the bounds dispatch runs inside the existing
    `lighting.cluster.count` pass, so pass order is unchanged. The aliasing and
    executor goldens gain exactly one transient slot.
  - **Evidence:**
    - Debug and Release pass 120/120 tests, with new CPU-reference cases (a
      camera-enclosing light; 49 lights with order independence);
    - frozen set `m7c-1020` with sync validation: 22 of 24 byte-identical, F4-woit
      within its envelope;
    - PC2 and PC3 owner cases 28/28 identical;
    - the 512-light cluster-stress capture is identical, and every cluster counter
      is identical including the dense-sort path.
  - **Diagnostic single-process timings:**

    | Case | `gpu.lighting.cluster` (ms) | `gpu.frame` (ms) |
    |---|---|---|
    | PC3 point light, 10 m | 2.009 → 0.074 | 5.637 → 3.144 |
    | PC3 point light, 40 m | 2.792 → 0.083 | 6.716 → 3.152 |

    The no-light case is unchanged. The earlier 4.16 ms reading came from a busier
    machine.
  - **Overflow note:** under per-cluster overflow, the LOCAL and REQUESTED diagnostics
    may differ from before. They were already schedule-dependent there, and the image
    fallback is unchanged.

- **2026-10-07 — M7.10.1b: culled-glass bookkeeping made O(owners) (refactor tier).**
  - **Problem:** the owner-case timing found PC1-911-n16-off regressed from 0.692 to
    0.869 ms wall time (non-wait CPU 0.26 → 0.77 ms). The cause was the M7.10.1
    keep-alive: it touched all 4,320 culled keys, then sorted and merged them every
    frame, serially and unscoped. Culled work was therefore not free.
  - **Fix:**
    - whole-model rejection records one owner entry
      (`PreviousTransformCache::touchOwner`), and a key with no entry of its own
      falls back to its owner's entry. This is exact, because every transparent
      packet of an owner carries the owner's world transform
      (`RenderExtractor.cpp:1146`);
    - per-packet culls still touch per key, bounded by partially visible models;
    - the block now has the scope `cpu.render.previous_transforms`;
    - a never-seen key of an owner rejected last frame now reports the owner's
      last-frame transform instead of its current one. That is consistent with M9
      contract 3 for content swaps; no capture exercises it.
  - **Evidence:**
    - Debug and Release pass 120/120 tests, including the new owner-level tests
      against a never-culling reference cache;
    - frozen set `m7c-1011` with sync validation: 0 failures, zero messages;
    - owner cases 50/50 identical to `m7c-p1-fixtures`;
    - a scratch TF-glass re-entry (the panel keyframed off-screen and back; the whole
      model rejected for about 57 frames; TAA on) matches the no-culling baseline
      `1758e0d` on 16/16 `scene-resolved` frames.
  - **Timing:** native 4K, A,B,B,A, product route, `m7c-owner-product-pc1b`:

    | Route | Wall time | Non-wait CPU |
    |---|---|---|
    | n16-off | 0.692 → 0.699 ms (parity) | 0.261 → 0.235 ms |
    | n16-half | 2.568 → 1.749 ms | 2.45 → 1.35 ms |
    | n16-all | unchanged | unchanged |

- **2026-10-07 — M7.10.3: hashed previous-transform index (refactor tier).**
  - **Problem:** the new `cpu.render.previous_transforms` scope showed the M9 G4
    previous-transform cache was the largest main-thread cost with many objects:
    1.10 of 2.2 ms with 16 Porsches visible. It did a binary search per packet plus
    a full sort of 96-byte entries every frame.
  - **Fix:** `PreviousTransformCache` now keeps each frame's entries dense with an
    open-addressing index (linear probing; the capacity is kept and sized from last
    frame's population). That makes a frame O(packets), with no sort. All semantics
    are unchanged:
    - a duplicate resolve keeps the first entry;
    - a resolved entry beats a touch in either order;
    - one-frame aging;
    - owner fallback.
  - **Evidence:**
    - Debug and Release pass 120/120 tests, including a randomized 6,000-key test
      against an ordered-map reference across growth;
    - frozen set `m7c-1030` with sync validation: 0 failures, zero messages;
    - owner cases 50/50 identical;
    - TAA-on composition set 88/88 identical to `1758e0d`;
    - the re-entry scratch 16/16 identical.
  - **Timing:** native 4K, A,B,B,A, product route, A = `1758e0d`,
    `m7c-owner-product-pc1c`:

    | Route | Non-wait CPU | Wall time |
    |---|---|---|
    | PC1-911-n16-all | 2.19 → 1.18 ms | unchanged; now GPU-bound at 2.3 ms |
    | PC1-911-n16-half | 2.44 → 0.87 ms | 2.56 → 1.76 ms |
    | PC1-alfa-n16 | 0.85 → 0.64 ms | — |
    | PC1-stress256 | 7.94 → 4.21 ms | 8.26 → 7.50 ms; now GPU-bound |

- **2026-10-07 — Phase 1 complete; owner checkpoint.**
  - **Report:** `docs/performance/M7C-owner-cases-phase1-2026-10-07.md`.
  - **Fixes landed (all refactor tier, byte-identical):** M7.10.0 (backend headroom),
    M7.10.1 and M7.10.1b (transparent frustum culling and its O(owners) bookkeeping),
    M7.10.2 (parallel cluster assignment), M7.10.3 (hashed previous-transform index).
  - **Standard-route pairs** against `main`: pair 1 at `13e6675`, pair 2 at `5c87384`. No
    regression beyond noise: T-F1 GPU +0.9%, within spread. Gains:

    | Route | Change |
    |---|---|
    | T-F5 GPU | 2.96 → 0.72 ms |
    | T-F6 GPU | 3.59 → 1.41 ms |
    | T-F7 non-wait CPU | 2.22 → 1.45 ms |

  - **Close to glass:** attributed but not fixed. A single full-screen 240-triangle windshield
    draw costs about 2.4 ms in fixed-function work, independent of its fragment shader. Nsight
    GPU Trace (needs owner UAC) is the next step.
  - **Intermittent driver event 153** on the baseline binary is a watch item.
  - **Evidence:** the accepted slices' raw evidence was pruned to summaries (retention policy).
    The baseline worktrees `base-main` and `base-p1` were removed after their comparisons.

- **2026-10-07 — M7.10.4: complex-material lobe arrays stay in registers (refactor tier;
  close-to-glass).**
  - **Diagnosis:**
    - An Nsight GPU Trace of PC2-glass-fill (owner UAC; `out/ngfx/m7c-glass`) showed the
      sorted pass at 90% L2 throughput and 46% DRAM write throughput, against 39% and 4%
      for deferred.
    - The colour ROP was nearly idle (1.4%), so the writes are shader local memory.
    - The cause: `directLobeTypes`, `directLobeData` and `directLobeNormals`, up to 8 lobes
      each, are dynamically indexed in loops bounded by `material.complexLobeCount`. That is
      256 bytes of per-pixel local memory, re-read by the IBL and per-light lobe loops.
    - The earlier knockout experiments were invalid: SortedSurface glass draws with
      `complex_opaque_material_indexed.frag`, not `complex_material_indexed.frag`, so the
      variants never reached the windshield. A discard capture with an unchanged hash
      proved it.
  - **Fix:** the three lobe loops run to the constant capacity 8, with a `break` at the
    material's count and `[[unroll]]` (`GL_EXT_control_flow_attributes`), so indices are
    constants. Arithmetic is identical.
  - **Evidence:**
    - owner cases 50/50 byte-identical;
    - frozen set `m7c-1040` with sync validation: 0 failures, F4-woit within its envelope,
      zero messages.
  - **Diagnostic timing (single process):** PC2-glass-fill sorted pass 2.48 → 1.77 ms; GPU
    frame 4.28 → 3.56 ms. The matched pair is pending.
  - **Remaining:** 1.77 ms for one full-screen glass layer is still above the transparency
    row. A second trace will check for remaining spills.
- **2026-10-07 — Watch item escalated: device loss on PC2-glass-fill with profiling.**
  - **Reproduced on HEAD:** 2/2 profiled runs of the unmodified shader, at 16:07:53 and
    16:09:38, each with nvlddmkm event 153. Ten un-profiled runs were clean, and so were the
    reduced shader variants.
  - **Ruled out:** GPU-assisted validation (descriptor and buffer bounds) reports nothing.
    Memory clock and power limit are stock; Alienware Command Center is present.
  - **Hypothesis:** the heavy local-memory traffic of the old shader is implicated. To be
    re-tested with M7.10.4 in place. Owner informed.

- **2026-10-07 — M7.10.5: light edits invalidate only what they can change (refactor tier;
  owner-requested).**
  - **Shadow-geometry revision:** `LightingFramePacket::shadowRevisions` advances only when
    position and range, emission direction and outer cone, type, shadow enable or quality,
    or the shadow-data slot change. It is checked by `sameLightShadowGeometry`.
    - Directional, spot and point shadow caches key on it, so intensity, colour,
      source-radius and inner-cone edits keep cached maps.
    - Source radius only feeds PCSS sampling, rebuilt each frame.
    - Candela-driven ranking still dirties through AllocationChanged.
    - `recordRevisions` and record uploads are unchanged.
  - **Probe captures:** each capture's lighting revision hashes only directional lights and
    local lights whose range sphere reaches the capture cube (half-extent captureFar,
    small margin), plus membership. Out-of-reach edits no longer recapture every probe.
  - **Evidence:**
    - Debug and Release pass 120/120 tests (new extractor, scheduler and probe tests; the
      replay reference checks `shadowRevisions`; zero steady allocations);
    - frozen set `m7c-1050` with sync validation: 0 failures;
    - owner cases 50/50 identical.
    - There was no live drag measurement: the harness has no light-parameter animation.
  - **Follow-up fixed (M7.10.5b, pre-existing, behaviour fix):**
    `reflection_probe_capture.frag` looped raw slots `0..activeLightCount-1`, so after a
    light was removed, active lights in higher slots were never lit in captures. The capture
    now receives `reflectionProbeCaptureLightSlotBound` (highest active slot + 1) and clamps
    to the record table length; cleared slots carry no radiance and fail the `noL` test.
    - It changes images only when the slot table has holes, so the frozen set `m7c-1051`
      (sync validation) is byte-identical.
    - The per-probe revision models the new bound, and the test was updated.
    - Debug and Release pass 120/120 tests.

- **2026-10-07 — M7.10.6: local-shadow receiver bias (feature tier; owner-reported
  banding).**
  - **Problem:** at the checkpoint the owner saw stripes on car panels under a bright point
    light at grazing angles, finer at Ultra. The cause was point-shadow acne: every filter
    tap was compared against one receiver depth with a fixed bias of at most 2 texels, so
    on sloped receivers the disk sampled the surface's own farther depth. Spot shadows had a
    fainter version.
  - **Fix:** a worktree lane, integrated as `3768f52`, `acb180a` and `b047bbd` (cherry-picked):
    - shared helpers in `shadow_filter.glsl`: an `IridiumShadowReceiver` struct, a normal
      offset that is front-facing only and fades with geometric N·L, and the receiver-plane
      gradient and reference moved from directional;
    - point shadows offset the receiver 0.5 cube texels along the geometric normal and apply
      a tangent-space receiver-plane depth gradient, clamped to ±2 world texels, on every
      hard, blocker-search and PCSS tap;
    - spot shadows step the plane per bilinear texel and per PCSS tap;
    - directional images are byte-identical, and ADR-0010 decision 4 is now applied to every
      local light.
  - **Fixtures:** `PC4-graze-{high,ultra,spot-high,spot-ultra}` and `PC4-contact-{high,ultra}`.
    The bands are removed and there is no contact leak (crops in the lane's
    `out/m7r/evidence/m7c-1060`).
  - **Frozen set `m7c-1060`** with sync validation: only F5-point (12.05% of pixels, max 5/255)
    and F5-hetero (1.97%, max 8/255) change, both acne removal. Everything else is
    byte-identical, with zero messages.
  - **Owner cases:** only the shadowed point/spot cases change. PC3-point-r10-1e6cd changes
    7.7% (the 930 fender acne).
  - **Diagnostic timing:** point shadows got cheaper (PC4-graze-ultra frame 7.98 → 7.62 ms;
    PC3-point-r10 3.77 → 3.61 ms). Spot shadows cost slightly more (PC3-spot-r10 frame
    +0.08 ms; graze-spot-ultra +0.23 ms).
  - **Pending:** owner eye check (done 2026-12-02, see M7.10.6b); five-process admission
    (PC3-point-r10, PC3-spot-r10, PC4-graze-ultra, T-F5-hetero; done 2026-12-01); a new
    frozen baseline for F5 after admission. The new
    point/spot bias constants are not yet Project Settings, unlike the directional ones.

- **2026-10-13 — M7.10.4b: named per-type lobe state replaces the unrolled arrays
  (refactor tier; fixes an owner-reported regression).**
  - **Report:** the owner saw about 200 FPS in the two-car scene with a point light. A
    bisect across this phase's commits (`out/m7r/timing/m7c-regress`, two single processes
    per point, product route) blamed M7.10.4. Unrolling kept 8×(type, vec4, vec3) lobe slots
    live across the whole light loop, which spilled inside the point-shadow filter: PC3
    point light 4.10 → 5.06 ms GPU, though PC3 without a local light improved
    3.55 → 1.92 ms.
  - **Fix:** the material compiler emits at most one lobe per type in increasing type order
    (`MaterialCompiler.cpp` ~600–750), so lobe state is held in named per-type variables
    (`hasCoatLobe`, `sheenLobe`, …). It is evaluated in type order, which is the lobe order,
    so summation order is unchanged. There are no per-pixel arrays and no unrolling.
  - **Evidence:**
    - owner cases 62/62 byte-identical against a capture of HEAD `56677ab`;
    - frozen set `m7c-1070` with sync validation against `m7c-1060`: 0 failures, zero
      messages.
  - **Diagnostic GPU frame (ms):**

    | Fixture | `9e55059` | `56677ab` | M7.10.4b | Sorted pass |
    |---|---|---|---|---|
    | PC3-point-r10 | 4.10 | 4.86 | **3.24** | 2.20 → 1.06 |
    | PC2-glass-fill | 5.16 | 4.35 | **3.34** | 2.01 → 1.01 |
    | PC3-nolight | 3.55 | 1.92 | **1.92** | — |

  - **Timing pair (2026-12-02 quiet window; M7.10.4 + 4b accepted):**
    - A is HEAD `80182ee` with the two lobe diffs (`b89a087`, `2a10881`) reverse-applied to
      `complex_material_body.glsl`. M7.10.6 changed that file in between, so restoring the
      old file does not compile. A's PC2-glass-fill and PC3-point-r10 captures are
      byte-identical to B's.
    - B is `80182ee`. Five-process `Run-FeatureAdmission -RequireQuiet`.
    - Results are in `out/m9/timing/m7c-104-pair-{product,standard}`.

    | Route | GPU A → B (ms) | Pairs |
    |---|---|---:|
    | T-PC2-glass-fill (product, 500 + 4,000) | 4.561 → **2.978** (−1.58, −34.7%) | 5/5 |
    | T-PC3-point-r10 (product, 500 + 4,000) | 3.547 → **2.745** (−0.80, −22.6%) | 5/5 |
    | T-F1-all (500 + 10,000) | 1.195 → **0.858** (−0.34, −28.2%) | 5/5 |

    Non-wait CPU is unchanged or lower, with zero steady allocations.

- **2026-11-17 — M7.10.D: GPU device-loss diagnostics (refactor tier for images; overhead
  pending).**
  - **Why:** the device-loss watch item. It was seen on PC2-glass-fill with profiling, and
    in the owner's editor on 2026-10-13 while dragging a point light far from the origin
    (`vkWaitSemaphores(all frames)` returned -4, with nvlddmkm event 153). Neither left
    anything to attribute the loss to.
  - **What:** a worktree lane (`m7c-diag`, `1149cc6`), reviewed and cherry-picked as `676e7fc`.
    - A device loss in the frame path is reported once, before the throw: a
      `IRIDIUM_DEVICE_LOST {json}` line on stderr, and the same JSON under
      `%LOCALAPPDATA%/Iridium/DeviceLost/`.
    - The report covers VK_EXT_device_fault (description, addresses, vendor records and the
      vendor binary) and VK_NV_device_diagnostic_checkpoints (per-pass breadcrumbs, plus
      frame begin and submit and upload batches).
    - It also includes a CPU trail of the last four frames.
    - `--gpu-crash-checkpoints on|off` controls the breadcrumbs (default on).
    - `--qualification-simulate-device-lost-report N` exercises the report path on a healthy
      device.
  - **Simulated report on the RTX 4090:** deviceFault, the vendor binary and checkpoints are
    all supported. The fault-count query returns -13 on a healthy device, which is expected:
    the query is only defined after a loss.
  - **Review notes:**
    - The breadcrumbs and the CPU trail assume single-threaded command recording. M7.10.8
      (parallel recording) must give each recording thread its own trail.
    - Imperative passes mark only their start.
  - **Evidence:**
    - Release passes 120/120 tests;
    - frozen set `m7c-10D` with sync validation against `m7c-1070`: 0 failures (F4-woit
      within its envelope), zero messages;
    - owner cases 62/62 byte-identical against `m7c-1070-owner`.
  - **Pending:**
    - the checkpoint overhead, measured as a timing pair of the same build with
      `--gpu-crash-checkpoints on` versus `off` (quiet window). If it is measurable,
      measurement routes pin `off` and the editor keeps `on`;
    - re-testing the device loss with diagnostics in place.

- **2026-11-17 — M7.10.6b: bilinear point-shadow comparisons (feature tier;
  owner-reported).**
  - **Report (2026-10-13):** under a point light at High, shadows on small parts far from the
    light (spoke shadows on a brake caliper) looked like large overlapping transparent
    squares, finer at Ultra.
  - **Cause:** point shadows compared each tap against one nearest cube texel. Directional
    and spot shadows already reconstruct bilinearly. Far from the light a 512 cube texel
    spans about 1.6 cm, so every tap of the 1.5-texel disk quantised to whole texels.
  - **Fix:** a worktree lane (`m7c-pcf`), applied as a patch.
    - `iridiumPointShadowBilinearCompare` gathers the 2×2 texels on the face the tap direction
      selects, with seamless edges and corners, and compares each texel against the receiver
      plane at that texel's centre. The plane is evaluated exactly per face as
      `dot(depthPerUnitMajor, unitMajor(c))`, stepped by the face's per-texel gradient, and
      bounded as in M7.10.6. The comparisons are blended bilinearly.
    - The hard filter becomes a fixed 3×3 tent of bilinear comparisons, one texel apart, in
      the receiver's tangent frame. This matches the directional and spot hard filters.
    - PCSS taps also use the bilinear comparison.
    - New fixtures: `PC4-caliper-{high,ultra}`.
  - **Evidence:**
    - Release passes 120/120 tests (shader ownership checks the new function);
    - frozen set `m7c-1061b` with sync validation against `m7c-10D`: only F5-point and
      F5-hetero change, with zero messages;
    - owner cases: only the shadowed point-light cases change. PC4-contact-high changes 0.54%
      of pixels, mostly darker (no leak). PC3-point-r10 changes 0.05% (max 9/255),
      PC2-glass-fill 0.02%;
    - PC4-graze-high changes 4.23% of pixels. The strongest changes are lit patches through
      the spoke gaps on the caliper, which now match their Ultra rendering instead of
      High's larger quantised patches.
    - Crops are in `out/m7r/evidence/m7c-1061b`. The caliper crops show the squares removed at
      High and Ultra.
  - **Pending:** owner eye check; timing (folded into the M7.10.6 five-process admission,
    adding PC4-caliper-high).
  - **Owner eye check (2026-12-02):** the two-car scene at High "looks good". With the
    2026-12-01 admission below, M7.10.6 and 6b are **accepted**.

- **2026-12-01 — Quiet-window timing: M7.10.D checkpoint cost and M7.10.6 + 6b admission.**
  - **Setup:** the owner kept the machine idle for an hour. Five-process
    `Run-FeatureAdmission -RequireQuiet` at native 4K, Release.
    - Product route (TAA, auto exposure, bloom): 500 warm-up and 4,000 measured frames.
    - Standard routes: 500 + 10,000.
  - **Measurement watch item: present-bound mode.** Some processes spend about 2 ms per
    frame in `cpu.renderer.present` (mailbox, hidden borderless window), and others do not.
    - The mode comes in time clusters lasting minutes, not per process. It did not
      reproduce in nine follow-up runs.
    - GPU medians run about 0.03–0.15 ms higher in the present-bound mode, so the
      comparisons below use only same-mode processes.
    - The suspected cause is a system-wide display or composition state (for example display
      sleep during the idle window), not the engine.
    - Several implicit Vulkan layers load into the engine: OBS hook, Overwolf overlay and
      capture, plus NVIDIA's present and optimus layers. Disabling implicit layers
      (`VK_LOADER_LAYERS_DISABLE=~implicit~`) changed nothing in the fast mode.
    - Owner action for future quiet windows: keep the display awake.
  - **Harness fix:** `tools/m9/Run-FeatureAdmission.ps1` now reads each side's manifest from
    its own checkout, as `Run-TimingPair.ps1` does. Before, a worktree baseline could not
    resolve owner-case third-party content: the engine maps only paths under its own
    `assets/` to the local library.
  - **M7.10.D checkpoint overhead:** same build, `--gpu-crash-checkpoints off` versus `on`
    (`out/m9/timing/m7c-10D-ckpt-*`). GPU medians, same mode:

    | Route | Off → on (ms) |
    |---|---|
    | T-PC3-point-r10 | 2.786 → 2.805 (+0.019, +0.7%) |
    | T-PC2-glass-fill | 3.023 → 3.037 (+0.014, +0.5%) |
    | T-F1-all | +0.011 (+1.3%) in both modes |

    - Non-wait CPU is unchanged and steady allocations are 0.
    - **Owner decision (2026-12-01):** checkpoints stay on by default, in the editor and the
      measurement routes, while the device loss is unexplained. Revisit before release.
      The shadow-admission baseline worktree was removed (owner-approved).
    - Device-loss re-test: 10 profiled PC2-glass-fill processes and every other process ran
      clean, with no `IRIDIUM_DEVICE_LOST` report. The October losses were with the
      pre-M7.10.4b spilling glass shader.
  - **M7.10.6 + 6b admission:**
    - A is HEAD with `11121fe`, `59b4612`, `ef50aea` and `97a4d34` reverted (worktree
      `out/m7r/worktrees/m7c-shadow-base`); B is `97a4d34`.
    - Results are in `out/m9/timing/m7c-1061b-adm-product2` and `m7c-1061b-adm-standard`.
    - GPU medians, same mode:

    | Route | A → B (ms) |
    |---|---|
    | T-PC3-point-r10 (High) | 2.857 → **2.735** (−0.122, −4.3%) |
    | T-PC4-caliper-high | 3.038 → **2.865** (−0.173, −5.7%; present-bound pair −0.19) |
    | T-PC4-graze-ultra (PCSS) | 5.330 → 5.374 (+0.044, +0.8%) |
    | T-PC3-spot-r10 (High) | 2.437 → 2.502 (+0.065, +2.7%) |
    | T-F5-hetero | 0.790 → 0.778 (−0.012; present-bound pair −0.03) |

    - Non-wait CPU is unchanged or lower, and steady allocations are 0 on every run.
    - Verdict: **admitted.**
      - High point shadows got cheaper: the 3×3 bilinear tent replaces the 16-tap
        nearest disk.
      - Ultra PCSS costs +0.04 ms for the gathered taps.
      - Spot shadows cost +0.065 ms for the M7.10.6 per-texel receiver plane, the price of
        the acne fix.
    - The frozen-set baseline advances to `m7c-1061b`, and the owner-case baseline to
      `m7c-1061b-owner`.

- **2026-12-01 — M7.10.7: per-view derived math (refactor tier).**
  - **What:** `RenderFrame::viewDerived` (`ViewDerived`: the unjittered `viewProjection`
    and its `GpuSceneFrustum`) is computed once per view in `RenderExtractor::finalizeView`
    (`makeViewDerived`). Consumers read it, or the view record's existing inverses, instead
    of recomputing:
    - extraction: the transparent-culling frustum and the main-view CPU classification
      (`classifyMainView` now takes the frustum; this was computed twice), and the
      directional shadow camera (`view.inverseView`);
    - backend: `submitLightingPass` takes the view record and `ViewDerived`. The layered
      view-projection uses `viewDerived`. Deferred lighting pushes `view.inverseView` and
      `view.jitteredInverseProjection`, so it no longer inverts per frame. Probe parameters
      take `view.inverseView`.
    - the cluster feature evaluates its grid once per frame (`updateParameters`);
      `recordFrame` reuses it.
  - **Deliberately unchanged:** two remaining recomputations stay, because neither is a
    production path:
    - the occlusion oracle's clip-from-world in `VulkanOpaqueIndirectCuller` (qualification
      only);
    - the CPU reference `ClusteredReflectionProbeAssigner` (tests).
  - **Not added:** cluster-grid dimensions are not part of `ViewDerived`. They depend on
    each feature's own grid config (lighting and probes differ) and on the extent, not on
    view math.
  - **Performance:** the CPU saving is a few microseconds; the value is a single source.
    The refactor-tier matched timing pair is deferred to the next quiet window.
  - **Evidence:**
    - Release passes 120/120 tests;
    - frozen set `m7c-1070v` (sync validation) against `m7c-1061b`: 0 failures, F4-woit
      within its envelope;
    - owner cases against `m7c-1061b-owner`: 0 failures;
    - TAA-on M9 composition set (11 fixtures × 8 frames, `scene-resolved`, jitter active):
      88/88 byte-identical against `m7c-1070v-taa-base`, a capture of the same commit
      without the change.
  - **Evidence retention:** superseded and identical capture sets and accepted timing runs
    were pruned to summaries (23.5 GB). Baselines kept: `m7c-1061b`, `m7c-1061b-owner`
    and `m7c-1070v-taa-base`.

- **2026-12-02 — M7.10.8 rescoped: G-buffer telemetry pass removed; parallel recording
  deferred (refactor tier; owner-approved rescope).**
  - **Finding:** G-buffer recording is not dominated by command recording.
    - On owner scenes `cpu.render.record.gbuffer` is 0.014–0.044 ms.
    - The indirect path records one `vkCmdDrawIndexedIndirectCount` per bin (80 bins on
      F3-stress). After the draws, a telemetry loop visited every GPU-scene command
      (CPU-visibility check, two scattered record reads, an out-of-line call), even in
      the editor with no profiler frame open.
    - A new nested scope, `cpu.render.record.gbuffer.plan`, splits out the culler's CPU
      plan. In single 120-frame profiled runs it is **1.29 of 1.37 ms** on F3-stress,
      2.74 of 2.84 ms on F7-lod (GPU LOD) and 0.19 of 0.25 ms on F7-hiz. Command
      recording itself is about 0.1 ms.
    - Secondary-command-buffer recording therefore has almost nothing to parallelise.
      It is deferred until a workload shows recording, not planning, as the cost (for
      example M7.11 resolve passes or many views). The device-loss CPU trail stays
      single-threaded until then.
  - **What changed:**
    - `VulkanOpaqueIndirectCuller::plan` already walks every bin command for the CPU
      visibility expectations. It now also totals them, plus their base-geometry
      triangles when `OpaqueIndirectInputs::collectCounters` is set
      (`visibleTotals()`).
    - `recordGBuffer` adds the totals once (`VulkanFrameTelemetry::recordDraws`) instead
      of a per-command pass. The wireframe-indirect per-command loop runs only while
      telemetry collects.
    - New scope `cpu.render.record.gbuffer.plan` (nested; parent unchanged).
  - **Evidence:**
    - Release passes 120/120 tests;
    - frozen set `m7c-1080` (sync validation) against `m7c-1061b`: 0 failures, zero
      messages; owner cases `m7c-1080-owner` against `m7c-1061b-owner`: 0 failures;
      TAA composition set 88/88 byte-identical against `m7c-1070v-taa-base`;
    - counter identity: profiled 120-frame runs of the M7.10.7 build and this build on
      F1-all, F3-stress, F5-hetero, F7-hiz and F7-lod. Every counter is identical on
      every frame (only `task.frame.start_latency_us` differs). This includes
      `draw.recorded.opaque`, `triangle.submitted` and `opaque.indirect.command_count`.
  - **Timing:** the first quiet check on 2026-12-02 refused, because Chrome was using about
    20% of the GPU. Measured later with M7.10.8b (see below).
  - **Next:** the plan itself is the G-buffer CPU cost. See M7.10.8b.

- **2026-12-02 — M7.10.8b: opaque plan cost halved (refactor tier).**
  - **Attribution:** diagnostic-only scopes inside `plan`/`buildBins` (not committed),
    F3-stress at about 29k primitives: indirect record plan 0.39 ms, bins 0.42, candidates
    0.07 (1.49 with GPU LOD on F7-lod), CPU-visible expectations 0.19, order 0.05, upload
    0.02. Each pass is a latency-bound gather over scattered primitive records.
  - **Changes:**
    - `plan` no longer materializes the record plan's commands. The main view's commands
      are compacted on the GPU from the candidates, and only the wireframe uploads plan
      commands. The plan's checks are now two shared functions,
      `gpuSceneIndirectQueueFallback` and `gpuSceneIndirectEntryValid`;
      `buildGpuSceneIndirectPlan` uses them, and the opaque culler runs them as a
      validation pre-pass with the same verdict.
    - `buildBins` reuses each asset-resolver result until the handle changes, and
      compares a new primitive with the payload its bin started with instead of
      re-resolving the bin's geometry for every primitive. The resolvers are pure within
      a plan.
    - With GPU LOD, the resident LOD chain is walked once per geometry record and plan
      (`residentLodChainPrefix`), then capped per instance. `residentLodPrefix` is that
      prefix with the cap lowered to the instance's content maximum, so
      `min(chain prefix, cap)` is exact.
    - Rejected: folding the entry checks into the bin loop. Its exact fallback ordering
      needs a tail scan, and the merged loop measured 1.04 ms against 0.18 + 0.21 for
      the two passes.
  - **Diagnostic CPU (single 300-frame profiled runs, M7.10.7 build → this; not a
    timing claim):** `cpu.render.record.gbuffer` F3-stress 1.66 → 0.85 ms (plan 0.77),
    F7-hiz 0.43 → 0.24, F7-lod 3.45 → 1.68, owner-scale fixtures unchanged
    (0.02–0.06).
  - **Evidence:**
    - Release passes 120/120 tests. `GpuSceneIndirectTests` checks that the split checks
      reproduce every plan verdict, including an invalid record.
      `VulkanIndirectCullerTests` gains an opaque LOD-prefix case with lowered instance
      caps, and resolver-failure / invalid-entry ordering cases that encode the previous
      outcome;
    - indirect stream digest (`m7c-1080d`, extended routes) identical to
      `m7c-1080b-base` (the M7.10.7 build) on all nine fixtures;
    - frozen set `m7c-1080d` (sync validation) against `m7c-1061b`: 0 failures; owner
      cases 0 failures; TAA composition set 88/88 identical;
    - every profiler counter identical on every frame (F1, F3, F5, F7-hiz, F7-lod).
  - **Timing (M7.10.7 + 8 + 8b, refactor tier; quiet window 2026-12-02):** five-process
    `Run-FeatureAdmission -RequireQuiet` (GPU idle, 0 busy processes), native 4K, 500 + 10,000
    frames. A is `0dfcd52` (before M7.10.7, worktree `out/m7r/worktrees/m7c-1070-base`); B
    is this build (`out/m9/timing/m7c-1080-pair`). Medians of run medians:

    | Route | Non-wait CPU A → B (ms) | GPU A → B (ms) | Pairs favouring B (CPU) |
    |---|---|---|---:|
    | T-F7-stack | 2.224 → **1.832** (−0.392, −17.6%) | 1.797 → 1.795 | 5/5 |
    | T-F5-hetero | 0.681 → 0.660 (−3.2%) | 0.795 → 0.798 | 5/5 |
    | T-F1-all | 0.448 → 0.440 (−1.8%) | 0.858 → 0.859 | 4/5 |
    | T-F6-probecap | 0.468 → 0.464 (−0.9%) | 1.162 → 1.163 | 5/5 |

    - On T-F7-stack, `cpu.render.record.gbuffer` drops from 0.406 to 0.179 ms (−56%).
    - GPU is unchanged (within ±0.33%). Steady allocations are 0 and committed memory is
      identical. No present-bound mode was seen.
    - Verdict: **M7.10.7, M7.10.8 and M7.10.8b accepted.**
  - Remaining plan cost: GPU-LOD history lookups (about 0.8 ms on F7-lod, an
    experimental route), and the gathers themselves. Reusing bins and candidates across
    frames by membership revision is the next step if a workload needs it.
- **2026-12-02 — M7.10.9: cluster assignment reprofiled; contended reservation removed
  (refactor tier).**
  - **Reprofile:** profiled 240-frame runs at native 4K; per-stage timestamps from
    diagnostic-only ranges on each cluster pass (not committed).
    - The cluster build on owner-scale scenes costs about 0.1 ms in total, spread evenly
      across count, fill and finalize:
      - PC3-point-r10: 0.093 ms;
      - PC3-r40: 0.098 ms;
      - T-F5-hetero (4 local lights): 0.104 ms;
      - PC3-nolight: 0.029 ms (clear and scan only).
    - With many lights, the count stage dominates:
      - 512 lights (`--cluster-stress-lights`): 0.136 ms, count 0.089 ms.
      - 2048 lights: 0.67 ms median and up to 2.9 ms on some frames; count 0.56 ms.
        Fill visits the same clusters in 0.046 ms.
    - The count range also holds the per-light bounds dispatch. There, every light
      reserved its references with a compare-and-swap loop on one global counter. A
      compare-and-swap cannot be aggregated across a warp the way `atomicAdd` is, so the
      retries serialized with light count.
    - Frame-level GPU spikes on these short routes (2–7 ms) inflate every pass in
      proportion. That pattern is clock and power behaviour at low load, not a cluster
      cost.
  - **Changes (shaders only):**
    - `cluster_light_bounds.comp` reserves once per subgroup:
      - one compare-and-swap reserves the subgroup's total (`subgroupAdd`);
      - each lane takes its exclusive prefix of that block;
      - the counter still saturates at capacity + 1, and the crossing reservation still
        raises the overflow.
      - While the total fits, every reservation succeeds, as before. On overflow, count
        and fill see the flag before they run, so which lanes succeeded then cannot
        matter.
      - It needs SPIR-V 1.3, like the cluster sort shaders (`--target-env=vulkan1.1` in
        `cmake/IridiumShaders.cmake`).
    - The count stage increments with one `atomicAdd` (`iridiumIncrementCount`). It was a
      saturating compare-and-swap loop. `cluster_scan` already reads `min(count, limit)`,
      and the per-cluster overflow is raised on the same condition.
    - The reservation helper left the shared include. Every consumer shader that
      includes it compiles to identical SPIR-V.
  - **Diagnostic GPU (same executable, only the two SPIR-V modules swapped; profiled
    240-frame runs):**

    | Route | `gpu.lighting.cluster` before → after (ms) | Count stage before → after (ms) |
    |---|---|---|
    | 2048 lights | 0.666 → **0.142** (−79%) | 0.557 → 0.033 |
    | 512 lights | 0.136 → **0.063** (−54%) | 0.090 → 0.016 |
    | T-F5-hetero | 0.104 → 0.097 | 0.028 → 0.021 |
    | PC3-point-r10 | 0.093 → 0.087 | 0.021 → 0.015 |

    - After the change, 2048 lights cost count 0.033 + fill 0.046 + finalize 0.043 +
      scan 0.009 ms.
    - The 512-light product is now about a quarter of the M5 final measurement
      (0.241 ms).
  - **Evidence:**
    - **Frozen set** `m7c-1090` (sync validation): 0 failures, all fixtures identical
      to `m7c-1080d` except F4-woit. Its hash varies run to run on the baseline too; its
      baseline images were pruned, so it was compared with a fresh `80182ee` capture
      within the frozen `woit-order` envelope. Scene: max abs 0.031, rmse 0.00036.
      Final: max abs 1, 0.046% of pixels changed. Pass.
    - Owner cases 66/66 and the TAA composition set 88/88 identical.
    - Sweeps V12-light-table (4096 lights, overflow) and V13-cluster-stress (512 lights)
      pass with validation. Their captures and every cluster and light counter are
      identical on every frame against `80182ee`.
    - `ShaderAbiContractTests` (bounds-record and light-record ABI on the SPIR-V 1.3
      module), `ClusteredLightingTests`, `VulkanPipelineContractTests` and
      `ProductionGraphContractTests` pass.
  - **Timing (refactor tier; quiet window 2026-12-02):** five-process
    `Run-FeatureAdmission -RequireQuiet` (`out/m9/timing/m7c-1090-pair`), native 4K, 500 +
    10,000 frames. A is `80182ee` (worktree `out/m7r/worktrees/m7c-1070-base`, restored to
    its commit), and its SPIR-V differs from B only in the two cluster modules. Medians of
    run medians:

    | Route | `gpu.lighting.cluster` A → B (ms) | GPU frame A → B (ms) |
    |---|---|---|
    | T-F5-hetero | 0.1045 → **0.0969** (−7.2%) | mixed mode (see below) |
    | T-F6-probecap | 0.0899 → **0.0843** (−6.3%) | mixed mode |
    | T-PC3-point-r10 | 0.0829 → **0.0782** (−5.6%) | 2.3494 → 2.3446 (−0.20%, 4/5) |
    | T-F1-all | 0.0236 → 0.0236 | 0.9307 → 0.9304 (2/5, neutral) |

    - The cluster ranges do not overlap between A and B on any lit route.
    - PC3 runs in a single mode, and its frame delta (−0.0048 ms) equals its cluster
      delta.
    - T-F5 and T-F6 mixed two time-clustered modes on both sides: a present-bound mode
      (CPU frame about 2.7 ms) and a GPU-clock state worth about 0.08 ms on T-F5. Their
      whole-frame deltas (−6.3% and −4.8% GPU) are mode imbalance and are not claimed.
    - Non-wait CPU is neutral (within ±1.5%), steady allocations are 0, and every
      retained counter is identical.
    - Verdict: **M7.10.9 accepted.**
  - **Not changed:**
    - CPU light extraction and the fallback-candidate build scale with the light count
      every frame, even with no light changes: 0.20 + 0.09 ms at 2048 lights, 0.04 +
      0.04 ms at 512, about 0.003 ms on owner scenes. Revisit if a shipped scene carries
      hundreds of lights.
    - Finalize (per-cluster sort) is 0.024–0.043 ms and stays as is.
- **2026-12-02 — M7.10.10: R5c.4e re-recorded with current numbers (decision; no code).**
  - **Cost now:** `cpu.render.classify` (parallel instance ranges) costs 0.13–0.16 ms
    on the dense fixtures of about 29k primitives: F3-stress 0.164, F7-hiz 0.131,
    F7-lod 0.162. Owner-scale scenes cost 0.004–0.005 ms (PC3, T-F5). The R5c.4e
    estimate was about 0.23 ms on T-F7.
  - **What still consumes the CPU visibility bytes:**
    - forward-opaque packet emission, which is production: forward-opaque primitives
      have no GPU culling, and the extractor emits only CPU-visible ones;
    - the selection highlight queue (production);
    - the probe direct-reference route (qualification);
    - the opaque culler's expected bin counts. Those feed
      `gpu_scene.visibility.oracle_commands` and `device_mismatched_bins`, the
      always-on GPU/CPU self-check, plus `draw.recorded.opaque`,
      `trianglesSubmitted` and `opaque.indirect.command_count` (M7.10.8).
  - **GPU counter coverage:** `gpu_scene.visibility.device_commands` (read back at
    slot retirement and attached to its profile frame) now gives the visible command
    count from the device. Nothing on the device gives visible triangles, instance
    statistics or forward-opaque visibility.
  - **Decision (lead):** keep the classification whole.
    - Restricting it to forward-opaque and selected primitives would save at most about
      0.13 ms, only on the synthetic dense fixtures.
    - It would remove the mismatch self-check and the CPU triangle counters from every
      non-oracle run.
    - Revisit when either the visibility-buffer path (M7.11) or GPU culling of
      forward-opaque makes the CPU bytes a pure oracle input.
  - **Cheaper-classification candidate (for M7.10.11 kernels):** skip the
    per-primitive transform of an instance whose world bounds lie wholly inside the
    frustum. This is exact only if every primitive's transformed bounds lie within the
    instance's bounds, and if the fail-visible accounting still runs. It needs the
    contract test before any timing.
- **2026-12-02 — M7.10.11: DirectXMath and LTCG/PGO classified (decision; no code).**
  - **Owner direction:** adopt DirectXMath only if the gain justifies a tedious
    migration; adopt LTCG/PGO only if they improve compile times without affecting
    runtime performance.
  - **Where the CPU time is** (5-process medians from `m7c-1090-pair` and
    `m7c-1080-pair`, Release, native 4K):
    - Owner car scene (T-PC3-point-r10): non-wait CPU 0.59 ms; the CPU then waits
      1.67 ms on the frame fence. The frame is GPU-bound. Math-heavy scopes are small:
      `cpu.render.classify` about 0.005 ms, and `cpu.render.extract` 0.105 ms in all.
    - Dense stress (T-F7-stack, about 29k primitives): non-wait CPU 1.83 ms. The largest
      scopes are command recording (forward 0.475, G-buffer 0.179), the transparent
      sort (0.293) and intervals (0.214), and extraction (0.198). Sorting, recording and
      memory traffic are not 4-wide vector math. The scopes that are mostly vector math
      (classify 0.107, previous transforms 0.116) total about 0.22 ms.
  - **DirectXMath: rejected.**
    - What it is: Microsoft's header-only SIMD math library (MIT; SSE/AVX/NEON).
      Its `XMVECTOR`/`XMMATRIX` registers are opaque, so storage types
      (`XMFLOAT3`, `XMFLOAT4X4`) must be loaded and stored at every boundary. GLM is used
      across editor, extraction, renderer and tests. Adopting it means either
      conversions at each boundary (which eat much of the gain) or a rewrite of the
      math layer.
    - Ceiling: a 4-wide array-of-structures kernel typically gives 1.3–2× over
      compiler-scalarised GLM on box transforms and plane tests. That is about
      0.05–0.11 ms on the synthetic stress fixtures and under 0.01 ms on owner
      scenes, which are GPU-bound anyway.
    - The larger win, if a real scene ever needs it, is a structure-of-arrays batch
      kernel (8 boxes per AVX2 instruction). DirectXMath does not provide one, and it
      is a single internal function either way.
  - **GLM SIMD (`GLM_FORCE_INTRINSICS`): not pursued.** It makes `vec4`/`mat4` aligned
    types. That risks the packed GPU-visible layouts the ABI contract tests guard, and
    the 4-wide ceiling above does not justify it.
  - **LTCG/PGO: not adopted (owner condition not met).** Both make Release builds
    slower, not faster: whole-program code generation moves to link time, and PGO adds
    an instrumented build plus training runs. Their benefit is runtime CPU speed,
    typically 5–15% of non-wait CPU. That is about 0.03–0.09 ms on owner scenes, where
    the CPU already waits on the GPU. Revisit if a shipped scene becomes CPU-bound, as a
    separate shipping preset that leaves the development presets alone.
  - **Still open in M7.10.11:** the AVX2 tier (`/arch:AVX2`; CPU math may change
    rounding, so it needs capture comparison), the SoA classification kernel with the
    containment shortcut (only if a real scene shows classify cost), the conditional
    depth prepass, and async compute.
- **2026-12-03 — M7.9.0: recook re-measured (no behaviour change).**
  - **Setup:**
    - The Alfa (76 PNG textures, 174 primitives) was copied to a scratch root outside
      the repository and deleted afterwards. The metadata is the `alfa-lod` fixture's
      (importer 8, settings schema 2, LODs on).
    - Each case is one `IridiumCookAsset` process (Release, MSVC 14.52) against one
      dedicated DDC that started empty. Cases ran in order 0–6, each on the DDC state
      the previous cases left.
    - The machine was in use, so wall times are indicative. Hit and build counts and
      bytes are exact.
    - Evidence: `out/m7r/evidence/m7c-790/recook.json` plus per-case progress logs.
  - **Results:**

    | Case | Wall (s) | Parent | Textures built / hit | Parent bytes |
    |---|---:|---|---|---:|
    | 0 cold | 39.2 | built | 76 / 0 (25.7 s) | 78,138,351 |
    | 1 unchanged | 1.2 | hit (receipt) | — | same |
    | 2 geometry setting (`lod_transactional_topology` off) | 14.2 | built | **0 / 76** | 68,106,223 |
    | 3 material only (roughness override on `materials/0`) | 12.6 | built | 0 / 76 | 78,138,351 |
    | 4 one primitive (one UV of one vertex) | 12.3 | built | 0 / 76 | 78,138,351 |
    | 5 one texture (one PNG's bytes) | 13.0 | built | 1 / 75 | 78,138,351 |
    | 6 unchanged after restoring 4 and 5 | 4.3 | hit (source parse) | — | same |

  - **The assumed defect does not reproduce.** A geometry-only setting no longer
    misses any texture: embedded texture-view keys hash only the image bytes, the
    texture settings, the codec identity and the target (`embeddedTextureCookKey`).
    The 2026-09-01 result (76 misses, 457 s) came from a dedicated benchmark DDC that
    did not hold those views; that DDC was later pruned, so the exact cause cannot be
    recovered. Cold texture work is now 25.7 s, on the parallel task system.
  - **Where a warm edit's ~12–14 s goes** (stage spans from progress lines; cases 2–5):
    - source parse to the JSON intermediate (`prepare`): 3.1–3.7 s;
    - re-parsing that JSON intermediate at the start of `GltfModelImporter::cook`
      (the `importer` stage): 2.7–3.4 s;
    - all-primitive geometry 0.45–0.6 s and LOD generation 3.1–3.6 s, even for
      material-only and one-texture edits;
    - reading 76 cached texture views: 0.3 s;
    - model sections 0.4–0.5 s, parent serialization 0.9 s, and the parent DDC store
      (78 MB, textures embedded) about 1.1 s.
  - **Real defects measured:**
    - material-only and one-texture edits recook every primitive's geometry and LODs
      (about 4 s). This breaks the plan invariant that material-only edits never recook
      geometry;
    - one primitive edit regenerates the LODs of all 174 primitives;
    - every edit rewrites the 78 MB parent, which embeds about 50 MB of texture
      payloads that did not change;
    - about 6 s of every edit is parsing: source to a JSON intermediate, then that JSON
      again. Child keys alone do not remove it;
    - there is one receipt per settings identity, so after an edit to the source is
      reverted, the next cook reparses the source (4.3 s) before it hits the cached
      parent.
  - **Superseded edits:** `AssetReimportScheduler` already cancels the active
    preparation and publishes only the newest serial. Cancellation latency needs the
    M7.9.2 telemetry and is measured there.
  - **Consequences for M7.9.1 (lead):**
    - per-primitive geometry/LOD child keys remove about 4 s from material-only and
      one-texture edits, and about 3 s from a one-primitive edit;
    - a parent that references texture children instead of embedding them removes most
      of the 2 s parent cost;
    - the parse cost needs its own item: a binary intermediate, or reuse of the parsed
      geometry when only settings change. It is measured first, then designed.
  - **Parse cost measured** (temporary timing prints, reverted; one Alfa cook):
    - `GltfModelImporter::parse` writes every vertex as a JSON object
      (`serializeWorkingVertex`) and dumps the whole intermediate as text: 95.6 MB.
    - Building the intermediate, including fastgltf and the per-primitive fingerprint
      dumps: 3.10 s. Dumping it to text: 0.60 s.
    - Re-parsing that text at the start of `cook` (`Json::parse`): 3.57 s.
    - About 4–5 s of every cook, warm or cold, is the JSON round trip of vertex and
      index data.
  - **M7.9.1 order (lead):**
    1. **M7.9.1a, binary parsed intermediate (refactor tier).** Vertices and indices
       travel as binary blocks beside a small JSON document. Cook keys, the parent
       artifact bytes and the subasset structural fingerprints stay identical. The
       fingerprint keeps hashing today's text form until a deliberate fingerprint
       version changes it.
    2. **M7.9.1b, child products:** per-primitive geometry/LOD keys and referenced
       texture children, as planned.

- **2026-12-03 — Editor frame-rate limit (owner request; not a roadmap slice).**
  - **Why:** the owner heard static in their IEMs while the engine ran. The static
    changed pitch and loudness with camera movement, stopped when the window was
    minimized, and did not happen in other games. The cause is GPU load noise from an
    uncapped interactive frame rate: the default startup scene runs at about 2,050 FPS
    (0.49 ms per frame, mailbox present).
  - **Change:**
    - New Edit > Preferences window with "Limit frame rate" (off by default) and
      "Maximum FPS" (30–1000, default 144).
    - Preferences are per machine, stored in the gitignored
      `editor.preferences.json`. They are not Project Settings.
    - `FrameRatePacer` sets a fixed cadence and restarts it after a stall of more than
      one period. `Platform::PreciseWait` waits on a high-resolution waitable timer,
      then yields for the last 1 ms.
    - Only interactive runs load the preferences or limit the frame rate. Benchmark
      and capture runs have no preferences path, so measurement routes are unchanged.
  - **Verification:**
    - New `EditorPreferencesTests`: round trip, default off, clamping, malformed file,
      pacer cadence, stall restart and rate change.
    - Debug: 121/121 tests pass.
    - Engine runs with `--frame-limit`: unlimited 0.49 ms per frame; 144 FPS limit
      7.07 ms average (141 FPS including startup frames); 60 FPS limit 16.85 ms.
  - **Found on the way (not caused by this change):** in Release builds with MSVC
    14.52.37025, `TransformSystemTests` crashes with an access violation and
    `VirtualShadowMapTests` fails "camera-driven clips preserve world pages". Debug
    passes. Both binaries predate this change, and neither links app, editor or
    platform code. This needs its own investigation before any timing pair is built
    with the new compiler.

- **2026-12-03 — MSVC 14.52 miscompiles Iridium; toolset pinned to 14.44.**
  - **Symptom:** in Release builds with MSVC 19.52.37029 (toolset 14.52.37025, from
    the VS 18 update), `TransformSystemTests` crashes with an access violation and
    `VirtualShadowMapTests` fails one check. Debug passes.
  - **Cause (compiler bug):** a Release build with PDBs and a crash handler (scratch
    only) put the fault in `FunctionTaskSet<Reference>::execute` for the
    `TransformSystem::update` root loop.
    - `TaskRange{begin, end}` arrives packed in one 64-bit register.
    - The generated code uses that whole register as the array index on the first
      iteration (`mov eax, [rcx+rbx*4]`), so `end` sits in the upper 32 bits and the
      read lands at `base + (end << 32 | begin) * 4`. The faulting address matches.
    - A 50-line reproduction outside the engine crashes with 14.52 and passes with
      14.44. It is now `CompilerCodegenCanaryTests`.
    - `VirtualShadowMapTests` passes with 14.44. It was not traced separately, so
      treat it as the same bug class, not a proven one.
  - **Exposure:** any `parallelFor` loop, and possibly other code, in Release
    engines built with 14.52 since the VS update. Debug builds were not affected.
  - **Decision (lead):** pin MSVC toolset 14.44 (19.44.35230), which is installed
    side by side:
    - `CMakePresets.json` `windows-base` sets toolset
      `host=x64,version=14.44` with the external strategy, which Visual Studio applies.
    - `tools/m7r/Enter-DevShell.ps1` reads the same pin and calls
      `vcvars64 -vcvars_ver`.
    - `cmake/IridiumCompilerSettings.cmake` stops configuration on MSVC 19.52.x
      unless `IRIDIUM_ALLOW_KNOWN_BAD_MSVC=ON`, which is meant only for testing a
      newer 14.52 build against the canary.
    - The compiler of record for earlier evidence was 19.51.36256 (14.51), which is
      no longer installed. Every A/B side is rebuilt with 14.44 anyway.
    - When a fixed toolset ships, move the pin after the canary and the full Release
      test suite pass with it.
  - **Verification (14.44):** Release 122/122 and Debug 122/122. With 14.52 and the
    override, the canary crashes inside the project build. Frozen set
    `m7c-msvc1444` against `m7c-1090` (same rendering code, built with 14.51):
    - 22 of 24 captures are byte-identical.
    - `F4-woit` (`woit-order` tolerance class, whose bits vary from run to run) has
      no retained `m7c-1090` images. Against `m7c-1061b` it is within the envelope:
      final 0.04% and scene 0.90% of pixels changed.
    - Validation is clean. The owner-case and TAA capture sets were not rerun.

- **2026-12-03 — M7.9.1a: binary parsed intermediate (refactor tier).**
  - **Change:**
    - `GltfModelImporter` parse to cook now passes vertex and index arrays as raw
      binary blocks next to a small JSON document. The new parsed schema is 3, in
      `src/assets/model/GltfParsedIntermediate.{h,cpp}`: an `IGPI` container with a
      JSON section and an 8-byte-aligned geometry block. Each primitive records
      `geometry: [vertexOffset, vertexCount, indexOffset, indexCount]`.
    - Schema 2 wrote one JSON object per vertex.
    - The primitive structural fingerprint still hashes the schema 2 record text. It
      is now written directly, using nlohmann's own float formatter, instead of
      building and dumping a JSON tree.
    - Cook keys, importer versions and product bytes are unchanged.
    - `GltfModelImporter.cpp` goes from 3,550 to 3,471 lines. It was already over
      the 2,500-line limit before this change; it is a split candidate in M7.9.1b.
  - **Tests:**
    - New `GltfParsedIntermediateTests`: the fingerprint text matches the schema 2
      `ordered_json` dump over 200 random records, including −0, denormals,
      extremes, ±inf/NaN (written as `null`) and escaped hash strings. Also the
      container round trip and rejection of truncated, out-of-range and non-finite
      input.
    - `GltfModelImporterTests` edit the intermediate through test-side
      expand/pack helpers.
    - Release and Debug: 123/123.
  - **Equivalence (refactor tier):**
    - Parse of all 43 local glTF models (D: library and repo fixtures): every one of
      the 1,671 discovered subassets (fingerprints), dependencies and diagnostics is
      identical between A (pre-change) and B.
    - Cold cook of the 9 frozen-set models: cook key and artifact hash are identical
      A vs B.
    - The Alfa edit-matrix cases have identical keys and hashes between A and B, both
      built with MSVC 14.44. The M7.9.0 run's hashes differ: its cook tool was built
      by the miscompiling 14.52 (same cook keys, different bytes).
    - No editor `model-ddc` artifact was written by a 14.52-built tool; the only file
      written in that window is the asset catalog database.
  - **Effect (indicative; machine in use; no timing protocol):**
    - The intermediate for the 43 models drops from 688 MB to 200 MB in total; Alfa
      from 95.7 MB to 24.2 MB.
    - Summed parse wall time: 24.4 s → 10.8 s.
    - Alfa recook, M7.9.0 → now:

      | Case | Before | After |
      |---|---:|---:|
      | Cold | 39.2 s | 34.9 s |
      | Geometry setting | 14.2 s | 8.2 s |
      | Material only | 12.6 s | 8.9 s |
      | One primitive | 12.3 s | 9.0 s |
      | One texture | 13.0 s | 8.9 s |
      | Unchanged after restore | 4.3 s | 2.6 s |

    - The cook-side intermediate parse (importer stage) fell from about 3 s to under
      0.1 s, and `prepare` from about 3.4 s to about 1.3 s.
    - Remaining warm-edit cost: whole-model geometry and LODs (about 4 s) and the
      78 MB parent rewrite (about 2 s). Both are M7.9.1b.

- **2026-12-04 — M7.9.1b: per-primitive LOD results cached in the DDC (refactor tier).**
  - **Scope decision (lead):** M7.9.1 is split.
    - 1b caches only the LOD generation (the about 4 s stage). The parent product
      keeps its format and bytes.
    - The parent-manifest/child-artifact format (schema 8, texture views referenced
      instead of embedded) moves to **M7.9.1c**, as a format change with its own
      tier.
    - The consumer map for 1c:
      - runtime, hot reload, benchmarks, `tools/m7r`/`m9` scripts and test oracles
        load a parent by file path;
      - every one of them decodes it through `readCookedModelProduct`;
      - nothing resolves another artifact by CookKey;
      - the DDC has no eviction, and a cached parent counts as a hit even if a
        child is missing.

      So 1c needs a child resolver in that one decoder and a story for a missing
      child, and `CloneCookedRevisionFixture` must copy children too.
  - **Change:**
    - `appendGeneratedModelLods` takes an optional `ModelLodLevelCache`.
    - The importer passes `DerivedDataModelLodCache`
      (`src/assets/model/GltfModelLodCache.{h,cpp}`) when the cook has a DDC.
    - **Entries:** each primitive's entry is an `iridium.model-lod-levels` artifact
      with one MLC1 section. It holds the generation statistics, then per level the
      geometric error, vertices and local indices.
    - **CookKey inputs:**
      - primitive GUID;
      - importer id `iridium.model-lod-generator`;
      - `ModelLodGeneratorAbiVersion`;
      - every `ModelLodGenerationSettings` field (a `static_assert` on the struct
        size catches new fields);
      - the sha256 of the LOD0 vertex bytes and the local index bytes;
      - cook target;
      - `model-lod-levels-v1`.
    - **Validation on read:** GUID, type, schema, key and section, with exact
      payload size and index range. A failed read regenerates; a failed store is
      ignored. Generation cancels by throwing, so a partial result is never stored.
    - **Diagnostics:** the statistics are stored with the levels, so the existing
      `GLTF_LOD_CHAINS_GENERATED` info text is identical on a hit. The
      `geometry-lods` progress detail now reports reused and generated counts. No new
      diagnostics.
  - **Tests:**
    - New `GltfModelLodCacheTests`:
      - no cache, a cold cache and a warm cache give identical products, statistics
        and sections;
      - a one-vertex edit gives exactly one miss;
      - settings, target, GUID and index order all change the key;
      - an entry is refused for a different primitive;
      - truncated or corrupt entries regenerate;
      - payload round trip and rejection.
    - Release and Debug: 124/124.
  - **Equivalence (refactor tier, tool A = 30e8946, both MSVC 14.44):**
    - Cold cook of the 9 frozen-set models: cook keys and artifact hashes are
      identical A vs B.
    - The same 4 entries as at M7.9.1a differ from the stale recorded
      `artifacts.json`.
    - In the Alfa edit matrix, every case's cook key and artifact hash matches
      M7.9.1a. This includes the cases built from cached LOD results (material
      only, one primitive, one texture).
  - **Effect (indicative; machine in use; no timing protocol):** Alfa, 113 opaque
    primitives. The `geometry-lods` stage:

    | Case | LOD results | M7.9.1a | Now | Cook wall time |
    |---|---|---:|---:|---:|
    | Geometry setting | 0 reused / 113 generated | 3.6 s | 3.5 s | 8.2 → 7.3 s |
    | Material only | 113 / 0 | 3.9 s | 0.75 s | 8.9 → 4.4 s |
    | One primitive | 112 / 1 | 3.9 s | 0.86 s | 9.0 → 4.6 s |
    | One texture | 113 / 0 | 3.8 s | 0.74 s | 8.9 → 4.4 s |

    - Cold cook went from 34.9 s to 26.4 s. LOD time is unchanged; the gap is load
      noise.
    - Cache size: 25.6 MB of LOD entries per settings identity for Alfa, next to its
      78 MB parent.
    - Remaining warm-edit cost (about 4.4 s):
      - `prepare`/parse about 1.3 s;
      - geometry 0.37 s;
      - reading the cached LOD results 0.75 s;
      - artifact serialization and the 78 MB parent store about 0.8 s, plus process
        start and receipt work.

      M7.9.1c targets the parent size. The parse-on-every-edit cost (reusing parsed
      geometry when only settings change) is a separate later candidate.
  - **Deferred:** `GltfModelImporter.cpp` is 3,481 lines, over the 2,500-line
    limit. It is split in M7.9.1c, which moves the texture-view code anyway.

- **2026-12-05 — M7.9.1c design: model parents reference texture children (lead).**
  - **Why now:** M7.9.3 publishes children by demand, so textures must be separately
    loadable. Today every settings identity also writes a second copy of every
    texture payload inside its parent: 50 of Alfa's 78 MB, and the DDC has no
    eviction.
  - **Schema 8 parent:**
    - Same sections as schema 7, except MTX1 (embedded texture views) is replaced
      by **MTR1** (texture references, section schema 1).
    - Each MTR1 record holds, in view order:
      - texture GUID, source image index and view key;
      - payload size and the texture manifest (dimensions, format, mips), so
        residency and budgets need no child read;
      - the child's CookKey and artifact hash.
    - The view key is computed exactly as for an embedded view, so material
      bindings and view identity do not change between 7 and 8.
  - **Child:** the existing `iridium.texture` DDC artifact (TXM1/TXP1) keyed by
    `embeddedTextureCookKey`, which the importer already writes. A texture-only
    edit changes one child and one MTR1 record.
  - **Decoding:** `readCookedModelProduct(artifact, resolver)`.
    - A schema 8 parent needs a `CookedArtifactResolver` (CookKey → blob).
    - Every child is checked for artifact hash, type, GUID, manifest equality,
      payload size and recomputed view key.
    - The decoded `CookedModelProductData` is identical to the embedded form, so
      runtime upload, thumbnails, residency estimates and material preview do not
      change.
    - Resolvers:
      - the DDC;
      - a read-only DDC-layout directory derived from a parent's path
        (`root/kk/rest.irartifact`), so path-based tools, frozen fixtures and
        scripts keep working unchanged;
      - an in-memory set for uncached builds and tests.
  - **Cooking:**
    - `CookProduct` gains `children`.
    - The cooker stores children before the parent, so a stored parent always had
      its children stored first.
    - Uncached builds return the children alongside the parent.
    - Parent bytes still do not depend on cache availability: child keys and hashes
      are computed, not looked up.
  - **Integrity:** the DDC has no eviction, but a corrupt child is quarantined on
    read. A parent whose child cannot be resolved fails decoding with
    `MODEL_TEXTURE_CHILD_MISSING`. The editor services then discard the parent
    entry and cook again once, which rebuilds the child.
  - **Compatibility:**
    - Schemas 5, 6 and 7 stay readable.
    - Schema 7 stays the self-contained export form (for
      `CloneCookedRevisionFixture` and later M14 packaging).
    - Frozen products are re-cooked. Captures must be byte-identical, because the
      decoded data is identical.
  - **Geometry children:** per-primitive geometry stays in the parent for now. The
    LOD results are already cached (M7.9.1b). Splitting geometry out is decided
    with M7.9.3's bounds-proxy/coarser-LOD fallback, where its loader contract is
    defined.
  - **Open check:** whether Debug and Release cook tools produce identical texture
    bytes (the planned "build-configuration identity" in the texture key). It is
    measured before the key changes.
  - **Steps:**
    1. 1c.1 format, resolvers and decoder (no output change).
    2. 1c.2 importer and cooker emit schema 8; consumers pass resolvers; integrity
       recovery.
    3. 1c.3 frozen re-cook, capture identity and the `GltfModelImporter.cpp` split.
  - **1c.1 result (2026-12-05):**
    - Added `CookedArtifactResolver` (DDC, directory and in-memory) and the MTR1
      section codec (`ModelTextureChildren`).
    - The decoder accepts schema 8. The writer emits it only when asked, and
      nothing asks yet.
    - Test: a schema 8 parent with in-memory or directory-resolved children decodes
      to exactly the schema 7 data. Missing, partial and swapped children fail with
      the child diagnostics.
    - Release passes 125/125. Debug passes 124/125: `TaskSystemTests`
      (background FIFO admission) failed about 1 run in 4 under repetition. The task
      system is untouched here, so this is treated as a pre-existing flake and
      tracked separately.
    - The frozen-set cold cook gives the same keys and hashes as M7.9.1b for all
      9 products, so there is no output change.
  - **1c.2 result (2026-12-05):**
    - **How a cook opts in:**
      - A cooker feature version ending in `+child-artifacts-v1`
        (`withChildArtifacts`) sets `AssetCookContext::childArtifacts`.
      - Both the CookKey and the warm-receipt identity include the feature
        version, so the two forms never share a key. Existing keys are unchanged,
        and the importer version is not bumped.
      - The v7 legacy revision ignores the flag and stays self-contained.
    - **Importer:**
      - Returns each texture view's `iridium.texture` artifact as a
        `CookProduct` child, in view order.
      - A child comes from the cache read when there is a hit (marked
        `alreadyStored`), otherwise it is serialized from the build.
      - Writes schema 8 with MTR1.
    - **Cooker:**
      - On the DDC path, stores the children before returning the parent, and
        a failed child store fails the cook.
      - `buildPreparedArtifactSet` returns the children of an uncached build.
      - `buildPreparedArtifact` refuses a product that has children.
    - **Consumers:**
      - The editor model and thumbnail services use the new
        `kEditorModelCookFeatureVersion`, so they share one entry, and decode
        through the DDC.
      - AssetManager's file loads, hot reload, the benchmark scene and
        `InspectCookedModel` resolve children from the DDC that holds the parent
        file (`siblingArtifactResolver`).
      - `IridiumCookAsset` gains `--child-artifacts on|off` (off by default).
        Cooked-startup hot reload keeps the tool's embedded identity until 1c.3.
    - **Integrity recovery (refined from the design):**
      - There is no discard. The rebuilt parent is byte-identical, so
        `rebuildPreparedCook` builds on the calling thread, re-stores the
        children, and its parent store is a no-op.
      - A warm-receipt preparation has no parsed source, so the model service
        re-prepares from source first and checks that the CookKey is unchanged.
      - The thumbnail service just fails that pass; the model service's
        recovery restores the children.
    - **Tests:**
      - A child-artifact cook decodes identically to the embedded cook, whether
        built uncached or through the DDC. Parent bytes do not depend on the
        cache. A deleted child is reported as missing, and the rebuild restores
        it with an identical parent.
      - The editor service test deletes every texture child and asks again: the
        product is identical and the children are back.
      - Model, material and texture thumbnail hashes are unchanged under
        schema 8.
      - Release and Debug pass 125/125.
    - **Real asset (Alfa LOD settings, release target, cold DDC, indicative
      timing on a busy machine):**

      | Form | CookKey / artifact hash | Parent | DDC |
      |---|---|---|---|
      | Embedded | de6c732f / 5d6c36de (same as frozen M7.9.1b) | 74.5 MB | 123.2 MB |
      | Children | 2029dba1 / 7df68212 | 54.8 MB | 103.4 MB |

      - Both took about 32 s; the DDC has 190 entries either way.
      - `InspectCookedModel` gives identical output for the two forms. The only
        differences are the schema number and the MTX1 (20.8 MB) → MTR1 (73 KB)
        section.
    - `GltfModelImporter.cpp` is 3,552 lines, over the 2,500-line limit
      (3,481 lines before 1c). The split stays scheduled for 1c.3.
  - **1c.3a result (2026-12-05), importer split (refactor tier):**
    - `GltfModelImporter.cpp` (3,552 lines) became five translation units:

      | File | Lines | Contents |
      |---|---|---|
      | `GltfModelImporter.cpp` | 1,764 | descriptor, probe, settings, cook |
      | `GltfModelImporterParse.cpp` | 1,017 | `parse` and source/dependency discovery |
      | `GltfEmbeddedTextureViews.cpp` | 408 | texture views, DDC reuse, children |
      | `GltfTriangleTopology.cpp` | 338 | components, opaque order, closed topology |
      | `GltfImporterInternal.cpp` | 148 | shared helpers |

    - The shared declarations live in the internal header `GltfImporterInternal.h`
      (namespace `Iridium::gltf_import`). File-local helpers stay in anonymous
      namespaces.
    - The code moved verbatim, generated by script from line ranges.
    - Evidence:
      - The frozen-set cold cook gives the same 9 keys and hashes as M7.9.1b.
      - The child-form Alfa LOD cook matches 1c.2 (2029dba1 / 7df68212).
      - Release passes 124/125, failing only the known `TaskSystemTests` flake.
        Debug passes 125/125.
      - The matched timing pair is deferred while the machine is busy. The split
        changes no code path.
  - **1c.3b result (2026-12-05), frozen set in the child form:**
    - **Scripts:** `Cook-FrozenModels.ps1` and `Verify-CookedArtifacts.ps1` take
      `-ChildArtifacts on|off`, default `on`. `out/m7r/ddc/artifacts.json` now
      records the schema 8 keys:

      | Model | CookKey |
      |---|---|
      | alfa | 04ff6c52 |
      | alfa-lod | 2029dba1 |
      | contact | 4aafea25 |
      | ordinary2 | dc96e39e |
      | cine8 | 11c35cdc |
      | woit | 5adb6efb |
      | porsche911 | f44ce03e |
      | porsche930 | 90d641e4 |
      | belfast-env | 80d49156 |

      - The environment's key changes only through the feature suffix; its
        importer emits no children.
    - **Captures (same engine, 37b4fc8 + hot-reload change):** A uses the
      embedded artifacts, B uses the child artifacts.
      - 22 of 24 are byte-identical.
      - `F4-woit` is within its run-to-run `woit-order` envelope (final 0.043%,
        scene 0.92% of pixels changed), as in earlier slices.
      - A keeps its images (`out/m7r/captures/m7c-791c3-a`) as the current image
        baseline. B was pruned to hashes.
    - **The four "CHANGED" models explained:**
      - The recurring "CHANGED" lines for alfa, alfa-lod, porsche911 and
        porsche930 do not come from the parents. They come from **texture-view
        entries** in `out/m7r/ddc` written on 2026-10-02 by an older build of
        the texture encoder.
      - These entries use the same `embeddedTextureCookKey`, which names the
        codec but not the encoder build. The DDC keeps the first entry, so every
        later cook into that DDC reuses the old BC bytes, while a cold DDC gets
        the current build's bytes.
      - Evidence: 12 of 76 alfa-lod MTR1 records have the same child CookKey
        but a different child hash and view key. The current Release build is
        deterministic, and every cold Verify today matched.
      - Before 1c this was invisible to the keys, because schema 7 embeds the
        reused payload.
      - Captures A and B both used the same (older) texture bytes, so the
        comparison isolates the schema change. It is valid.
      - Follow-up is under "Encoder identity" below.
    - **Hot reload:**
      - The cooked-startup recook takes its feature version from the baseline.
      - A schema 8 baseline recooks with `+child-artifacts-v1`, so the editor
        hot-reload key matches `IridiumCookAsset --child-artifacts on`.
    - **`IridiumCloneCookedRevisionFixture`:**
      - It exports a schema 8 model parent as self-contained schema 7, because
        its output lies outside any DDC.
      - Checked on alfa-lod: the inspection output of the clone equals the
        embedded cook's except for the whole-file hash.
    - **Encoder identity (the design's open check, measured; owner chose
      option 1 on 2026-12-05, done in 1d below):**
      - Porsche 911, child form, cold DDCs, same commit: the Release cook tool
        gives 2f97ab94 and the Debug tool gives 8f6528c6, for the same CookKey.
      - 2 of 10 texture views differ (payload, view key and child hash).
        Geometry, LODs and materials are identical.
      - Debug encodes are also about 13× slower (304 s against 23 s).
      - DirectXTex is pinned to a commit. (Correction in 1d: the project sets
        no `/fp` flags, but DirectXTex's own CMake compiles it with `/fp:fast`.) So Debug and Release codegen of the same encoder give
        different, equally valid BC blocks, and the texture key, which names
        only the codec commit, does not determine the bytes.
      - In a shared DDC the first writer wins. The October entries in
        `out/m7r/ddc` are one result of this. Schema 8 makes it visible in the
        parent's bytes.
      - Options:
        1. Build DirectXTex optimized in every configuration (and drop its
           runtime checks). Debug and Release should then encode identically,
           and Debug encodes get faster. This needs a check that the difference
           is confined to DirectXTex.
        2. Add a build identity (compiler version and configuration) to the
           texture codec dependency. Correct, but the Debug editor re-encodes
           every texture at Debug speed.
        3. Accept first-writer-wins and keep evidence in cold DDCs.
      - Options 1 and 2 change every texture and model CookKey once, so the
        frozen set is re-cooked again. Its captures then change wherever the
        October encodes differ. That is a texture-encoding change, not a
        rendering change.
    - **Risk for later A/B timing pairs:** an A side built before M7.9.1c.1
      cannot read schema 8 artifacts. Such a pair needs a schema 7 artifact set
      (`Cook-FrozenModels.ps1 -ChildArtifacts off`) or an A side at or after
      a70289a.
  - **1d result (2026-12-05), one encoder identity for every configuration:**
    - **Cause:** DirectXTex's CMake compiles it with `/fp:fast`. Under
      `/fp:fast` the optimizer may reorder floating-point math, so an `/Od`
      Debug build and an `/O2` Release build of the same commit encode
      different BC blocks.
    - **Build:** `cmake/IridiumDependencies.cmake` builds DirectXTex with the
      Release flags (`/O2 /Ob2 /DNDEBUG`, no `/RTC1`) in every configuration.
      The engine's own Debug flags are restored after the dependency.
      - Checked: Porsche 911 child form, cold DDCs. The Debug and Release cook
        tools give the same 11 artifacts (parent 2f97ab94 and 10 children,
        byte-identical).
      - The Debug cook drops from 304 s to 184 s. The rest is Iridium's own
        `/Od` code.
    - **Identity:** `kDirectXTexCodecContentHash` is now the SHA-256 of the
      codec id plus a build tag (`msvc-x64-o2-ob2-ndebug-fpfast-all-configs`).
      This retires entries that `/Od` builds wrote under the old identity, so
      every texture and model CookKey changed once.
    - **Receipt defect found and fixed:**
      - The first re-cook still hit the old keys. The receipt fast path
        re-hashed source-file dependencies, but trusted the pinned tool
        identities stored in the receipt.
      - So a codec or parser identity change never reached a receipt-prepared
        cook. The fastgltf pin had the same gap.
      - Fix: `ImporterDescriptor::pinnedTools` declares every pinned tool
        identity an importer emits (texture: DirectXTex; glTF: fastgltf and
        DirectXTex). The receipt request identity includes them, so a change
        misses the receipt and re-parses the source.
      - `prepareAssetCook` rejects an emitted pinned identity that the
        descriptor does not declare (`COOK_TOOL_IDENTITY_UNDECLARED`), so the
        declaration cannot drift.
      - Test: `AssetCookerTests` "pinned tool identity invalidates receipts".
    - **Frozen set re-cooked** (`out/m7r/ddc/artifacts.json`):

      | Model | CookKey |
      |---|---|
      | alfa | ebc7db91 |
      | alfa-lod | 57706483 |
      | porsche911 | 9028df28 |
      | porsche930 | bbffa361 |

      - The untextured models and the environment keep their 1c.3b keys.
        Their receipts missed (fastgltf is now in the receipt identity), and
        the re-parse gave the same keys.
      - A cold-DDC Verify with the Release cook tool matches all 9. The
        recurring "CHANGED" lines are gone.
      - A cold-DDC Verify with the Debug cook tool also matches all 9, byte
        for byte (Porsche 930: 744 s in Debug). Debug and Release cooks are
        now interchangeable in a shared DDC.
    - **Captures (`m7c-791d`, 82c28f6 + 1d)** against `m7c-791c3-a`:
      - 22 of 24 are byte-identical.
      - `F4-woit` is within its `woit-order` envelope (final 0.047%, scene
        0.92%).
      - The texture bytes that changed from the October encodes do not reach
        any pixel from the frozen cameras. `m7c-791c3-a` stays the image
        baseline; `m7c-791d` is pruned to hashes.
    - **Remaining risk:** the build tag names the flags, not the compiler.
      An MSVC toolset update could change `/fp:fast` codegen, and with it the
      bytes behind unchanged keys. Option 2's compiler identity would close
      this, at the cost of re-encoding every texture after each toolset
      update. Deferred: a Verify against a cold DDC after a toolset update
      detects it.
  - **M7.9.2a result (2026-12-05), cook job graph (refactor tier for bytes):**
    - **Profile first:** a cold Porsche 930 cook spent 131 of 137 s in texture
      views, and BC7 encoding at production quality dominated each view
      (decode at most 1.2 s, mips at most 1.4 s, a 4K BC7 view up to 150 s).
      The process averaged only 4.6 busy cores.
    - **Cause, the task system's chunking (ADR-0015 / R5b.2):**
      - A Background set runs as equal contiguous chunks, one per granted
        slot, and holds its slots until it finishes.
      - The 26 views became 13 chunks of 2.
      - Each nested per-texture set found every slot held, was admitted
        under its waiter's slot, and ran on one thread.
      - Utilization fell 4, 3, 2, 1 cores as views finished.
    - **Runner:** `runCookJobs` (`src/assets/cooker/CookJobs.h`):
      - It submits lanes rather than jobs, and every lane pulls the next
        index from a shared counter.
      - With more jobs than slots it submits 64 lanes per slot, so the equal
        chunks come out at one per granted slot whatever the grant. A nested
        set granted 21 slots made 11 chunks of 2 lanes until this.
      - Results are kept per index, so the schedule never affects bytes.
      - The task system is unchanged.
    - **Texture job graph:** `TextureImporter::cook` is now
      `prepareTextureEncode`, then every `TextureEncodeJob`, then
      `finishTextureEncode`.
      - A block-compressed mip above about 16K blocks becomes strips of whole
        block rows. Each 4×4 block is encoded from its own pixels (no
        dithering at the flags used), so the strips concatenate to the
        whole-mip bytes.
      - `cookEmbeddedTextureViews` runs a cache phase, then waves of views,
        largest first. Each wave is held within a 4 GiB working-set
        estimate (from the image header, `probeTextureSourceExtent`).
      - Per wave: prepare every view, then one balanced job list of every
        strip of every view, then assemble.
      - Texture progress counts 4×4 blocks, so the activity bar advances
        during encoding (shown as a percentage).
    - **LODs:** `appendGeneratedModelLods` generates each eligible primitive
      as a job, largest first, and appends in base order.
    - **Cancellation:** it is checked between strips (about 0.5 s of BC7)
      instead of after a whole texture (up to 150 s).
    - **Evidence:**
      - Cold-DDC Verify, Release cook tool: all 9 frozen-set keys and hashes
        identical.
      - `TextureProductTests` "strip encoding matches whole-image encoding":
        a 600×530 image with varied pixels, BC7 and BC5. The strip path on a
        task-system thread equals the whole-mip path on a foreign thread.
      - Release 124/125 (the known `TaskSystemTests` flake). Debug 125/125.
    - **Indicative cold cook times** (busy machine, not admission evidence):

      | Model | Before | After |
      |---|---|---|
      | alfa | 31 s | 6.5 s |
      | alfa-lod | 8.4 s | 3.7 s |
      | porsche911 | 27 s | 8.8 s |
      | porsche930 | 141–152 s | 48–52 s |

      - Porsche 930 now holds about 20 busy cores while encoding. Peak
        working set falls from 4.7 GB to 1.86 GB.
      - The remaining dips are wave boundaries: a wave's few views decode
        before its strips start.
    - **Remaining (M7.9.2b):**
      - cancellation-latency telemetry;
      - editor priority for the asset being viewed;
      - overlapping the next wave's preparation with the current encode;
      - the environment importer (Belfast, 24 s) on the same runner.
      - A faster BC7 encoder is a separate, owner-level question (library
        and fidelity).
  - **M7.9.2b result (2026-12-05), telemetry, priority, overlap and hashing
    (refactor tier for bytes):**
    - **Cancellation telemetry:** `AssetReimportScheduler` records when a
      stop is requested for the running preparation (supersede, cancel or
      shutdown) and, when that preparation returns, the latency
      (`cancelledActive`, last/max/total ns). The profiler shows
      `asset.reimport.cancelled_active` and
      `asset.reimport.cancel_latency_last_us` / `_max_us`.
    - **Editor priority:** while the asset being viewed is still queued,
      `EditorHost` calls `AssetModelPreparationService::prioritize`, which
      moves its request to the front (the others keep their order). The
      next strand item prepares it. Not covered:
      - priority between services (thumbnail and preview cooks share the
        task system's Background FIFO);
      - an automated ordering test, which would need a strand hold, a test
        hook the service does not expose. The test checks that only a
        queued request can be prioritized.
    - **Wave overlap:** each wave's job list starts with the next wave's
      prepare jobs, then the current wave's strips. Decoding the next wave
      overlaps encoding, and at most two waves are resident.
    - **SHA-256 (profile first):** a cold Belfast environment cook ran its
      convolution on about 21 cores for 20 s and then spent 3.4 s on one
      thread.
      - Serializing the 134 MB artifact took 1.5 s and the DDC store 1.9 s.
        Between them the artifact was hashed about six times (section
        checksums, payload, artifact, and the store's validating read).
      - `sha256` copied its whole input byte by byte before a portable
        compression loop.
      - It now streams through Windows CNG (`BCryptHash*`, part of the OS,
        using the CPU's SHA extensions), with a no-copy portable fallback
        elsewhere. `sha256File` reads in 4 MiB chunks instead of loading
        the file whole.
      - `Sha256Tests`: FIPS 180-2 vectors, and the pre-M7.9.2b
        implementation as a reference at every length 0–256 and three
        large lengths, plus streaming file hashing.
    - **Environment convolution, not changed:** its per-element costs are
      uniform, so the chunking flaw does not apply (about 21 of 22 slots
      busy). The 20 s is about 2.1 billion GGX samples (prefiltered mips at
      1,024 samples per texel). Reducing that changes the bytes, so it is a
      fidelity decision (sample count, a filtered-importance-sampling
      variant, or a GPU bake) and is not taken here.
    - **Evidence:**
      - Belfast cold cook: artifact byte-identical; 24.0 → 21.5 s
        (serialize 1.50 → 0.23 s, DDC store 1.94 → 0.6 s).
      - Porsche 930 cold cook: parent and every child byte-identical;
        53.2 → 42.9 s at the same CPU time (752 / 744 CPU-s). The idle dips
        between waves are gone, and the single-thread tail falls from about
        8 s to 1.75 s.
      - Peak working set rises from 3.4 to 4.0 GB, with two waves resident
        (same 250 ms sampler).
      - Cold-DDC Verify of the frozen set (Release cook tool): all 9 keys
        and hashes identical. Alfa 6.5 → 5.0 s, alfa-lod 3.7 → 1.9 s,
        Porsche 911 8.8 → 6.9 s, Porsche 930 42.2 s, Belfast 21.5 s.
      - Debug and Release 126/126.
      - Busy machine, indicative wall-clock only.
    - **BC7 encoding** is now about 95% of a cold model cook's CPU time.
      The remaining lever is the encoder's per-block cost (owner question,
      in progress).
  - **BC7 encoder spike (2026-12-05, owner-approved downloads, local only,
    nothing committed):**
    - **Candidates:**
      - bc7e.ispc (bc7enc_rdo; **Apache 2.0**, the rest of that repo is
        MIT/Unlicense);
      - Intel ISPC Texture Compressor (MIT);
      - both built with the official `ispc` v1.32.0 (BSD-3), single target
        avx2-i32x8.
    - **Method:** all 63 BC7 textures of the three frozen-set cars (color
      and metal-roughness/occlusion; BC5 normals excluded). Textures above
      1024² use their central 1024² region, the same pixels for every
      encoder: 1.77M blocks per encoder.
      - One thread per P-core, pinned. Cost is per-thread CPU time.
      - Every result is decoded with DirectXTex and compared with the 8-bit
        source. Busy machine, indicative.
    - **Results** (block-weighted; RGB PSNR, higher is better; +3 dB is
      half the squared error):

      | Encoder | µs/block | RGB dB | Color dB | Data dB | Alpha dB |
      |---|---|---|---|---|---|
      | DirectXTex quick (editor today) | 42.9 | 46.2 | 44.9 | 49.9 | 40.7 |
      | DirectXTex default (production today) | 1,118 | 51.8 | 51.0 | 53.4 | 48.3 |
      | ISPC TC veryfast / basic / slow | 2.1 / 8.3 / 28.8 | 51.3 / 53.6 / 53.9 | | | |
      | bc7e ultrafast | 0.25 | 48.7 | 47.7 | 50.8 | 50.8 |
      | bc7e veryfast | 1.33 | 53.0 | 52.2 | 54.6 | 51.7 |
      | bc7e slow | 3.35 | 53.8 | 52.8 | 56.1 | 52.3 |
      | bc7e veryslow | 13.5 | 54.4 | 53.3 | 56.9 | 52.6 |

      - bc7e veryfast is 32× cheaper than the editor's current encoder at
        +6.7 dB. It also beats current production quality (DirectXTex
        default) by 1.2 dB.
      - bc7e veryslow is 83× cheaper than current production at +2.6 dB.
      - The worst current-editor deficits are 6–12 dB, on smooth or
        two-color plastic and decal textures (mode 6 only, no partitions).
    - **Determinism:**
      - Both encoders are run-to-run identical (0 of 693 jobs differ).
      - SSE4 and AVX2 builds differ on about 41 of 63 textures, so the ISA
        target must be pinned and part of the codec identity.
      - `--opt=fast-math` emits approximate `rcpps`/`rsqrtps`, whose
        results differ between CPU vendors. bc7e built without fast-math
        has none, with the same speed and quality (veryfast 1.28 µs,
        52.95 dB).
      - ISPC TC calls `rcp`/`rsqrt` explicitly and would need a patch.
    - **Porsche 930 implication:** about 10.3M of its ~12.8M blocks (with
      mips) are BC7.
      - Iteration BC7 work: about 440 → 14 CPU-s.
      - Production BC7 work: about 11,500 → 140 CPU-s.
      - BC5 normals (2.5M blocks, DirectXTex), decode, mips and LODs
        remain. They are not yet measured separately.
    - **Recommendation:**
      - adopt bc7e: iteration = veryfast, production = veryslow;
      - avx2-i32x8, no fast-math, ISA in the codec identity;
      - ispc fetched as a pinned, hash-checked build tool;
      - measure BC5 next.
    - **Owner decision (2026-12-05):** adopt bc7e with veryfast and veryslow
      tiers (M7.9.2c).
  - **Library adoption record (AGENTS.md), bc7e and ISPC:**
    - **What:**
      - bc7e.ispc (Binomial LLC, Rich Geldreich), a BC7 encoder written in
        Intel's SPMD language ISPC. Each SIMD lane encodes its own 4×4 block
        and searches modes, partitions, endpoints and p-bits at
        profile-selected effort.
      - The ISPC compiler (Intel, BSD-3) is a build tool only. It turns
        `bc7e.ispc` into an object file and a C header, and nothing of it
        ships.
    - **Licenses:**
      - bc7e.ispc is Apache-2.0. Any binary distribution must carry its
        license text (and a NOTICE file if upstream adds one). There is no
        third-party notices file yet; one is needed before packaging (M14).
      - ISPC is BSD-3, used at build time only.
    - **Why:** BC7 was about 95% of cold model-cook CPU. bc7e encodes 32×
      faster than the editor's previous encoder at higher quality, and 83×
      faster than the previous production encoder at higher quality (spike
      above).
    - **Pinning:**
      - `cmake/IridiumDependencies.cmake` fetches the bc7enc_rdo archive at
        b9438627 and ispc v1.32.0 by SHA-256.
      - `src/assets/CMakeLists.txt` compiles for avx2-i32x8 with
        `-O2 --opt=disable-assertions` and no fast-math.
  - **M7.9.2c result (2026-12-05), bc7e BC7 encoder (feature tier for
    content; no runtime cost change):**
    - **Encoder:** `TextureBc7Encoder.{h,cpp}` (`iridium_bc7e`) is the only
      code that touches bc7e.
      - `encodeBc7BlockRows` turns floats into 8-bit (clamp to [0, 1], round
        to nearest) and repeats edge pixels for partial blocks.
      - It calls bc7e once per block row, so strips equal whole-mip bytes.
      - CPUs without AVX2 or FMA fail the cook with a diagnostic instead of
        crashing.
    - **Routing:** `runTextureEncodeJob` sends BC7 views to bc7e (iteration
      → veryfast, production → veryslow). BC4, BC5, BC6H and uncompressed
      views stay on DirectXTex.
    - **Identity:**
      - `kTextureCodecVersion` 20261205 (renamed from
        `kDirectXTexCodecVersion`).
      - `kBc7eCodecId` and `kBc7eCodecContentHash` (SHA-256 of the pinned
        source, ISPC version, target, flags and input conventions) are a
        pinned tool in the texture and both glTF descriptors, and a `Tool`
        dependency of texture and glTF parses that have images.
      - BC7 manifests carry `codecId` = bc7e.
    - **Tests:**
      - New `TextureProductTests` "BC7 tiers decode close to the source": a
        250×130 image with gradients and in-block two-color edges, decoded
        by DirectXTex (test-only link) against the uncompressed preview
        product. Iteration 42.5 dB, production 47.0 dB.
      - The strip test now also covers production BC7.
      - Dependency counts and one texture-thumbnail hash were updated
        (expected: BC7 bytes changed).
      - Debug and Release 126/126.
    - **Frozen set:** re-cooked (`out/m7r/ddc/artifacts.json`). The four
      textured car models have new keys. The image-free M5/M6 fixtures and
      Belfast keep theirs.
      - Cold-DDC Verify with the Release and with the Debug cook tool: all
        9 identical, so Debug and Release encode the same bytes.
    - **Captures** `m7c-792c` against the `m7c-791c3-a` image baseline:
      - Untextured scenes (F4 cine8/ord2, F5) are identical, and woit is
        within its envelope.
      - Textured scenes change in under 1% of pixels, about 1.2/255 mean in
        changed channels, max 28/255 (F6-probecap, where textures also
        feed the captured probe).
      - Same formats and sizes, so no VRAM or GPU-time change. No timing
        pair is needed.
      - Owner eye check pending (close-ups of the 930 stickers and
        plastics, and the Alfa plastics, where the old mode-6-only path was
        6–12 dB worse).
    - **Cold cook times** (Release, busy machine):

      | Model | Before (M7.9.2b) | After |
      |---|---|---|
      | Porsche 930 | 42.2 s (744 CPU-s) | 7.5–8.0 s (51 CPU-s) |
      | Porsche 911 | 6.9 s | 3.9 s |
      | Alfa | 5.0 s | 2.2 s |

      - The 930's peak working set is 4.6 GB.
      - Textures are now 5.5 of its 8 s, dominated by PNG decode and float
        mip generation on a few cores. That is the next lever, not BC7.
    - **One-time cost:** every existing editor DDC re-cooks every texture
      on its next request (new keys), quickly now. Old entries stay
      orphaned, because the DDC has no eviction.
  - **Decode/mip options and owner decision (2026-12-05):** profiled cold
    930 cook (8.5 s wall, 49 CPU-s): BC7 29 CPU-s ran in parallel, but each
    4K view spent about 1.6 s preparing on one thread (decode 0.18, float
    conversion 0.1, copy and finite check 0.23, parsed-document serialize
    0.4 and deserialize 0.26, mips 0.82, of which the sRGB 4K→2K level was
    0.53). Options put to the owner:
    - A, byte-identical: drop the in-process parsed-document round trip,
      bulk (de)serializers, fuse the copy and finite check, row-parallel
      conversion and mips, retune the wave estimate.
    - B, sRGB math: B1 a bit-exact 8-bit sRGB→linear table (byte-identical);
      B2 a linear-space mip chain encoded to sRGB once per level (more
      accurate, bytes change).
    - C, fidelity (bytes change): C1 a windowed filter (Kaiser-class)
      instead of the 2×2 box, with correct odd-size reduction; C2
      normal-variance → roughness in mips (Toksvig-class specular AA,
      pairs each material's normal and roughness maps); C3 roughness
      averaged in α² space.
    - Not taken: a faster PNG decoder (about 1 CPU-s of the cook).
    - **Owner decision:** A first, then C1 and C2; B as well. B1 lands with
      A. B2 lands with C1, which rewrites the mip chain in linear space.
  - **M7.9.2d result (2026-12-05), texture decode and mips (refactor tier):**
    - **Behaviour:**
      - `decodeTextureSource` (new, `TextureImporter.h`) is
        `TextureImporter::parse` without the document. The glTF texture
        views decode with it and hand the floats straight to the new
        `prepareTextureEncode(std::vector<FloatRgbaImage>&&, …)`, so no
        parsed document is built or read back for them.
      - Standalone parses still emit the document; its (de)serializer now
        copies float arrays in bulk (same little-endian bytes).
      - Float conversion runs in row bands (`runCookBands`, new in
        `CookJobs.h`), with the copy and the finite check fused into each
        band. DirectXTex converts per scanline (no dithering at
        `TEX_FILTER_DEFAULT`; RGBA8→RGBA32F takes its non-WIC path), so
        bands give whole-image bytes.
      - The mip generator takes level 0 by move and runs the base pass,
        every level and the coverage search in row bands; each output value
        is computed as before.
      - B1: level-0 sRGB decode goes through a 256-entry table holding both
        k/255 roundings. A value that matches neither falls back to the
        formula, so results are bit-identical.
      - The first wave's views decode in parallel and then prepare one at a
        time. A background set keeps its slots until it finishes, so
        side-by-side prepares would get one slot each for their bands and
        leave the largest view's mips serial.
      - Wave estimate 1.6× the float source (was 3.4×); wave budget 2 GiB
        (was 4).
    - **Verification:**
      - Debug 126/126.
      - Frozen-set Verify with the Release cook tool: all 9 identical
        (cooked bytes unchanged, so captures and runtime are unchanged; no
        capture or timing pair needed).
      - Standalone texture cooks (4K color, 4K normal, 2K color) give the
        same artifact hash with the baseline Release, the WIP Release and
        the WIP Debug tools.
    - **Timing:**
      - Interleaved A/B against a baseline Release built from 862072d on the
        same machine and session.
      - The machine ran about 2× slower than earlier in the day: the
        baseline 930 used 110 CPU-s against the 51 recorded in M7.9.2c, and
        Belfast took 32 s against 21. Ratios are meaningful; absolute
        numbers are not.

      | Cook | Baseline | M7.9.2d |
      |---|---|---|
      | Porsche 930 (model) | 12.6–13.9 s, 111 CPU-s | 10.2–10.7 s, 99 CPU-s |
      | 4K color texture | 3.67 s | 1.47 s |
      | 4K normal texture | 1.84–2.00 s | 0.69–0.74 s |
      | 2K color texture | 1.10 s | 0.55–0.59 s |

    - **Memory:**
      - Standalone 4K texture: peak working set 1.01 → 0.76 GB.
      - Porsche 930: peak private memory 1.33 → about 1.9 GB, during the
        first wave's prepare, because its decoded views are held while they
        prepare in turn. That buys about 0.5 s of critical path; acceptable
        on the reference machine.
      - Correction: the "4.6 GB peak working set" in the M7.9.2c result was
        not reproduced with the OS peak counters (`PeakWorkingSet64`); the
        baseline 930 peaks at about 1.5 GB working set.
    - **Remaining critical path (930, slow-machine numbers):**
      - First-wave prepare 1.4 s: decode about 0.45 s, of which conversion
        bands nested under saturated slots run nearly serially; then
        per-view prepares.
      - BC7/BC5 encode about 6 s.
      - Child-artifact store 1.2 s and geometry 0.5 s.
      - Next: C1 rewrites the mip chain and can run each level for all views
        of a wave as one band list. The store/geometry tail is separate.
  - **M7.9.2e result (2026-12-06), C1 mip filter with B2 (feature tier for
    content; no runtime cost change):**
    - **Behaviour** (`TextureMipGenerator.cpp`):
      - Each level is a separable Kaiser-windowed sinc reduction of the
        previous one: radius 3 output texels, alpha 4 (the NVTT default),
        weights normalized per output texel. It replaces the 2×2 box.
      - Odd and non-power-of-two sizes resample the whole source extent
        (scale = in/out per axis); the box dropped the last row or column.
        Edges mirror.
      - Ringing clamp: each pass clamps to the range of the source texels
        under the output texel, so a hard step stays exact and nothing
        overshoots (no halos, no negative values).
      - The chain filters a working copy: sRGB color in linear light, encoded
        once per level (B2); normals as unnormalized vectors, normalized only
        in the output; straight and coverage alpha color weighted by
        alpha + 1/255, so transparent texels stop bleeding into visible ones,
        with the straight color also clamped to the visible footprint
        colors; coverage rescaling on the output only, so it no longer
        compounds down the chain.
      - Level 0 is unchanged. Row bands as in M7.9.2d; each band filters the
        source rows its taps reach, so the bytes never depend on the split.
    - **Cache identity fix:** a glTF model's CookKey did not include
      `kTextureCodecVersion` (only its embedded views did), so the first
      re-cook served the old models with the old textures. New pinned tool
      identity `iridium.texture.processing` (SHA-256 of
      `iridium.texture.processing;version=<kTextureCodecVersion>`), declared
      by both glTF descriptors and emitted by glTF parses with images. A
      `TextureProductTests` case fails unless it matches the version.
      `kTextureCodecVersion` 20261206.
    - **Tests:** odd 3→1 sees the last texel; a hard step stays exact; all
      levels stay in range; straight alpha does not bleed a transparent
      neighbour and keeps a fully transparent area's own average;
      non-power-of-two chains reach 1×1; the identity check. glTF dependency
      count 3 → 4. Debug and Release 126/126.
    - **Frozen set:** re-cooked (`out/m7r/ddc/artifacts.json`; the previous
      map is kept as `artifacts.pre-792e.json`). The four textured car models
      have new keys; the image-free M5/M6 fixtures and Belfast keep theirs.
    - **Captures** `m7c-792e` / `m7c-792e-owner` against `m7c-792e-base` /
      `m7c-792e-base-owner` (same engine build, old textures), final SDR:

      | Fixture | Changed pixels | Mean in changed | Max |
      |---|---|---|---|
      | F1-all / F2-one | 0.03–0.04% | 0.5–0.7 | 5 |
      | F3-stress / F7-lod | 0.02% | 0.4 | 1 |
      | F6-probe | 0.18% | 2.0 | 131 |
      | F6-probecap | 0.71% | 1.4 | 113 |
      | PC1 911 ×1 / ×16 | 0.54% / 1.06% | 0.9 / 1.5 | 42 / 49 |
      | PC1 Alfa ×16 | 0.20% | 1.3 | 23 |
      | PC2 glass far | 3.11% | 0.6 | 45 |
      | PC3 nolight | 5.55% | 0.6 | 76 |

      - Changes sit on high-frequency texture detail at distance: plate
        lettering, tread, grille script, the ground decal text. The maxima
        are single pixels on letter edges. No validation messages.
      - Same formats and sizes, so no VRAM or GPU-time change; no timing pair.
      - Mip-level check on the 930 textures (preview-quality cooks, RGBA8
        levels ≤ 512): sticker text and edges are visibly crisper at 128 and
        64 px. At 32 px the box turned dark sticker edges near-white (the
        transparent white bled in, 178/255 against an alpha-weighted
        reference of 32); C1 gives 75–100 there with a faint teal tint
        (per-channel sharpening next to red print). Tire color and normal
        maps change slightly.
      - **Owner eye check (2026-12-06): accepted.** Raw captures pruned to
        summaries; the frozen artifact map (`out/m7r/ddc/artifacts.json`) is
        the C1 map.
    - **Cook cost** (Release, same machine, interleaved): Porsche 930
      5.0–5.2 → 5.4–5.5 s (42 → 45–46 CPU-s), same 1.9 GB peak; 4K color
      texture +0.04 s, 4K normal +0.04 s.
    - **C2 decision (owner, 2026-12-06):** normal-variance → roughness on by
      default for every material, with a per-material (or per-texture)
      opt-out and a strength setting. It follows C1's acceptance, with
      before/after captures of the 930 at distance.
    - **Deferred:** wrap-aware edges from the material's sampler (mips mirror
      at edges today); a level-synchronous builder across a wave's views.
  - **M7.9.2f result (2026-12-06), C2 normal variance → roughness (feature
    tier; failed the ground-truth check, landed off by default):**
    - **Behaviour** (`TextureRoughnessVariance.cpp`, `GltfRoughnessVariance.cpp`):
      - Each roughness mip level k ≥ 1 gets α'² = min(1, α² + strength · 2/κ),
        with κ = (3r − r³)/(1 − r²) the vMF fit. r is the length of the mean
        unit normal (scaled by the material's normalScale) over the texel's
        UV extent, from an area-weighted resample chain at the roughness
        level sizes. A 1-2-1 tent smooths the added variance per level. Level
        0 is unchanged.
      - Per lobe (base: MetallicRoughness + Normal; clearcoat:
        ClearcoatRoughness + ClearcoatNormal), MetallicRoughness workflow only.
        With a roughness map the view pairs it with the normal image
        (`paired_normal`); without one a roughness view is generated from the
        normal (`generated_from_normal`, R = B = A = 1). The lobe's roughness
        factor is baked into the view (quantized to 1/255) and set to 1, and
        the material content hash is recomputed. Differing UVs skip the lobe
        (`GLTF_SPECULAR_AA_UV_MISMATCH`).
      - Texture settings gain a `roughness_from_normal` block (data, full
        chain, opaque views only). It enters the canonical JSON only when used,
        so other views keep their keys. Identical views after the cook are
        merged (factors that quantize alike).
      - Model setting `specular_antialiasing`: `enabled`, `strength` (0–4) and
        per-material `materials: {guid: {enabled, strength}}` overrides. The
        asset browser's model settings show it, with the selected material's
        override (`SpecularAntialiasingEditor.cpp`). Apply and reimport needed.
      - `kTextureCodecVersion` 20261208.
    - **Ground-truth check.** The C1 textures were rendered at 15360×8640 and
      averaged to 4K in linear light, so the sampler reads two levels finer.
      That reference was compared with C1 and C2 at 4K on 8×8-pixel block
      means where C2 changes the image (linear error):

      | Scene | C1 | C2 (strength 1) | C2 closer | C2 (strength 0.25) |
      |---|---|---|---|---|
      | 930 hood, 6 m | 0.00081 | 0.00120 | 15% | 0.00101 (C1 0.00069) |
      | PC1 Alfa ×16 | 0.00370 | 0.00417 | 33% | 0.00504 (C1 0.00464) |
      | PC1 911 ×16 | 0.00128 | 0.00150 | 20% | 0.00071 (C1 0.00070) |
      | PC3 nolight | 0.00034 | 0.00097 | 25% | 0.00078 (C1 0.00037) |

      (The strength-0.25 run covers fewer changed blocks, so it has its own C1
      column.)
      - C2 is further from the truth on every scene, at both strengths. On
        the 930 the clearcoat normal map is sparse specks (median tilt 0.3°,
        99th percentile 21°). C2 turns them into rough dots that read as
        blotches on the hood. The supersampled reference shows a smooth hood,
        as C1 does. A single widened lobe misrepresents a sparse, heavy-tailed
        normal distribution under this mostly smooth lighting.
      - Not measured: temporal shimmer under camera motion, C2's other
        purpose. Revisit with M9's TAA and a motion test.
    - **Re-check after M7-VB16K (2026-12-14): the result holds.** The 16K
      references above came from the G-buffer path before the 4 GiB alias-heap
      cap, so they may have been corrupted. Re-run on `4a9d2b4`, Release,
      same fixtures, route (`--opaque-path gbuffer`, pinned M7R route,
      anisotropy 1) and metric. C2 is opted in per model through a cook
      metadata override (`specular_antialiasing: {enabled, strength}`).
      - The 4K C1, C2 and C2-0.25 captures are byte-identical to the
        2026-12-06 ones (`m7c-792f-base-*`, `m7c-792f-*`, `m7c-792f-s025-*`).
        Only the references changed.
      - The new references are deterministic: two runs per scene gave the
        same hash (930 `52a8f19a`, Alfa `d95eb0b7`, 911 `d10ed740`, PC3
        `9d6eebe1`). All four differ from the 2026-12-06 references
        (`a2098e00`, `ca8fd4e2`, `d7756734`, `d0203ad3`).

      | Scene | C1 | C2 (strength 1) | C2 closer | C2 (strength 0.25) |
      |---|---|---|---|---|
      | 930 hood, 6 m | 0.00081 (was 0.00081) | 0.00119 (0.00120) | 15% (15%) | 0.00103 (0.00101), C1 0.00071 (0.00069) |
      | PC1 Alfa ×16 | 0.00367 (0.00370) | 0.00421 (0.00417) | 32% (33%) | 0.00505 (0.00504), C1 0.00460 (0.00464) |
      | PC1 911 ×16 | 0.00126 (0.00128) | 0.00148 (0.00150) | 18% (20%) | 0.00071 (0.00071), C1 0.00070 (0.00070) |
      | PC3 nolight | 0.00026 (0.00034) | 0.00098 (0.00097) | 10% (25%) | 0.00072 (0.00078), C1 0.00027 (0.00037) |

      - C2 is still further from the truth on every scene at both strengths.
        PC3 moved most: C1 is now closer to the reference, and C2's share of
        closer blocks fell from 25% to 10%. The other scenes moved by at most
        2 points or 0.00004.
      - The visibility path (now the product default) gives the same figures
        to within 0.00003 and 0.4 points. Its references are also
        deterministic.
      - The owner decision below (off by default) stands.
    - **Owner decision (2026-12-06):** land it off by default, turned on per
      model or material. With it off the cook is byte-identical in the image:
      `m7c-792f-off` / `-owner` / `-930` match the C1 captures on all 14 views,
      with zero validation messages.
    - **Cost when enabled:** generated views add memory. With the Alfa
      enabled: 76 → 141 views, texture payload 20.7 → 34.7 MB. Cook time
      changes are within noise.
    - **Tests:** `TextureProductTests` "roughness variance follows normal
      spread" (settings validation, generated flat/checker, strength and
      scale 0, paired 4×4 against an 8×8 normal, missing paired normal).
      `GltfModelImporterTests`: default off, model and per-material
      enablement, opt-out and opt-in, strength, identical-view merge, and the
      UV-mismatch and clearcoat plans. Debug and Release 126/126.
    - **Risks if enabled:** runtime `MaterialInstance::setRoughness` multiplies
      the baked texture, which has a factor of 1. `MaterialDiagnosticsPanel`
      shows the compiled factor (1.0). Specular-glossiness is not handled.
      Sparse normal detail gives blotches (above).
    - **Not taken:** C3 (roughness in α² space); it is not pursued without
      a ground-truth gain to show.

- **2026-12-05 — Directional shadow narrow-penumbra filter and slope-bounded
  receiver plane (owner report, feature tier).**
  - **Owner report:** soft directional shadows close to the camera look stepped,
    as if softened from a low-resolution map, despite 4096² cascades.
  - **Diagnosis** (debug views `shadow-penumbra` and `shadow-texel-density`,
    `c4b8a67`): at close range a cascade-0 texel spans about 8 screen pixels.
    Where the physical penumbra is under about two texels, the hard filter (a
    3×3 tent of bilinear comparisons) is piecewise linear on the shadow texel
    grid. Its slope breaks at every texel boundary reproduce the shadow map's
    staircase. Separately, the fixed 2-texel receiver-plane clamp stopped
    following sloped receivers a few texels out, so a 48-texel blocker search
    counted the receiver as its own blocker. Every lit pixel then ran the hard
    filter, and outer-penumbra widths were underestimated.
  - **Change** (`shadow_filter.glsl`, `directional_shadow.glsl`; models and
    tests in `ShadowFiltering.h` and `DirectionalShadowTests`):
    - The receiver-plane clamp is now a slope: the configured texels of depth
      per texel of tap distance, at least one texel's worth. It applies to the
      blocker search and the filter taps. The setting keeps its value (2.0).
    - Hard and narrow penumbrae use B-spline-weighted comparisons over every
      texel of the kernel's footprint (C2, deterministic, `textureGather`, at
      most 4×4 gathers). The scale is √2 texels at the hard limit (the old
      tent's spread). Above that it matches the stochastic disk's per-axis
      variance, r²/4 + 1/6 = s²/3. The disk takes over between penumbra radii
      1.5 and 2 texels. The disk path is unchanged above 2.
    - The blocker search is shared by production and the diagnostic view.
    - Directional only (deferred, complex forward, probe capture). Spot and
      point keep the tent hard filter and the fixed clamp.
  - **Coverage gap closed:** the frozen set never exercises magnified shadow
    texels (below). `assets/m7-shadow-closeup-manifest.v1.json`
    (`m7_directional_shadow_closeup_v1`) frames the M5 contact shadow from
    0.4 m. With `--shadow-directional-source-diameter 0.12` the old filter
    shows texel steps; the new one is smooth.
  - **Verification:**
    - Debug 126/126 (two new tests: slope allowance against the old
      self-blocking case; B-spline continuity, the hand-off variance match and
      the 4×4 gather bound).
    - Vulkan validation with synchronization checks is clean on the close-up,
      the M5 contact fixture and the forward spot fixture. Frozen-set capture
      with validation: 0 messages.
    - Frozen set against a `c4b8a67` Release baseline: every fixture is
      byte-identical (F4-woit within its ordering class). F5-hetero's
      shadow-visibility view is byte-identical at native 4K: its narrow
      penumbrae are all fully lit or fully shadowed.
  - **Timing:** five-process protocol (`out/m9/timing/shadow-narrow-penumbra`,
    quiet preflight, A = `c4b8a67`):

    | Route | GPU frame B−A | Notable pass |
    |---|---|---|
    | T-F1-all | −0.080 ms (−10.7%), 5/5 | `forward.opaque` −0.071 ms (−44%) |
    | T-F7-stack | −0.071 ms (−4.2%), 5/5 | `forward.opaque` −0.064 ms (−16%) |
    | T-F5-hetero | +0.003 ms (+0.4%), 2/5 | `lighting.deferred` +0.002 ms |
    | T-F6-probecap | −0.046 ms (−4.3%), 5/5 | `forward.opaque` −0.036 ms (−11%) |

    - Forward savings come from lit pixels no longer filtering their own false
      blockers; their output was already exactly 1.
    - CPU frame time is neutral to −1.8%. Memory and allocations are
      unchanged.
    - Close-up at native 4K, three interleaved pairs per sun size:
      `lighting.deferred` median 0.170 ms on both sides at 0.12° and 0.535°.
  - **Remaining:**
    - Spot and point lights: same hard filter and fixed clamp (the owner sees
      stepping there too). The spot wide filter also still uses single
      nearest-texel comparisons.
    - Resolution remains the limit for detail: cascade-0 texels are about
      2–6 mm, so outlines still waver at texel scale. Tighter cascade fitting
      or M8 virtual shadow maps address that.
    - The per-pixel rotation noise is static (no temporal variation).

- **2026-12-06 — Spot and point narrow-penumbra filter, blocker-search floor,
  and point-shadow winding (owner report, feature tier).**
  - **Owner report:** spot and point lights also step in some cases.
  - **Change 1, filters** (`spot_shadow.glsl`, `point_shadow.glsl`,
    `shadow_filter.glsl`; models and a test in `ShadowFiltering.h` and
    `DirectionalShadowTests`):
    - Spot and point get the directional treatment: the slope-bounded
      receiver plane in every search and filter tap, and the B-spline filter
      below two texels with the same disk hand-off.
    - Spot: the filter reads the light's atlas tile only (blocks crossing the
      tile edge repeat its edge texels). The wide disk now uses bilinear
      comparisons, like the directional and point disks, instead of single
      nearest-texel comparisons (the grain in wide spot penumbrae).
    - Point: the filter works in texels of the cube face the receiver
      selects. The hand-off is decided in face texels
      (`receiverDistance / majorDistance` per angular texel).
    - Point, cube-face edges: across an edge the neighbouring face's texels
      are not on this face's grid. Where the B-spline footprint would come
      within half a texel of the edge, narrow penumbrae use a 12-tap disk of
      seamless bilinear comparisons at the matched spread instead, ramped in
      over one texel. Three cheaper variants were rejected:
      - reading off-face blocks per texel: an occupancy loss in every
        main-view shader, even T-F1 with no local lights (`forward.opaque`
        +118%);
      - truncating the kernel at the face edge: visible bands along every
        cube seam;
      - a fixed four-tap bilinear kernel: support too narrow, so the texel
        grid shows as a staircase.
      The edge fallback shares the wide disk's loop (a second loop cost
      occupancy). The bilinear comparison's plane allowance is one scalar per
      tap (tap distance plus a texel), not per corner.
    - **Blocker-search floor, all owners:** the search never covers less than
      4.75 texels (the widest narrow-filter footprint plus a texel). A small
      light's physical search can be under one texel (1 cm emitter 5 m away on
      a 512 cube: 0.25 texels). A search that finds nothing returns fully lit,
      but the filter beside it reaches blocker texels, so the penumbra was cut
      off along the shadow texel grid in a hard staircase. This was the main
      local-light stepping.
  - **Change 2, point-shadow winding** (`VulkanPointShadowPools.cpp`): cube
    faces keep the sampling orientation (no y flip), which mirrors them
    relative to the spot and main views. With the same clockwise front face
    the point pass culled light-facing triangles, so closed meshes shadowed
    only through their back faces and single-sided casters cast no point
    shadow at all. Front face is now counter-clockwise. The F5-point frozen
    fixture's accepted reference had no triangle shadows; it now has them.
  - **Coverage:** `m7-shadow-closeup-manifest.v1.json` gains
    `m7_spot_shadow_closeup_v1` and `m7_point_shadow_closeup_v1`: the M5
    contact caster's slanted edge from a 1 cm spot or point light 5 m away,
    seen from 0.4 m (point face texels about 2 cm, about 60 screen pixels at
    1080p).
  - **Verification:**
    - Debug and Release 126/126 (a new `DirectionalShadowTests` case: the
      search floor covers the narrow footprint and the local plan reports
      it). Shader ownership now requires
      the B-spline filter in every main-view shader.
    - Synchronization validation clean on the three close-ups; frozen-set
      captures 0 validation messages.
    - Close-ups (shadow-visibility view, baseline with only the winding fix
      against the full change): point at 1 cm and 5 cm emitters goes from a
      texel staircase to a smooth ramp; spot at 5 cm from grainy to smooth. A
      seam case (point light at [3.6, 0, 4], the edge crossing the +X/-Z face
      edge) is smooth across the seam, with light disk grain beside it before
      temporal AA.
    - Frozen set, final-sdr: filters alone change only F5-point (1.49% of
      pixels, max 35/255, penumbra edges) and F5-hetero (0.14%, max 9).
      Winding alone changes only F5-point (9.5%: the missing triangle
      shadows) and F5-hetero (0.03%, max 7e-5 scene-linear). Every other
      fixture is byte-identical (F4-woit within its ordering class).
    - `TaskSystemTests` fails intermittently in Debug (line 208, an ordering
      check; repeated runs reproduce it). Pre-existing, untouched here.
  - **Timing** (feature admission, five processes per side, quiet;
    `out/m9/timing/local-shadow-filter-final`; A = 25f4556, B = this change
    including the winding fix, which measured as free):
    - GPU frame: T-F1 +0.007 ms (+1.2%); T-F7 +0.005 ms (+0.3%); T-F5-hetero
      +0.051 ms (+7.1%, `lighting.deferred` +0.049); T-F6-probecap +0.021 ms
      (+2.2%); T-PC3-point-r10 +0.185 ms (+7.9%: `lighting.deferred` +0.088,
      sorted transparency +0.056, opaque forward +0.023). Shadow-map passes
      are unchanged.
    - The cost is point filtering. The spot change measured as free. Of
      PC3's +0.185, about 0.09 ms is the cube-face-edge handling: truncating
      at the edge measured +0.094 but banded along every seam.
    - First full run, rejected: with the per-texel off-face branch, every
      main-view shader lost occupancy (T-F1 +0.119 ms, T-F7 +0.092,
      PC3 +0.354).
  - **Remaining:**
    - Point shadow detail is bounded by cube resolution (512 at high: 2 cm
      texels at 5 m), so the hard-limit ramp is several centimetres wide up
      close. Higher tiers or virtual shadow maps address that.
    - The per-pixel rotation noise remains static.
  - **Accepted by the owner 2026-12-06**, with the seam-clean edge handling
    at +0.185 ms on PC3. The shadow series' raw evidence (`out/shadow-diag`,
    the `local-*` and `shadowfilter-*` captures, the `local-shadow-filter*`,
    `probe-*` and `shadow-narrow-penumbra` timing runs) is pruned to
    summaries.
- **2026-12-06 — Shadow debug views for every shadowed light, deferred and
  forward.** The owner still saw stepping on a wall under a warm local light.
  Both shadow debug views showed it flat grey: the views covered only the
  first directional light on deferred receivers, and forward materials wrote a
  neutral grey. So the views said nothing about that wall.
  - **Change (diagnostic only):**
    - New `assets/shaders/include/shadow_diagnostics.glsl`, included by the
      deferred lighting body and the forward complex-material body.
    - Each pixel shows the shadowed light giving it the most unshadowed direct
      light (luminance × N·L): directional, spot or point.
    - Spot and point diagnostics repeat their production receiver setup and
      blocker search without the filter (keep them in step).
    - Texel density now uses the screen-to-texel Jacobian's smallest singular
      value: screen pixels per texel along the most magnified axis, so grazing
      receivers count. Point uses the texels of the cube face the receiver
      selects; spot uses atlas texels.
    - Penumbra is reported in the texels each filter works in (point: face
      texels). Colours are unchanged; black now also means no shadowed light
      reaches the surface.
    - Forward materials get texel density only; the penumbra view writes
      dark grey there (`IRIDIUM_SHADOW_DIAGNOSTIC_DENSITY_ONLY`). With the
      blocker searches inlined into the forward shaders, PC3 measured
      +0.10 ms GPU with the view off: forward opaque +0.026 and sorted
      transparency +0.08, deferred unchanged.
  - **Verification:**
    - Release 126/126.
    - Matched timing pair against 4d856e6 (`out/m7r/timing/diag-views-pair`,
      final variant `diag-views-pair2`), GPU median: T-F1-all −0.004 ms,
      T-F5-hetero within noise, T-PC3-point-r10 +0.006 ms, with forward
      passes within ±0.005 ms.
    - Sync validation is clean on the spot, point and heterogeneous fixtures
      in both views.
    - Frozen set against `local-b2`: 22 of 24 byte-identical. The two that
      differ are F4-woit (order-dependent output); its baseline image was
      pruned, so the envelope check could not run.
  - **Findings:**
    - Point close-up: one cube-face texel (512 tier) spans over 32 screen
      pixels at 1080p. The penumbra is at most one texel, so the B-spline
      filter is in use.
    - Spot close-up: about 8–16 pixels per atlas texel.
    - At that magnification the shadow map's stored silhouette staircase is
      what shows. The filter cannot recover sub-texel outline detail.
  - **Owner check and decision (2026-12-06):**
    - In the standard start level (Alfa Romeo under the default directional
      light), Shadow Texel Density reads red or magenta almost everywhere:
      over 16 screen pixels per texel. The stepping shows at every viewing
      distance.
    - The owner concludes this is a conventional-map resolution limit and
      that virtual shadow maps are the raster answer. No further work on the
      stepping in conventional maps. It is taken up when M7.8 VSM resumes in
      the planned order (after M7.9–M7.12, M9c and M8). Ray-traced shadows
      remain an M10 option.
    - The debug views stay as the tool for judging VSM page resolution.

- **2026-12-06 — M7.9.3 design: progressive, budgeted texture publication (lead).**
  - **Today** (audit of `f308479`):
    - A model publishes in one call (`AssetManager::replaceSelfContainedModelFromCookedProduct`):
      geometry arena, every texture and every material. Large models go as the only
      upload of a tick, capped at 1 GiB. There is no time budget.
    - Last-known-good is the whole previous `ModelAsset`. Child keys (MTR1) exist in
      the cooked parent, but preparation decodes every child, and no texture handle
      is shared across revisions. A texture-only edit re-uploads every texture.
    - No scene demand signal reaches publication: `touch` is called only by the asset
      viewer. CPU frustum visibility per GPU-scene primitive exists
      (`GpuSceneVisibility.cpp`), as does LOD error projection.
    - Materials bind textures by bindless slot (`textureIndices` = `TextureHandle`
      index). A slot's descriptor can be rewritten in place (`freeTexture` already
      does this), and velocity history is per instance (`GpuScenePublisher.cpp`,
      `PreviousTransformCache`).
  - **Decisions:**
    - **Textures first; geometry stays atomic for now.** Textures are about two
      thirds of the car models' upload bytes. Geometry needs a culler rule change
      (resident LOD levels must share buffers inside a bin) before a coarser-LOD or
      bounds-proxy fallback can work. That is decided in 3e with measurements.
    - **Mip-progressive textures replace semantic fallbacks.**
      - A texture's image is allocated at full size.
      - Its mip tail (levels of 128 px and below, a few KiB in BC7) uploads with
        the model's atomic step.
      - Finer levels upload coarse to fine within the tick budget. Each arrival
        rewrites the slot's descriptor to a view whose base level is the finest
        resident level.
      - Material records, slot indices and shaders do not change. A missing level
        shows a blurrier version of the right texture, not a flat colour; a white
        "fallback" would light an emissive-factor-1 material.
      - The existing semantic fallbacks stay for unused slots and failed children.
    - **Per-child last-known-good; a parent revision is never mixed.**
      - Resident textures are cached by (child CookKey, sampler) with reference
        counts, so a new revision reuses every unchanged child without upload.
      - The new revision's other children stage in the background, fully uploaded
        but not displayed, while the previous revision stays on screen.
      - The swap (geometry, materials, references) happens when they are ready.
      - A first publication has no previous revision. It appears at once with mip
        tails and streams the rest.
    - **Budgets:** bytes and CPU recording time per tick. Defaults are set from
      measurement: start at 64 MiB and 1 ms, with telemetry.
      - Uploads stay on the async transfer lane.
      - The atomic geometry step and the oversized path keep their current rule.
    - **Demand order:**
      1. Levels needed by visible primitives (CPU frustum visibility). A
         primitive's required level is estimated from its projected size and the
         texture size.
      2. Then the remaining levels of visible textures.
      3. Then everything else.
      - No eviction in M7.9.3: VRAM is committed at allocation. Memory savings
        need eviction plus feedback and are a later item.
    - **Identity:** the frozen fixtures keep the synchronous full load.
      - A qualification option, `--progressive-publication`, routes them through
        the new path and drains it before capturing. Those captures must be
        byte-identical, since slots and final views are the same.
      - Mid-stream captures are for eye checks only.
  - **Slices:**
    - **3a, RHI/Vulkan level uploads (refactor tier):**
      - A texture can be created with only its coarser levels uploaded, then
        receive further level ranges.
      - The slot follows the finest resident level, with per-subresource layouts,
        queue-family ownership per level range, and deferred view retirement.
      - Backend tests; the full-upload path is unchanged.
    - **3b, texture child cache (refactor tier):** AssetManager keeps resident
      textures by (child CookKey, sampler) with reference counts. Revisions reuse
      unchanged children. Byte-identical captures, plus a test that a
      texture-only revision uploads one texture.
    - **3c, progressive first publication:** tails in the atomic step, level
      streaming under the byte and time budget, demand order, telemetry, and the
      `--progressive-publication` identity route. Editor and hot reload use it.
    - **3d, staged revisions:** new children upload hidden, then the atomic swap.
      Edit-case upload bytes are measured for M7.9.4. M9 contract 3: a test that
      a revision swap keeps `previousWorld`, and TF-teleport and TF-disocclude
      unchanged.
    - **3e, geometry decision:** measure geometry bytes and time per model, then
      choose: keep it atomic, split by LOD level with coarse levels first (needs
      the shared-buffer rule changed), or a bounds proxy for unpublished models.
  - **3a result (2026-12-07), RHI/Vulkan level uploads (refactor tier):**
    - **RHI** (`IRenderBackend.h`):
      - `allocateTextureLevels(desc, firstResidentLevel, bytes)` uploads levels
        [first, mipLevels) of a full-size image.
      - `uploadTextureLevels(handle, firstLevel, bytes)` adds the finer range
        [firstLevel, current first).
      - Both apply to 2D, single-layer images with more than one level
        (`progressiveTextureTopology`); the byte count comes from
        `textureLevelRangeDataSize`.
    - **Vulkan:**
      - `VulkanUploadContext::enqueueImageLevelUpload` transitions, copies and
        releases only that level range. The range has never been written, so
        the transfer lane may take it while coarser levels are sampled. The
        legacy blocking mode is covered.
      - The registry keeps a `residentView` over the resident levels, and
        material slots and editor previews sample `sampledView()`.
      - A level upload records a pending switch:
        - `beginFrame` seals pending switches before `submitAsync`;
        - after `recordFrameAcquires`, the frame moves the slot to the new
          view, retires the old view, and releases a stale editor descriptor.
        - A mid-frame switch would let that frame sample levels it has not
          acquired.
      - `freeTexture` drops pending switches.
      - `allocateTexture` is factored into `createTexturePayload` and
        `registerTexture` with the same calls in the same order.
    - **Tests:** `VulkanBackendFrameTests` "Progressive texture levels":
      - range sizes;
      - an allocation at level 4, then levels 2–3 and 0–1;
      - the editor preview, drawn each frame, keeps its descriptor until the
        acquiring frame, then gets a new one;
      - invalid ranges are rejected;
      - a texture freed with levels pending;
      - a full range;
      - zero validation messages, with synchronization validation on.
      - Negative control: sampling the full view gives
        `VUID-vkCmdDraw-None-09600`, so the test catches sampling of levels
        that are not resident.
      - Debug and Release 126/126.
    - **Identity:**
      - `m7c-793a` against `m7c-792f-off`: 12 of 12 frozen captures
        byte-identical.
      - `m7c-793a-owner`: the five owner cases have the same hashes, with
        validation on and zero messages.
      - (Includes the `AssetBrowserPanel` split, 344c210.)
    - **Timing pair (with 3b, owner-approved 2026-12-07):** `m7c-793ab`,
      f308479 against d1f86fa, A,B,B,A, 10,000 frames:

      | Route | GPU median | Non-wait CPU median |
      |---|---|---|
      | T-F1-all | 0.6658 → 0.6661 ms | 0.3649 → 0.3626 ms |
      | T-PC3-nolight | 1.1830 → 1.1796 ms | 0.6721 → 0.6646 ms |

      Neutral. In the PC3 pair the full CPU median moved from 3.3 to 1.2 ms
      between runs 1 and 2 on both sides: a machine-state shift in present
      wait, not the change. Runs 3 and 4 match at 1.141 and 1.143 ms GPU.
  - **3b result (2026-12-07), texture child cache (refactor tier):**
    - `AssetManager` keeps cooked-model textures by (texture view key,
      sampler), with reference counts. The view key hashes the texture GUID,
      manifest and payload, so it identifies content.
      - A model load takes a reference per distinct (view, sampler) it binds.
      - `replaceSelfContainedModelFromCookedProduct` loads the new revision
        first, then releases the old one. Unchanged views therefore survive
        the swap without an upload.
      - The per-model 1×1 fallbacks stay per model.
      - Allocation order within a load is unchanged.
    - **Test:** `AssetManagerTextureSharingTests`, with the device-free backend.
      That backend's geometry arena now returns one handle per range, so
      models load against it.
      - Same content under a new cook key: only the 3 fallbacks are
        allocated.
      - One view's payload changed: 3 fallbacks plus 1 view are allocated,
        and the old view is freed.
      - Teardown frees everything exactly once.
    - **Identity:** `m7c-793b` is 12 of 12 byte-identical against
      `m7c-792f-off`; the owner-case hashes are unchanged, with zero
      validation messages. Debug and Release 127/127.
    - **Still whole-model:** the preparation service's upload estimate (used
      for budget admission) still counts every texture. 3c/3d replace it with
      the bytes actually uploaded.
  - **3c result (2026-12-07), progressive first publication:**
    - **AssetManager:**
      - `setProgressiveTexturePublication(enabled, tailMaxDimension = 128)`.
        When enabled, a model's first publication allocates each
        progressive-topology texture with `allocateTextureLevels`, uploading
        only its tail (the finest level no larger than 128 px, and every
        coarser one). A copy of the finer levels' bytes goes into a stream.
      - `streamTextureLevels(budget)` uploads one level at a time, always the
        coarsest pending level across all streams (oldest first among
        equals), until the byte or CPU-time budget is reached. At least one
        level goes per call, so a level larger than the byte budget still
        progresses. Each stream's copy shrinks as levels go.
      - A failed level upload drops that stream; the texture keeps its
        resident levels.
      - Releasing the last reference to a texture drops its stream.
      - Shared textures (3b) are shared while streaming, too.
      - `replaceSelfContainedModelFromCookedProduct` still uploads a new
        revision's new textures in full: a revision is never shown with its
        own children streaming. Staged revisions are 3d. An unchanged child
        that is still streaming from its first publication keeps streaming.
    - **App:**
      - `AppRenderRouting` gains `progressiveTexturePublication` (default on),
        `textureStreamBudgetBytes` (64 MiB) and
        `textureStreamBudgetMilliseconds` (1 ms). The editor and runtime use
        progressive publication; tools without a streaming tick do not
        enable it.
      - `AssetIntegration::tickRuntime` streams after the runtime tick, so a
        model published this frame starts streaming in the same frame. It
        records `cpu.asset_runtime.texture_stream` and the
        `asset.texture_stream.{bytes,levels,completed,failed,pending,pending_bytes}`
        counters.
      - Uploads recorded during the tick are sealed and applied at this
        frame's `beginFrame` (3a), before any of its draws.
    - **Qualification:**
      - The harness keeps the full load unless `--progressive-publication` is
        given. `--texture-stream-budget-mib` and `--texture-stream-budget-us`
        set the budgets, and the run report's quality settings record them
        (only when on, so full-load metadata is unchanged).
      - With `--progressive-publication`, the harness prints
        `IRIDIUM_TEXTURE_STREAMING {"drained_frame", "captures_with_pending"}`.
        An identity capture is valid only with `captures_with_pending` 0.
    - **Tests:**
      - `AssetManagerTextureSharingTests` "Progressive publication streams
        every level":
        - The fixture's views are 1×1, so the test re-encodes them as 64×32
          chains.
        - With a 1-texel tail and a 1-byte budget, each tick uploads exactly
          one level, coarse to fine across textures.
        - The total bytes equal a full load's, and no texture is
          reallocated.
        - A manager destroyed mid-stream frees every texture.
      - `ApplicationCliParityTests`: the three options (112 total, 53
        qualification).
      - Debug and Release 127/127. The TaskSystemTests flake appeared once in
        Debug and passed on rerun.
    - **Identity:**
      - `m7c-793c-prog` (`--progressive-publication`, validation on): 12 of
        12 frozen captures byte-identical against `m7c-792f-off`, zero
        validation messages.
      - Streams drained by application frame 2 (F1, F2, F3, F6, F7) or 0
        (F4, F5, nothing to stream); the capture is at frame 16.
      - `m7c-793c-prog-owner`: the five owner-case hashes are unchanged
        (66addd46, 3ed10b5f, f7bb7019, 55b2a119, a6107ea6), with zero
        validation messages.
        - PC3-nolight drained at frame 15 under the 1 ms budget, just ahead
          of the capture. The time budget, not bytes, sets how fast the two
          cars stream.
    - **Mid-stream eye check:** `m7c-793c-starved`
      (`--texture-stream-budget-mib 1 --texture-stream-budget-us 1`, one
      level per frame):
      - **PC3-nolight:** 3.25% of pixels differ from the drained image. The
        taillight interior and the floor signature are visibly softer: a
        coarser level of the same texture. No flat colour, black or wrong
        texture appears.
      - **PC1-911-n1-all:** byte-identical despite a pending stream; at that
        distance the missing levels are not sampled.
      - Zero validation messages.
      - Owner eye check pending.
    - **Deferred:**
      - Demand order (visible primitives' required levels first) is not in
        3c; streaming is coarse to fine only.
      - The preparation service's upload estimate still counts whole models
        (3d).
      - No timing run yet. The timing routes run with the harness default
        (full load), where the only new per-frame work is an empty
        `pendingTextureStreams()` check. The streaming tick's own CPU cost,
        and the budget defaults, are to be measured with 3d's edit-case run;
        admitting the defaults is the owner's call.
    - Accepted by the owner 2026-12-11 after the mid-stream eye check; pushed
      as `62e4410`.
  - **3d.1 result (2026-12-11), staged revisions:**
    - **AssetManager** (`AssetManagerStreaming.cpp`, new):
      - `stageSelfContainedModelRevision(artifact, product)` (shared
        pointers, kept until the swap):
        - A model that is not resident loads now (first publication, 3c).
        - Otherwise any staging revision of the model is cancelled. A
          revision equal to the resident one stops there.
        - Each distinct (texture view, sampler) the revision binds is either
          already shared (a reference is taken now, no upload) or pending.
        - With nothing pending, the model swaps now.
      - `streamTextures(budget)` (was `streamTextureLevels`) runs staged
        revisions first, oldest first:
        - a revision whose textures all went in an earlier tick swaps
          (`replaceResidentModel`: geometry, materials and fallbacks upload in
          that frame, all textures are shared hits), then drops its staging
          references;
        - otherwise its pending textures upload in full while the budget
          lasts.
        - Progressive levels follow, under the same byte and time budget.
          The first upload of a tick always goes.
      - `replaceSelfContainedModelFromCookedProduct` stays synchronous and
        cancels a staging revision of the same model.
      - Failures (an upload or a swap that throws) keep the resident revision,
        release the staging references, and are returned by
        `takeStagedRevisionFailures`.
      - The destructor releases staging references first.
      - `progressiveTextureTailLevel` (`TextureTypes.h`) is shared by the
        tail allocation and the estimate.
    - **Upload estimate:** `estimateModelUpload(product, tailMaxDimension)`
      gives geometry (vertices, indices, material records), texture and tail
      bytes.
      - Catalog publications enqueue the bytes their publishing tick
        uploads: geometry for a resident model, geometry plus tails (or all
        textures) for a first publication.
      - The editor's 1 GiB atomic cap and its oversized warning now apply to
        those bytes. `gpuResidentBytes` still counts everything.
      - The cooked-artifact hot reload is always a resident replacement, so
        its estimate and cap are its geometry.
    - **App:**
      - Both editor model publications (catalog preparation and the
        cooked-artifact hot reload) stage. The runtime publisher records the
        revision when it is staged; the scene sees it at the swap, through the
        cook-key change checks it already runs.
      - `tickRuntime` reports staging failures to the runtime service
        (ReadyWithError, last-known-good kept) and the log. It records
        `asset.revision_stage.{bytes,textures,swapped,failed,pending}`.
      - The harness drain check counts staging revisions.
    - **Tests:** `AssetManagerTextureSharingTests`:
      - "Staged revisions swap after their textures":
        - staging uploads nothing; one tick uploads the new views with the
          old revision resident; the next tick swaps and allocates only the
          3 fallbacks; old fallbacks and views are freed;
        - staged textures take the budget before progressive levels; a swap
          frees the old view's stream;
        - a newer revision frees a superseded one's uploaded texture;
        - staging the resident cook key cancels;
        - a re-keyed revision with the same content swaps at once;
        - a revision left staging is freed at teardown.
      - "Model upload estimate": a progressive load uploads exactly the
        estimated tails plus the fallbacks.
      - Debug and Release 127/127.
    - **Identity** (no frozen fixture publishes a revision):
      - `m7c-793d1` (`--progressive-publication`): 12 of 12 byte-identical
        against `m7c-792f-off`, zero validation messages.
      - `m7c-793d1-owner`: four owner hashes unchanged.
        - PC3-nolight was captured with streams pending
          (`captures_with_pending` 1) on a busier machine. The 1 ms budget
          had drained it by frame 15 in 3c, but not by frame 16 here.
        - Rerun with `--texture-stream-budget-us 1000000`, it drained at
          frame 3 and matched `a6107ea6`.
        - Identity routes therefore lift the time budget; the default
          budget's drain time depends on machine load.
  - **3d.2 result (2026-12-11), staged geometry and the edit-case
    measurement:**
    - **Harness:** scripted actions `revise_model` (staged) and
      `revise_model_synchronous` (`replaceSelfContainedModelFromCookedProduct`).
      - Revisions are built at prepare from the startup artifact. Event k gets
        a cook key derived from the base key and k, and new content in its
        first `count` texture views (first payload byte XORed, view key
        recomputed).
      - New hitch route H-revise (F1-all, `hitch-revise.v1.json`): one view
        and every view (76), synchronous then staged, 1,000 frames apart.
    - **First measurement** (3d.1 code, indicative): a staged revision moved
      the cost to its swap tick, 18.6 ms of `cpu.asset_runtime.texture_stream`
      for a one-view revision. Split with temporary timers:
      - geometry conversion (`makeRuntimeModelCpuData`) 9 to 10 ms;
      - geometry arena upload 2.8 ms (22.2 MB);
      - freeing the revision's cooked artifact and product, whose last
        references the swap held, 4.7 ms;
      - materials, fallbacks and the rest of the swap 1.7 ms.
    - **Changes:**
      - The geometry converts on a worker: `StagedGeometryJob`, a Normal task
        submitted when the revision is staged (inline without a task
        system).
      - After the textures, a tick applies the LOD residency floor and
        uploads the arena (`allocateModelArena`, split from
        `uploadArenaToGPU`) under the same budget (vertex plus arena index
        bytes; the first upload of a tick always goes).
      - The swap passes the prepared geometry through
        `replaceResidentModel` and `loadCompleteModelFromCookedProduct`
        (`PreparedModelGeometry`), which skip conversion and upload and take
        the arena.
      - A swapped or cancelled revision's artifact and product are released
        by a Background task (`CookedDataReleaseJob`).
      - A revision with no new textures now stages its geometry too, instead
        of swapping at once.
      - Discarding a revision frees its arena. Jobs still running are kept
        until done; the destructor waits for them.
      - `asset.revision_stage.geometries` counts geometry uploads.
      - Hot reload: the activity finishes at the swap (success), at a staging
        failure (failed), or when a newer revision supersedes it
        (cancelled), not when the revision is staged. Untested by an
        automated test: AssetIntegration has none. It needs an editor check.
    - **Edit-case measurement** (Release, native 4K, one process, indicative;
      median frame 2.99 ms):

      | event | event apply ms | worst frame ms (event + 3) |
      |---|---|---|
      | synchronous, one view | 17.46 | 23.08 |
      | staged, one view | 0.12 | 6.85 |
      | synchronous, 76 views | 18.94 | 23.69 |
      | staged, 76 views | 0.11 | 6.74 |

      - No other hitch within 80 frames of a staged event.
      - Bytes of a 76-view revision: 42.9 MB in the event frame when
        synchronous (`upload.bytes`, 29.0 ms frame). Staged, over four ticks:
        - textures 6.0 MB (1.0 ms) and 9.0 MB (1.7 ms), each starting under
          the 1 ms budget;
        - textures 5.6 MB plus the 22.2 MB arena (3.5 ms, 7.6 ms frame);
        - the swap (1.6 ms, 4.7 ms frame).
      - The arena is the largest single step, uploaded whole. That is the
        3e question.
    - **M9 contract 3:** GpuSceneTests "publisher keeps history across model
      revisions":
      - A moving instance whose model swaps revisions (new cook key, geometry
        and material handles, revisions) keeps its instance handle, its
        previous transform (last frame's), and a clear history-reset bit.
      - A swap while still keeps the history too.
    - **Tests:** `AssetManagerTextureSharingTests` revised for the geometry
      tick:
      - a revision's arena is allocated in its upload tick and the old one
        freed at the swap;
      - with a 1-byte budget: textures, then geometry, then the swap;
      - a superseded revision frees its arena;
      - every arena is freed at teardown.
      - `FakeRenderBackend` records arena allocations and frees.
      - `ScriptedChangesTests` parse the two new actions.
      - Debug and Release 127/127.
    - **Identity:**
      - `m7c-793d2` (`--progressive-publication`): 12 of 12 byte-identical
        against `m7c-792f-off`.
      - `m7c-793d2-owner` (time budget lifted): the five owner hashes are
        unchanged.
      - TF-teleport (measured 180, 188, 196) and TF-disocclude (79, 109)
        final-sdr: byte-identical with progressive publication off and on;
        both drained at frame 0.
  - **3e result (2026-12-11), geometry decision:**
    - **Measurement** (`IridiumInspectCookedModel <artifact> --upload-profile`,
      new; Release, conversion median of 7):

      | model | vertices | vertex MB | index MB | LOD chains | texture MB | conversion ms |
      |---|---|---|---|---|---|---|
      | alfa | 283,359 | 19.5 | 1.7 | 0 | 19.8 | 9.2 |
      | alfa-lod | 641,330 | 44.0 | 3.8 | 70 (4 levels) | 19.8 | 19.1 |
      | porsche911 | 372,038 | 25.5 | 3.7 | 0 | 22.7 | 15.2 |
      | porsche930 | 165,736 | 11.4 | 1.4 | 0 | 215.5 | 5.6 |

      - Vertices are 87 to 92% of geometry bytes (72-byte `Vertex`).
      - Default cooks have no LOD chains. In alfa-lod the coarsest level
        of every chain, plus unchained primitives, needs 1.1 MB of indices
        but references 14.0 MB of vertices, and LOD levels share one vertex
        stream: a coarse-first split would need a cooker vertex reorder and
        the culler's shared-buffer rule changed, for at most a third of
        the arena and only for LOD cooks.
      - A first publication (catalog preparation, the editor's model
        drop) still converted its geometry (5.6 to 19.1 ms) and uploaded
        its arena in the publishing frame.
    - **Decision:** geometry stays whole-model for visibility (no LOD
      split, no bounds proxy); its preparation and upload leave the frame.
      - A staged arena uploads in parts. The RHI gains
        `reserveGeometryArena` (buffers and handles, no upload) and
        `uploadGeometryArenaBytes(arena, stream, offset, bytes)`. Each part
        is one upload under the tick budget, at most
        `TextureStreamingBudget::geometryPartBytes` (4 MiB).
      - First publications stage too: geometry converts on a worker and
        uploads in parts, and with a full load the textures stage whole;
        then the model publishes in one tick, with its tails when
        progressive. `findCookedModel` finds it from then on; a mesh
        waiting on a Ready asset already retries each frame.
      - Rejected: the LOD split (above). Also rejected: a bounds proxy for
        the few frames before publication, a visible placeholder worse
        than a short delay.
      - Not pursued now: a compressed vertex format (72 bytes to about 32)
        would cut VRAM and upload by more than half for every model. That
        changes the vertex ABI and precision, so it needs its own ADR
        (M8 mesh-shader or visibility-buffer era).
    - **Vulkan:** `VulkanUploadContext::enqueueBufferRangeUpload` copies a
      never-written range on the transfer lane. The release and acquire
      cover that range only, so parts from different frames do not
      overlap. `allocateGeometryArena` is now `reserveGeometryArena` plus
      the same three whole-buffer uploads, in the same order.
    - **App:** the editor's single-frame estimate and 1 GiB cap are
      `ModelUploadEstimate::stagedAtomicBytes`, the larger of the
      publishing tick (materials, plus tails for a progressive first
      publication) and the largest whole texture.
      - Counter `asset.revision_stage.geometry_parts`.
      - A failed staged first publication reports ReadyWithError (the
        runtime service saw its publish succeed), not Failed. Mesh
        resolution treats both alike.
    - **Harness:** revise actions accept `count` 0 (same content, new cook
      key). New actions `publish_model` and `publish_model_synchronous`
      publish a copy of the startup model under a new asset GUID (not
      instanced). New route H-publish (`hitch-publish.v1.json`).
    - **Tests:**
      - `AssetManagerTextureSharingTests`:
        - arena parts add up to a synchronous load's bytes;
        - with a 1-byte budget, one part per tick;
        - a 64-byte part size spreads the arena over that many ticks and
          swaps after the last;
        - new "Staged first publication": full load and progressive, a
          superseding first publication, and a synchronous load that
          cancels one, all freeing everything.
      - `VulkanBackendFrameTests` "Geometry arena in parts": three vertex
        parts over three frames, the index streams, an out-of-range and a
        missing-stream rejection, an arena freed with parts pending, a
        whole arena alongside. Dedicated transfer queue, synchronization
        validation, zero messages.
      - `ScriptedChangesTests`: 16 actions; count 0 for revisions.
      - Debug and Release 127/127. The TaskSystemTests flake appeared once
        in Debug and passed on rerun.
    - **Identity:**
      - `m7c-793e` (default full load, validation): 22 of 24 frozen
        captures byte-identical to `m7c-793d2`. F4-woit is within its
        woit-order envelope (against `m7c-792c`).
      - `m7c-793e-owner`: all 33 owner-case hashes match `m7c-793d2-owner`,
        with zero validation messages.
      - `m7c-793e-revise-id`: F1-all with a staged zero-edit revision at
        measured frame 0 and a 4 MiB byte budget. The arena went as six
        4 MiB parts plus one index part on consecutive frames, swapped, and
        the capture at frame 50 is byte-identical to the same run without
        the event (scene and final-sdr). Synchronization validation, zero
        messages.
    - **Edit-case measurement** (Release, F1-all, one process each,
      indicative; median frame 0.73 ms in this machine state, against 2.99
      ms in the 3d.2 run):

      | event | event apply ms | worst frame within 80 frames |
      |---|---|---|
      | revision, 1 view, synchronous | 11.60 | 12.43 (event + 3) |
      | revision, 1 view, staged | 0.10 | 1.62 |
      | revision, 76 views, synchronous | 12.77 | 13.61 (event + 3) |
      | revision, 76 views, staged | 0.08 | 1.80 |
      | first publication, 76 views, synchronous | 12.44 | 18.40 (event + 3) |
      | first publication, 76 views, staged | 0.07 | 1.64 |
      | first publication, geometry only, synchronous | 11.26 | 12.02 (event + 3) |
      | first publication, geometry only, staged | 0.09 | 1.57 |

      - Staged frames: textures (9.4 and 11.3 MB, about 1 ms each), the
        22.2 MB arena (6 parts, 1.08 ms, here in one tick), then the swap
        or first publication (1.0 ms).
      - The arena tick and the swap tick now each fit the 1 ms budget's
        envelope. In a slower machine state the time budget spreads the
        parts over more ticks.
      - What remains in the swap tick (1.0 ms: materials, fallbacks, the
        model record) is the next candidate if a frame needs it.
    - Accepted by the owner 2026-12-11; pushed as `8e1e55a`.
  - **Timing pair for 3c to 3e (owner-approved 2026-12-11):** `m7c-793ce`,
    e375ee2 (before 3c) against 8e1e55a, A,B,B,A, 10,000 frames, harness
    default (full load):

    | Route | GPU median | Non-wait CPU median |
    |---|---|---|
    | T-F1-all | 0.8206 → 0.8218 ms | 0.3630 → 0.3676 ms |
    | T-PC3-nolight (`m7c-793ce-pc3-swapped`) | 1.3735 → 1.3731 ms | 0.6317 → 0.6296 ms |

    - Neutral. `cpu.asset_runtime.tick` is about 1 µs on both sides.
    - The first PC3 pair was confounded: both baseline runs were
      present-bound and both candidate runs fence-bound (0.632 against
      0.713 ms non-wait; forward recording and submit higher under the
      fence wait). The rerun with the sides swapped had all four runs in
      the same wait mode; its result is the one in the table.

- **2026-12-12 — M7.9.4a: edit-case matrix, tooling and the defects it found (lead).**
  - **Tools (harness only):**
    - `tools/m7r/Run-RecookMatrix.py`: copies a model's source folder from
      the local library to a scratch root outside the repository and cooks
      each edit case with `IridiumCookAsset --child-artifacts on` against
      one DDC that starts empty.
      - The rebuild set is measured exactly: the DDC entries each case
        writes, by artifact type.
      - It also records which parent sections changed against the cold
        cook.
      - Superseded edits are cold cooks stopped at 10–90% of the cold wall
        time, each against its own DDC, then the newest cook against the
        last cancelled DDC.
    - `IridiumCookAsset --cancel-after-ms N` reports the stage the stop
      landed in and the latency until the cook returned.
    - `tools/m7r/Run-PublishMatrix.ps1` and `Summarize-PublishWindows.py`:
      one engine process per publication case, with one scripted model
      event at measured frame 100 of 400, so the last 512 profiled frames
      hold the whole staging window.
  - **Cook matrix** (`m7c-794b`, Release, indicative wall times; entry
    counts, statuses and hashes exact). Written = model / texture / LOD
    entries:

    | Model | Case | Written | Parent sections changed | Wall s |
    |---|---|---|---|---:|
    | alfa-lod | cold | 1 / 76 / 113 | — | 2.5 |
    | alfa-lod | unchanged | 0 / 0 / 0 (receipt hit, parent hit) | — | 0.25 |
    | alfa-lod | material only | 1 / 0 / 0 (113 LOD reused) | MTL1 | 1.4 |
    | alfa-lod | one primitive | 1 / 0 / 1 (112 reused) | MDV1 | 1.6 |
    | alfa-lod | one texture | 1 / 1 / 0 (the image feeds 1 view) | MTR1 | 1.5 |
    | alfa-lod | geometry setting | 1 / 0 / 113 | MDI1, MDL1, MDM1, MDV1 | 1.8 |
    | alfa-lod | unchanged after restore | 0 / 0 / 0 (parent hit, same hash) | — | 0.8 |
    | porsche930 | cold | 1 / 26 / 0 | — | 5.7 |
    | porsche930 | unchanged | 0 / 0 / 0 | — | 0.15 |
    | porsche930 | material only | 1 / 0 / 0 | MTL1 | 1.2 |
    | porsche930 | policy only (glass thickness) | 1 / 0 / 0 | MDM1 | 1.2 |
    | porsche930 | one primitive | 1 / 0 / 0 (LODs off) | MDV1 | 1.2 |
    | porsche930 | one texture | 1 / 1 / 0 | MTR1 | 1.7 |
    | porsche930 | unchanged after restore | 0 / 0 / 0 | — | 0.5 |

    - Every case passes its expectation: material and policy edits rebuild
      no texture and no LOD; one primitive rebuilds only its own LOD entry;
      one texture rebuilds only the views it feeds.
    - The parent is still rewritten for every edit, and base geometry is
      re-converted inside it (about 0.4 s for the Alfa). Converting is
      cheaper than a DDC read of the same bytes (reading 113 cached LOD
      results costs 0.75 s), so geometry stays in the parent, as in 3e.
    - **Superseded:** every stop returns `cancelled`. Latency: Alfa
      3.6–27 ms in every stage. 930: 106–173 ms in the texture stage,
      bounded by one uninterruptible unit (a 4K PNG decode in WIC, about
      170 ms, or one BC7 strip job, about 90 ms); 41 ms elsewhere. The
      newest cook reuses the children the cancelled one stored (Alfa: 74
      of 76 views and all 113 LOD results), and its artifact hash equals
      the cold cook's.
  - **Defects found and fixed:**
    - **A superseded cook reported `failed`.** Texture and LOD stages stop
      by throwing, and `LocalDerivedDataCache::execute` turned any builder
      exception into `Failed` with `DDC_BUILD_EXCEPTION`. A builder
      exception under a stop request is now `Cancelled`, as
      `rebuildPreparedCook` already did. Test in `AssetCookerTests` (stop
      mid-build is cancelled; a throw without a stop still fails).
    - **Mip generation ignored stop requests.** A 930 stop waited up to
      488 ms while 4K mip chains of the next wave finished.
      `generateTextureMipChain` takes a stop token, checked per row band
      and per level, and throws; bytes are unchanged when no stop is
      requested. Worst 930 latency 488 → 173 ms. Test in
      `TextureProductTests`.
    - **The harness inflated event frames.** The `IRIDIUM_SCRIPTED_CHANGE`
      line was written with a flush inside the measured event frame. That
      write took up to 4.9 ms (profiled), which earlier runs attributed to
      the event. The lines now print at shutdown, and
      `cpu.qualification.scripted_changes` scopes the harness's own time.
      The M7.9.3 hitch measurements carry this artifact in some event
      frames (it appeared in about half of the runs here).
  - **Publication matrix** (`m7c-794-pub-b`, Release, native 4K, one
    process per case, indicative):

    | Case | Event apply ms | Median ms | Worst in window ms | Max tick ms | Max fence wait ms | Staged MB | Swap at |
    |---|---:|---:|---:|---:|---:|---:|---:|
    | alfa revision, 0 views, staged | 0.11 | 0.73 | 2.00 | 1.20 | 0.37 | 22.2 (arena only) | +12 |
    | alfa revision, 0 views, sync | 11.66 | 0.73 | 12.32 | — | 0.81 | — | +1 |
    | alfa revision, 1 view, staged | 0.10 | 0.73 | 1.94 | 1.19 | 0.39 | 22.2 | +11 |
    | alfa revision, 76 views, staged | 0.08 | 0.73 | 1.87 | 1.22 | 0.52 | 42.9 | +9 |
    | alfa revision, 76 views, sync | 13.36 | 0.73 | 14.10 | — | 1.72 | — | +1 |
    | alfa superseded (76 views, then 1 view 2 frames later) | 0.08 / 0.14 | 0.73 | 3.69 | 3.26 | 0.38 | 43.0 | +12 (one swap) |
    | alfa first publication, staged | 0.08 | 0.73 | 1.79 | 1.21 | 0.48 | 42.9 | +10 |
    | alfa first publication, sync | 13.57 | 0.73 | 14.28 | — | 1.67 | — | +1 |
    | 930 first publication, staged (240 MB, 3.7× the tick budget) | 0.05 | 1.29 | 5.90 | 3.08 | 3.43 | 239.4 | +12 |
    | 930 first publication, sync | 34.23 | 1.28 | 35.28 | — | 9.54 | — | +1 |
    | 930 revision, 26 views, staged | 0.05 | 1.29 | 5.92 | 2.85 | 3.30 | 239.4 | +12 |
    | 930 revision, 26 views, sync | 35.05 | 1.29 | 36.32 | — | 9.31 | — | +1 |
    | 930 revision, 1 view, staged | 0.06 | 1.29 | 2.89 | 1.20 | 2.21 | 35.8 | +5 |

    - The superseded case swaps once (the newest revision); the first
      revision's 29 MB staged before the second arrived and was freed.
    - "Swap at" counts frames; the Alfa geometry conversion (about 6 ms)
      runs on a worker while frames take 0.73 ms.
  - **Open, measured (next slices):**
    - **4b, unchanged geometry re-uploads.** A revision whose geometry is
      unchanged (material-only, texture-only) re-converts and re-uploads
      the whole arena: 22.2 MB for the Alfa (48 MB for alfa-lod) and twice
      the VRAM until the swap. Runtime conversion reads only MDM1, MDV1,
      MDI1 and MDL1 (not materials), and the container already stores a
      SHA-256 per section that the reader verifies. Proposal: a geometry
      identity from those four section checksums, the transparency
      execution mode, the LOD residency floor and the arena ABI. A
      revision with the resident identity keeps the resident arena
      handles. No extra hashing; refactor tier (byte-identical).
    - **4c, staged uploads stall the graphics queue.** Every frame's
      graphics submit waits on the transfer timeline for that tick's
      uploads, including staged (hidden) ones. The 930's 33.6 MB tick
      shows as a 3.3–3.4 ms fence wait (GPU render time stays 1.3–1.7 ms).
      Proposal: staged uploads are marked deferred; their acquires are
      recorded only once their transfer has completed (the graphics wait
      is then already satisfied), and a staged revision swaps only when
      its uploads are acquired (an RHI query). RHI and Vulkan change.
    - **4d, a 4K texture is one upload unit.** Staged textures upload
      whole: 22.4 MB per 4K BC7 view, a 1.2–3.1 ms tick against the 1 ms
      budget. Per-level parts (3a's level uploads) cut that to 16.8 MB for
      level 0; below that needs sub-level (row-band) copies. An 8K
      texture (67 MB at level 0) is not handled within budget; no local
      model has one.

- **2026-12-13 — M7.9.4b: unchanged geometry keeps the resident arena (lead).**
  - **What it does:** a material-only or texture-only revision no longer
    re-uploads the model's geometry or holds a second arena until the swap.
  - **Identity:**
    - `readCookedArtifact` keeps each section's recorded SHA-256, which it
      already verified (`CookSection::checksum`; empty for sections built in
      memory; the writer ignores it).
    - `AssetManager::geometryIdentityOf` is built from:
      - the artifact type and schema;
      - the manager's transparency execution mode and LOD residency floor;
      - the schema and checksum of the four sections
        `makeRuntimeModelCpuData` reads (MDM1, MDV1, MDI1, MDL1; MDL1 may
        be absent).
    - Materials (MTL1) and texture references (MTR1) are not part of it.
    - Without a recorded checksum the identity is empty and never matches.
  - **Use:**
    - A model loaded by `loadCompleteModelFromCookedProduct` records its
      identity (`ModelAsset::geometryIdentity`).
    - **Staged:** `stageSelfContainedModelRevision` marks a revision whose
      identity matches the resident model's. Its geometry still converts on
      the worker, because the new SubMesh records come from it, but it
      reserves and uploads nothing.
    - **Synchronous:** `replaceResidentModel` makes the same check.
    - On a match, the new model takes the resident arena handles
      (`PreparedModelGeometry::borrowedArena`). Neither a failed assignment
      nor the swap frees them.
    - If the resident changed before the swap, the revision uploads its own
      arena at the swap (correct, not hitch-free). In practice this cannot
      happen today: every replacement cancels a staged revision.
  - **Verification:**
    - New `AssetManagerTextureSharingTests` case "Unchanged geometry keeps
      the resident arena", using the fake backend. It covers:
      - staged and synchronous revisions keep the handles, with no
        allocation, upload part or free;
      - a differing MTL1 checksum still keeps the arena;
      - a differing MDV1 checksum stages a new arena and frees the old one;
      - an unknown identity never matches;
      - a synchronous revision supersedes one staged to keep the arena;
      - teardown frees every arena exactly once.
    - The existing staged tests now clear the checksums to keep exercising
      arena uploads in parts.
    - Debug and Release 127/127. Frozen-set cooks byte-identical.
  - **Captures (`m7c-794b-pub-a`, Release, native 4K, measured frame 300):**
    - The 0-view revision kept the arena, staged and synchronous. Both are
      byte-identical to a run that never revised (new matrix case
      `unrevised`, which captures before its event; new matrix option
      `-CaptureFrame`).
    - The 1-view and all-view revisions capture identically staged and
      synchronous.
  - **Uploads:**

    | Case | Staged MB before (4a) | Staged MB after | Arena parts after |
    |---|---:|---:|---:|
    | alfa revision, 0 views | 22.2 | 0 | 0 |
    | alfa revision, 1 view | 22.2 | < 0.1 (one small view) | 0 |
    | alfa revision, 76 views | 42.9 | 20.7 | 0 |
    | alfa superseded | 43.0 | 15.1 | 0 |
    | 930 revision, 1 view | 35.8 | 22.4 | 0 |
    | 930 revision, 26 views | 239.4 | 226.0 | 0 |

    - A synchronous 0-view revision uploads 0 bytes in its event frame
      (22.2 MB before).
    - Frame times are not compared. The machine ran present-bound (median
      2.6–3.0 ms for every Alfa case, the unrevised one included, against
      0.73 ms in `m7c-794-pub-b`), so millisecond deltas are not
      attributable.
  - **Deferred:** the synchronous path still converts geometry it keeps
    (about 6 ms for the Alfa on the event frame). Reusing the resident
    SubMesh records instead would need material re-resolution against the
    unchanged manifest. Staged revisions do this conversion on a worker.

- **2026-12-13 — M7.9.4c: staged uploads with deferred visibility (lead).**
  - **What it does:** no frame waits for the uploads of a revision it does
    not show yet. Before this, every frame's graphics submission waited on
    the transfer timeline for all uploads released that tick, hidden ones
    included. The 930's 33.6 MB tick showed as a 3.3 ms frame-fence wait
    (`m7c-794-pub-b`).
  - **RHI:** `beginDeferredUploads`/`endDeferredUploads` (returns a ticket),
    `deferredUploadsVisible(ticket)`, `requireDeferredUploads(ticket)`.
    - The defaults make everything visible at once, so backends without
      deferral are unchanged.
    - The contract: resources uploaded in a deferred scope are not drawn or
      sampled before their ticket is visible, and they may be freed at any
      time.
  - **Vulkan (`VulkanUploadContext`):**
    - Fresh transfer-lane uploads in a deferred scope record on a second
      transfer command buffer, submitted after the frame's own on the same
      queue and timeline, so waiting for the frame's value never waits for
      it.
    - `recordFrameAcquires` records, in order, each deferred batch that has
      completed (its wait is then already satisfied) or been promoted (that
      frame waits for it). A flush acquires all of them.
    - `VulkanResourceRegistry` promotes the deferred uploads into a texture
      or arena it retires (`requireDeferredFor`), so the retire floor covers
      the frame that acquires them. Non-promoted deferred batches do not
      hold back retirements.
    - Graphics-lane and LegacyBlocking uploads are never deferred.
    - The transfer lane has 8 command buffers (was 4).
    - New counter `upload.deferred_bytes`.
  - **AssetManager:**
    - Staged revisions upload their new textures and arena parts in
      deferred scopes and keep the highest ticket (`StagedRevision::
      uploadTicket`). A revision whose uploads are all made swaps only once
      that ticket is visible.
    - A shared texture records the ticket it was uploaded with. A non-staged
      binding of it (a synchronous load sharing the view) requires that
      ticket, so the texture is visible from the next frame.
  - **Verification:**
    - New device test "deferred-visibility batches"
      (`VulkanUploadContextTests`, separate transfer family, synchronization
      validation clean). It covers:
      - a frame waits only for its own batch;
      - a completed deferred batch is acquired by the next frame;
      - a promoted batch is acquired and waited for;
      - retirement promotes, and a non-promoted batch does not hold the
        retire floor;
      - a flush acquires everything.
    - New `AssetManagerTextureSharingTests` case "Deferred revision swaps
      once visible", using the fake backend:
      - no swap until the last ticket is visible;
      - a synchronous load sharing a staged texture requires exactly that
        texture's ticket.
    - Debug and Release 127/127.
    - Engine runs with `--validation` (new matrix switch `-Validation`):
      Alfa revision of all views, Alfa superseded, 930 revision of all
      views, all staged. No validation messages.
    - Captures at measured frame 300 (`m7c-794c-pub-a`) are byte-identical
      to 4b's for every Alfa case, and staged equals synchronous in every
      case.
  - **Timing not measured:**
    - From `m7c-794b` on, the machine ran present-bound:
      `cpu.renderer.present` took 2.8 ms a frame against 0.06 ms in
      `m7c-794-pub-b`. GPU frame time was unchanged (1.37 against
      1.31 ms), and CPU work was about 1.5× slower.
    - In that state the GPU-side wait is absorbed: the frame-fence wait was
      0.02–0.05 ms with and without 4c.
    - Disabling the injected overlay layers for the engine
      (`VK_LOADER_LAYERS_DISABLE=VK_LAYER_OW_*`) did not change it. The
      cause is outside the engine (presentation pacing, likely display or
      session state).
    - The 4c fence-wait comparison is to be rerun when presentation is not
      the limit.
  - **Known limits:**
    - Deferred and frame batches share the transfer queue. A frame batch
      submitted while an earlier deferred batch is still copying signals
      only after it, so that frame waits for both. This only happens when
      frame uploads coincide with staging. A second transfer queue would
      remove it.
    - A revision swaps at least one frame later than before (its uploads
      must complete before a frame acquires them).
    - Progressive texture levels are not deferred.

- **2026-12-13 — M7.9.4d: staged textures upload in parts (lead).**
  - **What it does:** a staged texture larger than
    `TextureStreamingBudget::texturePartBytes` (4 MiB) uploads its coarse
    levels up to a part first (`allocateTextureLevels`), then one finer
    level per part (`uploadTextureLevels`). Each part is one upload under
    the tick budget, and each is deferred (4c).
    - A 4K BC7 view (22.4 MB) is three parts: levels 2 and coarser
      (1.4 MB), level 1 (4.2 MB), level 0 (16.8 MB).
    - Textures no larger than a part, or of other topologies, upload whole
      as before.
  - **Ownership:**
    - The texture is private to the revision
      (`StagedRevision::PartialTexture`) until its last part. It then
      becomes a shared texture carrying its last ticket; if another
      revision registered the same view meanwhile, it is freed and the
      registered one is used instead.
    - A revision superseded part-way frees its partial texture.
    - New counter `asset.revision_stage.texture_parts`.
    - `registerSharedTexture`, `sharedTextureDesc` and
      `sharedTextureResident` were factored out of
      `acquireSharedTexture`.
  - **Verification:**
    - New `AssetManagerTextureSharingTests` case "Staged textures upload in
      parts" (fake backend, every level a part). It covers:
      - one allocation plus `levels − 1` level uploads, adding up to the
        payload, one deferred ticket per part;
      - the texture completes with the last part and the revision swaps;
      - a revision superseded part-way frees the partial texture;
      - a texture no larger than a part uploads whole.
    - Debug and Release 127/127.
    - Engine runs with `--validation` (930 first publication and all-view
      revision, staged): no validation messages.
    - Captures at measured frame 300 (`m7c-794d-pub-a`) are byte-identical
      to 4c's in every case. The Alfa all-view revision uploads 4 texture
      parts.
    - The 930 captures are identical across all cases. Its scripted edits
      flip the first payload byte of each view (a level-0 block this
      camera does not resolve), so they cannot show a texture difference.
  - **Ticks (same present-bound machine state as 4c, indicative):**
    - 930 all-view revision, largest texture-stream tick: 5.81 ms (4c) →
      1.78 ms. 930 first publication: 6.10 → 1.78 ms.
    - A tick now uploads about one 4K view in three parts. The time budget
      is checked before each part, so the last part may run over it
      (level 0, about 1 ms).
    - The worst frame in the 930 window (11 ms at +7) is an 8.5 ms spike
      inside `vkQueuePresentKHR` (the stream tick that frame took 1.68 ms).
    - The revision swaps at +13 (+16 in 4c).
  - **Deferred:**
    - Sub-level (row-band) parts. An 8K BC7 level 0 is 67 MB, one part; no
      local model has one.
    - `estimateModelUpload` still counts the largest whole texture. It only
      feeds the editor's 1 GiB safety cap and warning, where
      overestimating is the safe direction.

- **2026-12-13 — M7.9.4 close-out: edit-case acceptance matrix (lead).**
  M7.9.4 is complete (4a–4d, pushed through `fe93993`). Every FRAME_BUDGET edit
  case and the oversized-model case has a measured result. Cook results are
  from `m7c-794b` (4a). Publication results are from `m7c-794-pub-b` (4a,
  before), `m7c-794b-pub-a` (4b) and `m7c-794d-pub-a` (4d, after). All are
  Release, native 4K, one process per case, indicative.

  | Edit case | FRAME_BUDGET expectation | Cook (written model / texture / LOD; parent sections changed) | Publication (staged upload, staged = sync capture) | Result |
  |---|---|---|---|---|
  | Material or policy only | no texture recompression, no geometry/LOD/meshlet rebuild | Alfa 1 / 0 / 0, MTL1 only; 930 material 1 / 0 / 0, MTL1; 930 glass policy 1 / 0 / 0, MDM1 | Alfa 0-view revision (the material-only shape): arena kept (4b), 22.2 → 0 MB staged, swap at +5; capture equals the unrevised scene | Met |
  | One source primitive | only that primitive and its children rebuild | Alfa 1 / 0 / 1 (112 LOD results reused), MDV1; 930 1 / 0 / 0 (LODs off) | MDV1 changes, so the arena re-uploads whole in 4 MiB parts (not narrowed below the arena) | Met for cooking; publication granularity is the arena |
  | One texture | only dependent views and parents rebuild | Alfa 1 / 1 / 0, MTR1; 930 1 / 1 / 0, MTR1 | Alfa 1-view revision: arena kept, only the edited (small) view staged, 22.2 → under 0.1 MB; 930 1-view: 35.8 → 22.4 MB, the one 4K view in 3 parts (4d) | Met |
  | Unchanged source | receipt plus complete parent and child DDC hits | 0 / 0 / 0 for both models (receipt hit) and after restore (parent hit, same hash) | Nothing to publish: the cook is a full hit and the artifact hash is unchanged | Met |
  | Superseded edit | bounded cancellation, newest revision only | Every stop returns `cancelled`; Alfa 3.6–27 ms, 930 ≤ 173 ms (one WIC decode or BC7 strip); newest cook reuses stored children, hash equals cold | One swap (the newest); the first revision's staged textures, arena and partial textures freed; its capture is byte-identical across 4b, 4c and 4d | Met |
  | Oversized model (930, 239 MB, 3.7× the tick budget) | appears progressively without an upload hitch | 5.7 s cold, 26 views | First publication staged: worst stream tick 3.08 ms (4a, fast machine state) → 1.78 ms (4d, slower state), every upload deferred (4c), swap at +13; synchronous publication stays a 33–46 ms frame | Met; one present spike open (below) |

  - **4b / 4c / 4d comparison** (`m7c-794-cmp-*`, one process per build and
    case, 930 staged, run 2026-12-13 in the present-bound state).
    - The machine still ran present-bound: `cpu.renderer.present` 2.73 ms
      a frame. The display was not asleep or locked, both monitors are on
      the 4090, MAILBOX and SDR. The cause is not found.
    - In this state the frame-fence wait stays about 0.02 ms in every build.
      The wait 4c removes shows up instead as extra present time while
      staging.
    - Over the 12 staging frames (+1 to +12):

      | Case | Build | Frame time sum ms | Present above baseline ms | Stream ticks sum ms | Max tick ms | Swap at |
      |---|---|---:|---:|---:|---:|---:|
      | 930 revision, 26 views | 4b | 77.1 | 16.7 | 15.9 | 2.65 | +11 |
      | | 4c | 71.8 | 12.1 | 15.7 | 2.58 | +12 |
      | | 4d | 69.0 | 11.6 | 14.0 | 1.79 | +12 |
      | 930 first publication | 4b | 76.4 | 17.0 | 15.9 | 2.62 | +12 |
      | | 4c | 70.2 | 10.9 | 15.5 | 2.65 | +13 |
      | | 4d | 68.1 | 11.6 | 13.8 | 1.80 | +13 |
      | 930 revision, 1 view | 4b | 46.8 | 1.8 | 2.2 | 1.27 | +3 |
      | | 4c | 46.6 | 1.5 | 2.3 | 1.35 | +3 |
      | | 4d | 45.8 | 1.0 | 2.2 | 1.34 | +3 |

    - 4c removes about 5–6 ms of present time from the large stagings.
      4d lowers the largest tick from about 2.6 to 1.8 ms.
    - One sample per build: indicative, not a timing pair.
    - **Open: a present spike at +7.** It is 8.3–8.9 ms in every build and
      in both large cases, on the tick that allocates five small textures.
      It accounts for about 5.7 ms of the remaining excess. Since 4c does
      not change it, it is not a wait on uploads. Likely candidates are
      residency of new allocations at submission, or presentation pacing.
      To be investigated with GPU timestamps once presentation is not the
      limit.
  - Remaining limits, recorded in 4a–4d: the parent is rewritten for every
    edit; a one-primitive edit re-uploads the whole arena; deferred and frame
    uploads share one transfer queue; 8K level-0 parts are one 67 MB part;
    the +7 present spike above.

- **2026-12-13 — M7.11a: visibility foundations (lead, refactor tier).**
  - **What it does:** shaders can now read model geometry directly. Nothing
    reads it yet, and images are unchanged.
  - **Device:**
    - `bufferDeviceAddress` (Vulkan 1.2 core) is enabled when supported
      (`VkContext::hasBufferDeviceAddress`).
    - VMA is created with `BUFFER_DEVICE_ADDRESS`.
    - `VulkanResourceAllocator::deviceAddress`.
  - **Geometry:**
    - Arena and standalone geometry buffers gain storage and
      device-address usage when the feature is on.
    - Each `VulkanGeometryPayload` records its stream addresses (the
      vertex buffer base, and the base of the index stream the primitive
      draws from).
    - `VulkanResourceRegistry::geometryAddresses(legacyId)`.
  - **Address table:** `VulkanGpuSceneState` keeps a fifth per-slot table,
    one `VulkanGeometryAddresses` (16 B) per geometry record.
    - Binding 4 of the GPU-scene set holds it.
    - It is written over the same dirty ranges as the geometry records,
      resolving each record's `storage.x` handle. The ADR-0014 records
      are unchanged.
    - Every GPU-scene binding is now visible to fragment shaders as well.
  - **Barrier states:** `VertexBuffer`/`IndexBuffer` (legacy transitions)
    add fragment and compute shader reads.
  - **Payload ABI:** `src/renderer/rhi/VisibilityPayload.h` and
    `assets/shaders/include/visibility_payload.glsl`.
    - `x` = dense instantiated-primitive index.
    - `y` = LOD ordinal in the high 4 bits, triangle in the low 28 bits.
    - An `x` of all ones means empty.
  - **Verification:**
    - Debug and Release 127/127. `Stage3ArchitectureTests` pins the
      widened states.
    - Frozen captures (`m7c-711a`, synchronization validation): zero
      validation messages.
      - Every capture is byte-identical to `m7c-793e`, except F4-woit
        (scene and final). F4-woit is within its woit-order envelope
        against `m7c-792c`, as in 7.9.3e.
      - 12 of 12 are identical to `m7c-792f-off`.
    - **Timing pair not run:** the machine is still present-bound
      (present about 2.7 ms a frame). The pair will run with 11b's
      measurements once presentation is fast.

- **2026-12-13 — M7.11b: visibility raster and resolve (lead, feature tier,
  experimental).**
  - **What it does:** `--opaque-path visibility` (default `gbuffer`)
    replaces the G-buffer raster for standard opaque GPU-scene surfaces with
    two passes. The rest of the frame is unchanged.
    - **`visibility.raster`:** the opaque compaction's consumer. It writes
      `depth.opaque` and the R32G32_UINT `visibility.payload`.
      - Each G-buffer pipeline record has two visibility variants with the
        record's raster state (cull, winding, depth):
        `gpu_scene_visibility.vert` with `visibility.frag` (no texture
        work, early depth), or the alpha-clipped variant (base-colour
        opacity only, as the G-buffer clips).
      - Bins choose the variant by the primitive's alpha-mask flag.
    - **`gbuffer`:** samples the payload, clears its six attachments as
      before, and keeps the raster's depth (LoadOp Load). It then:
      - first draws `visibility_resolve.frag` full screen (no depth test or
        write);
      - then draws direct packets, the whole direct fallback and the
        indirect wireframe conventionally, depth-tested against the
        raster's depth;
      - then draws the selection masks.
  - **Payload ABI change from 11a:** bit 31 of `x` carries the
    rasterizer's front-facing decision (double-sided normal flips with the
    material's real cull state), so primitives are 31 bits.
  - **Resolve (`visibility_resolve.frag`):**
    - Primitive, then instance, material, and the geometry (LOD ordinal
      walk; always 0 here).
    - Indices and vertices come through the 11a address table (uint16
      streams read as words; index buffers padded to 4 bytes).
    - The clip positions use the vertex stage's exact expressions.
    - Perspective-correct barycentrics and their per-pixel derivatives are
      computed analytically.
    - UV gradients go through each texture's UV transform (scale, then
      rotation) into `textureGrad`.
    - The standard surface is evaluated by `canonical_surface.glsl`, and
      the attachments are written by `canonical_gbuffer_outputs.glsl`.
      Both were factored out of `canonical_gbuffer_body.glsl` unchanged;
      the G-buffer images are byte-identical.
    - Velocity is computed from the same instance's current and previous
      transforms (`iridiumMotionVectorFromClips`).
    - **Shader rule:** every load sits in the branch taken for a non-empty
      payload. A discarded invocation can continue as a helper, and the
      first version (loads after a plain `discard`) lost the device on its
      first frame, reading through an all-ones payload.
  - **Requirements:** buffer device addresses and the `geometryShader`
    feature (fragment `gl_PrimitiveID`), now enabled when supported. GPU
    LOD is rejected until 11c.
  - **New code:**
    - `OpaquePath` (`--opaque-path`, CLI parity test, `renderMode` suffix
      `_visibility_resolve`).
    - `RenderGraph::Format::Rg32Uint`.
    - `VulkanProductionGraphFeatures::visibility`.
    - `VulkanVisibilityResolve`.
    - `VulkanPipelineLibrary::enableVisibility`.
  - **Verification:**
    - Debug and Release 127/127. New test "visibility path declaration
      (M7.11b)" in `ProductionGraphContractTests`.
    - Default path: frozen set (`m7c-711b-default`, synchronization
      validation) byte-identical to `m7c-711b-refactor`, except F4-woit,
      which is within its envelope. The refactor run itself is
      byte-identical to `m7c-711a`.
    - Visibility path (`m7c-711b-vis`, every frozen fixture except F7-lod,
      synchronization validation): zero validation and sync messages.
    - Against the default path:

      | Fixture | Scene-linear changed pixels (RMSE) | Final 8-bit changed pixels (max) |
      |---|---|---|
      | F1-all | 0.57% (5.1e-6) | 771 (6) |
      | F2-one | 1.83% (1.7e-6) | 1136 (1) |
      | F3-stress | 0.74% (1.7e-5) | 2335 (14) |
      | F6-probe | 0.90% (3.3e-3) | 2587 (15) |
      | F6-probecap | 0.91% (3.4e-3) | 8622 (16) |
      | F7-hiz | 0.32% (1.1e-6) | 206 (1) |
      | F4-ord2, F4-cine8, F5-hetero, F5-point | identical | identical |

    - The differences are analytic against quad derivatives (texture LOD).
      The largest are isolated specular sparkles on the Alfa's wire
      wheels: 14 pixels of F6-probe differ by 4 levels or more.
    - The F4/F5 fixtures are identical. Their opaque surfaces are not
      resolved (no qualifying GPU-scene bins); to be confirmed from counters
      in 11d.
  - **Not yet measured:** timing, memory and bandwidth (11d). GPU LOD,
    the packed layouts' images, debug views and the editor are 11c.

- **2026-12-13 — M7.11c: visibility-path coverage (lead).**
  - **What it does:** checks the visibility path in each configuration the
    G-buffer path supports. Nothing in the code changed.
  - **F1-all, both paths, Release, synchronization validation**
    (`m7c-711c-*`): zero validation and sync messages in every run.

    | Configuration | Visibility against G-buffer |
    |---|---|
    | `--gbuffer-layout quality` | 0.59% scene pixels (RMSE 5.1e-6); final 778 pixels, max 6 levels |
    | `--gbuffer-layout compact` | 0.41% (RMSE 5.1e-6); final 660 pixels, max 6 |
    | `--wireframe` (editor diagnostic) | identical (the visibility raster draws nothing; wireframe draws indirectly in `gbuffer`) |
    | `--reference-direct-gbuffer` (direct route) | identical (the resolve is skipped; every packet draws conventionally) |
    | `--debug-view material-id` | identical |
    | `--debug-view roughness` | identical |
    | `--debug-view normal` | final 5,376 pixels (0.06%), 5 of them by 8 levels or more (wire-wheel spokes: normal-map level of detail) |

  - The `scene` capture point with `--debug-view normal` fails the
    capture signal on both paths. This is a harness limit, not path
    specific.
  - The editor selection masks still draw in `gbuffer` after the resolve.
    The X-ray mask pipeline is unchanged; it was not exercised here because
    there is no headless selection.
  - **GPU LOD stays unsupported (deferred):**
    - `--opaque-path visibility` with GPU LOD is rejected at startup.
    - The payload's LOD ordinal (and the resolve's walk) is in place, but
      the visibility raster cannot yet learn which LOD geometry the
      compaction drew. The command's `firstInstance` is the primitive
      index; no draw parameter names the geometry.
    - The two options are an opaque-view compaction variant that records
      the selected ordinal per primitive, or carrying it in
      `firstInstance` high bits for every GPU-scene consumer.
    - GPU LOD is itself experimental and off by default (M7.5: not
      admitted). The 11d comparison therefore matches the production
      default.
    - To revisit if GPU LOD is promoted, or with M8 mesh shaders, which
      write the ordinal directly.

- **2026-12-13 — M7.11d: per-vertex visibility payload (lead, feature
  tier).**
  - **What it does:** the visibility raster names each triangle by its
    three vertex indices instead of `gl_PrimitiveID`.
  - **Why:** an indicative GPU profile of the 11b path on F3-stress put
    the visibility raster at 5.32 ms against 3.03 ms for the whole
    G-buffer raster. Writing a constant in place of `gl_PrimitiveID`
    brought it to 2.33 ms: on the RTX 4090, primitive ID in a fragment
    stage without a geometry stage cost 3 ms on 256 dense cars.
    `pervertexEXT` vertex indices (`VK_KHR_fragment_shader_barycentric`)
    cost nothing measurable (2.33 ms).
  - **Payload ABI (replaces 11a/11b):** R32G32B32A32_UINT (16 B a pixel).
    - `x` = primitive (bits 0-30) and front facing (bit 31).
    - `yzw` = the three vertex indices as the draw delivered them, base
      vertex included.
    - Every LOD of a primitive draws from the base primitive's vertex
      stream: the G-buffer path binds the base geometry's buffers and only
      the command's offsets change. The resolve therefore needs no LOD
      ordinal, no index fetch and no triangle index, and GPU LOD works on
      the visibility path (the 11c rejection is lifted).
    - A mesh-shader emitter writes the same four words.
  - **Removed from 11b:**
    - the `geometryShader` feature and `gl_PrimitiveID`;
    - the index fetch and the index-buffer padding;
    - the LOD ordinal walk;
    - `RenderGraph::Format::Rg32Uint` (replaced by `Rgba32Uint`).
  - **Requirement:** `VK_KHR_fragment_shader_barycentric` (NVIDIA Turing+,
    AMD RDNA2+, Intel Arc). It is enabled when supported; the visibility
    path rejects devices without it.
  - **Verification:**
    - Debug and Release 127/127. The graph contract checks the payload
      format.
    - Default path: frozen set (`m7c-711d-default`, synchronization
      validation) byte-identical to `m7c-711b-default`, except F4-woit,
      which is within its envelope.
    - Visibility path: all 12 frozen fixtures (`m7c-711d-vis`, now
      including F7-lod), zero validation and sync messages.
      - The images hash identically to 11b's (the same vertices resolve).
      - F7-lod against the G-buffer path: 0.78% scene pixels (RMSE
        1.6e-5); final 2,288 pixels, max 14 levels, as F3-stress.
  - **Indicative GPU medians** (`out/m7r/visibility/m7c-711d-timing`;
    Release, native 4K, 300 frames after 60 warmup, one process each; GPU
    timestamps, not affected by the present-bound CPU state):

    | Fixture | G-buffer frame ms | Visibility frame ms | Opaque passes ms (G-buffer → raster + resolve) |
    |---|---:|---:|---|
    | F1-all (3 Alfas) | 0.825 | 0.814 (−1%) | 0.096 → 0.053 + 0.080 |
    | F3-stress (256 instances) | 5.535 | 4.922 (−11%) | 3.034 → 2.335 + 0.127 |
    | F7-lod (256, GPU LOD 2 px) | 4.891 | 4.418 (−10%) | 2.327 → 1.772 + 0.124 |

    Deferred lighting is unchanged (about 0.13-0.14 ms both ways).
  - **Memory:** the payload is a 133 MB transient at native 4K (aliasable),
    against 381 MB for the six G-buffer attachments, which the visibility
    path still writes.
  - **Next (11e):** the feature-tier admission (five processes,
    owner-approved) on the representative scenes, with memory, bandwidth
    and material coherence, then the classification.

- **2026-12-13 — M7.11e: feature admission of the visibility path (lead;
  classification is the owner's).**
  - **What it does:** the five-process feature-tier timing of
    `--opaque-path visibility` (B) against the G-buffer path (A).
  - **Protocol:** native 4K Release, interleaved A,B,B,A,A,B,B,A,A,B,
    500 warmup and 10,000 measured frames per process, preflight quiet.
    Evidence is in `out/m9/timing/m7c-711e-admission` (T-F1-all and
    T-PC1-911-n16-all) and `m7c-711e-admission-stress` (T-PC1-stress256).
  - **Presentation:** the window is visible and borderless on the second
    monitor (60 Hz).
    - Hidden-window MAILBOX/IMMEDIATE presentation cost about 2.2 ms a
      frame from `m7c-794b` on. It did so with every implicit Vulkan layer
      disabled, and RTX HDR, Low Latency Mode and the Vulkan present method
      did not change it. FIFO, and any visible window, did not have the
      cost (Windows Insider 26320, driver 617.42).
    - New runtime option `--window-monitor INDEX|NAME`. A name must match
      exactly one monitor, so an ambiguous name fails rather than placing
      the window on another display.
    - `Run-FeatureAdmission.ps1 -WindowMonitor`.
    - MAILBOX on the visible 60 Hz monitor presents in 0.05 ms and is not
      capped.
    - The main display went into standby during the stress route (OLED
      pixel refresh). That route was rerun in full with the second monitor
      alone; both sides ran in the same state.
  - **Results (GPU frame, median of run medians):**

    | Route | A (G-buffer) ms | B (visibility) ms | B-A | p95 B-A | p99 B-A | Pairs favouring B |
    |---|---:|---:|---:|---:|---:|---:|
    | T-F1-all (three Alfas) | 0.8160 | 0.8035 | −1.54% | −0.83% | +3.10% | 5/5 |
    | T-PC1-911-n16-all (16 Carreras) | 1.3944 | 1.3484 | −3.29% | −3.42% | −3.80% | 5/5 |
    | T-PC1-stress256 (256 Alfas) | 5.5309 | 4.8906 | −11.58% | −12.59% | −13.49% | 5/5 |

    - CPU frame times follow the GPU (−1.48%, −3.48%, −11.66%). Non-wait
      CPU is unchanged (+0.18 to +0.69%).
    - Zero steady-frame allocations on both sides.
  - **Passes:**
    - The G-buffer raster against visibility raster plus resolve:
      - F1-all: 0.096 against 0.057 + 0.077 ms.
      - PC1: 0.363 against 0.258 + 0.103 ms.
      - Stress: 3.040 against 2.340 + 0.123 ms.
    - Deferred lighting and forward-opaque are unchanged.
    - `gpu.transparency.refraction-pyramids` is 0.045-0.054 ms lower on
      every route with the visibility path, which does not change that
      pass's work. Unexplained: possibly the depth written by the
      visibility raster (one colour target) reads faster, or a timestamp
      boundary effect. To be investigated before it is credited.
  - **Memory:** +255 MB committed in `frame_context.graph` (871 → 1,126
    MB). This is the 133 MB payload per frame context, two frame contexts.
    Persistent memory is unchanged.
  - **Image:** feature-tier differences as recorded in 11b/11d (isolated
    texture-LOD pixels, max 16 levels in 8-bit output).
  - **Classification:** pending the owner's decision. The default stays
    `gbuffer`.
    - **Superseded by 11f:** the owner made the visibility path the
      default (`auto`), with `gbuffer` as the fallback.

- **2026-12-13 — M7.11f: visibility path promoted to the default (lead,
  owner decision).**
  - **What it does:** `--opaque-path` gains `auto`, now the default. `auto`
    selects `visibility` when the device has buffer device addresses and
    fragment-shader barycentrics, and `gbuffer` otherwise. An explicit
    `visibility` request on an unsupported device still fails.
  - **Code:**
    - `OpaquePath.h` (`Auto`), `ApplicationConfig.h`,
      `RenderBackendConfig.h`, `RendererOptions.cpp` (help and error text).
    - `VulkanOpaqueFeature::resolveOpaquePath`, called by
      `VulkanVertexBackend` before the feature is created.
    - Runtime info and the run report record the resolved path
      (`RenderBackendRuntimeInfo::opaquePath`); the `_visibility_resolve`
      render-mode suffix keys off it.
  - **Qualification tooling:**
    - The sweep's direct-against-indirect identity checks (R04/R05) pin
      `--opaque-path gbuffer`, since that identity is a property of the
      G-buffer route.
    - `Run-MotionEvaluation.ps1 -ReferenceExtraArgs`. The 64-sample motion
      references (pruned earlier) were regenerated on the G-buffer path in
      `out/m9/motion/ref64`; the old directory is `ref64-m9-pruned`.
    - New fixture `assets/m7c-visibility-manifest.v1.json` (Sponza nave,
      alpha-masked foliage, shadowed sun) and timing route
      `T-VB-sponza-nave`.
  - **Verification:**
    - Debug and Release ctest 127/127 (Debug `TaskSystemTests` flaked once
      under load and passes 10/10 alone; existing issue).
    - Frozen captures: the new default is byte-identical to the 11d
      visibility set, and forced `gbuffer` is byte-identical to the 11d
      default set. F4-woit stays in its envelope; sync validation is clean.
    - Full qualification sweep `m7c-711f-sweep2` 36/36, including resize
      (V05/V06/V16), the transport switch (V14), O01 and R04/R05. O01 needed
      the profiler counter fix `e77840f` (frames had outgrown the 320-counter
      cap; unrelated to this slice).
    - Temporal motion, visibility against G-buffer: tmRMSE within about
      0.0001 and identical trail scores on every TF fixture.
    - Sponza, both paths, sync validation clean: 2.18% of pixels differ, at
      most 4 levels, one pixel at 4.
    - Editor selection highlight checked interactively by the owner:
      unchanged.
  - **Sponza admission** (`out/m9/timing/m7c-711f-sponza`, five processes,
    visible window on the second monitor, preflight quiet):

    | Metric | A (G-buffer) ms | B (visibility) ms | B-A | p95 B-A | p99 B-A | Pairs favouring B |
    |---|---:|---:|---:|---:|---:|---:|
    | GPU frame | 2.1169 | 2.0786 | −1.81% | −0.72% | −4.03% | 5/5 |
    | CPU frame | 2.0938 | 2.0457 | −2.30% | −1.64% | −1.65% | 5/5 |

    - G-buffer raster 0.791 ms against visibility raster 0.251 + resolve
      0.507 ms. The resolve is heavier here than on the car scenes (25
      textured materials across the full screen).
    - Non-wait CPU +1.1% (0.0024 ms). Zero steady-frame allocations.
    - Graph memory +127.5 MB (870.7 → 998.2 MB); persistent unchanged.
  - **ADR-0006:** new "M7.11 outcome" section; decision point 4 taken,
    decision point 5 (fused path) open.
  - **Classification:** production default, feature tier, with `gbuffer`
    as the supported fallback.

- **2026-12-14 — M7.12a: acceptance gate scene (lead).**
  - **What it does:** the M7 acceptance gate on three high-fidelity cars at
    once (the 911 930 Turbo, the Alfa and the Carrera 4S) on a shadowed
    ground plane, in five cases: static, moving (camera oscillation, the
    Alfa rotating), off-screen (only the Carrera in the frustum), occluded
    (a wall hides all three, which stay inside the frustum) and LOD (far
    camera, LOD cooks of all three, the accepted workload-selectable GPU
    LOD route at 2 px).
  - **Tooling:**
    - `assets/m7c-gate-manifest.v1.json` (content hashes only), written by
      `tools/m7r/Generate-GateManifest.py`.
    - `tools/m7r/New-LodMetadata.py` writes the LOD-cook metadata variant of
      a model; it reproduces the hand-made Alfa file byte for byte. New
      cooks `porsche911-lod` (28 LOD chains) and `porsche930-lod` (45).
    - Owner-case keys `G-*` and timing routes `T-G-*` in `M7RFixtures.ps1`.
    - `Run-TimingPair.ps1` gains `-ArgsA`/`-ArgsB` and `-WindowMonitor`.
    - Fixed: the gate loop variable `$case` shadowed `Run-PublishMatrix.ps1`'s
      `-Case` parameter (PowerShell names are case-insensitive), so the
      publication matrix silently skipped every case.
  - **Images (native 4K, sync validation 0 messages):**
    - The indirect G-buffer route equals the direct CPU route byte for byte
      (`scene` and `final-sdr`) on static, moving, off-screen and occluded:
      no popping, and off-screen and occluded cars still reach the sun
      shadow map.
    - LOD case: 1,604 pixels (0.019%) differ from direct LOD0, at most 115
      levels, all on the cars (expected).
    - Visibility against G-buffer (`final-sdr`): 1,471 / 1,400 / 310 / 0 /
      207 pixels on static / moving / off-screen / occluded / LOD, at most
      24 levels (the 11b/11d texture-LOD differences).
    - Evidence: `out/m7r/captures/m7c-712-gate-{default,gbuffer,direct}`.

- **2026-12-14 — M7.12b: TAA-on qualification fixtures (lead).**
  - Sweep entries T01–T05 on the product route (TAA, auto-exposure, bloom),
    captured at `scene-resolved` frame 24: dense static (Alfa ×3),
    heterogeneous object motion with shadows, the Carrera's glass
    (reactive coverage), and the dense scene on the G-buffer path (T04)
    and the direct route (T05, `MatchCapture` T04).
  - **Envelope:** exact. Three runs (`out/m7r/sweeps/m7c-712-taa-r1..r3`)
    gave byte-identical captures, so no tolerance class is needed. T05
    equals T04: the direct route equals automatic with TAA on.
  - Microsecond profile counters (`*_us.*`) are volatile sweep fields.

- **2026-12-14 — M7.12: recook, residency and publication re-check on the
  visibility default (lead).**
  - **Recook matrix** (`python tools/m7r/Run-RecookMatrix.py --label
    m7c-712`; `out/m7r/recook/m7c-712/summary.md`): every case passes for
    `alfa-lod` and `porsche930`.
    - Material-only, policy-only and one-primitive edits write only the
      parent model (alfa-lod one-primitive also one LOD entry: 112 reused,
      1 generated). One texture writes one texture child. A geometry
      setting rebuilds the 113 LOD entries and no textures. Unchanged
      recooks are cache hits (0.15–0.78 s).
    - Superseded-cook cancellation latency 5.6–200.7 ms. A cancel at 2,266
      ms landed at the artifact stage and that cook completed (178 ms);
      the newest cook afterwards reuses the stored children.
  - **Publication matrix** (`Run-PublishMatrix.ps1 -Validation
    -CaptureFrame 300`; `out/m7r/publish/m7c-712-pub-validation`): 15/15
    exit 0, no validation messages. Staged and synchronous publication
    capture identically in every case; revise-0 equals the unrevised
    capture (resident geometry kept, M7.9.4b).

- **2026-12-14 — M7.12: gate timing and owner cases (lead).**
  - **Gate admission** (`out/m9/timing/m7c-712-gate`; five processes,
    500 + 10,000 frames, visible borderless window on the second monitor,
    preflight quiet). A is the direct CPU route
    (`--reference-direct-gbuffer --opaque-path gbuffer`); B is the default
    (GPU-driven, visibility path). GPU frame, median of run medians:

    | Case | A ms | B ms | B−A | Pairs favouring B |
    |---|---:|---:|---:|---:|
    | static | 1.6032 | 1.6785 | +4.69% | 0/5 |
    | moving | 1.8432 | 1.9234 | +4.35% | 0/5 |
    | off-screen | 1.1763 | 1.2213 | +3.83% | 0/5 |
    | occluded | 1.5279 | 1.6484 | +7.88% | 0/5 |
    | LOD | 0.8163 | 0.8169 | +0.07% | 0/5 |

    - **GPU cause:** the visibility resolve shades every covered pixel, and
      this scene is mostly a large, cheaply shaded ground plane or, when
      occluded, a full-screen wall. Visibility raster + resolve against the
      G-buffer raster it replaces: static 0.100 + 0.201 against 0.198 ms;
      occluded 0.129 + 0.258 against 0.284 ms; LOD 0.036 + 0.053 against
      0.053 ms. The refraction-pyramid pass is 0.024 ms lower on B (the
      unexplained 11e effect). The GPU-scene frustum compaction itself costs
      0.01 ms. On dense content the visibility path wins
      (11e/11f: −1.5% to −11.6%), so this is the expected trade-off of
      ADR-0006's resolve, not a regression of the GPU-driven submission.
      The fused raster/resolve (ADR-0006 decision point 5) is its remedy.
    - **CPU cause:** moving non-wait CPU was +0.206 ms (+22%). All of it was
      unscoped work at the start of the frame, traced to the indirect view
      cullers' readback: fixed in M7.12c below.
    - Zero steady allocations on both sides; graph memory +255 MB (the
      visibility payload, two frame contexts), persistent unchanged.
  - **Owner cases** (`out/m7r/timing/m7c-712-owner`; Run-TimingPair
    A,B,B,A, 500 + 2,000 frames, product route, visible window on the
    second monitor; A `--opaque-path gbuffer`, B default, same build). GPU
    frame, mean of the two run medians per side:

    | Route | A (G-buffer) ms | B (visibility) ms | B−A |
    |---|---:|---:|---:|
    | PC1 16× Carrera, all visible | 1.772 | 1.718 | −3.1% |
    | PC1 16× Carrera, half off | 1.432 | 1.387 | −3.2% |
    | PC1 16× Carrera, all off | 0.792 | 0.835 | +5.4% |
    | PC1 16× Alfa | 1.688 | 1.572 | −6.9% |
    | PC1 256-instance stress | 5.975 | 5.306 | −11.2% |
    | PC2 glass far / mid / near / fill | 2.161 / 2.746 / 3.164 / 3.576 | 2.124 / 2.752 / 3.276 / 3.570 | −1.7 / +0.2 / +3.5 / −0.2% |
    | PC3 no local light | 1.790 | 1.764 | −1.5% |
    | PC3 point 10 m | 3.168 | 3.347 | see below |
    | PC3 point 10 m Ultra | 4.956 | 4.689 | −5.4% |
    | PC3 spot 10 m | 2.754 | 2.734 | −0.7% |

    - The all-off cases pay the resolve's fixed cost on an empty screen
      (+0.03 ms resolve, +0.01 ms raster).
    - PC3 point 10 m and 20 m are bimodal (frame-time modes near 3.15 and
      3.5 ms), so two-run medians follow the mode mix: per pass, visibility
      raster + resolve (0.292 ms) against the G-buffer raster (0.253 ms) is
      +0.04 ms, offset by the refraction-pyramid difference (−0.043 ms).
    - **Point-light cost by pass** (B, PC3 point 10 m against no light):
      +1.49 ms GPU, of which sorted glass +0.69, deferred +0.40,
      forward-opaque +0.25, clusters +0.05. Unshadowed the light costs
      +0.16 ms, so about 1.33 ms is filtered point-shadow sampling (M7.10.6b
      and the narrow-penumbra work); the cube raster itself is cached.
    - Zero steady allocations on every run.
  - **Against phase 1** (cross-session; phase 1 used the hidden window
    before its present cost appeared, and the M7.10–M7.11 work since):

    | Case | Phase-1 A `1758e0d` | Phase-1 B | Now (visibility default) |
    |---|---:|---:|---:|
    | PC2 glass far / near / fill, GPU | 4.246 / 6.173 / 6.215 | 2.328 / 3.977 / 4.236 | 2.124 / 3.276 / 3.570 |
    | PC3 point 10 m, GPU | 5.387 | 3.427 | 3.25–3.35 (bimodal) |
    | PC3 point 10 m Ultra, GPU | 6.263 | 4.297 | 4.689 |
    | PC3 no local light, GPU | 2.947 | 2.943 | 1.764 |
    | PC1 16× Carrera all visible, wall | 2.352 | 2.350 | 1.782 |
    | PC1 16× Carrera half off, wall | 2.557 | 1.762 | 1.433 |
    | PC1 16× Carrera all off, wall | 0.698 | 0.698 | 0.858 |
    | PC1 256 stress, wall | 8.255 | 7.501 | 5.419 |

    - The all-off case is 0.16 ms slower than phase 1. The visibility path
      accounts for 0.04 ms; the G-buffer path today is 0.815 ms. The
      remaining 0.12 ms is not attributed from these runs (different
      sessions and presentation mode).

- **2026-12-14 — M7.12c: GPU-driven readback cost (lead; refactor tier;
  owner approved the fix).**
  - **Cause:** at the start of every frame the shadow and probe view
    cullers read every emitted indirect command back from write-combined
    host memory (156 µs in the moving gate case), only to fill the
    `*.lod.device_triangles` and `*.lod.device_reduced_commands` counters.
    The opaque culler's count-bin reads cost another 29 µs, and the
    profiler's `attachCounter` scanned its 512-frame ring oldest-first and
    string-compared every counter (about 4.6 µs per counter).
  - **Changes:**
    - The four compaction shaders sum triangles and reduced-LOD commands
      on the device (subgroup-reduced atomics, 64-bit triangle carry;
      `include/indirect_view_telemetry.glsl`) into three words after the
      count bins. The last push word is the first word's index (push words
      10/10/11/11); these shaders now target SPIR-V 1.3.
    - Count bins and occlusion results, which the CPU reads every frame,
      use host-cached memory where the device has it
      (`VulkanCullerResources::createReadbackBuffer`,
      `VulkanResourceAllocator::hasMemoryType`).
    - `CpuProfiler` finds the frame newest-first and compares counter
      names by an FNV-1a hash first (profiled runs only, both routes).
  - **Evidence:**
    - Full qualification sweep `m7c-712-sweep` 41/41. Against the last
      full sweep on the same code before the change (`m7c-711f-sweep2`),
      27/28 captures are byte-identical; X02 (woit-order) varies within
      its tolerance class. T01–T05 equal the m7c-712-taa runs; the gate
      scenes are byte-identical (10/10, validation clean).
    - Device telemetry equals the old CPU count (3,725,424 triangles, gate
      moving). `VulkanShaderParityTests` checks telemetry against the
      emitted commands.
    - Debug and Release ctest 127/127.
    - Timing pair (`out/m7r/timing/m7c-712-fix-pair`; A = `cb8552f` in a
      temporary worktree, B = the change; A,B,B,A, 500 + 10,000 frames,
      visible window on the second monitor, main display asleep):

      | Route | Non-wait CPU A → B (ms) | GPU A → B (ms) |
      |---|---|---|
      | T-G-moving | 1.095 → **0.901** | 1.861 → 1.867 (+0.3%) |
      | T-G-static | 0.879 → 0.855 | 1.638 → 1.645 (+0.4%) |
      | T-PC3-point-r10 | 0.673 → 0.660 | 2.662 → 2.671 (+0.3%) |
      | T-F6-probecap | 0.408 → 0.397 | 1.150 → 1.154 (+0.4%) |
      | T-PC1-stress256 | 3.964 → 4.130 (noise) | 5.053 → 5.079 (+0.5%) |

    - Stress non-wait CPU is noise: one B run is high, the start-of-frame
      cost fell (−0.019 ms) and the increase sits in stages the change does
      not touch (editor build, present, extraction).
    - **GPU trade-off:** +0.006 to +0.026 ms. On the stress route the
      opaque frustum compaction is +0.013 ms (its atomics now target
      host-cached memory); the gate's directional compaction is +0.007 ms
      (telemetry). Device-local count bins with a small copy-back would
      remove this and likely speed compaction; carried to the hand-off.
  - **Classification:** accepted, refactor tier (images unchanged).

## Completion report

Written 2026-12-14 at M7.12 (branch `m7-completion`, through `dd5718f` plus this
document change). M7.9–M7.12 are complete; **the owner accepted M7 on 2026-12-14**
(answers under "Open questions for the owner"). **M7.8 Virtual Shadow Maps is carried,
not dropped:** it resumes after M8 on meshlet caster submission (owner schedule
2026-10-02), with conventional-map shadow stepping assigned to it (owner,
2026-12-06). Exit hand-off: `docs/milestones/M7-to-M9c-handoff.md`.

### Outcome against the objective

| Objective | Result | Evidence |
|---|---|---|
| Instances cost in proportion to visible work | Met for frustum visibility. An off-screen car records no transparent work (M7.10.1/1b) and no opaque commands (GPU-scene compaction). Occlusion culling (M7.6 Hi-Z) stays workload-selectable and off by default, so a car behind a wall is still drawn (gate occluded case). | PC1 table below; gate (M7.12) |
| Glass close to the camera costs only what it needs | Met. The 2.4 ms windshield draw was local-memory spills in the complex-material lobe loops (M7.10.4/4b, Nsight). | PC2 4.25–6.22 → 2.12–3.57 ms GPU |
| A bright point light costs only its influence; edits do not re-render what they cannot change | Met for range and intensity: cluster assignment was serial per light (M7.10.2, M7.10.9), and cost no longer depends on either. Light edits invalidate only shadow geometry and probes in reach (M7.10.5). Point/spot acne and caliper squares fixed (M7.10.6/6b). **Open:** on PC3 a shadowed point light costs +1.49 ms GPU (unshadowed +0.16 ms); about 1.33 ms is shadow filtering in sorted glass (+0.63), deferred (+0.37) and forward-opaque (+0.23), from the higher-quality filters of M7.10.6b and the narrow-penumbra work. | PC3 5.39 → 3.25–3.35 ms GPU |
| Edits recook only dependent products; oversized models appear progressively | Met (M7.9.4 edit-case matrix, every row Met; re-checked on the visibility default in M7.12). | Cook and residency section |
| Indexed visibility/material resolve measured, with a production decision | Taken: production default (`--opaque-path auto`), G-buffer as fallback (owner, M7.11f). | Visibility section |
| Acceptance gate; M7.8 carried; M9c hand-off | Gate run (M7.12); M7.8 carried; hand-off written. | M7.12 entries; hand-off |

### ROADMAP acceptance gate, criterion by criterion

| Criterion (ROADMAP M7) | Result |
|---|---|
| CPU preparation and submission scale with changed data and visible batches | Met: GPU compaction with no host plan (M7.10.8b), transparent frustum culling (PC1 half-off non-wait CPU 2.44 → 0.97 ms), zero steady allocations. |
| Fixed native-4K three-asset scene; static, moving, off-screen, occluded, LOD; presentation wait separated | Met: `assets/m7c-gate-manifest.v1.json`, five-process admission with a visible window (presentation is reported separately and is not CPU work). |
| Measured frame-time and submission reduction without popping or missing casters | **Partly met.** Submission: on the moving gate case recorded draws 2,046 → 1,266 and submitted triangles 4.93 M → 1.20 M; images identical between the direct and indirect G-buffer routes, shadows included. Frame time: reduced on the owner cases and dense scenes (below and the 11e/11f admissions), but **on the gate scene itself the default is 3.8–7.9% slower on GPU than the direct CPU route** (visibility resolve on a large, cheap ground plane), with CPU at parity after M7.12c. **Owner judgement requested.** |
| Material-only and one-primitive recooks hit unaffected children; deterministic parents; bounded memory; responsive cancel | Met (M7.9.4 matrix; M7.12 re-check). |
| Oversized models visible progressively without an upload hitch or corruption | Met for uploads (worst staged tick 1.78 ms for the 239 MB 930); the +7 present spike in large stagings remains open. |
| Visibility path resolves correct surface and motion data and shows a representative-scene benefit before production; packed deferred stays as fallback | Met (11b–11f; owner decision; `gbuffer` fallback). |

### Owner cases, before and after

GPU frame (ms), product route (TAA, auto-exposure, bloom), native 4K. "Before" is
phase-1 A (`1758e0d`, the start of M7 completion); "after" is the visibility
default at M7.12 (`m7c-712-owner`, before the M7.12c CPU fix, which does not move
GPU time by more than 0.5%). Cross-session; phase 1 used the hidden window.

| Case | Before | After | Change |
|---|---:|---:|---:|
| PC2 glass far (~4% of screen) | 4.246 | 2.124 | −50% |
| PC2 glass mid (~24%) | 5.429 | 2.752 | −49% |
| PC2 glass near (~58%) | 6.173 | 3.276 | −47% |
| PC2 glass fill (~95%) | 6.215 | 3.570 | −43% |
| PC3 no local light | 2.947 | 1.764 | −40% |
| PC3 point light 10 m | 5.387 | 3.25–3.35 (bimodal) | −38 to −40% |
| PC3 point light 40 m | 5.708 | 3.254 | −43% |
| PC3 point 10 m, unshadowed | 5.056 | 1.918 | −62% |
| PC3 point 10 m, Ultra | 6.263 | 4.689 | −25% |
| PC3 spot 10 m | 5.604 | 2.734 | −51% |

PC1 (many objects), wall frame and non-wait CPU (ms):

| Case | Wall before → after | Non-wait CPU before → after |
|---|---|---|
| 16× Carrera, all visible | 2.352 → 1.782 | 2.186 → 1.286 |
| 16× Carrera, half off-frustum | 2.557 → 1.433 | 2.436 → 0.968 |
| 16× Carrera, all off-frustum | 0.698 → 0.858 | 0.260 → 0.265 |
| 16× Alfa | 2.545 → 1.609 | 0.847 → 0.701 |
| 256-instance stress | 8.255 → 5.419 | 7.938 → 4.138 |

- The all-off case is the one regression: +0.16 ms wall, of which 0.04 ms is the
  visibility resolve's fixed cost on an empty screen. The rest is not attributed
  from cross-session runs (the G-buffer path measures 0.815 ms today).
- The owner's original reports: three cars at about 180 FPS (M6), and a point light
  taking about 300 → 220 FPS. The three-car gate scene now measures 1.68 ms GPU
  (static) and three Alfas (T-F1) 0.80 ms. On PC3 the point light takes the GPU frame
  from 1.76 to 3.25 ms (about 570 → 310 FPS of GPU time): faster in absolute terms
  than phase 1, but the light's relative cost is back, now as shadow filtering rather
  than cluster assignment (see risks).

### Candidate classification

From the parent register (`M7-gpu-scene-indirect-visibility.md`) and this plan:

| Candidate | Classification | Evidence |
|---|---|---|
| Persistent GPU scene, dirty updates | Production (M7.2) | parent plan |
| Hot/cold draw-data split | Production for GPU-scene records (ADR-0014, M7.1) | parent plan |
| Indexed indirect-count, geometry arenas | Production (M7.3/M7.4) | parent plan |
| Frustum culling | Production: opaque (M7.4), transparent conservative (M7.10.1/1b) | C: M7.10.1 |
| Screen-error LOD and hysteresis | Workload-selectable, LOD0 default (M7.5); works on the visibility path (11d) | parent plan; gate LOD case |
| Previous-frame Hi-Z occlusion | Workload-selectable, default off (M7.6) | parent plan |
| Independent main/shadow/probe visibility | Production (M7.7) | parent plan |
| UInt16 indices; cache/fetch reorder | Production (M7.3) | parent plan |
| Compact standard vertex | Deferred; needs its own ADR (M8 or visibility era) | M7.9.3e |
| Position-only shadow fetch | Production; a separate position buffer rejected | parent plan |
| Shadow/probe LOD thresholds | Experimental, not promoted | parent plan |
| Virtual Shadow Maps (M7.8) | **Carried** to post-M8, default off, compiling | parent plan; owner 2026-12-06 |
| Cluster assignment | Production: parallel (M7.10.2), subgroup reservation (M7.10.9) | C: M7.10.2, M7.10.9 |
| Steady-allocation removal | Production; zero steady allocations on every run | all pairs |
| Per-view derived math | Production (M7.10.7) | C: M7.10.7 |
| Opaque plan cost (GPU compaction, no host plan) | Production (M7.10.8b) | C: M7.10.8b |
| Parallel command recording | Deferred: recording is 0.014–0.044 ms; the plan was the cost | C: M7.10.8 |
| R5c.4e CPU classification | Kept whole (M7.10.10); revisit trigger now met, see risks | C: M7.10.10 |
| DirectXMath | Rejected (ceiling 0.05–0.11 ms on stress) | C: M7.10.11 |
| GLM SIMD | Not pursued (ABI layout risk) | C: M7.10.11 |
| LTCG/PGO | Not adopted (owner condition not met) | C: M7.10.11 |
| AVX2 tier, SoA kernel, conditional depth prepass, async compute | Not attempted; open | C: M7.10.11 |
| Hybrid-core scheduling; async I/O | Not attempted; no trace shows the bottleneck | digest |
| Shadow-geometry revisions, probe revision scope | Production (M7.10.5) | C: M7.10.5 |
| Perceptual "Auto" light range | Not built: cost proved range-independent after M7.10.2 | phase-1 report |
| Point/spot receiver bias; bilinear point compares | Production, feature tier (M7.10.6/6b, admitted 2026-12-01) | C: M7.10.6b admission |
| Narrow-penumbra filters (directional, spot, point) | Production, feature tier (owner 2026-12-06) | C: shadow filter entries |
| GPU device-loss diagnostics | Production; checkpoints on by default (owner), +0.5–1.3% | C: M7.10.D |
| Indexed visibility/material resolve | **Production default**, G-buffer fallback (M7.11f) | Visibility section |
| GPU-driven readback telemetry | Production (M7.12c, refactor) | M7.12c |
| bc7e BC7 encoder | Adopted (owner): veryfast iterate, veryslow production | C: BC7 spike |
| Kaiser mip filter (C1) and sRGB table (B1) | Production (owner accepted) | C: M7.9.2d/2e |
| Normal variance → roughness (C2) | Opt-in, off: failed the ground-truth check | C: M7.9.2f |
| Progressive texture publication; staged revisions and first publication; deferred uploads; texture parts | Production (M7.9.3c–e, M7.9.4b–d) | C: M7.9.3–4 |
| Demand-ordered streaming, texture eviction, sub-level parts, second transfer queue | Deferred | C: M7.9.3c, 4c, 4d |
| VRS, mesh shaders, RT shadows | Deferred to M9b/M8/M11 as planned | parent plan |

### Cook, residency and recook

- **Recook (Alfa, warm):** material-only 12.6 → 4.4 s, one primitive 12.3 → 4.6 s, one
  texture 13.0 → 4.4 s, geometry setting 14.2 → 7.3 s (M7.9.0 → M7.9.1b); a binary
  parsed intermediate (688 → 200 MB over 43 models); schema 8 parents reference
  texture children (Alfa parent 74.5 → 54.8 MB).
- **Cold cooks:** the 930 went from 141–152 s to 7.5–8.0 s (job graph M7.9.2a/b plus
  bc7e M7.9.2c); BC7 work 11,500 → 140 CPU-s for production quality.
- **Edit-case matrix (M7.9.4):** every case Met. Material/policy edits write only the
  parent and keep the resident arena; one texture writes one child; unchanged recooks
  are cache hits; superseded cooks cancel in 3.6–200 ms; the 239 MB 930 publishes
  staged with a 1.78 ms worst tick (synchronous publication: a 33–46 ms frame).
- **M7.12 re-check on the visibility default:** recook matrix all pass; publication
  matrix 15/15 with staged equal to synchronous captures and revise-0 equal to
  unrevised.

### Visibility-buffer decision

- **Decision (owner, 2026-12-13):** `--opaque-path auto` is the default and selects the
  visibility path when the device has buffer device addresses and fragment-shader
  barycentrics; `gbuffer` is the supported fallback. ADR-0006 "M7.11 outcome":
  decision point 4 taken, point 5 (fused raster/resolve) open.
- **Admission (five-process GPU frame):** three Alfas −1.54%, 16 Carreras −3.29%, 256
  Alfas −11.58%, Sponza nave −1.81%, all 5/5 pairs.
- **Where it loses:** scenes dominated by large, cheaply shaded surfaces (the M7.12 gate:
  +3.8% to +7.9%, 0.045–0.120 ms) and empty screens (+0.04 ms), because the resolve
  shades every covered pixel. The fused path is the remedy.

### Memory and VRAM

- Visibility payload: a 133 MB 4K transient per frame context, +255 MB committed graph
  memory on the car routes (+127.5 MB on Sponza; not reconciled). Persistent memory
  unchanged.
- Cluster light bounds: a 2 MiB transient per slot. Culled glass keeps its transparency
  targets resident.
- Staged revisions held a second arena until the swap; M7.9.4b removes it for unchanged
  geometry.
- Texture formats and sizes unchanged by the encoder and mip-filter work. No eviction
  yet.

### Images

- Refactor slices were byte-identical on the frozen set (F4-woit within its class) and
  owner sets. Feature changes and their image deltas: point/spot shadows (M7.10.6/6b,
  F5 only), narrow-penumbra filters, the Kaiser mip filter (distance detail, owner
  accepted), bc7e (under 1% of pixels, max 28/255) and the visibility path (isolated
  texture-LOD pixels, at most 24 levels; temporal tmRMSE within 0.0001).
- The M7.12 gate images (three cars, five cases) are identical between the direct and
  indirect G-buffer routes, including shadows of off-screen and occluded cars.

### Verification at M7.12

- Debug and Release ctest 127/127.
- Full qualification sweep `m7c-712-sweep` 41/41, including T01–T05 (TAA-on, exact
  envelope) and the visibility oracles.
- Gate admission (`m7c-712-gate`), owner cases (`m7c-712-owner`), the M7.12c timing pair
  (`m7c-712-fix-pair`), recook (`m7c-712`) and publication (`m7c-712-pub-validation`)
  matrices, all validation-clean with zero steady allocations.

### ADR changes

- ADR-0006: "M7.11 outcome (2026-12-13)" section; status line unchanged.
- No other ADR changed during M7 completion. ADR-0018 (HDR-referenced colour,
  Proposed 2026-12-14) is not an M7 change; it targets M9c.

### Remaining risks and carried work

- **M7.8 VSM** carried (above). Its last checkpoint: the GPU residency reference was
  rejected (10.5 ms); page raster and sampling not started.
- **Visibility path:** fused raster/resolve (decision point 5); the T-F1 p99 +3.1%;
  bandwidth and material-coherence measurements never reported; the 11a timing pair
  never run; the refraction-pyramid timing drop (0.024–0.054 ms) unexplained and not
  credited.
- **Point-shadow filtering cost:** +1.33 ms on PC3 at native 4K (of +1.49 ms for the
  light); sorted glass evaluates the filtered cube shadow per layer (+0.63 ms). A
  cheaper filter for glass, or shadow evaluation shared across layers, is the
  candidate; VSM (M7.8) changes the local-shadow representation anyway. Not fixed in
  M7; recorded so it is not lost.
- **M7.12c follow-up:** device-local count bins with a small copy-back (removes the
  +0.006–0.026 ms GPU trade-off).
- **R5c.4e revisit trigger met:** M7.11 is now the default. Forward-opaque and the
  selection highlight still read CPU visibility, so re-evaluate when M8 touches them.
- **Occlusion:** Hi-Z stays off by default, so hidden instances are drawn.
- **Anisotropic filtering:** no material sampler enables it (found from the owner's note
  on the 930 ground text at steep angles); a feature-tier follow-up.
- **Residency limits:** the parent is rewritten per edit; a one-primitive edit
  re-uploads the whole arena; one transfer queue; an 8K level 0 is one 67 MB part; the
  +7 present spike (8.3–8.9 ms) during large stagings is open; no DDC eviction.
- **Environment:** hidden-window MAILBOX present costs about 2.2 ms on this machine, so
  timing uses a visible window on the second monitor; the TaskSystemTests flake
  (background FIFO admission) recurs without a fix; device loss (nvlddmkm 153) is
  unexplained, with checkpoints on by default until a release decision; MSVC is pinned
  to 14.44 because 14.52 miscompiles `TaskRange`.
- **Notices:** bc7e's Apache-2.0 licence and NOTICE must ship (a third-party notices
  file is needed before M14).

## Post-acceptance follow-ups

### M7-AF — material texture anisotropic filtering (2026-12-14)

- **Finding (owner, M7.12):** the 930's ground lettering blurs quickly at steep angles
  and distance. No material sampler enabled anisotropic filtering: `SamplerDesc::maxAnisotropy`
  defaulted to 1 everywhere, although the device enables `samplerAnisotropy`. Grazing
  textures were filtered trilinearly only.
- **Behaviour:** material texture samplers follow a texture-quality anisotropy setting
  (1, 2, 4, 8 or 16; clamped to `maxSamplerAnisotropy`, 16 on the RTX 4090). The product
  default is 16x. It can be set from Project Settings > Textures (persisted as
  `texture_filtering.anisotropy` in `project.settings.json`) or `--texture-anisotropy`.
  It changes between frames, in the editor or a running game, with no graph rebuild or
  texture re-upload.
- **Architecture:**
  - RHI: `SamplerDesc::anisotropy` (`SamplerAnisotropy::Fixed` uses `maxAnisotropy`;
    `TextureQuality` follows the setting). The level is not part of the sampler's
    identity, so the M7.9 shared-texture cache (view key + sampler) never duplicates a
    texture when the level changes.
  - `TextureFilteringSettings.h` holds the default, validation and device clamp.
  - `IRenderBackend::setTextureAnisotropy` and `RenderBackendRuntimeInfo::textureAnisotropy`
    (applied level) and `maxSamplerAnisotropy`.
  - Only `planMaterialTextureCompatibility` marks samplers `TextureQuality`, and only for
    linear minification; authored nearest (pixel art) stays fixed. Shadow compare,
    render-target and post, depth-pyramid, LUT, environment, thumbnail and fallback
    samplers are unchanged.
  - Vulkan: the sampler cache keys on (descriptor, resolved level). A switch creates the
    new-level samplers first (so a failure leaves every texture on the old level), then
    moves live textures and rewrites only the sampler half of their descriptor slots
    through the fence-safe shadow table (`VulkanIndexedTextureTable::replaceSampler`; a
    slot showing the fallback keeps it). Replaced samplers stay cached until shutdown,
    because frames in flight and editor thumbnail descriptors may still reference them.
  - The visibility resolve samples with explicit gradients (`textureGrad`), which honours
    anisotropy, so both opaque paths, forward, transparency, shadow alpha-masks and probe
    captures get it.
- **Measurement route (owner, 2026-12-14):** `Get-M7REngineBaseArgs` pins
  `--texture-anisotropy 1`, so the frozen sets stay byte-identical; the sweep's product
  route uses 16. Run reports and capture sidecars name `_texture_anisotropy_N` in their
  quality settings only when it is on.
- **Fixtures:** `m7c_af_930_ground_{low,mid,standing}_v1` (owner-case manifest; tool keys
  `AF-930-ground-*`): the 930's lettering seen at about 4, 9 and 15 degrees above the
  ground from about 6 m.
- **Evidence:**
  - Debug and Release builds. ctest: Debug 125/127, Release 124/127. The failures are
    `CookSceneCliTests` and the `EngineOracle.shadow_indirect` tests: the cook-receipt
    path exceeds MAX_PATH in a `.claude/worktrees` checkout (known environment issue).
  - Pinned route, frozen set with sync validation (`m7c-af-frozen`, F5-hetero final-SDR
    rerun as `m7c-af-f5` from a short path): 22/24 byte-identical to `m7c-711f-base`, 0
    validation messages. F4-woit differs run to run as always and two runs of this build
    are inside the woit-order envelope; the baseline's woit images were pruned, so a
    cross-build envelope check was not possible.
  - Owner cases, final SDR, off against 16x (`m7c-af-owner-off`, `m7c-af-owner-16x`; crops
    in `out/m7r/captures/m7c-af-compare`): 38 of 42 change. The four identical are the
    views with no textured surface on screen. Changed pixels: Sponza nave 55% (11.6%
    by more than 2 levels), PC4 graze 15%, PC3 9%, 930 grazing views 4–6%, glass cases
    0.7–5%, PC1 0.03–1.8%.
  - Validation at 16x (`m7c-af-validation`: AF-930-ground-mid, PC1-911-n1-all,
    VB-sponza-nave, PC2-glass-mid, G-static): 0 messages.
  - **Ground truth.** Rendered at 15360×8640 with anisotropy off and averaged 4x4 to 4K in
    linear light (`--opaque-path gbuffer`; see the finding below). Compared with off and
    16x at 4K, scene-linear:

    | View | Lettering crop per-pixel RMSE off / 16x | 8×8 block MAE off / 16x | Changed blocks closer with 16x (whole frame) |
    |---|---|---|---|
    | low (~4°) | 0.0120 / 0.0056 | 0.00092 / 0.00020 | 69% |
    | mid (~8°) | 0.0117 / 0.0044 | 0.00092 / 0.00008 | 71% |
    | standing (~14°) | 0.0091 / 0.0038 | 0.00079 / 0.00010 | 70% |

    References `m7c-af-gt-truth2`, re-rendered after M7-VB16K: the first references
    (`m7c-af-gt-truth`) came from the 16K gbuffer path that M7-VB16K found corrupted.
    Against the corrected references the lettering figures are unchanged to four decimals
    and the whole-frame shares moved by at most one point.

    The lettering is legible at 16x and matches the reference; the fine grain 16x shows in
    the decal's tyre-shadow edge is in the reference too (texture detail, not aliasing).
    Whole-frame per-pixel RMSE over changed pixels is mixed (±5%), driven by speculars and
    unanti-aliased geometry edges common to both.
  - Five-process admission (`out/m9/timing/m7c-af-admission`): at most +0.025 ms GPU
    (930 grazing route, +2.2%), +0.004 to +0.006 ms on F1 and 16 Carreras, none on F5,
    F7 and Sponza; CPU, memory and counters unchanged (FRAME_BUDGET "M7-AF").
  - Qualification sweep `m7c-af-sweep`: 41/41 pass, 0 validation messages. Against
    `m7c-712-sweep` every entry is identical except O04 (profiler range-name order) and
    T03 (the owner-case manifest hash: the AF fixtures were added).
  - **Sweep bug found and fixed (pre-existing since M9.7):** `Run-QualificationSweep.ps1`
    appended the pinned route after each entry's own flags, and the later flag wins, so
    T01–T05 (added at M7.12 as the TAA sweep entries) ran with TAA off, manual
    exposure and bloom off; their M7.12 images were the pinned route. The pins now come
    first. `m7c-af-sweep-t` reruns T01–T05 on the real product route (TAA, auto-exposure,
    bloom, 16x): 5/5 pass, 0 validation messages, T05 still matches T04. It is the new
    baseline for those five entries; the other 36 entries do not override the pins and
    are unaffected.
- **Finding (pre-existing, not this slice):** at 15360×8640 the visibility path lost the
  device in its first frame; the M7.12 build (`32c8e46`) failed the same way. Fixed in
  M7-VB16K below, which also showed the 16K gbuffer path was silently corrupted; the
  ground-truth figures above use references re-rendered after that fix. Supersampled
  references rendered before M7-VB16K above about 4 GiB of transient memory (the
  M7.9.2f C2 check at 15360×8640 among them) should not be trusted. The C2 check has
  been re-run since: its result holds (M7.9.2f, "Re-check after M7-VB16K").
- **Classification:** feature tier; **accepted by the owner 2026-12-14**. 16x is the
  product default; the measurement route pins 1.

### M7-VB16K — transient alias heaps capped at 4 GiB (2026-12-14)

- **Symptom:** at render extents from about 10960×6120 up, the default visibility path
  lost the device in its first frames (`VK_ERROR_DEVICE_LOST`, device fault
  `read-invalid`). Found while building 15360×8640 supersampled references for M7-AF.
- **Cause:** render-graph aliasing places every transient image of a frame context in
  one dedicated alias allocation, which passes 4 GiB at these extents (one 8–18 GB heap).
  On the reference GPU and driver (RTX 4090, 617.42), images bound 4 GiB or more into a
  single allocation do not behave: the gbuffer path at 16K was **silently corrupted**
  (four runs, four different images; 21% of pixels, everything below row 2875, wrong),
  and the visibility path, whose resolve dereferences triangle identities read from such
  an image, followed garbage indices and faulted. Host-side sizes and offsets are 64-bit
  and the planner's placements never overlap live ranges; with
  `--render-graph-aliasing off` (one allocation per image) both paths render correctly
  and deterministically. Bisection: 10880×6120 passes and 10960×6120 fails exactly when a
  G-buffer target moves to or past the 4 GiB offset; moving it to start exactly at 4 GiB
  (no straddle) still fails.
- **Fix:** `AliasingOptions::maximumHeapBytes` (backend-neutral planner option): no heap
  grows past the cap; a resource that does not fit opens another heap, and one larger
  than the cap gets its own. The Vulkan executor sets 4 GiB. 16K plans now use four or
  five heaps of at most 4.28 GB instead of one.
- **Evidence:**
  - 15360×8640: gbuffer path `4ec951ab` twice, equal to the unaliased image; visibility
    path `ef265dc6` twice, equal to its unaliased image (previously device lost);
    10960×6120 renders. Vulkan validation on PC3-nolight and AF-930-ground-mid at 16K,
    scene and final SDR: 0 messages.
  - 4K is unchanged: alias plans with and without the cap are byte-identical on PC3, the
    Sponza nave, G-static, PC2-glass-fill and PC1-stress256 (pinned route) and on PC3 and
    Sponza with the product route (largest 4K heap 0.57 GB), and so are their images.
    Frozen set with sync validation (`m7c-vb16k-frozen` against `m7c-af-frozen`): 22/24
    byte-identical, F4-woit within its envelope, F5-hetero final SDR equal to
    `m7c-711f-base`; 0 validation messages.
  - Timing pair not run: the 4K plans, and so the allocations and GPU work, are identical;
    the only added work is one comparison per placement at graph rebuild.
  - `RenderGraphAliasingTests` "Maximum heap bytes" (cap respected, aliasing kept within
    a heap, oversized resource alone, unreached cap changes nothing, random graphs valid);
    Debug 125/127 and Release 124/127 (the known worktree MAX_PATH failures only).
- **Not established:** the hardware or driver mechanism behind the 4 GiB limit. The cap is
  the workaround; revisit if a driver update or VMA guidance explains it, or if another
  vendor needs a different value.
- **Classification:** bug fix, refactor tier at 4K (plans and images identical);
  **accepted by the owner 2026-12-14**, together with the C2 ground-truth re-check
  (`2ed1b0d`, decision holds). Raw evidence pruned to summaries on acceptance.

