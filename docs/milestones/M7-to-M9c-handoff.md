# M7 to M9c hand-off

Status: **final (M7 accepted 2026-12-14).** Branch
`m7-completion` (PR #12). Authoritative detail lives in the M7 completion plan's decision log
and completion report (`docs/milestones/M7-completion.md`). This document is the brief for
the M9c lead (camera and post-process stack) and, after it, M8.

## 1. What M7 completion delivered

| Area | Delivered | Where |
|---|---|---|
| Opaque path | `--opaque-path auto` (default) selects the visibility path when the device has buffer device addresses and fragment-shader barycentrics; `gbuffer` is the supported fallback; `visibility` fails on an unsupported device. The visibility raster writes a per-vertex payload (R32G32B32A32_UINT, `pervertexEXT`); one full-screen resolve shades it and still writes the G-buffer attachments, so deferred lighting and every G-buffer consumer are unchanged. | ADR-0006 "M7.11 outcome"; `visibility_resolve.frag`, `include/canonical_surface.glsl`, `VulkanOpaqueFeature` |
| GPU-driven submission | Opaque, shadow and probe commands are compacted on the GPU (no host plan); device-side LOD telemetry; host-cached count readback. Zero steady allocations. | `VulkanOpaqueIndirectCuller`, `VulkanIndirectViewCuller`, `include/indirect_view_telemetry.glsl` |
| Transparency | Conservative transparent frustum culling per packet and per model; culled glass keeps its motion history and residency. Complex-material lobes are register-resident (the glass spill fix). | `src/extraction/TransparentFrustumCulling.*`, `material_complex.glsl` |
| Lights and shadows | Parallel clustered assignment with subgroup reservation; light edits invalidate only shadow geometry and probes in reach; point/spot receiver bias, bilinear point comparisons and narrow-penumbra filters. | `cluster_light_bounds.comp`, `IridiumShadowReceiver`, `shadow_filter.glsl` |
| Cooking | Binary parsed intermediate; DDC-cached LOD results; schema 8 parents referencing texture children; a bounded cook job graph; bc7e BC7 (veryfast iterate, veryslow production); Kaiser mip filter in linear light. | `GltfParsedIntermediate`, `CookJobs.h`, `TextureBc7Encoder` |
| Residency | Mip-progressive texture publication (64 MiB / 1 ms budgets); staged revisions and first publication; deferred uploads on the transfer lane; geometry and textures uploaded in 4 MiB parts; unchanged geometry keeps its arena. | `AppRenderRouting`, RHI `beginDeferredUploads` |
| Diagnostics | Device-loss reports (VK_EXT_device_fault, NV checkpoints, on by default); shadow debug views for every shadowed light. | M7.10.D, shadow diagnostics |
| Editor | Frame-rate limit (Edit > Preferences, off by default). | `FrameRatePacer` |

Owner-case results, the candidate classification, memory and the remaining risks are in the
completion report. Headline: glass close-up 6.2 → 3.6 ms GPU, a 10 m point light 5.4 →
3.3 ms, 16 Carreras half off-screen 2.56 → 1.43 ms wall, the 256-instance stress 8.3 →
5.4 ms wall (native 4K, product route).

## 2. Contracts M9c must keep

1. **Both opaque paths.** Every post-process and camera feature must work on the visibility
   default and the `gbuffer` fallback. The resolve writes the same G-buffer, velocity, depth
   and scene-colour alpha, so consumers read the same targets; test both paths
   (`--opaque-path gbuffer`) in the M9c qualification.
2. **M9 contracts still hold** (`docs/milestones/M9-to-M7.9-handoff.md`, section 2):
   revealage alpha (opaque writers output 1); velocity from every opaque writer; no jitter in
   culling, Hi-Z, clustering, LOD, shadows, probes or layered rects; History through
   `createHistory`; one output transform with bloom and exposure in scene-linear AP1 before
   it.
3. **Measurement route versus product route.** Product defaults are TAA, auto-exposure,
   bloom on and 16x material-texture anisotropy (M7-AF). Measurement tools pin
   `--anti-aliasing none --exposure manual --bloom off --texture-anisotropy 1`
   (`Get-M7REngineBaseArgs`); a later flag wins. M9c features must be off on the pinned route
   until admitted, so the TAA-off identity stays byte-identical.
4. **Image baselines.**
   - Default (visibility) route: `out/m7r/captures/m7c-711d-vis` hashes; forced `gbuffer`:
     `m7c-711d-default` (the 11f default matched both).
   - Qualification sweep: `out/m7r/sweeps/m7c-712-sweep` (41 entries), with T01–T05 (the
     product-route `scene-resolved` fixtures with an exact envelope) superseded by
     `m7c-af-sweep-t`: until M7-AF the sweep's pins overrode their TAA flags. Compare with
     `Compare-QualificationSweep.ps1`; X02 and F4-woit vary within their `woit-order` class.
   - TAA motion references: `out/m9/motion/ref64` (regenerated on the G-buffer path in 11f;
     use `Run-MotionEvaluation.ps1 -ReferenceExtraArgs`).
5. **Budget.** Post-processing, bloom, exposure and output have a 0.50 ms row and use about
   0.22 ms; native TAA uses about 0.25 of 0.40 ms (`docs/performance/FRAME_BUDGET.md`).
   Depth of field and motion blur will not fit the remaining 0.28 ms at native 4K without a
   budget decision: propose their rows in the M9c plan rather than overrunning silently.
6. **Single output transform; colour work.** ADR-0018 (HDR-referenced colour, selectable
   operators, grading before the operator) is **Proposed** and proposes M9c as its home. Its
   acceptance is the owner's decision; until then ROADMAP M9c deliverable 2 (ACEScct grading
   before the single ACES 2 output transform) is the contract. Resolve this before writing
   the grading slices.
