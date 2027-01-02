# M8b to M7.8 hand-off

- Status: **Final** at the M8b completion report (2027-01-02, `m8b-cluster-streaming`).
- Source of truth: `docs/milestones/M8b-cluster-streaming.md` (plan, decision log,
  completion report) and ADR-0021. This document says where things are and what the
  resumed M7.8 Virtual Shadow Maps lead, the M8c lead and the M11 lead need to know;
  it does not repeat the log.

## 1. What exists after M8b

**Cook.** `generate_clusters` builds one cluster DAG per opaque or alpha-masked
primitive. Clusters own 40-byte vertices fitted per level; the DAG is cut into pages
of whole groups (root page up to 64 KiB, others up to 256 KiB), coded on disk, with
parent-page lists and a coarse indexed fallback mesh. Model schema 10, cluster
schema 6, builder ABI 7, layout ABI 4 (`src/renderer/rhi/GeometryClusters.h`).
Settings: `cluster_thin_coverage` (default on, double-sided geometry keeps its
covered area), `cluster_preserve_coverage`, `cluster_keep_source_vertices`,
`cluster_separate_lods`. Files: `src/assets/model/ModelClusterBuilder.*`,
`ModelClusterProduct.*`, `ModelClusterRuntime.*`, `src/vendor/clusterlod/`.

**Streaming.** Off by default (`geometry.page_budget_mib` 0: everything resident).
With a pool, `VulkanClusterPagePool` holds pages in one device-local buffer and
`ClusterPageStreamer` (asset layer) loads what the frame's selection asked for. A
cluster whose finer page is absent is drawn in its place. Pool limit 4,096 MiB.

**Selection and raster** (`src/renderer/vulkan/VulkanClusterGeometry*.cpp`, shaders
`assets/shaders/vgeo_*`): seed per work item (whole-instance frustum test), hierarchy
traversal with node culling, the per-cluster test, ordered compaction, mesh and
compute raster, the late occlusion retest. Main view: hybrid raster by default.
Shadow casters: **mesh by default** (`--geometry-shadow-raster mesh|hybrid`).

**Debug.** `--geometry-debug triangles|clusters|levels|pages`; "Freeze cluster
culling (debug)" in Project Settings and `--geometry-freeze-culling-frame N`.

## 2. What M7.8 Virtual Shadow Maps needs

### 2.1 The problem M7.8 inherits, with numbers

Conventional directional cascades do not survive dense scenes. Native 4K, Kamvas
timing, everything resident (`out/m9/timing/m8b-g4sd-*`):

| Scene view | GPU frame | `gpu.shadow.directional` | `gpu.vgeo.shadow.select` |
|---|---:|---:|---:|
| Dressed flight (3,879 instances) | 24.05 ms | 13.62 ms | 1.69 ms |
| Maze walk (2,992 instances) | 9.94 ms | 4.87 ms | 0.66 ms |
| Intel Sponza sway (one model; hidden-window bisect, M8b.1) | about 4.7 ms | 0.5 to 0.7 ms | about 0.1 ms |

The shadow row is 1.00 ms. On one model it holds; in the generated scenes the
cascades are redrawn every frame under camera motion and draw up to a million caster
clusters (the dressed ground view selects 1,043,285 over four cascades). This, not
the single-model overrun M8 recorded, is what VSM has to remove: cached pages that
survive camera motion, and casters drawn only into dirty pages.

### 2.2 The caster selection interface (as built)

`VulkanClusterGeometryFeature`:

- `planShadowCasters(kind, frame, primitives, scene, views)` plans a caster set;
- `recordShadowSelect(kind, cmd, frame)` runs one seed dispatch and one traversal for
  every view of the set;
- `recordShadowView(kind, cmd, frame, key)` draws one view inside its owner's
  rendering scope.

