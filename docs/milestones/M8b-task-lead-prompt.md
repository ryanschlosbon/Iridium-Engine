# Prompt for the M8b Milestone Lead — Cluster Streaming and Geometry Follow-ups

Written by the director session on 2026-12-29. Paste everything below the rule into
a fresh Claude Code session opened on the Iridium Engine repository (Opus, high
reasoning effort recommended). Run it locally: the work needs MSVC, the Vulkan SDK,
the RTX 4090, the HDR display, the NVMe drive and the local asset library.

---

You are the milestone lead for **Iridium Engine M8b — Cluster streaming and geometry
follow-ups**. Own it from audit through implementation, verification, the completion
report, and the hand-off to resumed M7.8 Virtual Shadow Maps. Continue slice to slice
without waiting for prompts, except at the **owner gates** below and for genuine
blockers, product-intent decisions, or new third-party libraries or tools.

When you start each slice, first explain in plain language what it does and why, then
begin implementing it in the same turn.

## Product context and ambition

Iridium is a C++20/Vulkan engine whose primary goal is visual fidelity. The raster
target is **144 FPS at native 3840x2160 without ray tracing (6.94 ms)**; see
`docs/performance/FRAME_BUDGET.md` (geometry and surface row 1.20 ms, shadows 1.00 ms).
The reference machine is an RTX 4090 (24 GB), i9-14900K, 64 GB RAM, a fast NVMe SSD,
and a Dell AW3225QF QD-OLED.

M8 delivered Nanite-class virtualized geometry with everything resident. **M8b makes
it scale:** film-quality scans and dressed scenes whose geometry exceeds the GPU
budget must render at native 4K with bounded memory, no visible popping, and shadow
costs inside their row. The owner's direction stands: match what UE5 does right, and
surpass it where measured evidence allows.

Where things stand (M0–M9d and M8 accepted, `main` at the PR #24 merge `819aee6` or
later):
- Models cooked with `generate_clusters` carry a cluster DAG (meshoptimizer 1.3 +
  `clusterlod.h`, child artifact `iridium.model-clusters`, model schema 9). Clusters
  hold at most 128 triangles / 128 vertices, index the primitive's **shared vertex
  stream** (72 bytes per vertex), and carry their group; groups are contiguous
  cluster ranges. **There is no page id or fixed-size page yet.**
- `--geometry-path auto` (default) draws them through GPU hierarchy traversal,
  per-cluster LOD, frustum/cone/two-pass occlusion culling, mesh shaders and the
  hybrid compute rasterizer (ADR-0019). **Residency is whole-model: everything is
  resident.** Selection assumes every cluster exists. There is no readback.
- Shadows and probes draw clusters, but **caster selection is brute force** (every
  cluster per cascade, no hierarchy, no occlusion) and casters are drawn two-sided.
  On moving Intel Sponza the directional shadows cost **1.35 ms against 0.62 ms
  indexed**, over the 1.00 ms row (an accepted, recorded overrun; fixing it is your
  first work).
- The measurement route pins `--geometry-path indexed`. The frozen TAA-off
  baselines are **`m8-vis` and `m8-gb`** in the main checkout's `out/m7r/captures`.

## Read before changing code

1. `AGENTS.md`: rules, git and branch policy, the local asset library, evidence
   retention, the library policy, and evidence tiers.
2. **`docs/milestones/M8-to-M8b-handoff.md`**, your primary brief: what exists,
   what streaming builds on (section 2), and the 23 known problems (section 3).
3. `docs/milestones/M8-virtualized-geometry.md`: design sections D3–D8, the
   completion report, and the decision-log entries the hand-off cites (thin-detail
   coverage, two-sided casters, gate 4 timing, the sway fixtures).
4. ADR-0019 (software-rasterized cluster visibility), ADR-0020 (compact vertex fetch,
   **Rejected** — read why), ADR-0006 (hybrid visibility, point 5), ADR-0003,
   ADR-0014 (generation-safe GPU scene), ADR-0016/0017 (graph and History), ADR-0010
   (shadows and VSM), ADR-0015 (task system).
