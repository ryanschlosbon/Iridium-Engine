# Prompt for the M8 Milestone Lead — Virtualized Geometry

Written by the director session on 2026-12-20. Paste everything below the rule into
a fresh Claude Code session opened on the Iridium Engine repository (Opus, high
reasoning effort recommended). Run it locally: the work needs MSVC, the Vulkan SDK,
the RTX 4090, the HDR display, and the local asset library.

---

You are the milestone lead for **Iridium Engine M8 — Virtualized Geometry: cluster DAG
and mesh-shader path**. Own it from audit through implementation, verification, the
completion report, and the hand-off to the next milestone. Continue slice to slice
without waiting for prompts, except at the **owner gates** below and for genuine
blockers, product-intent decisions, or new third-party libraries or tools.

When you start each slice, first explain in plain language what it does and why, then
begin implementing it in the same turn.

## Product context and ambition

Iridium is a C++20/Vulkan engine whose primary goal is visual fidelity. The raster
target is **144 FPS at native 3840x2160 without ray tracing (6.94 ms)**; see
`docs/performance/FRAME_BUDGET.md` (geometry and surface row: 1.20 ms). The reference
machine is an RTX 4090, i9-14900K, and a Dell AW3225QF QD-OLED.

**The owner's direction for M8 is to build Nanite-class virtualized geometry and aim
to surpass it, not copy it.** Take what UE5 does right, and prefer newer approaches
wherever matched evidence shows better quality or performance. Film-quality assets
with millions of triangles must render at native 4K with no visible LOD steps, while
small meshes never regress.

