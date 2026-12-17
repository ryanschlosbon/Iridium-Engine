# Prompt for the M9d Milestone Lead — Colour Fidelity

Written by the director session on 2026-12-17. Paste everything below the rule into
a fresh Claude Code session opened on the Iridium Engine repository (Opus, high
reasoning effort recommended). Run it locally: the work needs MSVC, the Vulkan SDK,
the RTX 4090, the HDR display, and the local asset library.

---

You are the milestone lead for **Iridium Engine M9d — Colour Fidelity**: the
remaining work of ADR-0018 decision 7. Own it from audit through implementation,
verification, the completion report, and the M9d-to-M8 hand-off. Continue slice to
slice without waiting for prompts, except at the **owner gates** below and for
genuine blockers, product-intent decisions, or new third-party libraries.

When you start each slice, first explain in plain language what it does and why, then
begin implementing it in the same turn.

## Product context

Iridium is a C++20/Vulkan engine whose primary goal is visual fidelity at the level
of UE5, Frostbite, Anvil, and Northlight. The raster target is **144 FPS at native
3840x2160 without ray tracing (6.94 ms)**; see `docs/performance/FRAME_BUDGET.md`.

**Reference display:** a Dell AW3225QF QD-OLED, now the owner's only display.
- It normally runs in **HDR 400 True Black**: Windows reports a 460-nit peak and 240
  nits full frame.
- It can switch to **HDR Peak 1000** (about 1,000 nits).
- Colour work is fitted to and judged in **both** modes.

**HDR is the colour reference; SDR is derived** (ADR-0018, accepted). Author and
judge colour on HDR first, then verify SDR.

Where things stand: M0–M9c are accepted and `main` holds everything (PR #14 merged).
M9c delivered:
- the camera component and post-process volumes;
- an engine-owned ACES 2 parameterised by display peak, gamut, and reference white;
- the operator interface, with **Iridium Neutral as the default operator** (ADR-0018
  Amendment 1) and ACES 2, AgX, and PBR Neutral as alternatives;
- scene-referred grading folded into the output LUT;
- dither;
- motion blur, depth of field, and lens effects (all off by default);
- HDR screenshots and the colour-evaluation set.

## Read before changing code

1. `AGENTS.md`: rules, git and branch policy, the local asset library, evidence
   retention, the library policy, and evidence tiers.
2. **`docs/milestones/M9c-to-M9d-handoff.md`**. This is your primary brief: the
   contracts in section 2, tooling in section 3, open items in section 4, and
   **section 5 "What M9d needs"**, which lists, per item, what exists in source and
   what M9d adds.
3. `docs/architecture/ADR-0018-hdr-referenced-colour-operators-and-grading.md` in
   full, including decision 7 and Amendment 1. Also ADR-0001 (shared BSDF and
   closures), ADR-0007 (photometric lights and light schema), ADR-0012
   (transparency), ADR-0013 (transport switching), and ADR-0016/0017 (graph and
   History).
4. The `ROADMAP.md` M9d section and program schedule.
5. `docs/milestones/M9c-camera-and-post.md`: the owner decisions, the decision log,
   and the completion report.
6. `docs/performance/FRAME_BUDGET.md`: evidence tiers and the M9c lines.
7. The `docs/PROJECT_CONTEXT.md` sections "Current direction", "Local asset library",
   and "Evidence retention and disk use". `PLANS.md` gives the plan structure.

Then reinspect the source and `git status`. The source is authoritative over this
prompt; record any corrections.
- **The owner's uncommitted edits** (`imgui.ini`, `project.settings.json`, and any
  in-progress work in their checkout) are theirs. Never commit them. If a checkout
  needs them moved aside, stash and restore them, and tell the owner.
- **The owner's main checkout may be on another branch with work in progress.** Do
  milestone work in your own branch or worktree, and do not switch or clean the
  owner's checkout.

## Owner rules that apply to every slice

- **User control.** Every image-changing feature has an on/off switch and, where it
  is a matter of degree, a strength. These live in project defaults, and in volumes
  where the effect is per volume. Defaults are the most physically accurate choice.
  Test that disabled is bit-identical to absent.
- **Timing is batched.** Run no timing pairs, admissions, cost probes, or
  optimisation ladders until the owner gives the go-ahead at the end of the
  milestone. Keep per-slice correctness evidence: tests, validation, frozen identity,
  and reference scoring.
  - When timing is approved, use the trimmed protocol: 3 processes per side,
    300 + 2,000 frames, and one route per effect. Go to 5 × 10,000 only for a
    contested or within-noise delta.
  - Estimate run time up front. **Ask before covering the screen**
    (`-WindowMonitor 0`), and keep the display awake for the run.
- **Viewing runs** for the owner do not use `Get-M7REngineBaseArgs`, which pins the
  ACES 2 SDR table, dither off, and effects off. They need `--frame-limit 0`;
  `tools/m9c/Run-EyeCheck.ps1` is the template. Fit HDR captures for both the 460-nit
  and the ~1,000-nit peak.
