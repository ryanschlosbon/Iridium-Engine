# M8 to M8b hand-off (draft: M8 is still in progress)

- Status: **Draft**, written 2026-12-20 while M8 is in progress, so that the state
  survives a change of session. It becomes final at M8 acceptance.
- Source of truth: `docs/milestones/M8-virtualized-geometry.md` (plan, decision
  log, "Unattended session summary"). This document says where things are and what
  the next lead needs to know; it does not repeat the log.
- Branch: `m8-virtualized-geometry` (pushed, no pull request yet).

## 1. What exists

**Cook.** `generate_clusters` (glTF import setting, off by default) builds one cluster
DAG per opaque or alpha-masked triangle primitive with meshoptimizer v1.3 and
`clusterlod.h`: clusters of at most 128 triangles and 128 vertices, group
simplification with locked borders, monotonic error, and a traversal hierarchy. Every
level indexes the primitive's own vertex stream. Each DAG is a child artifact
(`iridium.model-clusters`); the parent model is schema 9 with an `MCR1` reference
section. Files: `src/assets/model/ModelClusterBuilder.*`, `ModelClusterProduct.*`,
`ModelClusterRuntime.*`; tests `tests/assets/ModelClusterBuilderTests.cpp`.

**Runtime data.** With `--geometry-path virtualized` the asset manager loads the
children and uploads them as a fourth stream of the model's geometry arena
(`GeometryArenaStream::Clusters`, layout in `src/renderer/rhi/GeometryClusters.h`:
header, 96-byte cluster records, vertex references, local index bytes, hierarchy
nodes, group ranges). Whole-model residency: **everything is resident**.

**Rendering** (`src/renderer/vulkan/VulkanClusterGeometryFeature.*`, shaders
`assets/shaders/vgeo_*`):

- Clustered primitives leave the indexed main-opaque order each frame and become
  work items.
- "vgeo.select": hierarchy traversal on the GPU (seed, then 16 fixed steps over two
  node queues, indirect dispatch, no readback), then per cluster: level-of-detail
  cut, frustum, back-face cone, and occlusion against last frame's depth pyramid.
- "visibility.raster": one indirect mesh draw per pipeline class
  (`vgeo_raster.mesh`), writing the same visibility payload as the indexed vertex
  stage.
- "vgeo.reselect" and "vgeo.raster.late": this frame's pyramid, the retest of
  clusters hidden last frame, and their draws (two-pass occlusion).
- Shadows (directional cascades, spot tiles, point faces): cluster casters selected
  per view inside each owner's compaction pass and drawn depth-only, two-sided, in
  each view's scope.

**Switches** (all on the command line): `--geometry-path indexed|virtualized`
(default `indexed`), `--geometry-error-pixels`, `--geometry-occlusion`,
`--geometry-traversal`, `--geometry-shadow-casters`, `--geometry-shadow-error-texels`,
`--geometry-debug triangles`.

**Tools:** `tools/m8/` (fixture generator, dense manifest generator, capture and
comparison scripts, cluster sidecar variant, eye-check script), `IridiumObjToGltf`,
`IridiumClusterDagProbe`, cluster report in `IridiumInspectCookedModel`.

## 2. What M8b (streaming) builds on

- **Page and group granularity is not in the format yet.** Clusters carry their
  group; groups are contiguous cluster ranges; nodes reference groups. There is no
  page id and no fixed-size page. A streaming unit of "a group's clusters plus their
  vertex references and local indices" is natural, because selection already
  reasons per group, but the vertex stream is the primitive's whole stream.
- **The shared vertex stream is the main obstacle to streaming geometry.** Clusters
  reference stream vertices by index; the stream is uploaded whole with the arena.
  Streaming triangles without streaming vertices saves little on scans (72-byte
  vertices against about 12 bytes of cluster data per triangle). M8b needs either
  per-page vertex data (duplicating border vertices, as Nanite does) or a compact
  vertex format (the M8 compact-vertex candidate, not started).
- **Selection must learn "requested but not resident".** Today the cut assumes every
  cluster exists. With partial residency the cut has to stop at the finest resident
  ancestor and report the pages it wanted; the node queues and counters in
  `vgeo_traverse.comp` are the place.
- **No feedback path exists.** The design rule so far is no readback. M8b needs one
  small, bounded readback (page requests), delayed by a frame or two.
- **Sizes to plan with** (cluster data only, all resident): Washington 16.9M
  triangles, 213 MB; mammoth 35.2M triangles, 434 MB; Intel Sponza 3.7M triangles,
  47 MB. Vertex streams on top: 72 bytes per vertex.

## 3. Known problems and open items

Each has a decision-log entry with the evidence.

1. **Thin, disconnected geometry loses coverage** at distance (grass-like fixture).
   Structural with a shared vertex stream; options listed in the log.
