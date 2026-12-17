# M9c — Camera and Post-Process Stack (with the ADR-0018 core colour work)

## Header

- **Milestone:** M9c — Camera and post-process stack, including the core colour work of
  ADR-0018
- **Status:** **Approved by the owner 2026-12-14** (with the user-control rule in
  "Owner decisions"). C0–C4 accepted; C5a, C5b done and timed; C5c, C5d done and timed; C5e (settled-grade fold) and C6 (dither) done and timed; C7a (motion blur reconstruction and its shutter ground truth) C7b (evaluation, four reconstruction fixes, D-C7a: after TAA) and C7c (optimisation ladder: Full / Optimized qualities) done; C8a (depth of field reference and its aperture ground truth) and C8b (evaluation; D-C8a: depth of field before TAA) done; C9a (vignette, chromatic aberration, grain, the lens volume component) and C9b (lens flare) done. Owner, 2026-12-16: the timing and optimisation pass is done: C8c (depth-of-field optimisation ladder), C7d, C8d and C9's admissions (trimmed protocol). Gate 3 approved 2026-12-16 (Optimized default for motion blur and depth of field; budget lines). Gate 4 (eye check on the reference display) passed 2026-12-17. C10 (qualification and hand-off) done 2026-12-17. **M9c accepted 2026-12-17** (completion report below; hand-off `docs/milestones/M9c-to-M9d-handoff.md`).
