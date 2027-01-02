# M8b - Cluster streaming and geometry follow-ups

- Status: **In Progress** (plan approved by the owner 2026-12-30, including the
  Phase A node-bounds format step and the procedural dressed scene instead of
  Bistro). Phase A (M8b.1, M8b.2) done; waiting at owner gate 1.
- Lead: M8b milestone lead (Claude Code). Lead prompt:
  `docs/milestones/M8b-task-lead-prompt.md`.
- Entry hand-off: `docs/milestones/M8-to-M8b-handoff.md` (23 known problems, cited
  below as "item N").
- Branch: `m8b-cluster-streaming` from `main` at `6f800a4`; one pull request into
  `main`. Lane worktree: `C:\ir-m8b`.
- ADRs: ADR-0003, ADR-0006 (point 5), ADR-0010, ADR-0014, ADR-0015, ADR-0016,
  ADR-0017, ADR-0019, ADR-0020 (Rejected). New: **ADR-0021 paged cluster format**
  (to be written in M8b.3, owner gate 2).
- Dependencies: M8 cluster DAG, M7.9 residency and publication.
- Last updated: 2026-12-30.

## Objective and user-visible outcome

M8 draws Nanite-class cluster geometry with everything resident. When M8b is
accepted:

1. Scenes whose cluster geometry exceeds a set memory pool render at native 4K with
   bounded memory. Detail may arrive late under fast motion; there are no holes,
   cracks or flicker, and no visible popping.
2. Cluster shadow casters fit the 1.00 ms shadow row on moving Intel Sponza (today
   1.35 ms against 0.62 ms indexed), cast one-sided by material, and are selected
   through an interface M7.8 Virtual Shadow Maps can call per dirty page set.
3. Clustered captures are byte-repeatable from run to run.
4. Coarse levels carry their own positions and attributes, so the dark crease pixels
   (item 14) go away and thin, disconnected geometry (item 1) can be treated.
5. Dressed scenes with thousands of cluster instances and heavily occluded scenes are
   measured against the indexed path, with mirrored instances correct.