7. **No test hooks in core runtime interfaces;** qualification stays in harness, observer or
   separate targets (AGENTS.md). Files stay under 2,500 lines (`VulkanVertexBackend.cpp` is
   1,974).

## 3. Evidence tooling (reuse it)

- **Feature admission:** `tools/m9/Run-FeatureAdmission.ps1` with `-WindowMonitor
  'Generic PnP'` (the second monitor). **Hidden-window MAILBOX presentation costs about
  2.2 ms a frame on the reference machine**, so all timing uses a visible borderless window on
  the second monitor. Ask the owner before covering a screen, and keep the display state the
  same through a run (the OLED main display may sleep or pixel-refresh).
- **Timing pairs:** `tools/m7r/Run-TimingPair.ps1 -ArgsA/-ArgsB` (per-side flags, one build)
  and `-WindowMonitor`; a baseline build in a temporary worktree for refactor pairs.
- **Fixtures:**
  - owner cases `assets/m7c-owner-cases-manifest.v1.json` (PC1 many objects, PC2 glass,
    PC3 point light, PC4 shadow bias; routes `T-PC*`);
  - the M7 gate `assets/m7c-gate-manifest.v1.json` (three cars; `T-G-*`);
  - Sponza nave `assets/m7c-visibility-manifest.v1.json` (`T-VB-sponza-nave`);
  - shadow close-ups `assets/m7-shadow-closeup-manifest.v1.json`.
  Multi-model fixtures pass `Models = @(...)` (`--benchmark-model-artifact`).
- **Captures:** `Run-OwnerCaseCaptures.ps1` (native 4K, `-Validation`, `-Previews`),
  `Run-FrozenCaptures.ps1`, and the M9 temporal tools.
- **Cook and residency:** `Run-RecookMatrix.py`, `Run-PublishMatrix.ps1`,
  `Summarize-PublishWindows.py`.
- **Profiling:** `--profile-cpu-output`; 512 counters per frame (the sweep fails on dropped
  counters). Scope new per-frame work so attribution never relies on unscoped time (the M7.12
  readback cost hid there).
- **Disk:** prune evidence to summaries on acceptance (`tools/Prune-Evidence.ps1`); keep at
  most two lane worktrees, and scan for junctions before any recursive delete.

