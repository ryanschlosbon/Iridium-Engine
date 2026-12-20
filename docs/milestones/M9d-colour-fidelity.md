# M9d — Colour Fidelity (ADR-0018 decision 7)

## Header

- **Milestone:** M9d — Colour fidelity
- **Status:** **Approved by the owner 2026-12-17; in progress.** D0 (audit and baseline) and
  D1 (spectral foundation) done.
- **Lead:** one Claude Code lead session (`docs/milestones/M9d-task-lead-prompt.md`)
- **Branch / PR:** `m9d-colour-fidelity` from `main` (`730ad4e`, PR #15 merged); one PR into
  `main`. The work happens in the worktree `C:/ir-m9d`; the owner's checkout is not touched.
- **Entry hand-off:** `docs/milestones/M9c-to-M9d-handoff.md`
- **Exit hand-off (to write):** `docs/milestones/M9d-to-M8-handoff.md`
- **Governing ADRs:** ADR-0018 (decision 7, Amendment 1); ADR-0001 (shared material code);
  ADR-0007 (lights); ADR-0012 (transparency); ADR-0013 (transport switching); ADR-0016 and
  ADR-0017 (graph and History)
- **Evidence tiers and budget:** `docs/performance/FRAME_BUDGET.md`
- **Reference display:** Dell AW3225QF QD-OLED, in HDR 400 True Black (460-nit peak, 240
  full frame, the owner's everyday mode) and HDR Peak 1000
- **Last updated:** 2026-12-17

## Objective and user-visible outcome

When M9d is accepted:

1. The image is fitted to the owner's actual screen and room, from a calibration screen,
   not only to what Windows reports.
2. Lights and glowing materials can be set by colour temperature, with the colour computed
   from physics.
3. Soap films, oil and anodised metal show the correct interference colours.
4. Glass authored with dispersion splits light into colours.
5. Wide-gamut textures keep their full colour, and a debug view shows albedo that no real
   material has.
6. The owner has compared auto-exposure and emissive brightness with and without the
   perceived-brightness correction, and has decided whether it becomes a default.

## Current context (audit 2026-12-17 against `730ad4e`)

### Baseline

- The frozen TAA-off baselines `m9c-c10-vis` and `m9c-c10-gb` are complete: 24 images each,
  every file matching its recorded SHA-256.
- A fresh Release build of `730ad4e` in the M9d worktree reproduces them: see the decision
  log, D0.
- The colour-evaluation set is present: the fixtures in `assets/benchmarks/m9c`, the cooked
  models in the main checkout's `out/m9c/ddc`, and the report baselines in `out/m9c/color`.

### Fixtures with iridescence or dispersion

Only one file uses either extension: `assets/benchmarks/m2/complex_closure_lab.gltf`
(iridescence: film IOR 1.35, 250–650 nm; dispersion 0.04). The local asset library has none.

| Consumer of the lab file | Effect of M9d |
|---|---|
| Frozen set (`$M7RFrozenSet`) | Not used. The set stays identical through D5 and D6 |
| `m2/material-gpu-manifest.v1.json`, `m3/descriptor-cutover-run-manifest.v1.json`, `m5/fixture-matrix.v1.json` | Historical manifests; the image changes in D5 (thin film) and D6 (dispersion) |
| `m7-virtual-shadow-depth-qualification-manifest.v1.json` (sweep route O05) | Judges shadow depth, not material colour; confirm in D5 |

The lab file is a single open triangle, so it never reaches layered glass. D5 and D6
therefore need new engine-generated fixtures.

### Corrections to the prompt and the hand-off

| # | Finding in source | Consequence |
|---|---|---|
| K1 | glTF 2.0 says colour information embedded in PNG or JPEG images must be ignored | Honouring it automatically would break the standard: owner decision 2 |
| K2 | The texture importer reads PNG, JPEG, BMP, TIFF, TGA and DDS. It reads neither EXR nor KTX2 | EXR and KTX2 tags cannot be read without adding new decoders (scope table) |
| K3 | Conversion from Rec.709 to ACEScg happens in the shader, per sample, after the material factor. Textures are stored in BC7, which holds only 0–1 | Wide-gamut textures need a "this texture is already ACEScg" bit (D3) |
| K4 | With Bradford adaptation, P3-D65 and Rec.2020 convert to ACEScg with no negative matrix coefficient (smallest 0.0022) | Wide-gamut texels fit BC7 unclipped; no new texture format |
| K5 | **Glass attenuation colour is never converted.** The authored Rec.709 value is used as if it were ACEScg (`complex_material_body.glsl`, lobe 5). The other authored colours are converted | Tinted glass renders with the wrong colour: owner decision 3 |
| K6 | CPU and GPU thin film disagree without a thickness texture: the CPU uses the mean of minimum and maximum, the GPU the maximum (which is what glTF specifies) | D5 fixes the CPU side |
| K7 | Layered glass is always "reactive" to TAA, so little history is kept there. Compatibility glass keeps 0.97 | One random wavelength per pixel would be noisy in layered glass (D6) |
| K8 | The temporal jitter index keeps advancing with TAA off | Dispersion must gate on the jitter-active flag, or TAA-off captures would change per frame |
| K9 | Shader variants are compile-time defines only, and each layered pass binds one fixed pipeline | Dispersion needs its own shader programs and a per-draw switch in the layered passes |
| K10 | Windows reports the monitor's colour profile, not its on-screen HDR mode, and the EDID is the same in both modes | One calibration per display is not enough: D2 stores named profiles per display |
| K11 | The grade's Planckian curve is a fit (Krystek) clamped at 1,000 K | Unchanged, so existing grades keep their result; lights and emission use the D1 integral |
| K12 | `DisplayCapabilities` keeps no monitor serial or product code | D2 extends the EDID parser to form a stable display id |

The rest of the hand-off's section 5 table matches the source.

## Invariants

1. **One output transform.** Grading stays before the operator. Calibration and surround are
   operator display parameters, part of the LUT key, and never volume settings. No
   half-baked table is ever bound.
2. **Measurement route.** Every M9d feature is off or byte-identical under
   `Get-M7REngineBaseArgs`. New pins go there behind the same `--help` probe; a later flag
   wins. Benchmark runs ignore the per-machine calibration file unless a flag asks for it.
3. **Frozen set.** TAA-off captures stay byte-identical to `m9c-c10-*` on both opaque paths,
   apart from changes listed in this plan with their reason.
4. **Off means absent.** For each feature, disabled is bit-identical to the build without it.
5. **Shared material code,** with a CPU twin for every shader colour function.
6. **Both opaque paths,** the M9 contracts (revealage alpha, velocity, History through
   `createHistory`), declared graph resources only, no `waitForAllFrames`, no blocking
   uploads, and zero steady-frame allocations.
7. **Schemas** are versioned with migrations. New cook fields are written only when they
   differ from the default, so unaffected CookKeys do not change. Material-only edits never
   recook geometry.
8. **Layering.** No test hooks in core interfaces, the shipping preset stays clean, and files
   stay under 2,500 lines.

## Scope and non-goals

**In scope:** the six items of ADR-0018 decision 7 assigned to M9d, their qualification, and
the M9d-to-M8 hand-off.

| Out of scope | Where it goes |
|---|---|
| EXR and KTX2 texture import (K2) | A later asset-pipeline item. The tag type and conversion built here will serve it |
| Spectral sky | M10b (reuses D1) |
| Ray-traced dispersion, spectral path tracer | M11 (reuses D1) |
| Packaged-game calibration screen | M14 (reuses the D2 screen) |
| Dispersion in weighted OIT and in opaque materials | None planned: neither has a refraction lookup |
| M8, M7.8, M10, M9b, stylised closures, vision effects | As in the lead prompt |
| Carried M9 items, hand-off section 4 items, the Porsche glass ordering defect | Raised with the owner first if a slice touches them |

## Design and data flow

### Spectral foundation (D1)

New `src/renderer/color/Spectral.{h,cpp}`: pure, double precision, backend-neutral.

- **Observers (owner decision 1):** two CIE tables at 1 nm, each a generated source in
  `src/renderer/color/cie/` next to the unmodified CIE file.
  - **CIE 1931 2°** (360–830 nm) is the default. ACEScg, sRGB, Rec.2020 and HDR10 are all
    defined by it, so it is the only observer with an exact route into the engine's colour
    space.
  - **CIE 2015 2°** (CIE 170-2:2015, cone-fundamental-based, 390–830 nm) is a second,
    switchable observer. It models the eye better, but no colour space is defined by it and
    no exact conversion to CIE 1931 exists. Its XYZ is aligned to CIE 1931 with a Bradford
    scaling that makes the CIE D65 spectrum the same colour under both observers, after
    which the CIE 1931 matrices apply. This is an approximation, and the code and ADR say
    so.
  - The owner picks the default by eye at gate 3, from the measured difference on blackbody
    lights, thin film and dispersion.
- **Planck:** spectral radiance from the exact SI constants (second radiation constant
  1.438776877e-2 m·K). Luminance in nits always uses V(λ), the ȳ of CIE 1931, because
  photometric units are defined by it.
- **Projection:** spectrum → XYZ → ACEScg. The light path adapts D65 to the ACES white with
  Bradford, the same adaptation as the engine's Rec.709 matrix. A light with D65's
  chromaticity therefore equals an RGB (1,1,1) light. Blackbody colour is scaled to
  luminance 1, so it tints a light without changing its photometric intensity.
- **Reference integrator:** a CPU function that integrates any reflectance or transmittance
  under an illuminant, used by the thin-film and dispersion tests. The illuminant's white
  becomes RGB white.
- **Runtime cost:** none per frame. Blackbody colour is computed when a value changes.

The contract is recorded as ADR-0018 Amendment 2.

### Display parameters, calibration and surround (D2)

```
DXGI / EDID ─┐
calibration ─┼─> resolve per field ─> OutputOperatorParameters ─> OutputLutRequest ─> bake ─> LUT
CLI flags  ──┘                         (peak, min, full frame, reference white, surround)
```

- **Parameters.** A `DisplayParameters` struct holds peak, minimum and full-frame nits,
  reference white, surround with its strength, and the source of each field. It is part of
  the operator parameters and of the LUT key.
- **Precedence per field:** command line, then the active calibration profile, then the
  existing "Peak from" choice (Windows, EDID or setting).
- **What each field does:**

  | Field | Effect |
  |---|---|
  | Peak | Fits the highlight roll-off (already built in M9c) |
  | Black level | A BT.2390-class lift near black so detail is not lost. At 0 nits, the OLED case, it is skipped |
  | Reference white | Where scene 1.0 shows in Iridium Neutral |
  | Full frame | Caps reference white so a full white screen does not trigger the panel's dimming; also the HDR10 frame-average metadata |
  | Surround | Dark, dim or bright room, with a strength. Changes contrast below reference white and joins smoothly to the unchanged peak |

- **Surround model.** ACES 2's appearance model is built for a dim room. Two candidates are
  compared on the evaluation set: the model's own dark/dim/average constants, and the
  BT.2390 ambient rule, which is gentler. **Dim is the default and is bit-identical to
  today.** The owner judges the choice at gate 1. AgX, PBR Neutral and the pinned Academy
  tables ignore surround, and the editor says so.
- **Where it runs (D2a).** `src/renderer/color/DisplayAdaptation.{h,cpp}` changes the
  tone-mapped achromatic lightness inside Iridium Neutral and ACES 2, after the roll-off and
  before gamut compression, so hue is untouched and results stay inside the display gamut.
  - Surround pivots on the luminance scene 1.0 is shown at, which does not move, and fades
    out linearly (in log lightness) to the peak, which does not move either.
  - The appearance-model candidate raises lightness J to `c_dim / c_surround` (1.124 dark,
    0.855 bright) and scales colourfulness by `Nc_dim / Nc_surround`. The BT.2390 candidate
    raises luminance to `0.98 ^ log2(surround / 5)` (1.069 dark at 0.5 cd/m², 0.922 bright
    at 80 cd/m²) and leaves colourfulness alone.
  - The black-level lift is BT.2390-8's `E3 = E2 + b (1 − E2)^4` on the PQ signal
    normalised to the peak. The report's curves cover black levels up to 0.1 cd/m². Above
    that the taper power is lowered so shadows keep at least half their slope. The black
    level is clamped to 2% of the peak. Scene black then shows as a neutral grey at the
    black level.
  - The identity is never built: the operators run their old code path.
- **Storage.** `display.calibration.json` beside `editor.preferences.json`: gitignored,
  versioned, written atomically. It is keyed by a display id made from the EDID
  manufacturer and product code plus a hash of the serial (`DEL-A246-1a2b3c4d`); the serial
  itself is not stored. Each display has **named profiles** (K10), for example
  "True Black 400" and "Peak 1000". A profile stores the peak Windows reported when it was
  made.
- **Which profile applies (D2b).** In order: `--display-profile NAME` (or `none`); the
  profile the user picked by hand, saved with the display; otherwise the only profile whose
  stored reported peak is within 2% of today's. Two matching profiles are ambiguous and
  select nothing. The active profile and how it was chosen are always printed and shown.
- **Which runs read the file (D2b).** Interactive runs read `display.calibration.json`.
  Benchmark and capture runs read nothing unless `--display-calibration-file PATH` names a
  file, which is then read-only. Viewing runs built on benchmark fixtures (the eye-check
  scripts) therefore pass that flag.
- **Full frame (D2b).** The cap comes only from a profile or `--display-full-frame-nits`,
  never from what Windows reports, so an uncalibrated machine is unchanged. It applies to
  the operators that take a reference white (Iridium Neutral, AgX, PBR Neutral); ACES 2 has
  none. HDR10 `MaxFALL` stays 0 ("unknown"): CTA-861.3 defines it as the content's frame
  average, which depends on the scene, not on the panel.
- **Calibration screen.** A full-screen editor mode that steps through peak, black level,
  reference white, full frame and surround. Patterns must reach the screen in absolute nits
  without the operator, so the output pass uses a separate shader variant while the screen
  is open. `output.display` keeps one writer and the normal shader is unchanged.
- **How the screen works (D2c).**
  - *Patterns.* A separate shader, `display_calibration.frag`, is drawn by the output pass
    in place of the transform while a pattern is active. It takes four numbers: background,
    patch and plus-sign levels in nits, and the patch's share of the screen. It uses the
    output pass's existing pipeline layout and no descriptors, so `output.frag` and its
    SPIR-V are untouched. The HDR10 encode pass lifts its peak clamp to 10,000 nits while
    a pattern is active, so levels above the assumed peak reach the screen.
  - *Method.* Every level step shows a field at the level under test with a plus sign at a
    fixed reference level inside it. The user moves the level until the plus can no longer
    be told from the field. Peak: a 10% patch on black with the plus at 10,000 nits. Full
    frame: the same with the whole screen lit. Black: a black screen with only the plus
    lit. Reference white: a white patch on an 18% grey page.
  - *Room and review.* The last two steps show the scene itself with the draft profile
    applied as a live preview, where the room, its strength and the method are chosen.
  - *Editor.* `Edit > Display Calibration` lists the display's profiles, chooses which one
    applies, edits values by hand, and shows each value in use with its source. While the
    screen is open the editor presents the output full window and draws only a small, dim
    control box. The step logic is in `editor/DisplayCalibrationSession` (no ImGui, tested).
  - *Without the editor.* `--display-test-pattern BG,PATCH,PLUS,AREA` draws one pattern for
    a whole run; the captures below use it.
  - *SDR.* With HDR off only the black-level step is meaningful, and the screen says so.
- **OLED behaviour.** Peak is set on a small window (about 10% of the screen) on black;
  full frame uses a full-screen patch; the controls are dim and small so they do not change
  the panel's brightness limit.

### Input accuracy (D3)

- **Tags:** sRGB (default), linear sRGB, Display P3, Rec.2020, ACEScg, and custom primaries
  read from a matrix ICC profile.
- **Reading embedded tags:** PNG `cICP` by a small chunk reader; ICC profiles through Windows
  WIC, which the importer already uses, plus an in-repo reader for the profile's primaries.
  No new library. How glTF images use them is owner decision 2.
- **Override:** a per-image colour-space setting in the model's import settings, keyed by the
  image's GUID (the `transparency_policies` pattern). Standalone textures get the same choice.
- **Storage:** the cook converts wide-gamut texels to ACEScg before mip filtering and stores
  them in BC7 with the sRGB curve (K4). Alpha is untouched.
- **Shader:** a free material feature bit per colour input says "already ACEScg", so the
  Rec.709 matrix is skipped for that input and its factor is converted instead. With the bit
  clear the result must be byte-identical.
- **CookKeys:** the tag is written only when it is not the default, so every other key stays
  the same.
- **Albedo plausibility view** (`RenderDebugView` 27): marks albedo that is too dark or too
  bright for a real non-metal, and metal reflectance that is too dark. It works on both
  opaque paths and in forward materials. D3 states the limits with their source.
- **Attenuation colour (K5):** converted like every other authored colour, if the owner
  agrees (decision 3).
- **As built (D3a–c).**
  - *Where the "already ACEScg" fact lives.* In the cooked texture's manifest
    (`color_gamut: acescg`, written only then). The runtime puts it on the material's
    texture binding and sets a packed feature bit per input when the material is packed
    (bits 20–22: base colour, emissive, specular-glossiness diffuse), the same route as the
    packed-normal bit. Compiled materials and their hashes are untouched.
  - *Which inputs.* Base colour, emissive and specular-glossiness diffuse are stored in
    ACEScg. Other colour inputs of a tagged image (specular colour, sheen colour, diffuse
    transmission colour) are stored in Rec.709: their primaries are converted correctly and
    colours outside Rec.709 are clipped.
  - *Factors.* With the bit set the shader computes `texel × toACEScg(factor)`, where it
    computed `toACEScg(texel × factor)` before. These agree exactly for a white factor (the
    usual case) and differ slightly for a strongly coloured factor on a wide-gamut texture.
  - *Tone curves.* A source is read with the sRGB curve, linear, or a pure gamma (Adobe
    RGB's 2.2). A sampled curve in an ICC profile is read as the sRGB curve, with a note.
  - *Custom gamuts.* An ICC matrix profile that matches no named gamut is carried as its
    matrix (colorants relative to D50), so Adobe RGB and similar convert exactly.
  - *glTF setting.* `texture_color_spaces` in the model's import settings maps an image GUID
    to `srgb` (default), `display-p3`, `rec2020`, `acescg` or `from-file`. Default entries
    are dropped on normalisation, so models without an override keep their cook keys. An
    image that declares a wide gamut while being read as sRGB raises one Info diagnostic.
  - *Standalone textures (D3e).* A standalone colour texture uses the gamut its file
    declares, automatically, and is stored in ACEScg. `use_embedded_color: false` turns
    that off; an explicit `color_gamut` wins over the file.
  - *Not read:* TIFF profiles, PNG `cHRM`/`gAMA`, table-based (LUT) ICC profiles, and HDR
    transfers (PQ, HLG), which an 8-bit colour texture cannot hold.

### Blackbody (D4)

- **Lights, schema 3:** adds a colour mode (RGB or temperature), Kelvin (1,000–40,000,
  default 6,500) and a tint (Duv, default 0). Tint is included because real lamps sit off the
  blackbody curve, and the grade already has the same control. Both colours persist; switching
  modes keeps the other value. Version 2 lights load in RGB mode with no warning and no
  image change. Photometric units are unchanged. ADR-0007 gets an amendment.
- **Extraction** goes from Kelvin straight to ACEScg, so warm lights outside Rec.709 (below
  about 1,900 K) keep their colour.
- **Emission** is an Iridium override stored with the existing material edits; the source
  material is preserved. Proposed modes, for gate 3:

  | Mode | Brightness | Use |
  |---|---|---|
  | Off (default) | As authored | Every existing material |
  | Colour only | The authored strength; temperature sets the hue | Lamps, screens, signs |
  | Physical | From Planck's law at that temperature, times an emissivity, in the lights' photometric scale | Glowing metal, filaments, lava |

  The emissive texture stays a mask in both modes.

### Spectral thin film (D5)

- **Method:** Belcour and Barla (2017). The film's interference is summed as a short series,
  with the eye's response applied analytically per term. The response is **fitted to the D1
  tables directly in ACEScg**, so the shader constants come from our own data and no
  third-party code is copied.
- **Integration:** film Fresnel replaces the base reflectance in the same place as today (IBL
  and direct light), in `material_complex.glsl` with the CPU twin.
- **Reference:** a CPU sum at 1 nm of the exact Airy formula, both polarisations, over film
  thickness (0–2,000 nm), angle, film IOR and base reflectance. The error is reported as
  ΔE ITP and as maximum ACEScg difference; D5 proposes the tolerance from the first scores.
- **Controls:** project-level enable and strength. The old cosine model stays as a diagnostic
  option only if it costs nothing when unused.

### Raster dispersion (D6)

- **Physics:** the glTF definition (20 / Abbe number) gives an IOR per wavelength.
- **Sampling:** each pixel takes a small set of wavelengths spread across the spectrum, with a
  per-pixel random offset that advances with the TAA jitter. Each bends the refraction lookup
  differently. The weights come from D1 and sum to one, so neutral glass over a neutral
  background stays neutral.
- **Sample count (K7):** one sample is the ADR's baseline. One, two, four and eight are scored
  against a many-sample reference, in compatibility and layered glass separately, and the
  smallest stable count is chosen for each.
- **TAA off (K8):** a fixed, deterministic pattern.
- **Zero cost elsewhere (K9):** separate shader programs chosen only for materials with a
  dispersion lobe. Verified by unchanged SPIR-V for every existing shader.
  *As built (D6): a branch in the shared shader instead; see the decision log, D6.*
- **Known limit:** the zero-distance contact case in layered glass has no bending, so it shows
  no dispersion.
- **Controls:** project-level enable and strength.

### Perceived brightness, Helmholtz-Kohlrausch (D7)

- **Model:** a factor per chromaticity that says how much brighter a saturated colour looks
  than a grey of the same luminance. Candidates from the literature (Nayatani 1997;
  Fairchild and Pirrotta 1991; High, Green and Nussbaum 2023) are implemented in
  `ColorScience` and compared. The choice and its valid range are stated in the code and in
  this plan. Published work reports that such models can overestimate on bright
  backgrounds, so strength is part of the design.
- **Metering:** the factor weights each pixel's luminance in `exposure_histogram.comp`
  (`range.w` carries the strength; 0 keeps today's code path and result).
- **Emissive balance:** a project option that divides an emitter's luminance by its factor, so
  a blue and a white sign of equal strength look equally bright. Applied when the material is
  packed, at no per-pixel cost.
- **Default off** unless the owner accepts it at gate 2.

## Vertical slices

Each slice: explain, implement, build Debug and Release, run all tests, run the frozen set on
both opaque paths, check Vulkan validation, commit, push, prune evidence.

| Slice | Depends on | Delivers | Evidence for acceptance | Fallback |
|---|---|---|---|---|
| **D0** Audit and baseline | — | This plan | Baseline reproduced on both paths | — |
| **D1** Spectral foundation | approval | `Spectral.*`, tests, ADR-0018 Amendment 2 | CIE illuminant A, equal-energy white and published Planckian chromaticities within a stated tolerance; step-size convergence; D65 maps to RGB white | None needed: nothing uses it yet |
| **D2** Display and surround (**gate 1**) | — | Display parameters, calibration screen, per-machine file | Dim with a 0-nit black level is bit-identical; evaluation set at 100, 460 and 1,000 nits per surround; rebake without a drain | Calibration off: today's behaviour |
| **D3** Input accuracy | — | Tags, conversion, override, debug view, attenuation fix | Round-trip error of generated P3, Rec.2020 and ACEScg charts before and after; unaffected CookKeys unchanged; view on both paths | Tag left at default |
| **D4** Blackbody | D1, D3 | Light schema 3 and migration, emission override, ADR-0007 amendment | Error against D1; v1 and v2 migration tests; cooked-scene determinism; undo | RGB mode |
| **D5** Thin film | D1 | Spectral Airy model, CPU twin, reference, fixtures (soap film, oil on dark, anodised metal) | Reference scores over thickness, angle and IOR; GPU equals CPU twin | Project switch |
| **D6** Dispersion | D1 | Dispersive programs, fixtures including closed glass | Scores against the many-sample reference; temporal variation still and moving (M9 tools); unchanged SPIR-V elsewhere | Project switch |
| **Gate 3** | D3–D6 | Live material and light eye check | Owner | — |
| **D7** Perceived brightness (**gate 2**) | D1 | Model, metering mode, emissive balance | With/without HDR captures at both peaks and a plain-language breakdown; strength 0 identical | Off |
| **D8** Qualification (**gate 4**) | all | Batched timing, completion report, hand-off | See "Verification" | — |

Files that need care:

- `InspectorPanel.cpp` (2,375 lines): D4 first moves the light drawer into its own file.
- `RenderExtractor.cpp` (2,445) and `AssetBrowserPanel.cpp` (2,425): no additions without a
  split.

## Delegation and integration

- The lead owns the output pass, material shaders, light schema, graph, and CMake. Each has
  one writer at a time.
- Subagents do read-only audits and isolated work: reference integrators, fixture generators,
  colour-model comparisons. A writing subagent gets its own worktree, at most two at once.
- The lead reviews every change against this plan and runs the evidence.

## Verification

| Area | What runs |
|---|---|
| Builds | Debug and Release through `tools/m7r/Build.ps1`; the shipping preset at D8 |
| Tests | All tests on Debug and Release; new tests per slice |
| Validation | Vulkan and synchronisation validation for each slice that touches the GPU |
| Identity | Frozen set, TAA off, both opaque paths, against `m9c-c10-*` |
| Colour | `IridiumColorEval`, HDR first, at 460 and 1,000 nits, then SDR; `IridiumColorVerify` for GPU against CPU |
| Motion | M9 motion tools for dispersion |
| Timing | **None until gate 4.** Then 3 processes per side, 300 + 2,000 frames, one route per effect, with the run time stated first and permission asked before covering the screen |

## Risks, fallback and rollback

| Risk | Mitigation |
|---|---|
| Dispersion is too noisy in layered glass (K7) | More samples there. TAA's reactive rule is changed only if evidence demands it, and only for dispersive pixels |
| Dispersion programs add pipeline compile time | Created only when a scene has a dispersive material |
| Thin-film error is high for thick films or metals | Report error by region; add terms, or use a small lookup table baked from D1 |
| The surround effect is too strong in HDR highlights | Strength control, and the gentler BT.2390 candidate |
| Monitor mode cannot be detected (K10) | Named profiles, and a visible "active profile" line |
| The wide-gamut bit changes existing pixels | Captures must be byte-identical with the bit clear |
| Perceived-brightness models disagree with each other | Gate 2 decides; off by default |

## Owner decisions requested with this plan

**Answered 2026-12-17.** 1: the CIE datasets, **carrying both observers** (CIE 1931 as the
default, CIE 2015 switchable, default chosen at gate 3). 2: as recommended. 3: yes, fix it
in D3. The table below is the request as it was made.

| # | Question | Recommendation | Alternative |
|---|---|---|---|
| 1 | Which colour-matching table? | **The CIE's own dataset** (1 nm, DOI 10.25039/CIE.DS.xvudnb9b). It is the measured table describing how the average eye responds to each wavelength, and all spectral colour depends on it. Licence: **CC BY-SA 4.0**, which needs attribution and keeps that licence on the table itself. It goes in its own data file with a notice. Benefit: the authoritative reference, with no approximation error. Approval includes downloading the CSV (a few tens of KB) from cie.co.at | A published curve fit: no data licence, but an approximation, which weakens every "spectral reference" claim |
| 2 | Should colour profiles embedded in glTF images be used? | **No by default**, as the standard requires. The editor reports the profile it found, and a per-image "From file" choice uses it. Standalone textures use their profile automatically | Always use them: fewer clicks, but some glTF files would look different from other viewers |
| 3 | Fix the glass attenuation colour (K5)? | **Yes, in D3.** Tinted glass changes slightly. The frozen fixtures F4-ord2 and F4-cine8 change by design and get new baselines | Leave it and log it as a defect |

Product defaults chosen in this plan, open to change at the gates: calibration off until the
user runs it; surround dim; thin film on; dispersion on; lights and emission unchanged;
perceived brightness off.

## Decision log

- **2026-12-17, D0.**
  - Audit done against `730ad4e`; corrections K1–K12 above.
  - Both baselines verified by hash.
  - Release build of `730ad4e` in `C:/ir-m9d`, compared with `m9c-c10-vis` and
    `m9c-c10-gb`: on each opaque path 22 of 24 captures are byte-identical and F4-woit's two
    are within its `woit-order` class. Validation layers were not enabled for this identity
    run.
  - Release tests: 143 of 143 pass in the worktree. Debug was not built in D0.
  - The worktree sits at a short path because long worktree paths break the cook tests
    (Windows path limit).

- **2026-12-17, owner approval and decisions.**
  - The plan is approved.
  - Decision 1. The owner asked for the newer CIE standard in place of CIE 1931. The newer
    2° observer is CIE 2015 (CIE 170-2:2015). A straight swap was not recommended: every RGB
    colour space and the display's calibration are defined by CIE 1931, and no exact
    conversion between the two observers exists. The owner chose to **carry both**: CIE 1931
    as the default route into ACEScg, CIE 2015 as a switchable observer, with the default
    picked by eye at gate 3. The owner approved downloading `CIE_xyz_1931_2deg.csv` and
    `CIE_cfb_stv_2deg.csv` from files.cie.co.at (both CC BY-SA 4.0).
  - Decision 2: embedded profiles in glTF images are ignored by default, reported in the
    editor, with a per-image "From file" choice. Standalone textures use theirs.
  - Decision 3: the glass attenuation colour is fixed in D3; F4-ord2 and F4-cine8 get new
    baselines.
- **2026-12-17, D1 (spectral foundation).**
  - Added `src/renderer/color/Spectral.{h,cpp}`, the two CIE tables under
    `src/renderer/color/cie/` (the unmodified CSV files, generated sources and a README),
    `tools/color/GenerateCieTables.py`, `tests/renderer/SpectralTests.cpp`, ADR-0018
    Amendment 2 and a `THIRD_PARTY_NOTICES.md` entry.
  - Both CSV files match the SHA-256 that CIE publishes in each dataset's metadata. The
    generator checks this and copies every number as text.
  - Evidence (the new test, Debug and Release):
    - CIE illuminant A: x 0.44757, y 0.40744 against the published 0.44758, 0.40745.
    - Planckian chromaticities at nine temperatures from 1,000 K to 10,000 K agree with the
      four-decimal tabulation within 1.5e-4, and with Krystek's fit within 5e-4 from 1,000 K
      to 15,000 K. A separate Python integration of the CSV gives the same values.
    - Equal-energy white: (0.33331, 0.33329) for CIE 1931 and (1/3, 1/3) for CIE 2015.
    - Step size, 1 nm against 0.1 nm: chromaticity differs by at most 2e-6 (CIE 1931) and
      1.7e-5 (CIE 2015, whose table starts abruptly at 390 nm); a smooth reflectance band
      differs by 2.5e-5. All far below a visible difference.
    - D65 maps to RGB (1,1,1) within 1e-12, and Rec.709 primaries given as XYZ land on the
      frozen Rec.709 → ACEScg matrix within 1e-6.
    - Blackbody colour stays inside AP1 from 1,000 K to 40,000 K under both observers.
    - Blackbody luminance at 2,042 K is 598,592 nits against the 600,000 of the old candela
      definition.
  - Observer difference on blackbody chromaticity, before alignment: about 0.005 in x at
    3,000 K, under 0.001 near 6,500 K, about 0.004 at 15,000 K. Warm lights come out
    slightly redder and cool lights slightly bluer under CIE 2015.
  - As first committed (`1b2f85c`), the CIE 2015 observer was aligned at the equal-energy
    white, with the D65 alignment an open owner question.
  - Tests: 144 of 144 pass on Debug and Release (143 before, plus `SpectralTests`). One
    Debug run under `-j 8` failed `TaskSystemTests` (a FIFO-order check at line 208); it
    passed 30 of 30 alone and on the full rerun. It is a timing flake unrelated to this
    slice, noted for the hand-off.
  - Frozen set against `m9c-c10-vis` and `m9c-c10-gb`: 0 failures on both opaque paths
    (F4-woit within its `woit-order` class, as in D0). Validation layers were not
    enabled for this run; D1 adds no GPU code. No runtime code calls the new functions yet,
    so no image changes.

- **2026-12-17, D1 follow-up (D65 alignment).**
  - The owner approved downloading `CIE_std_illum_D65.csv` (CIE standard illuminant D65,
    CC BY-SA 4.0, DOI 10.25039/CIE.DS.hjfjmt59). It matches CIE's published SHA-256.
  - The CIE 2015 observer is now aligned at D65: daylight is the same colour under both
    observers (tested to 1e-12), and is RGB white to the rounding of the four-decimal D65
    that the colour spaces quote (within 3e-4).
  - D65 chromaticity from the spectrum: (0.31273, 0.32902) under CIE 1931, against the
    published (0.31272, 0.32903); (0.31345, 0.33080) under CIE 2015 before alignment.
  - Blackbody colour in ACEScg at luminance 1, CIE 2015 minus CIE 1931, after alignment:

    | Kelvin | Red | Green | Blue |
    |---:|---:|---:|---:|
    | 2,000 | +0.017 | −0.006 | −0.011 |
    | 3,000 | +0.020 | −0.007 | −0.011 |
    | 5,000 | +0.007 | −0.003 | +0.002 |
    | 6,500 | −0.001 | −0.001 | +0.013 |
    | 10,000 | −0.013 | +0.003 | +0.030 |
    | 15,000 | −0.022 | +0.005 | +0.042 |

    Warm lights are about 1.5% redder and cool lights 2–3% bluer under CIE 2015. The
    difference on thin film and dispersion is measured in D5 and D6.
  - The D65 spectrum is also available as the illuminant for the thin-film and dispersion
    references.
  - Tests: 144 of 144 on Debug and Release.

- **2026-12-17, D2a (display adaptation in the operators).**
  - Added `DisplayAdaptation.{h,cpp}` and applied it in Iridium Neutral and ACES 2 through
    `OutputOperatorParameters::adaptation`. It is part of `OutputLutRequest` and its key:
    identity settings key as absent, operators that ignore it do not rebake, and a
    non-identity setting generates even on the pinned ACES 2 route.
  - Settings live in `ApplicationConfig::displayAdaptation`, never in the project file.
    New options: `--display-black-nits`, `--surround`, `--surround-strength`,
    `--surround-model`. The measurement route pins `--display-black-nits 0` and
    `--surround dim`.
  - Both formulas were read from the ITU reports: the lift in BT.2390-8 section 5.4.1 (later
    editions move it to BT.2408), the ambient rule in BT.2390-9 section 6.2.
  - Found while testing: in the SDR rendering Iridium Neutral shows scene 1.0 at 90 nits,
    not 100, because the knee sits at 80. The surround therefore pivots on where scene 1.0
    is actually shown, for both operators.
  - Evidence (`DisplayAdaptationTests`, `OutputLutServiceTests`, at 100, 460 and 1,000
    nits): white, peak and black fixed under surround; increasing everywhere; hue kept
    within 1° on test colours; black shows at the black level as a neutral grey; identity
    settings give bit-identical operator output; AgX and PBR Neutral ignore the settings;
    a baked table holds the adapted operator's nodes.
  - Tests: 145 of 145 on Release. On Debug all pass except the `TaskSystemTests` flake
    noted in D1. It is not caused by M9d: the owner checkout's own Debug binary from
    2026-12-16 fails the same check 13 times in 60 on this machine today, and Release
    builds from October fail 1 in 60.
  - Frozen set against `m9c-c10-vis` and `m9c-c10-gb` with the new route pins: 0 failures
    on both opaque paths (22 of 24 byte-identical each, F4-woit within its class).
    Validation layers were not enabled; D2a adds no GPU code.
  - End to end, Iridium Neutral with `--surround dark --display-black-nits 0.05` against the
    same run without them: all 12 final images change (at most 9 code values) and all 12
    scene images are byte-identical, so only the output transform is affected.
  - Still to do in D2: the evaluation-set runs per surround, the per-machine calibration
    file with display identity (D2b), the full-frame cap, and the calibration screen (D2c).

- **2026-12-17, D2b (per-machine calibration file).**
  - Added `src/app/DisplayCalibration.{h,cpp}` (profiles, selection, per-value resolution)
    and `DisplayCalibrationFile.{h,cpp}` (`display.calibration.json`, schema 1, atomic
    write, gitignored). The EDID parser now gives a display identity
    (`DisplayCapabilities::displayId`).
  - `FrameOrchestrator` resolves the display once per change (display, settings or
    calibration), never per frame, and builds the LUT request from the result: peak,
    reference white capped at the full-frame level, black level and surround.
  - New options: `--display-profile`, `--display-full-frame-nits`,
    `--display-calibration-file`. `--peak-nits`, `--reference-white-nits` and the D2a
    options now record that the command line gave them, so they win over a profile.
  - Deviation from the plan: the full-frame level does not set HDR10 `MaxFALL` (see "Full
    frame" above).
  - Evidence (`DisplayCalibrationTests`, `DisplayCapabilitiesTests`,
    `ApplicationCliParityTests`): selection order and the ambiguous case; each command-line
    value wins on its own; the measurement route's pins give the identity even under a
    bright-room profile; the cap; clamping; file round trip; malformed files and newer
    schemas are reported and never overwritten.
  - Tests: 146 of 146 on Release and Debug. Frozen set against `m9c-c10-vis` and
    `m9c-c10-gb`: 0 failures on both opaque paths (validation layers not enabled; no GPU
    code in D2b).
  - Not yet built: the editor window for profiles, which comes with the calibration screen
    in D2c.

- **2026-12-17, D2c (calibration screen). Gate 1 is ready for the owner.**
  - Added `display_calibration.frag` and `DisplayCalibrationPattern` (RHI), drawn by the
    output pass in place of the transform while active; `editor/DisplayCalibrationSession`
    (steps, patterns, resulting profile); the `Edit > Display Calibration` window and the
    full-window calibration screen; `--display-test-pattern`; and
    `IridiumDisplayAdaptationEval`.
  - The calibration screen's draft previews live on the scene steps: the frame loop
    resolves the display with the draft in place of the chosen profile, and the table
    rebakes in the background as usual (no drain).
  - Edited calibration is adopted at once and saved 500 ms after the last edit, like the
    editor preferences.
  - Evidence: see `docs/milestones/M9d-gate1-report.md`. Pattern values are exact in SDR,
    HDR10 and scRGB captures; the frozen set is unchanged on both opaque paths with
    synchronisation validation on (0 messages on 48 captures); 147 of 147 tests pass on
    Release and Debug.
  - Not covered by automation: the editor window and step controls (no test clicks them),
    and the HDR10 encode pass's lifted clamp (captures are taken before it). Both are part
    of the owner's check.
  - `IridiumColorEval` was not extended per surround. The focused evaluation tool gives
    the per-surround numbers at 100, 460 and 1,000 nits instead.

- **2026-12-18, owner gate 1: passed.**
  - The calibration screen works on the AW3225QF in both HDR modes.
  - The appearance-model method (the stronger one) is the default room method. It already
    is in code (`SurroundModel::AppearanceModel`). BT.2390 stays selectable per profile.
  - The defaults stand: no profile until the user calibrates, dim room, no black lift.

- **2026-12-18, D3a (glass attenuation colour, K5).**
  - `complex_material_body.glsl` converts the attenuation colour to ACEScg before the
    absorption is derived from it.
  - Frozen set: only F4-ord2 and F4-cine8 change, scene and final, identically on both
    opaque paths; everything else is byte-identical or within its class. The change is
    small: 0.5% and 1.1% of pixels, at most 4 and 6 code values, mostly a little more red
    (the bluish tint is less saturated in ACEScg).
  - New frozen hashes (both paths): F4-ord2 scene `6722bb3d…`, final `1face782…`; F4-cine8
    scene `e0d2699d…`, final `ed004b2b…`. The new baselines are written at the end of D3.
- **2026-12-18, D3b–c (wide-gamut textures, embedded tags, per-image setting).**
  - Added `TextureColorGamut` (settings, matrices, texel conversion), `TextureSourceColor`
    (PNG `cICP`, `iCCP`, `sRGB`; JPEG ICC; an in-repo ICC matrix-profile reader),
    `GltfImageColorSpace` (the per-image setting), the manifest field, the binding flag,
    the packed bits and the shader switch in the standard, complex and probe-capture
    shaders. No new library: PNG profile data is inflated with the vendored stb decoder.
  - Untagged textures are byte-identical: the frozen set matches the D3a captures on both
    opaque paths with synchronisation validation on, and the untagged fixture cook keeps
    its cook key.
  - End to end (`tools/m9d/Run-GamutEvaluation.ps1`, fixture
    `assets/benchmarks/m9d/gamut_charts.gltf`, validation on, 0 messages), twelve patches
    per chart, error against the colour each code value means in its own gamut, in ΔE ITP
    with scene 1.0 at 203 nits. The numbers are the same on both opaque paths and for the
    emissive, lit (base-color view) and unlit rows:

    | Texture gamut | Read as sRGB (before): mean / max | Tag honoured (after): mean / max |
    |---|---:|---:|
    | Display P3 | 21.2 / 41.8 | 0.55 / 1.50 |
    | Rec.2020 | 50.7 / 88.0 | 0.41 / 1.03 |
    | ACEScg | 57.6 / 93.4 | 0.01 / 0.02 |

  - The remaining error after conversion is BC7 precision: converted texels are no longer
    whole 8-bit codes, and the worst patch (P3 magenta) is off by 0.0057 in one channel.
    The ACEScg chart needs no conversion and is exact. The fixture cooks at iteration
    quality.
  - Tests: 148 of 148 on Release and Debug (new: `TextureColorGamutTests`; additions to
    `MaterialRuntimeTests`).

- **2026-12-18, D3 completed (albedo check view, editor controls, new baselines).**
  - *Albedo check* (`RenderDebugView::AlbedoPlausibility`, 27, `--debug-view albedo-check`):
    `include/albedo_plausibility.glsl` with the CPU twin `material/AlbedoPlausibility.h`.
    Limits from the Substance PBR Guide, part 2, as linear luminance: a non-metal darker
    than 30 sRGB (blue; dim cyan between 30 and the strict 50) or brighter than 240 sRGB
    (red); a metal reflecting less than 180 sRGB (orange). In range shows the luminance as
    grey. The deferred pass has no metalness, so it treats a normal-incidence reflectance
    above 0.2 as metal; forward materials use their metalness.
  - GPU against the CPU rule on the gamut fixture (108 patches, both opaque paths,
    validation on): largest difference 0.0024; all four non-metal classes appear. The metal
    class is covered by the CPU test only: the fixture has no metal.
  - *Editor.* Selecting an image of a model in the asset browser shows "Texture colour
    space" (sRGB, From file, Display P3, Rec.2020, ACEScg), stored under the model's
    `texture_color_spaces`. A standalone colour texture gets a "Colour gamut" choice. The
    albedo check is in both view-mode lists. No automated test clicks these controls.
  - *Standalone textures: a deviation from owner decision 2, closed in D3e.* The decision
    said standalone textures use their embedded profile automatically. At this commit they
    were tagged by hand and converted to Rec.709 (clipped). Raised with the owner, who
    asked for automatic detection and wide storage; see the D3e entry.
  - *Baselines.* `out/m7r/captures/m9d-d3-vis` and `m9d-d3-gb` (in the M9d worktree) are
    the frozen TAA-off baselines from here on. They equal `m9c-c10-*` except F4-ord2 and
    F4-cine8 (D3a). They move to the main checkout at the hand-off.
  - ADR-0018 Amendment 3 records the display-calibration and input-accuracy rules.

- **2026-12-18, D3e (standalone textures; owner: "build both").**
  - The owner chose automatic detection with wide storage for standalone textures, which
    closes the deviation noted above.
  - `TextureImporter::parse` reads the file's colour information for a standalone colour
    texture with no gamut setting. When the file declares a wider gamut it converts the
    decoded images to ACEScg, marks the parsed document, and emits one extra pinned
    identity (`iridium.texture.embedded-color`). The cooked manifest then says ACEScg.
    Images inside models never take this path: the model's settings decide for them.
  - *Cache keys.* Declaring the identity re-parses every standalone texture once; only a
    texture whose embedded gamut was used gets a new cook key. Checked with the cook tool
    against a pre-M9d build (the main checkout's Release binary of 2026-12-16):

    | Texture | Pre-M9d key | M9d key | M9d tool on the pre-M9d cache |
    |---|---|---|---|
    | No colour tag | `014d9ef1…` | `014d9ef1…` (same) | cache hit, not recooked |
    | Display P3 `cICP` | `acc637ec…` | `53703cae…` (new) | recooked, no stale reuse |

    The model fixture's two cook keys are unchanged.
  - *Who reads standalone textures.* Traced: no runtime path assigns a standalone texture
    to a material today (`MaterialInstance::setTextureBinding` has no caller outside tests),
    and the thumbnail generator is the only reader of cooked standalone textures. The flag
    is in the texture manifest, so a future binding path picks it up the same way models do
    (noted on `MaterialTextureBinding`).
  - *Thumbnails.* A texture stored in ACEScg is converted back to sRGB for its thumbnail.
    Before this, the wide model textures added in D3b showed desaturated thumbnails.
  - *Editor.* A standalone colour texture's "Colour gamut" is From file (default), sRGB,
    Display P3, Rec.2020 or ACEScg.
  - Evidence (`StandaloneTextureColorTests`, through the real importer and thumbnail
    code): an untagged PNG cooks as before; the same PNG with a Display P3 tag is stored in
    ACEScg, reports it, and its thumbnail shows the colour an sRGB display would; turning
    detection off gives the untagged bytes; tagging by hand gives the same bytes as the
    file's tag.
  - Tests: 150 of 150 on Release and Debug. Frozen set against `m9d-d3-vis` and
    `m9d-d3-gb`: 0 failures on both opaque paths (22 of 24 byte-identical each, F4-woit
    within its class). Validation layers were not enabled; D3e adds no GPU code.

- **2026-12-18, D4a (colour temperature for lights).**
  - *Schema.* Light source and cooked versions are 3: `colorMode`, `colorTemperatureKelvin`
    (1,000 to 40,000, default 6,500) and `colorTintDuv` (within ±0.05, default 0), appended
    after the existing properties. Both colours persist. Version 2 lights migrate to RGB
    mode and report nothing; version 1 lights continue through both migrations. ADR-0007
    Amendment 1.
  - *Colour.* `renderer/lighting/LightColor.h` is the one place a light's colour is
    computed. RGB mode is unchanged. Temperature mode calls the D1 blackbody function with
    the tint, in ACEScg at luminance 1. A 1,500 K light has a negative blue in Rec.709 and
    keeps its colour (tested).
  - *Tint.* `blackbodyChromaticity(kelvin, duv, observer)` and `blackbodyAcesCg(kelvin,
    duv, observer)`: an offset in CIE 1960 (u, v) at right angles to the locus, positive
    above it. 6,504 K with +0.0032 is D65 and gives an RGB-white light (1.0000, 1.0000,
    1.0000).
  - *Observer.* New project setting: `--color-observer cie1931|cie2015`, project file
    `color.observer`, Project Settings "Standard observer". Changing it rebuilds
    temperature lights only; RGB lights keep their records and revisions. The measurement
    route pins CIE 1931.
  - *Editor.* The light section moved out of `InspectorPanel.cpp` into
    `InspectorLightDrawer.cpp`, and its merge rule into `editor/LightEdit.h` (tested). New
    controls: Colour from (RGB, Temperature), a logarithmic temperature slider, five
    presets (Candle, Tungsten, Daylight, D65, Shade), Tint, and a preview swatch that says
    when the colour is more saturated than sRGB can show.
  - *Fixtures.* A benchmark light may give `color_temperature_kelvin` and `color_tint_duv`.
    `assets/benchmarks/m9d/blackbody-manifest.v1.json` (18 fixtures, generated) lights the
    chart model with one light each.
  - *Pinned contracts.* The two frozen scene contracts gained an `m9d_d4Supersession`
    block: the runtime component manifest, canonical source, cook key and cooked artifact
    all change because the light component changed. Cooked scenes must be recooked.
  - **Spectral-reference error, blackbody lights** (`tools/m9d/Run-BlackbodyEvaluation.ps1
    -Validation`; 17 lights from 1,000 K to 40,000 K, four of them tinted; 0 validation
    messages). The GPU result is a lit neutral patch divided by the same patch under an
    RGB white light. The reference is a separate Python integration of Planck's law from
    the CIE CSV files, sharing no code with the engine.

    | Run | Largest error (ACEScg, luminance 1) | Largest relative error |
    |---|---|---|
    | Visibility path, CIE 1931 | 0.00035 | 0.024% |
    | Visibility path, CIE 2015 | 0.00043 | 0.016% |
    | GBuffer path, CIE 1931 | 0.00035 | 0.024% |

    The residual is the precision of the 16-bit scene target.
  - Tests: 152 of 152 on Release and Debug (new: `LightComponentV3Tests`, `LightEditTests`;
    extended: `SpectralTests`, `LightExtractorTests`, `LightProbeReplayTests` with
    temperature lights and observer changes in its 300 random sequences). Frozen set
    against `m9d-d3-vis` and `m9d-d3-gb` with sync validation: 0 failures on both opaque
    paths, 0 validation messages.
  - Not covered by automation: the Inspector and Project Settings controls themselves
    (their merge rule and the setting's round trip are tested; nothing clicks them).
  - **Finding, for the owner: RGB lights are not normalised by luminance.** ADR-0007
    says an RGB light's colour is normalised "to unit AP1 Y". The code divides by the
    AP1 green channel instead. A coloured RGB light therefore differs from its stated
    lux or candela:

    | RGB light colour | Actual brightness against the stated value |
    |---|---|
    | White | 1.00 |
    | Warm white (255, 214, 170) | 1.05 |
    | The fixtures' orange (1, 0.5, 0.25 linear) | 1.11 |
    | Amber (255, 160, 60) | 1.20 |
    | Pure red | 3.07 |
    | Pure blue | 5.10 |
    | Pure green | 0.78 |
    | Cyan | 0.84 |

    Temperature lights are exact. Correcting RGB lights is one line, but it changes the
    brightness of every coloured light in existing scenes and re-baselines every frozen
    fixture with a coloured light. Left unchanged pending the owner's decision.

- **2026-12-18, D4b (emission from a temperature).**
  - *Where it lives.* An Iridium material edit, stored with the existing material edits
    under `/extensions/IRIDIUM_materials_emission_temperature/{mode, temperature,
    emissivity}`. The imported material is untouched. ADR-0018 Amendment 4.
  - *Modes.* Off (default), Colour only, Physical, as proposed in the design section.
    Both temperature modes are built so the owner can compare them at gate 3. The
    emissive texture is a luminance mask in both.
  - *Scale.* Physical emission uses the lights' scale: a scene-linear 1 is 10,000 nits
    (`EmissionNitsToScene`, held equal to the lights' constant by a test). Examples from
    the fixture: 1,000 K is 7.5 nits, 1,500 K is 16,500 nits, 2,042 K is 600,000 nits (the
    platinum point of the old candela).
  - *Limit.* The scene target is 16-bit float. Physical emission is limited to 200 million
    nits (reached at about 4,300 K with emissivity 1), tested to keep every channel under
    65,000 from 1,000 K to 40,000 K under both observers. The editor shows the luminance
    asked for and says when it is limited; the cook reports `MATERIAL_EMISSION_LIMITED`.
  - *Identity.* The compiled-material record is a strict binary format, and adding fields
    to it would have forced every model to be recooked. The emission settings are an
    optional 13-byte trailing block written only when the edit is on, and they enter the
    content hash only then. A material with the edit off is bit-identical to one without
    it: content hash, cooked record and packed record (tested).
  - *Observer.* Materials are packed once at load. The packed record carries the
    temperature and which observer its colour was computed under, and
    `IRenderBackend::setMaterialColorObserver` keeps every live material at the project's
    observer: on allocation, on update, and for all of them when it changes. A run under
    CIE 2015 exercises it (the materials are packed under CIE 1931 and re-derived).
  - *Shader.* `include/material_emission.glsl` replaces three copies of the emission code.
    Materials without the edit take the same arithmetic as before: the frozen set is
    byte-identical on both opaque paths.
  - *Editor.* Asset Details, material parameters: "Emission from temperature" (Off, Colour
    only, Physical), a logarithmic temperature slider, and Emissivity in Physical mode,
    with the luminance in nits underneath.
  - *Not built.* A temperature per texel (a heat map for hot metal). The colour is one
    value per material; the texture can only scale it.
  - **Spectral-reference error, emission** (`tools/m9d/Run-EmissionEvaluation.ps1
    -Validation`; `assets/benchmarks/m9d/emission_panels.gltf`, twelve panels; 0
    validation messages). Each panel's scene-linear value against its settings, computed
    by a separate Python integration of Planck's law, including the luminance in nits.

    | Run | Largest relative error |
    |---|---|
    | Edits on, visibility path, CIE 1931 | 0.064% |
    | Edits on, visibility path, CIE 2015 | 0.086% |
    | Edits on, GBuffer path, CIE 1931 | 0.064% |
    | Edits off (every panel as authored) | 0.061% |

  - *Fixture housekeeping.* The alternative sidecars of the D3 and D4 fixtures repeated
    their asset's IDs, and the editor's asset catalog logged a duplicate-ID warning for
    each (22 from the D3 fixture since D3, found here). They are now named
    `*.sidecar.json`, which the catalog does not scan. Cook keys are unchanged. The
    emission fixture uses the current model importer (version 8): material edits are not
    part of the legacy revision the frozen fixtures pin.
  - Tests: 153 of 153 on Release and Debug (new: `MaterialEmissionTests`). Frozen set
    against `m9d-d3-vis` and `m9d-d3-gb` with sync validation: 0 failures on both opaque
    paths, 0 validation messages. Hidden editor run under CIE 2015, 200 frames with
    validation: exit 0, 0 validation messages, 0 catalog warnings. After the sidecar
    rename the gamut and blackbody evaluations were rerun: both reproduce their
    recorded numbers (gamut: the D3 table; blackbody lights: the D4a table), with 0
    validation messages.
  - Not covered by automation: the material editor controls themselves (the edit layer,
    compile, cook, pack and render are tested; nothing clicks the controls).

- **2026-12-18, RGB lights corrected to their stated brightness (owner: "fix RGB lights
  first").**
  - `normalizedAp1LightChromaticity` divides by AP1 luminance instead of the green
    channel. One function; no shader, schema or stored value changes. ADR-0007
    Amendment 1 records it.
  - Frozen set, both opaque paths, sync validation, 0 validation messages. Eight
    fixtures are byte-identical to `m9d-d3-*` (F4-woit within its class). Four changed,
    and they are the four with coloured lights:

    | Fixture | Light colours (linear Rec.709) | Pixels changed | Mean scene luminance |
    |---|---|---|---|
    | F5-hetero | five lights, warm white to orange and blue | 18.1% | x0.993 |
    | F5-point | the harness's orange and blue point lights | 56.9% | x0.879 |
    | F6-probe | (1, 0.91, 0.78) and (0.22, 0.48, 1) | 3.6% | x0.999 |
    | F6-probecap | the same two | 2.6% | x1.000 |

    New hashes (scene, final), the same on both paths for F5 and per path for F6:

    | Fixture | Path | Scene | Final |
    |---|---|---|---|
    | F5-hetero | both | `4cab169c…` | `92dfbc82…` |
    | F5-point | both | `e96faa94…` | `77d4edbf…` |
    | F6-probe | visibility | `4811901c…` | `6db8283a…` |
    | F6-probe | GBuffer | `c24f962e…` | `125c10a0…` |
    | F6-probecap | visibility | `2c48e303…` | `6624a264…` |
    | F6-probecap | GBuffer | `0e47e5ee…` | `dd5f943e…` |

  - **Frozen baselines are now `out/m7r/captures/m9d-d4-vis` and `m9d-d4-gb`** (full
    images; do not prune; move to the main checkout at hand-off). They equal `m9d-d3-*`
    except these four fixtures. `m9d-d3-*` are pruned to summaries.
  - Tests: 153 of 153 on Release and Debug. `LightingReferenceTests` now holds every
    colour to luminance 1.
  - The owner's own scenes: coloured RGB lights change brightness by the inverse of the
    factors in the D4a table (a pure red light is 3.07 times dimmer, pure blue 5.10
    times, pure green 1.28 times brighter). White lights and temperature lights do not
    change.

- **2026-12-18, D5 (spectral thin film).** ADR-0018 Amendment 5.
  - *Model.* `material/ThinFilm.h` and `include/thin_film.glsl`: the exact Airy series
    per polarisation with exact Fresnel coefficients; the eye's response to each cosine
    from a nine-Gaussian fit to the D1 tables under CIE D65, in ACEScg, for both
    observers; two terms summed exactly and the rest in closed form. The constants are
    generated by `tools/color/FitThinFilmSensitivity.py` into
    `material/ThinFilmSensitivityData.h` and `include/thin_film_data.glsl` (`--check`
    holds both files to the CIE tables and to each other).
  - *What was tried and measured on the way* (`IridiumThinFilmEval`, largest error in
    ACEScg reflectance over thickness 0 to 2,000 nm, film index 1.2 to 2.2, six view
    angles and base reflectance 0.02 to 0.98):

    | Variant | Largest error | Mean error |
    |---|---|---|
    | Response: four Gaussians (the published layout), our fit | about 0.08 in the response | |
    | Response: nine Gaussians | 0.014 (CIE 1931), 0.017 (CIE 2015) in the response | |
    | Series cut after 2 terms | 0.153 | 0.0012 |
    | Series cut after 3 terms | 0.132 | 0.0009 |
    | Series cut after 8 terms | 0.015 | 0.0004 |
    | 2 terms, then the rest with the last term's response | 0.192 (worse) | 0.0011 |
    | **2 terms, then the rest as a fading geometric series (built)** | **0.017** | **0.0004** |
    | The three-cosine tint it replaces | 0.995 | 0.62 |

  - **Spectral-reference error, thin film (CPU model).** Against the exact Airy formula at
    every nanometre under CIE D65 (`material/ThinFilmReference.h`, the D1 integrator):

    | Observer | Largest error | Over a dielectric base | Mean error | Largest ΔE ITP | Mean ΔE ITP |
    |---|---|---|---|---|---|
    | CIE 1931 | 0.0169 | 0.0021 | 0.0004 | 3.12 | 0.15 |
    | CIE 2015 | 0.0197 | 0.0025 | 0.0005 | 2.45 | 0.19 |

    The largest errors are at a view cosine of 0.1 over a base reflectance of 0.9 and
    above. ΔE ITP is for the film lit by white at 203 nits. **Tolerance adopted:** largest
    error under 0.02, under 0.004 over a dielectric base, mean under 0.0008
    (`ThinFilmTests`).
  - **Spectral-reference error, thin film (GPU, end to end).**
    `tools/m9d/Run-ThinFilmEvaluation.ps1 -Validation`, 0 validation messages.
    `assets/benchmarks/m9d/thin_film_panels.gltf` (generated): twelve film-coated panels
    lit head-on. A capture divided by the capture with thin films off is the film's
    reflectance over the base's. The reference is a separate Python integration of the
    Airy formula at each sampled pixel's own view angle.

    | Run | Largest error | Mean error |
    |---|---|---|
    | Spectral, CIE 1931, visibility path | 0.0016 | 0.0003 |
    | Spectral, CIE 1931, GBuffer path | 0.0016 | 0.0003 |
    | Spectral, CIE 2015 | 0.0021 | 0.0004 |
    | Spectral at strength 0.5 | 0.0008 | 0.0001 |
    | Three-cosine diagnostic, against the tint itself | 0.0001 | 0.0000 |

    Strength 0 is byte-identical to thin films off.
  - *Shader and CPU agree.* `VulkanShaderParityTests` runs `thin_film.glsl` on the GPU
    against `ThinFilm.h` over 432 cases: within 2e-4 relative.
  - *K6 fixed.* Without a thickness texture the CPU twin used the mean of minimum and
    maximum; it now uses the maximum, as glTF specifies and the shader always did.
  - *Controls.* `--thin-film on|off`, `--thin-film-strength 0-1`, `--thin-film-model
    spectral|cosine`; project file `color.thin_film*`; Project Settings. Resolved into
    packed material records with the observer (`setMaterialProjectSettings`, which
    replaces D4b's `setMaterialColorObserver`). A thin-film lobe keeps its authored factor
    in `parameters[4]`.
  - *Modelling limits, stated.* The base is its normal-incidence reflectance: a metal is a
    very dense dielectric, with no phase change of its own. A coloured base is treated
    channel by channel. Both are shared with the reference, so they are not in the error
    above. The film is evaluated at the view angle once per pixel and enters the lobe
    through a Schlick curve, not per light at the half vector.
  - *Lab file.* `assets/benchmarks/m2/complex_closure_lab.gltf` is the only older file with
    a thin film. Its image changes; no frozen fixture uses it. The
    shadow-depth sweep route that renders it (O05) passes with this build, 0 validation
    messages.
  - Tests: 154 of 154 on Release and Debug (new: `ThinFilmTests`; extended:
    `VulkanShaderParityTests`). Frozen set against
    `m9d-d4-vis` and `m9d-d4-gb` with sync validation: 0 failures on both opaque paths, 0
    validation messages (no frozen fixture has a thin film; the complex material shader
    changed and is byte-identical for them). Hidden editor run under CIE 2015 at thin-film
    strength 0.5, 200 frames with validation: exit 0, 0 messages.
  - Not covered by automation: the Project Settings controls themselves.
- **2026-12-19, D6 (raster dispersion).** ADR-0018 Amendment 6.
  - *Formula, confirmed from the Khronos text* (KHR_materials_dispersion, ratified):
    dispersion = 20 / Abbe number, and
    n(lambda) = max(n_d + (n_d - 1) / V * (523655 / lambda^2 - 1.5168), 1), lambda in nm.
    The extension's own real-time note offsets red and blue by half the F-to-C spread;
    Iridium evaluates the formula at each sampled wavelength instead.
  - *Model.* `material/Dispersion.h` and `include/dispersion.glsl`. A pixel of dispersive
    glass makes its usual lookup at the material's index (the centre), then one lookup per
    wavelength, evenly spread over 380 to 730 nm, each refracted with its own index through
    the same code path (refract, project, reject foreground leaks, environment fallback).
    Each is weighted by the colour that wavelength contributes: the D1 response under CIE
    D65 in ACEScg as a 36-knot table, for both observers, generated by
    `tools/color/GenerateDispersionWeights.py` into `material/DispersionWeightData.h` and
    `include/dispersion_data.glsl`. The result is centre + sum of weight x (lookup -
    centre), which is exact wherever every wavelength sees the same thing: the mean colour
    inside the fixture's glass is (0.2500, 0.2500, 0.2500) without dispersion and
    (0.2501, 0.2502, 0.2498) with it.
  - *Sampling pattern.* With temporal jitter the set is shifted per pixel and per frame
    (frames since the last camera cut, golden-ratio steps). Without it (K8) the shift is
    fixed, so a still image is identical every frame.
  - *Fixture.* `assets/benchmarks/m9d/dispersion_glass.gltf` (generated by
    `tools/m9d/Generate-DispersionAssets.py`): white bars on black behind four turned
    glass sheets (thin-glass path) and four closed glass lenses (layered-glass path,
    closed glass as the plan required), dispersion 0 to 4, one frosted. Two manifest
    fixtures: a still camera and a 0.6 m pan over 120 frames.
  - **Sample count (K7).** `tools/m9d/Run-DispersionEvaluation.ps1 -Validation`, 26 runs,
    0 validation messages. Differences are in scene-linear ACEScg inside the dispersive
    glass, as a percentage of the mean value there, against 64 wavelengths.

    | Wavelengths | Fixed pattern, sheets | Fixed pattern, lenses | TAA still, mean of 8 frames | TAA pan, per frame |
    |---|---|---|---|---|
    | none (dispersion off) | 8.92% | 5.43% | 6.87% | 3.80% |
    | 1 | 10.07% | 6.09% | 3.98% | 2.78% |
    | 2 | 8.08% | 5.07% | 2.46% | 1.80% |
    | 4 | 2.76% | 1.53% | 1.02% | 0.76% |
    | **8 (default)** | **0.60%** | **0.36%** | **0.19%** | **0.14%** |
    | 16 | 0.10% | 0.11% | | |
    | 32 | 0.07% | 0.06% | | |

    One fixed wavelength is worse than none: it shifts the image without splitting it.
  - **Dispersion temporal evidence.** Frame-to-frame variation over eight resolved frames
    (per-pixel standard deviation, percent of the mean), still camera:

    | Wavelengths | All glass | Sheets | Lenses |
    |---|---|---|---|
    | none (the anti-aliasing's own variation) | 0.14% | 0.09% | 0.17% |
    | 1 | 0.51% | 0.40% | 0.58% |
    | 2 | 0.35% | 0.25% | 0.42% |
    | 4 | 0.26% | 0.17% | 0.32% |
    | 8 | 0.23% | 0.12% | 0.29% |
    | 64 | 0.23% | 0.12% | 0.30% |

    Moving (the pan), how much each frame's difference from the 64-wavelength frame
    changes from one frame to the next: 4.44% (1), 2.88% (2), 1.21% (4), 0.23% (8).
    **Chosen: 8 wavelengths, with and without temporal anti-aliasing, in both glass
    paths.** It is the smallest count whose variation equals the reference's, and the two
    paths behave alike, so one count serves both (K7's separate counts were not needed).
    TAA's reactive rule is unchanged. Four is the candidate if gate 4 timing asks for a
    cheaper setting.
  - *Checks.* Strength 0 is byte-identical to dispersion off. Glass with no dispersion
    authored and every pixel outside the glass are byte-identical with the feature on.
    GBuffer opaque path, 64 wavelengths: identical to the visibility path. CIE 2015
    against CIE 1931 at 64: 0.33% apart. Strength 0.5 lies between off and full.
    `VulkanShaderParityTests` runs `dispersion.glsl` against `Dispersion.h` over 1,296
    cases.
  - **Deviation from the plan (K9), for the owner to see.** The plan said dispersion would
    get separate shader programs so every existing shader stayed byte-identical. As built,
    like thin film in D5, it is a branch inside the shared glass shader, taken only by
    materials with a dispersion lobe. Reason: separate programs need a per-draw pipeline
    switch in four layered and forward passes, a large backend change for a branch that
    is coherent per draw. Consequence: the SPIR-V of the four refractive programs changed.
    Images did not: the frozen set is byte-identical. Whether the untaken branch costs
    anything is measured at gate 4 with the batched timing; if it does, the separate
    programs are built then.
  - *Controls.* `--dispersion on|off`, `--dispersion-strength 0-1` (scales every
    material's dispersion), `--dispersion-samples`, `--dispersion-static-samples` (1 to
    64); project file `color.dispersion*`; Project Settings. Resolved into the packed
    record with the other material project settings: the dispersion lobe keeps its
    authored value in `parameters[1]`, with the effective value in `[0]` and the counts in
    `[2]` and `[3]`. The measurement route pins on, strength 1, 8 and 8.
  - *Limits, stated.* The zero-distance contact case in layered glass has no bending, so
    it shows no dispersion (as planned). Fresnel reflection and absorption use the centre
    index. A wavelength that is totally reflected contributes the centre lookup. The
    blurred lookup of rough glass is not widened by the wavelength spacing. Weighted OIT
    and opaque materials have no refraction lookup and no dispersion. Each sample's
    weight can be negative in a channel (ACEScg primaries lie outside the spectral
    locus there); the sum is clamped at zero.
  - *Carried.* The compiler still emits `MATERIAL_DISPERSION_TRANSPORT_DEFERRED_M6` and
    `MATERIAL_IRIDESCENCE_M2_APPROXIMATION`; both texts are now out of date. Removing them
    touches pinned cook diagnostics, so it is left for D8.
  - Tests: 155 of 155 on Release and Debug (new: `DispersionTests`; extended:
    `VulkanShaderParityTests`, `ApplicationCliParityTests`). Frozen set against
    `m9d-d4-vis` and `m9d-d4-gb` with sync validation: 0 failures on both opaque paths, 0
    validation messages. Hidden editor run under CIE 2015 at dispersion strength 0.5, 200
    frames with validation: exit 0, 0 messages.
  - Not covered by automation: the Project Settings controls themselves. No timing was
    run (batched to gate 4): eight extra refraction lookups per dispersive pixel is the
    cost to measure.
- **2026-12-19, gate 3 prepared.** `tools/m9d/Run-EyeCheck.ps1`: 13 live HDR cases on
  engine-generated scenes (blackbody lights at four temperatures, emission panels under
  both observers, thin film old and new under both observers, dispersion off, 8 and 4
  wavelengths in a pan, the albedo check view). It uses the product output and this
  machine's `display.calibration.json`. All 13 start and run 60 frames hidden (exit 0).
  Waiting for the owner: the look of each, the default observer, and whether Colour only
  or Physical leads in the editor.
- **2026-12-19, gate 3 PASSED (owner).** Lights, emission, thin film and dispersion look
  right on the reference display.
  - *Default observer: CIE 2015.* `Color::ProductDefaultObserver`; the application and
    editor defaults use it, so a project that does not name an observer gets CIE 2015.
    `Color::DefaultObserver` (the library and function default) stays CIE 1931, and the
    measurement route still pins CIE 1931, so the frozen set and the evidence scripts are
    unaffected. For scale: on the thin-film panels the two observers differ by at most
    about 6% in one channel.
  - *Emission from temperature: Physical leads.* The editor lists Off, Physical, Colour
    only. Stored mode values are unchanged (1 colour only, 2 physical), so no material or
    cooked record changes.
  - Tests: 155 of 155 on Release and Debug.
- **2026-12-19, D7 (perceived brightness, Helmholtz-Kohlrausch).** ADR-0018 Amendment 7.
  Both uses are OFF by default; gate 2 decides.
  - *Formulas, checked against sources before use* (the papers are paywalled; each was
    confirmed from a second source: the colour-science library's implementation and a
    peer-reviewed restatement for Nayatani; two open implementations for Fairchild and
    Pirrotta; the open-access paper for High, Green and Nussbaum).
  - *Model built:* Nayatani (1997) for luminous colours, variable-achromatic-colour method
    (`renderer/color/PerceivedBrightness.h`, GLSL twin `include/perceived_brightness.glsl`).
    It gives a factor from chromaticity alone: the luminance of the grey that looks as
    bright, over the colour's own luminance. Choices: the white point is the scene neutral,
    ACEScg (1, 1, 1); the adapting-luminance term is held at 1 (its value near 64 cd/m2);
    the leading constant is 1 / 1.3086^3 so neutral is exactly 1; the result is limited to
    0.5 to 3; a strength s applies factor^s.
  - *Why this one.* As luminance ratios for full Rec.709 colours (the CIELAB models at
    display white):

    | Colour | Nayatani (built) | Fairchild and Pirrotta | High, Green and Nussbaum |
    |---|---|---|---|
    | red | 1.95 | 1.89 | 2.49 |
    | orange | 1.35 | 1.28 | 1.57 |
    | yellow | 1.15 | 1.02 | 1.22 |
    | green | 1.31 | 1.14 | 1.50 |
    | cyan | 1.17 | 1.06 | 1.29 |
    | blue | 2.34 | 7.03 | 6.14 |
    | magenta | 1.68 | 2.10 | 3.28 |

    The three agree in direction and roughly in size except on blue and magenta, where the
    two CIELAB models are far outside the lightness and chroma they were fitted to (object
    colours of L* 30 to 87; light display colours of L* 80 and above). They also need a
    white level, which scene-referred colour does not have. Nayatani's form was made for
    lights and depends only on chromaticity. Its own validity range could not be verified,
    hence the limit of 3 (Rec.2020 blue is 2.53 before the limit).
  - *Metering.* `exposure_histogram.comp` multiplies each sampled pixel's luminance by
    factor^strength (`range.w`; 0 skips it). Setting: `AutoExposureSettings::
    perceivedBrightness`, `--exposure-perceived-brightness 0-1`, project file
    `exposure.perceived_brightness`, a slider with the other auto-exposure controls.
  - *Emissive balance.* A project setting (`--emissive-balance 0-1`, `color.
    emissive_balance`, Project Settings) that divides each emitter's strength by its
    emissive factor colour's factor^strength, resolved into the packed record with the
    other material project settings: no per-pixel cost. The authored strength is kept in
    `surfaceParameters[3]` (feature bit 26) while it is applied, so turning it off restores
    the record exactly. Not changed: emission from temperature (its colours lie near
    white, and Physical must stay physical) and the colours inside emissive textures (only
    the factor colour is seen).
  - **Evidence** (`tools/m9d/Run-PerceivedBrightnessEvaluation.ps1 -Validation -Hdr`, 20
    runs, 0 validation messages; fixture `assets/benchmarks/m9d/hk_signs.gltf`, eight
    signs of equal luminance; the scorer evaluates the model independently in Python).

    | Sign | Model factor | Balanced / authored (GPU) | Expected |
    |---|---|---|---|
    | white | 1.000 | 1.0000 | 1.0000 |
    | yellow | 1.149 | 0.8706 | 0.8707 |
    | orange | 1.350 | 0.7405 | 0.7405 |
    | green | 1.307 | 0.7650 | 0.7651 |
    | cyan | 1.174 | 0.8518 | 0.8520 |
    | magenta | 1.677 | 0.5965 | 0.5964 |
    | red | 1.952 | 0.5124 | 0.5123 |
    | blue | 2.336 | 0.4281 | 0.4281 |

    Largest relative error 0.031%. Metering, the exposure the meter asks for:

    | Frame | By luminance | By perceived brightness | Change |
    |---|---|---|---|
    | All eight signs | EV100 9.948 | 10.136 | 0.19 stop darker |
    | Red and blue signs close up | 9.676 | 10.132 | 0.46 stop darker |
    | White sign close up | 11.314 | 11.314 | none (identical) |

    The close-up changes by less than the signs' own factors (about 1 stop) because the
    dim neutral wall is metered too.
  - *Shader and CPU agree.* `VulkanShaderParityTests`: 1,126 colours and strengths within
    2e-3 relative.
  - Tests: 156 of 156 on Release; Debug 155 of 156 on the first run (`TaskSystemTests`,
    the known flake, PR #16; four reruns pass). New: `PerceivedBrightnessTests`. Frozen set
    against `m9d-d4-vis` and `m9d-d4-gb` with sync validation: 0 failures on both opaque
    paths, 0 validation messages. Hidden editor run with both features on, 200 frames with
    validation: exit 0, 0 messages.
  - *Gate 2 material.* `docs/milestones/M9d-gate2-report.md`; live cases
    `tools/m9d/Run-EyeCheck.ps1 -Gate 2`; HDR captures in `out/m9d/gate2`.
  - Not covered by automation: the editor controls. No timing run (batched to gate 4): the
    metering adds arithmetic to 1 pixel in 256 only when on; emissive balance has no
    per-pixel cost.
- **2026-12-19, gate 2 DECIDED (owner): both off.** Perceived-brightness metering and
  emissive balance stay off by default and remain available as settings. No default
  changed, so nothing is re-baselined. Gate 2 stills pruned.
- **2026-12-19, D8 (clean-up).** The compiler no longer emits
  `MATERIAL_IRIDESCENCE_M2_APPROXIMATION` or `MATERIAL_DISPERSION_TRANSPORT_DEFERRED_M6`:
  both described behaviour M9d replaced.

- **2026-12-19, gate 4 (owner: timing go-ahead) and the thin-film loop fix.**
  - *Protocol.* `tools/m9d/Run-CostTiming.ps1` (new) drives
    `tools/m9/Run-FeatureAdmission.ps1` once per effect: 3 fresh native-4K Release
    processes per side (A,B,B,A,A,B), 300 + 2,000 frames, `-RequireQuiet`, visible window
    on the AW3225QF (the Kamvas is not connected; owner approved), display held awake.
    54 processes, 7.5 minutes, every exit 0, 0 steady-frame allocations and 0 drains in
    every run. The runner gained `-FixtureId`/`-FixtureManifest`/`-ModelArtifactA|B` (any
    fixture as the one route, a cooked model per side). The glass route is `T-TF-glass`:
    `T-PC2-glass-*` cannot load while the owner's edited Porsche 930 sidecar differs from
    its pinned hash.
  - *Effect costs*, GPU frame median, ms (A → B, B − A; B slower in 3/3 pairs except
    surround):

    | Effect (route) | A | B | B − A |
    |---|---|---|---|
    | Dispersion off → 8 wavelengths, TAA (`m9d_dispersion_pan_v1`) | 1.576 | 2.200 | +0.624 |
    | Dispersion 4 → 8 wavelengths | 1.914 | 2.199 | +0.285 |
    | Thin film off → spectral (`m9d_thin_film_panels_v1`) | 0.907 | 1.131 | +0.224 |
    | Colour emission → temperature emission (`m9d_emission_panels_v1`) | 0.929 | 0.939 | +0.010 |
    | Metering by luminance → perceived brightness (`m9d_hk_signs_v1`, histogram pass +0.007) | 1.124 | 1.133 | +0.009 |
    | Reference output → bright surround, black 0.5 nits (T-F1-all) | 1.028 | 1.027 | −0.001 (persistent memory +28 MB) |

    The dispersion and thin-film fixtures fill much of the screen with that material, so
    these are near the worst case: dispersion costs about 0.07 ms per wavelength there
    (off → 4: +0.34, 4 → 8: +0.29), all in the transparent forward pass.
  - *M9d against pre-M9d* (`730ad4e`, worktree `C:\ir-base-m9d`), measurement route, GPU
    frame: T-F1-all 0.813 → 0.830 (+0.017, all in the complex opaque forward pass);
    T-F5-hetero 0.995 → 0.998 (+0.003); **T-TF-glass 3.215 → 3.509 (+0.294)**, of which
    the transparent forward pass 0.694 → 0.949 (+37%). That glass has no film and no
    dispersion.
  - *Cause* (bisected with hidden GPU-timer runs, which rank passes correctly): D5
    (`6e18c81`), not D6. The dispersion branch (K9 deviation) costs nothing when untaken:
    pre-D6 and current match within 0.001 ms. The thin-film function summed its nine
    Gaussians in a constant-bound loop; the GPU compiler unrolled it, and the nine copies
    slowed every material sharing the shader although the branch is never taken (stubbing
    the call, or one Gaussian instead of nine, restored 0.69 ms; `[[dont_flatten]]` and
    `[[dont_unroll]]` alone did not).
  - *Fix.* The term count is a run-time value: the packed iridescence lobe's
    `parameters[5]` (`ThinFilmData::GaussianCount`, written when the lobe is packed), passed
    to `iridiumThinFilmReflectance(..., gaussians)`. The film is evaluated once after the
    lobe loop, behind `[[dont_flatten]]`. Hidden GPU timers, transparent forward pass on
    T-TF-glass: 0.941 → 0.699 (pre-M9d 0.691).
  - *Checks after the fix.* Thin-film evaluation with validation: largest error 0.0016
    (CIE 1931) and 0.0021 (CIE 2015) as before, strength 0 byte-identical to off, 0
    messages. Frozen set against `m9d-d4-vis` and `m9d-d4-gb` with sync validation: 0
    failures on both opaque paths. Tests 156 of 157 on Release and Debug; the failure is
    `BenchmarkManifestTests` (the owner's edited Porsche 930 sidecar against its pinned
    hash; not this change).
  - *Confirmed in a visible window* (`m9d-g4b`, same protocol, `-Only base,thin-film`, 24
    processes, 201 s, every exit 0, preflight quiet, 0 allocations and 0 drains). M9d
    against pre-M9d, GPU frame median ms:

    | Route | Pre-M9d | M9d with the fix | B − A | Before the fix |
    |---|---|---|---|---|
    | T-F1-all | 0.812 | 0.824 | +0.012 (+1.5%) | +0.017 |
    | T-F5-hetero | 0.995 | 1.000 | +0.005 (+0.5%) | +0.003 |
    | T-TF-glass | 3.212 | 3.262 | +0.049 (+1.5%) | +0.294 |

    On T-TF-glass the transparent forward pass is 0.693 → 0.707 (+0.013; it was +0.255),
    with deferred lighting +0.014, visibility resolve +0.011 and the output transform
    +0.003. The remaining 1.5% is M9d's shared shader additions (texture-gamut switch,
    emission include, material project-setting bits), spread over passes; no single cause
    above 0.015 ms.
  - *Thin film re-timed with the fix* (`m9d_thin_film_panels_v1`): off 0.857 → spectral
    1.028, **+0.171 ms** (was +0.224), all in the complex opaque forward pass (0.260 →
    0.425). The fixture covers most of the screen with film.

## Completion report

Written 2026-12-19 at `a2a3629` plus this documentation commit. M9d was merged to `main`
early as PR #18 (with PR #17 cook cancel and PR #19 dispersion without a volume); the gate 4
fix and this report follow in one more pull request from `m9d-colour-fidelity`.

### What changed

| Item | Delivered | Default |
|---|---|---|
| Spectral foundation (D1) | CIE 1931 and CIE 2015 2° observers and CIE D65 from the published tables; Planck integration; spectrum to ACEScg. One code path for every spectral item. | Product observer CIE 2015 (gate 3); measurement route pins CIE 1931 |
| Display calibration and surround (D2) | Per-machine, per-display profiles in gitignored `display.calibration.json`; black level, full-frame limit, room surround (appearance model or BT.2390) inside the operator and the output-table key; `Edit > Display Calibration` and a full-window calibration screen. | No profile until calibrated; dim room; no black lift |
| Input accuracy (D3) | Display P3, Rec.2020 and ACEScg textures reach ACEScg unclipped; embedded tags read (PNG `cICP`, `iCCP`, `sRGB`, JPEG ICC); per-image setting for model images, automatic for standalone textures; albedo check view; glass attenuation colour fixed. | Model images sRGB unless set; standalone From file |
| Blackbody (D4) | Light schema 3: RGB or Temperature (1,000–40,000 K, tint); emission from temperature as an Iridium material edit (Off, Physical, Colour only). RGB lights now have their stated brightness. | RGB mode for existing lights; emission edit off |
| Spectral thin film (D5) | Airy series with a nine-Gaussian response, GPU and CPU twins; replaces the three-cosine tint (kept as a diagnostic). | On, strength 1, spectral |
| Raster dispersion (D6) | glTF dispersion drawn: per-wavelength refraction lookups with a control-variate sum, jittered under TAA; works with or without a volume (PR #19). | On, strength 1, 8 wavelengths |
| Perceived brightness (D7) | Nayatani factor for auto-exposure metering and emissive balance. | Both off (gate 2) |

Every image-changing feature has a switch and, where it applies, a strength; disabled is
byte-identical to absent (tested per slice).

### Interfaces affected

- Light source and cooked versions 3 (ADR-0007 Amendment 1). **Cooked scenes need a recook.**
- `OutputOperatorParameters::adaptation`, `OutputLutRequest` (display adaptation in the key).
- `IRenderBackend::setMaterialProjectSettings` (observer, thin film, dispersion, emissive
  balance resolved into packed material records on the CPU; feature bits 23–26).
- Packed complex lobes: iridescence `parameters[4]` authored factor and `[5]` Gaussian
  count; dispersion `[0]` effective, `[1]` authored, `[2]`/`[3]` sample counts.
- Compiled material: optional trailing emission-temperature block.
- Texture manifest gamut flag; model sidecar `texture_color_spaces`; pinned identity
  `iridium.texture.embedded-color`.
- `RenderDebugView::AlbedoPlausibility` (27). Histogram push constant `range.w`.
- Command line: `--display-*`, `--surround*`, `--color-observer`, `--thin-film*`,
  `--dispersion*`, `--exposure-perceived-brightness`, `--emissive-balance`,
  `--display-test-pattern`; all pinned on the measurement route.
- `tools/m9/Run-FeatureAdmission.ps1` gained single-fixture routes with a cooked model per
  side; new tools under `tools/m9d/` and `tools/color/`.

### Evidence required by the prompt

| Item | Result | Detail |
|---|---|---|
| Blackbody lights against the spectral reference | Largest relative error 0.024% (CIE 1931, both opaque paths), 0.016% (CIE 2015) | D4a |
| Emission from temperature | Largest relative error 0.064% (CIE 1931), 0.086% (CIE 2015), luminance in nits included | D4b |
| Thin film, CPU model against the exact Airy formula per nanometre | Largest 0.0169 / 0.0197 (CIE 1931 / 2015), over a dielectric base 0.0021 / 0.0025, mean 0.0004 / 0.0005; the old tint was 0.995 | D5 |
| Thin film, GPU end to end | Largest 0.0016 (CIE 1931, both paths), 0.0021 (CIE 2015); unchanged after the gate 4 fix | D5, gate 4 |
| Dispersion, sample count | 8 wavelengths: 0.60% (sheets), 0.36% (lenses) fixed pattern; 0.19% under TAA still; 0.14% per frame in a pan, against 64 wavelengths | D6 |
| Dispersion temporal evidence | Frame-to-frame variation at 8 wavelengths 0.23%, equal to the 64-wavelength reference (0.23%) and near TAA's own 0.14%; moving, 0.23% | D6 |
| Dispersion cost on non-dispersive materials | None: pre-D6 and current transparent pass match within 0.001 ms | Gate 4 |
| Input accuracy, before → after (ΔE ITP mean / max) | Display P3 21.2 / 41.8 → 0.55 / 1.50; Rec.2020 50.7 / 88.0 → 0.41 / 1.03; ACEScg 57.6 / 93.4 → 0.01 / 0.02 | D3 |
| Calibration and surround, both display modes | Gate 1 passed in HDR 400 True Black (460 nits) and HDR Peak 1000. Iridium Neutral: hue shift 0.00°, 0 of 62 colours out of gamut in every surround; ACES 2: hue shift at most 2.09° (appearance model), 0.30° (BT.2390). | `M9d-gate1-report.md` |
| Helmholtz-Kohlrausch | Built and measured (emissive balance within 0.031% of the model; metering 0.19 to 0.46 stop darker on saturated signs). **Owner decision: both off by default.** | D7, `M9d-gate2-report.md` |

### Owner gates

1. Calibration and surround: passed 2026-12-18 (appearance model is the default room method).
2. Helmholtz-Kohlrausch: decided 2026-12-19, both uses off by default.
3. Materials and lights by eye: passed 2026-12-19 (CIE 2015 default observer; Physical leads
   in the emission editor).
4. Timing: go-ahead 2026-12-19; run, fix and confirmation above.

### Frozen-set changes

Baselines are now `out/m7r/captures/m9d-d4-vis` and `m9d-d4-gb`. Against `m9c-c10-*`:

| Fixtures | Reason |
|---|---|
| F4-ord2, F4-cine8 | Glass attenuation colour converted to ACEScg before absorption (K5, owner decision 3); at most 6 code values |
| F5-hetero, F5-point, F6-probe, F6-probecap | RGB lights normalised by luminance, not the green channel (owner: "fix RGB lights first") |

All other captures are byte-identical on both opaque paths (F4-woit within its class), last
checked after the gate 4 fix with synchronisation validation, 0 messages. The two frozen
scene contracts carry an `m9d_d4Supersession` block for light schema 3.

### Costs (gate 4, native 4K, visible window, trimmed protocol)

| Effect | GPU frame B − A | Where |
|---|---|---|
| Dispersion, 8 wavelengths, screen-filling dispersive glass under TAA | +0.62 ms (about 0.07 ms per wavelength; 4 wavelengths +0.34) | Transparent forward pass |
| Spectral thin film, screen-filling film | +0.17 ms | Complex opaque forward pass |
| Emission from temperature | +0.010 ms | Within noise of the lit panels |
| Perceived-brightness metering (off by default) | +0.009 ms | Histogram pass +0.007 |
| Surround and black level | −0.001 ms; +28 MB persistent | Output table only |
| M9d on scenes that use none of it | +0.5% to +1.5% GPU frame (+0.005 to +0.049 ms) | Spread over shared shaders |

No steady-frame allocations or drains in any run. Committed memory is unchanged except the
surround row. Dispersion and thin film are on by default as correctness fixes; their rows
are recorded in `FRAME_BUDGET.md` ("M9d colour-fidelity costs").

### Verification

- Tests: 156 of 157 on Release and Debug at `a2a3629`. The failure, `BenchmarkManifestTests`,
  is the owner-edited Porsche 930 sidecar against its pinned content hash; the owner
  decides whether to re-pin or revert. Known timing flakes: `TaskSystemTests`,
  `AssetEnvironmentPreparationServiceTests`.
- Vulkan validation with synchronisation validation: 0 messages on the frozen set and on
  every M9d evaluation script.
- Both opaque paths for every feature.
- Not covered by automation: the new editor controls (Display Calibration window, light
  temperature, emission, texture colour space, Project Settings entries). The owner used
  them at gates 1 to 3; no test clicks them. The HDR10 encode pass is not captured.

### ADR and roadmap status

- ADR-0018 Amendments 2 to 7 (spectral foundation and observers; calibration and input
  accuracy; blackbody; thin film; dispersion; perceived brightness). Decision 7 is complete.
- ADR-0007 Amendment 1 (light schema 3; RGB normalisation by luminance).
- ROADMAP: M9d `Accepted`, M8 `Ready`. Hand-off `docs/milestones/M9d-to-M8-handoff.md`.

### Remaining risks and deferred work

- Dispersion: Fresnel and absorption at the centre index; no effect in zero-distance
  contact glass, weighted OIT or opaque materials; rough-glass blur not widened.
- Thin film: a metal base is treated as a dense dielectric; evaluated at the view angle,
  not per light.
- Emission: one temperature per material (no per-texel heat map); limited to 200 million
  nits. Emissive balance sees only the factor colour.
- HDR10 `MaxFALL` stays 0. No path binds a standalone texture to a material yet.
- The CIE tables are CC BY-SA 4.0: a packaging note is owed at M14, with the Khronos
  ToneMapping Apache-2.0 text already carried from M9c.
- `T-PC2-glass-*` routes and `BenchmarkManifestTests` are blocked by the edited Porsche 930
  sidecar until it is re-pinned or reverted.
- Files nearest the 2,500-line cap: `GltfModelImporterTests.cpp` 2,463,
  `RenderExtractor.cpp` 2,445, `AssetBrowserPanel.cpp` 2,432.