6. Streaming can be switched off (everything resident, today's behaviour), the indexed
   path stays, and with the cluster path off the frozen images are unchanged.

## Current context (audited 2026-12-30 at `6f800a4`)

Source was reinspected; the three read-only audits are summarised here. Line numbers
are as of `6f800a4`.

### Cook and format

- `buildModelClusterDag` (`src/assets/model/ModelClusterBuilder.cpp:42-159`) calls
  `clodBuild` and `clodBuildHierarchy` from the pinned meshoptimizer v1.3
  (`9e1f07b1`). Normals weighted 0.5, texCoord0 protected, hierarchy width 8,
  permissive simplification on, border dilation off. Primitives build serially.
- Child artifact `iridium.model-clusters`: section `MCD1` schema 1, builder ABI 2,
  cooker feature string `model-clusters-v1`. Parent model schema 9 with `MCR1`.
- GPU layout (`src/renderer/rhi/GeometryClusters.h`, layout ABI 2): 32-byte header,
  96-byte cluster records (two spare words), `uint32` vertex references into the
  primitive's 72-byte vertex stream, `uint8` local indices, 32-byte nodes, 8-byte
  group ranges. The GPU record does not store the cluster's group.
- The pinned meshoptimizer already has `meshopt_simplifyWithUpdate`
  (`meshoptimizer.h:564`), which moves positions and attributes while simplifying.
  `clusterlod.h` exposes no switch for it, so per-level attributes need either a
  change to how we drive clusterlod or our own driver of the same loop. This is an
  ADR-0021 question.

### Runtime

- The loader builds **one CPU blob for all of a model's primitives** and uploads it as
  `GeometryArenaStream::Clusters` through the M7.9 staged path in 4 MiB parts. The
  cluster feature uploads no geometry itself.
- `VulkanClusterGeometryFeature.cpp` is 1,807 lines (`.h` 535). Passes: `vgeo.select`,
  `visibility.raster`, `vgeo.reselect`, `vgeo.raster.late`. Traversal is a root seed
  then 16 fixed steps over two node queues with indirect dispatch.
- Selection compacts with plain atomic appends in six places (visible lists, retest,
  software list, late lists, shadow lists, node queues).
- Shadow selection (`vgeo_shadow_select.comp`) tests every cluster of every clustered
  caster per view: no instance cull, no hierarchy, no occlusion, no cone test.
- Cluster caster pipelines set `VK_CULL_MODE_NONE`
  (`VulkanClusterGeometryFeature.cpp:376`); the compute shadow rasterizer culls no
  face either.

### Corrections and findings beyond the hand-off

These were not in the lead prompt or the hand-off and change the plan:

1. **One-sided casters need more than a cull-mode change.** List class 2 (opaque
   two-sided) is reused as the shadow software-raster list
   (`vgeo_common.glsl:92`); the compute shadow rasterizer has no facing test; and the
   cluster shadow pipelines are shared by directional, spot and point views with a
   clockwise front face, while indexed point faces use counter-clockwise
   (`VulkanPointShadowPools.cpp:369`).
2. **Ordering the mesh lists alone will not make images repeatable.** The software
   rasterizer breaks equal-depth ties by a triangle name whose low 20 bits are the
   list slot, which the race assigns. The software list must be ordered too.
3. **More than lists is allocated with no clustered model** (item 19 is wider than
   stated): about 140 MiB of lists and queues at start-up, plus the 8-byte-per-pixel
   buffer (about 63 MiB at 4K) and two depth pyramids (about 21 MiB) on the first
   `plan()`.
4. **Invalid or stale cluster children fall back to the indexed path silently**
   (`ModelClusterRuntime.cpp:121-124` discards the diagnostics). The paged format
   advances versions, so this must become a visible diagnostic.
5. **`Compare-DenseCaptures.py` applies no tolerance and gives no pass or fail.** The
   "clustered captures use `depth-tie`" rule exists only in documentation.
6. **The M7.9 scheduler is not generic.** The Vulkan layer (deferred batches, range
   uploads, tickets) suits pages; `AssetManager::streamTextures` owns the 64 MiB / 1 ms
   budget privately.
7. **`enqueueBufferRangeUpload` is contracted for never-written ranges**
   (`VulkanUploadContext.h:94-98`). A pool that reuses evicted slots needs that
   contract widened on purpose.
8. **Deferred upload batches allocate on the heap** each frame they run
   (`VulkanUploadContext.cpp:528-529`), which breaks zero steady-frame allocations
   while streaming.
9. **No ranged or asynchronous file read exists.** Artifacts are read whole and
   SHA-256 checked.
10. **Hierarchy nodes carry level-of-detail bounds, not geometric bounds**, which is
    why nodes are not culled today (item 6). Node culling needs a geometric bound per
    node, a cooked-format change.
11. The main checkout's `out/build/x64-release` predates M8; baselines are built in the
    lane worktree. The frozen sets `m8-vis` and `m8-gb` exist in the main checkout's
    `out/m7r/captures`.
12. D9025 probably has a second source: meshoptimizer's `/W4` against our `/w`
    (to confirm from a build log).

### Numbers to plan with

- Cluster data, all resident: Washington 213 MB (279,678 clusters), mammoth 434 MB
  (575,720), Intel Sponza 47 MB (62,780 over 401 primitives). Vertex streams on top
  at 72 bytes a vertex.
- Cook times: Washington 65 s, mammoth 143 s, Intel Sponza 55 s.
- Moving Intel Sponza shadows: 21,300 clusters selected over four cascades, 251,000
  tested.

## Invariants

The hand-off contracts and the ADRs are authoritative. In particular:

- One GPU scene and identity model (ADR-0003, ADR-0014). Cluster, page and primitive
  identity are stable; GPU slots are transient.
- Mesh and compute emitters produce the same visibility payload (ADR-0019). The
  resolve, deferred lighting and every G-buffer consumer are unchanged.
- Velocity from every opaque writer; level-of-detail and residency changes do not
  invent motion.
- Shared material shading through the packed records and shared includes. A branch
  added to a shared shader is timed on a route that does not take it; loops get
  run-time bounds.
- The measurement route keeps `--geometry-path indexed`; the TAA-off frozen set stays
  identical to `m8-vis` / `m8-gb`. New pins go into `Get-M7REngineBaseArgs`.
- Declared graph passes and resources only; no `waitForAllFrames`, no blocking
  uploads; zero steady-frame allocations on the timing routes, streaming included
  (median and maximum).
- One readback only: the page-request readback, recorded as a deliberate exception.
- Every image-changing feature has a switch and, where it is a matter of degree, a
  level, in project defaults. Disabled is byte-identical to absent.
- Files stay under 2,500 lines; new code goes in feature owners; no test hooks in
  core interfaces.
- Cooks are byte-deterministic and thread-count independent. Old products are
  rejected and recooked, never guessed.

## Scope and non-goals

In scope: the director decisions 1-9 of the lead prompt.

Out of scope: M7.8 VSM itself; M11 CLAS and ray tracing; M10b, M10, M9b; transparent,
skinned or deforming clusters; neural texture compression; the carried TAA items and
the Porsche mixed-class glass defect; forward-opaque in the visibility resolve (item
16; findings recorded for M10/M12).

Not adopted: GPU work graphs, displaced micro-meshes, any Unreal source. NVIDIA
`vk_lod_clusters` is a reference only; copying from it needs owner approval.

## Design and data flow

### D1 View-generic caster selection (M8b.1)

One selection path serves every light-space view:

```text
selectCasters(views[], casters, policy) -> per-view visible cluster lists
  view   = clip transform, clip planes, projection kind (ortho | perspective | cube face),
           texel error scale, target extent, optional occlusion source
  policy = error threshold in texels, sidedness handling, raster route (mesh | hybrid)
```

- **Instance cull, then hierarchy.** Each (view, caster) pair is tested by its
  instance bound first. Survivors seed the same node traversal the main view uses,
  with (view, item, node) queue entries, so a cascade no longer touches every
  cluster.
- **Node culling** needs a geometric bound per node (finding 10). The node record
  grows by one sphere. This is a small cooked-format step (builder ABI 3, layout
  ABI 3, feature string `model-clusters-v2`) taken in Phase A, so clustered fixtures
  recook once here and once more for the paged format. The main view uses the same
  bounds for node frustum and occlusion culling (item 6).
- **Caster occlusion** is a measured candidate behind a switch, adopted only where it
  is provably fail-visible. Two forms are tried: culling casters that cannot reach
  the receiver depth range of the view, and a light-space depth pyramid of the last
  drawn caster depth with a retest pass. Cascades that are cached are not culled
  against anything that can change while they are cached.
- **One-sided casting.** First find the cause of the lit patches (item 2): one Intel
  Sponza primitive, level 0 only, drawn both ways into one cascade, bisecting on
  facing per triangle against the indexed draw. Then give two-sided classes and the
  software list their own list classes, add the facing test to the compute shadow
  rasterizer, and take the front-face convention from the view kind (point faces
  differ, finding 1). If the cause is in the DAG, fix it in the cook.
- **Interface for M7.8 (as built in M8b.1).** A caster set is planned with
  `planShadowCasters(kind, frame, primitives, scene, views)` and selected with
  `recordShadowSelect(kind, cmd, frame)`; each view is then drawn inside its own
  rendering scope with `recordShadowView(kind, cmd, frame, key)`. A view
  (`VulkanClusterGeometryFeature::ShadowView`) is a world-to-clip matrix, an
  orthographic texel size or a perspective position and focal scale, an owner key, a
  **clip rectangle** in NDC (casters outside it are not selected), a **per-view
  error in texels** (zero takes the set's), an excluded instance and the front-face
  winding. The GPU reads the views from one buffer (`VgeoShadowView`, 128 bytes), so
  one seed dispatch and one traversal serve every view of the set. VSM passes one
  view per dirty page set: the page rectangle as the clip rectangle and the page's
  texel density as the error scale. What VSM still needs and M8b does not build: a
  set kind of its own (capacity and list sizes), and a draw entry that binds its
  page-table state. The interface is recorded again in the M7.8 hand-off.
- **File split first.** `VulkanClusterGeometryFeature.cpp` is split into resources,
  main selection, caster selection and raster units before any of this lands, as a
  behaviour-preserving refactor.

### D2 Deterministic draw order (M8b.2)

Every racy append that reaches an image is replaced by an ordered result: the main
visible lists, the late lists, the software lists and the shadow lists. Node-queue
order may stay racy provided the lists built from it are ordered.

Two candidates are built far enough to measure, and the cheaper one is kept:

- **Count, prefix sum, scatter** keyed by a stable (work item, cluster) order.
- **Sort** the visible lists by that key after selection.

Completion: two runs of every clustered fixture are byte-identical;
`Compare-DenseCaptures.py` gains a pass/fail mode; the `depth-tie` class is retired
for clustered captures or its remaining use is justified in the log. The cost is
measured at gate 1 with the shadow fix.

### D3 Lazy allocation (M8b.2)

Lists, queues, the pixel buffer and the pyramids are created when the first clustered
model becomes resident, not at start-up or first `plan()`. With no clustered model
the feature holds no device memory and declares no passes.

### D4 Paged cluster format (M8b.3, ADR-0021, owner gate 2)

The ADR is written and approved before implementation. It will decide, with
measurements from a cook-side prototype on Washington, mammoth, Intel Sponza and
Lucy:

- **Page size** (64 to 128 KiB studied) and what a page holds: whole groups' clusters
  with their own vertex data, border vertices duplicated, so a page decodes, draws
  and builds acceleration structures on its own.
- **Vertex duplication cost** against today's shared stream.
- **Per-level positions and attributes**, produced by simplification that updates
  vertices (`meshopt_simplifyWithUpdate`), and how clusterlod is driven to do so.
- **On-disk encoding** (quantization that decodes losslessly to the fp32 a CLAS build
  reads, plus general compression), and the **resident GPU format**, each by
  measurement. Any compression library is put to the owner first.
- **Decode** on the GPU at install or on the CPU task system.
- **CLAS mapping** for M11: which clusters of a page form which builds, and the
  stable identity each build keeps across eviction and return.
- **Versions**: model schema 10, a new child section and feature version; older
  children are rejected with a visible diagnostic (finding 4).

Structure that does not depend on those measurements:

- A small, always-resident part per model: hierarchy nodes, group records, a page
  table, and the **root pages** (the coarsest levels).
- Each cluster records the page of the group it refines to, in the record's spare
  words, so selection can test residency without touching the page.
- Resident-everything mode installs every page at load and renders from the same
  format; the shared-stream cluster path is removed once this matches.

### D5 Streaming (M8b.4)

- **Selection with partial residency.** A cluster is drawn when its parent error is
  above the threshold and either its refined error is at or below it or its refined
  group's page is not resident. Every cluster produced from one group shares that
  refined group, so the decision is consistent across a group boundary and the cut
  stays crack-free. Traversal does not descend into a node whose page is absent; it
  records a request with the node's projected error as priority.
- **Request readback.** A per-page priority word is written with `atomicMax` and a
  per-page touched bit is set; a compute pass compacts the highest-priority requests
  into a fixed-size list. The list and the touched bits are copied to a host-cached
  buffer per frame slot and read once that slot's fence has retired (the existing
  VSM page-request readback is the template). Fixed maximum size, overflow counted.
- **Streamer.** Priority from projected error and request age. Least-recently-used
  eviction that never evicts a page with a resident child. Root pages are never
  evicted. The pool budget is a project setting with a measured default.
- **I/O.** A new page-ranged reader with a per-page checksum, run as background tasks
  (ADR-0015); the main thread polls completion each tick and never waits.
- **Installs** go through the M7.9 deferred batches and tickets. Three changes to
  that machinery, each a deliberate, recorded step (findings 6-8): a shared per-tick
  budget object that textures, staged revisions and pages all spend; a widened
  range-upload contract for reused pool slots, with slots returned to a free list
  only after the frames that could read them have retired; and reusable storage for
  deferred batches so streaming frames allocate nothing. Tickets are tracked per
  page, not per buffer.
- **Page table publication** is atomic per frame: a page becomes visible to selection
  only when its ticket is visible, and is withdrawn from selection before its slot
  is reused.
- **No popping.** Refinement arrives level by level because a child is never resident
  without its parent. An arrival blend (dither or geomorph) is built only if the
  evidence shows a visible switch, as a measured candidate with a switch.
- **Debug views** of residency, requests and pool use.

### D6 Geometry follow-ups (M8b.5)

- Thin geometry (item 1), in the director's order: coverage-preserving simplification
  or border dilation for flagged primitives, then an area-aware error; "leave it on
  the indexed path" stays the fallback. Judged by the owner's eye at gate 3.
- Indexed LOD chains cooked from uniform cuts of the DAG (item 17).
- A cluster/level colour view by lookup from the resolved triangle, without widening
  the payload (item 8).
- Orthographic level-of-detail projection and frustum test (item 9).

### D7 Scale (M8b.6)

- Two committed procedural generators: a dressed scene with thousands of cluster
  instances (local scans and Intel Sponza pieces, referenced, never copied), and a
  heavily occluded scene (city block or interior maze).
- Instance-level culling as the evidence demands.
- Mirrored opaque instances correct on both paths (item 12): a flipped front face on
  the indexed and mesh pipelines and a sign in the software rasterizers.
- The no-mesh-shader fallback tested by forcing the capability off, with a log line
  (it is silent today), and cluster data not loaded when it cannot be drawn.
- Editor: catalog-loaded clustered models run live; UI for `generate_clusters` and
  the streaming settings; geometry path and streaming as project settings.
- The D9025 warning (item 10).

### D8 Phase E prototypes (M8b.7)

Displacement / tessellation on the DAG and foliage at scale are prototyped only far
enough to give the owner images and a cost estimate for the gate 4 scope decision.

## Vertical slices

Each slice is explained in plain terms when it starts, committed and pushed when
accepted, and its raw evidence pruned.

| Slice | Content | Completion |
|---|---|---|
| **M8b.0** | Audit, this plan, Release build in the lane, frozen-set identity against `m8-vis` / `m8-gb`, cluster-path repeatability baseline (how many pixels differ run to run, per fixture). | Plan approved by the owner. |
| **M8b.1** | Split the feature file. Geometric node bounds (recook). Hierarchical, view-generic caster selection; node culling in the main view; caster occlusion candidate; one-sided casting. | Shadow images match indexed casters within the agreed tolerance on Intel Sponza and the scans; traversal on/off identity holds; validation clean. |
| **M8b.2** | Ordered compaction; lazy allocation; comparison tool pass/fail. | Clustered captures byte-identical run to run. **Owner gate 1**, with the one early timing run (asked for first). |
| **M8b.3** | ADR-0021 with prototype measurements. **Owner gate 2.** Then the paged cook with per-level attributes, determinism and cook-time numbers, and resident-everything rendering from pages. | Streaming-off images match the M8 path within tolerance; the per-level attribute change shown to the owner. |
| **M8b.4** | Partial residency in selection, request readback, streamer, installs through M7.9, debug views. | A small pool renders without holes or cracks on every fixture; zero steady-frame allocations. |
| **M8b.5** | Thin geometry, DAG-derived indexed LODs, cluster/level view, orthographic views. | Evidence images per item. |
| **M8b.6** | Scene generators, instance culling, mirrored instances, no-mesh-shader fallback, editor. | **Owner gate 3**: streaming eye check. |
| **M8b.7** | Phase E prototypes. | **Owner gate 4**: timing go-ahead and scope decision. |
| **M8b.8** | Qualification, completion report, `M8b-to-M7.8-handoff.md`, roadmap and budget updates. | Milestone accepted. |

Rollback for every slice: its switch off restores the previous behaviour;
`--geometry-path indexed` is always available.

## Delegation and integration

The lead owns integration. Subagents do read-only audits, the cook and determinism
harnesses, scene generators and isolated shaders. Any parallel writer gets its own
worktree (at most two lane worktrees). Never two concurrent writers on the GPU-scene
and RHI headers, `GeometryClusters.h`, the selection and raster shaders, the model
product schema, the graph and executor, or CMake.

## Verification

- Build Debug and Release; `ctest` on both; Vulkan validation on the clustered
  fixtures at each slice.
- Reference checks from the hand-off (section 4) at each slice: traversal off against
  default, occlusion off against default, and the frozen set against `m8-vis` /
  `m8-gb`. The frozen set is run on every slice that touches shared code (M8 missed
  it for nine days).
- Shadow correctness: cluster casters against indexed casters per light type.
- Streaming: a deliberately small pool (hundreds of MB) on Washington, mammoth, Lucy,
  the dressed scene and the occluded scene; the M9 reference-based motion metric
  extended to the clustered fixtures (item 21); moving-camera work on `*_sway`-style
  fixtures with a late capture proving the model is in view (item 20).
- Cook: byte-identical children in-process, across processes, at 1, 8 and 32 threads,
  and Debug against Release.
- Timing is batched to gate 4 (trimmed protocol, asked for first, run time
  estimated), except the shadow fix at gate 1. The allocation column, median and
  maximum, is read on every summary (item 23). Hidden-window timers are used only to
  bisect.
- Disk: cook caches for streaming fixtures stay under the lane's `out/`, their size
  is reported at each gate, and they are pruned with the evidence.

## Risks, fallback and rollback

| Risk | Response |
|---|---|
| The lit-patch cause is not found. | Two-sided casting stays for the affected classes, recorded; hierarchy and occlusion culling alone must then carry the shadow row. |
| Ordered compaction costs more than it is worth. | Measure both candidates; if neither is cheap, order only what reaches the image and report the cost at gate 1 for a decision. |
| Vertex duplication inflates memory beyond the saving. | ADR-0021 measures it before the format is fixed; quantization and page layout are the levers. |
| Per-level attributes need a clusterlod change. | Drive the same loop from our own code or carry a recorded local change to `clusterlod.h`; decided in the ADR. |
| Widening the upload contract introduces a use-after-evict. | Slots are freed by GPU completion serial; validation and a deliberately tiny pool run in every streaming check. |
| Late pages pop visibly. | Priority and prefetch first; an arrival blend as a switched candidate. |
| Two recooks of large scans (node bounds, then pages). | About four minutes of cook per pass for the three scans; accepted. |
| Scope: nine decisions plus Phase E. | Phase E is prototype-only until gate 4. |

## Open questions for the owner

1. **Bistro.** The plan uses the procedural dressed scene and does not convert Bistro.
   Say so if you want Bistro as the dressed-scene reference; that needs a decision
   between Blender's command line (external, run by hand) and assimp (linked).
2. **Compression library.** None is proposed yet. ADR-0021 will bring a specific
   proposal with its licence and measurements if the prototype shows it is worth it.

## Decision log

- **2026-12-30 - M8b.0 audit.** Findings 1-12 above recorded. Lane worktree
  `C:\ir-m8b` created from `main` at `6f800a4`. Node culling requires geometric node
  bounds, so Phase A carries a small format step and a recook ahead of the paged
  format; this is a lead decision within director decision 1, open to the owner's
  veto at plan approval.

- **2026-12-30 - M8b.0 baselines** (lane `C:\ir-m8b`, Release, unmodified code at
  `395d9e8`).
  - Tests: 160 of 160 pass in the lane (the short path avoids the worktree failures).
  - Frozen set against `m8-vis` and `m8-gb`: identical on every fixture except
    **F6-probecap**, which is not repeatable on unmodified code. Three runs gave two
    different scene-linear images and two different final-SDR images; the runs differ
    from the baseline and from each other by 7 to 25 pixels, at most 0.00024
    scene-linear. This is pre-existing (finding 13) and predates this branch. It is
    investigated with the ordering work in M8b.2 (the probe-capture fixture drew
    differently from M8.7c on); until then F6-probecap is compared by difference, not
    by hash.
  - Cluster-path repeatability, three capture runs of the 31 dense fixtures
    (`--geometry-path virtualized`, final SDR, 4K): the scans, spheres, terrain and
    ivy are byte-identical run to run. Not repeatable: `intel_sponza_mid` (max
    52/255), `intel_sponza_far` (49 to 51), `intel_sponza_cut` (27),
    `intel_sponza_walk` (0 or 38), `intel_sponza_close` (0 or 2),
    `khronos_sponza_plants` (43) and `thin_mid` (0 or 1); every one below 0.005% of
    pixels and none with pixels over 8/255 at the reported precision. These seven are
    the acceptance list for D2.
  - Lane cook cache `out/m8/ddc`: 6.86 GB (31 fixtures' models, clustered).
    Evidence: `out/m8b/*.log`, `out/m8/captures/m8b0-c1` (images kept as the M8b.1
    cluster-path reference), `out/m8/captures/m8b0-c2..c3` and
    `out/m7r/captures/m8b0-*` (pruned to summaries).

- **2026-12-30 - Plan approved.** The owner approved the plan, the Phase A
  node-bounds format step with its recook, and the procedural dressed scene instead
  of Bistro. M8b.1 started.

- **2026-12-30 - M8b.1: cause of the lit patches found (hand-off item 2).** One-sided
  cluster casters leaked light on Intel Sponza because of the cook, not the draw.
  - *Bisect.* Clusters at full detail only, drawn one-sided, match the indexed
    casters exactly (0.000% of pixels over 8/255), so winding, front face and
    sidedness are right. The leak appears as soon as any simplified cluster is
    allowed, at every threshold from 0.0001 to 1 texel (0.26% of pixels each time),
    which is why M8 saw no dependence on the level of detail.
  - *Cause.* meshoptimizer's "sloppy" fallback, which `clusterlod` runs when ordinary
    simplification cannot reduce a group. It merges vertices on a grid, ignores
    topology and drops the triangles that collapse, and its reported error does not
    see removed area. On Intel Sponza's upper-floor slab (primitive 361: a flat sheet
    of 84 triangles in which every tile has its own texture coordinates, 136
    vertices at 68 positions) ordinary simplification is stuck on the seams, the
    fallback removes the border tiles, and the group's error comes out as about one
    micrometre. The slab loses 39% of its upward-facing area (176.7 to 107.2 square
    metres) in every simplified cut. Two-sided casters hid it because the vault
    ceilings below the slab cast in its place.
  - *Evidence.* `IridiumInspectCookedModel <artifact> --cluster-facing-analysis
    rebuild` rebuilds each primitive's hierarchy under several settings and reports,
    for cuts at fixed object-space errors, the facing area lost against full detail.
    Intel Sponza, area lost in cuts at up to 1 mm of error: 138.9 square metres with
    the fallback (the same with permissive simplification off or fold preservation
    on), **0** with the fallback off.
  - *Decision.* `ModelClusterBuildSettings::sloppyFallback` defaults to **0**. Cost,
    as triangles in the coarsest cut (what a far view still draws): Intel ivy 62 to
    220,111 of 5.07M; Intel Sponza 21,088 to 31,473; Khronos Sponza 6,567 to 13,741;
    terrain, sphere and thin detail unchanged. A stuck group now stays at its level
    instead of being thinned. Re-enabling the fallback safely needs an error that
    measures removed area (the M8 log's option (c) for thin detail); that belongs to
    M8b.5 with the thin-geometry work.
  - *Second defect, also fixed.* Simplification leaves some triangles facing against
    the surface they replace; their share of area grows level by level (Intel Sponza:
    0.02% at level 2, 0.2% at level 4, 8 to 29% at the two coarsest levels). `orientToSource` (default on) turns round a simplified
    triangle that faces against the original triangles' winding at all three of its
    corners. Level 0 is never changed. It was not the cause of the visible leak, but
    it is the same class of hole in any one-sided view, the main view included.
  - Cook versions: builder ABI 3, child schema 2 (`model-clusters-v2`), GPU layout
    ABI 3 (nodes are 48 bytes: a culling sphere per node). One recook.

- **2026-12-30 - M8b.1 done: view-generic hierarchical caster selection, node
  bounds, one-sided casting.**
  - *Built.* `VulkanClusterGeometryFeature.cpp` split into resources, main selection
    and casters (plus a shared private header) as a behaviour-preserving first step.
    Every hierarchy node carries a culling sphere (cooked). Caster selection reads a
    buffer of view records and runs one seed dispatch (a thread per view and caster)
    and the 16-step traversal for all views of a set at once, sharing the main
    view's node queues; nodes are cut by error and culled by the view's clip
    rectangle and depth range. The selection that tests every cluster stays as the
    reference under `--geometry-traversal off`. One-sided materials cast one-sided
    (`--geometry-shadow-one-sided on|off`, default on): mesh pipelines per front
    face (point-light faces are counter-clockwise), a facing test in the compute
    shadow rasterizer, a fifth list per view for the software casters, back-face
    cone culling of casters, and mirrored instances drawn two-sided. The main
    view's traversal now frustum-culls nodes too (item 6, frustum part). A cluster
    child that is missing or of another format prints a diagnostic (finding 4).
  - *Caster occlusion.* The depth-range form is in and exact: a caster wholly
    outside the view's depth range is clipped by the raster anyway. The light-space
    depth pyramid with a retest pass is **not built**; it needs each shadow owner's
    rendering scope split in two and a pyramid per view, and whether it pays is a
    timing question, so it is decided on the gate 1 shadow numbers.
  - *Checks (Release, hidden window, 4K final SDR, validation on, 0 messages
    everywhere).* Share of pixels differing by more than 8/255, 31 dense fixtures:
    one-sided against two-sided casters at most 0.002%; traversal against the
    reference selection at most 0.002% (only on the fixtures that are not repeatable);
    cluster against indexed casters at most 0.014% except `sphere_transforms` 0.174%;
    main-view node culling against without 0.000%. Intel Sponza against the M8b.0
    baseline at most 0.005% (the one-sided leak was 0.26%). Spot and point Alfa
    fixtures: one-sided and two-sided byte-identical, against indexed casters
    0.000%. The probe fixture's image is the same with cluster and indexed casters.
    Tests 160 of 160. Frozen set against `m8-vis`: identical except F6-probecap,
    which gives the same two hashes as on unmodified code (finding 13).
  - *Counters.* `sphere_transforms`, four cascades: 89,372 clusters tested for
    685,360 candidates (the reference tests all of them).
  - *Thin detail improved by the cook change.* Against the indexed image the
    grass-like fixture was 0.6%, 2.8% and 4.0% of pixels off (close, far, mid) with
    the M8 cook and is 0.007%, 0.10% and 0.09% now: the fallback was what thinned
    it. This overturns the M8 log's reading that the fallback was not the cause
    (it compared hierarchy sizes, not coverage).
  - *Open.* `sphere_transforms` differs from indexed casters by 0.174%; the default
    image matches the M8b.0 baseline to 0.001%, so it predates this slice; cause
    not looked for yet. The three-light warm-motion fixture was not run: its
    in-repository model's metadata rejects `generate_clusters`. A view's five lists
    raise the visible-list memory of a created caster set by a quarter until the
    ordered lists of M8b.2 replace the fixed per-list capacity. One-sided casting
    has a command-line switch but no project setting yet.
  - Evidence: `out/m8b/*.log`, `out/m8/captures/m8b1-*` (pruned to summaries;
    `m8b1-e` kept as the cluster-path reference for M8b.2).

- **2026-12-30 - M8b.2 done: fixed draw order, on-demand allocation. Phase A is
  complete; owner gate 1 is next.**
  - *Order.* The main view's selection (traversal, reference and the late retest)
    no longer appends to lists. It sets one bit per chosen cluster in a marks buffer
    (four planes: first and late pass, mesh and software). `vgeo_compact.comp` then
    counts the marks per block of 1024 chunks, the finalize pass turns the counts
    into each block's first slot, and a second compact dispatch writes the visible
    and software lists in (work item, cluster) order. The marks buffer grows with
    the frame's chunks (64 KiB at Intel Sponza's size). A full software list now
    drops its last clusters (counted) instead of sending them to the mesh path;
    its capacity is one million clusters.
  - *Result.* Two capture runs of all 31 dense fixtures are **byte-identical**
    (`Compare-DenseCaptures.py --identical`), including the seven that were not
    repeatable at M8b.0. The traversal and the reference selection are now also
    byte-identical on all 31. Against M8b.1 the images move by at most 0.002% of
    pixels over 8/255 (the depth ties, now resolved one fixed way). Hybrid against
    mesh-only raster at most 0.031%. Validation 0 messages on every run. Tests 160
    of 160. Frozen set against `m8-vis`: identical except F6-probecap.
  - *Candidates.* The plan promised two orderings built far enough to measure. Only
    the marking one is built: its key (the cluster's global index) is unique and
    dense, so it is a one-pass counting sort, where sorting the appended lists needs
    several passes over them and the same finalize. Its cost follows the number of
    candidate chunks, not of visible clusters, so the place to watch is a scene of
    many instances (M8b.6). The sort is built only if the gate 1 timing or that
    scene shows the compaction matters.
  - *Not ordered, with reasons.* The caster sets' lists stay appended: a depth-only
    view's result does not depend on draw order (the nearest depth wins whatever
    comes first, alpha-masked casters included). The reflection-probe set is a
    colour view and does depend on it; its lists are still appended, so a probe
    capture of clustered geometry with depth ties can vary. Open, small, to do with
    the probe work in M8b.5 or sooner if a fixture shows it.
  - *`depth-tie` class.* No dense fixture needs a tolerance any more; the class
    remains only for the frozen set's indexed F7-lod.
  - *Allocation (D3).* Only the counters exist from start-up. The work items,
    visible, retest and software lists and the node queues (about 140 MiB) are
    created with the first clustered primitive or cluster caster; the pixel buffer
    and the marks with the first frame that has cluster work; the pyramids when
    cluster work or the indexed culler's occlusion needs them. Checked: an
    unclustered model with the cluster feature enabled runs with 0 validation
    messages and gives the same image, byte for byte, as with the feature pinned
    off. The memory saved is by construction; it was not read from a counter.
  - *F6-probecap (finding 13).* Not a draw-order problem: the indexed culler's
    compaction has had no order-deciding atomics since M9 G8, and across six runs of
    unmodified and modified code the fixture has given three different scene images
    differing by a few pixels. The cause is something time-dependent (streaming or
    probe scheduling are the suspects). It is carried to M8b.4, where captures must
    wait for streaming to settle in any case.
  - Evidence: `out/m8b/*.log`, `out/m8/captures/m8b2-*` (pruned to summaries;
    `m8b2-a` kept as the cluster-path reference).

- **2026-12-30 - Owner gate 1 timing (owner go-ahead; Kamvas, quiet check passed,
  3 processes per side, 300 + 2,000 frames, `intel_sponza_sway`, native 4K).**
  Evidence: `out/m9/timing/m8b-g1-path-intel_sponza_sway`,
  `out/m9/timing/m8b-g1-onesided-intel_sponza_sway`.

  | Pair | A | B | GPU frame A | GPU frame B | Delta | `gpu.shadow.directional` A / B |
  |---|---|---|---:|---:|---:|---:|
  | path | indexed | virtualized | 4.100 ms | 5.223 ms | +1.123 ms (+27.4%) | 0.623 / 1.264 ms |
  | onesided | two-sided casters | one-sided casters | 5.321 ms | 5.227 ms | -0.094 ms (-1.8%) | 1.327 / 1.267 ms |

  - **Phase A did not close the shadow gap.** Moving directional shadows cost 1.26 ms
    with cluster casters against 0.62 ms indexed; M8 measured 1.35 ms against
    0.62 ms. Hierarchical selection, node culling and one-sided casting together
    bought about 0.09 ms, of which one-sided casting is 0.06 ms. The 1.00 ms shadow
    budget row is still exceeded on this fixture.
  - So the cost is not where the hand-off put it (testing every cluster per
    cascade). What it is has not been measured: the candidates are the mesh and
    compute raster of the selected casters, and the fixed overhead of sixteen
    traversal steps per caster set.
  - The main view's selection passes on this fixture: `gpu.vgeo.select` 0.242 ms,
    `gpu.vgeo.reselect` 0.096 ms, `gpu.vgeo.raster.late` 0.043 ms. These now
    include the ordered compaction; there is no matched pair against M8b.1 for it.
  - **The whole frame is where M8 left it.** M8's acceptance table has this fixture
    at 4.094 ms indexed and 5.223 ms virtualized; this run is 4.100 and 5.223. The
    0.085 ms saved in shadows is spent elsewhere in the virtualized frame, which
    this run cannot attribute (the ordered compaction is the obvious candidate).
  - Steady-frame allocations: 0 calls and 0 bytes per frame on both sides of both
    pairs.

- **2026-12-30 - Shadow cost diagnosis and fixes (owner go-ahead; hidden window,
  1 process per side, 100 + 600 frames, `intel_sponza_sway`; for bisecting only,
  not reportable timing).** Temporary per-cascade timers split the cost; they were
  removed again (they would exhaust the 32 ranges a frame). Kept:
  `gpu.vgeo.shadow.select`, one range per caster set.
  - **`gpu.shadow.directional` never contained the selection.** Selection runs in
    the compaction pass, which has no timer when no indexed caster is left. So the
    1.26 ms was all drawing: mesh raster 0.98 ms (16,119 clusters), compute raster
    0.19 ms plus merge 0.05 ms (6,173 clusters). Selection was a further 0.13 ms
    outside the range.
  - **The draw cost follows the cluster count, not the texel count.** Mesh only:
    22,292 clusters 1.29 ms; 7,768 clusters (`--geometry-shadow-error-texels 4`)
    0.49 ms; 2,048-texel cascades with 7,725 mesh clusters 0.49 ms. About 55 ns a
    cluster.
  - **Cause: the caster mesh stage read and wrote every vertex attribute.** Opaque
    casters have no fragment stage, but the one mesh shader fetched all 18 floats
    of each vertex and wrote colour, two texture coordinates and a primitive id.
    Fix: a positions-only build of `vgeo_shadow_raster.mesh`
    (`vgeo_shadow_raster_opaque_mesh.spv`) for the opaque classes. Mesh-only caster
    draw 1.29 -> 0.49 ms; default (hybrid) `gpu.shadow.directional` 1.26 -> 0.74 ms;
    indexed is 0.61 ms. 31 dense fixtures byte-identical to `m8b2-a`, validation 0.
  - **The fixed sixteen traversal steps were overhead.** The reference selection
    (every cluster, no hierarchy) was cheaper on this fixture: casters 0.038 against
    0.132 ms, main view 0.132 against 0.240 ms. Fix: the cook-time hierarchy depth
    travels with each primitive's cluster range
    (`GeometryArenaPrimitiveRange::clusterHierarchyDepth`,
    `VulkanGeometryClusterAddress::hierarchyDepth`, CPU only) and a selection issues
    as many steps as its deepest hierarchy needs (at most sixteen; all sixteen when
    a depth is unknown). Casters 0.132 -> 0.098 ms, main view 0.240 -> 0.207 ms.
    Byte-identical on the 31 fixtures, validation 0, ctest 160/160. The traversal
    is still dearer than the reference here; it scales with what is in view rather
    than with the scene, so it stays, and the remaining cost (per-step dispatch
    pairs, ordered compaction) is a gate 4 item.
  - **After both fixes** (same hidden-window runs): GPU frame indexed 4.14 ms,
    virtualized 4.69 ms (was 5.26); with mesh-only casters 4.47 ms.
  - **Open, for the gate 4 timing: the compute caster rasterizer now loses.**
    Mesh-only casters 0.52 ms against hybrid 0.74 ms on this fixture. M8 admitted
    the hybrid when the mesh stage carried the attribute cost. The default is left
    hybrid until `shadowsw` is re-timed on its three fixtures.
  - Light-space depth-pyramid caster occlusion is not needed to meet the shadow
    budget on this fixture and stays unbuilt.

### 2026-12-30 - Gate 1 closed; ADR-0021 proposed (M8b.3)

- **Gate 1 closed by the owner** after the shadow diagnosis and fixes. Open items
  carried to gate 4: the caster raster default (hybrid against mesh-only) and the
  remaining traversal and compaction cost.
- **ADR-0021 (paged cluster format) written as Proposed** for gate 2. Measured with
  the new `tools/ClusterPageStudy.cpp` on the Washington, mammoth and Intel Sponza
  cooks (summaries in `out/m8b/pagestudy`): clusters owning their vertices hold 2.6
  times the shared stream's vertex count; a 72-byte vertex would double resident
  size and overflow 128 KiB pages, so the ADR proposes a 40-byte vertex, 256 KiB
  pages of whole groups, a tightly packed always-resident root page per primitive,
  and lossless storage coding with meshoptimizer's vertex codec (to about a third,
  no new library), decoded on the task system.