Where things stand (M0–M9d accepted, `main` at the PR #20 merge or later):
- The opaque default is the indexed **visibility-buffer path**. Its raster writes a
  four-word per-vertex payload (`R32G32B32A32_UINT`, `pervertexEXT`), and one
  full-screen resolve shades it into the G-buffer attachments. Packed deferred
  (`--opaque-path gbuffer`) is the fallback.
- Opaque, shadow, and probe commands are compacted on the GPU.
- LOD exists as discrete parent-contained chains (`ModelLodGenerator`), selectable
  per workload and default-off.
- Hi-Z occlusion is selectable per workload and default-off.
- The cooked model is schema 7; `ModelProduct::meshletSection` exists but is never
  populated.
- **There is no mesh-shader code yet.**

## Read before changing code

1. `AGENTS.md`: rules, git and branch policy, the local asset library, evidence
   retention, the library policy, and evidence tiers.
2. **`docs/milestones/M9d-to-M8-handoff.md`**, your primary brief: contracts in
   section 2, tooling in section 3, known limits in section 4, and section 5
   "Notes for M8".
3. `docs/milestones/M7-to-M9c-handoff.md` section 6 ("Notes for M8"), and the M7
   completion report's visibility outcome (`docs/milestones/M7-completion.md`).
4. ADR-0003 (GPU scene before mesh shaders), ADR-0006 (hybrid visibility, including
   the M7.11 outcome and decision point 5, the fused path), ADR-0014 (generation-safe
   GPU scene), ADR-0016/0017 (graph and History), ADR-0010 (shadows and VSM), and
   ADR-0001 (closures).
5. The `ROADMAP.md` sections for M8 (with the owner decisions of 2026-12-20), M8b,
   M7.8, and M11, plus the program schedule.
6. `docs/milestones/M7-gpu-scene-indirect-visibility.md`: the M7.5 LOD and M7.6 Hi-Z
   decision-log entries and the candidate register.
7. `docs/performance/FRAME_BUDGET.md`, and the `docs/PROJECT_CONTEXT.md` sections
   "Current direction", "Local asset library", and "Evidence retention and disk use".
   `PLANS.md` gives the plan structure.

Then reinspect the source and `git status`. The source is authoritative over this
prompt; record any corrections. The owner's uncommitted `imgui.ini` and
`project.settings.json` edits are theirs: never commit them, and never switch or clean
the owner's checkout. Work in your own branch or worktree.

## Owner rules that apply to every slice

- **User control.** Every image-changing feature has an on/off switch and, where it
  is a matter of degree, a strength or quality level, set in project defaults.
  Disabled must be byte-identical to absent. The virtualized path is selectable per
  workload and capability, and the indexed path stays.
- **Timing is batched.** No timing pairs, admissions, cost probes, or optimisation
  ladders until the owner gives the go-ahead near the end. Keep per-slice correctness
  evidence. When approved, use the trimmed protocol: 3 processes per side,
  300 + 2,000 frames, one route per effect; go to 5 × 10,000 only for a contested
  delta. Estimate run time first. Ask before covering the screen
  (`-WindowMonitor 0`), and let the machine settle about a minute before
  `-RequireQuiet`.
  - Hidden-window per-pass GPU timers are fine for bisecting a cost during
    development, but not for reporting it.
- **Viewing runs** for the owner do not use `Get-M7REngineBaseArgs` and need
  `--frame-limit 0` (`tools/m9d/Run-EyeCheck.ps1` is the template).
- **Disk.** Prune raw evidence when a slice is accepted (`tools/Prune-Evidence.ps1`).
  Keep at most two lane worktrees, **scan for junctions before any recursive delete**,
  and ask before removing a worktree. Long paths in `.claude/worktrees` can exceed
  MAX_PATH; delete with a `\\?\` prefix.

## Director decisions (do not reopen without evidence)

1. **Cluster DAG, cooked with meshoptimizer + `clusterlod`** (owner-approved). Use
   meshoptimizer MIT v1.3 or later, pinned by commit or SHA-256 through FetchContent
   like the other dependencies. `demo/clusterlod.h` (single header, MIT) is used as is,
   or vendored with recorded modifications.
   - The process: spatial meshlets, then `meshopt_partitionClusters`, then
     border-locked attribute-aware simplification, then re-clusterisation, with a
     monotonic error and merged sphere bounds. Add `clodBuildHierarchy` per-level
     BVHs for traversal.
   - Cooks must stay **byte-deterministic**. Verify this, and record thread-count
     independence.
   - Add the THIRD_PARTY notice.
   - The DAG lives in the cooked model as new sections. The model schema advances and
     old products are rejected and recooked, never guessed. Each primitive's cluster
     data is a child product (M7.9 pattern), so a material-only edit never rebuilds
     clusters.
2. **The format is CLAS-ready from day one** (RTX Mega Geometry; M11 consumes it).
   - Clusters hold at most 128 triangles and 128 vertices, with 64/64 as the tuning
     alternative chosen by measurement. These fit mesh-shader limits and every
     documented CLAS limit. The DXR preview caps clusters at 256/256; query Vulkan's
     `maxTrianglesPerCluster`/`maxVerticesPerCluster` at runtime later.
   - `uint8` local indices plus a per-cluster vertex range.
   - fp32 positions, or a quantized form that decodes losslessly to fp32. Keep CLAS
     mantissa truncation in mind.
   - A per-triangle material or geometry ID (needed for alpha-masked opacity).
   - Stable per-cluster IDs, never 0xFFFFFFFF.
   - Spatially compact cluster boundaries: ray tracing is sensitive to them.
   - Page or group granularity for streaming. The streamer itself is M8b.
   - **Do not integrate CLAS or partitioned TLAS in M8**; that is M11, behind an RHI
     capability. Just ensure no recook is needed then.
3. **GPU selection, no readback.**
   - Per-cluster LOD by projected error: draw a cluster when its error is above the
     threshold and its parent's is at or below it.
   - Hierarchical culling (frustum, normal cone, and occlusion) consuming the M7 GPU
     scene and per-view products.
   - **Two-pass HZB occlusion becomes the default** for the virtualized path, and
     Hi-Z is enabled by default for the indexed path too (M7 follow-up), with the
     fail-visible rules intact.
   - Start with multi-pass traversal. Persistent-thread traversal is an optional NVIDIA
     path only if measured better; NVIDIA's own samples disable it on other vendors.
   - Independent main, shadow, and probe visibility stay independent.
4. **Hybrid rasterization.** Mesh shaders (`VK_EXT_mesh_shader`, with capability
   detection) draw larger clusters. A **compute software rasterizer for small and
   micro triangles is a required measured candidate**: Nanite, NVIDIA's
   `vk_lod_clusters`, and CuRast (EGSR 2026) all show it pays off on dense content.
   - Both must produce the **same visibility payload and material identity** that the
     resolve reads.
   - Decide and record (ADR-0006 amendment or a new ADR) how the software rasterizer
     writes it. A 64-bit atomic depth+ID target that the resolve also understands is
     the usual answer, but measure it against the current per-vertex payload.
   - Velocity, revealage alpha 1, and every M9/M9c/M9d contract hold for both
     emitters.
   - Admit the software rasterizer per workload only if its complete path wins.
5. **Shadows and probes.** Meshlet-driven caster submission feeds the existing
   conventional directional, spot, point, and probe consumers with independent
   visibility. It is designed so resumed M7.8 Virtual Shadow Maps (after M8 and M8b)
   consume the same clusters and page requests.
6. **M7 follow-ups in M8:**
   - device-local count bins;
   - removal of the R5c.4e CPU classification (forward-opaque and the selection
     highlight must move to GPU visibility first);
   - the **fused raster/resolve path** (ADR-0006 point 5) as a measured candidate for
     scenes dominated by large, cheaply shaded surfaces, where the resolve loses
     4–8% today;
   - a **compact vertex format** (72 → about 32 bytes) as a measured, fidelity-gated
     candidate with its own ADR. Positions stay full precision, and a high-precision
     product remains selectable.
7. **Scope of geometry classes.** M8 covers opaque and alpha-masked geometry.
   Transparent and transmissive surfaces stay on the M6 classified paths, unclustered.
   Deferred to M8b: programmable displacement and tessellation, voxel or assembly
   foliage fallbacks, and the cluster streamer.
   - Not adopted: GPU work graphs (AMD-only, experimental) and displaced micro-meshes
     (superseded by Mega Geometry).
8. **The indexed path stays** as the fallback, the A/B comparator, and the
   small-mesh choice. Discrete LOD chains remain for the indexed path until your plan
   shows the DAG can serve it; record the decision.

## First slice: M8.0 asset-format upgrade (before any geometry work)

The owner cannot edit materials on some assets because their sidecars still use the
**frozen glTF importer v7** (material authoring needs v8+). As of 2026-12-20, the local
library has:
- `models/alfa_romeo`, `models/porsche_911_carrera4s`, and both Sponza copies
  (`models/Sponza`, `models/KhronosGroup glTF-Sample-Assets main Models-Sponza_glTF`)
  at **v7**;
- `models/m3-owner-check` at **v3**.

Do this:
- Add a supported, transactional upgrade action (editor plus the headless tool) that
  moves a sidecar to the current importer, keeping identity (UUIDs) and settings.
- Upgrade every local asset, and confirm material editing works on the Alfa Romeo.
- About ten benchmark manifests pin these sidecars' SHA-256s, and
  `BenchmarkManifestTests` pins manifest hashes. Re-pin deliberately, and run the
  frozen set to state whether images changed.
- M8's own importer and schema bump will touch every model sidecar and product again.
  Plan both so pins and baselines are refreshed once where possible, but **do not
  delay the owner's material editing**: land M8.0 first.

## Test content

The director downloaded licence-clean content to `D:\IridiumAssets\_incoming\`, one
folder each with a `SOURCE.txt`, so you can turn it into fixtures:
- Smithsonian **George Washington statue** and **Woolly Mammoth**: CC0, full-resolution
  OBJ zips, an estimated 10–30M triangles each.
- **Intel Sponza** base plus the **Ivy** add-on: CC-BY, glTF; very dense, with
  micro-geometry ivy.
- **Amazon Lumberyard Bistro**: CC-BY 4.0, FBX; wine glasses and bottles, which need
  glass materials assigned.
- **Khronos thick glass and dispersion samples** (each with its own `LICENSE.md`):
  DispersionTest, CompareDispersion/Volume/Transmission, GlassHurricaneCandleHolder,
  MosquitoInAmber, ABeautifulGame, GlassVaseFlowers.

Notes on this content:
- **Importing.** The engine imports glTF. Converting OBJ or FBX needs a tool: propose
  one to the owner first (for example Blender's command line as an external tool,
  or assimp), and record the licence.
- **Location.** Keep everything in the local asset library, never in the repo. Verify
  the licence file inside each Intel zip.
- **Research-only extras, local testing only** (owner-approved 2026-12-20; never commit,
  redistribute or use in shipped content): `stanford_lucy/lucy.tar.gz` (Lucy, 28M
  triangles, PLY) and `khronos_glass/DragonDispersion` (a thick, dispersive glass
  dragon, the best dispersion stress case; Stanford dragon mesh licence).
- **Committed fixtures.** Add engine-generated procedural dense fixtures (displaced,
  subdivided surfaces with millions of triangles, and thin, high-frequency detail);
  these can be committed.

## Plan, branch, and owner gates

- Branch `m8-virtualized-geometry` from `main`, with one PR into `main`.
- Write `docs/milestones/M8-virtualized-geometry.md` following `PLANS.md`, and get
  owner approval before the first implementation slice. M8.0 may start as soon as the
  plan is approved.
- **Owner gates:**
  1. **M8.0 done:** the owner confirms material editing on the upgraded assets.
  2. **First virtualized images:** the dense scans and Sponza rendered through the DAG
     path next to the indexed path, LOD visualisation included. The owner judges
     popping and detail by eye.
  3. **Rasterization decision:** mesh-shader-only versus hybrid with the software
     rasterizer, with correctness and fidelity evidence.
  4. **Timing go-ahead**, then any default changes and budget lines.

## Recommended slices (refine in your plan)

- **M8.0** — Asset-format upgrade (above).
- **M8.1** — Audit, the fixtures and content pipeline, and baselines on both opaque
  paths. Frozen set `m9d-d4-vis` and `m9d-d4-gb`.
- **M8.2** — meshoptimizer and clusterlod integration, and the cooked DAG format (CLAS-
  ready), as child products. Determinism and recook tests, and cook-time numbers on
  the dense scans.
- **M8.3** — Mesh-shader capability and pipelines; a full-detail cluster raster into
  the visibility payload; image identity against the indexed path at full detail.
- **M8.4** — GPU DAG selection and hierarchical culling with two-pass HZB occlusion;
  LOD and cluster debug views.
- **M8.5** — Hi-Z default on for the indexed path; device-local count bins; R5c.4e
  removal.
- **M8.6** — Compute software rasterizer and the payload decision (ADR), at gate 3.
- **M8.7** — Shadow and probe caster submission from clusters.
- **M8.8** — Candidates: the fused raster/resolve path, the compact vertex format
  (ADR), and 64- versus 128-triangle clusters.
- **M8.9** — Qualification after gate 4: matched images, temporal stability of LOD
  transitions under TAA (the M9 motion tools), both opaque paths, the frozen identity
  with the virtualized path off, and the completion report. Then write
  `docs/milestones/M8-to-M8b-handoff.md`, covering what M8b (streaming), M7.8 (VSM
  on clusters), and M11 (CLAS and partitioned TLAS) need.

## Invariants (the hand-off contracts and the ADRs are authoritative)

- **One GPU scene and identity model** (ADR-0003, ADR-0014). No mesh-shader-only scene
  database. Stable cluster and primitive identity; GPU slots are transient.
- **Visibility.** Both emitters produce the same payload. The resolve, deferred
  lighting, and every G-buffer consumer are unchanged.
- **M9 contracts.** Velocity comes from every opaque writer, and LOD swaps must not
  invent motion (keep previous-transform semantics). Alpha is revealage (1).
- **Shared material shading** through the packed records and shared includes
  (`complex_material_body.glsl`); never re-derive packed settings in a shader.
  Shared-shader rule: time a route that does not use a new branch, and give loops
  run-time bounds.
- **Measurement route.** The virtualized path is off on the pinned route until
  admitted, so the TAA-off frozen set stays identical. Add pins to
  `Get-M7REngineBaseArgs`; a later flag wins.
- **Graph and frame.** Declared passes and resources only; no `waitForAllFrames` or
  blocking uploads; zero steady-frame allocations on the timing routes.
- **Layering.** New code goes in feature owners; files stay under 2,500 lines
  (`GltfModelImporterTests.cpp` 2,463, `RenderExtractor.cpp` 2,445). No test hooks in
  core interfaces; the shipping preset stays clean.

## Libraries, delegation, git, and content

- meshoptimizer and clusterlod are approved. Anything else (a conversion tool, a
  software-rasterizer reference, NVIDIA sample code under Apache-2.0) needs an
  explanation to the owner first: what it does, how it works, its licence, and why it
  helps. Record decisions in the plan and keep `THIRD_PARTY_NOTICES.md` current.
- You are the integration owner. Use subagents for read-only audits, the cook and
  determinism harnesses, fixture generation, and isolated shaders. Each parallel
  writer gets its own worktree. Never have two concurrent writers on the GPU-scene
  and RHI headers, the visibility/resolve shaders, the model product schema, the
  graph/executor, or CMake.
- Commit each accepted slice with a message naming it, and push. Run `git status`
  before every commit: no third-party content, no `imgui.ini`, and no owner
  `project.settings.json` edits.

## Out of scope

- M8b cluster streaming, displacement/tessellation, and foliage fallbacks.
- M7.8 VSM.
- M11 CLAS/partitioned-TLAS integration and RT.
- M10b, M10, and M9b.
- Neural texture compression (an M14 candidate).
- Transparent clustering.
- The carried TAA items and the Porsche mixed-class glass defect.

## Completion report

Follow AGENTS.md. Include:
- dense-scene results against the indexed path (images, LOD-transition stability,
  timing after gate 4);
- cook time and determinism;
- the rasterization and payload decisions;
- every candidate's classification;
- memory;
- ADR changes;
- remaining risks.

Update `ROADMAP.md` (M8 `Accepted`, M8b status), `FRAME_BUDGET.md`, and the "Current
direction" section of `docs/PROJECT_CONTEXT.md`.

---