## 4. Known limits and open items

| Item | State | Owner |
|---|---|---|
| Point-shadow filtering cost | +1.33 ms of a +1.49 ms point light on PC3 (sorted glass +0.63 evaluates the filtered cube per layer). | Later shadow work or M7.8 |
| Visibility path on large cheap surfaces | +3.8% to +7.9% GPU on the gate scene (resolve shades every pixel); +0.04 ms on an empty screen. | M8 (fused path, ADR-0006 point 5) |
| Visibility evidence gaps | Bandwidth and material coherence never reported; T-F1 p99 +3.1%; refraction-pyramid timing drop unexplained. | M8 |
| Device-local count bins | M7.12c left +0.006–0.026 ms GPU; device-local bins with a small copy-back. | M8 |
| Occlusion | Hi-Z is workload-selectable, off by default: hidden instances draw. | M8 |
| R5c.4e classification | Its revisit trigger (M7.11 default) is met; forward-opaque and the selection highlight still read CPU visibility. | M8 |
| Anisotropic filtering | Done in M7-AF (2026-12-14): material samplers follow a texture-quality setting, 16x by default, changeable between frames; the measurement route pins 1. See the M7 completion report, "Post-acceptance follow-ups". | Done |
| Transient alias heaps over 4 GiB | Fixed in M7-VB16K (2026-12-14): images 4 GiB or more into one alias allocation were corrupted (gbuffer path at 16K) or faulted (visibility path); heaps are now capped at 4 GiB. Mechanism not established. | Done |
| Residency | Parent rewritten per edit; one-primitive edit re-uploads the arena; one transfer queue; the +7 present spike in large stagings; no DDC eviction. | Later residency work |
| TaskSystemTests flake | Background FIFO admission; recurs, passes alone. | Unassigned |
| Device loss (nvlddmkm 153) | Unexplained; checkpoints on by default until a release decision. | Before release |
| MSVC | Pinned to 14.44 (14.52 miscompiles `TaskRange`). | Toolchain |
| Third-party notices | bc7e Apache-2.0 licence and NOTICE must ship. | Before M14 |
| M7.8 Virtual Shadow Maps | Carried: resumes after M8 on meshlet caster submission; owns conventional-map shadow stepping. | After M8 |

## 5. What M9c needs

- **Camera and volumes first** (ROADMAP order). The physical camera's EV100 exposure sits
  beside auto-exposure; the exposure state is the M9.5 16 B History buffer (`SurviveCut`),
  which TAA also reads. Project Settings values become the volume defaults.
- **Motion blur** reads M9 velocity (current minus previous unjittered UV; 4.0 is the
  no-history sentinel). Both opaque paths and every transparent queue write it; glass
  carries previous transforms and motion-aware reactive coverage.
- **Depth of field** reads depth and, if it needs them, the G-buffer attachments, which both
  opaque paths write. Keep its sampling TAA-compatible and unjittered where it depends on
  view geometry.
- **Grading and lens effects** act in scene-linear before the single output transform; settle
  ADR-0018 with the owner first (contract 6).
- **Evidence:** five-process admission per effect on the visible-window protocol, image
  evidence on the owner cases and the gate scene, the TAA-off identity on both opaque paths,
  and motion evaluation for motion blur and DoF. The C2 normal-variance shimmer measurement
  (M7.9.2f, off by default) can reuse the same motion tools if the owner wants it revisited.

## 6. Notes for M8 (after M9c)

- A mesh-shader emitter writes the same four-word visibility payload; GPU LOD already works on
  the visibility path through the shared base vertex stream.
- The fused raster/resolve (ADR-0006 decision point 5), device-local count bins, Hi-Z by
  default and the R5c.4e revisit are the visibility follow-ups.
- A compact standard vertex (72 → about 32 bytes) needs its own ADR.
- M7.8 VSM resumes on meshlet caster submission after M8; the shadow debug views are the tool
  for judging its page resolution.