- **Upstream `clusterlod.h` has no vertex-update option** (checked against v1.3 and
  master), so per-level attributes need a project copy with one marked change. Put
  to the owner in the ADR.
- No implementation of the format until the owner approves the ADR.

### 2026-12-30 - M8b.3: paged cluster format implemented (ADR-0021 Accepted)

- **Gate 2 passed.** The owner approved ADR-0021 as written (40-byte vertex, 256 KiB
  pages, a project copy of `clusterlod.h`, the coarse indexed fallback as the
  direction).
- **Cook.** Clusters own their vertices (`GeometryClusterVertex`, 40 bytes); the DAG
  is stored coarsest level first and cut into pages of whole groups (root page up to
  64 KiB, others up to 256 KiB); the child artifact (`MCP1`) holds the index and
  every page coded with meshoptimizer's vertex codec, each with a CRC-32C. Model
  schema 10, cluster schema 3, builder ABI 4, layout ABI 4, `model-clusters-v3`.
- **Per-level vertices.** `src/vendor/clusterlod/clusterlod.h` is the project copy
  with the `simplify_update` option. Found while patching: upstream simplifies a
  group *before* it outputs that group's original clusters, so the copy keeps the
  moved values aside and restores the originals until the group has been output.
  Cook setting `cluster_keep_source_vertices` turns the update off.
