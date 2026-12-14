# Prompt for the M9c Milestone Lead — Camera, Colour, and Post-Process Stack

Written by the director session on 2026-12-14. Paste everything below the rule into
a fresh Claude Code session opened on the Iridium Engine repository (Opus, high
reasoning effort recommended). Run it locally: the work needs MSVC, the Vulkan SDK,
the RTX 4090, the HDR display, and the local asset library.

---

You are the milestone lead for **Iridium Engine M9c — Camera and Post-Process
Stack**, including the core colour work of ADR-0018. Own it from audit through
implementation, verification, the completion report, and the M9c-to-M9d hand-off.
Continue slice to slice without waiting for prompts, except at the **owner gates**
below and for genuine blockers, product-intent decisions, or new third-party
libraries.

When you start each slice, first explain in plain language what it does and why,
then begin implementing it in the same turn. The owner wants to follow each slice
without reading the design.

## Product context

Iridium is a C++20/Vulkan engine whose primary goal is visual fidelity at the level
of UE5, Frostbite, Anvil, and Northlight. The reference machine is an RTX 4090,
i9-14900K, 64 GB DDR5-6000, a Dell AW3225QF QD-OLED HDR display (~1000-nit peak), and a
second 4K monitor used for timing runs.

The raster target is **144 FPS at native 3840x2160 without ray tracing (6.94 ms)**.
Relevant budget rows in `docs/performance/FRAME_BUDGET.md`:
- **Post-processing, bloom, exposure, and output: 0.50 ms**, of which about 0.22 ms
  is used.
- **Native TAA: 0.40 ms**, of which about 0.25 ms is used.

**HDR is the colour reference** (ADR-0018, accepted 2026-12-14). Colour decisions
are authored and judged in HDR first; SDR is a derived rendering of the same intent.
The default transport stays SDR, and HDR is opted into through `Auto` or an explicit
transport.