5. The M7.9 residency and publication work in `docs/milestones/M7-completion.md`
   (staged revisions, deferred-upload tickets, level parts, the admitted 64 MiB /
   1 ms streaming budgets). Your streamer builds on it; do not invent a second upload
   path.
6. The `ROADMAP.md` sections for M8b (with the director decisions of 2026-12-29),
   M7.8 (including "M7.8 resumption scope"), M11 (Mega Geometry), and the program
   schedule.
7. `docs/performance/FRAME_BUDGET.md`, and the `docs/PROJECT_CONTEXT.md` sections
   "Current direction", "Local asset library", and "Evidence retention and disk use".
   `PLANS.md` gives the plan structure.

Then reinspect the source and `git status`. The source is authoritative over this
prompt; record any corrections. The owner's uncommitted `imgui.ini` and
`project.settings.json` edits are theirs: never commit them, and never switch or clean
the owner's checkout. Work in your own branch or worktree (a short path such as
`C:\ir-m8b` avoids the MAX_PATH test failures seen in `.claude/worktrees`).

## Owner rules that apply to every slice

- **User control.** Every image-changing feature has an on/off switch and, where it
  is a matter of degree, a strength or quality level, set in project defaults.
  Disabled must be byte-identical to absent. Streaming can be turned off (everything
  resident, today's behaviour), and the indexed path stays.
- **Timing is batched.** No timing pairs, admissions, cost probes, or optimisation
  ladders until the owner gives the go-ahead, and **ask before each timing run** so
  the PC is idle. Keep per-slice correctness evidence. When approved, use the trimmed
  protocol: 3 processes per side, 300 + 2,000 frames, one route per effect; go to
  5 × 10,000 only for a contested delta. Estimate run time first. Ask before covering
  the screen (`-WindowMonitor 0`), and let the machine settle about a minute before
  `-RequireQuiet`.
  - Hidden-window per-pass GPU timers are fine for bisecting a cost during
    development, but not for reporting it.
  - Moving-camera timing uses the `*_sway` fixtures pattern (hand-off item 20).
    Read the allocation column of every timing summary (item 23).
- **Viewing runs** for the owner do not use `Get-M7REngineBaseArgs` and need
  `--frame-limit 0` (`tools/m8/` eye-check script is the template).
- **Disk.** Prune raw evidence when a slice is accepted (`tools/Prune-Evidence.ps1`).
  Cook caches for streaming fixtures will be large: keep them under your worktree's
  `out/`, report their size at each gate, and prune them with the evidence. Keep at
  most two lane worktrees, **scan for junctions before any recursive delete**, and ask
  before removing a worktree.

## Director decisions (do not reopen without evidence)

1. **Order: fix what M8 carried before building the streamer.** Phase A (caster
   culling, deterministic order, node culling, lazy allocation) lands first, because
   the shadow overrun is an accepted debt and because M7.8 VSM will reuse the same
   caster selection.
2. **Shadow caster selection becomes hierarchical and view-generic.**
   - Casters traverse the same hierarchy as the main view, with frustum culling of
     nodes per cascade/face/tile, and **caster occlusion** where it is sound (for
     example culling against the receiver depth range or a light-space HZB of last
     frame's caster depth; prove fail-visible behaviour).
   - Find the cause of the lit patches that forced two-sided cluster casters
     (hand-off item 2) and restore **one-sided casting by material**, as the indexed
     casters do. If the cause is a winding or level-dependent issue in the DAG, fix
     it at the source.
   - Shape the interface as "select casters for a light-space view set at a given
     texel error", so **M7.8 VSM page rendering calls it per dirty page set** without a
     redesign. Record that interface in the hand-off.
   - Target: Intel Sponza moving-camera directional shadows **at or below the indexed
     casters' 0.62 ms**, and in any case inside the 1.00 ms row. Spot, point and
     probe cluster casters get measured for the first time (hand-off item 11).
3. **Deterministic cluster draw order** (hand-off items 3 and 15) by ordered
   compaction (prefix sum over the selection results, or equivalent). Clustered
   captures become byte-repeatable; the `depth-tie` tolerance class is then retired
   or justified. Measure its cost.
4. **A paged cluster format replaces the shared vertex stream for streaming**
   (hand-off section 2). Write a **new ADR** for it before implementing. Constraints:
   - **Fixed-size pages** (size chosen by measurement; 64–128 KiB is the usual range)
     holding whole groups' clusters with **their own vertex data**, border vertices
     duplicated, so a page is self-contained to decode, to draw and to build a CLAS
     from.
   - **Per-level vertex attributes.** Each level stores the positions and attributes
     its simplification produced, so coarse levels stop reusing original normals
     (item 14), and thin-geometry fixes that move vertices (item 1) become possible.
   - **CLAS-readiness is kept** (M8 director decision 2): ≤128/128 per cluster,
     `uint8` local indices, fp32 positions or a quantized form that decodes
     *losslessly* to the fp32 the CLAS build reads, per-triangle geometry ID, stable
     cluster IDs, spatially compact clusters. M11 will build CLAS per resident page,
     as NVIDIA's streaming samples do, so state how a page maps to CLAS builds.
   - **Storage compression on disk and in the cook is in scope; the resident GPU
     format is a measured decision.** ADR-0020 rejected a compact *fetch* stream for
     the resident path because it showed no frame-time gain; that does not decide the
     on-disk page encoding, which governs I/O bandwidth and cook-cache size. Decode
     on the GPU at page install (a compute pass) or on the CPU on the task system,
     whichever measures better.
   - Model schema and child-product feature version advance; old products are
     rejected and recooked, never guessed. Cooks stay **byte-deterministic** and
     thread-count independent.
   - The resident-everything mode keeps working from the paged format, and with
     streaming off the images must match the M8 path within the agreed tolerance
     (per-level attributes change coarse-level shading on purpose; show the owner).
5. **The streamer.**
   - **Selection learns "requested but not resident":** the cut stops at the finest
     resident ancestor, draws it, and records the pages it wanted (the node queues
     and counters in `vgeo_traverse.comp`).
   - **One small, bounded, delayed readback** of page requests (one to two frames
     late, fixed maximum size, ring of host-visible buffers). This is the only
     readback; record it as a deliberate exception to the no-readback rule.
   - **Root pages (the coarsest levels of every resident model) are always resident,**
     so there is always a fallback and never a hole.
   - Priority by projected screen error and request age; eviction least-recently
     used, never evicting a page whose children are resident; a pool budget that is
     a project setting with a measured default.
   - I/O on the task system (ADR-0015), page installs through the M7.9 staged-upload
     and deferred-ticket machinery within the admitted per-frame budgets; zero
     steady-frame allocations; no `waitForAllFrames`.
   - **No visible popping.** Detail arriving late is the honest failure mode; holes,
     cracks and flicker are bugs. Prove it under fast camera motion with the M9
     reference-based motion metric extended to the clustered fixtures (item 21), with
     a deliberately small pool that forces constant streaming, and in the owner's eye
     check. If an arrival transition (for example a short dithered or geomorphed
     blend) is needed, it is a measured candidate with a switch.
   - Hardware decompression (GDeflate through `VK_NV_memory_decompression`, or
     DirectStorage) is a **candidate requiring owner approval** like any library; the
     baseline is CPU reads on the task system from the NVMe drive.
6. **Thin, disconnected geometry** (item 1): with per-level positions available, try
   the hand-off options in order — coverage-preserving simplification or border
   dilation for flagged primitives, then an area-aware error — and keep "leave it on
   the indexed path" (the M8 owner decision) as the fallback. The owner judges by
   eye at a gate.
7. **Scale and dressed scenes.** M8 never measured many instances or heavy occlusion
   (item 11). Build committed procedural generators for (a) a **dressed scene**
   with thousands of cluster instances drawn from the local scans and Intel Sponza
   pieces, and (b) a **heavily occluded** scene (procedural city block or interior
   maze). Add hierarchy-node culling (item 6) and whatever instance-level culling
   the evidence demands. Mirrored opaque instances (item 12) must render correctly on
   both paths, because dressed scenes rely on them.
8. **Follow-ups that ride along:**
   - lazy allocation of the cluster feature's buffers (item 19);
   - orthographic level-of-detail projection (item 9);
   - a cluster/level debug colour view without widening the payload (item 8; for
     example a lookup from the resolved triangle);
   - the indexed path's LOD chain cooked from uniform cuts of the DAG (item 17), done
     with the per-level attribute work;
   - the fallback on a device without mesh shaders, tested by forcing the capability
     off (item 11);
   - the editor: run catalog-loaded clustered models in the live editor, and add UI
     for `generate_clusters` and the streaming settings (item 7);
   - the D9025 warning (item 10).
   Forward-opaque in the visibility resolve (item 16) stays out unless it falls out
   of other work; record any finding for M10/M12.
9. **Measured candidates, decided at a gate (Phase E):** programmable displacement /
   tessellation on the DAG (a displacement-mapped material producing micro-geometry
   at a pixel-scale error), and foliage at scale (assemblies of instanced clusters,
   and a voxel or aggregate far-field representation for dense vegetation). These are
   large. **At gate 4 the owner decides** whether they continue in M8b or move to a
   new M8c; propose with evidence (prototype images and estimated cost), not a
   finished feature.
10. **Not adopted:** GPU work graphs, displaced micro-meshes, Unreal source code of
    any kind (the techniques are public; the code is not usable). NVIDIA samples
    (`vk_lod_clusters`, Apache-2.0) are references; copying code from them needs owner
    approval and a notice.

## Test content

- Local scans already converted in M8 (Washington 16.9M triangles, mammoth 35.2M,
  Intel Sponza + ivy 3.7M) and the committed procedural fixtures in `tools/m8/`.
- **Stanford Lucy** (`D:\IridiumAssets\_incoming\stanford_lucy`, 28M triangles) and
  **Khronos DragonDispersion** are research-only, owner-approved for **local testing
  only**: never commit, ship or publish images of them outside local evidence.
  Lucy is a good third large unique scan for streaming pressure.
- **Amazon Lumberyard Bistro** (CC-BY 4.0) is still FBX only. M8 proposed Blender's
  command line as an external, run-by-hand tool (GPL, never linked or shipped) or
  assimp (BSD-3-Clause, linked). The owner has not decided: ask if you want Bistro
  as the dressed-scene reference; otherwise use the procedural dressed scene.
- To force streaming on content that fits in 24 GB, run with a small pool budget
  (hundreds of MB). Streaming correctness must not depend on running out of VRAM.

## Plan, branch, and owner gates

- Branch `m8b-cluster-streaming` from `main`, with one PR into `main`.
- Write `docs/milestones/M8b-cluster-streaming.md` following `PLANS.md`, and get
  owner approval before the first implementation slice.
- **Owner gates:**
  1. **Phase A done:** caster culling and one-sided casting, with correctness
     evidence on Intel Sponza and the scans; deterministic order. Timing of the shadow
     fix is the one early timing run allowed (ask first), because it closes a recorded
     overrun.
  2. **Paged format ADR** approved before the format is implemented: page size,
     vertex duplication cost, per-level attributes, compression, CLAS mapping.
  3. **Streaming eye check:** fast flythroughs of the scans, the dressed scene and the
     occluded scene with a small pool, next to resident-everything; per-level
     attributes and the thin-geometry fix by eye.
  4. **Timing go-ahead and scope decision:** streaming costs, defaults and budget
     lines; and whether Phase E (displacement, foliage) continues in M8b or moves to
     M8c.

## Recommended slices (refine in your plan)

- **M8b.0** — Audit, plan, baselines on both opaque paths (`m8-vis`, `m8-gb`), and
  the cluster-path repeatability baseline.
- **M8b.1** — Hierarchical, view-generic caster selection, node culling, caster
  occlusion, one-sided casting (Phase A).
- **M8b.2** — Ordered compaction for deterministic draws; lazy buffer allocation
  (Phase A). → gate 1.
- **M8b.3** — Paged format ADR, then the paged cook with per-level attributes, as
  child products; determinism, recook and cook-time numbers; resident-everything
  rendering from pages. → gate 2 sits before the implementation part.
- **M8b.4** — Partial residency in selection, the page-request readback, the
  streamer (I/O, priorities, eviction, installs through M7.9), debug views of
  residency and requests.
- **M8b.5** — Thin-geometry treatment, DAG-derived indexed LODs, cluster/level debug
  view, orthographic views.
- **M8b.6** — Dressed and occluded scene generators, instance culling as evidence
  demands, mirrored instances, the no-mesh-shader fallback, editor UI and live
  editor run. → gate 3.
- **M8b.7** — Phase E prototypes (displacement, foliage) for the scope decision.
- **M8b.8** — Qualification after gate 4: matched images, LOD and streaming
  stability under TAA, frozen identity with the cluster path off, memory (pool,
  staging, cook cache), the completion report, and
  `docs/milestones/M8b-to-M7.8-handoff.md` covering what VSM needs (caster selection
  interface, page-dirty signals from moving instances, cluster raster into shadow
  pages) and what M11 needs (page-to-CLAS mapping).

## Invariants (the hand-off contracts and the ADRs are authoritative)

- **One GPU scene and identity model** (ADR-0003, ADR-0014). Stable cluster, page and
  primitive identity; GPU slots are transient.
- **Visibility.** Mesh and compute emitters produce the same payload (ADR-0019). The
  resolve, deferred lighting and every G-buffer consumer are unchanged.
- **M9 contracts.** Velocity from every opaque writer; LOD and residency changes must
  not invent motion. Alpha is revealage (1).
- **Shared material shading** through the packed records and shared includes; never
  re-derive packed settings in a shader. Shared-shader rule: time a route that does
  not use a new branch, and give loops run-time bounds.
- **Measurement route.** The cluster path stays off on the pinned route, so the
  TAA-off frozen set stays identical to `m8-vis` / `m8-gb`. Add any new pins to
  `Get-M7REngineBaseArgs`; a later flag wins.
- **Graph and frame.** Declared passes and resources only; no `waitForAllFrames` or
  blocking uploads; zero steady-frame allocations on the timing routes, streaming
  included.
- **Layering.** New code goes in feature owners; files stay under 2,500 lines
  (`VulkanClusterGeometryFeature.cpp` is 1,807 lines: split it before streaming and
  caster selection push it to the cap).
  No test hooks in core interfaces; the shipping preset stays clean.

## Libraries, delegation, git, and content

- meshoptimizer and clusterlod are approved (re-pin to a newer meshoptimizer only with
  a reason recorded). Anything else — a compression library (for example zstd or a
  GDeflate implementation), a converter tool, NVIDIA sample code — needs an explanation
  to the owner first: what it does, how it works, its licence, and why it helps.
  Record decisions in the plan and keep `THIRD_PARTY_NOTICES.md` current.
- You are the integration owner. Use subagents for read-only audits, the cook and
  determinism harnesses, scene generators and isolated shaders. Each parallel writer
  gets its own worktree. Never have two concurrent writers on the GPU-scene and RHI
  headers, the cluster layout (`GeometryClusters.h`), the selection/raster shaders,
  the model product schema, the graph/executor, or CMake.
- Commit each accepted slice with a message naming it, and push. Run `git status`
  before every commit: no third-party content, no `imgui.ini`, and no owner
  `project.settings.json` edits.

## Out of scope

- M7.8 VSM itself (M8b only shapes the caster interface it will call).
- M11 CLAS / partitioned TLAS integration and ray tracing.
- M10b, M10, M9b; transparent clustering; skinned or deforming clusters (M13).
- Neural texture compression (an M14 candidate) and texture streaming changes beyond
  what geometry streaming needs.
- The carried TAA items and the Porsche mixed-class glass defect.

## Completion report

Follow AGENTS.md. Include:
- the shadow fix result against the 1.00 ms row and the indexed casters;
- the paged format (ADR), cook time, cook-cache size and determinism;
- streaming results: pool budget, page-arrival latency, I/O and upload cost per
  frame, behaviour under fast motion and a small pool, memory against
  resident-everything;
- dressed and occluded scene results against the indexed path;
- thin-geometry and per-level attribute outcomes (owner's eye check);
- every candidate's classification and the Phase E scope decision;
- ADR changes and remaining risks.

Update `ROADMAP.md` (M8b `Accepted`, M7.8 `Ready`, M8c if created),
`FRAME_BUDGET.md`, and the "Current direction" section of `docs/PROJECT_CONTEXT.md`.

---