- **Runtime.** Everything is resident: the loader decodes every page and packs them
  after the primitive's index. Selection, both rasterizers, shadow and probe casters
  read records, indices and vertices from pages.
- **Correction to the ADR as proposed:** the visibility payload names a triangle's
  three vertices, not its cluster. Cluster draws now set bit 30 of the payload and
  name page vertices; the geometry address table gains a third address (the cluster
  data) and the resolve branches on the bit. The ADR text was corrected.
- **Evidence (correctness tier).**
  - 31 dense fixtures on the cluster path, validation on: 0 failures, 0 validation
    lines (`m8b3-a`).
  - Control, vertex update off (`m8b3-keep`, `m8b3-keep-sponza`), against the M8b.2
    cluster path (`m8b2-a`): at most 0.08% of pixels changed, none above 8/255, on
    the sphere, thin, Intel Sponza and Washington fixtures. The format and the packed
    normals are image-neutral.
  - Default cook (update on) against `m8b2-a`: 0.03 to 17% of pixels changed, 0.001
    to 1.2% above 8/255; largest on Intel Sponza. This is the intended per-level
    change and is for the owner's eye at gate 3. A moved vertex keeps its own
    texture coordinates (the simplifier refits only weighted attributes), which shows
    as small texture shifts on coarse levels; weighting uv0 is the candidate fix if
    the owner dislikes it.
  - Frozen set on the pinned indexed route (`m8b3-vis`): the 21 stable hashes equal
    `m8b2-vis` and `m8-vis`; the three that differ (weighted OIT particles, the
    probe-capture scene point) differ between every pair of runs, as before. Full
    test suite 160/160.
  - Unit tests: closed cuts with and without the update, source positions kept when
    it is off, page limits, coded round trip, damaged page rejected, GPU layout,
    vertex packing (directions within a hundredth of a degree).