A view (`ShadowView`; on the GPU `VgeoShadowView`, 128 bytes) is: a world-to-clip
matrix; an orthographic texel size, or a perspective position and focal scale; an
owner key; a **clip rectangle** in NDC (casters outside it are not selected); a
**per-view error in texels** (zero takes the set's); an excluded instance; the
front-face winding. VSM passes one view per dirty page set: the page rectangle as
the clip rectangle and the page's texel density as the error scale.

What VSM must add, which M8b did not build:

- a caster-set kind of its own, with its own capacity and list sizes;
- a draw entry that binds the VSM page-table state and writes into physical pages;
- more than 256 views in one set if needed (a queue entry packs the view index in 8
  bits: `entry.x >> 24` in `vgeo_shadow_traverse.comp`, leaving 24 bits of work
  item).

### 2.3 Caster lists

Each view has five lists (class by alpha and sidedness, plus the software list),
each of a fixed capacity: 2^19 clusters for cascades (84 MiB per frame slot),
8,192 for spot tiles, 4,096 for point faces, 16,384 for probes. Fixed per-view
capacity does not scale to many VSM page views. The recorded candidate is **one
shared list with per-view offsets** (count, prefix sum, write: the pattern the main
view's ordered compaction already uses in `vgeo_compact.comp`). Foliage-heavy fly
views still overflow the cascade lists (about 295,000 clusters dropped; counted in
`IRIDIUM_VGEO_STATS`).

### 2.4 Page-dirty signals

- **Moving instances.** Nothing in the cluster path reports which instances moved.
  The GPU scene keeps each instance's previous transform
  (`instance.references.y`), which the main view's occlusion test already reads;
  the shadow caches' existing caster revisions are the CPU-side signal. VSM needs a
  per-page invalidation from instance bounds, which it must build.
- **Streaming.** A caster view that wants an absent page writes the fourth word of
  the page's table entry (`vgeoRequestCasterPage`); when such a page becomes
  resident, `VulkanClusterPagePool::residencyRevision()` advances and the shadow and
  probe caches add it to their caster revisions. That is one revision for the whole
  pool: VSM should invalidate only the pages whose views wanted the page.
- **Known waste:** with streaming on, caster views keep wanting pages the pool does
  not load, so cached maps are redrawn every frame. Caster views should either
  accept the resident level or stop requesting what was refused.

### 2.5 Cluster raster into shadow pages

- Opaque casters use a positions-only mesh stage
  (`vgeo_shadow_raster_opaque_mesh.spv`): about 55 ns a cluster; cost follows the
  cluster count, not the texel count.
- The compute caster rasterizer (`vgeo_shadow_swraster.comp`) is built and is no
  faster than mesh shaders on the three timed fixtures, with 64 MiB more memory. It
  writes depth with atomics into a buffer and a merge pass copies it; for many small
  VSM pages it may win again, so it is kept behind its switch.
- One-sided materials cast one-sided; mirrored instances cast two-sided; point-light
  faces use the other winding. Keep these three rules.
- The simplifier's sloppy fallback is off in the cook because it removes area and
  leaks light. Do not turn it back on without an area-aware error.

### 2.6 Budget and protocol

- The resident main-view selection is also heavy in the generated scenes (7.9 ms in
  the dressed flight, 3.2 ms in the maze walk, across select, reselect and shadow
  select). Whole-instance occlusion culling is M8c work; M7.8 should not wait for it
  but should know the selection passes are shared.
- Timing is batched and needs the owner's go-ahead each time; the Kamvas run is
  `tools/m8/Run-Gate4Timing.ps1 -Label <x> -Only stream -ManifestFile
  assets/m8-scenes-manifest.v1.json -Fixtures scene_dressed_fly,scene_maze_walk
  -WindowMonitor 0 -RequireQuiet` (24 minutes for three pairs). Regenerate the scene
  manifest with `tools/m8/Generate-SceneManifest.py` (it is not committed).
- Two lessons from M8b.8c that apply to VSM page tables and feedback buffers: a
  buffer the shaders read per element must be device-local (a host-visible page
  table cost 13% of a dense frame), and a buffer the CPU reads back must be
  host-cached (an uncached one cost 2 ms of CPU a frame).

## 3. What M8c needs

Owner decision at gate 4: displacement and foliage are M8c.

- **Foliage.** Prototype scenes exist (`scene_meadow_instances`: 3,600 shrubs;
  `scene_meadow_patches`: 16 merged patches). Findings: with coverage preservation a
  far field stays green but selects about 157,000 clusters for about 45,000 pixels;
  instances cost 36,637 node visits at the far view against 925 for merged patches.
  Direction agreed with the owner: a scatter layer (instances stored per cell, not as
  scene entities), cell-level culling, an aggregate far-field representation, and
  bounded shadow detail for foliage. A terrain and paint tool is not on the roadmap.
- **Displacement.** Branch `m8b7-displacement-prototype` (not merged): 4 x 4 dicing
  of cluster triangles in the mesh stage with procedural displacement. Missing for a
  feature: a height texture binding in the mesh stage, adaptive rate, bounds and LOD
  error that include the displacement, shadows, probes, the compute rasterizer, crack
  control, mirrored instances.
- **Whole-instance occlusion** in the main view (the maze tests 433,083 clusters and
  visits 61,428 nodes to draw 22,057 clusters).
- **Candidate seen at the end of M8b:** the selection's work-item list
  (`items_`, `VulkanClusterGeometrySelect.cpp`) is host-visible and read by every
  selection thread. Not measured.

## 4. What M11 needs

ADR-0021 section 7 is the page-to-CLAS mapping: a page holds whole groups with their
own fp32 positions and local indices, so an acceleration structure is built per
resident page from one address, and cluster ids are stable across residency. The
streamer publishes a page only after its parents and withdraws it only when no frame
can still read it; a CLAS build must hook the same two points
(`ClusterPageStreamer::tick`: publish and evict).

## 5. Open items carried

- Pools above 4 GiB are broken (32-bit offsets somewhere in the cluster shaders;
  not isolated) and capped at 4,096 MiB.
- The frozen set and the TAA stability metric were last run at M8b.3.
- Not tried in the live editor: catalog-loaded clustered models, the new import and
  project panels, the freeze-culling checkbox.
- Indexed selection of a DAG-cut LOD level has not been shown on screen.
- The meadow's streamed selection is 0.18 ms slower (all instances of one model
  write the same request words).
- Frames-to-converge with the shared upload budget, the upload budget and the job
  count are untuned.
- Reflection-probe capture of mirrored indexed instances; unordered probe cluster
  lists; the parent model artifact is read whole at load.
- Streaming for players: the owner wants streaming switchable per project (done) and
  later as a player option; that belongs to a player-settings milestone.
- `VulkanDeletionQueueTests` crashed once in a parallel test run and not again.

## 6. Evidence and disk

- Kept references: `out/m8/captures/m8b8c-res` (dense, resident), `m8b8-sc`
  (scenes), `m8b7-*` summaries; timing summaries `out/m9/timing/m8b-g4-*`,
  `m8b-g4sc-*` (before the fix) and `m8b-g4sd-*` (after).
- Lane `C:\ir-m8b`: cook cache 24 GB (superseded formats to clear), captures 4 GB,
  timing 3 GB; to prune at acceptance with `tools/Prune-Evidence.ps1`.