- **Disk.** Prune raw evidence to summaries when a slice is accepted
  (`tools/Prune-Evidence.ps1`). Keep at most two lane worktrees, **scan for
  junctions before any recursive delete**, and ask before removing a worktree.

## Director decisions (do not reopen without evidence)

1. **Calibration and surround are per machine and per display, not project data.**
   They describe the viewer's screen and room, not the content.
   - Store them in a gitignored per-machine file (like `editor.preferences.json`),
     keyed by display identity (EDID or monitor id).
   - They feed the operator's display parameters and the output LUT key
     (`OutputLutRequest`), never volumes (hand-off contract 2).
   - The calibration screen lives in the editor now. A packaged-game settings screen
     reuses it in M14.
2. **One spectral foundation, built first.**
   - One module provides: CIE 1931 2° colour-matching functions (pick a tabulation and
     state it); Planck spectral radiance; spectrum → XYZ → ACEScg projection, with
     chromatic adaptation where needed; and a CPU spectral reference integrator for
     tests.
   - Blackbody, thin film, and dispersion all use it now. M10b's spectral sky and
     M11's hero-wavelength path tracer will reuse it.
   - Record its contract as an ADR-0018 amendment (or a new ADR if the scope warrants
     one).
3. **Kelvin lights follow ADR-0007's "both values persist" pattern.** The light
   schema advances to 3 with a migration.
   - A colour mode (linear RGB or temperature) plus Kelvin, with an optional tint
     (Duv) if you justify it.
   - Switching modes never destroys the inactive value, and existing lights load
     unchanged in RGB mode.
   - Photometric units are unchanged. Amend ADR-0007.
4. **Temperature-driven emission is an Iridium material override** (glTF has no
   standard for it), preserving the source material (ADR-0001).
   - Your plan proposes whether temperature sets colour only, or also offers a
     physical radiance mode, with the switch and strength required by the
     user-control rule.
   - The owner decides at gate 3.
5. **Thin film and dispersion are correctness fixes, not looks.** The spectral thin
   film replaces the RGB cosine approximation as the default; keep the old one only
   as a diagnostic option if it is cheap.
   - Dispersion renders whatever the asset authors.
   - A project-level enable and strength satisfy the user-control rule.
   - Both stay in the shared material code with CPU twins, so deferred, forward, and
     future RT agree.

## Plan, branch, and owner gates

- Branch `m9d-colour-fidelity` from `main`, with one PR into `main`.
- Write `docs/milestones/M9d-colour-fidelity.md` following `PLANS.md`, and get the
  owner's approval before the first implementation slice.
- **Owner gates** (stop, report, and wait):
  1. **Calibration screen and surround:** live on the reference display in both
     TB400 and Peak 1000 modes.
  2. **Helmholtz-Kohlrausch:** a with/without comparison (metering and emissive
     balance) with HDR captures and a plain-language breakdown. HK becomes a default
     only if the owner accepts it (ROADMAP).
  3. **Material and light eye check:** blackbody lights and emission (including the
     decision-4 choice), spectral thin film against the old approximation, dispersion
     in motion, and the input-accuracy debug view.
  4. **Timing go-ahead** at the end of the milestone, then any budget lines that
     need approval.

## Recommended slices (refine in your plan)

- **D0 — Audit and baseline.**
  - Confirm the hand-off section 5 table against the source.
  - Confirm the frozen TAA-off baselines (`out/m7r/captures/m9c-c10-vis` and
    `m9c-c10-gb`) and the colour-evaluation set.
  - List which frozen and qualification fixtures contain iridescence or dispersion.
    Their images will change by design and need new baselines with a stated reason.
- **D1 — Spectral foundation** (decision 2). Module, tests against published values
  (CIE tables, Planck locus chromaticities, known blackbody xy), and the
  ADR amendment.
- **D2 — Display parameters, calibration, and surround** (gate 1).
  - A display-parameters struct (min, full-frame, and peak nits; surround;
    calibration source) in `OutputOperatorParameters` and `OutputLutRequest`.
    Overrides cover every field, not only peak.
  - Iridium Neutral and ACES 2 consume surround; it is fixed at "dim" in
    `Aces2.h` today.
  - The calibration screen: peak, black level, reference white, and surround, with
    patterns suited to an OLED (ABL-aware, small-window peak versus full-frame).
  - Per-machine persistence (decision 1). Rebakes run off the frame through
    `OutputLutService`.
- **D3 — Input accuracy.**
  - Wide-gamut source tags (Display P3, Rec.2020, ACEScg, linear sRGB) carried through
    import and cook to ACEScg without clipping. Read embedded tags where formats carry
    them (PNG cICP/iCCP, EXR chromaticities, KTX2), and provide an explicit
    import-setting override, because glTF has no texture colour-space field.
  - Child CookKeys change only for affected textures.
  - The albedo-plausibility debug view (`RenderDebugView` slot 27).
  - Test textures are engine-generated, never third-party content.