2. **Cluster casters are drawn two-sided** because the one-sided draw left lit
   patches on Intel Sponza that the indexed casters shadow. Cause not found.
3. **Draw order is a race** (atomic appends), so images vary by about 0.001% of
   pixels where surfaces coincide. A prefix-sum compaction would fix it.
4. **Reflection-probe captures** draw clustered models as clusters since M8.7c
   (2026-12-28). The capture-face set must name the mesh stage or the reference
   driver loses the device (unexplained; see the decision log).
5. **Shadow selection is brute force** (every cluster per cascade), without
   occlusion. A compute rasterizer for small directional casters exists as an
   candidate (`--geometry-shadow-raster hybrid`, M8.7d). Timed at gate 4: a fixed
   cost of about 0.3 ms a frame, a 0.68 ms win with tens of thousands of small
   clusters in the cascades; opt-in until that fixed cost is cut.
6. **Hierarchy nodes are not frustum- or occlusion-culled**; only clusters are.
7. **Editor:** catalog-loaded models request clusters since the last M8.7 commit,
   but that path has not been run in the live editor, and there is no editor UI for
   `generate_clusters`.
8. **No cluster or DAG-level colour view** (the payload has no room); only triangle
   colouring.
9. **Orthographic main views** are not handled by the level-of-detail projection.
10. **One compiler command-line warning** (D9025) from the exception setting of
    `ModelClusterBuilder.cpp`.
11. **Not started:** M8.5 indexed follow-ups; M8.6 is built and timed (gate 3: opt-in candidate, default `mesh`, fixed cost of 0.2 to 0.3 ms a frame to cut in the gate 4 batch); M8.8 candidates (64-triangle clusters, compact vertices, fused raster and
    resolve, tighter cluster records), M8.9 qualification, and the gate 4 timing.
12. **Mirrored opaque instances** render inside-out on both geometry paths
    (pre-existing: no mirrored pipeline for opaque draws).
13. **Local content state:** resolved 2026-12-28 (Porsche 930 manifests re-pinned).
14. **Coarse levels reuse original vertex normals.** Kept crease vertices carry
    normals that face away from the light, which shows as dark single pixels along
    folds and silhouettes (worse without TAA). Needs per-level vertex attributes,
    the same cooked-format work as item 1.
15. **Cluster draw order is not deterministic.** With identical settings the cluster path's
    image on Intel Sponza differs between runs in a few pixels (depth ties drawn in
    the order the selection's atomics filled the lists). Byte-exact comparisons of
    cluster captures are therefore unreliable on scenes with coplanar surfaces; M8.9
    should either order the lists or compare with a tolerance.
16. **CPU classification narrowed, not removed (owner decision 2026-12-28).** The
    CPU still frustum-tests forward-opaque primitives (about 10% of primitives), whose
    draws are recorded per object. Full removal needs a GPU-driven forward-opaque
    path; decide it together with whether forward-opaque materials move into the
    visibility resolve, which would make that path unnecessary.
17. **Discrete LODs and the DAG are simplified separately** (M8.8d). The indexed
    path's LOD chain could be cooked from uniform cuts of the cluster DAG so both
    paths simplify alike; drawing clusters through indexed draws was judged not
    worth its index memory. Do it with the per-level attribute work.
18. **M8.8 candidates, decided at gate 4 (2026-12-29):** `cluster_triangles_64`
    stays a cook option (no measurable difference from 128). Compact vertex fetch
    (ADR-0020, Rejected) and fused lighting (ADR-0006 point 5) were timed, showed
    no gain and were removed; so were device-local count bins (M8.5a). Their code
    is in the history at `9b61b96`.
19. **The cluster feature allocates its list and queue buffers at start-up** even
    when no clustered model is loaded (`--geometry-path auto` is the default since
    gate 4). Allocate them when the first clustered model becomes resident.

## 4. How to check the work

```powershell
. tools/m7r/Enter-DevShell.ps1
cmake --build out/build/x64-release
ctest --test-dir out/build/x64-release
powershell -File tools/m8/Run-DenseCaptures.ps1 -Label a
powershell -File tools/m8/Run-DenseCaptures.ps1 -Label b -Clusters -Validation
python tools/m8/Compare-DenseCaptures.py a b
```

Reference checks that must keep holding:

- `--geometry-traversal off` (brute force, no cone test) and the default give
  byte-identical images on the scan fixtures.
- `--geometry-occlusion off` and the default give byte-identical images on the scan
  fixtures, static and moving.
- The frozen set on the indexed path stays identical to `m9d-d4-vis`.
- Two tests fail for known local reasons: `BenchmarkManifestTests` (Porsche 930 pin)
  and `CookSceneCliTests` (worktree path length).