- **Numbers** (as predicted by the ADR's study):

  | | Clusters | Pages | On disk | Resident | Root pages | Cook |
  |---|---:|---:|---:|---:|---:|---:|
  | Washington | 279,860 | 4,659 | 384 MiB | 1,019 MiB | 0.1 MiB | 96 s (was 65) |
  | Mammoth | 575,563 | 9,210 | 749 MiB | 2,030 MiB | 0.1 MiB | 220 s (was 143) |
  | Intel Sponza | 62,815 | 1,492 | 142 MiB | 227 MiB | 11.0 MiB | 35 s |

  Cook times are single runs from the capture script. The primitive's 72-byte vertex
  stream is still uploaded as well (the indexed path uses it), so total geometry
  memory is higher than M8 until the indexed fallback work lands with M8b.4.
- **Disk.** Dead old-format cooks removed from the lane cache (11.2 GB); the cache
  is 11 GB.
- **Open, carried:** Lucy is not converted; real-asset cook determinism is covered
  by the unit test only (eight threads, identical bytes); the one branch added to
  the resolve is timed at gate 4; selection reads two more words per cluster.

### 2026-12-30 - M8b.4a: selection with missing pages

- **Rule.** A cluster is drawn when its own group is too coarse for the threshold
  and its finer group is either fine enough or **not resident**; a cluster whose own
  page is absent is skipped. Every cluster simplified from one group names the same
  finer page, so neighbours agree. Both selectors use it (main view and casters,
  traversal and reference). It is sound only while no page is resident without the
  pages of the coarser groups above it; page order gives that for any prefix, and
  the streamer must keep it.
- **`--geometry-page-budget-mb N`** (0, the default: everything resident). For now
  it keeps a static prefix of each primitive's pages (root page always), sharing the
  budget between a model's primitives by size. It becomes the pool budget when the
  streamer lands, and then a project setting.
- **Evidence.**
  - Unit test: for a torus, every prefix of pages gives a closed cut at every
    threshold, more pages never give a coarser cut, and with every page resident
    the rule equals the ordinary one.
  - With every page resident the images are byte-identical to `m8b3-a` (9 fixtures).
  - With 24 MiB per model (about a tenth of Intel Sponza and a fortieth of
    Washington): validation clean, and the triangle view shows a continuous surface
    of very large triangles with no gaps. The dark streaks on the rock sphere and
    under Sponza's arches are the shading and shadows of very coarse geometry.
  - Thin geometry starves badly: the grass fixture loses most of its blades at
    coarse levels (hand-off item 1, M8b.5). The streamer's priorities and the
    thin-geometry work both bear on it.
- The static prefix is not view-aware; the request readback and the streamer
  (next) replace it. CLI parity counts moved to 177 options.

### 2026-12-30 - M8b.4b: addressing, and the streamer design as it will be built

- **Done (`0c8702e`).** A work item carries a page base address and a page table
  address; page offsets, vertex names in the visibility payload and index offsets
  count from the page base, in 32-bit words (16 GiB of reach). With everything
  resident both addresses lie in the primitive's own cluster data. Byte-identical to
  `m8b3-a` on 15 fixtures, validation clean, 160/160 tests.
- **Design decisions for the rest of M8b.4** (from the audit of the M7.9 upload
  path, the VSM readback and the task system):
  - **One pool buffer** (device-local, fixed 256 KiB slots, size from the page
    budget) holds every streamed primitive's non-root pages. A streamed primitive's
    page base is the pool; its geometry address record carries the pool address for
    the resolve. Root pages stay in the model's own cluster data and are copied into
    pool slots at load, so one base serves all of a primitive's pages.
  - **Page tables are per frame slot**, host-visible and CPU-written, so the
    selection, raster and resolve of one frame agree. Each streamed primitive owns a
    contiguous range of a global table. The CPU keeps the master copy and refreshes
    a slot's table when it plans that slot's frame.
  - **Requests.** Selection writes a priority (the projected error of the finer
    group it wanted) per global page with `atomicMax` into one device-local buffer;
    resident pages are touched the same way, which gives last use for eviction. At
    the start of each frame's selection the buffer is copied to that slot's host
    readback buffer and cleared; the CPU reads a slot when it has retired. Fixed
    maximum size (four bytes per page of the global table, 1 MiB at 262,144 pages).
    This is the one readback; there is no GPU compaction pass, the CPU sorts.
  - **Slot reuse.** An evicted page leaves the master table at once; its slot is
    reused only when the frames that could have read it have completed (the
    scheduler's completed serial against the serial at eviction). The range-upload
    contract is widened to cover such withdrawn ranges, whose contents are
    discarded.
  - **Streamer (asset layer, main-thread tick).** Requests in, sorted by priority
    and age; a page is installed only when the pages holding its coarser clusters
    are resident, otherwise those are requested first; least-recently-used eviction
    of pages with no resident finer page, never a root page. Reads are ranged reads
    of the child artifact on background tasks (CRC-32C per page, decode, build the
    GPU page), installs go through deferred upload scopes with one ticket per page
    and a shared per-tick byte budget with textures.
  - **Carried risks.** GPU access to host-visible tables and the per-frame readback
    copy are untimed until gate 4. Cached shadow maps are not yet invalidated when
    caster pages arrive.

### 2026-12-30 - M8b.4c: the page pool and the streamer, first working version

- **Built as designed above**, with these differences:
  - **No copy pass for requests.** The request word lives in the page table entry
    (now 16 bytes); the page table is per frame slot and host-visible, so the GPU
    writes requests where the CPU reads them once the slot has retired, exactly as
    the feature's counters already work. `VulkanClusterPagePool::beginFrame` reads
    the slot's words, then refreshes its table from the master copy.
  - **The pool has two ends.** Fixed 256 KiB slots grow from the start, tightly
    packed root pages from the end.
  - **Parent pages are cooked.** Each page lists the other pages holding a cluster
    that refines into it (cluster schema 4, `model-clusters-v4`, builder ABI 5), so
    the streamer never has to decode pages to learn the order they must load in.
  - **`--geometry-page-budget-mb N` is now the pool size** (0: everything
    resident). The static page prefix of M8b.4a is gone; its unit test of the
    selection rule stays.
- **Pieces.** `VulkanClusterPagePool` (pool buffer, per-slot tables, request
  read-out, residency revision); seven `IRenderBackend` calls for the streamer;
  `ClusterPageStreamer` in the asset layer (requests, parent-first loading on
  background tasks, deferred uploads with a ticket per page, publish when visible,
  least-recently-used eviction with a keep window, slot reuse gated on the
  completed frame serial); a streamed model loads only its cluster index and root
  pages. Statistics are printed at exit as `IRIDIUM_VGEO_STREAM`.
- **Cached shadows.** Caster revisions add the pool's residency revision, so cached
  shadow maps re-render when any page arrives or leaves. Coarse (any page, not only
  caster pages), but it is what makes shadows converge.
- **Evidence (correctness tier).**
  - Everything resident, new cook: byte-identical to `m8b3-a` (`m8b4c-full`).
  - 2 GiB pool, 400 warm-up frames (`m8b4c-stream2`): **byte-identical** to the
    fully resident images on the sphere, sphere grid, Washington and Intel Sponza
    close views; validation clean; no evictions.
  - What a view needs: Washington close 401 of 4,659 pages (92 MiB of 1,019);
    Intel Sponza close 976 of 1,492 (135 MiB of 227); sphere grid 550 of 557.
  - 64 MiB pool (`m8b4c-small`, `m8b4c-move`): validation clean on Washington,
    mammoth and Intel Sponza, still and moving; evictions and reuse of slots
    exercised (up to 96 evictions, 307 installs in a run); the pool stays full at
    256 pages; images differ only by late detail.
  - 160/160 tests.
- **Known, to do within M8b.4:**
  - **Cold-start latency.** Detail arrives one level per round trip (request, load,
    upload visible, next request), a few frames per level; a 6-frame capture has
    loaded 5 pages. Needs measuring in frames-to-converge and a remedy (loading a
    wanted page's descendants ahead, or a larger first request).
  - The coded child is held in memory; the ranged file reader replaces it.
  - The 72-byte vertex stream is still uploaded (indexed fallback not done).
  - The upload budget is the streamer's own (16 MiB a tick), not yet shared with
    textures; deferred batches still allocate.
  - Eviction scans every page; page decode allocates a scratch buffer per page.
  - No project setting or editor UI yet; no residency debug view.
  - Real-asset cook determinism for the v4 child not yet rerun.

### 2026-12-30 - M8b.4d: cold-start latency

- **Cause.** Requests came only from a drawn cluster whose finer page was absent,
  so each level needed its own round trip; and the streamer would not start loading
  a page until its parents were published.
- **Changes.**
  - The hierarchy traversal (main view and casters) requests the page of every
    group the view wants whose page is absent, with the node's projected error as
    priority. The nodes are always resident, so one frame asks for every level.
  - A page may start loading while its parents are loading or uploading; it is
    still published only after them, and dropped if a parent fails.
- **Result** (2 GiB pool, cold start, frames until capture; correctness runs, not
  timing; validation clean):

  | Frames | Washington close: pages, pixels changed | Intel Sponza close |
  |---:|---|---|
  | 14, before | 6 pages, 17.2% | 545 pages, 13.2% |
  | 14, after | 46 pages, 11.4% | 545 pages, 22.3% |
  | 30, after | 302 pages, 0.47% | 801 pages, 5.5% |
  | 54, after | 402 pages, **identical** | 982 pages, **identical** |

  Before these changes Washington was at 46 pages after 30 frames and identical
  only after about 100. Intel Sponza is limited by the sixteen load jobs across its
  401 primitives (160 installs in 14 frames either way); job count and the per-tick
  upload budget are tuning knobs for gate 4.

### 2026-12-30 - M8b.4e: indexed fallback mesh (memory is now bounded)

- **What.** The cook adds a coarse indexed mesh to every cluster child: the finest
  uniform cut of the DAG with at most 1/64 of the source's triangles (and at least
  2,048 where a finer cut has them), welded. A uniform cut is crack-free by
  construction. Cluster schema 5, `model-clusters-v5`, builder ABI 6; setting
  `fallbackTriangleDivisor` is part of the cook key.
- **Streaming on:** `readCookedModelProduct` replaces the full-detail mesh of each
  streamed clustered primitive with its fallback before the geometry arena is
  built, so the 72-byte stream of that primitive is never uploaded. Whatever draws
  the primitive through the indexed path (indexed casters, anything not yet on
  clusters) draws the fallback. Primitives that carry a generated LOD chain keep
  their mesh, because their levels share its vertices (limitation, recorded).
- **Streaming off:** nothing changes; the fallback is ignored.
- **Evidence.**
  - Unit test: the fallback is closed, welded, within budget and smaller than the
    source; divisor 0 gives none.
  - Everything resident: byte-identical to `m8b3-a`. 2 GiB pool, 96 frames:
    byte-identical to resident on the sphere, Washington and Intel Sponza close
    views. Indexed casters on streamed models (`--geometry-shadow-casters off`):
    0.11% of pixels changed on Washington, 0.00% on Intel Sponza. Validation clean.
  - Sizes: Washington 9,022,298 vertices (650 MiB) become 168,394 (12 MiB), 262,812
    triangles; Intel Sponza 2,035,036 become 233,975 (many small primitives sit at
    the 2,048-triangle floor). With streaming on, Washington's geometry memory is
    the pool budget plus about 13 MiB, against 833 MiB in M8.
- **Not covered:** `--geometry-path indexed` turns the cluster path and streaming
  off, so it still loads full meshes; the CPU still reads the whole parent artifact
  at load (the ranged reader is separate work).

### 2026-12-30 - M8b.4f: ranged reads of cluster children

- **What.** A streamed child that is a file on disk is no longer read whole. At
  load the artifact's header and section table locate the payload
  (`locateCookedArtifactSection`), then only the index is read; each page is read
  by range on a background task when it is wanted. Resolvers gained
  `artifactPath`; a child that is not a file (in-memory resolver) keeps the old
  whole-payload path.
- **Format.** The payload's 72-byte header now gives the index's size and its
  CRC-32C (cluster schema 6, `model-clusters-v6`, builder ABI 7).
- **What is verified, deliberately:** the artifact header's own checksum and cook
  key, the index's checksum and full structural validation, and each page's
  checksum when it is read. The parent's whole-file hash of the child is **not**
  checked on this path, because that needs the whole file. The non-streaming path
  still checks it.
- **Evidence.** Unit tests (header gives the index size; the index decodes alone
  and rejects a flipped byte; a page decodes from its own bytes; every non-root
  page has a parent and parents are earlier pages). Everything resident:
  byte-identical to `m8b3-a`. 2 GiB pool, 96 frames: byte-identical to resident on
  the sphere, Washington, mammoth and Intel Sponza close views. 64 MiB pool:
  evictions and reuse, 0 failed loads. Validation clean; 160/160 tests.
- **Pages a view needs** (2 GiB pool): mammoth close 276 of 9,210; Washington
  close 402 of 4,659; Intel Sponza close 982 of 1,492; sphere close 551 of 557.
- **Still open in M8b.4:** a project setting and editor UI for the pool (CLI only
  today); a residency debug view; the per-tick upload budget shared with textures
  and allocation-free deferred batches; per-page file opens and a per-decode
  scratch allocation on worker threads; eviction scans every page; shadow caches
  invalidate on any page change; real-asset cook determinism for the final format;
  Lucy; the parent artifact is still read whole at load.

### 2026-12-30 - M8b.4g: streaming follow-ups

- **Pool setting.** The page pool is a project setting (`geometry.page_budget_mib`
  in `project.settings.json`, 0 = everything resident) with an editor control in
  Project Settings ("Virtualized geometry streaming": a switch and a size, with what
  this run uses). It takes effect at the next start; the command-line flag still
  wins. The default stays 0 until the gate 4 timing gives a measured one.
- **Debug views.** `--geometry-debug` gained `clusters`, `levels` and `pages`
  beside `triangles`: cluster draws coloured by cluster, by DAG level (green is
  original geometry, through yellow and red to violet), or by page (root pages
  grey). This is hand-off item 8: the payload is unchanged; the resolve finds the
  cluster by searching from the first vertex's place in the primitive's pages
  (`include/vgeo_debug.glsl`). With everything resident it searches the primitive's
  page table; when streaming it searches a small **directory at the start of the
  page pool** (`GeometryClusterPoolHeader`: one entry per slot, and the root pages
  sorted by start), which the streamer keeps. The directory costs 16 bytes per slot
  and root page and one small upload when a page is installed.
- **Shadow and probe caches** are drawn again only when a page that a caster view
  wanted while it was absent becomes resident (a fourth word in the page table
  entry, written by the caster selection), not on every page change. A withdrawn
  page changes nothing a cached map holds.
- **Defect found and fixed: a cached shadow map could miss the last pages.** The
  streamer publishes pages after the frame's page table has been copied, and the
  caster revision used to advance at once, so a cached map was re-rendered in the
  same frame against the table from before the change and then never again. Seen
  as 1 to 2/255 differences in under 0.6% of pixels between streamed runs of Intel
  Sponza (two of three runs differed from the resident image); the M8b.4c to 4f
  entries' "byte-identical" for Sponza was true of the runs made then, not of every
  run. The revision now follows the table the frame reads.
- **Streamer housekeeping.** Pages and textures share the tick's upload budget
  (pages first, textures get the rest); one deferred upload scope per tick instead
  of one per page; each load job keeps its file open while it serves one model and
  reuses its decode scratch; eviction finds every slot a tick needs in one scan.
  Counters `asset.cluster_pages.resident`, `.resident_bytes`, `.wanted` and
  `.upload_bytes`.
- **Cook determinism, final format.** Washington and Intel Sponza cooked into an
  empty cache reproduce the cached artifacts' hashes (parent and, through its
  references, every child): 104 s and 110 s.
- **Lucy** (research-only, local): converted from the Stanford PLY with
  `tools/m8/Convert-PlyToGltf.py` into the local asset library and cooked in 208 s:
  28,055,742 triangles, 460,360 clusters, 7,343 pages, 19 levels, 779 MiB on disk,
  1,620 MiB if fully resident, root page 45 KiB. Three views added to the dense
  manifest (34 fixtures).
- **Evidence so far.** 160/160 tests. Debug views, before the housekeeping
  changes: validation clean on the sphere, Washington and Intel Sponza, resident
  and streamed; resident and streamed images identical on the sphere and
  Washington in all three views.
- **Not yet verified (the owner's PC was in use by a game from about 20:50, so
  captures were stopped):** images after the caster-revision, shared-budget and
  eviction changes (resident byte-identity against `m8b3-a`, streamed convergence
  on Sponza over several runs, a small-pool run, validation), and Lucy on screen.
- **Still open:** the parent model artifact is read whole at load; upload budget
  and job count tuning (gate 4).

### 2026-12-30 - M8b.5a: indexed LOD chains cut from the cluster DAG (item 17)

- **What.** With `generate_lods` and `generate_clusters` both on, an opaque
  clustered primitive's indexed LOD chain is no longer simplified separately: its
  levels are **uniform cuts of its DAG** (`buildModelClusterCutLevels`), welded into
  ordinary indexed child primitives. Both geometry paths now simplify alike, and a
  uniform cut is crack-free by construction. `cluster_separate_lods` keeps the old
  generator for such primitives. Alpha-masked primitives keep no chain, as before.
- **Schedule.** Each level has at most a quarter of the triangles of the one
  before (halving doubled the mesh: 132 to 226 MiB on the sphere; quartering adds
  about a quarter: 163 MiB). At most six levels; the last may be the coarsest cut.
- **Result on the dense sphere:** 2,096,688 triangles, then 524,090 / 130,146 /
  31,350 / 7,224 / 1,016 / 254. The separate generator produced **no** chain for
  this mesh (every candidate rejected by its proofs).
- **Streamed models.** A streamed primitive with a chain no longer keeps its
  full-detail mesh (the M8b.4e limitation): its chain starts at the first level
  within the fallback's triangle budget, and the finer meshes are dropped at load.
- **Keys.** Cluster-only cooks keep their keys (checked: cache hits). The cuts are
  the same whether the child was built or reused.
- **Evidence.** Unit tests: levels closed, each at most a quarter of the one
  before, errors rising, repeatable; the streamed chain's start and the dropped
  meshes. Not yet drawn on the indexed path (GPU in use).

### 2026-12-30 - M8b.5b: thin geometry keeps its covered area (item 1, option a)

- **What.** `cluster_preserve_coverage` (cook setting, off by default) turns on the
  cluster builder's border dilation: when simplifying a group removes area from
  its open borders, the free border vertices of what survives move outwards until
  the area is back, so blades and leaves grow as they thin out. The library's
  single dilation is a first-order estimate; the project copy of `clusterlod.h`
  gained `simplify_dilate_passes` (a second marked change) and the setting uses
  four passes, stopping at 98%.
- **Measured on the grass-like fixture** (`thin_detail`, 1.30M triangles), surface
  area of uniform cuts against the original (`IridiumInspectCookedModel`,
  `clusters.cutAreas`):

  | Triangles in the cut | Without | One dilation | Repeated |
  |---:|---:|---:|---:|
  | about 318,000 | 48% | 76% | 97% |
  | about 75,000 | 30% | 62% | 98% |
  | about 15,000 to 19,000 | 25% | 61% | 108% |
  | about 3,000 to 4,000 | 12% | 43% | 99% |
  | about 300 to 1,000 | 2% | 39% | 96% |
  | 40 | 0.3% | 43% | 107% |

- **Limits.** Area is kept, not shape: far blades become fewer and wider. It is
  wrong for ordinary surfaces (it moves open borders), so it is a per-model
  setting, not a default. Whether it looks right is the owner's call at gate 3;
  "leave such assets on the indexed path" stays the fallback. Option (b), an
  area-aware error, has not been needed so far.
- **Not yet verified:** images (GPU in use).

### 2026-12-30 - M8b.5c: orthographic selection (item 9)

- The cluster selection handles an orthographic main view: the projected error
  does not divide by distance, the frustum test uses parallel side planes, and the
  back-face cone uses the view direction. The occlusion test and the software
  rasterizer route already declined orthographic views (conservative: no occlusion
  culling, mesh shaders only).
- **Cannot be exercised end to end:** the engine has no orthographic main camera
  yet (the extractor always builds a perspective projection). The perspective path
  is written to be unchanged; its image identity is part of the pending checks.

### 2026-12-30 - Compiler command-line warnings (item 10)

- The D9025 warning from the cluster builder's exception setting is gone. The
  builder is its own object target (`iridium_cluster_builder`) compiled with `/EHs`
  in place of the project-wide `/EHsc`; for that to be a replacement and not an
  override, `/EHsc` now reaches every other target only as a compile option (it was
  also in CMake's default flag string). Every other file's flags are the same.
- A clean build also showed 21 D9025 lines from meshoptimizer (its own `/W4`
  beside our `/w`); the `/W4` is now removed from that target instead.
- Checked: a clean build prints no D9025; fresh cooks of the sphere and the thin
  fixture with the rebuilt library reproduce the cached hashes; 160/160 tests.

### 2026-12-31 - M8b.6: scale, mirrored instances, fallback, editor (code; images pending)

Written and unit-tested while the owner's GPU was in use (owner: hold image checks
until told the game is closed). **Nothing in this entry has been drawn yet.**

- **Mirrored opaque instances (item 12).** The defect was culling only: the normal
  transform was already right, but a mirroring transform reverses every winding, so
  the front faces were culled and the inside showed.
  - *Indexed path.* Every material that culls now has a second pipeline with the
    other front face (`MaterialBinding::mirroredPipeline`; before, only transparent
    classes had one). It is created right after the base pipeline, so base handles
    keep their relative order and the opaque sort of unmirrored scenes is unchanged.
    The GPU-scene observation gives a mirrored instance's primitives that pipeline
    (`instancePipeline`) and rebuilds them when the handedness changes; bins already
    split by pipeline, and the visibility pipelines derive from the same state. The
    direct fallback packets do the same. Test: `GpuSceneObservationTests`, both
    observation modes, mirror on and off.
  - *Cluster path.* `vgeo_raster.mesh` emits the other corner order for a mirrored
    instance, so culling and `gl_FrontFacing` are right with the same pipelines (the
    resolve does not depend on corner order). `vgeo_swraster.comp` flips its facing
    test the same way. The back-face cone test was already off under a mirror.
  - *Shadows.* Indexed casters under a mirror now cast two-sided, as the cluster
    casters have since M8b.1 (a mirrored one-sided surface would otherwise cast from
    its back only).
  - Not done: reflection-probe capture of mirrored indexed instances still culls by
    the unmirrored state; render-instance batches are not examined per instance.
- **No-mesh-shader fallback (item 11).** `--mesh-shaders off` leaves
  `VK_EXT_mesh_shader` disabled, as on a device without it. Under the default
  `--geometry-path auto` the engine now prints one line saying clustered models draw
  through the indexed path, and the new capability
  `RenderBackendCapabilities::virtualizedGeometry` (what this run draws, not what
  was asked for) decides whether cluster data is loaded: without it, none is. The
  editor's "this run" text reads the same capability.
- **Scene generators.** `tools/m8/Generate-SceneManifest.py` (committed) writes
  `assets/m8-scenes-manifest.v1.json` (7 MiB of transforms, not committed) from
  integer hashing, using the existing multi-model composition fixtures:
  - *dressed*: 3,879 instances on a 200 m field: 21 terrain tiles (alternate tiles
    mirrored so borders meet), four plazas of slabs with an Intel Sponza each, and
    boulders, Washington, Lucy, mammoth and grass patches standing on the terrain;
    890 instances mirrored. Views: overview, ground, and a closed fast flight path.
  - *maze*: 2,992 instances in 32 x 32 cells: floor slabs, 3 m walls (one corridor
    kept open), a statue in most cells; 833 mirrored. Views: inside, walk, above.
  - A new procedural piece, `dense_wall` (378,880 triangles, closed and welded;
    `Generate-DenseFixtures.py --only wall`), is the wall and floor. The terrain's
    height function is shared with the scene generator; the terrain's bytes are
    unchanged (same SHA-256). The wall cooks with clusters in 2 s.
  - `Run-DenseCaptures.ps1` cooks every model a composition fixture names and passes
    the extra artifacts (`--benchmark-model-artifact`); `-ManifestFile` selects the
    scenes.
  - Lucy is in both scenes when present: local evidence only, as before.
- **Instance culling.** Nothing added yet: clustered instances outside the view
  already cost nothing (CPU visibility before the item list), and whether instances
  hidden behind walls need their own test is for the maze's counters to say.
- **Editor.** Model import settings gain a "Geometry detail" group: generate cluster
  hierarchy, preserve thin-geometry coverage, generate indexed levels of detail. An
  editor reimport with clusters on always cooks child artifacts (it inherited that
  from the baseline artifact before). Project Settings gains the geometry path
  (automatic, indexed, virtualized; `geometry.path`, applies at the next start, the
  command line still wins) with a "this run" line.
- Checked: release build clean; 160/160 tests (one new, command-line parity counts
  updated for `--mesh-shaders`).
- Pending on the GPU: both scenes on both paths with validation; the mirrored sphere
  fixture against its unmirrored twin; `--mesh-shaders off` start-up and memory;
  catalog-loaded clustered models in the live editor; the new panels by eye.

### 2027-01-01 - Image checks for M8b.4g, M8b.5 and M8b.6 (GPU free again)

Captures at 3840x2160, hidden window, labels `m8b6-*` (pruned to summaries except
the two new references, `m8b6-res` and `m8b6-sc2-res`).

- **Resident mode is unchanged.** 30 of 30 fixtures byte-identical to `m8b3-a`,
  validation 0 messages on all 34. The one intended difference is
  `sphere_transforms` (the mirrored sphere now draws its outside). Lucy draws
  (2,374 clusters selected of 460,360 in the close view).
- **Streaming converges to the resident image.** After a 300-frame warm-up, three
  runs with a 2 GiB pool are byte-identical to resident on Intel Sponza (close,
  far), Washington and Lucy; the sphere and the thin fixture too. So the stale
  shadow map of 2026-12-30 is fixed. At the usual 16 frames the streamed images
  still differ (up to 34% of pixels on the thin fixture): pages now share the upload
  budget with textures, so detail arrives over more frames than before the
  housekeeping change. How fast it should arrive is a gate 4 tuning item.
- **Small pool.** 64 MiB, validation clean: coarser geometry where the pool is too
  small (for example 2.5% of pixels over 8/255 on Sponza far), Lucy close identical.
- **Mirrored instances.** The mirrored sphere matches its neighbours; against the
  indexed path `sphere_transforms` now differs in 0.30% of pixels over 8/255 (0.65%
  before, mostly the mirrored instance).
- **No mesh shaders.** `--mesh-shaders off` under `--geometry-path auto` prints the
  new line, draws byte-identically to `--geometry-path indexed`, validation clean.
- **DAG-cut LOD chains.** A sphere cooked with the chain is byte-identical on the
  cluster path and draws cleanly on the indexed path (validation 0). Its indexed
  images equal the no-chain indexed images at the mid view, so these captures do
  **not** show a coarser level being selected; that still needs a run with the
  indexed LOD selection on.
- **Coverage option.** Cooked for the thin fixture and the ivy; validation clean.
  At the fixture's far camera the images barely differ (0.33% of pixels changed on
  the thin fixture, under 0.01% on the ivy): that camera does not reach the coarse
  levels where the cook-side numbers differ. The owner's judgement at gate 3 needs a
  farther view.