- **Lead:** one Claude Code lead session (`docs/milestones/M9c-task-lead-prompt.md`)
- **Branch / PR:** `m9c-camera-post` from `main` (`45992de`, PR #13 merged); one PR into
  `main`
- **Entry hand-off:** `docs/milestones/M7-to-M9c-handoff.md`
- **Exit hand-off (to write):** `docs/milestones/M9c-to-M9d-handoff.md`
- **Governing ADRs:**
  - ADR-0018 (HDR-referenced colour, operators, grading; accepted 2026-12-14)
  - ADR-0002 (one scene-linear pipeline, one output transform)
  - ADR-0013 (runtime transport switching)
  - ADR-0016 (graph execution) and ADR-0017 (History across compatible rebuilds)
  - ADR-0004 (assets, scenes, editor) for the new components
  - ADR-0006 and ADR-0007 where touched: visibility path, photometric units
- **Budgets and evidence tiers:** `docs/performance/FRAME_BUDGET.md`. The relevant rows
  are post/bloom/exposure/output at 0.50 ms (about 0.22 used) and native TAA at
  0.40 ms (about 0.25 used), plus "Optional camera effects".
- **Reference system:**
  - RTX 4090, i9-14900K, 64 GB DDR5-6000
  - main display: Dell AW3225QF QD-OLED (EDID peak 993 nits, MaxFALL 277 nits)
  - second 4K monitor for timing runs
  - native 3840x2160, 144 FPS target (6.94 ms)
- **Last updated:** 2026-12-15

## Objective and user-visible outcome

When M9c is accepted:

1. **Scenes own their cameras and post-processing.**
   - A physical camera component (sensor, focal length, aperture, shutter, ISO, focus)
     drives the view, exposure, depth of field and motion blur.
   - Post-process volumes override the project defaults: globally, or with
     bounded-shape blending as the camera moves.
   - Both save with the scene and edit with undo.
2. **HDR output fits the display.** ACES 2 is evaluated by the engine for the actual
   peak, reference white and limiting gamut, so a 600-nit display no longer clips
   600–1000 nits and a 1600-nit display is no longer capped at 1000. The pinned Academy
   LUTs become oracles.
3. **The output operator is a project choice with a contract.**
   - Iridium Neutral is built and compared with ACES 2.
   - The owner chooses the default from an HDR-first breakdown.
4. **Grading.**
   - Scene-referred, one grade for SDR and HDR.
   - The interchange set (white balance, ASC CDL, lift/gamma/gain, ACEScct 3D LUTs)
     plus perceptual hue/chroma/lightness controls.
   - Folded into the output LUT, so grading adds no per-pixel pass.
5. **No banding** in 8-bit SDR or 10-bit PQ gradients: the final write is dithered.
6. **Motion blur and depth of field** at film-quality fidelity, off by default. Each has
   its own owner-approved budget line.
7. **Lens effects:** chromatic aberration, vignette, film grain and physically motivated
   flare, each per volume.
8. **HDR screenshots** the owner can view on the reference display as they were shown,
   plus a measured colour-evaluation set that decides operator and LUT questions.

## Current context (audit 2026-12-14 against `45992de`)

Three read-only audits (output/colour path; camera, exposure, TAA and History; scene
component registry) reinspected the source. The facts below are what the plan is built
on.

### Corrections to the lead prompt and hand-off

| # | Brief said | Source says | Consequence |
|---|---|---|---|
| K1 | `VulkanVertexBackend.cpp` is 1,974 lines | **2,002** | No new code there; features own their work. |
| K2 | "Live display capabilities (already queried since M1.6b) supply the default peak" (ADR-0018 decision 2) | **No luminance query exists.** M1.6b enumerates surface formats only; HDR metadata sends `maxLuminance = peakNits` and zero min/MaxCLL/MaxFALL. | C3 adds a platform query: DXGI `IDXGIOutput6::GetDesc1` gives MaxLuminance, MinLuminance and MaxFullFrameLuminance, matched to the window's monitor. This is OS API, not a third-party library. |
| K3 | ADR-0018 consequence: "the persisted output configuration gains an operator" | `Color::OutputTransformConfig` (schema 1) is **dead code outside its tests**. Only `display.{exposure_ev, paper_white_nits, peak_nits}` is persisted, in `project.settings.json` (schema 1). Operator and transport are not persisted. | C4 adds `output.operator` to `project.settings.json` (schema 1 → 2; a v1 file loads as ACES 2). The transport stays per machine (M9.8c decision). `OutputTransformConfig` is retired or folded into the new display-parameter struct. |
| K4 | — | `VulkanVertexBackend::setOutputTransformLut` calls `scheduler.waitForAllFrames()` before rebinding. | Today this runs only at init and on a transport class change. C3 makes LUT changes routine, so it must become a staged upload plus a deletion-queue retire with no frame drain (invariant). |
| K5 | `ViewTransportRecord` 416 B, UBO 480 B (M9 plan) | 544 B and 608 B now | Any view-ABI change updates the static_asserts and `view_uniforms.glsl`. Spare lanes `depthRange.zw` and `worldUnits.yzw` exist. |
| K6 | — | Depth is **forward Z** in [0,1] with a finite far plane (clear 1.0, LESS). There is no linear-depth target; Hi-Z is not a product resource. | Depth of field linearises from `depthRange` and the unjittered inverse projection. Precision near the far plane is a known limit for far-field CoC. |
| K7 | — | `RenderExtractor.cpp` is 2,426 lines and `InspectorPanel.cpp` 2,368, both near the 2,500 cap. | Camera/volume extraction goes in a new `src/extraction/PostProcessResolve.*`. Inspector drawers go in a new `src/editor/panels/core/CameraVolumeDrawers.cpp`. |
| K8 | — | HDR captures exist only as PFM (FP32, paper-white-relative, before UI). There is no EXR, AVIF, JXL or PNG writer, and no editor screenshot. | C2 adds an HDR screenshot writer (D-C2b). |
| K9 | — | No CPU ACES 2, OKLab, ICtCp or Delta E code exists. The only reference is the offline OCIO bake script, and PyOpenColorIO is not installed. numpy 2.5.3 is now installed (it was absent in M9). | C2/C3 build the colour math in C++. The pinned LUTs are the oracles (D-C3a). |
| K10 | — | The LUT is a 2D-tiled 16384x128 RGBA32F texture (33.5 MB) sampled by `texelFetch` with manual tetrahedral interpolation and a log2 shaper over [2^-10, 2^16]. The baked SDR LUT's sidecar records interpolation error of mean 1.0e-4, p99 1.15e-3, max 0.081; the HDR LUT's, mean 4.0e-5, p99 5.2e-4, max 0.094 (PQ code). | These are the M1.6c "rare large interpolation errors" the evaluation set must resolve. |
| K11 | — | `out/m9/motion/ref64` (4.4 GB) still exists; the hand-off names it as the current TAA motion reference. | Kept for C7/C8 baselines; deleted after their evaluations (retention rule). |

### What M9c builds on

- **Output** (`VulkanOutputFeature`, `output.frag`, `hdr_encode.frag`):
  - one pass reads the resolved colour, bloom (binding 6), exposure (binding 5),
    selection, depth and velocity;
  - it applies exposure, samples the LUT, encodes SDR, scRGB or HDR10 linear, and clamps
    at `peakNits`;
  - push constants are 144 B; `packedModes` has bits 0–8 in use.
- **Post chain under TAA:**
  `temporal.taa.resolve → post.exposure.{histogram,adapt} → post.bloom → output-transform
  → final-capture-hook → ui → hdr10-encode-present`. Without TAA, the post chain reads
  `scene.color` (`resolvedSceneColor`).
- **Exposure:**
  - a 16 B History buffer (`SurviveCut`) holding adapted log2 luminance, multiplier and
    EV100;
  - metering uses K = 12.5, and the multiplier is 0.18 / adapted luminance × 2^comp;
  - TAA pre-exposes with the previous state.
- **Velocity:** RG16F UV delta, current minus previous, both unjittered; 4.0 means no
  history. Every opaque writer on both paths, and sorted/compatibility transparency
  (M9.8e), provides it.
- **Scene registry:** 8 components behind string `ComponentTypeId`s, with three parallel
  registries:
  - runtime/cooked (`CoreComponentRegistry`)
  - source JSON codec with migrations (`CoreComponentCodecs`, `CoreSceneComponentAdapters`)
  - editor descriptors (`CoreEditorComponentRegistry`)

  The best template is `reflection_probe` (bounded shape, blend distance, priority,
  UUID tie-break). Adding a component needs a new supersession entry in
  `tests/scene/fixtures/m4_acceptance_contract.json`.
- **Per-view flow:** `beginView(RenderCamera)` → editor build → `finalizeView(view,
  RenderViewInputs)` → `RenderFrame` → `submitFrame`. The view camera is `AppCamera`
  (fixed 45° FOV) or the asset-preview orbit camera. The benchmark camera writes
  `AppCamera`.
- **Project settings** (`project.settings.json`, M9.8c): display, anti-aliasing,
  exposure, bloom, texture filtering, shadows, probes. Benchmarks and captures never read
  the file.
- **Baselines** (present on disk):
  - frozen feature-set hashes `out/m7r/captures/m9-g8` (and `lar-main`);
  - visibility default `m7c-711d-vis`, forced `gbuffer` `m7c-711d-default`;
  - sweep `out/m7r/sweeps/m7c-712-sweep` (41 entries), with T01–T05 superseded by
    `m7c-af-sweep-t`;
  - motion references `out/m9/motion/ref64`.

## Invariants

1. **One output transform.** Exposure, grading, bloom, motion blur, DoF and lens effects
   stay in scene-linear AP1 before it.
   - `output.display` keeps one writer.
   - UI composition and its encoding are unchanged.
   - Grading never runs after the operator (ADR-0002, ADR-0018).
2. **The operator is a project and display decision, never per volume.** Grading is per
   volume.
3. **M9 contracts:**
   - revealage alpha (opaque writers output 1);
   - velocity from every opaque writer;
   - no jitter in culling, Hi-Z, clustering, LOD, shadows, probes or layered rects;
   - History through `createHistory` with the right reset policy (exposure stays
     `SurviveCut`);
   - History survives compatible rebuilds (ADR-0017). A writer that changes the meaning
     of a History pair renames it.
4. **Both opaque paths.** Every feature works and is tested on `--opaque-path auto`
   (visibility) and `--opaque-path gbuffer`.
5. **Measurement route.**
   - Every M9c effect is off on the pinned route until admitted, so the TAA-off frozen
     set stays byte-identical on both opaque paths.
   - New pins go into `Get-M7RRouteArgs`, behind the same `--help` probe; a later flag
     wins.
6. **Graph and frame:**
   - declared passes and resources only, with barriers derived from usages;
   - no render passes, `waitForAllFrames` or `std::function` frame callbacks;
   - zero steady-frame allocations on timing routes (`--qualification-allocation-trace`);
   - LUT regeneration goes through staged uploads and the deletion queue, never a frame
     drain (K4).
7. **ADR-0013 stays intact:** live transport switching, resize and zero-extent safety.
   A display-parameter change rebakes the LUT; it never rebuilds the swapchain.
8. **Layering:**
   - New code goes in feature owners and new files. No file grows past 2,500 lines;
     watch `VulkanVertexBackend.cpp` (2,002), `RenderExtractor.cpp` (2,426) and
     `InspectorPanel.cpp` (2,368).
   - No test hooks in core runtime interfaces. The colour-evaluation set lives in tools,
     tests or the qualification harness.
   - The shipping preset stays clean.
   - Runtime components stay free of ImGui, and extraction reads the editor only through
     `EditorViewState`.
9. **Identity:**
   - Camera and volume components get stable component type IDs, 4-character cooked
     sections and versioned source schemas.
   - Persistent references use entity UUIDs, never ECS indices.
   - Cooked-scene determinism holds.
10. **HDR first.** Colour evidence records HDR first and SDR as a derived check. It
    includes high-average-luminance scenes, because the OLED dims bright full frames.

## Scope and non-goals

**In scope:** ROADMAP M9c deliverables 1–5, the ADR-0018 core colour work as scheduled,
the qualification and completion report, and the M9c-to-M9d hand-off.

**Out of scope:**

| Item | Where it goes |
|---|---|
| Calibration screen and surround | M9d |
| Helmholtz-Kohlrausch work | M9d |
| Input accuracy | M9d |
| Blackbody colour temperature | M9d |
| Thin film | M9d |
| Dispersion | M9d |
| Meshlets and the fused visibility path | M8 |
| Virtual Shadow Maps | M7.8 |
| Sky | M10b |
| DLSS/FSR/XeSS | M9b |
| Ray tracing | M11 |
| M9 TAA open items (sub-pixel wires, shadow ghosting, WeightedOIT halo, motion sharpening) | M9 follow-ups |
| Porsche mixed-class glass ordering | Deferred defect |
| Stylised lighting closures and vision effects | ADR-0018 "related direction" |

M9c designs its interfaces so M9d plugs in (see "M9d hooks").

## Design and data flow

### Frame tail after M9c (all optional effects on)

```
... last scene.color writer
scene-color-capture-hook
post.depth-of-field.* [C8, optional; D-C8a: before TAA] reads scene.color, depth, camera
                                                                   -> dof colour
temporal.taa.resolve  (M9; the defocus variant when DoF runs first) -> resolved colour
post.exposure.histogram/adapt  (M9; meters the resolved colour, defocused when DoF is
                                on: see D-C8c)
post.motion-blur.* [C7, optional; after TAA] reads resolved, velocity, depth -> mb.color
post.bloom        (M9; reads the last scene-linear colour)
post.lens-flare.chain, post.lens-flare
                  [C9b, optional; D-C9b: its own thresholded quarter-resolution chain
                  from bloom's input, then ghosts + starburst]
output-transform  chromatic aberration (sample offsets) -> + bloom -> + flare ->
                  exposure -> vignette -> grain -> [grade + operator LUT] -> encode
                  -> dither -> output.display (lens effects: the output_lens variant)
final-capture-hook, ui, hdr10-encode-present (unchanged)
```

- Each optional pass is declared only when its effect is on; otherwise the graph is
  exactly today's.
- A tiny helper, `postColorAfter(stage)`, names which colour each stage reads, as
  `resolvedSceneColor` does today.
- The DoF, motion-blur and TAA order is a slice decision with evidence (D-C7a, D-C8a).
  The sketch shows the working hypothesis: after TAA, on stable colour, keeping TAA
  history unblurred so toggling an effect never pollutes history.

### Camera (C1)

- **Component `iridium.component.camera`** (section `CAM1`, source/cooked v1).
  Fields:

  | Field | Default |
  |---|---|
  | `sensor_width_mm`, `sensor_height_mm` | 36 x 24 |
  | `focal_length_mm` | 29.0 (≈ the current 45° vertical FOV on 24 mm) |
  | `aperture_f_number` | 2.8 |
  | `shutter_seconds` | 1/60 |
  | `iso` | 100 |
  | `focus_distance_m` | 10 |
  | `aperture_blades` | 7 |
  | `blade_curvature` | 0 |
  | `blade_rotation_deg` | 0 |
  | `near_m` / `far_m` | 0.1 / 1000 |
  | `physical_enabled` | **false** (owner decision: true camera settings are opt-in) |
  | `drive_exposure`, `exposure_influence` | true, 1.0 (active only when `physical_enabled`) |
  | `drive_depth_of_field`, `dof_strength` | true, 1.0 (active only when `physical_enabled` and DoF is on) |
  | `drive_motion_blur`, `motion_blur_strength` | true, 1.0 (shutter-driven blur; active only when `physical_enabled` and motion blur is on) |
  | `drive_vignette`, `vignette_strength` | true, 1.0 (natural lens vignette) |
  | `exposure_mode` | `ProjectDefault` / `Auto` / `Physical` / `Manual` |
  | `priority` | 0 |
  | `enabled` | true |

  **User control (owner decision 2026-12-14).** With `physical_enabled` off, the
  aperture, shutter, ISO and focus values are stored but affect nothing. The camera
  then contributes only its projection: focal length and sensor give the FOV. Each
  physical effect can be switched on or off separately and scaled by a strength:
  - `exposure_influence` blends, in EV, from the project exposure (Auto or Manual) at
    0 to the physical EV100 at 1.
  - `dof_strength` scales the circle of confusion.
  - `motion_blur_strength` scales the shutter-derived blur length.
  - `vignette_strength` scales the natural falloff.

  - Validation: positive ranges; f-number 0.7–64; ISO 25–409,600.
  - Sensor fit is vertical (FOV from sensor height), matching today's vertical-FOV
    projection.
- **Runtime struct** `CameraComponent` in `src/scene/components/`, with no ImGui.
  Derived values live in a pure helper `PhysicalCamera.h`:
  - vertical FOV;
  - EV100 = log2(N²/t) − log2(S/100);
  - CoC in pixels from thin-lens terms.
- **Active camera.**
  - Runtime and benchmark: the highest-priority enabled camera entity, ties to the
    lowest UUID (the Sky precedent).
  - Editor viewport: keeps its own free camera (`AppCamera`), extended with the same
    physical parameter block (an editor/viewport setting, not a component). It can
    "View through" a selected camera entity.
  - The asset preview keeps its orbit camera with the project-default parameters.
- **No physical override → bit-identical matrices.** When the view comes from the
  existing FOV path (no camera entity, benchmark camera), the projection is built from
  the FOV exactly as today; focal length is derived for display only. This keeps the
  frozen set byte-identical (C1 is refactor tier on the pinned route).
- **Physical exposure.**
  - It applies only when the camera's `physical_enabled` and `drive_exposure` are both
    on, and `exposure_influence` scales it. Otherwise the project exposure (Auto by
    default) is used unchanged.
  - The convention matches the auto meter (D-C1b): multiplier = 0.18 / (K/100 ·
    2^EV100) with K = 12.5. A physical camera set to a scene's metered EV100 therefore
    renders exactly as Auto would after adaptation.
  - It writes the M9.5 exposure History state (adapted log2 luminance, multiplier,
    EV100), so TAA's pre-exposure and bloom's exposed threshold need no change.
  - Mode switches keep the History pair's name, policy and descriptor (ADR-0017); a
    switch to Auto starts from the physical state instead of snapping.
  - Exposure compensation stays the existing manual EV.

### Post-process volumes (C1)

- **Component `iridium.component.post_process_volume`** (section `PPV1`, v1).
  - Shape: `Global`, `Box` (half extents) or `Sphere` (radius).
  - Blending: `blend_distance_m` (falloff), `blend_weight` (0–1), `priority`,
    `enabled`.
  - **As built (C1c):** settings are separate **effect components** on the volume
    entity (or on a camera entity, as the camera's own look). They are
    `iridium.component.post_exposure` (`PEX1`) and `post_bloom` (`PBL1`) now, with
    grading, DoF, motion-blur and lens components arriving with their slices. Each
    field, or each tightly coupled pair (EV100 limits, threshold and knee, percentiles),
    has its own `override_*` switch instead of a bitmask. The groups planned:

    | Group | Fields |
    |---|---|
    | Exposure | mode, compensation, auto limits, speeds, percentiles, physical override |
    | Bloom | intensity, radius, threshold, knee, tint |
    | Grading | white balance, CDL, LGG, LUT asset + weight, perceptual |
    | Motion blur | — |
    | Depth of field | — |
    | Lens | vignette, CA, grain, flare |
    | TAA | sharpness preset |

  - Graph-shaping settings (TAA on/off, bloom levels) stay project-level, because a
    camera move must never rebuild the graph.
- **Resolve, once per view per frame,** in a new `src/extraction/PostProcessResolve.*`
  called from `finalizeView`:
  1. Start from the project defaults (today's Project Settings values).
  2. Collect enabled volumes. Influence = 1 for Global; otherwise 1 − clamp(distance
     outside the shape / blend distance), as `reflectionProbeInfluence`.
  3. Sort by priority ascending, then UUID: deterministic.
  4. For each volume, w = blend_weight × influence. Each overridden field becomes
     lerp(current, volume, w).
  5. Enums and booleans switch at w ≥ 0.5. LUT assets blend by weight inside the bake.
  6. Write the result into a new `RenderFrame::post` block.
     - **As built (C1c):** `PostProcessOverrides`, one affine `PostOverride`
       (`base × scale + offset`) per field. A chain of lerps is affine in its start
       value, so extraction resolves volumes without knowing the project defaults.
     - The backend applies the result to its current settings: exposure and bloom
       `applyFrameOverrides`; the display exposure EV is applied in `finalizeView`.
     - With no volume the transform is the identity, bit for bit, and editor edits to
       project defaults apply at once.
     - Volumes fade *outside* their shape over the blend distance (full weight
       inside). They use the entity's rigid frame (scale ignored, as for reflection
       probes).
     - The asset preview always gets the identity.
- **Cost.** The volume list is cached through the component write journal, so steady
  frames iterate a flat array with no allocation. The target is < 5 µs for 64 volumes.
- **Project defaults** stay in `project.settings.json`. Volumes override them;
  benchmarks still never read the file.
- **Editor:** drawers in a new file; edits through the existing property transactions
  (generic path) and whole-struct snapshots for grouped edits.

### Display parameters and the engine-owned ACES 2 (C3)

- **`DisplayParameters`** (backend-neutral, `src/renderer/color/`) replaces the dead
  `OutputTransformConfig`. Fields:

  | Field | Notes |
  |---|---|
  | `peakNits` | |
  | `minNits` | |
  | `maxFullFrameNits` | |
  | `referenceWhiteNits` | scene diffuse white, distinct from UI paper white |
  | `paperWhiteNits` | UI |
  | `limitingPrimaries` | P3-D65 / Rec.709 / Rec.2020 |
  | `encodingPrimaries` | |
  | `transfer` | |
  | `surround` | enum, default `Dim`; **M9d hook**, ignored by M9c operators |
  | `calibrationSource` | `Edid` / `User` / `Default`; **M9d hook** |

  A stable hash keys the LUT.
- **Defaults:**
  - SDR: 100 nits, Rec.709.
  - HDR: from the live query (K2), with the ADR-0018 reference condition (1000 /
    P3-D65 / 203) as fallback when the query fails.
  - The user setting overrides the query: Project Settings > Display, "Peak: Auto
    (993 nits) / custom".
- **Operator implementation.** An engine-owned C++ ACES 2 Output Transform (JMh /
  Hellwig 2022 model, tonescale, chroma compression, gamut compression with cusp
  tables), in `src/renderer/color/Aces2.*`, pure and deterministic.
  - It is written from the Academy reference algorithm (D-C3a and the library
    question).
  - A GLSL port, sharing constants generated from the C++ tables, exists if GPU baking
    wins (D-C3b).
- **Oracle tolerance (proposed, finalised at gate 1).** At every LUT node of both pinned
  LUTs:
  - SDR: max |Δ| ≤ 0.5/255 (encoded), p99 ≤ 1e-4;
  - HDR: max |Δ| ≤ 1/1023 PQ, p99 ≤ 5e-5.
  - Nodes where the oracle itself is clamped (beyond the shaper) are reported, not
    waived.
- **Baking.**
  - On any change of (operator, display parameters, grade), a bake job produces the
    LUT in the existing shaper form.
  - CPU (ADR-0015 task system, off the frame) or GPU compute (writes the LUT image
    directly): chosen by measurement (D-C3b).
  - The new LUT is published through a staged upload (CPU) or a graph-declared bake
    pass (GPU). The old image is retired through the deletion queue; no
    `waitForAllFrames` (K4).
  - While a bake is pending, the previous LUT stays bound; a frame never sees a partial
    LUT.
- **LUT precision at the gamut edge** (decision 7): the evaluation set compares 128³,
  a larger LUT (192³ or 256³ in RGBA16F or RGBA32F, against memory) and direct
  evaluation in `output.frag` at equal cost accounting. Resolution, format and a
  possibly non-uniform shaper follow from the measured error and cost.

### Operator interface and Iridium Neutral (C4)

- **`OutputOperatorId`** (`Aces2`, `IridiumNeutral`, `AcesFittedLegacy`,
  `IdentityClampDiagnostic`) is selected by the project, plus an `IOutputOperator` CPU
  interface:
  - `evaluate(AP1 exposed, const DisplayParameters&) → display-linear nits in the
    encoding primaries`;
  - `traits()`: valid peak range, hue space, per-channel flag, admissible as default.
- Production operators bake to the shaper LUT, so runtime cost is independent of the
  operator. Legacy fitted and identity keep their shader branches (compatibility and
  diagnostic only).
- `project.settings.json` schema 2 adds `output.operator`; a v1 file loads as `aces2`.
  The CLI keeps `--output-operator`, extended with `neutral`.
- **Iridium Neutral design rules (ADR-0018 decision 3):**
  - Under neutral light, colours below reference white reproduce colorimetrically,
    with lightness unchanged up to a knee.
  - Above the knee, a lightness compression is parameterised by peak, valid from 100 to
    10,000 nits from one set of equations.
  - Chroma is compressed toward the limiting-gamut boundary at constant hue and
    lightness in a stated perceptual space. The candidate is the ACES 2 JMh model, for
    absolute-luminance awareness; ICtCp is the alternative. OKLab is not used as an
    HDR operator basis (ADR-0018).
  - Monotonic and C1-smooth along exposure, hue and chroma ramps.
  - Baked to the same LUT form.

### Grading (C5)

- **Order inside the bake:** exposed AP1 → white balance (CAT02/von Kries in LMS, at
  the scene reference) → ACEScct: CDL, then lift/gamma/gain, then authored 3D LUT →
  back to linear AP1 → perceptual controls in OKLab-family → operator.
  - The interchange set follows ACES convention; the perceptual set sits last, where it
    acts on scene colour.
  - The order is recorded with the first grading tests.
- **Perceptual set:**
  - hue-selective hue, chroma and lightness (smooth hue-band weights);
  - lightness-preserving saturation and vibrance;
  - shadows/midtones/highlights tinting by luminance zone, with zones defined relative
    to the scene reference so they are exposure-equivariant.
  - OKLab is confirmed or replaced by the evaluation set: exposure-equivariance error,
    hue linearity on the chart, and gamut-edge behaviour.
- **Fold.** A grade is a pure colour function of the exposed pixel, so grade +
  operator bake into the one LUT, and grading adds no per-pixel pass.
  - The cost is a rebake whenever the blended grade changes, for example the camera
    moving through a volume's falloff.
  - If the measured rebake cannot keep up during blending, the fallback is a separate
    small grade LUT (33³–65³, ACEScct domain) sampled before the operator LUT, used
    only while blending (D-C5a).
- **Authored LUTs:** `.cube` import as a cooked asset (stable GUID, not a path), with
  the ACEScct domain declared.

### Dither (C6)

- Sub-LSB triangular-PDF dither at the last integer write: 8-bit SDR in
  `output-transform`; 10-bit PQ in `hdr10-encode-present`.
- scRGB FP16 gets none; scene-linear and capture domains are untouched.
- Noise: blue-noise or interleaved-gradient, keyed by pixel and the per-view frame
  counter, never wall time.
- Byte-exact fixtures disable it (D-C6a): the measurement route pins
  `--output-dither off`. A dedicated dither fixture pins the pattern (deterministic per
  frame) and checks it.

### Motion blur (C7)

- **Inputs:** M9 velocity (UV delta per frame, unjittered; 4.0 = no history), depth,
  colour.
- **Blur extent** = velocity × (shutter seconds / frame delta), clamped to a maximum
  blur length in pixels.
  - Shutter comes from the physical camera, or a shutter-angle override per volume for
    frame-rate-independent looks (D-C7b).
  - "No history" pixels get zero blur.
- **Reference-quality design** (McGuire 2012 reconstruction, with Guertin 2014 and
  Jimenez 2014 improvements):
  - tile max-velocity (tile size from the maximum blur radius);
  - 3x3 neighbour-max dilation;
  - a gather along the dominant and per-pixel velocity, with depth-classified
    foreground/background soft weights;
  - background reconstruction behind moving foreground;
  - correct screen-edge clamping and no silhouette halos.
- **Sampling:** per-pixel jittered sample offsets with a bounded count. With TAA after
  it, the jitter is fixed per pixel (interleaved gradient over pixel only), so no new
  temporal noise appears.
- **Ground truth:** a harness shutter-accumulation reference, the 64-phase method
  extended to sub-frame time samples of benchmark motion. It renders N held sub-frame
  instants across the shutter interval and averages them in scene-linear. This needs
  fractional `--benchmark-hold-frame` time in the harness only.
- **Optimisation ladder**, each step measured: still-tile early-out → tile
  classification (fast path for uniform-velocity tiles) → bounded sample counts by
  tile max → half-resolution only where measured invisible.

### Depth of field (C8)

- **CoC from the physical camera** (thin lens): c = |A · f · (z − s) / (z · (s − f))|,
  with A = f/N. It is converted to pixels by sensor height and viewport height, signed
  near/far.
- **Linear depth** from the unjittered inverse projection, after subtracting the
  current jitter (the M9 reconstruction rule), so the CoC is unjittered.
- **Reference-quality design:**
  - separate near and far fields;
  - the near field spreads over in-focus edges, with near-field coverage, so foreground
    bokeh bleeds over sharp background correctly;
  - far-field gather with depth-aware weights so in-focus foreground does not leak;
  - bokeh shape from blade count, curvature and rotation;
  - highlight energy preserved in scene-linear (no pre-tonemap weighting, which loses
    energy);
  - optional scatter for bright highlights.
- **Ground truth:** a harness aperture-accumulation reference. Render N held frames with
  the camera position sampled over the aperture polygon and the projection sheared to
  keep the focus plane fixed, then average them. This is exact thin-lens DoF,
  including occlusion, to judge the screen-space approximation.
- **Optimisation ladder:** CoC tiles (min/max) → in-focus tile early-out →
  gather/scatter split by tile CoC → reduced-resolution far field only where measured
  invisible → bounded rings.

### Lens effects (C9)

| Effect | Approach | Default |
|---|---|---|
| Vignette | Natural cos⁴ falloff from the physical camera's field angle, plus an optical vignetting term; a stylistic multiplier | Natural vignette follows the camera's physical settings: off by default, `drive_vignette` and `vignette_strength` when enabled. Stylistic vignette off. |
| Chromatic aberration | Lateral, radial, multi-sample spectral-weighted (≥ 3 taps, weights sum to white so neutrals stay neutral) in the output pass's scene read | Off |
| Film grain | Luminance-dependent, exposure-referred, deterministic per frame index; in scene-linear before the operator | Off |
| Lens flare | Ghosts mirrored through the optical centre, aperture-shaped, plus a diffraction starburst from the blade count. Not sprite-only. As built (D-C9b): from the flare's own thresholded chain, not the bloom chain. | Off |

Vignette, CA and grain live in the output pass. Flare is two compute passes (its chain,
then the gather) at a quarter of the scene.

### HDR screenshots (C2)

- **Format (proposed, D-C2b): JPEG XR scRGB FP16 (`.jxr`) through Windows WIC.**
  - This is the Windows HDR screenshot format. Windows Photos shows it as HDR on the
    reference display.
  - It is an OS component, so no third-party library.
  - It carries absolute luminance (1.0 = 80 nits), so it shows as rendered when
    the viewer is colour-managed.
  - A JSON sidecar records the display parameters, operator, transport and peak.
- **Second format:** 16-bit PNG with `cICP` (BT.2020 / PQ), `mDCV` and `cLLI` chunks,
  per the PNG third edition, written by a small in-repo encoder (stored-deflate,
  CRC/Adler: no library). It is a portable, lossless PQ archive.
- If neither displays correctly on the reference display, the fallback is a harness
  capture viewer that presents a stored capture through the engine's own HDR10/scRGB
  path.
- **Captured image:** the final output (pre-UI, as today), optionally with UI. Exposed
  through `--capture-point final-output` with `--capture-format jxr|png-pq|pfm` and an
  editor "Save HDR screenshot" command.

### Colour-evaluation set (C2)

- **Where:** `tools/color/` as a C++ tool `IridiumColorEval`, with the colour library
  shared with tests, plus `tests/renderer/ColorEvaluationTests.cpp` for pinned
  regressions.
- **Colour math:** a new `src/renderer/color/ColorScience.*`:
  - XYZ/xyY;
  - CAT02 and Bradford;
  - ICtCp and ΔE ITP (BT.2124);
  - CIELAB and ΔE 2000;
  - OKLab/OKLCh;
  - PQ and HLG;
  - ACEScct.
- **Measurements**, per operator, at the HDR reference (1000 / P3 / 203) first and then
  at 600, 1600, 4000 and SDR 100:
  1. hue drift along exposure sweeps (−8 to +12 stops) of 24+ saturated hues, as JMh
     and ICtCp hue angle;
  2. colour-chart reproduction under neutral light (ColorChecker-class reference values
     from published CIE L\*a\*b\* data, adapted to D65; ΔE ITP for HDR, ΔE 2000 for SDR);
  3. ramp smoothness (second-difference energy) and monotonicity along exposure, hue
     and chroma ramps;
  4. gamut-boundary and neutral-axis behaviour (neutrals stay neutral; clip-free
     approach to the limiting gamut);
  5. HDR/SDR agreement (ΔE ITP between the two renderings after normalising reference
     white);
  6. LUT interpolation error against direct evaluation, at dense random and
     gamut-edge-targeted samples.
- **Engine-side checks:**
  - an engine-authored chart and ramp fixture (generated glTF, engine-owned, like the
    M9 temporal fixtures) rendered through the real output pass;
  - captures compared with the CPU evaluation, which proves the GPU path matches the
    measured operator;
  - a high-average-luminance scene (a bright overcast/white-room fixture) beside
    small-highlight scenes.

### M9d hooks (designed in now, implemented in M9d)

| M9d item | Hook M9c provides |
|---|---|
| Calibration screen and surround | `DisplayParameters.{minNits, maxFullFrameNits, surround, calibrationSource}`, all in the LUT key; the user-override layer above the live query; operators receive the full struct |
| Helmholtz-Kohlrausch | A metering-weight function slot in `exposure_histogram.comp` (luminance by default), selected by a push-constant mode; colour-science HK models in `ColorScience` |
| Input accuracy | `ColorScience` primaries/CAT utilities; the plausibility-view debug-view slot |
| Blackbody | A spectral utility seed: CIE 1931 2° CMF table + XYZ→ACEScg in `ColorScience` (used by C2 only if the chart needs it); the light schema bump is M9d's |
| Thin film | No M9c code; hand-off names the material-code entry points (`material_complex.glsl` iridescence) |
| Dispersion | Hand-off names the refraction lookup (`transparent.refraction-pyramids` consumers) and the TAA reactive path |

## Vertical slices

Each slice records its plain-language explanation in the decision log when it starts.
Slices are committed and pushed when accepted.

### C0 — Audit and baseline (no engine change)

- **Done in planning:** the audits, corrections K1–K11 and this plan.
- **After approval:**
  1. Build Release and Debug (`tools/m7r/Build.ps1`) and run all tests.
  2. Freeze the TAA-off frozen set on both opaque paths. Check against
     `m7c-711d-vis` (default) and `m7c-711d-default` (gbuffer).
  3. Run the qualification sweep against `m7c-712-sweep` with T01–T05 from
     `m7c-af-sweep-t` (`Compare-QualificationSweep.ps1`).
  4. Probe `cpu.renderer.present` on the second monitor (needs the owner's go-ahead
     before covering a screen).
- **Completion:** the baselines are reproduced byte-identically (or within the recorded
  X02/F4-woit classes), and this is recorded as the M9c reference.

### C1 — Physical camera and post-process volumes (deliverable 1)

- **Sub-slices:**
  - **C1a:** the camera component across all three registries, adapters, cooked IO and
    tests, plus the contract supersession entry.
  - **C1b:** active-camera selection and the editor viewport physical block, "View
    through camera" and the inspector drawer.
  - **C1c:** the volume component and `PostProcessResolve` (blend), with `RenderFrame::post`.
  - **C1d:** project defaults routed through the resolve (exposure, bloom); physical
    exposure mode in `VulkanExposureFeature` (an adapt-pass variant writing the
    physical state).
  - **C1e:** editor drawers, transactions, gizmo for volume bounds, and a **camera
    gizmo** (owner request, 2026-12-14). Every camera entity draws a viewport gizmo
    showing where it points; its shape follows the camera settings:
    - the frustum from sensor aspect, focal length and clip planes (a long lens is
      narrow, a wide lens is wide);
    - with the true settings on, the focus plane at the focus distance and, once DoF
      lands, the in-focus depth range from aperture and focal length;
    - the aperture shape (blade count and curvature) on the lens face;
    - the active camera highlighted.

    It is editor-only (no runtime cost), drawn in the existing overlay path, and its
    extent is capped for very far clip planes.
- **Tests:**
  - registry, codec, round-trip, migration-ready (v1);
  - cooked determinism;
  - blend determinism (permutation-invariant input order, UUID tie-breaks);
  - influence at shape boundaries;
  - physical EV100 vectors (f/16, 1/100 s, ISO 100 → EV100 ≈ 14.64);
  - Auto/Physical equivalence at the metered EV;
  - transaction undo/redo;
  - steady allocations 0.
- **Evidence:** refactor tier on the pinned route. With no camera entity and no volumes
  the frozen set is byte-identical on both paths, plus one matched timing pair. Physical
  exposure: an EV100 trace and image comparison against Auto at equal EV.
- **Rollback:** components are additive. Without them, behaviour is today's.

### C2 — Colour-evaluation set and HDR screenshots (ADR-0018 decisions 4 and 7)

- **Deliverables:** `ColorScience`, the `IridiumColorEval` tool and tests, the chart and
  ramp fixture, the JXR and PNG-PQ writers, `--capture-format`, and the editor HDR
  screenshot.
- **Baseline report:** the evaluation of today's pinned ACES 2 LUTs (through the CPU
  tetrahedral sampler and through engine captures). This is the "before" for C3–C5.
- **Evidence:**
  - unit tests on the colour math against published vectors (BT.2124 ΔE ITP examples,
    CIEDE2000 Sharma test data, OKLab reference values, PQ vectors);
  - the owner views a JXR and a PNG-PQ capture on the reference display to confirm they
    show as rendered.
- **Final images unchanged:** the capture writers are qualification-side.

### C3 — Engine-owned, display-parameterised ACES 2 (decision 2)

- **Deliverables:**
  - `Aces2.*` (CPU);
  - the DXGI display query (K2) and `DisplayParameters`;
  - the bake job (CPU or GPU by D-C3b);
  - no-drain LUT publication (K4);
  - the Project Settings > Display peak, reference-white and limiting-gamut controls.
- **Oracle tests:** node-by-node reproduction of both pinned LUTs within the stated
  tolerance; the evaluation set at 600/1000/1600/4000 nits; gamut-edge LUT precision
  resolved (decision 7).
- **Evidence:**
  - the measurement route pins `--output-lut pinned` (D-C3c), so the frozen set stays
    byte-identical;
  - generated-LUT captures at several peaks;
  - bake time (CPU wall, or GPU ms);
  - a live peak change in the editor with 0 validation messages and no frame drain
    (profile shows no `drain_all_frames`);
  - steady allocations 0.
- **Owner gate 1** (stop): oracle agreement, evaluation results, and HDR captures at a
  few peaks (for example 600, 1000, 1600 and SDR).

### C4 — Operator interface and Iridium Neutral (decisions 3 and 4)

- **Deliverables:**
  - `IOutputOperator` and `OutputOperatorId`;
  - the `project.settings.json` schema 2 migration;
  - Iridium Neutral;
  - the editor operator selector;
  - the full evaluation of both operators.
- **Owner gate 2** (stop): the breakdown of where each operator is better for colour
  accuracy and for artistic flexibility, with HDR captures (JXR) of the chart, ramps, a
  car under the Belfast sunset, a high-average-luminance scene and a saturated-emissive
  scene. The owner chooses the default.

### C5 — Grading (decision 5, deliverable 2)

- **Deliverables:**
  - the interchange and perceptual grade in the bake;
  - per-volume grade blending;
  - `.cube` LUT assets;
  - editor grading UI (scene-referred, with HDR preview).
- **Measurements:**
  - rebake cost during volume blending (D-C5a);
  - fold-versus-separate per-pixel cost;
  - OKLab confirmation (D-C5b);
  - identity grade is bit-exact to the un-graded LUT.
- **Evidence:** feature tier only if a per-pixel cost appears; otherwise LUT-content
  evidence, and SDR/HDR agreement of the same grade from the evaluation set.

### C6 — Final-output dither (decision 6)

- **Evidence:**
  - banding metric on a slow PQ and SDR ramp (max step run length);
  - mean preserved (no bias);
  - the pattern fixture;
  - the measurement-route pin keeps the frozen set byte-identical;
  - output pass cost (expected < 0.01 ms).

### C7 — Motion blur

1. **C7a:** the reference implementation and the shutter-accumulation ground truth.
2. **C7b:** evaluation on motion fixtures, on both opaque paths: TF-pan, TF-disocclude,
   TF-reactive (glass), a spinning-wheel car case, and a fast camera pan past a static
   foreground. Covers silhouettes, screen edges and the background behind fast
   foreground.
3. **C7c:** the optimisation ladder, each step against the reference for visible loss.
4. **C7d:** five-process admission of full-fidelity and optimised variants.

- **Owner gate 3** (shared with C8): measured full-fidelity and optimised costs and the
  proposed budget row.
- **Owner gate 4:** an eye check on the reference display.

### C8 — Depth of field

Same shape as C7:

1. **C8a:** the reference implementation and the aperture-accumulation ground truth.
2. **C8b:** evaluation — focus pulls on the gate scene, near-field bleed over a sharp car
   edge, specular bokeh highlights (energy), and thin structures.
3. **C8c:** the optimisation ladder.
4. **C8d:** admission on both paths.

- **Owner gates 3 and 4** as for C7.
- **Owner, 2026-12-16:** no timing pairs, admissions or optimisation until the owner gives
  the go-ahead; features first. C7d, C8c and C8d (and C9's admissions) are queued for the
  end of the milestone, before gate 3.
- **Owner, 2026-12-16 (after C9):** go-ahead given for the timing and optimisation pass
  (C8c, C7d, C8d, the C9 admissions, gate 3).

### C9 — Lens effects (deliverable 5)

1. **C9a:** vignette (natural and stylistic), chromatic aberration and film grain in the
   output pass; the lens effect component on volumes and cameras.
2. **C9b:** lens flare (ghosts and diffraction starburst; D-C9b: its own thresholded
   chain).

- Each effect is admitted separately (five-process for any with measurable cost), off
  by default where stylistic.
- The cost fits the post row, or gets an owner-approved line.
- Eye check at gate 4.

### C10 — Qualification and hand-off

- feature admission for each effect on both opaque paths;
- TAA-off identity with every effect disabled;
- motion evaluation for motion blur and DoF;
- colour-evaluation results;
- the completion report;
- the M9c-to-M9d hand-off;
- updates to `ROADMAP.md` (M9c Accepted, M9d Ready), `FRAME_BUDGET.md` (camera-effect
  lines) and `PROJECT_CONTEXT.md` (current direction).

## Budget lines (approved at gate 3, 2026-12-16: see `docs/performance/FRAME_BUDGET.md`, "Optional camera and lens effect lines")

| Line | Proposed basis |
|---|---|
| Motion blur (optional) | Measured full-fidelity and optimised cost at native 4K on the admission routes plus the motion fixtures; the proposed row is the optimised p95 with headroom |
| Depth of field (optional) | Same, measured on a wide-aperture case (large CoC) and a typical case |
| Grading | Must stay inside the 0.50 ms post row (expected 0 per pixel: folded) |
| Lens effects | Inside the post row (vignette, CA and grain are a few ALU ops in the output pass; flare measured) or an owner-approved line |
| LUT bake | Not per frame; reported as event cost (CPU ms or GPU ms per bake) |

## Decisions proposed with this plan (owner may overrule)

| ID | Proposal | Why |
|---|---|---|
| D-C1a | The editor viewport keeps a free camera with a physical parameter block; scene camera entities are viewed through or used at runtime | Keeps editing fluid while giving one physical model everywhere |
| D-C1b | Physical exposure uses the auto meter's convention (K = 12.5, 0.18 key): multiplier = 1.44 · 2^−EV100 | Auto and Physical then agree at equal EV; the common "1/(1.2·2^EV)" saturation convention would render 0.79 EV darker than Auto |
| D-C2b | HDR screenshots as JPEG XR scRGB via WIC (primary) and PNG-PQ with cICP (archive); no third-party library | The OS shows JXR as HDR; PNG cICP is the open standard |
| D-C3a | The pinned LUTs are the oracles. PyOpenColorIO is not installed; OCIO is not required for M9c | Avoids a new dependency; the LUT nodes are exact OCIO evaluations |
| D-C3b | CPU versus GPU bake chosen by measurement in C3 | ADR-0018 |
| D-C3c | The measurement route pins `--output-lut pinned` | The frozen final-output hashes stay valid; operator changes are judged by the evaluation set and captures, not by the frozen set. Re-baselining final images is an owner decision at gate 1. |
| D-C5a | Grade folds into the operator LUT; a small separate grade LUT is used only while volume blending if measured rebake cost requires it | ADR-0018 decision 5 |
| D-C6a | Byte-exact fixtures disable dither (`--output-dither off` pinned); one pattern fixture tests dither | Keeps every existing fixture exact |
| D-C7a / D-C8a | DoF and motion blur run after the TAA resolve, unless evidence favours before | Stable inputs; TAA history stays unblurred. **C7b (2026-12-16): motion blur after TAA, measured** (before TAA 4–14% lower error on fast fixtures, matched by more samples after TAA; kept as a CLI evidence option). **C8b (2026-12-16): depth of field before TAA, measured:** after TAA, the resolve has already removed most of the energy of small highlights (bokeh energy 0.09 of the aperture reference), so their discs come out dim, round and ringed; before TAA they keep 0.86–0.90 and their aperture shape, and other errors are equal or lower. The resolve keeps still defocused history (flicker as low as after TAA). After TAA stays a CLI option. |
| D-C8c | Auto-exposure meters the pre-DoF/MB colour | Effects that redistribute light should not move exposure. **C8b deviation:** with depth of field before TAA, the meter sees defocused colour; depth of field redistributes light without changing its total, so the average is essentially unchanged (motion blur still runs after metering) |
| D-C9b | **Deviation (C9b):** the lens flare builds its own chain instead of reading the bloom chain | Thresholding the bloom chain's blurred levels loses small bright sources (their blurred peak falls below any useful threshold), and an unthresholded flare from the whole scene is a veil, not ghosts. The flare prefilters bloom's input at full resolution (only light above an exposed-unit threshold, default 2), box-downsamples it at a quarter of the scene (6 levels) and gathers from that; it no longer depends on bloom being on. Threshold 0 restores the physical all-light behaviour (veiling glare). |

## Delegation and integration

- **The lead** owns the output pass, graph builder, view ABI, common shaders, scene
  registry and CMake. There are never two concurrent writers on any of them.
- **Lanes** (own worktree each, at most two at a time; the base branch is named
  explicitly):

  | Lane | Work | Runs beside |
  |---|---|---|
  | L-colour | `ColorScience`, `IridiumColorEval`, colour tests, chart fixture generator | C1 |
  | L-aces2 | the C++ ACES 2 (`Aces2.*`) and its oracle tests, pure CPU | C1 |
  | L-mbref / L-dofref | the accumulation-reference harness tooling | C5/C6 |

  The L-colour and L-aces2 files are disjoint from C1's.
- **Read-only audits** and reviews use subagents freely.
- **Integration:** the lead reviews every lane against this plan and the source before
  merging, and runs the slice evidence from the main checkout.

## Verification

| Area | What runs |
|---|---|
| Builds | Debug and Release through `tools/m7r/Build.ps1`; shipping preset |
| Tests | All tests on Debug and Release; new tests listed per slice |
| Validation | Vulkan validation and synchronisation validation on representative routes for every slice touching the GPU |
| Refactor tier | Byte-identical TAA-off captures on both opaque paths, plus one matched timing pair |
| Feature tier | `tools/m9/Run-FeatureAdmission.ps1 -RequireQuiet -WindowMonitor 'Generic PnP'`, five processes per side, native 4K Release |
| Timing protocol | Visible borderless window on the second monitor; probe `cpu.renderer.present` (about 0.05 ms) first; display state held constant; ask before covering a screen |
| Motion | `Run-MotionEvaluation.ps1` against 64-phase and shutter/aperture references; still and moving inspection; the owner cases and gate scene |
| Colour | `IridiumColorEval` HDR-first reports; JXR captures for the owner |
| Memory | Committed graph and persistent deltas per effect (LUT images, History, transients) |

## Risks, fallback and rollback

| Risk | Mitigation / fallback |
|---|---|
| The engine ACES 2 cannot meet the oracle tolerance everywhere (gamut-compression edge cases, version drift against the 2025.04.04 package) | Report per region. Pinned LUTs stay selectable (`--output-lut pinned`). Gate 1 decides. |
| The DXGI query fails or reports nonsense (some monitors report 0 or 10,000) | Clamp to a sane range; fall back to the ADR-0018 reference condition; the user override always wins |
| CPU bake too slow for interactive editing (2M ACES 2 evaluations) | GPU bake (D-C3b); keep the previous LUT bound until ready |
| Volume blending forces a rebake every frame | D-C5a separate grade LUT while blending |
| Motion blur or DoF too expensive at native 4K | Budget line by measurement (gate 3); off by default; optimisation ladder |
| File-size caps | New files per owner; watch the three files near the cap (K1, K7) |
| JXR not shown as HDR by the owner's viewer | PNG-PQ, then a harness capture viewer |
| Frozen identity broken by C1 matrix construction | Keep the FOV path bit-exact when no physical camera overrides it |

## Owner decisions (2026-12-14)

1. **The plan is approved,** including the proposed decisions above.
2. **ACES 2 source and licence: approved.** The engine-owned ACES 2 is written in C++
   from the Academy reference algorithm: the ACES 2.0 Output Transform documentation
   and the `aces-output` CTL reference, Academy licence, permissive with an
   attribution notice. OpenColorIO's C++ implementation (BSD-3-Clause) is a reading aid
   only. No library is linked. The notice joins bc7e's in the third-party notices.
3. **Measurement route: approved.** It keeps the pinned LUT (D-C3c).
4. **User control over every visual effect.** "Flexibility is king."
   - Every M9c setting that changes the image has an on/off switch and, where it is a
     matter of degree, a strength. They sit in the project defaults and, where the
     effect is per volume, in volumes. This covers physical exposure, DoF, motion
     blur, vignette, chromatic aberration, grain, flare, bloom, grading (volume
     weight) and dither.
   - Defaults are the most physically accurate choice, with one exception: **true
     camera settings** (aperture, shutter speed, ISO, focus) are **off by default**
     (`physical_enabled = false`). Despite their realism, they change the image in a
     major way that is mainly an artistic choice.
   - With the camera's physical settings off, exposure stays the project's (Auto by
     default), and DoF, shutter-driven motion blur and natural vignette are inactive.
   - Each slice's tests and the completion report check that every effect can be
     disabled and scaled, and that disabled means bit-identical to absent.

## Decision log

| Date | Decision | Evidence |
|---|---|---|
| 2026-12-14 | `m9c-camera-post` branched from `main` at `45992de` (PR #13 merged: ADR-0018 accepted, M9d defined). The local `main` was behind `origin/main` at session start and was updated. | `git log` |
| 2026-12-14 | Audit corrections K1–K11 recorded. They shape C3 (display query, no-drain LUT publication, persisted operator), C1 (new files for extraction and editor) and C8 (forward-Z depth). | Three read-only audits against `45992de` |
| 2026-12-14 | **Owner approved the plan** and questions 2–3. New rule: every visual effect is user-switchable with a strength; defaults are physically accurate, except that the camera's true settings are off by default (`physical_enabled = false`, with per-effect `drive_*` switches and strengths). | Owner, in the lead session |
| 2026-12-14 | **C0 started:** audit and baseline, no engine change. Reproduce the TAA-off frozen set on both opaque paths and the qualification sweep as M9c's reference. | — |
| 2026-12-14 | **C0 done** (build `0fe632e`):<ul><li>Debug and Release build; 127/127 tests each.</li><li>**Frozen set**, sync validation, 0 messages, 0 hazards:<ul><li>`m9c-c0-vis` (default, visibility) against `m7c-711d-vis`;</li><li>`m9c-c0-gb` (`--opaque-path gbuffer`) against `m7c-711d-default`;</li><li>22/24 byte-identical on each path;</li><li>F4-woit within its `woit-order` envelope against `m9-g8` (the 711d baselines' woit images were pruned).</li></ul></li><li>**Sweep** `m9c-c0-sweep`: 41/41 pass. Against `m7c-712-sweep`, 36 identical, and only T01–T05 differ (superseded). Against `m7c-af-sweep-t`, T01/T03/T04/T05 identical.</li><li>**Finding: T02 is not deterministic** (TAA on the moving, shadowed hetero scene).<ul><li>Three runs of one build give three hashes: about 7.5% of pixels, max abs 0.0091, RMSE 6.8e-5. Manual exposure varies too.</li><li>The TAA-off frozen F5-hetero capture is exact, so earlier-frame differences accumulate in TAA history.</li><li>The M7-AF comment "three runs byte-identical" dates from runs whose pins had overridden TAA.</li><li>Fix: new tolerance class `taa-motion-shadow` (max abs 0.02, RMSE 1.5e-4) on T02. The sweep comparer now reads `scene-resolved` captures as PFM (it looked for TGA).</li><li>Root cause unassigned (not M9c). M9c's motion evidence checks its own fixtures' determinism before scoring.</li></ul></li><li>**M9c references:** `out/m7r/captures/m9c-c0-vis` and `m9c-c0-gb` (images kept for envelope checks); sweep `m9c-c0-sweep`.</li><li>The `cpu.renderer.present` probe waits for the first timing run (owner asked before covering a screen).</li></ul> | `out/m7r/captures/m9c-c0-*`, `out/m7r/sweeps/m9c-c0-sweep`, `m9c-c0-t02-*` (pruned to summaries) |

| 2026-12-14 | **Lanes started:** L-aces2 (C++ ACES 2 against the pinned-LUT oracles) and L-colour (`ColorScience` and `IridiumColorEval`, baseline report of the pinned LUTs). Each runs in its own worktree from `7223982`; their files are disjoint from C1's. | Lane prompts |
| 2026-12-14 | **C1a accepted** (`45a95e7`).<ul><li>**Camera component:** `iridium.component.camera`, section `CAM1`, source/cooked v1, 23 fields.</li><li>**Design change from the plan:** no `exposure_mode` field. Physical exposure applies exactly when `physical_enabled`, `drive_exposure` and `exposure_influence > 0` all hold; otherwise the project exposure is used. A separate mode would duplicate those switches.</li><li>**Field tables:** `ComponentFieldTable` (runtime), `ComponentFieldJson` with `FieldTableComponentAdapter<T>` (authoring) and `appendComponentFieldProperties` (editor) generate the registry properties, source codec, cooked encoding, validation and inspector from one declaration. Wrong JSON types are errors, not silent defaults. Volumes and effect components (C1c) reuse it.</li><li>**`PhysicalCamera.h`:** vertical FOV, EV100, and the D-C1b multiplier 1.44·2^−EV100. A test proves Auto/Physical equivalence at the metered EV for 0.01–50,000 nits.</li><li>**Contract supersession** `m9c_c1Supersession` in the M4 and M5 fixture contracts: manifest hash, cook key and artifact (+120/128 bytes for the new section). It is amended in place when C1c adds components.</li><li>**Tests:** `CameraComponentTests` covers the field table, domains, round trip and deterministic cook, and the physical math. Release and Debug 128/128.</li><li>No renderer reads the camera yet; the frozen-set check runs at C1d, the first slice that can change pixels.</li></ul> | `tests/scene/CameraComponentTests.cpp` |

| 2026-12-14 | **L-aces2 merged** (`c335c41`, merge `2a7ee8c`): `src/renderer/color/Aces2.*`, `Aces2Tests`, and `IridiumAces2Oracle`.<ul><li>**Oracle, re-run by the lead from the main checkout.** Every node of both pinned LUTs, encoded error:<ul><li>SDR: max 7.1e-6, p99 6.7e-6, mean 5.3e-6;</li><li>HDR PQ: max 6.7e-5, p99 6.0e-8, mean 7.5e-9;</li><li>tolerances 1.96e-3 and 9.8e-4, so both pass by more than 10x;</li><li>no region is worse: neutral axis, beyond the input clamp (HDR bit-exact), gamut boundary, inside gamut.</li></ul>The residuals are OCIO's fast-pow in its display encoders, not the ACES 2 maths.</li><li>**Matched precision choices:** float32 throughout; OCIO's table construction (360+2 hue entries, reach, cusp and upper-hull-gamma searches); the interval-normalised hue weight; the moncurve sRGB form (the oracle's, not IEC); sign-mirrored PQ (4,624 negative-blue HDR nodes).</li><li>**Interface:** `Aces2DisplayParameters` (peak 1–10,000 nits, limiting and encoding primaries, D60 sim, linear scale); an immutable, thread-safe `Aces2OutputTransform` (tables shared on copy); `evaluate` gives display-linear with 1.0 = 100 nits.</li><li>**Cost** (Release, one thread): 305–456 ns per node; one 128³ LUT in 0.77 s (SDR) or 0.96 s (HDR); construction 3.5 ms. A task-system bake should take about 0.05–0.1 s (to be measured in C3's bake job, D-C3b).</li><li>**Other peaks and gamuts** have no oracle. They are sanity-tested: finite, monotonic, neutral, bounded by peak, mid grey and white rising with peak, hostile inputs, determinism and threads.</li><li>`THIRD_PARTY_NOTICES.md` created: the ACES licence verbatim (owner-approved), an OpenColorIO acknowledgement (reading aid and LUT baker; no code copied or linked), and the pending bc7e/ImGui entries for M14.</li><li>Release 129/129.</li></ul> | `out/m9c/aces2_oracle_report.json` (prune on C3 acceptance) |

| 2026-12-14 | **L-colour merged** (`0787eca`, merge `a1cbfab`).<ul><li>**`ColorScience`** (double precision): primaries and white matrices, Bradford/CAT02, CIELAB and ΔE 2000, ICtCp and ΔE ITP, OKLab/OKLCh, ACEScct/ACEScc, HLG. Tested against:<ul><li>Sharma et al. 2005 (all 34 pairs);</li><li>the S-2014-004 AP0/AP1 matrices;</li><li>Lindbloom's Bradford matrix;</li><li>colour-science ICtCp vectors;</li><li>Ottosson's OKLab table.</li></ul></li><li>**`IridiumColorEval`** (tools-side `EvalOperator` interface) implements measurements a–e and the plumbing for f. Lead re-run: `report.json` is byte-identical to the lane's.</li><li>**Baseline, pinned ACES 2:**<ul><li>chart grey-anchored ΔE ITP mean 16.0 (HDR), ΔE 2000 2.40 (SDR);</li><li>luminance-matched ΔE ITP 6.49 / ΔE 2000 1.66;</li><li>displayed diffuse white 100.5 nits (HDR) and 44 nits (SDR), against reference whites of 203 / 100;</li><li>saturated patches +12–24% chroma;</li><li>hue drift at full AP1 saturation up to 12° (ICtCp);</li><li>neutral axis exact;</li><li>HDR/SDR agreement mean ΔE ITP 24.5 (ACES 2's SDR and HDR tone scales are not proportional by design).</li></ul></li><li>**Finding: four exactly-black nodes in the pinned SDR LUT** at extreme green inputs (about +9.5 stops; for example ACEScg (83, 169, 83)), next to neighbours near 1.0. An exposure ramp in the output pass dips to black there. L-aces2 reproduces every node to 7e-6, so the engine ACES 2 gives the same output: an edge case of the transform as implemented (OCIO and ours), not a bake corruption. **C3 work item:** the engine bake must not produce non-finite or collapsed outputs; investigate the cause and define a fallback before gate 1.</li><li>**Also:** 4,623 HDR nodes hold negative PQ codes (output just outside Rec.2020). The sampler clamps after interpolation, so neighbours are pulled down; C3's LUT-precision study covers it.</li><li>**Decision (lead; the owner may revise at gate 2):** operator comparisons headline the **grey-anchored** and **luminance-matched** chart metrics. Absolute ΔE stays reported, but it mostly measures where an operator places diffuse white, which is a tone-scale choice the breakdown discusses separately.</li><li>JMh hue (from `Aces2`) and section f's direct comparisons join in C3. Release 130/130.</li></ul> | `out/m9c/color/baseline-pinned-main/` |

| 2026-12-14 | **C1c accepted** (post-process volumes, first effect components).<ul><li>**Components** (field tables, v1): `post_process_volume` (`PPV1`: shape Global/Box/Sphere, box half extents, sphere radius, blend distance, blend weight, priority), `post_exposure` (`PEX1`: compensation, EV100 limits, speeds, percentiles, centre weight) and `post_bloom` (`PBL1`: intensity, radius, threshold and knee, tint), each with override switches. The `m9c_c1` supersession is amended (manifest `9a067cca…`).</li><li>**Resolve:** `PostProcessResolver` (`src/extraction/PostProcessResolve.*`), called by the orchestrator once per scene view at the camera position.<ul><li>Ascending priority, ties by UUID then entity index.</li><li>The camera's own effect components apply last at weight 1 (the active camera arrives in C1b).</li><li>The result is the affine `PostProcessOverrides` in `RenderFrame::post` (see the design section).</li></ul></li><li>**Graph-shaping settings** (exposure mode, bloom on/off and levels) stay project-level by design.</li><li>**Fix found by the tests:** the editor registry accepts ranges on scalars only, so vec3 fields no longer pass their table range to the inspector (validation on load and cook still applies it).</li><li>**Tests:** `PostProcessResolveTests` covers identity bit-exactness, box/sphere/global weights with rigid frames, priority order and partial overrides, determinism across creation order, and camera effects last. Release and Debug 131/131.</li><li>**Refactor tier:** frozen `m9c-c1c-vis` and `m9c-c1c-gb` (sync validation) are byte-identical to `m9c-c0-*` except F4-woit (within its class), with 0 messages and 0 hazards.</li><li>**Timing pair deferred** to the end of C1, as one pair for C1a–C1d, because it needs the second monitor (owner asked first). The no-volume path costs one empty pool lookup and two struct copies per frame.</li></ul> | `out/m7r/captures/m9c-c1c-*` |

| 2026-12-14 | **C1b accepted: active camera and view-through.** Frozen `m9c-c1b-vis` and `m9c-c1b-gb` (sync validation) byte-identical to `m9c-c0-*` (F4-woit within class), 0 messages and 0 hazards; Release and Debug 132/132.<ul><li>**`selectActiveCamera`** (`src/extraction/ViewCameraResolve.*`): the enabled, valid camera with the highest priority; ties go to the lowest UUID, then saved before unsaved, then entity index.</li><li>**`renderCameraFromEntity`:** the rigid world frame (scale ignored), looking down local −Z with +Y up; vertical FOV from sensor height and focal length; the component's clip planes.</li><li>**Viewport toolbar "Camera:"** offers Editor camera or Active scene camera. The choice travels in `EditorViewState::viewThroughSceneCamera` and is never set for the asset preview. Without a scene camera the view falls back to the free camera.</li><li>**The orchestrator builds one `RenderCamera`** and gives it to extraction, the editor build (picking, gizmos and grid match what is shown) and the volume resolver (position, plus the camera's own effects when viewing through it).</li><li>**A change of view source advances a revision** added to the view-history reset revision, so TAA never blends two views; exposure survives (`SurviveCut`). The free camera keeps its own place while you view through a scene camera.</li><li>**Moved to C1d:** the free camera's lens and physical block (with physical exposure, its first consumer). The free camera keeps its exact 45° FOV path, so the frozen route is unchanged.</li><li>**Tests:** `ViewCameraResolveTests` covers selection (priority, UUID ties, disabled and invalid), the rotated and scaled view frame, FOV, and a degenerate transform.</li></ul> | `tests/renderer/ViewCameraResolveTests.cpp` |

| 2026-12-14 | **C1d accepted: physical-camera exposure.** Frozen `m9c-c1d-vis` and `m9c-c1d-gb` (sync validation) byte-identical to `m9c-c0-*` (F4-woit within class), 0 messages and 0 hazards. Release 132/132; Debug 131/132 with `TaskSystemTests` failing once under `-j 8` and passing 3/3 alone (the known load-sensitive flake, recurring).<ul><li>**Inputs:** the view camera (the active scene camera when viewing through it, else the editor camera's lens block) supplies `PhysicalExposureInputs {active, EV100, influence}`. It is active only when the camera is enabled, `physical_enabled`, `drive_exposure` and influence > 0 (all off by default). The inputs reach `RenderFrame::physicalExposure`; the asset preview is always inactive.</li><li>**Auto mode** (`exposure_adapt.comp`): the luminance mapped to middle grey blends in log2 from the adapted luminance toward the camera's, `L = 0.125·2^EV100` photometric (scene: EV100 − `Ev100Offset`), by the influence. Compensation still applies. Only the output multiplier changes; the adapted state keeps adapting, so lowering the influence later is seamless. The push block grows 64 → 80 B.</li><li>**Manual mode** (`VulkanExposureFeature::blendManualExposure`): the manual EV blends toward log2(0.18) − log2 L_scene(EV100). Output, TAA pre-exposure and bloom's threshold all see the blended value.</li><li>**Live output bound** widened from ±16 to ±32 EV: night (EV100 −6) needs about +20 in scene units.</li><li>**Editor:** the viewport toolbar gets "Lens..." for the editor camera's true settings (Use camera settings, aperture, shutter as 1/s, ISO, drive exposure, influence, live EV100 readout), off by default and kept for the session. Scene cameras use the Inspector (generic field-table drawer).</li><li>**Qualification:** `--qualification-physical-camera F,T,ISO,INFLUENCE` (harness → `AppFrameRequests::freeCameraLens`; observer contract, not a core interface). CLI parity is now 116 flags, 54 qualification.</li><li>**Evidence** (F1, 3,840×2,160, final SDR; Auto meters EV100 11.6797, multiplier 4.38961):<ul><li>influence 0 is byte-identical to plain Auto;</li><li>influence 1 at the metered EV (f/5.728, 1/100, ISO 100) gives multiplier 4.38957 (EV typed to 4 decimals), and the image differs from Auto by one code on 141 of 8.3 M pixels;</li><li>**Manual and Auto with the same physical camera are byte-identical**;</li><li>a camera 2 EV darker at influence 0.5 gives 2.1948, exactly one stop under Auto.</li></ul></li><li>**Tests:** `ViewCameraResolveTests` covers the physical switches (off by default, drive, influence 0, disabled).</li></ul> | `out/m7r/captures/m9c-c1d-*` |

| 2026-12-14 | **C1 timing pair (refactor tier):** A = `7223982` (pre-C1; baseline worktree `C:/ir-base-c1`), B = `a85f75f` (C1a–C1d); A,B,B,A; 500 + 10,000 frames; native 4K Release; visible borderless window on the second monitor (`cpu.renderer.present` probe 0.047 ms).<ul><li>**GPU median (mean of 2), A → B:**<ul><li>T-F1-all 0.7967 → 0.8029 (A runs 0.7901 / 0.8032: the known bimodal route; B equals A's second run);</li><li>T-F7-stack 1.6241 → 1.6249;</li><li>T-F5-hetero 0.9508 → 0.9526;</li><li>T-F6-probecap 1.1569 → 1.1658.</li></ul></li><li>**Non-wait CPU, A → B:** F1 0.3268 → 0.3253, F7 1.5023 → 1.4988, F5 0.3034 → 0.2986, F6 0.3835 → 0.3952 (A spread 0.368–0.399).</li><li>**Per-pass GPU** (512 sampled frames per run): every pass moves by a few µs, mixed in sign, including passes whose code is unchanged (deferred lighting, visibility resolve). F6's sampled `gpu.frame` is −0.004 ms. On the pinned route C1 adds no GPU work: no volumes, physical exposure inactive, and no exposure passes under Manual.</li><li>Steady allocations 0 on every run. **No regression beyond noise; C1a–C1d pass the refactor tier.**</li></ul> | `out/m7r/timing/m9c-c1-pair` |

| 2026-12-14 | **C1e accepted: editor gizmos and the camera Inspector** (editor-only; no runtime cost). Frozen `m9c-c1e-vis` and `m9c-c1e-gb` (sync validation) byte-identical to `m9c-c0-*` (F4-woit within class), 0 messages and 0 hazards; Release and Debug 133/133. File sizes: `ViewPortPanel.cpp` 997 (was 1,029), `InspectorPanel.cpp` 2,372, `VulkanVertexBackend.cpp` 2,013, `RenderExtractor.cpp` 2,432.<ul><li>**Camera gizmo** (owner request), for every camera entity:<ul><li>a frustum body pointing where the camera looks, sized from the vertical FOV and the viewport's render aspect, so a long lens is narrow and a wide lens is wide;</li><li>an up marker, and the aperture shape on the lens face (blade count, curvature and rotation, growing with smaller f-numbers);</li><li>for the active and selected cameras, the near plane and the view frustum to the far plane (capped at 30 m);</li><li>with the true settings on, the focus plane and the thin-lens in-focus range (CoC = sensor diagonal / 1500, gizmo only).</li></ul>The active camera is orange, the selected one thicker, and disabled cameras grey. The camera being viewed through is not drawn.</li><li>**Volume gizmo** (selected volume): its box or sphere, plus a fainter blend shell at the blend distance; none for Global.</li><li>**Code:**<ul><li>`CameraGizmoGeometry` (pure, tested) and `ViewportSceneGizmos`;</li><li>the shared `ViewportGizmoDraw.h` (projection, line, ring and box helpers moved out of `ViewPortPanel.cpp`);</li><li>the orchestrator passes the active and viewed camera entities through `EditorBuildInputs`.</li></ul></li><li>**Camera Inspector section** (`InspectorCameraDrawer.cpp`, an `InspectorPanel` member kept out of the near-cap `InspectorPanel.cpp`):<ul><li>Lens: focal length, sensor presets and size, a FOV readout, clip planes;</li><li>Camera settings: "Use camera settings" first, the rest greyed out while it is off; f/ and 1/s formats; EV100 and in-focus-range readouts;</li><li>What the camera settings drive: a switch and strength for exposure, DoF, motion blur and vignette (the latter three say when they take effect).</li></ul>One undoable transaction covers the selection. Only the fields actually changed reach the other selected cameras (`copyChangedComponentFields`), and equality is field-wise (`componentFieldsEqual`), never padding. Volume and effect components keep the generic drawer: each override switch sits beside its value.</li><li>**Tests:** `CameraGizmoGeometryTests` covers thin-lens limits against hand values (50 mm f/2.8 at 5 m: 4.311–5.952 m), hyperfocal → infinity, aperture radius at vertex, edge and curvature, and the frustum following lens, aspect and far cap. `CameraComponentTests` adds multi-select field edits. The drawer registry has 8 drawers.</li><li>**Not yet seen by eye:** the gizmos and the drawer are ImGui overlays, not in captures. They join the owner's C1 eye check.</li></ul> | `tests/editor/CameraGizmoGeometryTests.cpp` |

| 2026-12-14 | **C2 (rest) started.**<ul><li>**Lanes:** L-hdrshot (JPEG XR scRGB through WIC and 16-bit PNG Rec.2020 PQ with cICP/mDCV/cLLI, `--capture-format`) and L-colorfix (engine-authored `color_chart`, `color_ramps` and `color_bright_room` fixtures, and `Run-ColorCaptures.ps1`), each in its own worktree from `1236f74`.</li><li>**`IridiumColorVerify`** (`tools/color/ColorVerifyCapture.cpp`, lead): the GPU-equals-CPU check. It applies exposure and the pinned LUT through the CPU tetrahedral sampler (the shader's twin) to a frame's scene-linear capture, encodes as `output.frag` does (SDR code; HDR10 Rec.2020 nits or scRGB Rec.709 nits, clamped at peak, over paper white), and compares with the final capture.</li><li>**First result** (frozen F1 pair `m9c-c0-vis`, SDR, EV 0): mean 0.17 code, p99 0.34, max 0.60, **0 channels over one code** in 8.3 M pixels. The residual is 8-bit quantisation.</li><li>The engine fixture method needs no hand-computed expectations: any static frame with bloom, TAA and overlays off is a valid pair.</li></ul> | `tools/color/ColorVerifyCapture.cpp` |

| 2026-12-14 | **L-colorfix merged** (`848eb7c`, merge `91a2289`): `tools/m9c/Generate-ColorAssets.py` (deterministic, with `--check`), `assets/benchmarks/m9c/` (three glTF fixtures with sidecars and `color-manifest.v1.json`), `Cook-ColorModels.ps1`, `M9cColorFixtures.ps1` and `Run-ColorCaptures.ps1`.<ul><li>**Emissive convention:** scene-linear ACEScg = `linearSrgbToAcesCg(emissiveFactor × emissiveStrength)` (factor in [0,1]; ADR-0007's 1e-4 scale applies to lights only). All fixtures are unlit (base colour 0, no lights, black environment).</li><li>**`CF-chart`** (EV +3): the 24 ColorChecker patches (the same Lab D50 data and Bradford adaptation as `ColorEval`), plus white 100% and an exact 18% grey. Neutral 5 is 0.18 after exposure. Only cyan clips to Rec.709 (flagged).</li><li>**`CF-ramps`** (EV +3): neutral plus 12 hues at Rec.709 saturation 1 and 0.5, from −8 to +12 stops.</li><li>**`CF-bright-room`** (EV +1): 88% of pixels at or above 2× diffuse white; HDR10 mean 296 nits, above the AW3225QF's 277-nit MaxFALL.</li><li>**Lane checks:** patch placement exact, scene-linear within 0.084% (ramps 0.67% only in half-float subnormals at −8 stops), byte-identical with validation and on `--opaque-path gbuffer`, 0 validation messages.</li><li>**Lead `IridiumColorVerify` on all fixtures and transports** (GPU output against the CPU operator):<ul><li>SDR max 0.52–0.58 code, 0 channels over one code;</li><li>HDR10 max relative 0.079–0.094%, 0 over two FP16 steps;</li><li>scRGB max 0.086–0.092% on chart and room.</li></ul>**Ramps in scRGB:** 46,080 channels exceed two FP16 steps, max 0.39% relative. All are near-zero R/G channels of saturated blue patches after the Rec.2020 → Rec.709 conversion (cancellation, about 4e-6 of paper white absolute, roughly 0.001 nits); the same pixels in HDR10 are within 0.09%. **The GPU output pass equals the CPU operator on every fixture.**</li></ul> | `out/m9c/verify-*.json` |

| 2026-12-14 | **L-hdrshot merged** (`40275bf`, merge `bfe2600`): `src/capture/HdrImageWriters.*`, `--capture-format pfm,jxr,png-pq`.<ul><li>**JPEG XR:** scRGB FP16 (1.0 = 80 nits, linear Rec.709, negatives kept), lossless through WIC (`windowscodecs` and `ole32` linked privately, Windows only).</li><li>**PNG:** 16-bit Rec.2020 PQ with cICP 9/16/0/1, mDCV (P3-D65, peak) and cLLI (MaxCLL/MaxFALL from the image), from an in-repo stored-deflate encoder.</li><li>**Both deterministic.** The PFM stays the hashed primary image and the extra files are listed under `additional_images` in the sidecar (absent by default), so every existing hash and sidecar contract is unchanged.</li><li>**Error or skip:** requesting jxr or png-pq without a `final-output` capture, or with `--output-transport sdr`, is a startup error. If the transport resolves to SDR at run time (Auto, or HDR unavailable), each requested file is recorded as `skipped` with its reason.</li><li>**Tests** (`HdrImageWritersTests`, 8):<ul><li>half-float round trip;</li><li>metadata parsing;</li><li>scRGB/HDR10 agreement;</li><li>PNG structure checked by an independent parser (CRC, Adler-32, stored blocks), read back by stb exactly;</li><li>JPEG XR WIC round trip;</li><li>determinism;</li><li>artifact integration (PFM hash identical with and without extras).</li></ul></li><li>**Lane end-to-end:** F1 and F6 (Belfast HDRI, product route), scRGB against HDR10. The JPEG XR decodes exactly to the PFM-derived values, and the PNG codes match exactly. Transport agreement is within the renderer's own FP16 target precision (F6: 0.33 nits at about 720).</li><li>**Follow-ups:** mDCV primaries are fixed at P3-D65, and C3's display-parameterised limiting gamut must feed them. The editor "Save HDR screenshot" command moves to C3.</li></ul> | Lane report |

| 2026-12-14 | **C2 integrated** (`bfe2600`).<ul><li>Release and Debug 134/134. Frozen `m9c-c2-vis` and `m9c-c2-gb` (sync validation) byte-identical to `m9c-c0-*` (F4-woit within class), 0 messages and 0 hazards: the capture changes kept every existing hash.</li><li>Colour fixtures cooked in the main checkout (`out/m9c/ddc`).</li><li>HDR10 screenshots of the three colour scenes (`out/m9c/color-captures/m9c-c2-hdrshots`) and the lane's F6 Belfast-HDRI car, copied under short names to `out/m9c/hdr-screenshots/` for the owner's viewing check (JPEG XR in Windows Photos with HDR on; the PQ PNG in Chrome or Edge).</li><li>**Pending: the owner's viewing check.**</li></ul> | `out/m9c/hdr-screenshots/` |

| 2026-12-14 | **Owner viewing check (C2):** the JPEG XR car looked darker than the live engine.<ul><li>**Cause, confirmed in the sidecar:** capture runs never read `project.settings.json` (by design, so measurement routes stay pinned), so the capture used display exposure 0 EV against the owner's live +1.024 EV. Paper white 203 and peak 1000 matched.</li><li>The owner found the live view at about +0.2 EV looks like the 0 EV capture; the remaining ~0.2 EV is within eyeball comparison (Windows Photos and display state).</li><li>**Re-captured** at +1.024 (`out/m7r/captures/m9c-c2-car-ev1024`, `car-belfast-hdri-ev1.024.jxr`/`.png`): MaxCLL 805 nits against 719 at 0 EV; ACES 2 rolls off near the 1000-nit peak.</li><li>**Consequence:** screenshots meant for viewing must use the live settings. The editor "Save HDR screenshot" command captures exactly what is displayed, and moves to the first part of C3.</li><li>Harness captures for viewing pass the owner's display settings explicitly (`--exposure-ev`, `--paper-white-nits`, `--peak-nits`).</li></ul> | `out/m9c/hdr-screenshots/car-belfast-hdri-ev1.024.*` |

| 2026-12-14 | **C2 accepted.**<ul><li>**Owner check:** the +1.024 EV JPEG XR car in Windows Photos matches the live engine on the AW3225QF. The capture → file → viewer → display chain is faithful, so HDR captures are valid evidence for gates 1 and 2.</li><li>**C2 delivered:** `ColorScience`, `IridiumColorEval` (baseline of the pinned ACES 2), `IridiumColorVerify` (GPU output equals the CPU operator on every fixture and transport), the engine colour fixtures, and the JPEG XR and PQ PNG screenshot writers.</li><li>**Moved to C3:** the editor "Save HDR screenshot" command, pinned colour regression tests (`ColorEvaluationTests`), and section f's direct-versus-LUT comparisons.</li><li>`out/m9c/hdr-screenshots/` is kept as the "before" set for gate 1.</li></ul> | Owner, in the lead session |

| 2026-12-14 | **C3 started.** Lane L-shot (the editor "Save HDR screenshot" command; a product feature using a second final-capture consumer, readback on request only) runs beside the colour core.<ul><li>**Black SDR nodes, root cause:** at those inputs the tone scale lands exactly on the peak (J = 100.000 = limitJMax) with a trace of colourfulness (M = 0.08). `gamutCompress` skipped only J *above* the peak, so J *equal* to it ran the compression, whose zero-length direction solves 0/0. The NaN is sanitised to black. OCIO 2.4.2 does the same, so the Academy-pinned LUT stores it. One ulp either side the output is about white (0.997 at 0.84×, 1.0 at 1.19×).</li><li>**Fix:** `j >= limitJMax` returns M = 0, the limit both sides approach (the limiting gamut has zero colourfulness at the peak). All four nodes are now white.</li><li>**Oracle tooling:** `IridiumAces2Oracle` and `Aces2Tests` list "reference singularities" (oracle exact black for an input above 1) separately, assert the engine resolves them to white, and exclude them from the tolerance statistics. The SDR oracle passes again (max 7.1e-6 over the other 2,097,148 nodes); HDR is unchanged.</li><li>**New test:** a 64³ shaper lattice at peaks 100–4,000 nits, SDR and HDR parameter sets: no bright input collapses to black, and every output is finite.</li><li>`IridiumAces2Probe` (diagnostic tool) evaluates nodes and exposure lines.</li></ul> | `tools/color/Aces2Probe.cpp`, `tests/renderer/Aces2Tests.cpp` |

| 2026-12-14 | **C3 core: display-fitted ACES 2 LUT, no frame drain.** Verified: Release 135/135, Debug 134/135 with `TaskSystemTests` failing once under `-j 8` (the known flake; passes alone). V14 transport-switch (sync validation) passes with 0 messages in pinned mode and in generated mode with the display peak: background bakes published between frames, with no stall (SDR 50 ms, HDR 175 ms, SDR 221 ms, from request to publication). Frozen `m9c-c3b-vis` and `m9c-c3b-gb` (pinned route, sync validation) byte-identical to `m9c-c0-*`, 0 messages and 0 hazards. **The display query reported a 460-nit peak** during the run (OLED pixel-cleaning; possibly HDR 400 True Black mode or the second monitor); the device logging below resolves it.<ul><li>**No-drain publication (K4):** `VulkanOutputFeature::setLut` no longer rebuilds every slot's descriptor sets, which freed and rewrote sets of frames in flight and forced `waitForAllFrames`. A LUT generation counter now has each frame slot rewrite only its own LUT binding (`setSceneView(…, 1)`) when it next records; its previous use has completed by then. `VulkanVertexBackend::setOutputTransformLut` drops `waitForAllFrames` and the virtual-shadow collection that followed it, and the old LUT is freed through the deletion queue (destroyed after its last frame).</li><li>**`OutputLutService`** (`src/app`): Pinned loads the Academy files synchronously (as before). Generated builds `Aces2OutputTransform` for the request (SDR: 100-nit Rec.709 sRGB; HDR: peak, limiting gamut (P3-D65 now), Rec.2100 PQ) and bakes the 128³ shaper LUT on Background task-system workers, one y-slice per task, off the frame.<ul><li>A newer generated request queues behind the bake and supersedes it; a pinned request discards a bake in flight.</li><li>The orchestrator requests at every frame boundary (equal requests return at once) and publishes a finished bake there. Only the first LUT at startup or a transport-class change waits for its bake.</li></ul></li><li>**Display peak (K2):** `Platform::queryDisplayCapabilities` (DXGI `IDXGIOutput6::GetDesc1` for the window's monitor: max, min and full-frame luminance, primaries, HDR state), refreshed at startup and on swapchain recreation. `--display-peak-source setting|display`: Display uses the monitor's peak when it is in [100, 10,000] nits, else the setting. The effective peak feeds the LUT and the output's safety clamp and HDR metadata.</li><li>**CLI:** `--output-lut pinned|generated` (default pinned until gate 1). The measurement route pins `--output-lut pinned` (`Get-M7RRouteArgs`, D-C3c). CLI parity is now 119 flags, 45 renderer.</li><li>**Tests:** `OutputLutServiceTests`: the generated bake reproduces both pinned LUTs in the same tiled layout (HDR max 6.7e-5; SDR max 1.5e-5 apart from the 4 resolved singularities), plus request superseding. The orchestrator logs each publication (`Output LUT: …`).</li></ul> | `src/app/OutputLutService.*`, `src/platform/DisplayCapabilities.*` |

| 2026-12-14 | **Display query on the reference machine:** `DISPLAY1` (AW3225QF) reports HDR on, 10 bits, **peak 460 nits, full frame 240, min 0.0001**, and primaries slightly wider than P3 (red 0.686/0.305, green 0.241/0.713, blue 0.145/0.058). 460 nits is the monitor's report in its HDR 400 True Black mode (HDR Peak 1000 reports about 1000; ADR-0018 records the EDID's 993). The monitor states its limits per mode, which is why the transform is fitted to the live display. The owner's choice of mode for gate 1 is pending. |  `out/m7r/sweeps/m9c-c3-display-probe` |
| 2026-12-14 | **L-shot merged** (`c1177e1`): the editor "Save HDR Screenshot" (File menu, **F9**, viewport "Screenshot" button) saves exactly the scene viewport's output (pre-UI) with the live exposure, paper white, peak, transport and operator.<ul><li>**Output:** JPEG XR and PQ PNG in HDR, an sRGB PNG in SDR, and a JSON sidecar, written to `out/screenshots/`.</li><li>**Backend:** `VulkanScreenshotFeature` reads the output in `final-capture-hook` through a new `VulkanFinalOutputReader` (a wanted check plus a record callback). The readback buffer is allocated only on request and read when the slot retires (no drain); conversion and writing run on a Background task.</li><li>**Interfaces:** `IRenderBackend::requestOutputScreenshot`, `takeOutputScreenshot` and `releaseOutputScreenshot` (defaults report unsupported), and `src/rhi/OutputScreenshot.h`. `iridium_app` now links `iridium_capture` for the writers. Harness option `--qualification-output-screenshot FRAME`.</li><li>**Evidence:**<ul><li>device test in SDR, scRGB and HDR10 (sync validation, 0 messages): pixels byte-equal to the qualification final-output capture of the same frame;</li><li>harness F1 4K: screenshot JPEG XR and PNG byte-identical to the `--capture-format` files, SDR PNG exact to the TGA;</li><li>steady allocations 0 with and without a screenshot;</li><li>frozen set unchanged.</li></ul></li><li>**Merged with the C3 core:** CLI parity 120 flags (45 renderer, 56 qualification). Release and Debug 136/136.</li><li>**Follow-up candidate:** an option to hide the grid and selection outline in screenshots (they are part of the viewport output).</li></ul> | Lane report |

| 2026-12-14 | **Gate-1 captures** (`out/m9c/gate1/`, HDR10, JPEG XR and PQ PNG): car (F6 product route, +1.024 EV) and the three colour fixtures, each **today** (Academy table, peak 1000), **fitted-460** (engine ACES 2 at the owner's True Black 400 peak) and **fitted-1000**.<ul><li>**MaxCLL / MaxFALL (nits):**<ul><li>car 805 / 47 → 408 / 40 at 460;</li><li>chart 100 / 17 → 82 / 15;</li><li>ramps 1000 / 277 → 460 / 141;</li><li>bright room 705 / 299 → 376 / 199.</li></ul>fitted-1000 equals today (the engine reproduces the Academy 1000-nit LUT). Bakes took 62–63 ms.</li><li>**Observation for the gate:** ACES 2 lowers mid-tones and diffuse white as the peak falls (white patch 100 → 82 nits at 460). "Scene reference white" (ADR-0018 decision 2) is not an ACES 2 parameter; how to honour it is a gate-1 question.</li></ul> | `out/m9c/gate1/` |

| 2026-12-14 | **L-precision merged** (`e21fe8f`). Verified after the owner's relocation: Release and Debug 137/137, oracle unchanged (SDR 7.1e-6, HDR 6.7e-5), frozen `m9c-c3d-vis` and `m9c-c3d-gb` byte-identical (0 messages, 0 hazards), and `IridiumColorEval` regenerated in the main checkout (`out/m9c/color/engine-aces2-main`) with the lane's numbers.<ul><li>**Engine ACES 2 scores** (`out/m9c/color/engine-aces2`):<ul><li>engine LUT equals pinned on every metric except the 4 resolved SDR nodes;</li><li>JMh hue holds exactly below saturation 0.75;</li><li>grey 0.18 → 14.5 nits (1000), 13.0 (460), 10.0 (SDR);</li><li>chart white → 100.5 / 82.4 / 44.2 nits.</li></ul></li><li>**LUT precision:**<ul><li>128³ visible error: HDR 1000 dense p99.9 2.1 ΔE ITP, 0.5% of samples over 1, worst fixture 1.54; SDR is already invisible.</li><li>Errors are on near-AP1-edge saturated colours: yellow near the peak, blue-violet and red at the boundary.</li><li>**Recommendation:** a 192³ RGBA16F 3D LUT with the shaper top fitted to the input clamp (+23 MB; visible error down about 5×; all fixtures under 1). Interim: fit the shaper top on 128³ (zero cost).</li><li>Direct evaluation is estimated at 0.2–0.4 ms at 4K and blocks grade folding; not recommended.</li></ul></li><li>**Finding:** the reference transform has a hue-region discontinuity (`remapM` returns m uncompressed when gamutM/reachM ≥ 1; blue-violet, 9–20 PQ codes). It is Academy/OCIO behaviour. Keep it or smooth it: a gate-1 question.</li><li>`ColorEvaluationTests` pins neutral axis, grey/white placement, monotonic ramps and 128³ precision bounds.</li></ul> | Lane report |

| 2026-12-14 | **Owner gate 1 reached.** Report: `docs/milestones/M9c-gate1-report.md`.<ul><li>Oracle agreement.</li><li>HDR captures today / fitted-460 / fitted-1000 (`out/m9c/gate1/`).</li><li>Engine colour scores.</li><li>LUT precision.</li><li>Four decisions for the owner: default transform, LUT precision, the reference's blue-violet edge, scene reference white.</li></ul>The Kamvas is away (machine relocated): timing runs wait for it or for the owner's OK to use the OLED. | Gate report |

| 2026-12-14 | **Owner gate 1 decisions** (all four recommendations approved):<ol><li>**Default HDR output:** ACES 2 fitted to the display, peak from the display. The measurement route keeps the Academy table.</li><li>**LUT precision:** 192³ RGBA16F 3D LUT with the fitted shaper. Timing admission waits for the Kamvas or the owner's OK to use the OLED.</li><li>**Blue-violet edge:** smoothed by default, with an "ACES 2 reference-exact" switch.</li><li>**Scene reference white:** ACES 2 kept as defined; Iridium Neutral (C4) gets the explicit reference-white input.</li></ol>**Owner test of "peak from display":** the engine reported 460 nits in both Peak 1000 and True Black 400. | Owner |
| 2026-12-14 | **Display-peak finding.** Monitors do not tell the PC their OSD HDR mode.<ul><li>The AW3225QF has one EDID per input, not per mode: **DisplayPort 993.5 nits** (frame avg 277, min 0.00061), HDMI 426.9.</li><li>Windows/DXGI reports **460.4** from the associated vendor profile `Alienware_AW3225QF_HDR True Black 400.icm` (MHC2 max 460.4, min 0.0002), whatever the OSD mode. The owner's Windows HDR Calibration profiles (710, 1780, 1830, 1000) are not the active ones.</li><li>**Design, owner-approved:** three peak sources, `setting`, `windows` (default: DXGI, i.e. the colour profile or else the EDID) and `edid` (`DisplayConfig` maps the window's display to its monitor device path, and the EDID's CTA-861.3 HDR block is read from its Enum registry key). Implausible values fall back to the setting; the C3-draft value "display" loads as `windows`.</li><li>**Project Settings:** a three-way "Peak from", plus one-click presets "True Black 400 (Windows value)" and "Peak 1000 (EDID value)", each showing its live number. The status line shows both reports. Interactive runs re-query every 2 s when the source is not Setting. M9d's calibration screen is the long-term per-mode answer.</li><li>**Verified on the owner's machine** (HDR, generated LUT): windows → 460, edid → 993, setting → 750 (each about 0.2 s bake, no stall).</li><li>**Tests:** `DisplayCapabilitiesTests` (synthetic EDIDs: a real EDID carries a serial number). Release 138/138.</li></ul> | `out/m7r/sweeps/m9c-c3-peak-*` |

| 2026-12-14 | **Gate-1 decisions implemented (1, 3, 4).**<ul><li>**Defaults:** `--output-lut generated`, `--display-peak-source windows`, `--aces2-gamut-edge smooth` (Project Settings: "ACES 2 Academy-exact gamut edge" checkbox; `display.aces2_gamut_edge`). The measurement route pins `--output-lut pinned` and `--display-peak-source setting`, so measurement does not depend on the attached monitor.</li><li>**Gamut edge:** `Aces2DisplayParameters::academyExactGamutEdge` (default false). `remapM` returns `min(m, gamutM)` instead of m uncompressed when gamutM/reachM ≥ 1. This acts on 412 of 110,592 lattice nodes (0.37%), max 0.033 PQ. Every oracle comparison uses the Academy-exact path, so the oracle still passes with unchanged numbers (SDR 7.1e-6, HDR 6.7e-5).</li><li>**Reference white:** ACES 2 is unchanged; Neutral (C4) gets the input.</li><li>CLI parity 121 flags (46 renderer). Release and Debug 138/138. Frozen `m9c-c3e-vis` and `m9c-c3e-gb` byte-identical, 0 messages and 0 hazards.</li></ul> | `tests/renderer/Aces2Tests.cpp` (`smoothGamutEdge`) |

| 2026-12-14 | **Gate-1 decision 2: 192³ RGBA16F 3D LUT, fitted shaper** (verification below; timing pending a display). *The 3D texture was replaced by a 2D tile atlas on 2026-12-15 (timing; entry below); the rest stands.*<ul><li>**RHI:** `TextureTopology::Texture3D` plus `TextureDesc::depth`: one layer, one level, uncompressed. Vulkan: 3D image and view, depth-aware upload regions and memory record. 3D textures stay out of the indexed material table, whose shaders sample 2D.</li><li>**Output LUT:** `AcesOutputLut` holds RGBA32F or RGBA16F (half bits) nodes. Node (x, y, z) keeps its tiled byte order and is uploaded unchanged as a size³ 3D texture, read at coordinate (x, z, y).<ul><li>`IRenderBackend::setOutputTransformLut(handle, OutputLutShape{size, logRange})`: the shaper bottom stays 2^-10 for every table.</li><li>The output feature binds the shape with the LUT per frame slot, so a slot always pushes the shape of the LUT it has bound.</li><li>`output.frag`: `sampler3D` plus pushed 1/logRange and size−1, in the free `.zw` of the bloom vec4, so push constants stay 144 B. Still 4 `texelFetch`.</li></ul></li><li>**Generated tables** (`OutputLutRequest`: `lutSize = 192`, `fitShaperToInputClamp`, `halfPrecision`): shaper top = log2(input clamp), 2^11.58 at 460 nits HDR and 2^10 SDR. Bake 0.3–0.4 s on Background workers. Persistent VRAM 56.6 MB (pinned 128³ RGBA32F: 33.5 MB; the measurement route keeps pinned). Oracle comparisons request 128 / unfitted / float.</li><li>**Pinned route change:** final-sdr moves by at most 1 code on at most 257 of 8.3 M pixels in 4 of 12 frozen scenes (F5-point 158, F5-hetero 6, F6-probe 2, F6-probecap 257). Scene captures are identical. Cause: the old shader's literal shaper constants were folded by the compiler; pushing the shape (even its reciprocal) cannot reproduce that arithmetic exactly. Accepted as a documented rounding shift; **`m9c-c3g-*` is the new frozen baseline.**</li><li>**GPU = CPU** (`IridiumColorVerify --generated`, 192³ RGBA16F, peak 460, CF-chart and CF-ramps):<ul><li>SDR max 0.58 code, 0 over one code;</li><li>HDR10 max 0.094%, 0 over two FP16 steps;</li><li>scRGB chart max 0.094%;</li><li>scRGB ramps max 0.22%, 11,520 near-zero cancellation channels (C2 pinned: 46,080 at 0.39%).</li></ul>All 8 fixture runs: 0 validation messages.</li><li>**Defect found and fixed (from C3 core):** after an SDR↔HDR transport switch, frames kept the previous class's table until the new bake finished. That fed an sRGB-encoded table to a PQ output (or the reverse) for the bake time, and V14 showed it once bakes took 0.3 s. `replaceOutputTransformLut` now waits when the published table's class differs from the new transport. A switch is already a swapchain rebuild: SDR↔HDR now 0.37–0.44 s, scRGB↔HDR10 (same table) 20 ms. A peak change within a class still swaps in the background. V14 (sync validation): pinned and generated pass, 0 messages, each table published before its frames. *Possible later improvement:* keep the other class's baked table in CPU memory for an instant switch back.</li><li>**Debug** 138/138. Frozen `m9c-c3g-gb` shows the same four final-only 1-code shifts (158 / 6 / 3 / 256 pixels).</li><li>**Tests:** `OutputLutServiceTests` "production shape" (192, half, fitted top, node values = packHalf(direct)); `ColorEvaluationTests` and the pinned comparison request the old shape.</li></ul> | `out/m9c/verify-c3-gen192-*.json` |
| 2026-12-15 | **Output LUT: 2D tile atlas instead of a 3D texture (timing).** First timing on the OLED (matched pair vs `f4b0c90`, 4 routes): the 3D table cost `gpu.output.transform` +16 µs (T-F1, 44 → 60) to +82 µs (T-F7, 51 → 133). Two causes, found by shader-only experiments (shaders are compiled at build time, `assets/shaders/*.spv`: rebuild `iridium_shaders` for each variant).<ul><li>RGBA32F 3D textures cache badly on colour-diverse frames (the T-F7 part; the 192³ RGBA16F 3D table was 55 µs there).</li><li>A per-pixel texture-size query: each pixel waited on it before its first fetch (~14 µs everywhere).</li></ul>**Now:** `AcesOutputLut` is a 2D atlas, a size × size tile per blue node (red across, green down) at tile (b % columns, b / columns). `atlasColumns(size)` keeps a row within 16384 texels: 128³ = one row (16384 × 128, **the pre-C3 layout and bytes**), 192³ = 64 × 3 tiles (12288 × 576). `texelIndex()` serves the bake, the CPU twin, the oracle tools and tests. The output pass gets the column count in `packedModes` bits 16–31 (push constants stay 144 B); each sample computes its two tile origins once and fetches with 4 `texelFetch`. The backend refuses a texture that is not its shape's atlas. The RHI's Texture3D support stays (tested: `VulkanBackendFrameTests` "Output LUT atlas and Texture3D", `TextureProductTests`) for later volume work.<ul><li>**Refactor evidence** (pinned route): frozen `m9c-c3i-vis` / `m9c-c3i-gb` (validation) byte-identical to `m9c-c3g-*` (F4-woit within class), 0 messages. Matched pair `m9c-c3-atlas2-pair` vs `f4b0c90`: output pass T-F1 42.0 / 42.0 µs, T-F5 44.5 / 34.8 (one A outlier), T-F6 65.5 / 54.3, T-F7 48.1 / 49.2; GPU frame T-F1 0.7013 / 0.7008 ms, T-F7 1.5125 / 1.5172. **Neutral.**</li><li>**Product route** (five-process admission `m9c-c3-gen192`, quiet preflight, OLED window): generated 192³ RGBA16F vs pinned 128³ RGBA32F, GPU frame T-F1 −5.7 µs (5/5), T-F7 −4.9 µs (5/5), T-F5 +0.2, T-F6 +1.1 (noise); output pass 37 vs 42 µs (T-F1). Committed memory +28 MB live, +50 MB peak while a table swaps. 0 allocations, 0 drains. HDR10 pair (`m9c-c3-gen192-hdr10`, peak 1000): output pass 53–54 vs 58–68 µs (T-F1), 65–67 both (T-F7).</li><li>**GPU = CPU** on the atlas (`verify-c3-atlas2-*`): unchanged from the 3D table (SDR max 0.58 code; HDR10 0.094%; scRGB ramps 0.22% with the known 11,520 near-zero channels). V14 with sync validation, pinned and generated: pass, 0 messages. Release 138/138.</li></ul> | `out/m7r/timing/m9c-c3-atlas2-pair`, `out/m9/timing/m9c-c3-gen192`, `out/m7r/timing/m9c-c3-gen192-hdr10` |
| 2026-12-15 | **Display-off hang during timing (harness fix).** Two timing runs on the OLED failed: a device-lost at an engine start (1:55) and a hard system hang (2:13, Kernel-Power 41 on restart). Both came about 5 minutes after the owner's last input: the power plan's display-off timer, which a visible benchmark window does not reset. The 1:55 event also changed the Windows peak report from 460 to 993 nits until restart. `Run-TimingPair.ps1` and `Run-FeatureAdmission.ps1` now call `Enable-M7RDisplayRequired` (`SetThreadExecutionState`, display and system required for the script's process); the later runs (pair, 40-process admission, HDR10 pair) completed. | `tools/m7r/M7RFixtures.ps1` |
| 2026-12-15 | **C3 accepted.** Gate 1 approved (all four recommendations) and implemented: display-fitted generated ACES 2 by default (peak from Windows, EDID or setting, with mode presets), 192³ RGBA16F fitted-shaper atlas, smoothed blue-violet edge with an Academy-exact switch, ACES 2 reference white as defined. The measurement route keeps the pinned table at a fixed peak; its frozen baseline is `m9c-c3g-*` (= `m9c-c3i-*`). Follow-ups carried: keep the other transport class's table for an instant switch back; mDCV primaries to follow the limiting gamut; a sidecar operator id for generated tables; a C++ manifest test for the m9c fixtures; hiding grid and selection in screenshots. | — |
| 2026-12-15 | **C4: operator interface and Iridium Neutral** (gate 2 reached; report `docs/milestones/M9c-gate2-report.md`).<ul><li>**Interface:** `Color::IOutputOperator` (`evaluate(ACEScg) -> display-linear, 1.0 = 100 nits, encoding primaries`, `traits()`: peak range, hue space, per-channel, admissible, input limit) and `makeOutputOperator(id, OutputOperatorParameters)`. The operator is built per display, not passed display parameters per call. `OutputOperator::IridiumNeutral` added; ACES 2 and Neutral bake the output LUT (`bakesToOutputLut`); legacy fitted and identity stay shader-only. Neutral samples the LUT as shader operator 0. `Aces2JMhModel` exposes the ACES 2 appearance model (JMh, achromatic J and luminance).</li><li>**Iridium Neutral** (`IridiumNeutral.{h,cpp}`). Scene 1.0 = reference white (203 nits HDR, capped at the peak). Colorimetric J, M and h up to a knee: the white, or down to 0.8 of it with no headroom, from 0.8 + 0.2 log2(peak / white). Above it a C1 rational shoulder in achromatic-equivalent luminance; M keeps its ratio to J. Constant-hue gamut compression from a start fraction (0.8) so the AP1 reach lands on the boundary; boundary and reach tables are 1° x 128 J, the boundary taken 1% inside; secant correction to the exact boundary. Input limit where the shoulder is within 1/8192 of the peak. **Gamut focus** (0 to 1, default 0): compression along a line toward a focus at the cusp's J, 1.35 x cusp M beyond the neutral axis (ACES 2 geometry). Found by evaluation: at focus 0, AP1-edge blues keep their high model lightness and turn pale (chroma reversals).</li><li>**Controls:** CLI `--output-operator neutral`, `--reference-white-nits`, `--neutral-gamut-start`, `--neutral-gamut-focus` (124 flags). `project.settings.json` **schema 2** `output { operator, reference_white_nits, neutral_gamut_start, neutral_gamut_focus }`. A v1 file loads as ACES 2; diagnostic operators do not persist. Editor: Project Settings "Output operator" (ACES 2 to Neutral is a live rebake) with the three Neutral controls; the ACES 2 table controls are disabled under Neutral. HDR transports accept Neutral. The measurement route pins `--output-operator aces2`.</li><li>**Evaluation** (`out/m9c/color/c4-operators-d`). Neutral vs ACES 2 at HDR 1000, luminance-matched chart ΔE ITP: 0.73 vs 6.47. Full-saturation JMh hue drift: 3.4 vs 11.9. Significant ramp reversals: 62 (focus 1: 1) vs 3. SDR: 50 / 44 vs 11, all at AP1-edge blue/violet. The tool evaluates any `IOutputOperator`; `bakeLut` writes the atlas layout. Fixed: the offline bake still wrote the pre-atlas order for sizes above 128, which affected the precision study's 192/256 cases.</li><li>**Verification:**<ul><li>Neutral GPU = CPU (`IridiumColorVerify --operator neutral`): SDR max 0.58 code, HDR10 0.094%, scRGB ramps 0.30% (34,560 near-zero channels).</li><li>Frozen `m9c-c4a-vis` / `-gb` byte-identical to `m9c-c3g-*`, 0 validation messages.</li><li>Release and Debug 139/139. New `IridiumNeutralTests`: knee rules, C1 tone, colorimetric neutral axis and in-gamut colours, monotonic J and hue within 2° on ramps at 1000/460/SDR/focus 1, gamut fit, focus, robustness, factory.</li><li>Neutral bake: boundary tables 0.12 s, 0.26 µs per node (ACES 2: 0.35).</li></ul></li><li>**Captures** `out/m9c/gate2/` (24 plus 4 exposure-matched): ACES 2, Neutral, Neutral focus 1 at 460 and 1000. At equal exposure Neutral is about a stop brighter (car MaxFALL 103 vs 41). Bright-room MaxFALL 337 to 464 exceeds the AW3225QF's full-frame limit.</li><li>**Not run:** a matched timing pair. The measured route's GPU work is unchanged (same shader, table and push constants, byte-identical frames); it needs the owner's OK to use the screen.</li></ul> | `out/m9c/gate2`, `out/m9c/color/c4-operators-d`, `out/m9c/verify-c4-neutral-*` |
| 2026-12-15 | **Owner gate 2 decision: Iridium Neutral, gamut focus 1, is the default** (ADR-0018 Amendment 1).<ul><li>`ApplicationConfig::outputOperator` = `IridiumNeutral`; `NeutralOperatorSettings::gamutCompressionFocus` = 1; editor default the same. `--output-operator` help names neutral as the default. `OutputOperatorParameters` keep focus 0 as the operator's raw definition.</li><li>A schema 1 `project.settings.json` keeps ACES 2. A schema 2 file without an operator gets the new default. The owner's project is already Neutral, focus 1, reference white 203.</li><li>The measurement route pins `--output-operator aces2` (`Get-M7RRouteArgs`). Frozen `m9c-c4b-vis` is byte-identical to `m9c-c3g-vis` (Academy table logged), 0 validation messages. Release and Debug 139/139.</li><li>Owner question: reference white 203 or the 460-nit peak? Kept at 203. It is diffuse white; the peak is highlight headroom (1.2 stops at 460). 460 would leave none and would raise frame averages past the OLED's full-frame limit. Brightness is exposure's job.</li></ul> | `docs/milestones/M9c-gate2-report.md` |
| 2026-12-15 | **AgX and Khronos PBR Neutral operators; HDR10 metadata** (owner request after gate 2, after reviewing a third-party operator survey).<ul><li>**Operators** (`CompatibilityOperators.{h,cpp}`): `OutputOperator::AgX` and `KhronosPbrNeutral`, per-channel compatibility operators (traits: not admissible as default), baked like the others. Every baked operator samples the LUT as shader operator 0. In SDR each equals its published reference exactly (AgX: three.js `AgXToneMapping`, MIT constants; PBR Neutral: Khronos `pbrNeutral.glsl`, Apache-2.0); `THIRD_PARTY_NOTICES.md` entries added. In HDR, AgX keeps 10 stops below mid grey and raises the window top so mid grey = SDR × white / 100 (top 2^6.96 at 460). PBR Neutral uses ceiling = peak / white, start = ceiling − 0.24. CLI `--output-operator agx\|pbr-neutral`; project settings persist them; the editor offers all four, with reference white shown for Neutral, AgX and PBR Neutral.</li><li>**Evaluation** (`out/m9c/color/c4-operators-e`, gate-2 report section 6). AgX: chart 8.72 (HDR 1000), hue drift 45° at full saturation, 0 significant reversals. PBR Neutral: chart 13.45; 247 significant reversals from its published black offset and Rec.709 channel clip. GPU = CPU: SDR max 0.59 code, HDR10 0.1%; PBR Neutral scRGB ramps 0.72% (103,680 near-zero channels: its outputs sit on the Rec.709 edge).</li><li>**HDR10 metadata** (`makeHdr10Metadata`, `VulkanOutputTransport`): MaxCLL = peak (a true bound: operators fit to it, and the output pass clamps), mastering minimum = the display's reported black level (`RenderFrameOutputSettings::blackNits`, clamped to [0, 1]), MaxFALL 0 (unknown). Tested in `VulkanOutputTransportTests`.</li><li>**Verification:** frozen `m9c-c4c-vis` / `-gb` byte-identical to `m9c-c3g-*`, 0 validation messages. Release and Debug 140/140 (new `CompatibilityOperatorTests`). Captures `out/m9c/gate2/*-agx-*`, `*-pbr-neutral-*`.</li><li>**Survey review recorded:** Frostbite and GT HDR curves are the same design class as Iridium Neutral, with no published complete definition; OpenDRT needs a licence check first. Display tone mapping: the engine fits the panel's peak and now signals MaxCLL = peak; the M9d calibration screen remains the per-mode answer.</li></ul> | `out/m9c/color/c4-operators-e`, `out/m9c/gate2` |
| 2026-12-15 | **C4 accepted.** Matched timing pair `m9c-c4-pair` (A = `d67e48d`, pre-C4; B = `d54a80a`; OLED window, display held awake; both sides on the pinned ACES 2 table, as the route requires).<ul><li>Output pass identical: 47/48, 41/41, 60/61, 54/54 µs.</li><li>GPU frame: T-F1 0.8042 / 0.8081 ms, T-F5 0.9567 / 0.9558, T-F6 1.1687 / 1.1658, T-F7 1.6268 / 1.6246.</li><li>The first pair showed non-wait CPU +19 µs on T-F6 (measured over 512 retained frames). The repeat `m9c-c4-pair-f6` reversed it: 0.3865 / 0.3763 ms on T-F6, and T-F7 +5 µs. Noise. **Neutral.**</li><li>Owner observation recorded for C5: ACES 2 and PBR Neutral read as graded (contrast and saturation built in); Iridium Neutral and AgX read like a RAW photograph, flat until graded. That is expected: ACES 2's S-curve and chroma expand, and PBR Neutral's black offset and hard Rec.709 clip, compensate for a display that is dimmer than the scene; Neutral leaves that to the grade. C5 can ship look presets as grades over Neutral, and M9d's surround setting can compensate for the viewing environment.</li><li>Evidence pruned to summaries; the gate-2 captures (`out/m9c/gate2`) are kept for the owner's viewing. The baseline worktree `C:\ir-base-c4` awaits the owner's OK to remove.</li></ul> | `out/m7r/timing/m9c-c4-pair`, `m9c-c4-pair-f6` |
| 2026-12-15 | **C5a: project grade folded into the output table.** C5 is split: C5a interchange grade (project level), C5b per-volume grading component and blending, C5c `.cube` LUT assets, C5d perceptual controls and look presets.<ul><li>**`Color::ColorGrade` / `ColorGradeFunction`** (`ColorGrade.{h,cpp}`), in order:<ul><li>white balance: temperature (1,500–20,000 K) and tint (±1 = ±0.02 Duv), CAT02 from the light's white (Krystek Planckian locus) to the 6504 K reference;</li><li>then in ACEScct: contrast about mid grey, the ASC CDL (slope, offset, power; then saturation with Rec.709 luma), and lift / gamma / gain;</li><li>back to linear ACEScg.</li></ul>The default is the identity. `apply` returns an identity's input untouched, so ungraded tables are unchanged.</li><li>**Bake:** nodes = encode(operator(grade(x))). A non-identity grade forces a generated table and joins request equality. A darkening grade raises the shaper top (grey ramp in doublings) so the operator's range stays reachable. Graded bake 0.61 s against about 0.2 s ungraded (input to D-C5a in C5b).</li><li>**Controls:** `ApplicationConfig::grade`; `project.settings.json` `grading { temperature_k, tint, contrast, slope, offset, power, saturation, lift, gamma, gain }` (sanitised on load); CLI `--grade-file PATH` (same fields; 125 flags); editor Project Settings > Output > "Grading (project)" with a reset. Fixture `assets/benchmarks/m9c/grades/warm-contrast.json` (Iridium-authored).</li><li>**Verification:**<ul><li>`ColorGradeTests` (identity, Planckian 6504 K / illuminant A, white balance direction and tint, contrast pivot, CDL = ASC formula, saturation 0, lift and gain, sanitising).</li><li>`OutputLutServiceTests` "graded bake": nodes = operator(grade(x)), generated, shaper raised.</li><li>Project settings round trip and CLI parity.</li><li>Graded engine output = CPU (`IridiumColorVerify --grade-file`): SDR max 0.59 code, HDR10 0.097%. Against an ungraded table the same capture is off by up to 103 codes, so the grade reaches the image.</li><li>Frozen `m9c-c5a-vis` byte-identical, 0 messages; Release and Debug 141/141.</li><li>No per-frame work changed on the measurement route; its timing pair is batched with C5b, which may add a per-pixel blend table.</li></ul></li></ul> | `out/m9c/color-captures/c5a-graded`, `out/m9c/verify-c5a-*` |
| 2026-12-15 | **C5b: grading on post-process volumes and cameras** (D-C5a resolved by measurement: exact per-pixel evaluation, not a small table).<ul><li>**Component** `iridium.component.post_grading` (`PGR1`, source/cooked v1, 15 fields): override switches for white balance (temperature, tint), contrast, saturation, CDL (slope, offset, power) and lift / gamma / gain; field table, three registries, adapters, editor descriptor "Post: Grading". Contract supersession `m9c_c5bSupersession` (M4 and M5 fixtures: manifest, cook key and artifact hashes move with the registry).</li><li>**Blend:** `PostProcessOverrides` gains per-field grade overrides resolved from the identity grade (white balance in mireds); `volumeGrade()` gives the blended grade. The camera's own grade applies last at full weight. **Order:** volume/camera grade first, then the project grade (C5a, folded in the LUT) and the operator: op(G_project(G_volume(x))).</li><li>**Why not the plan's small grade LUT:** a 33³ table (CPU-baked in about 2 ms) was built and measured. ACEScct axis: shadows below −4.5 stops get two intervals. A log2 stop axis is better, but contrast and lift crush shadows through hard clips the table smooths: up to 21.9 ΔE ITP on Rec.709 colours (mean 0.5% of the largest channel). Replaced by **exact evaluation in `output.frag`** (`applyVolumeGrade`): the grade's parameters as `Color::GradeShaderParameters`, a 9 × 1 RGBA32F texture (binding 7; the white-balance matrix rows plus contrast, saturation, flag, slope, offset, power, lift, gamma, gain); push bit 9 enables it. There is no bake and no lag; a change uploads 144 bytes. A 9 × 1 fallback keeps the descriptor valid. CPU twin `applyGradeShaderParameters` = `ColorGradeFunction::apply` (tested < 1e-5). The table code was removed.</li><li>**Publishing:** the frame's resolved grade is published at the frame boundary (with the LUT). Publishing before the same frame's submit read the texture mid-upload (one validation error, found by the capture run), so a change shows one frame later. RHI `setOutputVolumeGrade(TextureHandle)` (invalid = none), per-slot rebind like the LUT, no drain.</li><li>**Qualification:** `--qualification-volume-grade PATH` (harness only) adds a global volume carrying the grade; `IridiumColorVerify --volume-grade-file`. Fixture `assets/benchmarks/m9c/grades/cool-soft.json`.</li><li>**Verification:**<ul><li>GPU = CPU with a volume grade, and with volume + project grade (order confirmed): SDR max 0.60 code, HDR10 ≤ 0.098%, 0 over threshold; scRGB ramps 0.28% with the known 11,520 near-zero channels. Without the volume grade the capture is off by up to 103 codes.</li><li>`PostProcessResolveTests` "grading blends", `ColorGradeTests` "shader parameters", and `VulkanBackendFrameTests` (bind / render / refuse / unbind, validation on).</li><li>Frozen `m9c-c5b-vis` / `-gb` byte-identical, 0 messages; Release and Debug 141/141.</li><li>Per-pixel cost while a volume grade is active, and the matched pair: pending the owner's OK to use the screen.</li></ul></li></ul> | `out/m9c/color-captures/c5b-volume*`, `out/m9c/verify-c5b-*` |
| 2026-12-15 | **C5a + C5b timing.**<ul><li>**Matched pair** `m9c-c5-pair` (A = `fe2e425` pre-C5, B = `04c6b8c`; OLED, display held awake). GPU frame −4.1 to +3.6 µs; output pass unchanged (the grade step is skipped without a volume grade). A non-wait CPU +20 µs on T-F6 reversed on repeat (`m9c-c5-pair-f6`: 0.3894 / 0.3879 ms). **Neutral.**</li><li>**Volume-grade cost** (five-process admission `m9c-c5-volume-grade`, quiet preflight, global volume with the warm-contrast grade, every step active): output pass 41–59 → 93–104 µs; GPU frame +44 / +52 / +39 / +44 µs (T-F1 / F5 / F6 / F7, 5/5 pairs). About 0.045 ms at native 4K while a volume or camera grade is active: the post/output row (0.50 ms) goes from about 0.22 to about 0.27 ms. Possible later saving: skip steps a grade leaves at identity (white balance, power, gamma).</li><li>Evidence pruned to summaries; baseline worktree `C:\ir-base-c5` awaits the owner's OK to remove.</li></ul> | `out/m7r/timing/m9c-c5-pair*`, `out/m9/timing/m9c-c5-volume-grade` |
| 2026-12-15 | **C5d: perceptual controls and look presets.**<ul><li>**Perceptual set** (`ColorGrade`, applied last, on scene colour, as planned) in **OKLab**, reached from ACEScg by Bradford D60→D65. The LMS rows are normalised so ACES white maps exactly to LMS (1, 1, 1); OKLab's own matrix leaves it 1.25e-4 off, which tinted greys. Controls:<ul><li>perceptual saturation and vibrance (lightness kept; vibrance weights muted colours by relative chroma);</li><li>six hue bands (red, yellow, green, cyan, blue, magenta at the OKLab hues of the Rec.709 primaries and secondaries, raised-cosine weights, faded out toward neutral), each with hue shift, saturation and exposure in stops;</li><li>shadow / midtone / highlight tints (hue and strength, scaled by lightness), with zones in stops from exposed mid grey.</li></ul></li><li>**OKLab is confirmed** on the plan's criteria that were measured: exposure equivariance under 1e-3 relative (every step but the zone weights is homogeneous), neutral axis preserved (2e-4), band isolation (a red-band change leaves blue untouched). A hue-linearity study on the chart was not run; it is an M9d candidate if the bands show drift on review.</li><li>**Look presets** (`ColorLooks.{h,cpp}`): None, Filmic contrast (the ACES 2-like punch over Neutral or AgX the owner asked about), Vivid, Soft, Golden hour, Overcast, Teal and orange, Bleach bypass, Monochrome. Applying a look replaces the grade's controls, not its LUT. Every control stays editable.</li><li>**Volumes and cameras:** `PostGradingComponent` gains override groups for perceptual saturation/vibrance, hue bands (18 fields) and zone tints. Tints blend as OKLab (a, b) vectors, so a red and a blue tint do not sweep through green. `setPostGradingFromGrade` / `gradeFromPostGrading` convert between the two forms.</li><li>**Shader:** `GradeShaderParameters` grows to 32 texels (the perceptual set, both OKLab matrices and their inverses, the LUT domain). `output.frag` mirrors `applyPerceptual`. Each set is flagged, so a perceptual-only grade skips the ACEScct chain.</li><li>**Editor:** Project Settings > Grading gains the perceptual controls, a "Hue bands" tree, zone tints and a Look combo. The Post: Grading inspector gains a Look combo (one undoable transaction across the selection; `InspectorGradingDrawer.cpp`). Project settings `grading` gains `perceptual_saturation`, `vibrance`, `hue_bands{red..magenta}`, `shadow_tint` / `midtone_tint` / `highlight_tint`.</li></ul> | `ColorGradeTests` "perceptual", "looks"; `PostProcessResolveTests` "perceptual grading blends" |
| 2026-12-15 | **C5c: authored look LUTs (`.cube`).**<ul><li>**What a LUT is here:** a *look* LUT, ACEScct in and ACEScct out (Resolve's "Export LUT" from an ACEScct timeline), applied inside a grade, so it holds on SDR and HDR and under every operator. Display LUTs (Rec.709 in and out, or camera log to Rec.709) are not looks and are out of scope. The importer setting `input_space: acescct` leaves room for camera-log look LUTs without a settings migration.</li><li>**Order** (the plan's): white balance → ACEScct: contrast, CDL + saturation, lift/gamma/gain, **look LUT** (mixed by `lutStrength`) → linear → perceptual set. A first draft applied the LUT last; it was moved to the planned place before any evidence was recorded.</li><li>**Parser** `Color::parseCubeLut` (`ColorLut.{h,cpp}`): Adobe Cube 1.0 (`LUT_3D_SIZE`, `LUT_1D_SIZE`, `DOMAIN_MIN/MAX`, `TITLE`, comments, CRLF, BOM) and Resolve's 1D shaper + 3D form (`LUT_1D_INPUT_RANGE`, `LUT_3D_INPUT_RANGE`). Errors report a line. A plain 3D table up to 128³ is kept exactly; 1D, shaper and larger tables are evaluated onto a 65³ grid. Sampling is **tetrahedral** (the better of Resolve's and OCIO's options; exact on affine maps).</li><li>**Asset:** `iridium.color-lut` (`CubeLutImporter`, id `iridium.color-lut.cube`, `.cube`; registered in the standard registry and `IridiumCookAsset`). Cooked product `CLT1`: size, domain, float RGB nodes (`ColorLutProduct`). `ColorLutPreparationService` loads by catalog record on a Background strand with a DDC continuation, as the HDRI service does. The app's `ColorLutLibrary` resolves GUIDs on the main thread: lookups only on change, arrival, or every ~4 s while missing, so no steady-frame queries or allocations.</li><li>**Grade:** `ColorGrade::lut` (AssetGuid) and `lutStrength`; `ColorGradeFunction(grade, lut)`. A LUT that has not loaded applies nothing.<ul><li>**Project grade:** the data travels in `OutputLutRequest::gradeLut`, compared by identity, so a newly loaded LUT rebakes. Bake with the perceptual set and LUT: 0.55 s (ungraded 0.41 s), on Background workers.</li><li>**Volume / camera grade:** a new field-table kind `ComponentFieldKind::AssetReference` (registry, source JSON `{assetGuid}` or null, cooked, editor) carries `PostGradingComponent::lut` with `overrideLut` and `lutStrength`. One LUT per view: the last contributor that sets one wins, and its strength blends in from 0 with the volume's weight. RHI `setOutputVolumeGrade(parameters, lut)`: the LUT as an RGBA32F size² × size atlas at **binding 8** (1 × 1 fallback), uploaded once per LUT, never per frame. `output.frag` samples it tetrahedrally with 4 `texelFetch`.</li></ul></li><li>**Editor:** a "Look LUT" picker (catalog LUTs in the project roots) in Project Settings, with strength, and in the Post: Grading inspector. The asset browser filter has "Look LUTs".</li><li>**Qualification without a catalog:** a grade file may name `"lut_file"` (relative to it). `--grade-file` and `--qualification-volume-grade` parse it and key it by a GUID derived from the file's SHA-256 (`ApplicationConfig::fileColorLuts`), so captures are deterministic. File LUTs resolve before the first table bake. `IridiumColorVerify` now reads grade files through the engine's `loadColorGradeFile`; its private copy had missed the C5d fields.</li><li>**Fixtures** (Iridium-authored, generated): `teal-warm-look.cube` (17³, ACEScct 0–1.5: gentle S-curve, 1.08× saturation, teal shadows, warm highlights) and `perceptual-lut.json` (vibrance, saturation, green and blue bands, shadow and highlight tints, the LUT at 0.85).</li></ul> | `ColorLutAssetTests` |
| 2026-12-15 | **C5c + C5d verification** (correctness only; timing is batched for both, per the owner's request to cut timing pairs).<ul><li>**GPU = CPU** (`IridiumColorVerify --operator neutral`, peak 460, the C5b route arguments; CF-chart and CF-ramps) with fixture `perceptual-lut.json` as a **volume grade** (per pixel) and as the **project grade** (baked): SDR max 0.52–0.59 code, HDR10 max 0.088–0.096%, scRGB max 0.081–0.17%. **0 channels over threshold in all 12 runs**; 0 validation messages in all 16 capture runs. Controls: the same capture verified without the grade is off by 34 codes, and without the LUT by 17.6, so both reach the image.</li><li>A first verification pass omitted the route's `--peak-nits 460` (the engine used its 1000-nit default while the verifier assumed 460) and showed false HDR highlight errors. The pass above uses the C5b arguments.</li><li>**Frozen** `m9c-c5cd-vis` / `-gb` byte-identical to `m9c-c3g-*` on both opaque paths, 0 validation messages (no grade on the measurement route).</li><li>**Tests:** Release and Debug 142/142. New `ColorLutAssetTests`: 3D, 1D, shaper, malformed input, importer ownership of `.cube`, settings, product round trip and truncation, the LUT inside a grade, packed parameters = CPU twin. `VulkanBackendFrameTests` binds a LUT atlas and refuses a wrong shape. Contract supersession `m9c_c5dSupersession` ("M9c-C5c-C5d-grading-luts-and-perceptual-fields") covers the grading component's new fields.</li><li>**Timing (pending):** one matched pair against `fdcff2a`, plus one cost admission for a volume grade with the perceptual set and the LUT (the C5b grade cost about 0.045 ms at 4K).</li></ul> | `out/m9c/verify-c5cd-*` |
| 2026-12-15 | **C5c + C5d timing** (one batch for both, per the owner).<ul><li>**Matched pair** `m9c-c5cd-pair` (A = `fdcff2a`, B = `5101f1a`; OLED, display held awake): GPU frame 0.8069/0.8027, 0.9561/0.9570, 1.1557/1.1572, 1.6189/1.6208 ms (T-F1/F5/F6/F7: −4.2 to +1.9 µs); non-wait CPU within run-to-run noise (+5.6 µs T-F1, −12.8 µs T-F6, +13 µs T-F7). No grade on the route, so the new steps are skipped. **Neutral.**</li><li>**Cost of a full volume grade** (admission `m9c-c5cd-volume-grade`, five processes per side, quiet preflight; B = `perceptual-lut.json`: interchange set, perceptual set with bands and tints, and the 17³ LUT, all per pixel): output pass 41–52 → 219–226 µs; GPU frame **+170 / +178 / +192 / +173 µs** (T-F1/F5/F6/F7, 5/5 pairs each). C5b's interchange-only grade cost about 45 µs, so the perceptual set and LUT add about 130 µs. That is 2.5–2.8% of the 6.94 ms budget while such a volume or camera grade is active; 0 otherwise. The post/output row (0.50 ms) holds it.</li><li>**Cheapest saving, not taken without the owner:** fold a *settled* volume/camera grade into the output table (a Background rebake, 0.55 s) and keep per-pixel evaluation only while a blend is changing. A settled grade would then cost nothing per pixel.</li><li>Evidence pruned to summaries; baseline worktree `C:\ir-base-c5cd` awaits the owner's OK to remove.</li></ul> | `out/m7r/timing/m9c-c5cd-pair`, `out/m9/timing/m9c-c5cd-volume-grade` |
| 2026-12-15 | **C5e: settled volume / camera grades fold into the output table** (owner: "Build it first", after the C5c + C5d timing showed a full volume grade at about 0.18 ms).<ul><li>**Behaviour:** a resolved volume / camera grade (with its LUT, once loaded) unchanged for 30 frames is baked by a second `OutputLutService` into a table of op(G_project(G_volume(x))) (`OutputLutRequest::volumeGrade` / `volumeGradeLut`, part of request equality; the bake composes volume then project). When it is ready, and still matches the current grade and base request, the frame boundary binds it and turns the per-pixel grade off in the same step. A settled grade then costs nothing per pixel. A camera moving inside a volume at full weight keeps the same grade and stays folded.</li><li>**Unfold:** the base table (project grade only) stays resident while folded. When the grade changes (a blend starts), the boundary rebinds the base table and re-enables the per-pixel grade at once, with no bake wait and no frame drawn with the grade twice or not at all. A new base table (peak, transport class, project grade or operator change) also unfolds, and folding resumes when its folded bake is ready. Stale folded bakes are dropped.</li><li>**Cost:** a second 192³ RGBA16F table, about 57 MB VRAM, only while folded; one Background bake (0.4–0.6 s) per settled grade. The per-frame check is a grade comparison (no allocation).</li><li>**Switch:** `--volume-grade-fold on|off` (`ApplicationConfig::volumeGradeFold`, default on; 127 flags).</li><li>**Precision:** the folded table approximates the exact per-pixel grade as a baked project grade does (C5a/C5c). With `perceptual-lut.json`, folded vs per-pixel SDR: 95% of channels identical, at most 4 codes everywhere except one gamut-edge patch of the ramps (saturated bright yellow), whose blue channel differs by up to 19 codes (39 vs 20). Cause: the LUT's strong highlight compression raises the folded table's shaper top from 2^10.7 to 2^15.7, so the 192 nodes are spread more thinly across the sharp gamut corner. That shift shows once, when a fold engages after the grade settles.</li><li>**Verification:**<ul><li>GPU = CPU, folded (`IridiumColorVerify --fold-volume-grade`, new: the volume grade baked into the generated table) and per-pixel (`--volume-grade-fold off`): SDR max 0.52–0.59 code, HDR10 max 0.087–0.096%, scRGB max 0.08–0.17%, **0 channels over threshold in all 12 runs**; 0 validation messages in all 16 capture runs (warmup 3000 frames). The engine log shows the fold in all 8 fold-on runs and in none of the fold-off runs.</li><li>Frozen `m9c-c5e-vis` / `-gb` byte-identical to `m9c-c3g-*`, 0 messages (no grade on the measurement route).</li><li>`OutputLutServiceTests` "folded bake": nodes = op(G_project(G_volume(x))), generation forced, equality. CLI parity (127 flags). Release and Debug 142/142.</li><li>Timing is batched with C6. The route has no grade, so the only new per-frame work is a grade comparison; a folded grade turns the per-pixel bit off, so its cost is zero by construction. An admission will confirm it with C6.</li></ul></li></ul> | `out/m9c/verify-c5e-*` |
| 2026-12-15 | **C6: final-output dither** (decision 6, D-C6a).<ul><li>**Where:** at the last integer write only. SDR: `output.frag` dithers the 8-bit sRGB code the attachment stores (operator 0 path). HDR10: `hdr_encode.frag` dithers the 10-bit PQ code. scRGB FP16 gets none (its capture is byte-identical with dither on and off); scene-linear and capture domains are untouched.</li><li>**Noise** (`renderer/color/OutputDither.h`, the shaders' CPU twin): triangular PDF in (−1, 1) code steps per channel, the sum of an interleaved-gradient sample (offset per frame) and an independent PCG3D hash sample, so the sum is exactly triangular and unbiased. Channels are decorrelated. Keyed by pixel and the application frame index mod 64 (deterministic, never wall time). **Exact black and white are never dithered**, so true black stays black on the OLED.</li><li>**Plumbing:** `RenderFrameOutputSettings::ditherStrength` / `ditherFrame` (from the extractor inputs; per frame, outside the output-settings change check). Output pass: strength in `gridAxisU.w`, frame in `packedModes` bits 10–15 (push constants stay 144 B). HDR encode push constants grow to 16 B.</li><li>**Controls:** `OutputDitherSettings { enabled = true, strength = 1 }` (0–2 code steps). CLI `--output-dither on|off`, `--output-dither-strength` (129 flags). Project settings `display.dither`, `display.dither_strength`. Editor: Project Settings > Output "Dither final output" plus strength. **Measurement routes pin `--output-dither off`** (`Get-M7RRouteArgs`), so every frozen and timing fixture stays byte-exact.</li><li>**Verification:**<ul><li>Frozen `m9c-c6-vis` / `-gb` byte-identical to `m9c-c3g-*`, 0 validation messages.</li><li>GPU = CPU with dither on (`IridiumColorVerify --dithered`, new: SDR tolerance 1.6 codes = one dither step plus the undithered 0.6; reports the signed mean overall and away from black and white): SDR max 1.57 (chart) and 1.59 (ramps) codes, 0 over. **Bias away from black and white −0.0006 (chart) and +0.016 codes (ramps)**, against +0.023 with dither off (the table and rounding baseline). The overall signed mean (+0.06 to +0.09) comes from channels at the black clamp, where noise cannot go below code 0. HDR10 and scRGB captures (pre-encode) unchanged: max 0.092–0.098% and 0.20–0.22%. The scRGB over-threshold channels (160,000 chart, 11,520 ramps) also appear with dither off: pre-existing near-gamut-edge cancellation with ungraded Neutral focus 1, not C6.</li><li>**Deterministic pattern:** a repeat capture of the same frame is byte-identical; dither on vs off differ.</li><li>**Banding** (longest run of one 8-bit code across a smooth, monotonic scene gradient of more than 1%, frozen scenes, dither off → on): F5-point 171 → 29 px (banded pixels 754,307 → 30,339), F1-all 44 → 12 px, F6-probe 53 → 12 px. The CF-ramps fixture is made of flat patches, so it cannot show banding; the frozen scenes' lighting gradients served instead.</li><li>`OutputDitherTests` (new): range, zero mean, variance 1/6, triangular tails, determinism and wrap at 64, a new frame moves the pattern, channel decorrelation, black and white exact, mean code preserved at 255 and 1023 steps across fractions, within one step, strength 0 exact. CLI parity. Release 143/143. Debug 143/143 (one `TaskSystemTests` failure while the capture run loaded the machine passed on its own and in a full rerun).</li><li>**Not capturable:** HDR10 dither lives in the swapchain encode pass, after the capture point. Its shader code is shared with SDR (the same functions) and covered by the twin's tests and validation-clean HDR10 runs.</li><li>Timing (output pass cost, expected under 0.01 ms) is batched with C5e, pending the owner's OK to use the screen.</li></ul></li></ul> | `out/m9c/verify-c6-*` |
| 2026-12-15 | **C5e + C6 timing** (one batch).<ul><li>**Matched pair** `m9c-c6-pair` (A = `6b7563d`, B = `2d31714`; OLED, display held awake; the route has no grade and pins dither off): GPU frame 0.8032/0.8063, 0.9552/0.9595, 1.1605/1.1560, 1.6199/1.6212 ms (T-F1/F5/F6/F7: −4.5 to +4.3 µs); non-wait CPU −5.4 to +3.7 µs. **Neutral.**</li><li>**Folded grade** (admission `m9c-c5e-folded-grade`, five processes per side, quiet preflight, warmup 3000; B = the full `perceptual-lut.json` volume grade, folded in all 20 B runs): GPU frame −3.7 / +1.3 / +1.7 / −4.1 µs (T-F1/F5/F6/F7), output pass unchanged (46–58 µs both sides). **A settled volume grade costs nothing per pixel**, against 0.17–0.19 ms per pixel unfolded.</li><li>**Dither** (admission `m9c-c6-dither`, B = `--output-dither on`): output pass +12.3 / +15.4 / +13.3 / +16.4 µs, GPU frame **+15 / +17 / +14 / +20 µs** (0/5 pairs below zero on every route): about 0.2–0.3% of the 6.94 ms budget. A little over the plan's 0.01 ms estimate. Possible saving if wanted: one PCG3D call yields all three channels' hashes (three calls today), roughly halving the noise ALU; it would change the deterministic pattern, not its statistics.</li><li>Evidence pruned to summaries; baseline worktree `C:\ir-base-c5cd` (now at `6b7563d`) awaits the owner's OK to remove.</li></ul> | `out/m7r/timing/m9c-c6-pair`, `out/m9/timing/m9c-c5e-folded-grade`, `out/m9/timing/m9c-c6-dither` |
| 2026-12-15 | **C6 follow-up: one PCG3D call per pixel, and a channel-correlation fix** (owner: "Yes, apply it").<ul><li>**Saving:** the hash half of the noise now takes all three channels from one PCG3D call; it used three calls, each XOR-folded to one value. Expected to roughly halve the noise ALU. **Not re-timed** (the owner asked for fewer timing runs); the measured cost before the change was +14–20 µs GPU frame.</li><li>**Defect found by the new test and fixed:** a new `OutputDitherTests` check (correlation between channels) showed that the three channels' interleaved-gradient samples were offset copies of one pattern. An offset only shifts IGN's phase, so channels correlated by up to 0.5 (TPDF 0.25 between green and blue); the original C6 code had the same flaw. Each channel now reads IGN along different axes (r: (x, y); g: (y, x) offset; b: (x, −y) offset). Channel correlation is now ±0.002 (numerical check) and under 0.02 (test).</li><li>**Re-verified** (the pattern changed; its statistics did not): `OutputDitherTests` (now with the correlation check); GPU = CPU dithered SDR max 1.57/1.59 codes, 0 over, bias away from black and white −0.0008/+0.016 codes; repeat capture byte-identical; banding (dither off → on) F5-point 171 → 29 px, F1-all 44 → 11 px, F6-probe 53 → 10 px (banded pixels 786 → 10); frozen `m9c-c6b-vis` / `-gb` byte-identical, 0 messages; Release and Debug 143/143.</li></ul> | `out/m9c/verify-c6b-*` |
| 2026-12-15 | **C7a (part 1): motion blur reconstruction.** Ground-truth harness (fractional benchmark time) follows as part 2.<ul><li>**Graph:** `post.motion-blur` (compute), declared only when on: after `post.exposure.adapt` (exposure keeps metering the pre-blur resolved colour, D-C8c) and before bloom. It reads the resolved colour (TAA current or `scene.color`; D-C7a's working order, after TAA), `depth.opaque` and `gbuffer.velocity`. Transients: `motion-blur.tile-max` / `motion-blur.neighbor-max` (RG16F, one texel per K × K tile) and `motion-blur.color` (RGBA16F, whole-resource writes, alias-eligible). New id `postSceneColor` (the blurred colour, else `resolvedSceneColor`) is what bloom, the bloom hook, the output transform and the `SceneResolved` capture read. Off, the graph is exactly the previous one.</li><li>**Shader** `motion_blur.comp`, three modes in one pass, McGuire et al. 2012 with the Guertin 2014 and Jimenez 2014 refinements:<ul><li>tile max: the longest blur half-vector per tile (shared-memory reduction);</li><li>3 × 3 neighbour max;</li><li>gather: N taps along the dominant direction, alternating with the pixel's own; soft depth classification (foreground / background cones plus the cylinder term), centre weight 1/|v|; still neighbourhoods (< 0.5 px) copy the input.</li></ul>Half-vector = velocity × extent × shutter / 2, clamped to K. "No history" velocity blurs nothing (cuts stay sharp). Pixels without geometry take the camera's motion (as the TAA resolve). Taps are clamped at the screen edge; colour taps are bilinear at the exact offset, depth and velocity point-sampled; the jitter is interleaved-gradient on the pixel only (no temporal noise).</li><li>**Shutter:** the active camera's when its true settings drive motion blur (`physicalMotionBlurOf`: shutter time / frame time × the camera's strength); otherwise the project shutter angle / 360. Both are scaled by the project strength. Deterministic runs use the simulated 60 Hz frame time.</li><li>**Controls:** `MotionBlurSettings { enabled = false (M9c goal 6), strength 1, shutter angle 180°, maximum radius 32 px (= the tile size), 16 samples }`. CLI `--motion-blur off|on`, `--motion-blur-settings STRENGTH,ANGLE,RADIUS,SAMPLES` (131 flags). Project settings `motion_blur`. Editor: Project Settings > Post "Motion blur". Runtime switching rebuilds the graph only for on/off or a new radius (`IRenderBackend::setMotionBlur`). The measurement routes pin `--motion-blur off`.</li><li>**First look** (TF-pan, measured frame 180, inside the fast pan; validation on, 0 messages): the wall pattern and props blur along the pan with clean prop silhouettes; the thin fence wires dissolve into the blur. Measured frame 60 is a camera cut, so it correctly stays sharp. **Visible issue for C7b:** with 16 taps over about 36 px, 1-pixel foreground wires are undersampled; the fixed per-pixel jitter shows as a fine diagonal pattern in the blurred wall. Bilinear colour taps reduced it only slightly. Candidates for C7b, judged against the ground truth: more taps per length, blur before TAA (D-C7a, so TAA integrates the jitter), or a different jitter pattern.</li><li>**Verification:** `ProductionGraphContractTests` "motion blur declaration" (absent when off; reads, order, metering on the pre-blur colour, tile grid 60 × 34 at 1080p, transients); Release and Debug 143/143; frozen `m9c-c7a-vis` / `-gb` (blur off) byte-identical to `m9c-c3g-*`, 0 messages.</li></ul> | `out/m9/captures/c7a-*` |
| 2026-12-16 | **C7a (part 2): shutter-accumulation ground truth.**<ul><li>**Fractional benchmark time:** `evaluateBenchmarkCamera`, `evaluateBenchmarkCompositionEntity` and `evaluateBenchmarkInstance(Y)Offset` take a `timeOffset` in frames (fractional, may be negative; default 0 is the unchanged integer path). Camera paths and keyframed entities interpolate at the fractional time (`keyframeSegmentAt`); linear, rotation, oscillation and instance motion evaluate at frame + offset; cuts, teleports, steps and visibility stay integer, so a cut still separates its segments.</li><li>**Harness:** `--benchmark-shutter-samples N,SHUTTER` (with `--benchmark-hold-frame`; qualification only, 132 flags). Frame k after the hold poses the held frame at stratum (k × P) mod N (P coprime to N) of N instants across a SHUTTER-frame shutter centred on it, as the reconstruction centres its blur. Any N consecutive frames cover every stratum once. `Run-TemporalCaptures -Reference` (jitter phases plus time strata) then averages them, unchanged.</li><li>**First comparison** (TF-pan, held frame 300 inside the fast pan, 64 samples, shutter 0.5 frame = 180°; scene-linear, mean relative luminance error against the reference): **motion blur 2.9%** (p99 21%), no blur 23% (p99 117%). Blur lengths, prop silhouettes and the fence's streaks match the reference; the remaining error is mostly the fixed-jitter pattern and silhouette edges (C7b).</li><li>**Verification:** `BenchmarkManifestTests` "fractional benchmark time" (offset 0 = integer path; half a frame = midpoint; −0.25 = the 3:1 mix with the previous frame; a cut still separates segments; keyframed entities). CLI parity. Release and Debug 143/143 (a `TaskSystemTests` failure under capture load passed in a clean rerun). Frozen `m9c-c7a2-vis` / `-gb` byte-identical to `m9c-c3g-*`, 0 messages.</li></ul> | `out/m9/captures/c7a-ref-pan`, `c7a-pan-mb`, `c7a-pan-nomb` |
| 2026-12-16 | **C7b: motion-blur evaluation against shutter references; four reconstruction fixes; D-C7a settled (after TAA).**<ul><li>**Fixtures:** TF-pan, TF-disocclude, TF-reactive and two new engine-authored ones (`tools/m9c/Generate-MotionAssets.py`, `assets/benchmarks/m9c/motion-manifest.v1.json`, hash-pinned): **MB-car**, a tracking shot of a car at 0.2 m per frame whose four wheels roll (spin about the hub while travelling; new optional `velocity_per_frame` / `period_frames` on a `rotation` motion, harness-only), with a prop row and wall streaking behind; **MB-strafe**, a 0.1 m-per-frame strafe past posts 2.5 m away (about 119 px per frame) over a grille, props and wall (30–57 px per frame). All five move at benchmark frame 300, the evaluation frame.</li><li>**Method:** per fixture a 64-instant, 64-jitter-phase shutter reference (180°) held at frame 300; candidates captured in sequence (real TAA history) at the same frame; scored in scene-linear and tone-mapped, overall and over the pixels where blur matters (reference vs the TAA-resolved unblurred frame differ by more than 5%), plus a fine-scale term (hatch, stripes). New harness tools: `tools/m9c/Run-MotionBlurEvaluation.ps1` and `Evaluate-MotionBlur.py` (C7c reuses them).</li><li>**Findings and fixes** (shader `motion_blur.comp`):<ol><li>*Rolling wheel smeared its outline sideways:* McGuire's spread uses a neighbour's full blur length whatever its direction. Spreads now count only along the sampling line (the motion's component, gated to zero beyond about 25° off it). The tyre outline is now crisp, as in the reference.</li><li>*Thin moving bars kept about half their contrast (stripes):* at equal depth the two cones and the cylinder made a trapezoid weight. Same-depth neighbours now weigh as a box (the shutter's average); the cones remain for true foreground / background.</li><li>*Blocky steps at 32 px tile seams:* the neighbour-max lookup is jittered up to a quarter tile per pixel (Jimenez 2014).</li><li>*Point taps miss or hit 1–3 px features by phase:* colour taps average their stretch of the line through an anisotropic footprint (one pixel wide, one tap spacing long; the scene colour has one level, so it is a line of bilinear probes).</li></ol>No silhouette halo (the car's cabin edge over the streaking wall matches the reference); screen edges do not darken (median luminance ratio 0.998 in the outer 48 columns, error below the interior's).</li><li>**Result** (error where blur matters, tone-mapped RMSE, TAA then blur, 16 samples; unblurred TAA → C7a → C7b): TF-pan 0.0937 → 0.0100 → **0.0071**; MB-strafe 0.0971 → 0.0352 → **0.0302**; MB-car 0.0909 → 0.0307 → **0.0281**; TF-disocclude 0.0242 → 0.0195 → **0.0192**; TF-reactive 0.0143, unchanged (see the limitation). 32 samples: TF-pan 0.0062, MB-strafe 0.0300, MB-car 0.0277 (a C7c question).</li><li>**Opaque paths:** G-buffer and visibility score within 0.0003 of each other on every fixture (no-AA, TAA then blur, blur then TAA; C7a shader), so the later rounds ran on the visibility path.</li><li>**D-C7a: motion blur stays after TAA (default).** Blur before TAA was built to decide this (`--motion-blur-order before-taa`: the blur reads `scene.color` into `motion-blur.pre-taa-color`, the resolve reads that; its noise then varies per frame for TAA to integrate; graph contract test). Evidence: before is 4–14% lower on the fast fixtures (TF-pan 0.0061, MB-strafe 0.0280, MB-car 0.0275), 3% higher on TF-disocclude, equal on TF-reactive. It is not taken because 32 samples after TAA close most of the gap (TF-pan 0.0062); before TAA, exposure would meter blurred colour (against D-C8c) and the TAA history would hold blur; and temporal upscalers (the DLSS-class / TAAU path of hybrid ray tracing) take unblurred input and are followed by motion blur. The option stays for evidence runs (CLI only). **Defect found on the way:** the TAA resolve reads scene-colour alpha as its reactive mask; the blur wrote alpha 1, which made blur-before-TAA lose the mask (TF-reactive 0.0143 → 0.0152). The blur now carries alpha.</li><li>**Known limitation (deferred):** transparent surfaces write no velocity (M9.3), so moving glass and particle cards stay sharp while the shutter smears them (TF-reactive: blur changes nothing). A transparent velocity option (per material, above a coverage threshold) is a later slice, not C7.</li><li>**Remaining visible differences:** rotation is reconstructed along straight lines, so wheel spokes blur slightly less than the arcs of the reference; faint stripe residue in fast-moving grilles.</li><li>**Verification:** 0 validation messages in every candidate run (blur on, both orders); frozen `m9c-c7b-vis` / `-gb` byte-identical to `m9c-c3g-*` (44/44), 0 validation and 0 sync messages; `ProductionGraphContractTests` (order), `BenchmarkManifestTests` (rolling motion, the motion manifest's content hashes), CLI parity (133 flags); Release and Debug 143/143.</li></ul> | `out/m9/captures/c7b-ref/c7b-scores.{txt,json}`; kept for C7c: `c7b-ref`, `c7b-taa-nomb`, `c7b3-taa-after16` |
| 2026-12-16 | **C7c: motion-blur optimisation ladder.** Each step scored against the C7b shutter references (`Evaluate-MotionBlur.py`) and costed with GPU timestamps in hidden runs (new `tools/m9c/Run-MotionBlurCost.ps1`: TF-pan, MB-strafe, MB-car looping through their motion, 1200 frames, 3 interleaved rounds, median of the `gpu.post.motion_blur` medians). Hidden presentation leaves the GPU partly idle and downclocked (TAA reads 0.21 ms), so these costs rank steps; absolute cost is C7d's visible-window admission.<ol><li>**Still-tile early-out:** already in C7a.</li><li>**Packed motion (restructure):** the tile pass stores each pixel's half-vector and view distance (`motion-blur.packed`, RGBA16F, scene extent, transient and alias-eligible: 66 MB at 4K); the gather reads one texel per tap instead of depth twice, velocity and matrix work. Scores identical to C7b; cost barely moved (TF-pan 0.58 → 0.51 ms), which showed the taps' colour footprint is the cost.</li><li>**Footprint cap (taken for both qualities):** the anisotropic colour footprint capped at 4 probes scores within 0.0002 of 16 on every fixture at about 20% less cost (MB-car 1.14 → 0.91 ms, MB-strafe 0.99 → 0.87 ms); plain bilinear (cap 1) halves the cost but brings back the C7b error (TF-pan 0.0070 → 0.0080, MB-strafe 0.0302 → 0.0316).</li><li>**Uniform-neighbourhood fast path** (optimised quality): each tile stores how far its vectors are from its longest; the neighbour pass bounds the 3 × 3 neighbourhood's spread around the dominant vector (triangle inequality). Where every vector is within 0.5 px + 2% of it (a pan, anything moving as one), the shutter's result is the plain average along the motion, so the gather drops the depth and velocity work.</li><li>**Taps by blur length** (optimised): the tap count is cut so a line's taps are at most about 3 px apart (even, at least 4, at most the setting); the optimised quality also caps the footprint at 2 probes.</li><li>**Half resolution: not taken.** The plan allows it only where measured invisible; it risks silhouettes, and the optimised cost does not yet call for it. It returns if gate 3's budget requires it.</li></ol>**Result** (blur pass, 16 taps; C7b → full → optimised): TF-pan 0.58 → 0.52 → **0.20 ms**; MB-car 1.12 → 0.91 → **0.49 ms**; MB-strafe 0.98 → 0.87 → **0.58 ms**. Error where blur matters, full → optimised: TF-pan 0.0071 → 0.0075, MB-car 0.0282 → 0.0287, MB-strafe 0.0304 → 0.0309, TF-disocclude 0.0192 → 0.0193, TF-reactive unchanged; side by side the two are indistinguishable (strafe grille, rolling wheel).<ul><li>**Controls:** `MotionBlurSettings::quality` `Full` (default until gate 3) or `Optimized`: CLI `--motion-blur-quality full|optimized` (134 flags), project settings `motion_blur.quality`, editor Project Settings > Post "Optimized reconstruction". Push constants 48 → 64 B. Recommendation for gate 3: Optimized as the default, Full kept for stills and capture.</li><li>**Verification:** 0 validation messages in every capture with blur on (both qualities); frozen `m9c-c7c-vis` / `-gb` byte-identical to `m9c-c3g-*` (44/44), 0 validation and 0 sync messages; `ProductionGraphContractTests` (packed transient), `ProjectSettingsFileTests` (motion-blur round trip with quality), CLI parity; Release and Debug 143/143.</li></ul> | `out/m9/cost/c7c-*/summary.txt`, `out/m9/captures/c7c2-*` (summaries) |
| 2026-12-16 | **C8a: depth of field (reference implementation) and the aperture-accumulation ground truth.**<ul><li>**Graph:** two compute passes, declared only when on, after `post.exposure.adapt` (exposure meters the pre-DoF colour, D-C8c) and before motion blur (D-C8a: on the TAA-resolved colour; a defocused surface's motion then blurs its defocused image). `post.depth-of-field.setup` reads the resolved colour and `depth.opaque` and writes `depth-of-field.coc` (R16F signed radius), `.half-color` / `.quarter-color` (RGBA16F box prefilters), `.tile-max` / `.neighbor-max` (RG16F largest near and far radius per K × K tile); `post.depth-of-field.gather` samples them and writes `depth-of-field.color` (RGBA16F). Two passes because the gather samples images the setup writes as storage. All transients are whole-resource writes (alias-eligible). Motion blur reads `depth-of-field.color` when both are on; `postSceneColor` (bloom, output, `SceneResolved` captures) is the last of them. Off, the graph is exactly the previous one.</li><li>**Shaders** `depth_of_field_setup.comp` (circle of confusion and tiles, prefilter, neighbour max) and `depth_of_field_gather.comp`. Thin lens: radius = A f / (2 (s − f)) × H / h × (1 − s / z), A = f / N, with the focal length from the projection's vertical field of view on the camera's sensor height (so it always matches the image), signed (near negative), clamped to the maximum radius. The gather is a scatter-as-gather over rings (1 + 4 R (R + 1) taps over the neighbourhood's largest radius; fixed pattern, no noise after TAA): each tap asks whether its own bokeh (the aperture polygon from blades, curvature and rotation, inverted for the near field as a real lens images it) covers the pixel. Near field: coverage / area into a colour and an opacity (the share of the pixel the near discs cover), composited over the rest, so foreground bokeh bleeds over sharp background and stays semi-transparent at its own edges. Far field and in focus: coverage / area with the radius limited to the centre's own when the tap is behind it (blurred background never spreads over a nearer, sharper surface); under a near-field centre the far taps reconstruct the hidden background. Weights 1 / bokeh area in scene-linear (highlights keep their energy). Each tap's colour comes from the level whose texels match the tap spacing (full, half, quarter; blended), so a tap stands for its share of the disc rather than point-sampling it.</li><li>**Lens inputs:** the active camera's, when its true settings drive depth of field (`physicalDepthOfFieldOf`: f-number, focus distance, sensor height, blades, curvature, rotation, the camera's strength); otherwise no blur. The editor camera's Lens popup gained focus distance, blades, curvature, rotation, "Drive depth of field" and its strength (scene cameras had them since C1).</li><li>**Controls:** `DepthOfFieldSettings { enabled = false (M9c goal 6), strength 1, maximum radius 32 px (= the tile size), 8 rings }`. CLI `--depth-of-field off\|on`, `--depth-of-field-settings STRENGTH,MAX_RADIUS,RINGS`; project settings `depth_of_field`; editor Project Settings > Post "Depth of field". Runtime switching rebuilds the graph only for on/off or a new radius (`IRenderBackend::setDepthOfField`). The measurement routes pin `--depth-of-field off`.</li><li>**Ground truth (harness only):** `--qualification-lens F,FOCUS,BLADES,CURVATURE,ROTATION` gives the free camera a lens that drives depth of field only; `--benchmark-aperture-samples N` (with a hold frame) moves the held camera to stratum (k × P) mod N of N area-uniform aperture points (a Fibonacci lattice mapped onto the gather's aperture shape) and shears the projection by offset / focus (new `AppCamera` / `RenderCamera::lensShift`, an off-axis lens shift; zero leaves the matrix bit-identical) so the focus plane stays fixed. The aperture radius is A s / (2 (s − f)), so a point at depth z sweeps exactly the gather's thin-lens circle of confusion. `--capture-accumulate` averages a capture range in the engine (one image, no per-frame files; `Run-TemporalCaptures -Reference -Accumulate`), so 256-sample 4K references need no disk. New tools `tools/m9c/Run-DepthOfFieldEvaluation.ps1` and `Evaluate-DepthOfField.py` (adds an energy ratio and PNG export); `Run-MotionBlurCost.ps1` takes `-Ranges`.</li><li>**First comparison** (MB-strafe held at frame 300, 7 blades, f/1.4, 256-sample references; error where defocus matters, tone-mapped RMSE, TAA without → with depth of field): focus on the wall at 10 m (thin posts at 2.5 m bleed over it, radius −8 px) 0.0651 → **0.0125**; focus on the posts at 2.5 m (background radius 6–8 px) 0.0897 → **0.0085**; focus at 1.2 m (background radius about 20 px, quarter-resolution taps) 0.1103 → **0.0054**. Energy where defocus matters within 2% of the reference (as the unblurred frame). The in-focus posts stay crisp with no background halo; the near posts' bleed and the large far discs match by eye. The remaining error sits on the 7 m grille's thin bars (TAA's own thin-bar aliasing against the 256-phase reference) and silhouette lines. G-buffer and visibility paths score identically.</li><li>**Cost (reference quality, for C8c):** hidden native-4K runs, GPU timestamps (`Run-MotionBlurCost.ps1 -Ranges depth_of_field,taa`, MB-strafe and MB-car in motion, 2 rounds): setup 0.08 ms; gather 6.1–10.5 ms (289 taps per blurred pixel, each with trigonometry for its direction and aperture radius and up to three colour reads; in-focus pixels next to blur gather too, since the radius is the neighbourhood's). This is the reference the ladder starts from: precomputed tap tables (no per-tap trigonometry), rings bounded by the radius, the in-focus early-out per pixel, then the gather/scatter split and reduced resolution where measured invisible.</li><li>**Verification:** 0 validation messages with depth of field on (both opaque paths); frozen `m9c-c8a-vis` / `-gb` (depth of field off) byte-identical to `m9c-c3g-*` except F4-woit's weighted-OIT order class, within its tolerance as always (44/44), 0 validation and 0 sync messages; `ProductionGraphContractTests` "depth of field declaration" (absent when off; reads, order, metering on the pre-DoF colour, tile / half / quarter extents, motion blur reading its colour); `QualificationHarnessTests` "aperture sampling" (shape area = the polygon's, points inside, centred, area-uniform); `ProjectSettingsFileTests` (round trip); CLI parity (139 flags); Release and Debug 143/143.</li></ul> | `out/m9/captures/c8a-ref{A,B,C}`, `c8a-taa{A,B,C}` (kept for C8b/C8c), `out/m9/cost/c8a-cost/summary.txt` |
| 2026-12-16 | **C8b: depth-of-field evaluation; D-C8a settled (before TAA); TAA keeps still defocused history; three fixes.**<ul><li>**New fixture DOF-lab** (`tools/m9c/Generate-DepthOfFieldAssets.py`, `assets/benchmarks/m9c/dof-manifest.v1.json`, hash-pinned, engine-authored; model `dof-lab` in `M9Fixtures.ps1`): a still view down −z at dusk (3000 lux) with, in depth, a 4 cm pole and 2 cm rail 1.2 m away crossing the car body's left edge (6 m), the M9 grille and fine wires at 9 m, a 9 × 3 grid of 64 / 512 / 4096-nit spheres about 4, 2.4 and 1.2 px across at 15 m, and a dark wall at 20 m. The gate scene (`G-static`, `G-occluded`; local third-party cars, not committed) is now selectable by name in `Run-TemporalCaptures.ps1` (multi-model artifacts) and `Run-DepthOfFieldEvaluation.ps1` (`-Warmup 500 -HoldFrame 600`).</li><li>**Cases** (references: 1024 aperture × jitter samples on DOF-lab, 256 on the gate; scored by `Evaluate-DepthOfField.py`, which gained `--region` for the highlight grid's energy): DOF-lab at f/1.4 focused on the car (pole radius −23 px over its edge), on the pole (far discs 24–28 px), on the highlights (pole −27 px), and a 5-blade, 0.6-curvature, 15°-rotated lens at f/2; gate focus pull at 4, 9 and 13.5 m (f/1.4); gate-occluded at f/0.7 focused on the cars (the wall in front blurs over them).</li><li>**Finding 1, decisive (D-C8a):** after TAA, the resolve has already removed most of the energy of small bright features (its history clamp drops what some jitter phases miss): the highlight grid kept 0.09 of the reference's energy (by row: 0.51, 0.09, 0.007), so every bokeh came out dim, round and ringed, and depth of field could not recover it. **Depth of field now runs before TAA by default** (`--depth-of-field-order before-taa\|after-taa`, CLI evidence option as for motion blur; `post.depth-of-field.*` reads `scene.color` into `depth-of-field.pre-taa-color`, ahead of a pre-TAA motion blur; the resolve reads it). Its rings are rotated and offset radially per pixel and per frame (interleaved gradient noise on the jitter index), which TAA integrates into continuous discs.</li><li>**Finding 2 (fixed): discs of the smallest highlights flickered before TAA.** A 1.2 px sphere is absent from the raster in some jitter phases; the resolve then clipped its history to the disc-less frame (energy 0.87–1.08 frame to frame, whole discs popping). Depth of field now marks opaque defocused pixels with alpha 2 + amount (alpha is otherwise a revealage in [0, 1]); a TAA resolve variant (`taa_resolve_defocus_comp.spv`, `-DIRIDIUM_TAA_DEFOCUS=1`, bound only when depth of field runs before TAA) keeps still defocused history (the unclipped history weighted by defocus × stillness; the luma-jump test no longer counts there). Moving pixels keep the normal clip. Over 16 frames the highlight rows hold 0.97 / 0.96 / 0.86 of the reference with temporal variation 0.0005, the same as after TAA (0.016 without the mark). The default resolve's SPIR-V is byte-identical to before (a first version inside the default shader shifted 2 pixels by 0.0003 through the compiler; hence the variant).</li><li>**Finding 3 (fixed): a bright dot at the centre of each highlight's disc:** the centre tap used the full-resolution colour while the others used the prefiltered levels; a blurred centre now uses the same prefiltered colour.</li><li>**Result** (error where defocus matters; after TAA → before TAA; highlight-grid energy in brackets): lab car 0.0276 → **0.0227** (0.09 → **0.64**); lab pole 0.0544 → 0.0576 (0.09 → **0.90**; the rise is the reference's own speckle on the 4096-nit row); lab far 0.0201 → 0.0200 (highlights in focus: 0.31, TAA's own sub-pixel loss); lab shaped 0.0439 → **0.0395** (0.09 → **0.86**, crisp 5-sided rounded discs); gate 4 m 0.0108 → **0.0071**; gate 9 m 0.0325 → 0.0325; gate 13.5 m 0.0487 → 0.0490 (both dominated by chrome glints TAA loses before any blur); gate-occluded 0.0022 → 0.0023. TAA without depth of field: 0.073–0.139 on the lab, 0.045–0.076 on the gate. A moving shot (MB-strafe mid-pan, focus 10 m) shows no trails before TAA.</li><li>**Evidence tooling fix:** capture readbacks now use host-cached memory where the device has it (`VulkanQualificationExtension::createReadback`); reading a 4K float capture from write-combined memory took about 0.6 s, so a 1024-sample reference took 12 minutes (now about 2.5). Capture bytes are identical.</li><li>**Not done, by owner decision (2026-12-16):** cost and optimisation (C8c, C8d) wait for the go-ahead at the end of the milestone. The reference gather is heavy (C8a: 6–10 ms in hidden runs).</li><li>**Verification:** 0 validation messages in every candidate (both orders); TAA without depth of field byte-identical (DOF-lab capture hash, default TAA SPIR-V); `ProductionGraphContractTests` (order before TAA, chained with a pre-TAA motion blur); `BenchmarkManifestTests` (the DoF manifest's content hashes); CLI parity (140 flags); frozen `m9c-c8b-vis` / `-gb` byte-identical to `m9c-c3g-*` except F4-woit's weighted-OIT order class within its tolerance (44/44), 0 validation and 0 sync messages; Release and Debug 143/143.</li></ul> | `out/m9/captures/c8b-ref-*`, `c8b-taa-*` (kept for C8c); candidates pruned to summaries |
| 2026-12-16 | **C9a: vignette, chromatic aberration and film grain; the lens volume component.**<ul><li>**Where:** all three in the output transform, in a variant of `output.frag` (`output_lens_frag.spv`, `-DIRIDIUM_LENS=1`) bound only while an effect is active, with its own pipeline layout (208-byte push block; the default keeps 144). The default output SPIR-V is byte-identical to before. Order in the variant: chromatic aberration in the scene read → bloom → exposure → vignette → grain → volume grade → table, as planned.</li><li>**Natural vignette:** cos⁴ of the field angle (from the projection) times the optical (cat's-eye) vignetting: the aperture stop, radius min(1, 1.4 / N) of the barrel's clear opening, clipped by that opening displaced by 0.6 tan θ (`renderer/rhi/LensEffects.h`, the shader's CPU twin). It follows the view camera's true settings (`drive_vignette`, `vignette_strength`; `PhysicalLensInputs` through `physicalLensOf`), so it is off by default. At a 40° vertical field of view on 16:9 the corner falls 1.27 stops at f/5.6 (cos⁴ alone) and 1.74 at f/1.4. Editor: the viewport Lens popup gains Drive vignette and its strength.</li><li>**Stylistic vignette:** exp2(−stops · r^falloff), r = 1 at the corner, roundness 1 circular, 0 following the frame's aspect.</li><li>**Lateral chromatic aberration:** 3–16 samples across the spectrum, each magnifying the scene about the centre by ±0.3% × strength at the spectrum's ends; per-channel spectral weights normalised over the samples, so neutrals stay neutral and the centre is unchanged.</li><li>**Film grain:** a log-exposure perturbation on the exposed scene (before grade and operator, so SDR and HDR match), σ = intensity × 0.5 stops / (1 + response · L / 0.18), mean exposure preserved (−σ² ln2 / 2), unit-variance per-channel triangular noise (PCG3D) blended mono → colour, smooth value noise at cells of size × height / 1080 px with exact variance restoration, keyed by the application frame (deterministic).</li><li>**Controls:** `LensEffectsSettings` (all off): CLI `--lens-vignette off\|STOPS,FALLOFF,ROUNDNESS`, `--lens-chromatic-aberration off\|STRENGTH,SAMPLES`, `--lens-grain off\|INTENSITY,SIZE,COLOUR,RESPONSE` (pinned off on the measurement route), evidence `--qualification-vignette STRENGTH` (evidence cameras never vignette without it; 144 flags); project settings `lens_effects`; Project Settings > Post "Lens effects". **Volumes:** new component `iridium.component.post_lens` (`PLN1`, v1: override vignette (stops, falloff), chromatic aberration, grain (intensity, size), flare intensity) on volumes and cameras; overrides start from the project's effective values (an effect switched off has strength 0), so a volume can switch one on locally. Contract supersession `m9c_c9Supersession` for the registry change.</li><li>**Checks** (`tools/m9c/Evaluate-LensEffects.py`, DOF-lab, identity operator, 8-bit SDR captures, validation on): stylistic vignette ratio within 0.006 mean (0.034 max, 8-bit quantisation) of its formula; natural vignette within 0.005 (f/1.4) and 0.006 (f/5.6); grain σ per luminance band 0.243 / 0.235 / 0.214 against 0.242 / 0.233 / 0.214, mean linear ratio 0.998–1.001, frame-to-frame correlation 0.003, a repeated frame identical; chromatic aberration splits the highlights into spectral fringes (few samples show as discrete copies on sub-pixel highlights at high strength; more samples smooth them). 0 validation messages.</li><li>**Verification:** frozen `m9c-c9a-vis` / `-gb` byte-identical to `m9c-c8b-*` (F4-woit within its order class against `m9c-c0-*`), 0 validation and 0 sync messages; unit tests: `PostProcessResolveTests` (lens blending, the lens terms), `ProjectSettingsFileTests`, CLI parity, registry and editor descriptor counts, `ShaderOwnershipTests` (the variant shares output.frag); Release and Debug 143/143. Cost not measured (owner, 2026-12-16).</li></ul> | `out/m9/captures/c9a-*` (`c9a-scores.json`) |
| 2026-12-16 | **C9b: lens flare (ghosts and diffraction starburst); D-C9b.**<ul><li>**Graph:** `post.lens-flare.chain` (compute: prefilter of the post colour, bloom's input, at full resolution into `lens-flare.chain` level 0 at a quarter of the scene, keeping only light above the threshold in exposed units with a soft knee, as bloom's; then 2 × 2 box downsamples to 6 levels, barriers inside the pass) and `post.lens-flare` (compute: the gather into `lens-flare.color`, which the output's lens variant adds before exposure, binding 9). Both whole-resource writes; declared only while the flare is on (`IRenderBackend::setLensEffects` rebuilds the graph for on/off).</li><li>**Ghosts** (`lens_flare.comp`): eight fixed ghosts of the scene, each mirrored through the optical centre at a magnification s (−2.1 to +1.4) and spread over the aperture's shape at a defocus radius ρ (2–12% of the height × ghost size): ghost(p) = T / s² · mean over the aperture polygon of L(c + (p − o − c) / s), so a source of energy E puts T · E into its ghost (37 taps on 3 polygon rings, chain level by tap spacing, light outside the frame faded to zero). Shares T of 0.3–1.5% (an older lens's; modern coatings are far below and show only the sun) and a coating tint each.</li><li>**Starburst:** straight-edge Fraunhofer diffraction, spikes along the blade normals (N for even blade counts, 2N for odd, none for a round aperture), I = λ / t² from 1.5 chain texels out (the core is the image itself), 16 taps per spike at the chain level of their spacing, normalised so the spikes carry 2% × starburst of the light above the threshold, weakened by blade curvature (1 − c)².</li><li>**Aperture:** the camera's blades, curvature and rotation when its true settings are on (`PhysicalLensInputs` gains the aperture); otherwise the flare's own blades and rotation.</li><li>**Controls:** `LensEffectsSettings` flare fields (off): CLI `--lens-flare off\|INTENSITY,THRESHOLD,GHOSTS,GHOST_SIZE,STARBURST,LENGTH,BLADES,ROTATION` (145 flags; pinned off on the measurement route), project settings, Project Settings > Post "Lens flare"; volumes override its intensity (the `post_lens` component's flare group).</li><li>**Findings while building:** (1) reading the bloom chain (the plan) gave no ghosts from small highlights with a threshold and a whole-scene veil without one: D-C9b. (2) The flare's chain, written and read inside one pass, had no sampled usage (`VUID-VkWriteDescriptorSet-descriptorType-00337`); the gather became its own pass so the graph declares the chain sampled. (3) **Tooling:** `Run-TemporalCaptures.ps1` counted `[Validation]` lines in the engine's stdout only, but the layer writes to stderr, so those runs reported 0 while 11 messages were in `.log.err`; it now counts both. The kept `.err` files of every earlier M9c capture directory (55) contain no validation lines; pruned runs cannot be rechecked. (`Run-FrozenCaptures` and `Run-ColorCaptures` merge stderr and were unaffected.) (4) A first starburst normalised over its core put nearly all its energy at the source, a soft halo; the spikes now start 1.5 texels out.</li><li>**Look** (DOF-lab, hidden captures, 0 validation messages counted from both streams): the highlight grid's ghosts appear mirrored through the centre in coating colours (amber, magenta, blue); with the camera's 5-blade, 0.3-curvature aperture at f/2.8 the starburst forms a 10-point star and weakens; 6 blades give 6 spikes. **Limits for gate 4 and the optimisation step:** at a quarter of the scene the spikes are soft (about 8 px wide at 4K) and the ghosts of extended sources are soft blobs; a sharper starburst (half resolution or a streak filter) is a candidate. Threshold 0 shows the mirrored scene as a faint veil, as intended.</li><li>**Verification:** `ProductionGraphContractTests` "lens flare declaration" (absent when off; reads, writes, order, extents, independent of bloom), CLI parity, `ProjectSettingsFileTests`, `ViewCameraResolveTests` (`physicalLensOf`). Release and Debug 143/143; frozen `m9c-c9-vis` / `-gb` (every lens effect off) byte-identical to `m9c-c9a-*` (F4-woit within its order class), 24/24 runs with 0 validation and 0 sync messages. Cost not measured (owner, 2026-12-16).</li></ul> | `out/m9/captures/c9b-*` |
| 2026-12-16 | **C8c: depth-of-field optimisation ladder; Full and Optimized qualities.** Each step scored against the C8b aperture references (all eight cases: DOF-lab car / far / pole / shape, gate at 4 / 9 / 13.5 m, gate occluded) and costed with GPU timestamps in hidden native-4K runs (`Run-MotionBlurCost.ps1 -Ranges depth_of_field`, DOF-lab and MB-strafe through a f/1.4 lens focused on the car at 6 m, or at 1.2 m so the whole background blurs 24–28 px; 2–3 interleaved rounds). Hidden presentation leaves the GPU partly idle, so these costs rank steps; absolute cost is C8d's visible-window admission.<ol><li>**No per-tap trigonometry:** each ring's directions advance by a fixed rotation, and the aperture's radius comes from a 256-direction table built once per workgroup, read at the tap's known angle (no `atan`, no `cos`). Car case 10.4 → 7.8 ms; the background-blur case did not move: it is bound by texture reads, not arithmetic.</li><li>**Gather radius bounded by what can reach the pixel:** behind a far or in-focus pixel a tap spreads no further than that pixel's own blur, and a far-field tap in front of it is nearer the focus, so its blur is smaller; only near-field bokeh (the neighbourhood's largest near radius) or a near-field centre (reconstructing the hidden background) needs the neighbourhood's far radius. Reach = max(near max, min(far max, own radius + 1)).</li><li>**Rings by radius:** taps at least a pixel apart (up to the setting's rings), so narrow blurs take few taps. Car case 7.7 → 4.9 ms.</li><li>**Low-resolution radius reads:** a tap that reads the half or quarter colour level takes its circle of confusion from the half level's alpha (the setup's prefilter now stores the 2 × 2 block's mean radius there) instead of the full-resolution radius texture (scattered reads 2–4 px apart thrash the cache at 4K): background case −3 ms.</li><li>**Only the colour levels a tap blends are read:** `tapColor` fetched the full-resolution colour for every tap, even those blending the half and quarter levels. Background case 21.2 → 14.8 ms.</li></ol>Steps 1–5 are **Full** quality: scores equal to C8b (lab car 0.0227 → 0.0225, far 0.0200 → 0.0209, pole and shape equal, gate 9 m 0.0325 → 0.0304, gate 13.5 m 0.0490 → 0.0465, the rest equal).<ul><li>**Optimized quality** (`DepthOfFieldSettings::quality`, `--depth-of-field-quality full\|optimized`, project settings `depth_of_field.quality`, Project Settings > Post "Optimized gather"; graph-shaping): a new pass `post.depth-of-field.gather-half` gathers at half resolution (one invocation per 2 × 2 block: the half level's colour and mean radius; taps at least two pixels apart; three quarters of the rings, measured 40% cheaper with the same-looking discs) into `depth-of-field.half-defocused` (RGBA16F: colour, the block's radius; transient). The gather's composite variant gives a pixel the half-resolution result, upsampled bilinearly with weights by circle-of-confusion similarity, when it is strongly defocused (radius ≥ 6 px) or lies under wide near-field bokeh (near radius ≥ 6 px); sharp and lightly blurred pixels keep the full-resolution gather. Shader variants of `depth_of_field_gather.comp`: `_half` (`IRIDIUM_DOF_HALF`) and `_composite` (`IRIDIUM_DOF_COMPOSITE`). On the half path the TAA defocus mark comes from the pixel's own blur only (the near opacity is not known there; an unmarked pixel keeps TAA's normal clip).</li><li>**Result** (gather + half gather, ms, DOF-lab / MB-strafe; C8b reference → Full → Optimized): f/1.4 focused on the car 10.4 / 9.6 → 3.5 / 3.9 → **2.7 / 1.4**; f/1.4 at 1.2 m (whole background 24–28 px) 21.9 / 21.7 → 14.8 / 14.9 → **2.6 / 2.3**; f/4 focused at 6 m: Full 1.6 / 0.5, Optimized 0.6 / 0.6. Setup 0.07 ms.</li><li>**Optimized error** (tone-mapped RMSE where defocus matters, Full → Optimized): lab car 0.0225 → 0.0233 (the sharp car seen through the pole's bleed at half resolution; side by side not visible), far 0.0209 → 0.0206, pole 0.0576 → 0.0590, shape 0.0394 → 0.0439 (the widest discs: slightly softer pentagon edges), gate 4 / 9 / 13.5 m and occluded unchanged (0.0072 / 0.0304 / 0.0465 / 0.0023).</li><li>**Recommendation for gate 3:** Optimized as the default (Full's worst case is about 15 ms at 4K), Full kept for stills and capture. The default stays Full until gate 3.</li><li>**Verification:** 0 validation messages in all 96 candidate captures; `ProductionGraphContractTests` (the half pass: absent at Full; reads, writes, order, half extent, transient), `ProjectSettingsFileTests` (quality round trip), CLI parity (146 flags); Release and Debug 143/143; frozen `m9c-c8c-vis` / `-gb` (depth of field off) byte-identical to `m9c-c9-*` except F4-woit within its order class (against `m9c-c0-*`), 0 validation and 0 sync messages.</li></ul> | `out/m9/cost/c8c-*/summary.txt`, `out/m9/captures/c8c-full-*`, `c8c-optF-*` |
| 2026-12-16 | **C7d: motion-blur admission (Full and Optimized).** Five-process admissions (`Run-FeatureAdmission.ps1 -RequireQuiet -WindowMonitor 0`, visible 4K window on the AW3225QF, display held awake; A = TAA, B = TAA + motion blur), on T-F1-all, T-F5-hetero and, new, the motion fixtures as routes (`Run-FeatureAdmission.ps1` now accepts the M9 temporal and M9c motion / depth-of-field fixtures by name: T-TF-pan, T-MB-strafe, T-MB-car, T-DOF-lab). Blur pass / GPU frame delta, ms (5/5 pairs each): **Full** T-F1 0.13 / +0.10, T-F5 0.16 / +0.13, TF-pan 0.52 / +0.55, MB-car 0.92 / +0.97, MB-strafe 0.88 / +0.89; **Optimized** T-F1 0.13 / +0.10, T-F5 0.16 / +0.13, TF-pan **0.20 / +0.22**, MB-car **0.49 / +0.52**, MB-strafe **0.58 / +0.61**. 0 allocations and 0 drains in every run. Optimized costs at most about 9% of the 6.94 ms budget on the fastest fixtures, at about 2% more error (C7c). The owner stopped the following C8d / C9 batch as too long; it was rerun trimmed (next entry). | `out/m9/timing/m9c-c7d-mb-full`, `m9c-c7d-mb-opt` |
| 2026-12-16 | **C8d and C9 admissions, trimmed protocol.** Owner, 2026-12-16: do the minimum that stays accurate in timing runs (the five-process, 500 + 10,000-frame protocol took about an hour for these effects). `Run-FeatureAdmission.ps1` now defaults to 3 processes per side (A,B,B,A,A,B, `-ProcessesPerSide`), 300 warm-up + 2,000 frames, one route per effect; checked on the C7d data first (3 vs 5 per side within 0.01 ms of GPU-frame B − A on all 10 routes; a 512-frame sample within ~0.03 ms of 10,000 frames); `FRAME_BUDGET.md`'s evidence tier updated. All six admissions took 8.2 minutes. Visible 4K window on the AW3225QF, `-RequireQuiet`; A = TAA, B adds the effect; run-median spread under 0.03 ms on every side; 0 allocations and 0 drains in every run; B slower in 3/3 pairs everywhere. Pass ms / GPU frame delta ms:<ul><li>**Depth of field, T-DOF-lab** (setup 0.07 ms in all): f/1.4 focused at 1.2 m (whole background 24–28 px), Full: gather **14.77 / +14.81**; Optimized: half gather 2.19 + composite gather 0.33 / **+2.57**. f/4 focused at 6 m, Full: gather 1.58 / +1.66; Optimized: 0.15 + 0.46 / **+0.73**. These confirm C8c's hidden-run ranking (Full worst case about 15 ms; Optimized about 2.6 ms).</li><li>**Lens output effects, T-F1-all** (vignette 1, chromatic aberration 0.5, grain 0.3): the output transform 0.05 → 0.19 ms, GPU frame **+0.14**.</li><li>**Lens flare, T-DOF-lab** (C9b defaults): flare 0.58 + chain 0.03 ms, GPU frame **+0.62**.</li></ul> | `out/m9/timing/m9c-c8d-dof-{wide,typ}-{full,opt}`, `m9c-c9-lens-output`, `m9c-c9-lens-flare` |
| 2026-12-16 | **Owner gate 3 approved.** Optimized is the default quality for motion blur and depth of field (`MotionBlurSettings::quality`, `DepthOfFieldSettings::quality`); Full stays selectable (CLI `--motion-blur-quality full`, `--depth-of-field-quality full`, project settings, editor checkboxes) for stills and capture. Budget lines, each off by default and reported on its own outside the 6.94 ms table: motion blur 0.60 ms, depth of field 0.75 ms typical / 2.60 ms worst case (f/1.4), vignette + chromatic aberration + grain 0.15 ms, lens flare 0.65 ms (`FRAME_BUDGET.md`). Project files that already store `quality: full` (the editor writes every field) keep Full until changed. Tests: CLI parity and project-settings round trip now select Full (the non-default). | `FRAME_BUDGET.md` |
| 2026-12-17 | **Owner gate 4 passed: eye check on the reference display.** `tools/m9c/Run-EyeCheck.ps1` showed eleven cases live, full screen at native 4K on the AW3225QF in HDR10 (Iridium Neutral, Windows peak 460 nits; TAA, auto exposure, bloom; the product picture, not the measurement route's pinned SDR output): motion blur off / Optimized / Full on MB-car, Optimized on MB-strafe; depth of field on DOF-lab at f/1.4 focused on the car (Optimized and Full), the worst case focused on the pole at 1.2 m, a 5-blade f/2 aperture; the gate cars at f/1.4 focused at 9 m; vignette, chromatic aberration and grain on the gate scene; lens flare on DOF-lab. Owner verdict: all looks good. **Limit, disclosed to the owner:** the fixtures' own run length (600 or 2,000 frames) closed each case after 2–7 seconds instead of at Esc; the owner accepted the gate on that viewing. The launcher now passes `--frame-limit 0` so cases stay until Esc (`1789ff2`); a hidden smoke run of all eleven cases exits cleanly with 0 error lines. | `out/m9/eye-check/case*.log` |
| 2026-12-17 | **C10: qualification and hand-off.** Plain terms: prove every effect on the second opaque path, prove that turning every effect off changes nothing, and write the report and the M9d brief.<ul><li>**Admissions on the `gbuffer` fallback** (trimmed protocol, 3 processes per side, 300 + 2,000 frames, visible 4K window on the AW3225QF, `-RequireQuiet`; A = TAA, B adds the effect at its default Optimized quality; 30 processes, 5.3 minutes). GPU frame B − A (pass ms), visibility path from C7d / C8d / C9 in brackets: motion blur MB-car **+0.48** (blur 0.48) [+0.52]; depth of field f/4 at 6 m **+0.72** (setup 0.07, half 0.15, composite 0.45) [+0.73]; f/1.4 at 1.2 m **+2.59** (half 2.19, composite 0.33) [+2.57]; lens output T-F1-all **+0.15** (output transform 0.05 → 0.19) [+0.14]; flare **+0.61** (0.57 + chain 0.03) [+0.62]. B slower in 3/3 pairs everywhere, run-median spread under 0.03 ms, 0 allocations, 0 drains, committed memory unchanged.</li><li>**TAA-off identity with every effect off:** frozen `m9c-c10-vis` and `m9c-c10-gb` (validation and sync validation, 0 messages, 0 hazards) byte-identical to `m9c-c3g-*` (F4-woit within its `woit-order` class). Against the pre-M9c `m9c-c0-*`: every scene capture identical; final-sdr differs only in C3's documented rounding shift (F5-point, F5-hetero, F6-probe, F6-probecap, max 1 code on both paths).</li><li>**Motion evidence on the `gbuffer` path** (hidden, validation, 0 messages; scored against the C7b shutter and C8b aperture references): motion blur Optimized tone-mapped error where blur matters TF-pan 0.0075, TF-disocclude 0.0193, TF-reactive 0.0143, MB-car 0.0287, MB-strafe 0.0309, equal to the visibility path's C7c scores; depth of field Optimized DOF-lab focused on the car 0.0233 (highlight energy 0.75) and on the pole 0.0590 (0.93), equal to `c8c-optF-*` to four decimals. One run with every effect on (motion blur, depth of field, vignette, chromatic aberration, grain, flare) on the `gbuffer` path: 0 validation messages.</li><li>**Hand-off check:** the plan's M9d hooks ("designed in now") were checked against source: most exist only in part (the display query and peak override exist; surround and calibration do not reach the operator; no Helmholtz-Kohlrausch metering slot; no colour-matching-function table; dispersion parsed but not rendered). No unused scaffolding was added; `M9c-to-M9d-handoff.md` lists what exists and what M9d adds, item by item.</li><li>**Docs:** completion report (below), `M9c-to-M9d-handoff.md`, `FRAME_BUDGET.md` (the `gbuffer` results under the camera-effect lines), `ROADMAP.md` (M9c Accepted, M9d Ready), `PROJECT_CONTEXT.md` (current direction).</li><li>**Builds and tests:** no source change since gate 3 (Release and Debug 143/143 there).</li></ul> | `out/m9/timing/m9c-c10-gb-*`, `out/m7r/captures/m9c-c10-*`, `out/m9/captures/c10-gb-*` |

## Completion report

**M9c is accepted (2026-12-17)** on `m9c-camera-post`: 68 commits from `717f78f` (plan) to
C10. The next lead starts from `docs/milestones/M9c-to-M9d-handoff.md`.

### Changed behaviour and architecture

- **Camera and volumes (C1).** A physical `CameraComponent` (aperture, shutter, ISO, focal
  length, sensor, focus, aperture shape); the active camera and view-through; physical
  exposure (EV100, D-C1b) beside auto-exposure; global and bounded post-process volumes
  (priority, weight, falloff) resolved in `PostProcessResolve` into `RenderFrame::post`.
  True camera settings are off by default; each drive has a switch and a strength.
- **Colour (C2–C6, ADR-0018).** HDR screenshots (JPEG XR, PQ PNG) and the
  colour-evaluation set; an engine-owned ACES 2 fitted to the display (peak from Windows,
  EDID or a setting), baked off the frame into a 192³ RGBA16F fitted-shaper atlas and
  published without a drain; the `IOutputOperator` interface with **Iridium Neutral as the
  default** (gamut focus 1, reference white 203 nits; ADR-0018 Amendment 1), ACES 2, AgX
  and Khronos PBR Neutral; scene-referred grading (white balance, ASC CDL, lift/gamma/gain,
  perceptual OKLab-family controls, `.cube` looks, presets) on the project, volumes and
  cameras, folded into the output table when settled; final-write dither.
- **Motion blur (C7).** Tile-based reconstruction from M9 velocity, after TAA (D-C7a),
  scored against a shutter-accumulation ground truth; Full and **Optimized (default,
  gate 3)**.
- **Depth of field (C8).** Thin-lens CoC with near and far fields and aperture-shaped
  bokeh, before TAA (D-C8a) with a TAA defocus-history variant, scored against an
  aperture-accumulation ground truth; Full and **Optimized (default)**: a half-resolution
  gather where blur reaches 6 px.
- **Lens effects (C9).** Natural and stylistic vignette, lateral chromatic aberration and
  scene-referred grain in the output pass's lens variant; ghost and starburst flare from
  its own thresholded chain (D-C9b); the `post_lens` volume component.
- **Measurement route** (`Get-M7REngineBaseArgs`) pins the Academy ACES 2 SDR table,
  dither off and every M9c effect off, so every earlier baseline stays comparable.

### Files and interfaces

New: `src/renderer/color/` (`Aces2`, `IridiumNeutral`, `CompatibilityOperators`,
`OutputOperator`, `ColorGrade`, `ColorScience`), `src/app/OutputLutService`,
`src/platform/DisplayCapabilities`, `src/assets/color/CubeLutImporter`,
`src/extraction/{ViewCameraResolve, PostProcessResolve}`, the camera and volume components,
`VulkanMotionBlurFeature`, `VulkanDepthOfFieldFeature`, `VulkanLensFlareFeature`,
`VulkanScreenshotFeature`; shaders `motion_blur.comp`, `depth_of_field_{setup,gather}.comp`
(`_half`, `_composite` variants), `lens_flare.comp`, `output.frag` lens variant,
`taa_resolve` defocus variant. Interfaces: `IRenderBackend::setOutputTransformLut` (shape),
`setLensEffects`, output screenshots; `RenderBackendConfig` motion-blur, depth-of-field and
lens settings; `project.settings.json` schema 2 (`output`, grade, effect groups). Tools:
`tools/color/*`, `tools/m9c/*`. 266 files changed; most added lines are engine-generated benchmark fixtures
(`assets/benchmarks/m9c`, chiefly the colour ramps).

### Per-effect cost against its line (native 4K, GPU frame B − A, ms)

| Effect | Line | Optimized, visibility / `gbuffer` | Full (visibility) |
|---|---:|---|---|
| Motion blur | 0.60 | +0.22 to +0.61 / +0.48 (MB-car) | +0.55 to +0.97 |
| Depth of field, f/4 | 0.75 | +0.73 / +0.72 | +1.66 |
| Depth of field, f/1.4 worst case | 2.60 | +2.57 / +2.59 | +14.81 |
| Vignette + CA + grain | 0.15 | +0.14 / +0.15 | — |
| Lens flare | 0.65 | +0.62 / +0.61 | — |

All are off by default and reported outside the 6.94 ms table (`FRAME_BUDGET.md`). The
colour work costs nothing per pixel beyond the output pass: the generated 192³ table is
5 µs faster than the pinned 128³ one, folded grades cost 0, dither +0.017 ms. Every
admission: 0 allocations, 0 drains. Protocol: five processes per side for motion blur
(C7d); three per side, 2,000 frames for the rest (owner decision 2026-12-16, validated on
the C7d data).

### Fidelity evidence

- **Colour** (gate 1 and 2 reports): ACES 2 matches the Academy tables by more than 10x
  the tolerance (SDR max 7.1e-6, HDR 6.7e-5 encoded); GPU = CPU within 0.58 SDR code and
  0.094% HDR10. Iridium Neutral (focus 1) at HDR 1000: luminance-matched chart ΔE ITP 0.85 mean
  against ACES 2's 6.47, neutral axis exact, nothing outside the display gamut. **Owner choice: Iridium Neutral,
  gamut focus 1** (gate 2).
- **HDR and SDR captures:** `out/m9c/gate1`, `out/m9c/gate2`, `out/m9c/hdr-screenshots`
  (JPEG XR, PQ PNG, SDR PNG), kept for the owner.
- **Motion blur** (tone-mapped error where blur matters, Optimized): TF-pan 0.0075, MB-car
  0.0287, MB-strafe 0.0309, against 0.091–0.097 with no blur; equal on both opaque paths.
- **Depth of field** (Optimized): DOF-lab car 0.0233 (highlight energy 0.75 of the
  reference; 0.09 if run after TAA), pole 0.0590 (0.93); equal on both paths; temporal
  variation of the highlight rows 0.0005 (C8b).
- **Owner eye check** (gate 4, AW3225QF, HDR10, Iridium Neutral at 460 nits): eleven
  cases passed. The cases closed after 2–7 s (fixture run length; launcher fixed); the
  owner accepted the gate on that viewing.
- **Identity:** TAA-off frozen set byte-identical with every effect off, on both paths,
  against `m9c-c3g-*`; against the pre-M9c `m9c-c0-*` only C3's accepted one-code shift
  in four final images.

### Memory

Generated output table: +28 MB persistent live (+50 MB peak while a table swaps).
Effect transients (packed motion 66 MB, depth-of-field half target, flare chain at a
quarter of the scene) are graph transients; committed memory was unchanged by every
effect in every admission.

### ADR and roadmap changes

ADR-0018 accepted (2026-12-14) and amended (Amendment 1, 2026-12-15: Iridium Neutral is
the default operator). Plan decisions D-C7a (motion blur after TAA), D-C8a (depth of field
before TAA) and D-C9b (own flare chain) settled by evidence. ROADMAP: M9c **Accepted**,
M9d **Ready**. FRAME_BUDGET: the optional camera and lens effect lines (gate 3) and the
trimmed admission protocol.

### Remaining risks and deferred work

- The M9d hooks the plan described are only partly built; M9d builds them (hand-off §5).
- Transparent surfaces write no velocity, so glass is not motion-blurred.
- D-C7b per-volume shutter angle; a depth-of-field volume group; a sharper flare starburst.
- C3 follow-ups (instant transport switch-back, mDCV primaries from the limiting gamut, a
  sidecar operator id, a C++ manifest test for the M9c fixtures, screenshots without grid
  and selection); the Khronos licence text before distribution.
- Wide-aperture depth of field costs 2.6 ms, over a third of the frame budget: the owner's
  accepted price, reported on its own line.
- T02's TAA non-determinism (pre-M9c) has a tolerance class but no root cause.