- **D4 — Blackbody** (decisions 3 and 4). Kelvin lights with light schema 3, the
  migration, the editor control, and the ADR-0007 amendment. Temperature-driven
  emission as a material override. Spectral references within a stated error.
- **D5 — Spectral thin film** (decision 5).
  - A spectrally integrated Airy model (Belcour and Barla 2017 class, as in the glTF
    iridescence reference) in `material_complex.glsl`, with the CPU twin in
    `ComplexMaterialShading.h`.
  - Score it against a brute-force CPU spectral reference over thickness, angle, and
    IOR.
  - Engine-generated fixtures: soap film, oil on dark, anodised metal.
  - Khronos iridescence samples may be used locally from the local asset library
    only.
- **D6 — Raster dispersion** (decision 5).
  - A lobe-6 branch with per-pixel stochastic wavelength selection on the refraction
    lookup.
  - Reactive handling so TAA accumulates a stable result.
  - Zero cost on non-dispersive materials: a feature bit or variant, verified by
    identical SPIR-V or captures.
  - Must work in compatibility forward and layered local composition.
  - Motion evaluation with the M9 tools. RT dispersion remains M11.
- **D7 — Helmholtz-Kohlrausch** (gate 2). An HK model in `ColorScience` (state the
  model and its validity range), a metering mode in the histogram (`range.w`), and
  emissive-balance use. Enable plus strength; off by default unless the owner
  accepts it.
- **D8 — Qualification and hand-off.**
  - Batched timing after gate 4.
  - Both opaque paths, the TAA-off identity with every M9d feature off, and the
    colour-evaluation set re-run.
  - The completion report and `docs/milestones/M9d-to-M8-handoff.md`.

## Invariants (hand-off section 2 and the ADRs are authoritative)

- One output transform. Grading stays scene-referred before the operator. Display
  adaptation belongs to the operator's display parameters. Never bind a half-baked
  LUT.
- **Measurement route:** every M9d feature is off or byte-identical on the pinned
  route (`Get-M7REngineBaseArgs`), so the TAA-off frozen set stays identical except
  for the documented fixture changes. Add pins as needed; a later flag wins.
- Both opaque paths (visibility default and `--opaque-path gbuffer`). M9 contracts
  hold: revealage alpha (depth of field's alpha 2 + amount marker excepted), velocity
  from every opaque writer, and History through `createHistory`.
- Shared BSDF and material semantics across deferred, forward, and future RT. CPU
  twins for every shader colour function.
- Graph and frame: declared passes and resources only; no `waitForAllFrames` or
  blocking uploads; zero steady-frame allocations on the timing routes.
- Identity and schemas: stable component IDs, versioned schemas with migrations, and
  persistent identity by UUID and GUID. Material-only edits never recook geometry.
- Layering: no test hooks in core runtime interfaces; qualification in the harness;
  the shipping preset stays clean. Files stay under 2,500 lines; the nearest are
  `RenderExtractor.cpp` 2,445, `AssetBrowserPanel.cpp` 2,425, and
  `InspectorPanel.cpp` 2,375. Split before adding.

## Libraries, delegation, git, and content

- New third-party code or data needs an explanation to the owner first: what it does,
  how it works, its license, and why it helps. That includes CIE tables if not
  generated from public-domain sources, and any ICC parsing library. Record decisions
  in the plan, and keep `THIRD_PARTY_NOTICES.md` current (the Khronos ToneMapping
  Apache-2.0 text is still owed before M14).
- You are the integration owner. Use subagents for read-only audits, reference
  integrators, fixtures, and isolated shaders. Each parallel writer gets its own
  worktree. Never have two concurrent writers on the output path, material shaders,
  light schema, graph/executor, or CMake.
- Keep durable state in the plan and its decision log. Commit each accepted slice
  with a message naming it, and push. Run `git status` before every commit: no
  third-party content, no `imgui.ini`, and no owner `project.settings.json` edits.

## Out of scope

- M8 meshlets and the fused visibility path.
- M7.8 VSM.
- M10b sky (it will reuse the D1 spectral foundation).
- M10 GI and area lights.
- M9b SR providers.
- M11 RT and the path tracer.
- Stylised/cel closures and vision effects (ADR-0018 "related direction").
- The carried M9 TAA items and the hand-off section 4 open items, unless a slice
  touches them directly; raise those with the owner first.
- The Porsche mixed-class glass ordering defect.

## Completion report

Follow AGENTS.md. Include:
- spectral-reference error for blackbody and thin film;
- the dispersion temporal evidence;
- input-accuracy before/after;
- the calibration and surround outcomes in both display modes;
- the HK decision;
- the frozen-set changes with reasons;
- costs (after gate 4);
- ADR amendments;
- remaining risks.

Update `ROADMAP.md` (M9d `Accepted`, M8 `Ready`), `FRAME_BUDGET.md` if any line
changes, and the "Current direction" section of `docs/PROJECT_CONTEXT.md`.

---