- **Generated scenes** (cluster path, validation 0): both draw correctly, mirrored
  walls, tiles and statues included.
  - Dressed overview: 5,479 work items, 551 million candidate clusters, 218,205
    selected, 14,102 drawn. Maze inside: 2,992 items, 200,273 selected, 171,586 of
    them rejected as hidden, 22,057 drawn.
  - **Found: shadow caster lists overflowed.** The directional cascades' lists held
    65,536 clusters per view and class; the dressed ground view selects 1,043,285
    caster clusters over four cascades and dropped about 406,000, the maze about
    45,000. Images then depended on the frame count. `shadowListCapacity` is now
    2^19 (as the main view's lists): overflow 0 in both scenes, the maze identical
    between 12 and 300 warm-up frames and between resident and a 2 GiB pool. Cost:
    84 MiB of lists per frame slot, allocated with the first cluster caster. A
    shared list with per-view offsets would cost far less; candidate for gate 4.
    The spot, point and probe lists (8,192, 4,096 and 16,384) were not exercised.
  - The dressed ground view still differs slightly between 12 and 300 warm-up frames
    in resident mode (0.35% of pixels changed, 0.003% over 8/255), most likely Intel
    Sponza's textures still streaming at frame 16; not investigated further.
  - Streamed shadow maps are still redrawn every frame at frame 300 in both scenes
    (the caster views keep wanting pages the pool does not load). Correct image,
    wasted work: open.
  - Instance-level culling: still not added. The maze tests 433,083 clusters and
    visits 73,841 nodes to draw 22,057 clusters; whether that is worth an instance
    test is a timing question for gate 4.
- **Found: pools above 4 GiB are broken.** Intel Sponza is byte-identical to
  resident with a 4,000 or 4,096 MiB pool, and wrong (whole primitives missing,
  shadows wrong, 24.8% of pixels over 8/255) at 5,000, 6,144, 8,192 and 16,000 MiB;
  a 4,200 MiB run lost the device. Single-primitive models were unaffected. That is
  consistent with a 32-bit byte offset where the shaders index the pool; the place
  is not isolated. The pool is now limited to 4,096 MiB
  (`GeometryClusterPoolMaximumMiB`: command line, project file, editor slider).
  Lifting it needs page-relative addressing in the cluster shaders: open.
- The scene manifest has to sit under `assets/` for its content paths to resolve
  to the local asset library, so the generator writes
  `assets/m8-scenes-manifest.v1.json`, listed in `.gitignore`.
- A streamed run now prints one summary line at shutdown (pool size, installs,
  evictions, starved and failed loads).
- `Run-DenseCaptures.ps1` gains `-MetaSuffix` and `-GeometryPath`.
- Gate 3 script: `tools/m8/Run-StreamingEyeCheck.ps1` shows five moving views
  (Washington, Intel Sponza, Lucy, the dressed flight, the maze walk) with everything
  resident, with a small pool (256 MiB by default) and with pages coloured, then the
  coverage option off and on and per-level vertices against source vertices: 19
  cases. All 19 start and run 40 frames in a hidden window without error.
- Not yet run: catalog-loaded clustered models in the live editor and the new
  editor panels by eye (they need an interactive session); the motion metric on
  the fly and walk views.

### 2027-01-01 - Owner gate 3: streaming eye check (passed)

Run on the owner's display, full screen at 3840x2160 in HDR10, with
`tools/m8/Run-StreamingEyeCheck.ps1` (19 cases; single-model views with a 32 MiB
pool from case 4 on, the scenes with 256 MiB).

- Owner verdict: no holes, cracks, flicker or pops in any streamed case against its
  resident comparator; the coverage option reads better than the default on the
  thin field; per-level fitted vertices show no visible difference from source
  vertices on Washington.
- Logs: no failed loads in any case. Pressure per case: Intel Sponza 84 installs,
  1 eviction, 1,372 to 3,420 starved requests; Lucy 128 installs, 1 eviction;
  dressed flight about 1,040 installs, about 60 evictions; maze 653 installs, no
  eviction (it needs 144 of 256 MiB, so it never ran short).
- Owner observation on the dressed flight with pages coloured: pages change in
  front of the camera, and an area the camera turns back to is still coloured.
  That is the design (pages are dropped only when the pool needs room, oldest
  first), but the check cannot show culling. Open for gate 4: a culling debug view
  so occlusion and frustum rejection can be judged by eye.
- Limits of the check: the sway views barely move, so their page pattern freezes
  once the pool is full; a travelling path through Intel Sponza and a smaller maze
  pool would test eviction there. The first start of the script showed nothing
  because its dialog opened behind other windows (fixed: dialogs open on top).
- Follow-up from the verdict: propose `cluster_preserve_coverage` as the default
  for thin geometry at gate 4, with its cook and size cost.

### 2027-01-01 - M8b.7a: foliage prototype (instances against merged patches)

Evidence for the gate 4 scope decision, not a feature. No engine change.

- Content (generated, not committed): `plant`, a 1 m shrub of 36 stems and 8,000
  leaves as real geometry (17,296 triangles, double-sided, no alpha mask), and
  `plant_patch`, 225 of them merged into one 10 m mesh (3.89M triangles)
  (`Generate-DenseFixtures.py --only plant,plant_patch`). Scenes
  `scene_meadow_instances` (3,600 instances of the shrub) and `scene_meadow_patches`
  (16 instances of the patch): the same 40 m field, views near, mid (45 m), far
  (180 m) and fly (`Generate-SceneManifest.py`).
- Cluster path, validation 0 messages on all 12 captures. Near and mid images of the
  two forms agree.
- **Default cook, far view: the field disappears.** The instanced field thins to
  speckle and the merged field is almost entirely gone (bare ground). Simplification
  deletes disconnected leaves; merging gives it more to delete.
- **Coverage option on (`cluster_preserve_coverage`): the field stays solid and
  green in both forms**, but the far view then selects 157,528 clusters (instances)
  and 152,995 (patches) against 7,565 and 3,981 without it, for a field of about
  45,000 pixels. Coverage keeps the area; it does not bring the triangle count down
  to the pixel count. That needs an aggregate far-field form.
- Counters, last frame (instances / patches):

  | View | Selected clusters | Nodes visited | Peak shadow casters |
  |---|---:|---:|---:|
  | near | 275,793 / 274,570 | 83,660 / 53,321 | 1,852,863 / 1,903,715 |
  | mid | 816,873 / 841,456 | 165,573 / 156,176 | 902,496 / 973,881 |
  | far | 7,565 / 3,981 | 36,637 / 925 | 5,300 / 1,716 |

  - Per-instance floor: at the far view 3,600 instances cost 36,637 node visits
    against 925 for 16 patches, because every instance seeds each DAG level's root
    with no whole-instance test first.
  - Leaves cluster poorly: about 570 clusters for a 17,296-triangle shrub (about 30
    triangles a cluster; clusters hold up to 128).
  - Shadows dominate: up to 1.9 million caster clusters over four cascades for
    a 40 m field, and the fly views overflow the caster lists (about 295,000 dropped
    at 524,288 per view). Foliage shadows need a coarser error target or their own
    representation.
- Not measured: time (no timing go-ahead), alpha-masked leaf cards, wind, more than
  4,096 composition entities, the 65,536 clustered-item limit.
- Reading for the proposal: a plant stays a clustered model; placement wants a
  scatter layer in per-cell buffers with cell-level frustum and occlusion culling;
  far cells want an aggregate stand-in; the coverage option should be the default
  for foliage models; shadow casters need their own detail target.

### 2027-01-01 - M8b.7b: displacement prototype (runtime dicing on clusters)

Evidence for the gate 4 scope decision. The code is on branch
`m8b7-displacement-prototype` only and is not part of this milestone's PR.

- What it does: with `--geometry-displacement-prototype <mm>` every selected
  cluster triangle is diced 4 x 4 into sixteen micro-triangles in the mesh shader
  and each micro-vertex moves along the interpolated normal by a procedural height
  (pits 2.5 cm and 1 cm across). The payload keeps naming stored vertices: three
  base vertices plus a 4-bit micro-triangle index in spare primitive-index bits;
  the resolve rebuilds the same micro-triangle, so barycentrics, texture
  coordinates and motion come from the displaced positions, and it derives the
  shading normal from the height's slope.
- Result on one wall slab (`scene_wall_study`, views close, grazing, front), 6 mm
  and 12 mm: real relief with a displaced silhouette at grazing angles, continuous
  shading, no holes seen; validation 0 messages. With the option off, images are
  byte-identical to the reference (`sphere_close`, `washington_close`,
  `sphere_transforms` against `m8b6-res`).
- What the prototype leaves out, each of which a feature needs:
  - a height texture: the material record has no free texture slot (21 of 21
    used, schema 3) and material and texture bindings are fragment-stage only;
  - an adaptive dicing rate from projected edge length (the prototype is a fixed
    16x everywhere, with 64 mesh workgroups a cluster and unshared vertices);
  - displacement in the cluster bounds, LOD error and cone, so culling and the
    LOD cut know about it: a flat surface simplifies to a few triangles, leaving
    nothing to dice unless the dicing rate makes up for it;
  - the same displacement in shadow, probe and software raster (shadows here are
    cast by the undisplaced surface) and on the indexed fallback;
  - crack control where normals or texture coordinates split, and mirrored
    instances.
- Baked alternative, which exists today: displacement applied at cook and handled
  by the DAG (`dense_wall`: 378,880 triangles for 26 m2 at 1.25 cm spacing). It
  needs no runtime work and gets LOD, streaming and shadows for free, but detail
  is paid for per square metre of unique surface: millimetre detail is about 150
  times the triangles, so it suits hero objects, not tiled materials.
- Not measured: time.

### 2027-01-01 - Owner gate 4: scope decision and timing go-ahead

- **Phase E moves to a new M8c** (owner decision): programmable displacement and
  foliage at scale (scatter layer, cell culling, aggregate far field, foliage
  shadow detail). M8b hands over the M8b.7 evidence.
- **Kept in M8b:** `cluster_preserve_coverage` as the default for thin geometry, a
  freeze-culling debug view, and whole-instance culling in the main view.
- **Timing go-ahead given** (PC idle): trimmed protocol, 3 processes per side,
  300 + 2,000 frames, native 4K on monitor 0, quiet check required.

### 2027-01-01 - Gate 4 timing (owner go-ahead; monitor 0, quiet check passed on all pairs)

Trimmed protocol: 3 processes per side (A,B,B,A,A,B), 300 + 2,000 frames, native
3840x2160, Release, lane commit ff9675a. 13 pairs in 29
minutes, none failed. Evidence: `out/m9/timing/m8b-g4-<comparison>-<fixture>`.
Allocations per frame 0 (median and maximum) and drain frames 0 on both sides of
every pair.

| Pair | Fixture | GPU frame A | GPU frame B | Delta | Pairs favouring B |
|---|---|---:|---:|---:|---:|
| stream: resident / 2 GiB pool | intel_sponza_mid | 3.891 | 3.909 | +0.018 ms (+0.5%) | 0/3 |
| | intel_sponza_sway | 4.745 | 4.778 | +0.033 ms (+0.7%) | 0/3 |
| | washington_mid | 0.951 | 0.973 | +0.022 ms (+2.3%) | 0/3 |
| | washington_close | 1.294 | 1.314 | +0.020 ms (+1.5%) | 0/3 |
| | sphere_grid | 1.062 | 1.153 | +0.091 ms (+8.6%) | 0/3 |
| path: indexed / clusters | intel_sponza_mid | 3.611 | 3.894 | +0.284 ms (+7.9%) | 0/3 |
| | intel_sponza_sway | 4.132 | 4.752 | +0.621 ms (+15.0%) | 0/3 |
| | washington_mid | 1.531 | 0.951 | -0.580 ms (-37.9%) | 3/3 |
| | washington_close | 1.841 | 1.286 | -0.556 ms (-30.2%) | 3/3 |
| | sphere_grid | 2.451 | 1.060 | -1.391 ms (-56.8%) | 3/3 |
| shadowsw: mesh casters / hybrid | intel_sponza_mid | 3.902 | 3.891 | -0.010 ms | 2/3 |
| | washington_mid | 0.952 | 0.954 | +0.002 ms | 1/3 |
| | sphere_grid | 1.064 | 1.062 | -0.002 ms | 3/3 |

- **Streaming costs 0.02 to 0.09 ms of GPU time** when the pool holds what the
  view wants (the request pass in `gpu.vgeo.select`); the CPU frame is 0.02 ms
  longer. The "non-wait CPU" column rises by 0.07 to 0.33 ms while
  `cpu.renderer.frame_fence_wait` falls by the same amount and the frame total
  does not move: time inside `begin_frame` moves out of the fence-wait scope. Read
  as a wait accounted under another name (inference; no scope confirms it), not as
  work. Worth a scope before M8b closes.
- **Memory with streaming is the pool size, not the content size.** A 2 GiB pool
  is 1.7 GiB more than resident Intel Sponza and 0.24 GiB more than resident
  Washington. Streaming saves memory only for content larger than its pool.
- **Clusters against indexed:** faster on the dense scans and the sphere grid by
  0.56 to 1.39 ms, slower on Intel Sponza by 0.28 ms (mid) and 0.62 ms (sway; it
  was +1.12 ms at gate 1, before the caster fixes).
- **The compute caster rasterizer no longer pays:** hybrid and mesh-only casters
  are within 0.01 ms on all three fixtures, and hybrid holds 64 MiB more. Mesh-only
  becomes the proposed default; hybrid stays selectable.
- Not timed: the generated scenes (the script takes single-model fixtures; they are
  timed with whole-instance culling), a pool under pressure, page upload speed.

### 2027-01-01 - Streaming default (owner decision)

Streaming is a per-project switch, off by default (everything resident): the
existing `geometry.page_budget_mib` project setting and its Project Settings
control. The owner also wants it available as a player-facing option in a shipped
game, as texture streaming options are; that needs a player settings surface the
engine does not have yet, and the pool is sized at start, so it is recorded for the
milestone that adds player settings rather than built here.

### 2027-01-01 - M8b.8a: kept items after gate 4 (instance culling, coverage default, caster default)

- **Whole-instance frustum culling (main view).** `vgeo_seed.comp` rejects a
  clustered primitive whose instance sphere, with a 1.5x margin, is wholly outside
  the frustum, before any level root is queued (the frustum test moved to
  `include/vgeo_frustum.glsl`). The margin is there because a coarse level's
  geometry may lie slightly outside the source's bounds. No image changes: 29 of 34
  dense fixtures byte-identical to `m8b6-res` (the other five are the coverage
  default below). Node visits, last frame: meadow near 83,660 -> 64,466, maze
  inside 73,841 -> 61,428. Rejected instances are counted in `culled_nodes`.
  Whole-instance occlusion is not built: the late pass retests clusters, not
  hierarchies, so it needs a second traversal (M8c, with the scatter cells).
- **Coverage is the default for double-sided geometry.** New setting
  `cluster_thin_coverage` (absent = on): double-sided primitives cook with
  coverage preservation; `cluster_preserve_coverage` still applies it to every
  primitive. Single-sided geometry is untouched (widening open borders is wrong for
  ordinary surfaces). The parent cook key gains `/thin2`, so every clustered model
  recooks once; single-sided children are cache hits. Editor: two checkboxes under
  "Geometry detail". `New-ClusterMetadata.py nothin` turns it off. Images: only
  `thin_*` and `intel_ivy_mid/far` change (thin_far 0.33% of pixels); the meadow
  stays solid at 180 m with the default cook; the dressed overview keeps its grass
  patches (5.65% of pixels changed, by eye the patches that used to vanish).
- **Cluster shadow casters default to mesh shaders** (`--geometry-shadow-raster
  mesh`; `hybrid` stays selectable), on the gate 4 timing. Images against hybrid on
  five fixtures: at most 5/255 on single pixels, none over 8/255.
- Checks: Release build clean, 160 of 160 tests, validation 0 messages on 34 dense
  fixtures and 7 scene views. New references: `m8b8-hyb` (dense, hybrid casters
  forced) and `m8b8-sc` (scenes). Not re-timed (the generated scenes still need a
  timing pair; ask first).

### 2027-01-01 - M8b.8b: freeze-culling debug view

- The cluster selection binds its own set 0, the culling view
  (`VulkanViewUniforms::cullingSet`), which follows the camera unless culling is
  frozen; then it keeps the uniforms of the last frame before the freeze. While
  frozen the occlusion pyramids keep their roles and are not rebuilt, so the frozen
  frame's frustum, LOD and occlusion decisions are replayed while the camera moves.
  The mesh raster, the resolve and the compute rasterizer use the camera; no
  cluster is routed to the compute rasterizer while frozen (its routing assumes the
  culling view is the camera: the first attempt drew streaks).
- Controls: "Freeze cluster culling (debug)" in Project Settings under "Geometry
  path" (editor state, not saved), carried as `RenderFrame::freezeGeometryCulling`;
  and `--geometry-freeze-culling-frame N` for scripted runs.
- Limits: clustered geometry only (the indexed culler is not frozen, and with
  `--indexed-occlusion on` it would test against the held pyramid); streaming keeps
  requesting the frozen view's pages.
- Checks: freeze off is byte-identical on five dense fixtures and two scene views;
  frozen at frame 20 and captured 180 frames on, the maze walk shows the wall and
  statue pieces that were hidden from the frozen camera as missing, and the dressed
  flight shows the frozen view's coarser levels; validation 0 messages. Release
  build clean; 160 of 160 tests on two full runs (on the first run after the change
  `VulkanDeletionQueueTests` crashed once in the parallel run, then passed three
  times alone and in two more full runs; not reproduced, cause not found).
  `ApplicationCliParityTests` counts: 179 options, renderer owner 98.

### 2027-01-02 - Gate 4 timing, generated scenes (owner go-ahead; monitor 0, quiet check passed)

Same protocol (3 processes per side, 300 + 2,000 frames, native 3840x2160), lane
commit db88739 (instance culling, coverage
default and mesh casters in). A = everything resident, B = 2 GiB page pool. 25
minutes, none failed. Evidence: `out/m9/timing/m8b-g4sc-stream-<view>`.

| View | GPU frame A | GPU frame B | Delta | Persistent memory A / B |
|---|---:|---:|---:|---:|
| scene_dressed_fly | 23.97 ms | 27.38 ms | +3.40 ms (+14.2%) | 13.6 / 6.0 GB |
| scene_maze_walk | 9.93 ms | 11.19 ms | +1.26 ms (+12.7%) | 10.5 / 4.0 GB |
| scene_meadow_instances_near | 4.35 ms | 4.98 ms | +0.63 ms (+14.4%) | 2.2 / 3.8 GB |

Per pass, A / B (ms):

| Pass | dressed fly | maze walk | meadow near |
|---|---:|---:|---:|
| `gpu.shadow.directional` | 13.58 / 13.58 | 4.87 / 4.86 | not listed |
| `gpu.vgeo.select` | 3.76 / 4.51 | 1.41 / 1.70 | 0.65 / 1.34 |
| `gpu.vgeo.reselect` | 2.48 / 2.43 | 1.11 / 1.12 | 0.09 / 0.09 |
| `gpu.vgeo.shadow.select` | 1.68 / 4.36 | 0.66 / 1.66 | not listed |
| `gpu.visibility.raster` | 1.11 / 1.11 | 0.47 / 0.47 | 2.30 / 2.29 |

- **The dressed scene and the maze miss the 6.94 ms budget with everything
  resident** (24.0 and 9.9 ms); the meadow near view meets it (4.35 ms).
  Directional shadows are more than half of the dressed frame (13.6 ms) and half of
  the maze frame: the cost resumed M7.8 (virtual shadow maps) exists to remove.
  Selection (select, reselect, shadow select) is 7.9 ms in the dressed flight.
- **Streaming costs 13 to 14% at scene scale**, not the 0.5 to 2% of single
  models. It is in the selection passes: `gpu.vgeo.shadow.select` is 2.6 times as
  long with streaming (dressed +2.68 ms, maze +1.00 ms) and `gpu.vgeo.select` 20%
  longer (meadow: twice as long). Cause not isolated (page-table lookups and
  request writes per tested cluster are the suspects).
- **Streaming pays for itself in memory at this scale:** 7.6 GB less in the
  dressed scene and 6.5 GB less in the maze. In the meadow, whose content is
  smaller than the pool, it uses 1.6 GB more.
- **Allocations while streaming in motion:** the dressed flight's B side has frames
  with up to 10 allocation calls (7,112 bytes); the median is 0 and the other two
  views are 0 throughout. The zero-allocation rule is not met while pages load.
  Open.

### 2027-01-02 - M8b.8c: streaming's scene-scale cost and page-load allocations

Owner decision: fix both inside M8b (pass timers to find the cause, fix, one
more timing run on the Kamvas).

- **Cause of the 13 to 14% cost.** Each frame slot's page table was a
  host-visible buffer. Every cluster test reads it (residency, then the
  cluster's record through it) and writes its request word, so the selection
  passes read and wrote host memory from the GPU; the caster selection, which
  tests each cluster once per view, paid most (2.6 times).
- **Fix.** The table the shaders use is device-local. `beginFrame` writes the
  master copy into the slot's host staging buffer, `recordFrameBegin` copies
  it into the table before the first pass, and `recordFrameEnd` copies the
  table (with its request words) back after the last pass; the next
  `beginFrame` of that slot reads the requests from the staging copy. Still
  one readback of fixed size. Files: `VulkanClusterPagePool.h/.cpp`,
  `VulkanVertexBackend.cpp` (two calls). No shader, layout or ABI change.
- **Cause of the allocations.** `VulkanUploadContext` moved the open deferred
  batch (its acquire lists) into the submitted list and started the next one
  empty, so every tick that uploaded pages grew a new list (two stacks, both
  from the streamer's two upload calls). Recorded batches are now recycled
  (`takeSpareDeferred`, `recycleDeferred`); streamed texture levels use the
  same path and gain the same. The page loaders reserve room for the largest
  page at creation (16 jobs, about 1.5 MiB each).
- **Hidden-window pass timers** (1 process per side, 300 + 600 frames; for
  bisecting only, not admission numbers), resident / 2 GiB pool, GPU frame:
  maze walk before 9.09 / 10.06 ms (+0.96; `gpu.vgeo.shadow.select`
  0.55 / 1.35), after 9.24 / 9.33 ms (+0.09; 0.55 / 0.56); dressed flight
  after 23.99 / 23.91 ms (`gpu.vgeo.select` 3.82 / 3.81,
  `gpu.vgeo.shadow.select` 1.60 / 1.59).
- **Allocation trace** (`--qualification-allocation-trace`, 300 steady
  frames): maze walk before 29 calls / 3,584 bytes in 10 frames; after 0 on
  the maze walk and the dressed flight. The dressed flight's run before the
  loaders were pre-sized still showed a largest frame of 17 calls in its
  first 300 measured frames (storage growing once); not re-run hidden after
  the reservation, the Kamvas run will show it.
- **Checks.** Release build clean, 160/160 tests. Dense fixtures resident
  (`m8b8c-res`, 34) and streamed (`m8b8c-str`, 34), six streamed after a
  300-frame warm-up (`m8b8c-str-w300`) and six streamed scene views
  (`m8b8c-sc-str2`): validation 0 on all 80. Resident against `m8b8-hyb`: at
  most 7/255 (the shadow raster default differs between the two). Streamed
  after 300 warm-up frames is byte-identical to resident on all six; at the
  default warm-up 26 of 34 differ because pages are still arriving at the
  capture frame (as before this change: `m8b6-str-w300` was taken the same
  way).
- **Seen in passing, not changed:** the selection's work-item list is also a
  host-visible buffer read by every selection thread, on both the resident
  and the streamed path. Moving it to device-local memory may lower the base
  selection cost; it needs its own measurement.

### 2027-01-02 - M8b.8c timing: streaming at scene scale after the fix

Owner go-ahead for one run. `m8b-g4sd`, built at `ea8959b`: three pairs, 3
processes per side, 300 + 2,000 frames, native 4K on monitor 0, all preflight
quiet, none failed, 24 minutes. A everything resident, B a 2 GiB pool.

| Scene view | GPU frame A / B (ms) | Streaming cost, before -> after | Persistent A / B (MiB) |
|---|---:|---:|---:|
| Dressed flight | 24.05 / 23.97 | +3.40 -> -0.08 ms | 13,591 / 5,999 |
| Maze walk | 9.94 / 10.03 | +1.26 -> +0.09 ms | 10,531 / 4,022 |
| Meadow near | 4.35 / 4.51 | +0.63 -> +0.16 ms | 2,203 / 3,827 |

- Per pass, A / B: dressed `gpu.vgeo.select` 3.76 / 3.77,
  `gpu.vgeo.shadow.select` 1.69 / 1.65, `gpu.vgeo.reselect` 2.48 / 2.47,
  `gpu.shadow.directional` 13.62 / 13.55; maze 1.41 / 1.44, 0.66 / 0.66,
  1.12 / 1.12, 4.87 / 4.88; meadow `gpu.vgeo.select` 0.65 / 0.83.
- **Allocations:** median 0 and largest frame 0 on every run of both sides.
- **Remaining:** the meadow's main-view selection is 0.18 ms (28%) slower
  streamed. Its 3,600 shrubs share one page table, so every thread's request
  write lands on the same few words; not isolated further.
- **CPU, found by this run.** Non-wait CPU rose with streaming by 2.05 ms
  (dressed, 1.45 -> 3.50) and 1.46 ms (maze) while `frame_fence_wait` fell by
  as much. The gate 4 reading ("a relabelled wait") was wrong: it is the
  request readback, which read the whole table from host-visible memory that
  is not CPU-cached. The staging buffers now ask for cached memory
  (`VK_MEMORY_PROPERTY_HOST_CACHED_BIT`). Hidden-window check on the maze
  walk (1 process per side, 300 + 600 frames): non-wait CPU A / B
  0.83 / 2.29 ms before, 0.83 / 0.89 ms after; GPU frame 9.29 / 9.34 ms;
  allocations 0. Six streamed fixtures after a 300-frame warm-up
  (`m8b8d-str-w300`): byte-identical to resident, validation 0; 160/160
  tests. Not re-timed on the Kamvas.

## Completion report

Written 2027-01-02 at `0e425e3` (branch `m8b-cluster-streaming`). The decision log
above is the record; this section is the summary `AGENTS.md` and the lead prompt ask
for. Gates 1 to 4 were passed by the owner; acceptance is the merge of the branch's
pull request.

### What changed

- **Shadow casters.** One view-generic, hierarchical caster selection serves
  cascades, spot tiles, point faces and probe captures: node culling from cooked
  node bounds, depth-range culling, back-face cones, one-sided casting by material,
  a positions-only mesh stage for opaque casters, and as many traversal steps as the
  deepest hierarchy needs. The cause of M8's lit patches was the cook (the
  simplifier's sloppy fallback removed area); the fallback is off.
- **Deterministic draws.** The main view's selection marks clusters and compacts
  them in a fixed order; two runs of every dense fixture are byte-identical.
  Cluster buffers are created on first use.
- **Paged format (ADR-0021, Accepted).** Clusters own 40-byte vertices, fitted per
  level; the DAG is cut into pages of whole groups (root page up to 64 KiB, others
  up to 256 KiB), coded on disk with meshoptimizer's vertex codec, each with a
  CRC-32C; parent pages and a coarse indexed fallback mesh are cooked; the child is
  read by range. Versions: model schema 10, cluster schema 6, builder ABI 7, layout
  ABI 4. `src/vendor/clusterlod/clusterlod.h` is a project copy with two marked
  changes (MIT, `THIRD_PARTY_NOTICES.md`). No new library.
- **Streaming.** `VulkanClusterPagePool` (one device-local pool, per-frame page
  tables, one readback of page requests) and `ClusterPageStreamer` (priority by
  projected error, parents first, background reads and decode, deferred uploads
  within the budget shared with textures, least-recently-used eviction, slot reuse
  after the frames that saw a page have retired). A cluster whose finer page is
  absent stands in for it, so a missing page is late detail, never a hole. Pool
  size is a project setting (`geometry.page_budget_mib`, 0 = everything resident,
  the default) with an editor control and `--geometry-page-budget-mb`.
- **Geometry follow-ups.** Thin-geometry coverage preservation (on by default for
  double-sided geometry); indexed LOD chains cut from the DAG; orthographic
  selection; debug views (`triangles`, `clusters`, `levels`, `pages`) and a
  freeze-culling view; mirrored opaque instances correct on both paths; the
  no-mesh-shader fallback with a log line and no cluster data loaded; whole-instance
  frustum culling in the main view; editor UI for clusters, the geometry path and
  streaming; the D9025 warnings gone.
- **Scenes and tools** (`tools/m8/`): dressed (3,879 instances), maze (2,992),
  meadow and wall-study generators; `Run-StreamingEyeCheck.ps1`; the `stream`
  timing comparison; Lucy converted locally (research-only).

### Results the prompt asks for

**Shadow fix against the 1.00 ms row** (`intel_sponza_sway`, moving cascades):
M8 1.35 ms; after Phase A 1.26 ms (gate 1, Kamvas); after the positions-only mesh
stage 0.74 ms hybrid and 0.52 ms mesh-only (hidden-window bisect); indexed 0.61 to
0.62 ms. Gate 4 re-timed mesh against hybrid casters within 0.01 ms with hybrid
using 64 MiB more, so **mesh casters are the default**. The row holds on Intel
Sponza. Whole frame, indexed to clusters: Sponza sway +0.62 ms (was +1.12),
Sponza mid +0.28, Washington mid -0.58, close -0.56, sphere grid -1.39 ms.

**Paged format.** Washington 384 MiB on disk / 1,019 MiB resident, cook 96 to
104 s; mammoth 749 / 2,030 MiB, 220 s; Intel Sponza 142 / 227 MiB, 35 to 110 s;
Lucy 779 / 1,620 MiB, 208 s. Washington and Intel Sponza cooked into an empty
cache reproduce the cached hashes. Lane cook cache: 24 GB, of which the
superseded formats' cooks are to be cleared at acceptance.

**Streaming.**

- *Cost* (Kamvas, 3 processes a side, 300 + 2,000 frames, resident against a
  2 GiB pool, GPU frame): single models +0.02 to +0.09 ms; scenes after M8b.8c:
  dressed flight 24.05 / 23.97 ms, maze walk 9.94 / 10.03 ms, meadow near
  4.35 / 4.51 ms. Before M8b.8c the scenes paid 13 to 14%.
- *Memory:* the pool size replaces resident cluster data. Dressed flight
  13.6 to 6.0 GB, maze 10.5 to 4.0 GB; a scene smaller than its pool uses more
  (meadow 2.2 to 3.8 GB). A streamed Washington is the pool plus about 13 MiB.
- *Arrival:* a cold Washington close view is identical to resident after 54
  frames (M8b.4d, before pages shared the upload budget with textures); after the
  budget was shared, streamed equals resident by a 300-frame warm-up and not at 16
  frames. Frames-to-converge with the shared budget was not measured.
- *I/O and upload per frame:* the streamer's tick is 0.015 ms median on the
  dressed flight; uploads are capped at 16 MiB a tick, shared with textures;
  reads and decode run on 16 background jobs.
- *Small pool and fast motion:* owner gate 3, 19 cases in HDR on the owner's
  display: no holes, cracks, flicker or pops. No failed loads; up to about 1,040
  installs and 60 evictions in a flight.
- *Allocations:* 0 in every run of the final timing, streaming included.
- *CPU:* the request readback reads cached memory since M8b.8c (non-wait CPU
  +0.06 ms on the maze walk in a hidden-window check; +1.5 to +2.0 ms before).

**Dressed and occluded scenes.** Resident GPU frame: dressed flight 24.0 ms, maze
walk 9.9 ms, meadow near 4.35 ms. Two of three miss the 6.94 ms budget:
directional shadows are 13.6 ms and 4.9 ms of those frames, the three selection
passes 7.9 ms and 3.2 ms. **Not measured against the indexed path** (it would
load every full mesh, over 13 GB, and was not attempted). The scenes are extreme
by design (hundreds of 17 to 35 million triangle scans).

**Thin geometry and per-level attributes (owner, gate 3).** Coverage preservation
"reads better"; it is the default for double-sided geometry
(`cluster_thin_coverage`), optional for everything (`cluster_preserve_coverage`).
Per-level fitted vertices: no visible difference from source vertices.

**Candidates.**

| Candidate | Outcome |
|---|---|
| Hierarchical caster selection, node culling, one-sided casting | Adopted |
| Light-space depth-pyramid caster occlusion | Not built: not needed for the row on Intel Sponza |
| Positions-only opaque caster mesh stage | Adopted |
| Ordered compaction by marks | Adopted; the list sort was not built |
| Hybrid compute raster for shadow casters | Default changed to mesh (no gain, +64 MiB) |
| Per-level fitted vertices | Adopted (default) |
| Coverage-preserving border dilation | Adopted; default for double-sided geometry |
| Area-aware simplification error | Not needed |
| Arrival transition (dither or geomorph) | Not needed (gate 3) |
| Hardware decompression | Not proposed |
| Whole-instance frustum culling (main view) | Adopted |
| Whole-instance occlusion culling | Moved to M8c |
| Device-local page tables, cached readback | Adopted (M8b.8c) |
| Displacement on the DAG | Prototype only (branch `m8b7-displacement-prototype`, not merged): moved to M8c |
| Foliage at scale | Prototype scenes only: moved to M8c |

**Phase E scope decision (owner, gate 4):** displacement and foliage move to a new
**M8c**.

### Verification

- Release and debug presets: clean builds, 160 of 160 tests each.
- Validation 0 messages on every capture set named in the log; the last sets are
  `m8b8c-res`, `m8b8c-str`, `m8b8c-str-w300`, `m8b8c-sc-str2` and
  `m8b8d-str-w300` (86 captures).
- Streaming off is byte-identical to the resident references; streamed equals
  resident after warm-up; the cluster path off (`--geometry-path indexed`, the
  measurement route) kept the frozen set identical to `m8-vis` at its last run
  (M8b.3; F6-probecap excepted, which is not repeatable on unmodified code).
- Files under 2,500 lines (largest: `GltfModelImporterTests.cpp` 2,463,
  `RenderExtractor.cpp` 2,455, `AssetBrowserPanel.cpp` 2,448).

### Not done or not verified

- The frozen set and the TAA stability metric were not re-run after M8b.3; LOD and
  streaming stability under TAA rests on the owner's eye check, not a metric.
- Catalog-loaded clustered models, the new import and project panels and the
  freeze-culling checkbox have not been tried in the live editor.
- Indexed selection of a DAG-cut LOD level has not been shown on screen.
- Pools above 4 GiB are broken and capped at 4,096 MiB.
- Streamed shadow maps are redrawn every frame while caster views want pages the
  pool does not load (correct image, wasted work).
- Caster lists: 84 MiB per frame slot, and foliage-heavy fly views still overflow
  them; a shared list is the candidate.
- The meadow's streamed main-view selection is 0.18 ms slower (shared request
  words); the selection's work-item list is host-visible on both paths and may
  cost base selection time. Neither was investigated.
- Reflection-probe capture of mirrored indexed instances; probe cluster lists are
  unordered; the parent artifact is read whole at load; upload budget and job count
  are untuned; `VulkanDeletionQueueTests` crashed once in a parallel run and never
  again.
- The streaming CPU fix was checked in a hidden window, not re-timed on the Kamvas.

### ADR and roadmap changes

ADR-0021 (paged cluster format) Accepted, with one correction recorded in it
(the visibility payload names vertices, so cluster draws set bit 30). ROADMAP:
M8b Accepted, M8c created, M7.8 Ready. `FRAME_BUDGET.md` gains the M8b outcome.
Hand-off: `docs/milestones/M8b-to-M7.8-handoff.md`.
