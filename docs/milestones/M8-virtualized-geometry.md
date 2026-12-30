# M8 — Virtualized geometry: cluster DAG and mesh-shader path

- Status: **Accepted 2026-12-29** (history: plan approved 2026-12-20; M8.0 accepted, gate 1 passed; M8.1 done; M8.2 done; M8.3 and M8.4 done except the cluster/level view; **gate 2 passed 2026-12-28**; ADR-0019 accepted; M8.6 candidate built and timed; **gate 3 decided 2026-12-28: hybrid stays an opt-in candidate, default `mesh`**; M8.5 done as candidates (a, b) and a narrowed CPU pass (c); M8.7 and M8.8 done; **gate 4 first timing batch and owner decisions 2026-12-29: `--geometry-path auto` (virtualized when supported) is the default; fused lighting, compact vertex fetch and device-local count bins rejected and removed**; hybrid rasterizers optimised twice, retimed, and **made the default for the main view and directional shadow casters 2026-12-29**; **M8.9 done and M8 accepted by the owner 2026-12-29**)
- Lead: M8 milestone lead (Claude Code), branch `m8-virtualized-geometry`, one PR into `main`
- ADRs: 0001, 0003, 0006 (decision points 5 and 6), 0010, 0014, 0016, 0017
- Dependencies: M3, M7 (accepted), M9/M9c/M9d contracts
- Entry: `docs/milestones/M9d-to-M8-handoff.md`, `M7-to-M9c-handoff.md` section 6,
  `docs/milestones/M8-task-lead-prompt.md`
- Last updated: 2026-12-29

## Objective and user-visible outcome

Film-quality assets with millions of triangles render at native 4K with no visible LOD
steps, at a cost that fits the 1.20 ms "visibility, depth and surface data" row, while
small meshes are no slower than today. Concretely, when M8 is accepted:

1. The owner can edit materials on every local asset (M8.0).
2. A model can be cooked into a cluster DAG and drawn through a virtualized path that
   picks detail per cluster on the GPU each frame, culls hidden clusters, and writes the
   same visibility payload the resolve already reads.
3. The virtualized path is a per-workload, per-capability choice with a switch and a
   quality level; with it off, images are byte-identical to today.
4. Hidden geometry is no longer drawn by default on either opaque path (two-pass Hi-Z).
5. The cooked clusters are ready for M11 cluster acceleration structures, M8b streaming
   and M7.8 Virtual Shadow Maps without a recook.

## Current context (audited 2026-12-20, `main` at `94cca43`)

Renderer:

- Visibility payload: one `R32G32B32A32_UINT` texel; `x` = dense primitive index
  (bit 31 = front-facing), `yzw` = three vertex indices in the primitive's vertex stream;
  empty = all ones (`rhi/VisibilityPayload.h`, `include/visibility_payload.glsl`). The
  indexed raster gets vertex indices through `pervertexEXT`. The resolve fetches 72-byte
  vertices by buffer device address from the LOD0 geometry's address-table entry, which
  serves every LOD because LODs share the stream, and derives velocity from current and
  previous instance transforms.
- GPU scene ABI 2 (`rhi/GpuScene.h`): instance, primitive, geometry records; discrete
  LOD is a chain of geometry records. Tables are set-4 storage buffers visible to
  vertex, fragment and compute stages only.
- Culling: `VulkanOpaqueIndirectCuller` (deterministic bin compaction, CPU plan and CPU
  expected counts) and `VulkanIndirectViewCuller` (shadow and probe, independent regions
  per work item). Commands and counts are in host-visible memory.
- Hi-Z: single pass on last frame's depth, CLI-only (`--experimental-depth-*`), and
  history is accepted only when the camera and the occluder content are exactly
  unchanged. It cannot be a default as it stands.
- R5c.4e: `RenderExtractor::classifyMainView` feeds forward-opaque packets, the
  selection queue, the culler's expected counts and the direct fallback.
- No mesh-shader code, no 64-bit atomics or `shaderInt64`, and the shader glob,
  descriptor stage flags, push ranges and graph access stages do not know task or mesh
  stages. Vulkan 1.3 instance.

Assets:

- Importer `iridium.gltf-model` is at version 8; frozen legacy version 7 is still
  registered. Cooking uses the sidecar's recorded version; import and "Apply and
  reimport" already move a version 7 sidecar to 8 keeping the asset GUID, settings and
  matched subasset GUIDs; plain "Reimport" does not. There is no explicit upgrade
  action. Sidecar writes are temp-file plus atomic replace, with no backup.
- Material editing is disabled below importer 8 in one place
  (`AssetImportSettingsEditor.cpp:140-150`).
- Cooked model schemas: 6 (legacy v7 output), 7 (v8), 8 (v8 with texture children);
  5 is read-only. `CookedModelPrimitive::meshletSection` is serialized and never used.
- `ModelLodGenerator` is hand-written; **meshoptimizer is not in the build.**
- Child products: `CookProduct.children`, feature suffix `+child-artifacts-v1`,
  `ModelTextureChildren`; the per-primitive LOD cache keys on primitive GUID, content
  hashes, generator ABI and settings.

Corrections to the lead prompt (source is authoritative):

| Prompt says | Found |
|---|---|
| Cooked model is schema 7 | 7 and 8 are current; the v7 sidecars cook schema 6 |
| `BenchmarkManifestTests` pins manifest hashes | It re-checks content hashes inside manifests; a mismatch stops the manifest loading. About 17 manifests pin the Alfa sidecar, 2 the Carrera, 1 Sponza |
| `m3-owner-check` is at v3 and upgradable | Its sidecar is misnamed (`m3labowner.iridium.meta` for `m3labowner.gltf`), reported as missing source, and importer 3 is not registered |
| Stanford Lucy was not downloaded | It is in `_incoming/stanford_lucy`, marked owner-approved for local testing only |
| Hi-Z needs only a default flip | Its history rule rejects any camera motion; default-on needs the two-pass design |

## Invariants

- One GPU scene and identity model (ADR-0003, ADR-0014). Cluster data extends the
  geometry tables; no mesh-shader-only scene database. Cluster and primitive identity
  are stable; GPU slots are transient.
- Every emitter writes the same visibility payload. The resolve's outputs, deferred
  lighting and every G-buffer consumer are unchanged.
- Velocity from every opaque writer; a LOD change must not create motion. Alpha is
  revealage (1). No jitter in culling, LOD or Hi-Z.
- Packed material records and shared includes only; new shared-shader branches are
  timed on a route that does not take them; loops get run-time bounds.
- The virtualized path is off on the pinned measurement route until admitted
  (`Get-M7REngineBaseArgs` pins it off); disabled is byte-identical to absent.
- Declared graph passes and resources only; no blocking uploads or
  `waitForAllFrames`; zero steady-frame allocations on timing routes.
- New code in feature owners; files under 2,500 lines; no test hooks in core
  interfaces; shipping preset clean.
- Cooks stay byte-deterministic and thread-count independent. Old products are
  rejected and recooked, never guessed.
- Timing is batched to gate 4. Third-party content never enters the repository.

## Scope and non-goals

In scope: opaque and alpha-masked geometry; the M8.0 upgrade; the cooked DAG; mesh-shader
raster; GPU selection and culling; two-pass Hi-Z on both paths; the software rasterizer as
a measured candidate; cluster caster submission for existing shadow and probe consumers;
the M7 follow-ups (device-local count bins, R5c.4e removal, fused path, compact vertex).

Not in scope: cluster streaming, displacement, tessellation, foliage fallbacks (M8b);
Virtual Shadow Maps (M7.8); CLAS, partitioned TLAS and ray tracing (M11); transparent
clustering; M9b, M10, M10b; neural texture compression (M14); the carried TAA items and
the Porsche mixed-class glass defect. Not adopted: GPU work graphs, displaced micro-meshes.

## Design and data flow

### D1. Sidecar upgrade (M8.0)

A named action, `upgradeAssetImporter(source)`, in the asset library, exposed as
"Upgrade importer" in the Asset Browser (shown when a sidecar is below the current
version) and as `IridiumImportAsset --upgrade <source> | --upgrade-all <root>
[--dry-run]`. It reuses the existing import path (GUID, settings and subasset matching
are already preserved there) and adds what is missing for a transaction:

- write `<sidecar>.bak-v<old>` before replacing; restore it if the import, the subasset
  match, or the follow-up cook fails;
- refuse and report on an ambiguous subasset fingerprint instead of half-upgrading;
- report what changed (version, added subassets, dropped settings keys: none expected);
- refresh the catalog so material records pick up the new version.

`m3-owner-check` gets a repair step: rename the sidecar to the expected name, then a
fresh import that keeps its asset GUID (importer 3 has no registered recipe).

Pins: after the upgrade, re-pin every manifest that names the three sidecars in one
pass (the generators for the m7c manifests, a small re-pin script for the m7 ones), and
run the frozen set on both opaque paths to state whether any image changed. Expectation,
to be verified: none, because the v7 and v8 recipes produce identical geometry and
material sections.

### D2. One re-pin, not two

The DAG does **not** bump the glTF importer version. Clusters are child products with
their own cook key, and the parent's cooked schema advances; neither is recorded in a
sidecar. Sidecars change only when an asset opts in through a new, optional import
setting, and a sidecar without that key keeps its bytes. Benchmark fixtures that need
clusters use out-of-tree metadata copies (the `New-LodMetadata.py` precedent). So M8.0's
re-pin is the only one the existing manifests need.

### D3. Cooked cluster DAG (M8.2)

- **Builder:** meshoptimizer (MIT, v1.3 or later, pinned by commit through
  FetchContent) and `clusterlod.h` (MIT single header, vendored under `src/vendor` with
  any modification recorded). Pipeline per the director decision: spatial meshlets,
  `meshopt_partitionClusters`, border-locked attribute-aware simplification,
  re-clustering, monotonic error with merged sphere bounds, and the per-level hierarchy
  for traversal. The exact `clusterlod` API and its options are read from the pinned
  source at integration, not from memory.
- **Shared vertex stream.** Simplification is configured to keep original vertices
  (no new or moved vertices), so every DAG level indexes the primitive's existing
  vertex stream. This is the key design choice: the visibility payload, the resolve,
  velocity and the address table need no change, and vertices are not duplicated per
  level. If the pinned builder cannot guarantee it, that is a decision-log entry and an
  ADR-0006 amendment before M8.3, not a silent change.
- **Per cluster (CLAS-ready):** at most 128 triangles and 128 vertices (64/64 is the
  M8.8 alternative); `uint8` local indices; a cluster-local vertex list referencing the
  stream (a `uint32` per cluster vertex), which gives M11 a per-cluster vertex range
  with fp32 positions gathered from it; a per-triangle material or geometry id (one
  per cluster while a primitive has one material, widened only if needed); bounding
  sphere, normal cone, own error and parent-group error and bounds; a stable cluster id
  (ordinal within the primitive's product, never `0xFFFFFFFF`); group and page ids for
  M8b.
- **Product layout:** each primitive's DAG is a child artifact keyed by primitive GUID,
  vertex and index content hashes, builder ABI version, settings and a feature string,
  like the LOD cache. The parent model schema advances to 9 and carries a cluster
  reference section (the texture-reference pattern). `meshletSection` becomes the
  per-primitive index into it. Readers reject schemas they do not write for this path;
  `AssetManager::geometryIdentityOf` includes the new section. A material-only edit
  rebuilds no clusters.
- **Opt-in:** import setting `generate_clusters` (off / on / auto by triangle count),
  with the triangle limit as the quality knob. Discrete LOD chains stay for the indexed
  path; whether the DAG can serve it is decided in M8.8 and recorded.
- **Determinism:** fixed seeds, index-ordered job results (`runCookJobs`), no
  thread-count dependence; tested in-process, across processes and at 1, 8 and 32
  threads.

### D4. GPU representation and residency

Cluster records, hierarchy nodes, local indices and vertex-reference lists upload into
per-model buffers through the existing staged, 4 MiB-part geometry path, with their
addresses added to the geometry address table. The geometry record gains a cluster-root
reference (GPU scene ABI 3). Whole-model residency in M8; the page ids exist so M8b can
make it partial.

### D5. Selection and culling (M8.4)

Compute passes in a new `VulkanClusterFeature`, declared in the graph:

1. Instance cull (frustum, then occlusion) seeds a node queue.
2. Hierarchy traversal in a fixed number of multi-pass steps with indirect dispatch:
   test node bounds; descend where the projected error is above the threshold.
3. Cluster test: draw when own error is at or below the threshold and the parent
   group's is above it (crack-free by the DAG's monotonic error), then frustum,
   normal-cone and occlusion tests. Output is a visible-cluster list and a count,
   device-local.
4. **Two-pass occlusion:** pass one tests against last frame's pyramid using previous
   transforms and draws; the pyramid is rebuilt from this frame's depth; pass two
   re-tests what pass one rejected and draws the newly visible. Nothing is hidden for a
   frame after a camera move, so the "camera unchanged" restriction goes. Fail-visible
   rules stay (invalid bounds, missing history, cuts, near-plane crossings draw).

The error threshold is the quality level (pixels of error, default 1.0 at output
resolution, so a swap is sub-pixel). Main, shadow and probe views run selection
independently with their own thresholds. No readback anywhere; telemetry uses the
existing device counters. Debug views: cluster id, LOD level, triangle density,
occlusion pass.

### D6. Rasterization (M8.3, M8.6)

- **Mesh shaders:** `VK_EXT_mesh_shader` behind a capability bit
  (`hasMeshShader`); draws by `vkCmdDrawMeshTasksIndirectCountEXT` from the
  visible-cluster list. The mesh shader emits positions and, per vertex, the stream
  vertex index; the existing `visibility.frag` logic writes the unchanged payload,
  including alpha-mask clipping. Required plumbing: `.mesh`/`.task` in the shader glob,
  task and mesh stage flags on the global, GPU-scene and push ranges, and graph storage
  access stages.
- **Software rasterizer (candidate):** a compute pass for clusters whose triangles are
  near or below pixel size, writing depth and id with 64-bit atomic min into a storage
  buffer or `R64_UINT` image. How that joins the payload is the M8.6 decision, measured
  between (a) a merge pass that expands id to the four-word payload and writes depth,
  and (b) a resolve that reads the 64-bit target directly. Recorded as an ADR-0006
  amendment or a new ADR at gate 3. Admitted per workload only if the whole path wins.
- **Selection of path:** project setting and CLI `--geometry-path indexed | virtualized
  | auto`; `auto` uses the virtualized path for primitives that have clusters when the
  device has mesh shaders. The measurement route pins `indexed`.

### D7. Indexed-path follow-ups (M8.5)

Two-pass Hi-Z on the indexed culler with the same pyramid and rules, default on;
counts in device-local memory with a small copy-back for telemetry; forward-opaque and
the selection highlight move to GPU visibility, after which `classifyMainView` and the
CPU expected-count check are removed (the check moves to the qualification harness).

### D8. Shadows and probes (M8.7)

`VulkanIndirectViewCuller` consumers gain a cluster work kind: per-view selection with
shadow and probe thresholds, position-only mesh-shader pipelines, the same independent
regions per cascade, tile and face. The interface is the visible-cluster list plus a
per-view page request hook, which is what resumed M7.8 will consume.

## Vertical slices