Where things stand:
- M0–M9 and M7 completion are accepted. `main` holds everything (PR #12 merged).
- The opaque default is the indexed visibility path (`--opaque-path auto`), with
  packed deferred `gbuffer` as the fallback.
- **Product defaults:** native TAA, GPU auto-exposure, subtle dual-filter bloom, and
  16x material anisotropy.
- **Measurement tools pin** `--anti-aliasing none --exposure manual --bloom off
  --texture-anisotropy 1` through `Get-M7REngineBaseArgs`.
- There is **no camera component** today. The view comes from the editor orbit camera
  and the benchmark camera.
- Output is one pass that samples a pinned Academy ACES 2 shaper LUT (Rec.709 100-nit
  for SDR, P3-D65 1000-nit for scRGB/HDR10) and clamps at `peakNits`.

## Owner decisions already made (do not reopen without evidence)

1. **ADR-0018 is accepted** with this split:
   - **M9c (you)** takes: the colour-evaluation set and HDR screenshots first; the
     engine-owned, display-parameterised ACES 2; the operator interface; grading
     (interchange set plus perceptual controls); final-output dither; and the Iridium
     Neutral versus ACES 2 comparison.
   - **M9d (next milestone)** takes: the calibration screen and surround, the
     Helmholtz-Kohlrausch work, input accuracy, blackbody colour temperature,
     physically based thin film, and raster dispersion.
   - Do not start M9d items. Design M9c's interfaces so M9d plugs in, and list what
     it needs in the hand-off.
2. **Motion blur and depth of field are off by default.** Build each to **very high
   fidelity first**, then optimize as far as measurement allows without visible
   loss. Each gets its **own budget line**, proposed from measurement in your plan
   and approved by the owner. When enabled, report their cost separately; never
   fold it into the post row or spend the scheduling margin to hide it.
3. **The default operator stays ACES 2** until the owner chooses after your
   Neutral-versus-ACES 2 breakdown. The operator is a project and display decision,
   never per volume.

## Read before changing code

1. `AGENTS.md`: rules, git and branch policy, the local asset library, evidence
   retention, the library policy, and evidence tiers.
2. `docs/milestones/M7-to-M9c-handoff.md`. This is your primary technical brief:
   the contracts in section 2, tooling in section 3, open items in section 4, and
   section 5 "What M9c needs".
3. `docs/architecture/ADR-0018-hdr-referenced-colour-operators-and-grading.md` in
   full, plus ADR-0002, ADR-0013, ADR-0016, and ADR-0017. Read ADR-0006 and ADR-0007
   where you touch them.
4. The `ROADMAP.md` sections for M9c and M9d, and the program schedule.
5. `docs/performance/FRAME_BUDGET.md`, including the evidence tiers, the M9
   admission, and "Optional camera effects".
6. `docs/milestones/M9-temporal-and-post.md`, the decision log only: TAA, exposure,
   bloom, History, and the output/capture domains.
7. The `docs/PROJECT_CONTEXT.md` sections "Current direction", "Local asset library",
   and "Evidence retention and disk use". `PLANS.md` gives the plan structure.

Then reinspect the source and `git status`. The source is authoritative over this
prompt; record any corrections. The owner's uncommitted `imgui.ini` and
`project.settings.json` edits are their working state. Never commit them, and if a
checkout needs them moved aside, stash and restore them.

## Plan, branch, and owner gates

- Branch `m9c-camera-post` from `main`, with one PR into `main`.
- Write `docs/milestones/M9c-camera-and-post.md` following `PLANS.md`. Get owner
  approval before the first implementation slice.
- **Owner gates** (stop, report, and wait for the owner's reply):
  1. After the colour-evaluation set, HDR screenshots, and display-parameterised
     ACES 2: show oracle agreement and HDR captures at a few peaks.
  2. **The Neutral-versus-ACES 2 breakdown:** where each is better for colour
     accuracy and for artistic flexibility, with HDR captures the owner judges on
     the reference display. The owner chooses the default.
  3. **The motion blur and DoF budget lines:** measured full-fidelity cost, the
     optimized cost, and the proposed rows, before admission.
  4. **Eye checks** of each effect on the reference display before acceptance.

## Recommended slices (refine in your plan)

- **C0 — Audit and baseline.**
  - Confirm the hand-off contracts.
  - Freeze baselines on both opaque paths: the visibility default, and
    `--opaque-path gbuffer`.
  - Confirm the TAA-off identity route and the qualification sweep reference
    (`m7c-712-sweep`, with T01–T05 superseded by `m7c-af-sweep-t`).
- **C1 — Physical camera and post-process volumes** (ROADMAP deliverable 1).
  - A camera component with aperture, shutter, ISO, focal length, sensor size, and
    focus distance, used by both the scene and the editor viewport.
  - Global and bounded post-process volumes with priority, blend weight, and falloff,
    serialized through the M4 component registry and editable through transactions.
  - Today's Project Settings values become project defaults that volumes override.
    `project.settings.json` remains the project-default store.
  - Physical-camera exposure (EV100 from aperture, shutter, and ISO) is selectable
    beside auto-exposure. It feeds the M9.5 exposure History buffer, which TAA also
    reads.
  - Volume blending is deterministic and cheap: resolved once per view per frame.
  - Runtime components stay free of ImGui.
- **C2 — Colour evaluation set and HDR screenshots** (ADR-0018 decisions 4 and 7).
  - Harness-side measurements: hue drift along exposure sweeps per hue; colour-chart
    reproduction (ΔE ITP for HDR, ΔE 2000 for SDR); ramp smoothness and monotonicity;
    gamut-boundary and neutral-axis behaviour; HDR/SDR agreement; and LUT
    interpolation error against direct evaluation.
  - HDR final-output captures carrying display metadata, so the owner can view them
    as shown.
- **C3 — Engine-owned, display-parameterised ACES 2** (decision 2).
  - Peak, scene reference white, and limiting gamut are operator inputs, not a
    post-clamp.
  - The LUT is regenerated, or the operator evaluated directly, on change. Choose
    CPU or GPU baking by measurement.
  - It reproduces the pinned Academy LUTs at 100 and 1000 nits within a stated
    tolerance (they become oracles).
  - Live display capabilities supply the default peak; the user setting overrides.
  - Resolve LUT precision at the gamut edge (M1.6c's rare large interpolation error):
    a higher resolution or direct evaluation, decided by the evaluation set.
- **C4 — Operator interface and Iridium Neutral** (decisions 3 and 4).
  - The project-level operator interface; an output-configuration schema bump in
    which existing projects load as ACES 2.
  - Build Iridium Neutral under the decision-3 rules: valid from 100 to 10,000 nits,
    hue-holding, lightness/chroma compression, smooth, and baked to the same LUT form.
  - Deliver the breakdown at **owner gate 2**.
- **C5 — Grading** (decision 5 and ROADMAP deliverable 2).
  - Scene-referred, after exposure and before the operator, with one grade for SDR
    and HDR.
  - The interchange set: white balance, ASC CDL, lift/gamma/gain, and authored 3D LUTs
    in ACEScct.
  - The perceptual set: OKLab-family hue-selective hue/chroma/lightness,
    lightness-preserving saturation and vibrance, and zone tinting. Confirm or replace
    OKLab by evidence.
  - Grading is per volume. Fold grade plus operator into one LUT where measurement
    confirms it, so grading adds no per-pixel pass. Measure LUT rebuild cost during
    volume blending.
- **C6 — Final-output dither** (decision 6). Sub-LSB dither on the last 8-bit SDR and
  10-bit PQ write. Scene-linear and capture domains are untouched. State whether
  byte-exact fixtures pin the pattern or disable dither.
- **C7 — Motion blur.**
  - Shutter-driven, per-object plus camera, from M9 velocity (current minus previous
    unjittered UV, with 4.0 as the no-history sentinel).
  - Tile max-velocity and neighbourhood dilation with a high-quality reconstruction
    filter: correct foreground/background ordering, no silhouette halos, and correct
    behaviour at the screen edge and against static background.
  - Consistent with TAA (decide and document the order relative to the TAA resolve)
    and with reactive transparency.
  - Fidelity first, then optimize: tile classification, early-out for still tiles,
    half-resolution only where measured invisible, and bounded sample counts. Measure
    each step.
- **C8 — Depth of field.**
  - Physically based and aperture-driven: circle of confusion from the physical
    camera.
  - Correct near and far fields, including near-field bleed over in-focus edges.
  - Bokeh shape from aperture blades, and highlight energy preserved in scene-linear.
  - TAA-compatible sampling; unjittered wherever it depends on view geometry.
  - Fidelity first, then optimize: CoC-tiled scatter/gather, a variable-resolution
    far field where invisible, and early-out for in-focus tiles. Measure each step.
- **C9 — Lens effects** (ROADMAP deliverable 5). Chromatic aberration, vignette,
  film grain, and physically motivated lens flare (bloom convolution or ghosts, not
  sprite-only). Each is per volume, and off by default where it is a stylistic
  choice. Their cost fits the post row or gets an owner-approved line.
- **C10 — Qualification and hand-off.**
  - Feature admission for each effect, on both opaque paths.
  - TAA-off identity with every effect disabled.
  - Motion evaluation for motion blur and DoF.
  - The colour-evaluation results.
  - The completion report.
  - `docs/milestones/M9c-to-M9d-handoff.md`, stating what M9d needs: the calibration
    and surround hooks in the operator inputs; metering hooks for
    Helmholtz-Kohlrausch; the spectral utility (CIE matching functions to ACEScg);
    material-code entry points for thin film; and the refraction lookup for
    dispersion.

## Invariants (summarised; the hand-off section 2 and the ADRs are authoritative)

- **One output transform.** Exposure, grading, bloom, motion blur, DoF, and lens
  effects stay in scene-linear AP1 before it (ADR-0002, ADR-0018).
  `output.display` keeps one writer, and UI composition is unchanged.
- **M9 contracts.**
  - Revealage alpha: opaque writers output 1.
  - Velocity comes from every opaque writer.
  - No jitter in culling, Hi-Z, clustering, LOD, shadows, probes, or layered rects.
  - Temporal state goes through `createHistory` with the right reset policy.
    Exposure History is `SurviveCut`.
  - History survives compatible rebuilds (ADR-0017).
- **Both opaque paths.** Every feature works on the visibility default and the
  `gbuffer` fallback. Test both.
- **Measurement route.** Every M9c effect is off on the pinned route until
  admitted, so the TAA-off identity stays byte-identical. Add new pins to
  `Get-M7REngineBaseArgs` as needed, with a later flag winning.
- **Graph and frame.**
  - Declared passes and resources only, with barriers derived from usages.
  - No render passes, `waitForAllFrames`, blocking uploads, or `std::function`
    frame callbacks.
  - Zero steady-frame allocations on the timing routes; check with
    `--qualification-allocation-trace`.
  - LUT regeneration on a settings change goes through the deletion queue and staged
    uploads, never a frame drain.
- **Layering.**
  - New code goes in feature owners. `VulkanVertexBackend.cpp` is 1,974 of 2,500
    lines.
  - No test hooks in core runtime interfaces. The colour-evaluation set lives in the
    qualification harness or tests.
  - The shipping preset stays clean.
  - Keep ADR-0013 live transport switching, resize, and zero-extent safety.
- **Identity.** Camera and volume components get stable component IDs and versioned
  schemas, with migrations as needed. Persistent identity uses UUIDs and GUIDs, never
  transient indices.

## Evidence

- Always build through `tools/m7r/Build.ps1`.
- **Refactor tier:** byte-identical TAA-off captures on both opaque paths, plus one
  matched timing pair.
- **Feature tier:** `tools/m9/Run-FeatureAdmission.ps1 -RequireQuiet -WindowMonitor
  'Generic PnP'`, five processes per side.
  - Hidden-window presentation costs about 2.2 ms a frame on this machine, so timing
    uses a visible borderless window on the second monitor.
  - **Ask the owner before covering a screen**, keep the display state the same for a
    run, and probe `cpu.renderer.present` (about 0.05 ms) before timing.
- **Colour evidence** records HDR first, SDR as a derived check. Include
  high-average-luminance scenes: the OLED dims bright full frames.
- **Motion and DoF evidence:** the M9 motion tools against 64-phase references, still
  and moving image inspection, and the owner cases and gate scene from the hand-off.
- **Disk:**
  - Prune raw evidence to summaries on each slice's acceptance
    (`tools/Prune-Evidence.ps1`).
  - Delete 64-phase references after each evaluation.
  - Keep at most two lane worktrees, and **scan for junctions before any recursive
    delete**.
  - Ask before removing any worktree.

## Libraries, delegation, git, and content

- New third-party code needs an explanation to the owner first: what it does, how it
  works, its license, and why it helps. A likely candidate is an ACES reference or
  OpenColorIO as a build-time oracle tool only. Record the decision in the plan. Ship
  any required notices.
- You are the integration owner. Use subagents for read-only audits, the
  colour-evaluation tooling, fixtures, and isolated shaders. Each parallel writer
  gets its own worktree. Never have two concurrent writers on the output pass,
  graph/executor, view ABI, common shaders, scene component registry, or CMake.
- Keep durable state in the plan and its decision log. Commit each accepted slice
  with a message naming it, and push. Run `git status` before every commit: no
  third-party content, `imgui.ini`, or owner `project.settings.json` edits.
- Third-party content stays in the local asset root. Never copy or link it into a
  checkout.

## Out of scope

- All M9d items: calibration/surround, Helmholtz-Kohlrausch, input accuracy,
  blackbody, thin film, and dispersion.
- M8 meshlets and the fused visibility path.
- M7.8 VSM and M10b sky.
- M9b DLSS/FSR/XeSS.
- M11 RT.
- The M9 TAA open items: sub-pixel wires, shadow ghosting, the WeightedOIT halo, and
  motion sharpening.
- The Porsche mixed-class glass ordering defect.
- Stylised/cel lighting closures and vision effects (ADR-0018 "related direction").

## Completion report

Follow AGENTS.md. Include:
- per-effect cost against its budget line, with fidelity-first versus optimized
  numbers;
- colour-evaluation results and the owner's operator choice;
- HDR and SDR captures;
- motion and DoF temporal evidence;
- results on both opaque paths;
- memory;
- ADR changes;
- remaining risks.

Update `ROADMAP.md` (M9c `Accepted`, M9d `Ready`), `FRAME_BUDGET.md` (the new
camera-effect lines), and the "Current direction" section of
`docs/PROJECT_CONTEXT.md`.

---
