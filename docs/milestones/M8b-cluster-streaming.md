# M8b - Cluster streaming and geometry follow-ups

- Status: **Proposed** (plan written 2026-12-30; awaiting owner approval before the
  first implementation slice). Active slice: M8b.0 (audit, plan, baselines).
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
- **Interface for M7.8.** The view set is a plain array, so VSM passes one view per
  dirty page set (page rectangle as the clip planes, page texel density as the error
  scale). The interface is recorded in the M7.8 hand-off.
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
    Evidence: `out/m8b/*.log`, `out/m8/captures/m8b0-c1..c3`,
    `out/m7r/captures/m8b0-*` (pruned to summaries).

## Completion report

To be written at acceptance, following `AGENTS.md` and the lead prompt's list.