Each slice: plain-language explanation first, then implementation; build stays green;
correctness evidence only until gate 4; commit and push on acceptance; prune evidence.

| Slice | Content | Evidence and completion |
|---|---|---|
| **M8.0** Asset-format upgrade | D1; upgrade all local assets; re-pin; decide the Porsche 930 pin (open question 3) | Unit tests for upgrade, rollback, ambiguous match; frozen set on both paths with a stated image verdict; `BenchmarkManifestTests` green. **Gate 1:** owner edits a material on the Alfa |
| **M8.1** Audit, content, baselines | Fixture pipeline for `_incoming`; procedural dense fixtures (committed); licence check inside the Intel zips; baselines `m9d-d4-vis` / `m9d-d4-gb` reconfirmed | Fixture manifest; triangle counts; baseline hashes |
| **M8.2** DAG cook | D2, D3; dependency, notices | Determinism and recook tests; DAG validity checks (monotonic error, closed cuts, limits); cook time and size on the dense scans |
| **M8.3** Mesh-shader raster | Capability, plumbing, full-detail (leaf) cluster raster into the payload | Payload identity against the indexed path at full detail (byte-identical payload expected up to triangle order ties); validation clean; fallback on devices without the extension |
| **M8.4** GPU selection and culling | D5, debug views, quality setting | Cut correctness against a CPU oracle in the harness; no cracks (edge-mismatch check); image comparisons by error threshold. **Gate 2:** dense scans and Sponza beside the indexed path, with LOD views |
| **M8.5** Indexed follow-ups | D7 | Frozen identity where occlusion removes nothing; occlusion fixtures (motion, disocclusion, cuts); selection and forward-opaque parity |
| **M8.6** Software rasterizer | D6 candidate and payload ADR | Coverage and depth agreement with hardware raster within stated rules; identity of resolved images. **Gate 3:** mesh-only versus hybrid |
| **M8.7** Cluster casters | D8 | Shadow and probe image comparisons against indexed casters; independent-visibility tests |
| **M8.8** Candidates | Fused raster/resolve; compact vertex (ADR, fidelity-gated); 64 versus 128; DAG for the indexed path | Each classified: admitted, selectable, rejected or deferred, with evidence |
| **M8.9** Qualification | After **gate 4** (timing go-ahead): trimmed protocol timing, LOD-transition stability under TAA with the M9 motion tools, both opaque paths, frozen identity with the path off, memory | Completion report; ROADMAP, FRAME_BUDGET, PROJECT_CONTEXT; `M8-to-M8b-handoff.md` |

Order note: M8.5 does not depend on M8.3–M8.4 beyond the shared two-pass pyramid work,
so it may move earlier if that helps; only one slice is in progress at a time.

## Delegation and integration

The lead owns integration and all shared surfaces: GPU-scene and RHI headers, the
visibility and resolve shaders, the model product schema, the graph and executor, and
CMake. Subagents do read-only audits, the cook and determinism harnesses, fixture
generation and isolated shaders; any parallel writer gets its own worktree, and at most
two lane worktrees exist. The branch worktree is `.claude/worktrees/m8`; the owner's
checkout is never switched or cleaned.

## Verification

- Builds: `x64-debug` and `x64-release` through `tools/m7r/Enter-DevShell.ps1`; full
  `ctest` per slice. Known worktree-only failures (CRLF fixtures, MAX_PATH) and the two
  timing-sensitive tests are reported, not hidden.
- Vulkan validation clean on every new route.
- Identity: `Run-FrozenCaptures.ps1` / `Compare-FrozenCaptures.ps1` with the
  virtualized path off, on both opaque paths, at every slice that touches shared code.
- Virtualized correctness: payload identity at full detail; CPU cut oracle; crack
  check; error-threshold image series; TAA motion evaluation at gate 4.
- Cook: determinism (in-process, cross-process, thread counts), recook matrix
  (material edit rebuilds no clusters), time and size.
- Timing (after gate 4 only): 3 processes per side, 300 + 2,000 frames, visible window
  on the AW3225QF with the owner's permission each time, run-time estimate first.
- Memory: persistent cluster bytes per asset, transient graph memory, VRAM.

## Risks, fallback and rollback

| Risk | Mitigation |
|---|---|
| The builder cannot keep every level on the original vertex stream | Verified first in M8.2; fallback is a per-cluster vertex block with a payload amendment (ADR) before any raster work |
| Simplification stalls on scans with poor topology or many material borders | Report stuck clusters at cook time; the DAG stays valid with coarser levels simply larger |
| Two-pass Hi-Z costs more than it saves on open scenes | Per-workload switch; default decided with gate 4 numbers |
| 64-bit atomics or mesh shaders missing on a device | Capability bits; mesh-only or indexed fallback |
| Dense scans exceed memory without streaming | M8 uses whole-model residency; scan fixtures sized to fit; streaming is M8b |
| Shared-shader edits slow untouched routes | Unused-route timing at gate 4; new stages kept in their own shaders |
| Disk | Dense cooks and evidence pruned per slice; C: 270 GB and D: 235 GB free at start |

The indexed path remains the fallback, the comparator and the small-mesh choice
throughout; turning the virtualized path off restores today's renderer exactly.

## Open questions for the owner

1. **Plan approval**, including the "no importer bump for clusters" approach (D2).
2. **Conversion tool** for the non-glTF content (needed from M8.1, not for M8.0):
   - Scans (OBJ): proposed is a small in-house `IridiumObjToGltf` tool, no new
     dependency (OBJ is a simple text format; the tool writes a glTF with a binary
     buffer).
   - Bistro (FBX): proposed is Blender's command line as an external tool, run by hand
     once, never linked or shipped (Blender is GPL; using it as a separate program
     places no licence terms on the engine or on the converted files). The alternative
     is linking assimp (BSD-3-Clause), which adds a large dependency for one asset.
3. **Porsche 930 sidecar:** its pin has differed from the owner's edited sidecar since
   M9d. Re-pin it to the edited file in the M8.0 pass (the `T-PC2-glass` routes load
   again, and their images change to the edited materials), or leave it.
4. **Stanford Lucy** is present and marked local-testing only; confirm it may be used
   as a research-only fixture.

## Unattended session summary (2026-12-20, for the owner's return)

The owner left the lead to work through M8 alone and asked for the decisions to be
recorded. The detail is in the decision log entries marked **(unattended)**; this is
the short list. Every item can be reversed.

**Where M8 stands**

| Slice | State |
|---|---|
| M8.0 format upgrade | accepted (gate 1 passed) |
| M8.1 dense content and baselines | done |
| M8.2 cooked cluster DAG | done |
| M8.3 mesh-shader raster | done (first virtualized images) |
| M8.4 GPU selection and culling | level-of-detail cut, frustum, two-pass occlusion and hierarchical traversal done; a cluster/level view not done |
| Gate 2 (first virtualized images) | **material ready, waiting for the owner** |
| M8.7 cluster casters | directional, spot and point shadows done; reflection probes done 2026-12-28 (M8.7c); software-rasterized directional casters built as an opt-in candidate (M8.7d), timing at gate 4 |
| M8.8 candidates | done 2026-12-28, decided 2026-12-29: 64-triangle clusters stay a cook option (128 default); compact vertex fetch (ADR-0020) and fused lighting rejected after timing and removed; DAG for the indexed path deferred to M8b |
| Gate 4 (timing, defaults) | first batch timed 2026-12-28; owner decisions 2026-12-29 (see the decision log); hybrid rasterizers optimised and retimed twice; **hybrid is the default for both (owner, 2026-12-29)**. Gate 4 closed; budget lines are written at M8.9 |
| M8.9 qualification | not started |

Nothing has been timed (owner rule). The default geometry path is still `indexed`.

**Decisions taken without the owner**

1. *Slow cooks.* The 5.5-hour mammoth cook was the importer's triangle-order
   optimiser, not the LOD generator. Rewritten to give the same order in near-linear
   time; cooked bytes are unchanged (checked against the old code and on seven real
   models).
2. *Cooked format.* One cluster-DAG child artifact per primitive, model schema 9 with
   a reference section, opt-in `generate_clusters` setting with no importer bump.
   `auto` mode and the 64-triangle knob are deferred.
3. *clusterlod.h* is used from the pinned meshoptimizer checkout, not vendored.
4. *GPU data.* Clusters are a fourth stream of the model's geometry arena; the
   GPU-scene ABI was **not** bumped to 3 (the plan said it would be).
5. *Switches.* `--geometry-path indexed|virtualized` (no `auto` yet),
   `--geometry-error-pixels` (default 1), `--geometry-occlusion on|off`,
   `--geometry-traversal on|off`, `--geometry-shadow-casters on|off` (all default
   on), `--geometry-debug triangles`.
6. *Selection* walks each model's cluster hierarchy on the GPU (multi-pass, no
   readback). The original brute-force pass is kept behind
   `--geometry-traversal off` as the reference; both give identical images.
7. *Occlusion* uses its own half-resolution depth pyramids rather than the M7 one.
8. *Raster state* for cluster draws is fixed per class (opaque or masked, one- or
   two-sided), not taken from each material's pipeline record.
9. *Porsche 930 sidecar* was left as the owner's editor session changed it; its pin
   was not updated, so the M7C owner-case manifest does not load and one test fails.
10. *Intel Sponza* is used for local testing under its actual licence (personal and
    educational use), which is not the CC-BY the library note claims.
11. *Deterministic draw order* was not pursued: virtualized images vary by about
    0.001% of pixels between runs where surfaces coincide (depth-tie class).
12. *Shadows.* Clustered models cast directional, spot and point shadows as
    per-view selected clusters. They are drawn **without face culling**, because a
    one-sided draw left lit patches on Intel Sponza for a reason not found.
13. *Cook key.* A clustered model's cook key now includes the cluster builder's
    revision and defaults (a stale-cache bug found on the way).
14. *Thin, grass-like geometry* is left as it is: it loses coverage at distance,
    the cause is structural, and the options are listed in the log for M8.8.
15. *Capacities* (visible clusters per list, node queue, items per frame, shadow
    views) are first guesses; overflow is counted, never written out of bounds.
16. *Editor.* Catalog-loaded models request clusters on the virtualized path, but
    this was only compiled and unit-tested, not run in the live editor.

**Needs the owner**

- *(All items below were answered on 2026-12-28 except the Alfa note, open
  questions 2 and 4 and the colour view; see the decision log.)*
- **Gate 2:** run `powershell -File tools/m8/Run-EyeCheck.ps1` (it covers one
  monitor: each fixture live at 4K in HDR, indexed, then virtualized, then the
  triangle views, with a dialog before each; `-WindowMonitor` picks the screen).
  Stills are in `out/m8/keep/` (virtualized next to indexed, and the triangle
  view); `tools/m8/Run-DenseCaptures.ps1 -Label <name> -Clusters` captures the
  whole set. Known weak point: the thin-detail (grass-like) fixture loses coverage
  at distance.
- Porsche 930: re-pin to the current sidecar, or restore the old settings.
- Alfa: the owner's gate-1 edit is saved beside the sidecar as
  `…meta.owner-edit-2026-12-20`; the pinned sidecar is back in place.
- Open questions 2 (Bistro conversion tool) and 4 (Lucy as a research-only fixture).
- Whether cluster and DAG-level colouring is wanted for gate 2 (it needs a debug side
  channel; only triangle colouring exists).
- ADR-0019 (Proposed): the software rasterizer's design, to accept or change before
  M8.6 is built.

## Decision log

- 2026-12-20 — Plan drafted from the audit; corrections to the lead prompt recorded
  above. No ADR change yet.
- 2026-12-20 — **Plan approved by the owner.** Open questions 2 (conversion tools),
  3 (Porsche 930 pin) and 4 (Lucy) were not answered and stay open; none blocks M8.0.
- 2026-12-20 — **M8.0 implemented** (awaiting gate 1, the owner's material edit).
  - Code: `upgradeAssetImporter`, `restoreAssetImporterBackup`,
    `latestImporterVersion` (`assets/AssetImport.*`). Every importer-version change,
    including the editor's settings apply, now copies the previous sidecar to
    `<sidecar>.bak-v<old>` before the atomic replace; the upgrade first runs a
    no-write pass, so a rejected setting or an ambiguous subasset match changes
    nothing. `IridiumImportAsset --upgrade | --upgrade-all | --restore [--dry-run]`.
    "Upgrade importer" in the Asset Browser's settings pane queues an unchanged
    settings update, which reimports, recooks and republishes through the existing
    path. Deviation from D1: a failed follow-up cook does not restore the sidecar
    automatically; the backup stays and `--restore` puts it back.
  - Local library (`IridiumImportAsset --upgrade-all D:/IridiumAssets`): Alfa (281
    subassets), Carrera 4S (69) and both Sponzas (197 each) v7 to v8;
    `m3-owner-check` v3 to v8 after its sidecar was renamed to
    `m3labowner.gltf.iridium.meta` (10 subassets). Every GUID preserved, none
    created or removed, no settings dropped.
  - Pins: `tools/m8/Repin-ContentHashes.py` rewrote 63 pins in 17 manifests (Alfa
    `82cf84fb…`, Carrera `8e7a62c9…`, Sponza `c706561f…`). The Porsche 930 pin
    already matched and was not touched.
  - Images: frozen set against `m9d-d4-vis` and `m9d-d4-gb`: **every fixture
    byte-identical** on both opaque paths, F4-woit within its `woit-order` class
    (captures `m8-0-vis`, `m8-0-gb`, pruned to hashes). The upgrade changes no image.
  - Tests: new `AssetImporterUpgradeTests` (5 cases); `BenchmarkManifestTests`
    passes. Full suite in the worktree: 157 of 158; `CookSceneCliTests` fails on the
    worktree's long path ("Could not write scene receipt"), as before this slice.
  - `.gitattributes` now keeps the `tests/assets` fixtures LF, which removes two of
    the known worktree-only failures (`BenchmarkManifestTests`, `AssetCookerTests`).
  - Correction to the audit: a manifest-file hash chain does exist, in
    `M5FixtureContractTests` (`assets/benchmarks/m5/run-manifest.v1.json`,
    `*Supersession.current_contract_hashes`). Five re-pinned manifests are in it;
    a new `m8_0ImporterUpgradeSupersession` section and test link record them.
  - Until this branch merges, `main`'s manifests pin the pre-upgrade sidecars and
    will not load for the Alfa, Carrera and Sponza fixtures.
- 2026-12-20 — **Gate 1 passed.** The owner confirmed material editing works on the
  upgraded Alfa. M8.0 accepted. Open question 3 is moot: the Porsche 930 pin already
  matched.
- 2026-12-20 — **M8.1 done: dense content pipeline and indexed baselines.**
  - Tools: `IridiumObjToGltf` (`tools/ObjToGltf.cpp`, in-house, no dependency: welds
    OBJ corners, optional `--recompute-normals`, `--ignore-texture-coordinates`,
    `--scale`); `tools/m8/Generate-DenseFixtures.py` (deterministic procedural
    fixtures, hashes reproduce across runs); `tools/m8/Generate-DenseManifest.py`
    (writes `assets/m8-dense-manifest.v1.json`, 18 fixtures: far, mid and close views
    per asset); `tools/m8/Run-DenseCaptures.ps1` (cook with a 15-minute cap, then 4K
    hidden-window captures).
  - Fixtures (all local-only, in the local asset library, none committed):

    | Asset | Triangles | Licence | Cook (hand-written LOD generator) |
    |---|---:|---|---:|
    | `generated/m8/dense_terrain` | 4,193,408 | generated | 118.8 s |
    | `generated/m8/dense_sphere` (welded) | 2,096,688 | generated | 114.7 s |
    | `generated/m8/thin_detail` (double-sided) | 1,302,400 | generated | 3.8 s |
    | `models/smithsonian_washington` | 16,860,930 | CC0 | 150.5 s (geometry 132 s) |
    | `models/intel_sponza` | 3,747,018 | Intel: personal and educational use | 79.2 s |
    | `models/intel_sponza_ivy` (alpha-masked) | 5,065,558 | Intel, same terms | 16.8 s |
    | `models/smithsonian_mammoth` | 35,159,242 | CC0 | **did not finish** |

  - **Mammoth cook:** stopped by the owner after more than 5.5 hours in the geometry
    stage (the lead had launched it with no time limit; `Run-DenseCaptures.ps1` now
    caps cooks). Cause not measured; the per-vertex fan analysis in
    `ModelLodGenerator.cpp` is the suspect. Owner decision: leave it for M8.2, where
    meshoptimizer replaces that stage. The mammoth is converted and imported but not
    in the manifest; M8.2 must cook it, with a time limit, as its scale test.
  - Washington's OBJ has per-corner normals and a per-triangle atlas (50.6M vertices
    as authored). It is converted with recomputed normals and no UVs (9.02M welded
    vertices), so its texture is not used.
  - **Intel Sponza licence:** `credits_license.txt` in the zip says personal and
    educational use, limited commercial use for marketing and print. It is not CC-BY
    as the library's `SOURCE.txt` says. Local testing only; never redistribute. One
    material's emissive factor (1.00000012) is clamped in the local copy so the
    importer accepts it; the original is kept as `.gltf.orig`.
  - Khronos transparent samples are in the library but not imported (transparent
    content is out of M8's scope). Bistro (FBX) is not converted: open question 2.
  - Indexed-path smoke captures (visibility path, validation on, 0 messages, 0
    failures): all 18 fixtures render; hashes in `out/m8/captures/m8-1-indexed` and
    `m8-1-indexed-ivy` (pruned to summaries). These are the comparators for gate 2.
    The frozen-set baselines `m9d-d4-vis` / `m9d-d4-gb` were reconfirmed
    byte-identical in M8.0 and no engine code changed in M8.1.
  - Disk: `out/m8/ddc` is 3.8 GB for these six cooks.
- 2026-12-20 — **M8.2a: cluster DAG builder** (`assets/model/ModelClusterBuilder.*`).
  - meshoptimizer pinned at the v1.3 commit `9e1f07b` through FetchContent (static
    library only). Deviation from D3: `clusterlod.h` is included from the fetched
    repository (`demo/clusterlod.h`, same pin) instead of being vendored under
    `src/vendor`; nothing is modified. Notice added to `THIRD_PARTY_NOTICES.md`.
  - **Shared vertex stream confirmed** from the pinned source: cluster indices
    "refer to the original mesh vertex buffer" (border dilation, the one option that
    moves positions, stays off). The payload and resolve need no change.
  - Configuration: `clodDefaultConfig(128)` with 128 vertices, cluster bounds on,
    normals as weighted attributes (0.5), texCoord0 protected so UV seams hold.
    Normal seams are not protected (the library's demo default); revisit in M8.8.
    Hierarchy width 8. `ModelClusterBuilderAbiVersion` 1.
  - The builder cancels by throwing out of the `clodBuild` callback, so that one
    file compiles with `/EHs /EHc-` (MSVC otherwise assumes an `extern "C"`
    function cannot throw). This prints one D9025 command-line warning.
  - Tests (`ModelClusterBuilderTests`, 5 cases): size limits, exact coverage of the
    source at the finest level, monotonic error, hierarchy shape, determinism, and
    **every tested cut of a closed torus is closed** (no cracks).
  - Scale (`IridiumClusterDagProbe`, release, one thread):

    | Mesh | Triangles | Build | Clusters | Levels | DAG size |
    |---|---:|---:|---:|---:|---:|
    | dense_sphere | 2.10M | 3.5 s | 34,212 | 15 | 25 MiB |
    | dense_terrain | 4.19M | 7.1 s | 68,509 | 16 | 50 MiB |
    | thin_detail | 1.30M | 3.6 s | 34,249 | 16 | 24 MiB |
    | Washington | 16.86M | 29.6 s | 279,871 | 18 | 203 MiB |
    | mammoth | 35.16M | 69.6 s | 575,775 | 19 | 414 MiB |

    The mammoth, which the old LOD stage did not finish in 5.5 hours, builds in 70
    seconds. Sizes are the in-memory structs, about 12 bytes per source triangle; the
    cooked layout will pack tighter.
- 2026-12-20 — **Owner away; lead decides and records.** The owner asked the lead to
  keep working through M8 unattended, make the best decisions available and record
  them. Entries marked **(unattended)** below are those decisions; each is open to
  reversal on the owner's return.
- 2026-12-20 — **Alfa sidecar restored** (owner decision). The owner's gate-1 edit is
  kept beside it as `alfa_romeo.gltf.iridium.meta.owner-edit-2026-12-20`; the pinned
  file was reproduced by restore plus upgrade (hash `82cf84fb…` again).
- 2026-12-20 — **(unattended) Porsche 930 sidecar left as it is.** It also changed
  during the owner's editor session (04:29, after the M8.0 pin check passed). It was
  already importer v8, so no backup exists and the pinned file cannot be reproduced.
  Decision: do not re-pin (that would silently change the owner-case and gate
  baselines); the M7C owner-case manifest does not load and
  `BenchmarkManifestTests` fails its owner-case contract until the owner chooses
  between re-pinning to the current file and recreating the old settings. A copy of
  the current file is kept as `…meta.as-of-2026-12-20-0429`. The frozen set (F1 to
  F7) does not use the 930 and is unaffected.
- 2026-12-20 — **(unattended) Real cause of the slow and hung cooks found and fixed.**
  It was not the LOD generator (LODs were off for those cooks). The importer's
  opaque triangle-order optimiser (`optimizeOpaqueTriangleOrder`,
  `GltfTriangleTopology.cpp`) scanned its whole candidate frontier for every triangle
  it emitted; on a large connected mesh the frontier grows without bound (115 s for a
  2M-triangle sphere, hours for the 35M-triangle mammoth). The scan is replaced by
  per-triangle hit counts kept up to date as vertices enter and leave the simulated
  cache, with one min-heap of candidates per hit count. **The order produced is
  identical**, so cooked bytes, cook keys and the importer version do not change.
  `TriangleOrderEquivalenceTests` keeps the old algorithm as an oracle and compares 29
  cases (grids, strips, fans, random soups with duplicates and degenerate triangles,
  subsets). The earlier log entry blaming `ModelLodGenerator.cpp` was wrong.
- 2026-12-20 — **(unattended) M8.2b design choices: cooked cluster product.**
  - One child artifact per clustered primitive (`iridium.model-clusters`, schema 1,
    section `MCD1`), keyed by primitive GUID, vertex and index content hashes, the
    builder settings and `ModelClusterBuilderAbiVersion`. A material or texture edit
    reuses every DAG.
  - Parent model **schema 9** = schema 8 plus an `MCR1` section of cluster references
    (child key and hash plus the counts a consumer needs to size buffers).
    `CookedModelPrimitive::meshletSection` is the primitive's index into it. Schema 9
    is written only when clusters were generated, so every existing cook is unchanged.
  - The parent does not resolve cluster children when it is read (unlike textures);
    a consumer fetches a DAG with `resolveModelClusterDag` when it needs it, and a
    missing child means "use the indexed path", not a failed load.
  - Opt-in import setting `generate_clusters` (boolean, absent by default so cook keys
    do not move). The `auto` mode and the triangle-limit knob from D3 are deferred to
    M8.8; the builder already takes 64/64.
  - Eligible primitives: opaque or alpha-masked triangle lists that are not LOD
    children. Transparent primitives keep the indexed path.
  - A cook without child artifacts ignores the setting with a warning.
  - Cluster-cook variants of a sidecar are made by `tools/m8/New-ClusterMetadata.py`
    into `out/m8/meta`, like the M7 LOD variants, so library sidecars and the indexed
    comparators stay as they are.
  - Payload is the builder's structs written raw (little-endian, fixed layout,
    asserted); decoding validates every offset and index so a decoded DAG is safe to
    upload.
- 2026-12-20 — **(unattended) M8.2 done: cooked cluster DAG.**
  - Cooks with `generate_clusters` on (release, fresh cache, fixed optimiser):

    | Asset | Cook | Clustered primitives | Clusters | Levels | Cluster payload |
    |---|---:|---:|---:|---:|---:|
    | dense_sphere | 7.4 s (was 143 s) | 1 | 34,268 | 15 | 26 MB |
    | dense_terrain | 15.0 s (was 155 s) | 1 | 68,522 | 16 | 52 MB |
    | thin_detail | 7.6 s | 1 | 34,225 | 16 | 25 MB |
    | Washington | 65 s (was 199 s) | 1 | 279,678 | 18 | 213 MB |
    | Intel Sponza | 55 s | 401 | 62,780 | 12 | 47 MB |
    | Intel ivy | 21 s | 2 | 88,645 | 18 | 69 MB |
    | Khronos Sponza | 4.5 s | 103 | 4,895 | 11 | 3.7 MB |
    | Alfa Romeo | 2.8 s | 113 | 6,214 | 9 | 4.6 MB |
    | mammoth | **143 s** (did not finish before) | 1 | 575,720 | 19 | 434 MB |

    The cluster payload is about 12 bytes per source triangle (all levels together
    hold twice the source triangles). Packing it tighter is M8.8 work.
  - **Identity checks.** The seven models cooked with both the old and the new
    triangle-order optimiser have the same parent artifact hash, so the optimiser fix
    changes no cooked byte on real content; the same comparison is a cross-process
    determinism check for the cluster children (the parent stores each child's hash).
    `IridiumInspectCookedModel` now fetches and validates every cluster child.
  - Tests: `ModelClusterBuilderTests` (7 cases, adds payload round trip, corrupt
    payload rejection, eight-thread identical child, key sensitivity, reference
    section), `TriangleOrderEquivalenceTests` (29), `ModelProductTests` updated (10 is
    now the unknown schema). Full suite 157 of 159; the two failures are the Porsche
    930 pin (see above) and `CookSceneCliTests` (worktree long path).
  - Frozen set `m8-2-vis` against `m9d-d4-vis`: every fixture identical.
  - Not done in M8.2, deliberately: an importer-level unit test of `generate_clusters`
    (covered by the real cooks and the inspect tool for now), the `auto` setting and
    the 64/64 knob in the importer, parallel cluster builds across primitives (Intel
    Sponza's 401 primitives build serially), and editor UI for the setting.
  - Finding for M8.3: the visibility payload's three vertex indices are indices into
    the model's whole arena vertex buffer (primitive-local index plus the primitive's
    base vertex, `draw.z`), not primitive-local. The mesh shader adds `draw.z` to each
    cluster vertex reference. D3 is otherwise unchanged.
- 2026-12-20 — **(unattended) M8.3 design choices: first virtualized draws.**
  - **Switch:** `--geometry-path indexed|virtualized`, default `indexed`; the
    measurement route pins `indexed` (`Get-M7RRouteArgs`). There is no `auto` yet: it
    arrives with admission at gate 4.
  - **Device:** `VK_EXT_mesh_shader` is enabled when present (mesh stage only, no
    task stage yet). The view block and GPU-scene set layouts gain the mesh stage
    bit on such devices; nothing else changes on the indexed path. `.mesh`/`.task`
    files compile with `--target-env=vulkan1.2`.
  - **Cluster data on the GPU:** a fourth stream of each model's geometry arena
    (`GeometryArenaStream::Clusters`), uploaded through the existing staged 4 MiB
    path and read by shaders through its device address
    (`renderer/rhi/GeometryClusters.h`: 16-byte header, 96-byte cluster records,
    vertex references, local index bytes). No new backend virtuals, and the
    GPU-scene ABI is unchanged: deviation from D4, which planned a cluster-root field
    in the geometry record (ABI 3). The cluster address travels in the per-frame
    work item instead.
  - **Loading:** `readCookedModelProduct(..., {.loadClusters})` fetches a schema 9
    model's cluster children and builds the stream; `AssetManager` asks for it only
    when the geometry path is virtualized. A missing child leaves that primitive
    indexed. Not covered yet: models loaded through the editor's catalog
    preparation service (they stay indexed), and the LOD residency floor (it
    rebuilds the arena and drops cluster ranges).
  - **Who draws what:** `VulkanClusterGeometryFeature::plan` runs before the indexed
    culler each frame and removes clustered primitives from the main-opaque order;
    they become work items. Everything else (other primitives, direct packets,
    wireframe frames, shadows, probes, forward and selection) is untouched and
    still indexed. No change to the M7 culler or its shaders.
  - **Selection (first version, deliberately brute force):** one compute pass
    ("vgeo.select", a declared graph pass) tests **every cluster of every clustered
    primitive in view** against the level-of-detail cut and the frustum, 64 per
    workgroup, sized on the CPU from the cluster counts (no readback, no GPU
    expansion). Survivors are appended to one visible list per pipeline class
    (opaque or masked, one- or two-sided) with atomic counters; a one-thread pass
    clamps the counters into the four mesh-draw arguments. The hierarchy nodes
    cooked in M8.2 are not used yet: hierarchical traversal and two-pass occlusion
    are M8.4, where this pass is replaced. Capacities: 524,288 visible clusters per
    class, 65,536 clustered primitives per frame (overflow is counted, never
    written out of bounds).
  - **Cut rule:** projected error = error x instance scale / distance to the
    group sphere x half the projection scale x viewport height, compared with
    `errorPixels` (1.0 by default; not yet a CLI option). Draw when the parent
    group's error is above the threshold and the refined group's is at or below.
  - **Raster:** `vgeo_raster.mesh`, one cluster per mesh-shader invocation, writes
    exactly the indexed vertex stage's outputs, so `visibility.frag` and the resolve
    are shared. The alpha-clipped variant reads its material from the primitive
    record (`visibility_masked_vgeo_frag.spv`) because one draw mixes materials.
    Raster state is fixed per class (clockwise front faces, back-face culling
    unless two-sided, depth Less) rather than taken from each material's pipeline
    record. No per-cluster back-face cone or per-triangle culling yet (M8.4/M8.8).
  - The payload resolve now also runs when only clusters were drawn (it was skipped
    when the indexed plan was empty, which rendered black).
  - Statistics: `IRIDIUM_VGEO_STATS` is printed at shutdown from the counters the
    GPU left in a retired frame slot.
- 2026-12-20 — **(unattended) M8.3 result: first virtualized images.**
  - All 18 dense fixtures render with `--geometry-path virtualized` at 4K, Vulkan
    validation on, **0 messages**, 0 failures (captures `m8-3-vgeo` against
    `m8-3-indexed`, compared with `tools/m8/Compare-DenseCaptures.py`).
  - Clusters drawn out of the clusters tested (error threshold 1 pixel):

    | Fixture | Far | Mid | Close | Clusters in the model |
    |---|---:|---:|---:|---:|
    | dense_sphere | 1,577 | 14,253 | 12,084 | 34,268 |
    | dense_terrain | 10,355 | 19,412 | 11,503 | 68,522 |
    | thin_detail | 1,882 | 9,578 | 4,899 | 34,225 |
    | Washington | 283 | 2,679 | 5,729 | 279,678 |
    | Intel Sponza | 7,740 | 4,761 | 2,938 | 47,549 (in view) |
    | Intel ivy (alpha-masked) | 1,675 | 5,329 | 4,273 | 88,645 |

    The Washington scan (16.9M triangles) is drawn far away with 283 clusters,
    about 36 thousand triangles.
  - Difference from the indexed image, share of pixels off by more than 8/255:
    sphere 0.00 to 0.03%, Washington 0.01 to 0.19%, terrain 0.02 to 0.45%, Intel
    Sponza 0.16 to 0.28%, ivy 0.16 to 0.32%, **thin detail 0.5 to 3.8%**. The first
    five differ along silhouettes and in fine shading, as expected of a 1-pixel cut.
  - **Finding (quality): thin detail thins out.** The grass-like fixture visibly
    loses coverage at the mid and far views: simplifying thin, disconnected blades
    removes area, and the error metric does not see it. Candidates for M8.8:
    clusterlod's border dilation for such meshes, a coverage-preserving error, or
    a larger sloppy-simplification error factor. Recorded for the owner's look at
    gate 2.
  - Frozen set `m8-3-vis` against `m9d-d4-vis`: every fixture identical (the
    indexed path is unchanged, including the mesh stage bit in the shared layouts).
  - Tests: 158 of 160; the two failures are the known ones (Porsche 930 pin,
    `CookSceneCliTests` long path). `ApplicationCliParityTests` updated for the new
    option.
  - Not measured: any timing (owner rule). Not yet done from the M8.3 plan row: a
    CLI option for the error threshold, the cluster and LOD visualisation for gate
    2, shader ABI and graph contract tests for the new pass, and the candidate
    software rasterizer (M8.6).
- 2026-12-20 — **(unattended) Quality control and triangle view added.**
  - `--geometry-error-pixels <0.25..16>` (default 1): the virtualized path's quality
    level, per the owner's rule that every feature has a strength control.
  - `--geometry-debug triangles`: the visibility resolve colours each triangle from
    its three vertex indices and lights it as plain diffuse, on either geometry
    path. It rides in a spare bit of the view block (`renderInfo.w` bit 1), not in
    the debug-view enum. Limits: a model the indexed path draws directly (fewer than
    eight commands, e.g. a single-primitive scan) bypasses the resolve and shows no
    colours there; and it colours triangles, not clusters or DAG levels, because the
    payload has no room for a cluster id. A true cluster and level view needs a
    debug side channel and is still owed for gate 2.
  - Gate 2 material so far (local, not committed): `out/m8/keep/` holds the
    virtualized-versus-indexed sheet for all 18 fixtures and a triangle-view sheet
    (Washington far and mid, Intel Sponza, terrain).
- 2026-12-20 — **(unattended) M8.4b: two-pass occlusion culling of clusters.**
  - **Design.** The feature owns two half-resolution depth pyramids (farthest
    depth, R32F, kept in GENERAL layout) that alternate: one is built this frame,
    the other is last frame's.
    1. "vgeo.select" (first pass): after the level-of-detail cut and the frustum,
       each cluster is tested against last frame's pyramid at the place it was last
       frame (the instance's previous transform, the previous view-projection).
       Visible: drawn in "visibility.raster". Hidden: appended to a retest list.
    2. "vgeo.reselect": builds this frame's pyramid from the depth after the first
       raster pass (indexed geometry included), retests the retest list against it
       with the current view, and writes the late draws' arguments
       (`vkCmdDispatchIndirect`, still no readback).
    3. "vgeo.raster.late": draws the clusters that became visible into the same
       payload and depth (load, not clear), before "gbuffer" resolves.
    The pyramid built in step 2 lacks the late pass's own clusters; as next
    frame's history that only makes it more conservative. Without valid history
    (first frame, resize, graph rebuild, camera cut via the view's
    turns-since-cut) everything is drawn in the first pass.
  - **Why not reuse the M7 depth pyramid:** it is built once at the end of the
    frame and rejected on any camera movement; this path needs a mid-frame build
    and reprojection through previous transforms. Converging the two is a
    candidate for M8.5/M8.8.
  - **Test:** sphere projected to a screen rectangle with a conservative bound
    (radius x (focal scale + |ndc|) / nearest w), four taps at the mip where the
    rectangle spans at most two texels, compared with the sphere's nearest depth.
    Near-plane crossings and non-perspective views are never culled.
  - **Switch:** `--geometry-occlusion on|off` (default on). Turning it off must
    not change the image; that is the correctness check below.
  - **Result:** sphere and Washington are byte-identical with occlusion on and
    off. Clusters hidden by occlusion (not drawn at all): sphere mid 5,191 of
    14,253 selected; Washington close 1,328 of 5,729; Intel Sponza far 1,444 of
    7,740. Validation clean.
  - **Finding: virtualized images are not bit-reproducible where surfaces
    coincide.** Intel Sponza differs between two identical runs in about 0.001% of
    pixels, with occlusion on or off: visible clusters are appended with atomic
    counters, so their draw order is a race, and exactly coincident triangles in
    different clusters (Intel Sponza has some) resolve by draw order. The frozen
    set already has a `depth-tie` tolerance class for GPU-compacted order; the
    virtualized captures belong to it. A deterministic compaction (per-chunk
    counts and a prefix sum instead of atomics) would remove it and is a candidate
    for M8.8.
  - **Moving camera and cut** (four fixtures added to the dense manifest, now 25
    with the mammoth's three): Washington strafe, the late pass draws 33 revealed
    clusters and the image is **byte-identical** to occlusion off; Washington cut,
    the history is discarded (nothing retested) and the image is byte-identical;
    Intel Sponza walk and cut, the late pass draws 50 clusters and the images
    differ from occlusion off only at the depth-tie level above (0.001 to 0.002%).
  - The mammoth (35.2M triangles) is in the manifest again: it cooks in 70 s
    indexed and 141 s with clusters, and draws 215 (far), 2,071 (mid) and 5,294
    (close) clusters out of 575,720.
  - All 21 static fixtures with occlusion on: validation clean. Frozen set
    `m8-4b-vis` identical to `m9d-d4-vis`. Tests 158 of 160 (the two known).
  - **Not yet covered:** moving objects (only the camera moved), and occlusion of
    indexed geometry by clusters.
- 2026-12-20 — **(unattended) Thin-detail coverage loss: cause narrowed, not fixed.**
  - The builder's "sloppy" fallback is **not** the cause: with it disabled the
    grass-like fixture's hierarchy is almost the same (level 1 keeps 724 thousand
    triangles instead of 635 thousand). The reduction comes from *permissive*
    simplification, which collapses across disconnected blades with a small
    geometric error; the error measures distance moved, not area removed.
  - Why it is structural: a field of thin, disconnected blades cannot lose
    triangles without losing covered area unless the survivors grow. clusterlod's
    remedy (border dilation) moves vertex positions per level, which contradicts
    the shared vertex stream of D3. Options for M8.8, in the order the lead would
    try them: (a) leave such primitives indexed (an importer rule or per-material
    opt-out), (b) per-level positions for flagged primitives only, with the payload
    naming a level-specific vertex range, (c) an area-aware error so thin levels
    are chosen much later.
  - Kept from the experiment: `ModelClusterBuildSettings::sloppyFallback` and
    `sloppyErrorFactor` (defaults unchanged; they are part of the child key, so the
    existing cluster children rebuild once).
- 2026-12-20 — **(unattended) M8.4c: hierarchical cluster selection.**
  - The GPU cluster layout (ABI 2) now carries the traversal nodes and each group's
    cluster range. Selection walks them: `vgeo_seed.comp` queues the root of each
    level tree per clustered primitive, then a fixed 16 steps of
    `vgeo_traverse.comp` alternate between two node queues; each step is sized on
    the GPU from the queue the previous step filled (`vkCmdDispatchIndirect`, no
    readback), and a step with an empty queue dispatches nothing. A node whose
    worst-case error projects at or below the threshold ends its subtree; an
    internal node queues its children; a leaf tests its group's clusters with the
    same code as before (`include/vgeo_cluster_test.glsl`).
  - `--geometry-traversal on|off` (default on). Off keeps the brute-force pass as
    the reference: both must select the same clusters.
  - **Result:** identical `selected`, `retested` and `occluded` counts and
    **byte-identical images** with traversal on and off on every scan fixture
    (sphere, Washington five views, mammoth three views). Work saved:

    | View | Clusters in model | Tested, brute force | Tested, traversal | Nodes visited |
    |---|---:|---:|---:|---:|
    | mammoth far | 575,720 | 575,720 | 432 | 57 |
    | mammoth close | 575,720 | 575,720 | 10,971 | 1,353 |
    | Washington far | 279,678 | 279,678 | 560 | 78 |
    | Washington close | 279,678 | 279,678 | 12,722 | 1,887 |
    | Intel Sponza mid | 36,620 | 36,620 | 15,006 | 2,314 |
    | dense sphere mid | 34,268 | 34,268 | 29,493 | 2,360 |

  - The traversal does not frustum- or occlusion-cull nodes yet (a node's sphere is
    its level-of-detail bound, not a geometric bound): only the per-cluster tests
    do. Node-level culling needs geometric bounds per node and is a candidate for
    M8.8. Queue capacity is 1,048,576 nodes per step (overflow counted).
  - Validation clean; tests 158 of 160 (the two known); frozen set `m8-4c-vis`
    identical to `m9d-d4-vis`.
- 2026-12-20 — **(unattended) M8.4d: back-face cone culling per cluster.**
  A one-sided cluster whose every triangle faces away from the camera is dropped in
  the cluster test (the cone cooked in M8.2; used only under a rotation with
  uniform, unmirrored scale). The engine's front faces are the reverse of the
  winding meshoptimizer computes the cone for, so the axis is negated; the first
  attempt without the negation removed visible clusters and was caught by the
  reference comparison. The reference mode (`--geometry-traversal off`) skips this
  test as well, so on-versus-off checks both shortcuts: **byte-identical on all 14
  scan and terrain views**. It removes few clusters at these sizes (Washington
  close 424 of 5,729; sphere close 816 of 12,084), because a 128-triangle cluster on
  a bumpy surface rarely faces wholly away; most hidden clusters are caught by
  occlusion instead.
- 2026-12-20 — **(unattended) More coverage fixtures** (dense manifest now 28):
  Khronos Sponza, whose alpha-masked plants and two-sided cloth exercise the masked
  cluster class (103 masked two-sided clusters in the nave view; 0.02% of pixels
  differ from indexed by more than 8/255), and a 4 x 4 grid of the dense sphere (16
  work items sharing one cluster stream; 36,373 clusters drawn, 8,548 hidden by
  occlusion). Validation clean on both.
- 2026-12-20 — **(unattended) Gate 2 eye-check script.** `tools/m8/Run-EyeCheck.ps1`
  (after `tools/m9d/Run-EyeCheck.ps1`): eight fixtures by default, four ways each.
  Smoke-run hidden for three fixtures (`-SmokeFrames 40`): all twelve cases exit
  cleanly on the product route (HDR10, TAA), the first run of the virtualized path
  with temporal jitter. With jitter the first pass hides a few clusters that the
  late pass then draws (48 of 44,921 on the sphere grid), as designed. The lead has
  not run it on a visible screen (owner rule: ask before covering a screen).
- 2026-12-20 — **(unattended) M8.7a: cluster casters for directional shadows.**
  - Before this, a clustered model still cast its directional shadow through the
    indexed caster path at full detail (the mammoth's 35M triangles per cascade).
    Now `VulkanShadowFeature::submit` hands its caster list to the cluster feature:
    clustered primitives leave the indexed list (and the direct-fallback scratch)
    and become cluster casters; the indexed culler plans the rest as before.
  - Selection runs inside the declared "shadow.directional.compact" pass, one
    dispatch per cascade updated this frame (at most eight views): every cluster
    of every clustered caster against the cascade's level-of-detail cut and its
    four clip sides. The cut is in shadow texels (error / world units per texel,
    threshold 1 texel), the density metric the M7 shadow LOD uses. Brute force,
    no hierarchy traversal and no occlusion yet.
  - Raster: `vgeo_shadow_raster.mesh` inside each cascade's rendering scope, after
    the indexed draws, depth only, with the directional pipelines' state
    (clockwise front, back-face culling unless two-sided, LessOrEqual, the
    cascade's dynamic depth bias). Opaque classes have no fragment stage; masked
    ones clip in `vgeo_shadow_mask.frag`. The cascade matrix travels in the push
    block, so the shadow UBO's set layout did not need the mesh stage.
  - Cascade caching is unchanged: caster revisions do not depend on the draw
    path, and the cluster draws happen only for cascades that re-render.
  - `--geometry-shadow-casters on|off` (default on with the virtualized path).
  - **Result:** all 28 fixtures, validation clean. Against full-detail indexed
    casters (`off`), pixels differing by more than 8/255: Khronos Sponza 0.000%,
    mammoth 0.000%, Washington 0.002%, terrain 0.004%, sphere grid 0.007%, **Intel
    Sponza 0.26%** (slightly different lit patches under the vaults, where
    simplified casters meet). Frozen set `m8-7-vis` identical; tests 158 of 160.
  - **Owed:** a CLI control for the shadow texel threshold (it is a setting,
    default 1.0, not yet an option); spot and point shadows and reflection-probe
    captures still draw clustered models through their indexed paths at full
    detail; hierarchy traversal for shadow views; the lead's `IRIDIUM_VGEO_STATS`
    shadow counters read zero in static captures because the last frames
    re-render no cascade.
- 2026-12-20 — **(unattended) M8.7a follow-up: cluster casters draw both faces;
  the cook key now covers the cluster builder.**
  - **Shadow difference investigated.** Intel Sponza's 0.26% difference against
    full-detail indexed casters was not level of detail: it was the same at 0.25
    and 1 texel, without the clip test, with the same vertex expression as the
    indexed shader, with fold preservation, and with non-permissive
    simplification. The source has only 16 back-to-back coincident triangle pairs,
    and material and primitive sidedness agree for all 401 casters. Flipping the
    front face made the other fixtures worse, so the facing is right. Drawing the
    cluster casters **without face culling** removes the difference (0.004%, noise
    level) and matches indexed on every fixture (at most 0.007%, thin detail 0.19%
    from its level of detail). **Decision:** cluster casters cull no faces. It
    cannot leak light and costs some extra shadow raster. **Why the single-sided
    cluster draw differs from the single-sided indexed draw on that one scene is
    not explained**; it is an open item for whoever next works on casters (start
    by drawing one Intel Sponza primitive both ways into one cascade).
  - `--geometry-shadow-error-texels <0.1..16>` (default 1) added.
  - **Cook key bug fixed.** A clustered parent's CookKey did not depend on the
    cluster builder, so changing builder settings returned the cached parent with
    its old children. The normalized settings now carry a derived
    `cluster_builder` value (builder ABI and default settings) whenever
    `generate_clusters` is on; unclustered cooks are unaffected.
    `ModelClusterBuilderAbiVersion` is 2.
  - Builder settings added while investigating, defaults as the library's:
    `preserveFolds` (off) and `permissive` (on).
  - All 28 fixtures validate with the final code; tests 158 of 160 (the two known).
- 2026-12-20 — **(unattended) Editor-prepared models load clusters.** The editor's
  model preparation service now also asks for cluster children when the geometry
  path is virtualized (`AssetModelPreparationService::setLoadClusters`), so a
  schema 9 model opened through the catalog is drawn as clusters. **Compiled and
  unit-tested only: not exercised in the live editor.** There is still no editor
  control for the `generate_clusters` import setting; it is set in the sidecar.
  After the builder change every fixture was recooked from an empty cache and
  recaptured on both paths (28 fixtures, validation clean); the sheet is
  `out/m8/keep/m8-7-virtualized-vs-indexed-all.png`.
- 2026-12-20 — **(unattended) Transforms and moving objects** (fixture
  `m8_dense_sphere_transforms_v1`, manifest now 29): five instances of the dense
  sphere, uniformly scaled and rotated, non-uniformly scaled, mirrored, spinning,
  and travelling. The default path (traversal, cone test, two-pass occlusion) is
  **byte-identical** to the reference with all three off, with moving objects in
  frame (4,085 clusters retested, 72 drawn late). Validation clean. Against indexed
  0.65% of pixels differ by more than 8/255, mostly on the mirrored instance.
  **Pre-existing finding:** an opaque instance with a mirroring transform renders
  inside-out (dark) on the indexed path as well; the opaque paths have no mirrored
  pipeline (only the transparent ones do). The virtualized path inherits it.
- 2026-12-20 — **(unattended) M8.7b: cluster casters for spot and point shadows.**
  - The caster code is now three independent sets (directional, spot, point), each
    with its own work items, counters and visible lists, created the first time
    its owner has a clustered caster: 8, 64 and 192 views, with 65,536, 8,192 and
    4,096 clusters per (view, pipeline class) list. Overflow is counted and the
    clusters dropped; the local-light capacities are a first guess to revisit with
    timing and real scenes.
  - `VulkanLocalShadowFeature` hands its caster list over as the directional owner
    does: a view per updated spot tile, or per face of an updated point light.
    Selection runs in "shadow.spot.compact" and "shadow.point.compact"; the draws
    run inside each tile's or face's scope after the indexed ones.
  - Perspective views cut by distance from the light, as the main view does
    (error x scale x half the resolution x the focal scale / distance to the group
    sphere, in texels); the view position and focal scale are derived from the
    view's world-to-clip matrix. The clip test also rejects clusters behind the
    light.
  - Test content: the M7 Alfa shadow fixtures run through
    `tools/m8/Run-DenseCaptures.ps1 -ManifestFile <manifest> -Clusters`. Validation
    clean. Cluster casters against full-detail indexed casters (more than 8/255):
    spot 0.000%, point 0.000%, the three-light warm-motion fixture 0.009%.
  - Still indexed for clustered models: reflection-probe captures (a shaded
    colour pass with its own layout, not a depth-only view).
- 2026-12-20 — **(unattended) M8.6 not started; its design is written down.**
  `docs/architecture/ADR-0019-software-rasterized-cluster-visibility.md`
  (**Proposed**, not implemented): a compute rasterizer writes depth and a triangle
  name into a 64-bit per-pixel buffer with `atomicMin`; a full-screen merge draw
  inside the visibility raster passes expands it to the unchanged ADR-0006 payload
  under the normal depth test. The lead chose not to start the implementation at
  the end of a long unattended session: it is several hundred lines of intricate
  shader work whose value can only be judged with timing, which is not allowed
  yet. It needs the owner's acceptance of the ADR, then the build, then gate 3.
- 2026-12-28 — **Owner gate 2: passed, with remarks.** The owner reviewed the
  labelled images in `out/m8/review` (built by `tools/m8/Build-ReviewFolder.py`).
  - Verdict: the indexed image keeps slightly more detail; it shows mostly on the
    close shots and needs further zoom. The far Washington crop is distinguishable.
    The 1-pixel default stays.
  - *Far-view speckle, cause found.* The virtualized far Washington view had about
    65 isolated near-black pixels (indexed: 9). At those pixels direct light is zero
    while the shadow test says lit: the shading normal faces away from the light.
    Simplification keeps crease vertices (they are expensive to remove), clusters
    reuse the original vertices and their normals, so a kept crease vertex's normal
    covers about a pixel instead of a sub-pixel triangle. Ruled out: cluster shadow
    casters (same image with them off), barycentric extrapolation in the resolve
    (clamping changed 4 pixels), bad source normals (all unit length, none facing
    against their triangles). The review captures ran without TAA; with TAA (the
    engine default) the far view has 0 such pixels on both paths, the close view 97
    against 13, and the difference share falls from 0.187% to 0.127% (close) and
    0.007% to 0.003% (far). At 0.25 pixels of error the close share is 0.043%.
    A real fix needs per-level vertex attributes (normals refitted for the coarse
    surface), the same cooked-format work as the thin-geometry fix; both are
    recorded for later, not built in M8.
  - *Thin, grass-like geometry* (owner decision): such assets stay on the indexed
    path. Clusters are already opt-in per model (`generate_clusters`), so nothing
    changes in code; foliage-like content simply does not opt in. A proper fix is
    later work.
  - *Per-project detail level* (owner request): `project.settings.json` gains
    `geometry.error_pixels` (0.25 to 16) and `geometry.shadow_error_texels`
    (0.1 to 16); Project Settings has a Geometry page with both, applied from the
    next frame through `IRenderBackend::setGeometryDetail`. Flags still win over
    the file, and benchmark and capture runs never read it, so measurement routes
    are unaffected. The geometry path itself stays a launch flag until admission
    at gate 4.
  - *Porsche 930* (owner decision): manifests re-pinned to the current sidecar
    (18 pins in `m7c-gate-manifest` and `m7c-owner-cases-manifest`);
    `BenchmarkManifestTests` passes again.
  - *ADR-0019 accepted.* The owner also approved the timing runs for the gate 3
    decision (mesh-only or hybrid) and for whether the software path covers
    cluster shadow casters. Every timing run is announced first so the PC is idle.
  - Checks: full ctest 159 of 160 (the remaining failure is the worktree long-path
    case in `CookSceneCliTests`).
- 2026-12-28 — **M8.6a: software cluster rasterizer (the ADR-0019 candidate).**
  `--geometry-raster mesh|hybrid` (default `mesh`) and `--geometry-raster-pixels`
  (0.5 to 32, default 4). Not timed: timing is gate 3 and needs the owner's go-ahead.
  - *Routing* (`include/vgeo_software.glsl`, used by both selection passes): an
    opaque cluster goes to the software list when it is wholly inside the depth
    range, its conservative screen rectangle is at most 80 pixels, and its
    projected diameter divided by the square root of its triangle count is at most
    the threshold. Everything else (masked, large, near-plane) keeps mesh shaders.
    A full software list falls back to the mesh lists.
  - *Rasterizer* (`vgeo_swraster.comp`): one workgroup per cluster; threads
    transform the vertices into shared memory, then one thread per triangle:
    1/256-pixel snapping, pixel centres, top-left rule, 32-bit edge functions,
    screen-linear depth, `atomicMin` of depth bits and triangle name into one
    64-bit word per pixel (`shaderInt64`, `shaderBufferInt64Atomics`; without them
    a message is printed and the mesh path is used alone).
  - *Merge* (`vgeo_merge.vert/.frag`): a full-screen triangle at the end of each
    visibility raster pass expands the name to the unchanged ADR-0006 payload and
    writes the depth under the normal depth test. The late merge takes only names
    the late pass wrote. The buffer (8 bytes a pixel, 66 MB at 4K) is cleared once
    a frame with a buffer fill.
  - *Checks.* Mesh-only output unchanged (same hash as before the slice). Hybrid
    at the largest threshold (32) against mesh-only on all 29 dense fixtures:
    validation 0 messages, no list overflow, pixels off by more than 8/255:
    scans at most 0.0002%, Intel Sponza at most 0.0011%, terrain at most 0.011%,
    ivy 0.004% to 0.075% (thin leaves: sub-pixel coverage), the rest at most
    0.004%. Up to 36,312 clusters a frame took the software path, including late
    pass entries on the moving-camera fixtures. Full ctest 159 of 160 (the
    worktree long-path case).
  - *Open:* shadow views are not covered (ADR-0019 follow-up, approved to test);
    the default threshold is a guess until timed.
- 2026-12-28 — **Gate 3 timing: mesh-only (A) against hybrid (B).** Owner go-ahead
  given; visible borderless 4K window on the AW3225QF (the Kamvas is away), machine
  quiet, present 0.04 ms. `tools/m8/Run-RasterTiming.ps1`: per fixture and threshold,
  3 fresh Release processes a side (A,B,B,A,A,B), 300 warm-up and 2,000 measured
  frames, both sides `--geometry-path virtualized`, no anti-aliasing (the pinned
  route). Run-to-run spread was under 0.01 ms everywhere. Summaries under
  `out/m9/timing/g3-*` and `g3q-*`.

  | Fixture | Clusters drawn | Software clusters at 2 / 4 / 8 / 16 / 32 | GPU frame A ms | B-A ms at 2 / 4 / 8 / 16 / 32 |
  |---|---:|---|---:|---|
  | Washington mid | 2,541 | 33 / 606 / 1,292 / 1,343 / 1,357 | 0.865 | +0.189 / +0.193 / +0.192 / +0.194 / +0.193 |
  | Intel Sponza mid | 4,692 | 111 / 512 / 1,032 / 1,059 / 1,069 | 3.827 | +0.238 / +0.256 / +0.286 / +0.292 / +0.293 |
  | Sphere grid | 44,921 | 29,310 / 35,943 / 36,258 / 36,312 / 36,312 | 1.471 | -0.220 / -0.299 / -0.302 / -0.300 / -0.301 |
  | Washington close, 0.25 px detail | 17,372 | - / 4,658 / - / - / 7,526 | 1.412 | - / +0.194 / - / - / +0.173 |

  - *Reading.* The compute rasterizer itself is fast: on the sphere grid the first
    raster pass falls from 0.637 to 0.123 ms (81%), and on Washington close at
    threshold 32 from 0.393 to 0.290 ms. But the hybrid route as built carries a
    fixed cost of about 0.2 to 0.3 ms a frame whatever the scene: `vgeo.select`
    +0.06 to +0.20 ms (the 66 MB buffer fill and the software dispatch),
    `vgeo.raster.late` +0.02 to +0.08 ms (a full-screen merge even when the late
    pass wrote nothing), and the first merge inside `visibility.raster`.
    Hybrid therefore wins only when tens of thousands of small clusters are on
    screen (sphere grid: -0.30 ms, 20% of the frame) and loses on today's scan and
    Sponza views, where a few thousand clusters are drawn and mesh shaders cost
    0.1 to 0.35 ms in total.
  - *Threshold.* 4 to 8 pixels takes nearly every cluster that can go; above 8
    nothing changes. The default stays 4.
  - *Not measured:* with TAA; shadow views (not built); a dressed scene with many
    cluster instances (none exists yet; the sphere grid is the nearest).
  - *Lead's recommendation for gate 3:* keep hybrid as an opt-in candidate
    (default `mesh`), do not remove it, and cut its fixed cost in the gate 4
    optimisation batch (skip the late merge and the clear when no software entry
    exists, clear only touched tiles or by compute). Decide the default after that,
    on a scene with gameplay-level cluster counts.
- 2026-12-28 — **Owner gate 3: decided.** The hybrid rasterizer stays as an opt-in
  candidate (`--geometry-raster hybrid`); the default stays `mesh`. Its fixed cost
  is reduced in the gate 4 optimisation batch and the default is decided after
  that; the owner expects further headroom for optimisation later as well.
- 2026-12-28 — **M8.5a: device-local count bins (candidate).**
  `--indirect-count-memory host|device`, default `host` (unchanged behaviour and
  command stream). With `device`, the draw-count bins of the main-view culler and of
  the directional, spot, point and probe cullers live in device-local memory; the
  compaction pass copies the used words (and the view cullers' four telemetry
  words) to a host-cached readback buffer that `collect` reads. View cullers zero
  the device buffer with a fill before compaction (their shaders count with
  atomics); the main view needs none (every bin's count is stored). The culler
  command seam gained `fillBuffer` and `copyBuffer`; `VulkanIndirectBufferSet`
  owns the readback buffers and the two recording helpers. Commands and
  candidates stay host-visible (wireframe and the oracles write and read them).
  - *Checks.* `device` against `host`: identical images on five Intel Sponza,
    Khronos Sponza, ivy and sphere-grid fixtures (indexed), two cluster fixtures,
    and the PC3 point and spot shadow cases; validation 0 messages; culler
    counters identical (opaque commands, directional device commands and device
    triangles, mismatched bins 0). ctest 159 of 160 (the worktree long-path case).
  - *Not exercised:* the reflection-probe culler with `device` (no probe capture in
    these fixtures). *Not timed:* gate 4. A hidden-window script check showed no
    gain (compaction +0.004 ms), so this may well be rejected when timed.
  - *M8.5 split:* a (this), b two-pass occlusion for the indexed culler on the
    cluster pyramid, c forward-opaque and selection off CPU visibility and removal
    of `classifyMainView`. Audit notes for b and c: the existing indexed Hi-Z is
    one-pass on a separate full-resolution pyramid and is rejected on any camera
    change; the cluster pyramid has no accessor and exists only with cluster
    items; `cpuVisibility` also feeds the cluster path's `plan()`; the selection
    mask draws without a depth test, so it must keep frustum-only visibility;
    `RenderExtractor.cpp` is at 2,445 of 2,500 lines.
- 2026-12-28 — **M8.5b: two-pass occlusion for the indexed culler (candidate).**
  `--indexed-occlusion on|off`, default `off` (the default changes only at gate 4).
  Visibility opaque path only; needs the device features the cluster path needs
  (otherwise it prints a line and stays off). The M7 one-pass experimental Hi-Z
  flags are unchanged and take precedence if both are given.
  - *First pass* (`gpu_scene_frustum_compact.comp`, variant
    `gpu_scene_frustum_twopass_compact_comp.spv`): after the frustum test and the
    LOD choice (the LOD history is written for every frustum-visible candidate, so
    occlusion does not disturb hysteresis), the bounding sphere of the geometry's
    box is tested where it was last frame (the instance's previous transform, the
    previous view) against last frame's depth pyramid. A hidden candidate gets an
    empty command and its real command in a second, late command buffer.
  - *Late pass* (`gpu_scene_late_occlusion.comp`, then the unchanged
    `gpu_scene_compact_bins.comp` over the late buffers): at the end of
    "vgeo.reselect", once this frame's pyramid is built from the first raster
    pass, the waiting candidates are retested with the current view; the
    survivors are drawn in "vgeo.raster.late" after the cluster lists, with the
    same pipelines and bin order.
  - *One pyramid.* The test is `vgeoOccluded`, moved to
    `include/vgeo_occlusion.glsl` and shared with the cluster path. The cluster
    feature now has two settings: `clusters` (draw clusters) and
    `indexedOcclusion`; with `--geometry-path indexed --indexed-occlusion on` it
    exists only to build the pyramid and host the late pass
    (`indexedOcclusion()`, `setIndexedLateHooks`). The late buffers are
    owner-managed with their own barriers, like the cluster lists.
  - *Telemetry.* `gpu_scene.occlusion.two_pass.active`, `.late_commands`,
    `.rejected_commands`; a bin with fewer commands than the frustum-only
    expectation no longer counts as mismatched while two-pass runs.
  - *Checks.* Off: default hashes unchanged. On against off, indexed path, with
    validation (0 messages): byte-identical on seven Intel Sponza, Khronos
    Sponza, ivy and sphere-grid fixtures, and at four frames along the Intel
    Sponza walk (frames 25, 45, 65, 85) and the cut fixture. Counters on the walk:
    active every frame, 1 to 15 of about 86 commands rejected, late commands on 15
    of 120 frames (up to 14): the late path is exercised and the images still
    match. Static Sponza mid view: 18 of 221 rejected. ctest 159 of 160 (the
    worktree long-path case).
  - *Not timed* (gate 4). A hidden-window script check on Intel Sponza showed the
    pyramid build and late pass costing more than the few rejected draws save
    (about +0.07 ms); the scene has little occlusion at object granularity.
    *Not done:* a heavily occluded fixture; forward-opaque and shadow views are
    not occlusion-culled; the editor was not run with it.
  - *Found in passing:* the cluster path's image on Intel Sponza varies from run
    to run with identical settings by a few pixels (largest difference 52/255,
    0.000% of pixels over 8/255): cluster lists are filled with atomics, so the
    draw order at depth ties is not fixed. The indexed path is deterministic
    (M9 G8). Recorded in the hand-off for M8.9.
- 2026-12-28 — **M8.5c: the CPU classification is narrowed, not removed (owner
  decision; a deliberate deviation from the lead prompt's "removal").**
  Forward-opaque work is about 10% of primitives on the test scenes (36 of 339,
  768 of 7,232, 9 of 80) and is drawn one CPU-recorded draw per object, so
  removing its CPU test needs a GPU-driven forward-opaque path. That path would be
  partly thrown away if forward-opaque materials later move into the visibility
  resolve, which is undecided; the owner chose to narrow the pass now and decide
  full removal together with that question (hand-off item 16).
  - `classifyMainView` classifies the forward-opaque consumer only. Main-opaque
    work is no longer tested on the CPU; `OpaqueSubmission::cpuVisibility` is
    empty in production and an empty classification means "visible".
  - *Selection highlight:* every primitive of a selected instance is drawn into
    the mask (no depth test; the rasterizer clips).
  - *Cluster path:* off-screen clustered instances now become work items and are
    rejected on the GPU by the hierarchy traversal (they count against the
    65,536-item capacity).
  - *Expected bin counts:* computed in the culler only when a qualification oracle
    is attached (with the classifier's own test, `gpuScenePrimitiveFrustumVisible`)
    or a test supplies a classification. Production frames expect nothing:
    `gpu_scene.visibility.oracle_commands` and `.device_mismatched_bins` are
    reported unavailable there.
  - *Statistics:* `opaque.primitive.visible`, `.frustum_rejected` and
    `opaque.triangle.visible` count main-opaque candidates whole and are marked
    estimated; `gpu_scene.visibility.instance.*` now covers instances with
    forward-opaque work; the frame telemetry's opaque draw and triangle totals
    are the candidates sent to the GPU culler. The device's real command count is
    `gpu_scene.visibility.device_commands`.
  - *Direct fallback* (fewer than eight commands, wireframe reference): draws
    every entry.
  - *Checks.* Byte-identical images on seven dense fixtures and the PC3 point and
    spot cases (which have off-screen primitives and forward-opaque work),
    validation 0 messages. Oracle entries O01 to O04 of the qualification sweep
    pass; with the occlusion oracle the expectation is exact and mismatched bins
    are 0. ctest 159 of 160 (the worktree long-path case).
  - *Not done:* the selection highlight was not checked in the editor; no oracle
    run on a scene with off-screen instances; the CPU saving is not timed (gate 4).
- 2026-12-28 — **M8.7c: cluster casters for reflection-probe captures; a material
  index bug in four older shaders fixed.**
  - A fourth caster set (`ShadowSetKind::Probe`, 24 views, 16,384 clusters per
    (face, pipeline class) list). `VulkanReflectionProbeFeature::executeCapture`
    hands the capture's caster list to the cluster feature as the shadow owners do:
    clustered primitives leave the indexed list and the direct-fallback scratch, one
    view per scheduled face, selection inside "probe.capture" before the faces, the
    cluster draws last inside each face.
  - Raster: `vgeo_probe_raster.mesh` emits the outputs of
    `reflection_probe_capture_gpu_scene.vert`, so the capture's own fragment stage
    shades clusters. Pipelines mirror the capture's (counter-clockwise front,
    back-face culling unless two-sided, depth Less, RGBA16F and D32).
  - The cut is the main view's error (`--geometry-error-pixels`) in capture texels,
    by distance from the probe. A probe's own object is excluded in the selection
    (`excludedInstance` in the caster push block, now 128 bytes).
  - `--geometry-shadow-casters off` also returns probe captures to the indexed
    path; its help text says so. No new switch.
  - **Driver finding (not explained).** With the capture-face set (a dynamic
    uniform buffer, set 0) declared without the mesh stage, the mesh stage of the
    probe caster pipelines read its GPU-scene and cluster sets as null and the
    device was lost (NVIDIA 617.42, validation silent). Declaring the mesh stage on
    that binding where the device has mesh shaders removes it. The mesh stage never
    reads the set.
  - **Bug found and fixed (pre-existing, indexed path).** `binding.z` of a GPU-scene
    primitive is the material handle; its table index is the low 20 bits. The four
    M7 GPU-scene vertex shaders (`reflection_probe_capture_gpu_scene.vert` and the
    directional, spot and point `*_shadow_gpu_scene.vert`) used it unmasked, so once
    a material slot had been reused (generation not zero, as with the M8.0 material
    sidecars) every probe-capture fragment failed the schema check and was
    discarded, and alpha-masked casters would be dropped from indexed shadows. On
    the Alfa probe fixture the capture held only the sky on every path. Masked now,
    as the visibility resolve does.
  - **Result** (fixture `m7_probe_lod_reflection_motion_v1`, Alfa, 1024 capture,
    validation clean): cube faces read back with a temporary dump, cluster casters
    against indexed casters differ in 0.24% of texels by more than 8/255 (0.86% on
    the face that holds all three cars), on silhouettes and thin detail; `off` is
    identical to the indexed path. Final image, casters on against off: 0.001%.
    Probe face: 339 objects, 18,642 clusters tested, 673 drawn, no overflow.
    Indexed defaults byte-identical on six dense fixtures and the PC3 point and spot
    cases; tests 159 of 160 (the known one).
  - **Not checked:** more than one probe or more than one face per frame; a probe
    whose own object is clustered; overflow of the probe lists; masked indexed
    shadow casters with a reused material slot (no fixture). Not timed.
  - **Note for M7 evidence:** probe fixtures captured since M8.0 held no geometry
    in their probes; their accepted images predate that.
- 2026-12-28 — **M8.7d: software-rasterized cluster shadow casters, a candidate
  (owner-approved test; off by default).**
  - `--geometry-shadow-raster mesh|hybrid` (default `mesh`). With `hybrid`, the
    selection of a directional cascade sends an opaque cluster to a compute
    rasterizer when it is small in the cascade (at most 80 texels), wholly inside
    its depth range, and its triangles are small (diameter over the square root of
    the triangle count at most `--geometry-raster-pixels`, here in shadow texels).
    Everything else, and alpha-masked casters, keep the mesh path. Spot, point and
    probe views are not covered.
  - The software list is the view's otherwise unused pipeline class 2, so no new
    lists. `vgeo_shadow_swraster.comp` writes the nearest depth per texel into one
    32-bit buffer per caster set (the cascade resolution squared, 4 bytes a texel;
    plain 32-bit `atomicMin`, no device feature needed), with the hardware coverage
    rules and the cascade's depth bias applied in the shader (constant times the
    depth step at the triangle's farthest vertex, plus slope times the larger depth
    gradient). Per updated cascade, before its rendering scope: fill, dispatch
    (indirect, the list's count). Inside the scope, after the mesh casters, a
    full-screen draw (`vgeo_shadow_merge.frag`) writes the buffer's depths under
    the cascade's depth test.
  - **Result** (4K captures, validation clean, cluster path). Against mesh-only
    casters, pixels differing by more than 8/255: 0.000% on every fixture tried, at
    thresholds 4 and 32. Largest difference 5/255 (sphere grid), 9/255 (moving
    transforms fixture), 1/255 (Washington at 32; byte-identical at 4); thin far
    and mammoth far byte-identical; Intel Sponza within its usual run-to-run
    variation (52/255 on a few pixels). Clusters on the compute path of those
    selected, threshold 4: sphere grid 53,187 of 53,613, transforms 43,563 of
    44,403, Intel Sponza 6,029 of 22,365, Washington 1,070 of 1,892, mammoth far
    242 of 249, thin far 112 of 1,919. Control: with the merge disabled the sphere
    grid differs in 1.78% of pixels and Washington in 0.11%, so the compute path
    does supply those shadows. `mesh` is unchanged (sphere grid `5c37f864d9a90a88`);
    indexed defaults byte-identical; tests 159 of 160 (CLI parity counts 176, 114
    and 95).
  - **Known costs to measure at gate 4:** a buffer fill and a full-screen merge per
    updated cascade whether or not any cluster took the path (the same fixed-cost
    shape that made the main-view hybrid a loss on two of three scenes), and 64 MB
    for a 4096 cascade's buffer. Whether it pays is not known: **not timed.**
  - **Not checked:** depth agreement texel by texel against the hardware (only the
    lit images were compared); a cascade resolution change after the set exists
    (the path then stays off); list overflow.
  - `IRIDIUM_VGEO_STATS` gained per-set `software`, `peak_selected` and
    `peak_software` (the peaks are read at shutdown, because a static scene stops
    updating its cascades and the last frame reads zero).
- 2026-12-28 — **M8.8a: 64-triangle clusters, a selectable cook candidate.**
  - Boolean import setting `cluster_triangles_64` (absent by default, so cook keys
    do not move): the builder runs at 64 triangles and 64 vertices. It is part of
    the derived `cluster_builder` value, so the parent and its children key on it.
    No shader change: the runtime already reads the counts per cluster.
    `tools/m8/Run-DenseCaptures.ps1 -Clusters -Clusters64` cooks and draws it.
  - **Result** (4K, validation clean). Clusters roughly double: selected in view,
    128 against 64, sphere grid 44,921 / 88,969, Intel Sponza mid 4,709 / 8,917,
    Washington mid 2,541 / 4,780, close 5,305 / 9,660. Cook time, 128 against 64 was
    not measured like for like (Washington 64: 63 s, Intel Sponza 64: 23 s, from an
    empty child cache). Images differ from the 128 cook as two different hierarchies
    do (0.09% to 0.78% of pixels over 8/255), not judged for quality.
  - **Classification: selectable, undecided.** Whether finer culling pays for twice
    the clusters is a timing question (gate 4). A 64-vertex mesh shader variant
    (smaller output reservation) is the obvious companion and is not built.
- 2026-12-28 — **M8.8b: compact vertex fetch stream, a selectable candidate; ADR-0020
  proposed.**
  - `--vertex-fetch full|compact` (default `full`). With `compact` the resource
    registry builds a 36-byte copy of every canonical vertex stream at upload
    (arena parts converted as they arrive) and the geometry address table names it;
    bit 0 of the address tells `iridiumFetchVertex` which layout to decode. Readers:
    the visibility resolve, the three cluster mesh shaders and the two software
    rasterizers. Vertex-buffer pipelines keep the 72-byte stream, so the candidate
    adds memory; it measures fetch cost only. Format and what it loses:
    `docs/architecture/ADR-0020-compact-vertex-fetch-stream.md`.
  - **Result:** `compact` against `full`, at most 1/255 on 0.03% of pixels on the
    indexed path (Washington byte-identical), validation clean; `full` unchanged.
    New unit test `CompactVertexTests` (tests 160 of 161, the known failure). CLI
    parity counts 177, 115 and 96.
  - **Classification: selectable, undecided; needs the owner's view of ADR-0020
    and timing.** Not checked: models with vertex colours outside [0,1] or second
    texture coordinates beyond the half-float range (none in the fixtures).
- 2026-12-28 — **M8.8c: fused visibility-to-lighting, a selectable candidate
  (ADR-0006 decision point 5).**
  - `--opaque-lighting deferred|fused` (default `deferred`; visibility opaque path
    and the reference G-buffer layout only). With `fused` the "lighting" pass runs
    `visibility_fused_lighting.frag` and its targets are scene colour and velocity.
    On a fused frame the "gbuffer" pass skips the resolve, and the lighting pass
    reads the payload, evaluates the surface and lights it in one shader, writing
    velocity itself. A frame is fused when the payload is the only opaque surface
    source: no direct packets, no selection masks, no debug view. Any other frame
    resolves and lights from the G-buffer exactly as before (same shader, a second
    pipeline with velocity masked).
  - Shared code, so the two paths cannot drift: the resolve's reconstruction moved
    to `include/visibility_surface.glsl` (`visibilityEvaluateSurface`) and the
    deferred pass's lighting to `canonicalLightSurface` in
    `canonical_lighting_body.glsl`. That refactor is byte-identical on both opaque
    paths (three fixtures each, before and after).
  - **Result** (4K, validation clean). Fused against deferred: at most 3/255
    without temporal AA and 6/255 with it on the indexed path (Intel Sponza mid
    and walking camera, Khronos Sponza, sphere grid), 10/255 on the cluster path's
    moving-objects fixture, never more than 0.000% of pixels over 8/255; the
    difference is the G-buffer's storage precision, which the fused path does not
    pass through. Byte-identical where it falls back: `--debug-view normal`, the
    indexed transforms fixture (it has direct packets), and `--opaque-path gbuffer`
    (the switch does nothing there). `deferred` is unchanged. Tests 160 of 161;
    CLI parity counts 178, 116 and 97.
  - **Known limits.** The G-buffer attachments hold only their clear values on
    fused frames; that is correct today because the lighting pass is their only
    reader, and any future reader (screen-space effects, decals) must either run on
    non-fused frames or take its inputs from the fused pass. The "gbuffer" pass
    still clears six attachments on fused frames, a cost a real adoption would
    remove from the graph. A capture point that reads G-buffer attachments would
    see clears.
  - **Classification: selectable, undecided.** The gain or loss is a timing
    question (gate 4); ADR-0006 keeps point 5 open until then.
- 2026-12-28 — **M8.8d: the cluster DAG for the indexed path: deferred, not built
  (lead's recommendation; the owner may overrule).**
  - Question from D3: can the DAG replace the discrete LOD chain on the indexed
    (non-mesh-shader) path?
  - Drawing clusters through indexed draws needs a 16- or 32-bit index stream per
    cluster (the DAG stores 8-bit local indices and a vertex list, which only a
    mesh shader or compute can expand) and one indirect command per selected
    cluster: roughly 12 more bytes per source triangle and thousands of commands
    per object, for a path that exists as the fallback and the comparator. The
    reference system and every device the visibility path targets has mesh
    shaders.
  - The useful part of the idea is consistency: the discrete LOD chain and the DAG
    are simplified separately today, so the two paths do not look alike at
    distance. Cooking the discrete levels from uniform cuts of the DAG would fix
    that with no runtime change. That is cook work and belongs with the per-level
    attribute work in M8b (hand-off items 14 and the thin-geometry fix).
  - **Classification: deferred to M8b**, recorded in the hand-off.
- 2026-12-28 — **Gate 4 timing, first batch: every candidate against its baseline.**
  Owner go-ahead given; visible borderless 4K window on the AW3225QF, machine quiet
  on every preflight, present 0.05 ms. `tools/m8/Run-Gate4Timing.ps1` (new): per
  comparison and fixture, 3 fresh Release processes a side (A,B,B,A,A,B), 300
  warm-up and 2,000 measured frames, the pinned route (no anti-aliasing) unless
  stated. 42 pairs, none failed; run-to-run spread at most 0.08 ms on Intel Sponza
  mid and under 0.02 ms elsewhere. Summaries under `out/m9/timing/g4-*` (static
  views) and `g4m-*` (moving fixtures). GPU frame medians in ms, B minus A.

  | Comparison (A → B) | Intel Sponza mid | Washington mid | Sphere grid | Other |
  |---|---:|---:|---:|---|
  | Indexed → virtualized | 3.594 → 3.843 (+0.249) | 1.536 → 0.882 (-0.654) | 2.454 → 1.523 (-0.931) | Washington close -0.627; Sponza walk +0.09; Washington strafe -1.528 (p99 -2.37); moving spheres -0.088 |
  | Main raster mesh → hybrid | +0.257 | +0.195 | -0.328 | as at gate 3 |
  | 128 → 64-triangle clusters | 0.000 | -0.014 | +0.011 | Washington close -0.002 |
  | Vertex fetch full → compact, virtualized | +0.007 | +0.002 | -0.036 | memory +36 to +310 MB |
  | Vertex fetch full → compact, indexed | +0.004 | - | -0.028 | |
  | Lighting deferred → fused, virtualized | -0.103 (p99 +0.175) | 0.000 | +0.015 | Sponza walk with TAA -0.039; memory +128 MB |
  | Lighting deferred → fused, indexed | -0.077 (p99 +0.211) | - | 0.000 | |
  | Count bins host → device (indexed) | +0.004 | - | +0.001 | |
  | Indexed occlusion off → on | +0.074 | - | - | Sponza walk +0.047; CPU +0.02 to +0.03 |

  Shadow comparisons, moving fixtures only (static views cache their cascades, so
  the first batch measured nothing there):

  | Comparison (A → B) | Intel Sponza walk | Washington strafe | Moving spheres |
  |---|---:|---:|---:|
  | Cluster casters off → on | -0.023 (p99 -0.13) | -0.731 (p99 -1.58) | -0.203 |
  | Shadow raster mesh → hybrid | +0.359 | +0.312 | -0.675 |

  - *Geometry and surface row (budget 1.20 ms), virtualized defaults:* select +
    reselect + raster + late + resolve is 1.13 ms on Intel Sponza mid (indexed
    0.88), 0.97 on the sphere grid (indexed 1.90), 0.40 on Washington mid and 0.62
    on Washington close. Inside the row on every fixture; no dressed gameplay scene
    exists yet.
  - *Virtualized against indexed.* A large win where the triangles are dense
    (scans, sphere grid: 0.6 to 1.5 ms), and a loss of 0.09 to 0.25 ms on Intel
    Sponza, whose meshes are coarse: there `vgeo.select` and `vgeo.reselect` cost
    0.11 to 0.20 ms and the mesh-shader raster 0.08 ms more than indexed draws.
    The indexed baseline on the single-object scan fixtures is the direct
    G-buffer draw (tiny-workload fallback), not the visibility path. Persistent
    memory +194 to +380 MB (the cluster pages, on top of the indexed geometry).
  - *Cluster shadow casters:* a win or neutral on all three. *Shadow hybrid:* the
    same shape as the main-view hybrid, a fixed cost of about 0.3 ms a frame and a
    0.68 ms win when tens of thousands of small clusters are in the cascades.
  - *64-triangle clusters:* no measurable difference (within 0.015 ms).
  - *Compact vertex fetch:* at most 0.04 ms, and only on the sphere grid.
  - *Fused lighting:* the lighting pass grows by almost exactly what the resolve
    saved (Intel Sponza 0.579 saved, +0.472 in lighting); net 0 to -0.10 ms, with
    a worse p99 on Intel Sponza and +128 MB of graph memory (velocity can no
    longer share memory once lighting writes it).
  - *Device-local count bins:* no difference. *Indexed two-pass occlusion:* a
    loss on both Sponza views (little occlusion at object granularity).
  - *Not measured:* a dressed scene with many cluster instances; a heavily
    occluded scene; M8.5c (the narrowed CPU pass has no switch); spot, point and
    probe cluster casters; everything except one fused pair is without TAA.
  - *Note:* the executable reports commit `f2677c0` (the configure-time stamp);
    it was built from `9b61b96`.
  - *Lead's recommendations (owner decides at gate 4):* cluster shadow casters
    stay on; 128-triangle clusters stay the default and the 64 setting stays as a
    cook option; reject device-local count bins, compact vertex fetch (ADR-0020
    to Rejected) and fused lighting as built, and remove or park their code;
    indexed occlusion stays off; both hybrid rasterizers stay opt-in until their
    fixed cost is cut and retimed. Default geometry path: see the owner question.
- 2026-12-29 — **Owner gate 4 decisions (first batch): all of the lead's
  recommendations approved.**
  - *Default geometry path.* `--geometry-path auto|indexed|virtualized`, default
    `auto`: virtualized where the device has mesh shaders, buffer device addresses
    and fragment-shader barycentrics and the opaque path is visibility; otherwise
    indexed, silently. `virtualized` still fails start-up where unsupported.
    Models cooked without clusters are unaffected: with no cluster work items the
    feature's passes do not run. The pinned measurement route keeps
    `--geometry-path indexed` so the M7 and M9 frozen sets and admission baselines
    stay comparable; M8 tools pass the path themselves.
  - *Rejected and removed:* fused lighting (`--opaque-lighting`, M8.8c; the shader
    split it needed is reverted too), compact vertex fetch (`--vertex-fetch`,
    M8.8b; ADR-0020 is Rejected and keeps the format and the numbers) and
    device-local count bins (`--indirect-count-memory`, M8.5a). The code is in the
    history at `9b61b96` for anyone who revisits them.
  - *Kept:* cluster shadow and probe casters on; 128-triangle clusters the
    default with `cluster_triangles_64` a cook option; `--indexed-occlusion` off
    by default (kept as a switch: it should pay on heavily occluded scenes, which
    no fixture has yet); both hybrid rasterizers opt-in until their fixed cost is
    cut and retimed.
  - *Checks (hidden 4K captures, no timing).* `auto` against `indexed` on models
    without clusters: byte-identical (sphere grid `4900f3fca1f8cb78`, Intel Sponza
    mid `8c3611e86b104046`, Khronos nave `e00f73cd1da615de`), validation 0
    messages. `auto` with `--opaque-path gbuffer`: runs, identical to indexed
    (`fe9406df4680e91d`). Clustered models, default against explicit
    `virtualized`: identical and unchanged from before the removals (sphere grid
    `5c37f864d9a90a88`, Washington mid `d1d028b0bc8b5295`), validation 0 messages.
    CLI parity counts 175 options (113 without qualification, 94 for the G
    owner). ctest 159 of 160 (the worktree long-path case).
  - *Known cost of the default:* the cluster feature allocates its per-frame list
    and queue buffers at start-up whether or not any clustered model is loaded
    (on the order of 100 MB; not measured). Allocating them on the first
    clustered model is recorded in the hand-off.
- 2026-12-29 — **Gate 4 optimisation 1: the hybrid rasterizers' fixed cost
  (not yet retimed).** Both compute rasterizers (main view, M8.6; directional
  shadow casters, M8.7d) cleared their whole side buffer every frame or view
  (66 MB at 4K; one word per shadow texel per cascade) and always ran the
  full-screen merge draw, twice a frame in the main view.
  - *The merge empties what it reads.* `vgeo_merge.frag` and
    `vgeo_shadow_merge.frag` write the empty value back to every non-empty pixel
    they read (before the depth test, so hidden pixels are emptied too). The
    whole-buffer fill now runs only for a new buffer or after a pass rasterized
    without its merge following (tracked per pass on the CPU). Needs
    `fragmentStoresAndAtomics`, now enabled where supported; without it both
    hybrids stay off.
  - *The merge is skipped on the GPU when nothing was drawn.* The finalize passes
    write a `VkDrawIndirectCommand` per pass (main view) and per view (shadows)
    with no vertices when the software list is empty; the merge is an indirect
    draw. `Counters` grows to 312 bytes; the shadow counters gain four words a
    view.
  - *Checks (hidden 4K captures, validation 0 messages, frame 40 so moving
    fixtures have run many frames on the self-emptied buffer).* Main hybrid
    against mesh: at most 0.004% of pixels over 8/255 (sphere grid and moving
    spheres; Intel Sponza and Washington 0.000%), the same level as M8.6a.
    Shadow hybrid against mesh: 0.000% over 8/255 everywhere (largest difference
    9/255 on the moving spheres; Intel Sponza's 52/255 is its known run-to-run
    variation). `mesh` unchanged (`5c37f864d9a90a88`, `d1d028b0bc8b5295`).
    ctest 159 of 160 (the worktree long-path case).
  - *Not done:* the merge is still a full-screen draw whenever one software
    cluster exists; restricting it to touched tiles is the next step if the
    retime shows it matters. *Not timed:* needs the owner's go-ahead.
- 2026-12-29 — **Gate 4 retime of the hybrid rasterizers after optimisation 1.**
  Owner go-ahead given; same protocol and window as the first batch, 12 pairs,
  none failed, spread at most 0.012 ms. Summaries under `out/m9/timing/g4r-*`.
  GPU frame, hybrid minus mesh, in ms (first batch → now):

  | Fixture | Main raster | Shadow raster |
  |---|---:|---:|
  | Intel Sponza mid | +0.257 → +0.121 | static: cascades cached, 0.00 |
  | Washington mid | +0.195 → +0.112 | static, 0.00 |
  | Sphere grid | -0.328 → -0.403 | static, 0.00 |
  | Intel Sponza walk | (not run) → +0.004 | +0.359 → +0.104 (p99 +0.28) |
  | Washington strafe | (not run) → +0.001 | +0.312 → +0.090 (p99 +0.18) |
  | Moving spheres | (not run) → -0.080 | -0.675 → -0.900 |

  - *Reading.* The fill is gone and an empty pass costs nothing (Sponza walk and
    Washington strafe route no cluster to compute in the main view: +0.00). What
    remains, about 0.1 ms whenever at least one cluster takes the compute path,
    is the full-screen merge (`visibility.raster` +0.08 on both mid views; the
    shadow merges once per cascade) plus +0.03 in `vgeo.select`.
  - *Next (optimisation 2):* restrict the merge to the screen tiles the compute
    rasterizer touched.
- 2026-12-29 — **Gate 4 optimisation 2: the hybrid merges draw only touched
  tiles (not yet timed).** Each compute rasterizer marks the 64-pixel tiles a
  cluster's pixels can fall in (one thread per cluster, from the cluster's
  vertex bounds; one bit a tile in words appended to the per-pixel or per-texel
  buffer, `include/vgeo_software_tiles.glsl`). The merge is an instanced
  indirect draw, one instance per tile: `vgeo_merge.vert` and the new
  `vgeo_shadow_merge.vert` emit a quad for a marked tile and nothing otherwise.
  The tile words are zeroed (a few hundred bytes) before each rasterizer
  dispatch. The feature's descriptor and push-constant stages gain the vertex
  stage.
  - *Checks (hidden 4K captures at frame 40, validation 0 messages).* Byte-
    identical to optimisation 1's full-screen merge on every deterministic
    fixture, main view (`f10db7adc7c7f41c`, `ae5964bc6840b446`,
    `c3e5e74dab9e13c2`, `e0e3d3687b143a15`, `413ae743016e92de`) and shadows
    (`dd4fdc3eedd5a04f`, `04d09bcab56b30c0`, `994c80852f0978a0`); `mesh`
    unchanged. ctest 159 of 160 (the worktree long-path case).
- 2026-12-29 — **Gate 4 retime of the hybrid rasterizers after optimisation 2.**
  Owner go-ahead given; same protocol and window, 12 pairs, none failed, spread
  at most 0.046 ms (Intel Sponza mid) and under 0.021 ms elsewhere. Summaries
  under `out/m9/timing/g4t-*`. GPU frame, hybrid minus mesh, in ms (first batch
  → optimisation 1 → optimisation 2):

  | Fixture | Main raster | Shadow raster |
  |---|---:|---:|
  | Intel Sponza mid | +0.257 → +0.121 → +0.053 | static: cascades cached, +0.01 |
  | Washington mid | +0.195 → +0.112 → +0.029 | static, 0.00 |
  | Sphere grid | -0.328 → -0.403 → -0.466 | static, 0.00 |
  | Intel Sponza walk | - → +0.004 → +0.007 | +0.359 → +0.104 → +0.029 (p99 +0.10) |
  | Washington strafe | - → +0.001 → +0.007 | +0.312 → +0.090 → +0.013 (p99 +0.07) |
  | Moving spheres | - → -0.080 → -0.204 | -0.675 → -0.900 → -1.168 |

  - *Reading.* The fixed cost is now 0.01 to 0.05 ms (the software dispatch, the
    routing test and the tile-mark fill in `vgeo.select`); the merge no longer
    shows. Where many small clusters are on screen or in the cascades, hybrid
    saves 0.2 to 0.5 ms in the main view and 1.2 ms in shadows.
  - *Lead's recommendation:* make hybrid the default for both
    (`--geometry-raster hybrid`, `--geometry-shadow-raster hybrid`), `mesh`
    staying selectable. Its images differ from mesh on at most 0.004% of pixels
    by more than 8/255 (M8.6a's coverage and depth agreement checks). Owner
    decides.
- **Owner decision, 2026-12-29: hybrid is the default** for the main view and
  directional shadow casters ("Approve hybrid default"). `--geometry-raster` and
  `--geometry-shadow-raster` now default to `hybrid`; `mesh` stays selectable.
  A device without 64-bit buffer atomics or fragment stores falls back to mesh
  shaders with one console line.
  - *Checks* (hidden 4K captures at frame 40, clustered cooks, validation 0 on
    all five): the default against explicit `hybrid` is byte-identical on sphere
    grid, moving spheres and Washington mid (Washington `c3e5e74dab9e13c2`, the
    same as after optimisation 2); the two Intel Sponza views differ on a handful
    of pixels between any two runs (the cluster draw-order question M8.9 owns).
    Explicit `mesh` differs from the default on at most 0.004% of pixels by more
    than 8/255. CLI parity test now sets `mesh`; ctest 159/160 (the standing
    worktree long-path failure).
  - *Not checked:* the hybrid default under TAA motion (M8.9); the extra start-up
    memory of the per-pixel buffers when no clustered model is loaded (hand-off
    item 19).
- **M8.9 qualification, part 1 (2026-12-29; hidden 4K captures, no timing).**
  - *Frozen set with the cluster path off* (`m8-9-vis` against `m9d-d4-vis`,
    `m8-9-gb` against `m9d-d4-gb`; validation 0 on the visibility run): 20 of 22
    captures byte-identical on each path, F4-woit inside its tolerance class,
    **F6-probecap differs on 1.46% of pixels** (max 153/255, mean 2.7 on changed
    channels, all inside the cars' reflections).
  - *Cause, by bisection* (b513f4b matches, 559decb does not; undoing one line
    at the tip restores the baseline hash `6624a264c05c9d8a`): M8.7c's fix that
    masks the material handle to its 20-bit table index in
    `reflection_probe_capture_gpu_scene.vert`. The baseline was captured with
    the unmasked handle, which indexes past the material's record once a slot
    has been reused; the new image is the corrected one. The three shadow
    vertex shaders got the same mask and their fixtures did not change.
  - *Process miss (lead):* the frozen set was last run on 2026-12-20; the
    2026-12-28 commits (M8.5 to M8.8, gate 4) changed shared code without it.
    The run above covers them: nothing else moved.
  - *Open for the owner:* accept the corrected F6-probecap as the new frozen
    image for that fixture (new hashes: visibility scene `dbee82a38cf83790`,
    final `25314b9570844c1a`; G-buffer scene `936b3968f740a637`, final
    `0af4ebbf90e7e047`). One of seven repeats of the fixture differed on 2
    pixels by 1/255 (`0709eedcad2009cb`), while other captures shared the GPU;
    not reproduced since.
  - *Repeatability of the cluster path* (three identical runs, seven clustered
    fixtures, product defaults): Washington, mammoth, sphere grid, Khronos
    Sponza and one Intel Sponza view byte-identical; the Intel Sponza views
    differ on a handful of pixels (max 52/255, 0.000% over 8/255 to three
    decimals), the coincident-triangle draw-order race recorded at M8.4.
    Decision (lead): the clustered captures use the frozen set's `depth-tie`
    tolerance class; a deterministic compaction is carried to M8b (hand-off
    item 15).
- **M8.9 finding: the two moving-camera fixtures were not valid for timing
  (2026-12-29).** `washington_strafe` (0.08 m a frame) and `intel_sponza_walk`
  (0.12 m a frame) move in a straight line without a period, so the model is
  out of view after a few dozen frames (cluster statistics at frame 100 of the
  strafe: 0 clusters selected) and a 300 + 2,000 frame timing run measures an
  almost empty main view. They remain valid as first-frames correctness
  fixtures (occlusion late pass, frame 40 captures).
  - *Gate 4 numbers affected:* every pair on those two fixtures (path, cluster
    casters, shadow raster, main raster, indexed occlusion, the fused TAA pair).
    They show the cost with nothing on screen, not of moving through the scene.
  - *Decisions:* the main-view hybrid default rests on the three static views
    and the moving spheres and is unaffected. The directional-shadow hybrid
    default keeps the moving-spheres result (-1.17 ms) but has no valid
    measurement of cascades redrawn under camera motion with the model in
    view. Virtualized-as-default rests on the static views. The owner was told
    the same day; a retime on the new fixtures is requested.
  - *Fix:* fixtures `washington_sway` and `intel_sponza_sway` (oscillation at
    the same peak speed, periods 120 and 200 frames; the model is in view at
    both extremes, checked by capture). `Run-Gate4Timing.ps1` uses them.
- **M8.9: level-of-detail stability under TAA (2026-12-29, hidden 4K captures,
  the two sway fixtures, frames 360 to 362 and 400 to 402, product defaults).**
  Clusters against full-detail indexed geometry, share of pixels differing by
  more than 8/255: without AA 0.136 to 0.137% (Washington) and 0.189 to 0.214%
  (Intel Sponza); with TAA 0.068 to 0.073% and 0.080 to 0.092%. The share is
  steady across consecutive frames and TAA halves it rather than amplifying
  it, so cluster level changes do not feed the history as flicker on these
  views. Two identical indexed TAA runs are byte-identical.
  - *Not done:* the M9 reference-based motion metric (its plan is fixed to the
    M9 fixtures; extending it is carried to M8b), and an owner eye check in
    motion.
- **M8.9: memory** (gate 4 visible runs, 4K, committed live): Intel Sponza mid
  3,912 MB indexed, 4,127 clusters with mesh raster, 4,222 with the hybrid
  default; Washington mid 3,027 / 3,407 / 3,502; sphere grid 2,311 / 2,504 /
  2,600. Clusters add 190 to 380 MB persistent; the hybrid rasterizers add
  95 MB (per-pixel and shadow-texel buffers); transient graph memory is
  unchanged at 998 MB.
- **M8.9: steady-frame allocations on the cluster path, found and fixed
  (2026-12-29).** Every gate 4 run with clusters on made 2 heap allocations a
  frame (3,088 bytes); the indexed side made none. The lead had not read that
  column. Cause: two local vectors in `VulkanClusterGeometryFeature::writeSets`.
  They are now member scratch. Hidden check (60 + 120 frames): median 0 calls on
  both sides, Washington mid and Intel Sponza sway; Washington mid image
  unchanged (`c3e5e74dab9e13c2`, validation 0); ctest 159/160 (standing case).
- **M8.9: sway retime, first attempt, OFF PROTOCOL (2026-12-29).** The lead
  started the batch without `-WindowMonitor 0 -RequireQuiet`, so it ran in a
  hidden window with no quiet check (label `g4s`, 8 pairs, none failed, spread
  under 0.02 ms). The numbers are indicative only and are not budget evidence;
  a rerun on the visible window is requested. GPU frame, B minus A, ms:

  | Pair | Washington sway | Intel Sponza sway |
  |---|---:|---:|
  | virtualized minus indexed | 5.154 -> 1.376 (-3.78) | 4.155 -> 5.247 (+1.09) |
  | cluster casters on minus off | -3.19 | +0.75 |
  | shadow raster hybrid minus mesh | +0.12 | -0.05 |
  | main raster hybrid minus mesh | +0.03 | +0.07 |

  - *Reading, if the rerun confirms it.* On the scan the cluster path removes
    3.3 ms of directional shadow redraw and 1.0 ms of main-view raster. On Intel
    Sponza the cluster casters cost more than the indexed casters while cascades
    are redrawn (directional shadows 0.61 -> 1.35 ms; brute-force selection,
    two-sided draws, hand-off items 2 and 5), so the virtualized default is
    1.1 ms slower there in motion although it is faster in the static view.
    The shadow hybrid is mixed: it does not earn its default on these two
    fixtures, only on the moving spheres.

- **M8.9: sway retime on the visible window (2026-12-29, valid).** Owner
  go-ahead given; `-WindowMonitor 0 -RequireQuiet`, 8 pairs, none failed, spread
  at most 0.045 ms, 0 allocations and 0 drains on every side (the allocation fix
  holds). It confirms the off-protocol attempt within 0.04 ms. Summaries under
  `out/m9/timing/g4v-*`. GPU frame, B minus A, ms:

  | Pair | Washington sway | Intel Sponza sway |
  |---|---:|---:|
  | virtualized minus indexed | 5.071 -> 1.370 (-3.70) | 4.094 -> 5.223 (+1.13) |
  | cluster casters on minus off | -3.09 (shadows 3.44 -> 0.26) | +0.77 (shadows 0.62 -> 1.35) |
  | shadow raster hybrid minus mesh | +0.12 (shadows 0.14 -> 0.26) | -0.08 |
  | main raster hybrid minus mesh | +0.03 | +0.10 |

  - *Reading.* On the scan the cluster path removes 3.2 ms of directional
    shadow redraw and 0.6 ms of main-view geometry. On Intel Sponza, cluster
    casters cost twice the indexed casters while cascades are redrawn: 21,300
    clusters are selected over four cascades at 1 texel of error
    (251,000 tested, brute force) and drawn two-sided, where the indexed
    casters draw one-sided discrete shadow LODs. Directional shadows there are
    1.35 ms, over the 1.00 ms shadow row. The shadow hybrid costs 0.12 ms on
    the scan, saves 0.08 ms on Sponza and 1.17 ms on the moving spheres.
  - *Open for the owner:* (1) the Intel Sponza shadow cost: accept and carry
    to M8b (lead's recommendation: the fixes are hierarchy and occlusion
    culling for casters and the one-sided draw, hand-off items 2, 5 and 6),
    or hold the milestone for them; (2) whether the shadow hybrid stays the
    default now that its cost on a sparse moving view is +0.12 ms, not the
    +0.01 to +0.03 ms the approval rested on (lead's recommendation: keep,
    the loss is bounded and the gain is ten times larger where it applies).
- **Owner decision, 2026-12-29: M8 is accepted** ("Accept M8"), with the lead's
  four recommendations: (1) the Intel Sponza cluster-caster shadow cost is
  carried to M8b as a recorded overrun of the shadow row; (2) the shadow hybrid
  stays the default; (3) the corrected F6-probecap is the new frozen image;
  (4) no new budget line: the cluster path is charged to the existing surface
  and shadow rows.
  - *Frozen baselines:* `m8-vis` and `m8-gb` in the main checkout's
    `out/m7r/captures` are `m9d-d4-vis` and `m9d-d4-gb` with F6-probecap
    replaced by the M8.9 captures; the M8.9 runs compare against them with 0
    failures (F4-woit within tolerance). The `m9d-d4-*` sets are left in place.

## Completion report

Written 2026-12-29 at `m8-virtualized-geometry`; accepted by the owner the same day.

**Changed behaviour and architecture**

- Cooked models are schema 9 and material sidecars version 8; every local asset was
  upgraded in place (M8.0).
- A glTF import setting, `generate_clusters`, cooks one cluster DAG per opaque or
  alpha-masked primitive (meshoptimizer 1.3 and `clusterlod.h`; child artifact
  `iridium.model-clusters`).
- `--geometry-path auto` (the default) draws clustered models through the cluster
  path when the device has mesh shaders: GPU hierarchy traversal and per-cluster
  level of detail with no readback, frustum, cone and two-pass occlusion culling, and
  the same visibility payload as the indexed path. Models without clusters, and every
  model on `--geometry-path indexed`, take the indexed path unchanged.
- Small clusters are drawn by a compute rasterizer and merged (ADR-0019); this hybrid
  is the default for the main view and directional shadows, `mesh` selectable.
- Directional, spot and point shadows and reflection-probe captures draw clustered
  models as clusters.
- The CPU visibility pass is narrowed to forward-opaque primitives. Indexed
  occlusion exists behind `--indexed-occlusion` (default off).
- Switches: `--geometry-path`, `--geometry-error-pixels`, `--geometry-occlusion`,
  `--geometry-traversal`, `--geometry-shadow-casters`,
  `--geometry-shadow-error-texels`, `--geometry-raster`, `--geometry-raster-pixels`,
  `--geometry-shadow-raster`, `--geometry-debug`, `--indexed-occlusion`.

**Files and interfaces**

- Cook and runtime data: `src/assets/model/ModelCluster{Builder,Product,Runtime}.*`,
  `src/renderer/rhi/GeometryClusters.h`, `GeometryArenaStream::Clusters`.
- Renderer: `src/renderer/vulkan/VulkanClusterGeometryFeature.*`, shaders
  `assets/shaders/vgeo_*`; `RenderBackendConfig` and `ApplicationConfig` geometry
  settings; `src/app/cli/RendererOptions.cpp`.
- Tools: `tools/m8/`, `IridiumObjToGltf`, `IridiumClusterDagProbe`, cluster report in
  `IridiumInspectCookedModel`. Fixtures: `assets/m8-dense-manifest.v1.json`.
- Third party: meshoptimizer and clusterlod (MIT), in `THIRD_PARTY_NOTICES.md`.

**Verification**

- ctest 159 of 160; the failure is `CookSceneCliTests`, a path-length limit of the
  lane worktree.
- Vulkan validation: 0 messages on every capture run named in the decision log.
- Frozen set with the cluster path off, both opaque paths: 20 of 22 identical to
  `m9d-d4-vis` and `m9d-d4-gb`, F4-woit within tolerance, **F6-probecap changed by a
  correctness fix** (material-handle mask in the probe-capture shader; re-baselined
  as `m8-vis` and `m8-gb` on acceptance).
- Cluster path: traversal on and off, and occlusion on and off, byte-identical on the
  scan fixtures; three repeats byte-identical except a handful of pixels on Intel
  Sponza (draw-order race, carried).
- Zero steady-frame allocations on the cluster path after the M8.9 fix.

**Visual and performance comparison** (native 4K, visible window, 3 processes a side,
300 + 2,000 frames; indexed against the cluster path)

| Fixture | GPU frame, ms | Geometry and surface, ms | Directional shadows, ms |
|---|---|---|---|
| Washington mid (16.9M triangles) | 1.536 -> 0.882 | 1.045 -> 0.401 | cached |
| Washington close | 1.854 -> 1.227 | 1.234 -> 0.617 | cached |
| Washington, moving camera | 5.071 -> 1.370 | 1.089 -> 0.482 | 3.450 -> 0.259 |
| Sphere grid | 2.454 -> 1.523 | 1.889 -> 0.968 | cached |
| Intel Sponza mid (3.7M triangles) | 3.594 -> 3.843 | 0.861 -> 1.129 | cached |
| Intel Sponza, moving camera | 4.094 -> 5.223 | 0.800 -> 1.146 | 0.621 -> 1.349 |

The static rows were timed with the mesh rasterizer; the hybrid default changes them
by +0.05, +0.03 and -0.47 ms (Sponza mid, Washington mid, sphere grid). Memory: the
cluster path adds 190 to 380 MB persistent and the hybrid buffers 95 MB. Images: at
1 pixel of error the cluster path differs from full-detail indexed geometry on 0.14
to 0.21% of pixels by more than 8/255 without AA and 0.07 to 0.09% with TAA, steady
from frame to frame. The owner compared stills at gate 2 and could tell close views
apart only under further zoom.

**Risks and deferred work** (detail in `M8-to-M8b-handoff.md`, section 3)

- Intel Sponza is slower on the cluster path, static (+0.25 ms) and moving
  (+1.13 ms); its directional shadows exceed the 1.00 ms row while cascades are
  redrawn.
- Not measured: a dressed scene with many cluster instances; a heavily occluded
  scene; spot, point and probe cluster casters; the fallback on a device without
  mesh shaders; start-up memory with no clustered model; the M9 reference motion
  metric; an owner eye check in motion.
- The first two gate 4 moving-camera fixtures were invalid for timing and were
  replaced (M8.9 finding).
- Thin disconnected geometry, per-level vertex attributes, deterministic draw order,
  streaming: M8b.

**ADR and roadmap status**

- ADR-0019 (hybrid rasterizer payload) Accepted; ADR-0020 (compact vertex fetch)
  Rejected; ADR-0006 point 5 (fused lighting) timed and not adopted.
- ROADMAP M8: Accepted 2026-12-29. M8b stays Proposed.
