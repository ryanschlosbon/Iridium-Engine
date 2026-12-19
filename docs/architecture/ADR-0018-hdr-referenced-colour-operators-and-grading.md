# ADR-0018: HDR-Referenced Colour, Selectable Output Operators, and Perceptual Grading

- Status: Accepted (owner, 2026-12-14), including the scheduling and spectral
  decisions below. Amended 2026-12-15 (owner gate 2): see "Amendment 1" at the end.
  Amended 2026-12-17 (M9d D1, spectral foundation): see "Amendment 2".
  Amended 2026-12-18 (M9d D2 and D3): see "Amendment 3".
  Amended 2026-12-18 (M9d D4, blackbody lights and emission): see "Amendment 4".
  Amended 2026-12-18 (M9d D5, spectral thin film): see "Amendment 5".
  Amended 2026-12-19 (M9d D6, raster dispersion): see "Amendment 6".
  Amended 2026-12-19 (M9d D7, perceived brightness): see "Amendment 7".
- Date: 2026-12-14
- Owners: Renderer (colour and output), platform output, editor
- Refines: ADR-0002 (one scene-linear pipeline, one output transform). Nothing in
  ADR-0002's scene-linear, single-transform or UI-composition contracts changes.
  This record changes which display is the reference, makes the output operator a
  defined interface, and fixes where grading sits. It also refines the colour-grading
  deliverable of M9c in `ROADMAP.md`.

## Context

Owner direction (2026-12-14):

- The default image must be as colour-accurate as the engine can make it. Artists
  then move it wherever they want, starting from a faithful base.
- HDR is the standard for colour decisions. High-quality SDR stays important, but it
  is no longer the reference.

Current state (ADR-0002, M1.5, M1.6, ADR-0013), inspected in source:

- Scene colour is linear ACEScg, FP16, and reaches one output pass.
- The production operator is the Academy ACES 2 Output Transform, baked offline
  (OpenColorIO) into two 128-cubed log-shaper LUTs under `assets/color/`:
  Rec.709 100-nit for SDR, and P3-D65 1000-nit for scRGB and HDR10.
- `Color::OutputOperator` has three values: `Aces2`, `AcesFittedLegacy`
  (per-channel fitted curve, compatibility) and `IdentityClampDiagnostic`.
- The default transport is SDR. `Auto` (ADR-0013) prefers scRGB, then HDR10, then SDR.

ACES 2 already avoids the well-known faults of per-channel RGB tone curves (hue
skew toward the display primaries and exposure-dependent saturation). It compresses
lightness and chroma separately in a colour-appearance model and holds hue. The
default is therefore sound. The gaps are elsewhere:

1. **Display peak is a clamp, not a parameter.** The HDR LUT is fixed at 1000 nits.
   `output.frag` and `hdr_encode.frag` then apply `min(nits, peakNits)`. A 600-nit
   display clips everything between 600 and 1000 nits. A 1600-nit display never
   receives more than 1000.
2. **Scene reference white is fixed.** In the HDR path, paper white scales the UI
   only; the scene's diffuse white sits wherever the pinned transform puts it.
3. **SDR and HDR are two separate assets,** not two renderings from one definition.
   Nothing checks that they express the same intent.
4. **The operator is a closed enum.** A project cannot choose a more neutral
   rendering, and there is no stated contract an operator must meet.
5. **No grading stage exists.** M9c plans ASC CDL, lift/gamma/gain and authored LUTs
   in ACEScct. It has no perceptual controls (hue-selective edits, lightness-
   preserving saturation).
6. **Final quantisation is not dithered.** The only dither in the output pass is on
   the editor grid.

## Decision

### 1. HDR is the reference rendering

Colour decisions are made and judged on the HDR path first. This covers the choice
of default operator, the design of grading controls, look evaluation, and acceptance
evidence for colour work.

- The reference display condition is 1000-nit peak, P3-D65 limited, 203-nit paper
  white, matching the existing defaults (owner decision 2026-12-14).
- This also matches the reference system's main display, an AW3225QF QD-OLED. Its
  EDID reports a 993-nit peak, a 277-nit maximum frame-average luminance, a
  0.0006-nit black level, and primaries slightly wider than P3-D65.
- That display, like other OLEDs, reaches its peak only in small highlights and
  dims when the whole frame is bright. Colour evidence therefore includes
  high-average-luminance scenes, not only small-highlight scenes.
- SDR is a derived rendering of the same intent: the same operator definition and
  the same grade, evaluated at a 100-nit peak. It is not separately authored.
- A colour feature that is defined only for SDR is not admissible as a default.
- Colour evidence records the HDR result first and the SDR result as a derived check.
- The default transport stays SDR (owner decision 2026-12-14), as in ADR-0002. HDR
  is opted into through `Auto` or an explicit transport. `README.md` states that the
  engine is built for HDR first.

### 2. The output transform is parameterised by the display

Peak luminance, scene reference white and limiting gamut are inputs to tone and
gamut mapping. They are not a clamp applied afterwards.

- When any of them changes, the engine regenerates the output LUT (or evaluates the
  operator directly) for those values. The clamp to `peakNits` remains only as a
  safety bound.
- This requires an engine-owned implementation of the ACES 2 algorithm that runs at
  settings-change time. The execution plan chooses CPU or GPU baking by measurement.
- The two pinned Academy LUTs remain in the repository as oracles. The engine's own
  implementation must reproduce them at 100 and 1000 nits within a stated tolerance.
- Live display capabilities (already queried since M1.6b) supply the default peak.
  The user's setting overrides it.

### 3. The output operator is a project-level interface

An operator is one definition that maps exposed scene-linear ACEScg to
display-linear absolute nits in the target primaries, given the display parameters
of decision 2.

Every production operator must:

- be defined for any peak from 100 to 10,000 nits from one set of equations;
- hold hue through compression in a stated perceptual space;
- compress lightness and chroma, not R, G and B independently (out-of-gamut colours
  may trade lightness for chroma toward the gamut cusp; Amendment 1);
- be monotonic and smooth along exposure, hue and chroma ramps;
- bake to the existing shaper-LUT form, so runtime cost does not depend on the
  operator chosen.

Operators:

| Operator | Role |
|---|---|
| ACES 2 | The interchange standard; keeps captures comparable with other tools. Default until 2026-12-15 (Amendment 1). |
| Iridium Neutral | Default since 2026-12-15 (Amendment 1). Minimal look: under neutral light, material colours below reference white reproduce as authored; only highlights and out-of-gamut colours are compressed. Admitted by the decision 4 evidence and the owner at M9c gate 2. |
| ACES fitted (legacy) | Compatibility only. Per-channel; never the default. |
| Identity clamp | Diagnostic only. |

SDR-only or per-channel operators from other tools (for example AgX or Khronos PBR
Neutral as published) may be added as compatibility options. They cannot be a
project default unless they meet the rules above. The operator stays a project and
display decision, never a per-volume one (as M9c already states).

### 4. Operators are compared by measurement

A colour-evaluation set, run in the qualification harness and tests (not in
production code), decides the default and admits new operators. For each operator,
at the HDR reference condition and at SDR:

- hue drift along exposure sweeps of saturated colours, per hue;
- colour-chart reproduction error under neutral light (Delta E ITP for HDR,
  Delta E 2000 for SDR);
- smoothness and monotonicity of exposure, hue and chroma ramps;
- behaviour at the gamut boundary and on the neutral axis;
- agreement between the HDR and SDR renderings of the same scene;
- LUT interpolation error against direct evaluation.

The default changes from ACES 2 only if another operator is better on this set and
the owner approves the change.

Owner decision (2026-12-14): Iridium Neutral is built and compared against ACES 2.
The comparison is delivered to the owner as a breakdown of where each operator is
better, for colour accuracy and for artistic flexibility, with HDR captures the
owner can judge on the reference display. The owner then chooses the default.

### 5. Grading is scene-referred and sits before the operator

- Grading operates on scene-linear colour after exposure and before the output
  operator. It is the same grade for SDR and HDR.
- M9c's planned controls stay as written: white balance, ASC CDL, lift/gamma/gain
  and authored 3D LUTs in ACEScct. These are the interchange-compatible set.
- Perceptual controls are added beside them: hue-selective hue, chroma and lightness
  edits; lightness-preserving saturation and vibrance; tinting by luminance zone.
- The proposed space for the perceptual controls is the OKLab family. OKLab is
  scale-equivariant, so hue and relative chroma do not change with exposure, which
  makes it usable on scene-referred values. M9c confirms or replaces this choice by
  evidence.
- Display-referred colour difference and HDR evaluation use a luminance-aware space
  (ICtCp). OKLab is not used as the basis of an HDR output operator.
- Grade and operator together are a pure colour function. They may be combined into
  one LUT, so grading need not add a per-pixel pass. M9c measures this.

### 6. Final quantisation is dithered

The last write to an integer target (8-bit SDR, 10-bit PQ) applies sub-LSB dither.
The scene-linear and capture domains are unaffected. Byte-exact fixture captures
either pin the dither pattern or disable it; the execution plan states which.

### 7. Supporting colour work approved by the owner (2026-12-14)

Each item is admitted under the usual evidence tier in its milestone plan.

- **Input accuracy.** Texture colour spaces are tagged and honoured at import, so
  wide-gamut albedo and emissive reach ACEScg without being clipped to Rec.709. A
  debug view flags albedo outside the physically plausible range.
- **Viewing conditions and HDR calibration.** A calibration screen sets peak, black
  level and reference white for the user's display. A surround setting (dark, dim,
  bright room) adjusts the rendering for the viewing environment.
- **Perceived brightness of saturated colours** (the Helmholtz-Kohlrausch effect).
  Approved to implement for auto-exposure metering and emissive balance. It becomes
  a default only after a with/without comparison and breakdown that the owner
  accepts.
- **LUT precision at the gamut edge.** The evaluation set decides between a higher
  LUT resolution and direct evaluation of the operator. M1.6c recorded a rare large
  interpolation error there.
- **HDR screenshots.** Final-output captures in an HDR format with the display
  metadata, so colour work can be viewed and judged as it was shown.

- **Spectral evaluation of the sky.** Approved for the physically based atmosphere
  (roadmap M10b): scattering is computed over more than three wavelength bands and
  projected into ACEScg once.

Spectral treatment beyond the sky (owner decision 2026-12-14, all approved). The
renderer stays RGB (ACEScg) everywhere else; spectral evaluation is used only where
the result depends continuously on wavelength, and is projected to ACEScg once:

- **Blackbody emitters.** Colour temperature (Kelvin) becomes an input for lights and
  an optional temperature-driven emission input for materials. The Planck spectrum is
  integrated against the CIE colour-matching functions when the value changes (no
  per-frame cost), giving exact chromaticity and relative luminance. ADR-0007's
  photometric units are unchanged; the light schema version advances.
- **Thin-film interference.** The current three-wavelength cosine approximation is
  replaced by a physically based spectrally integrated Airy model (Belcour and Barla
  2017 class, as in the glTF iridescence reference), in the shared material code with
  a matching CPU reference so deferred, forward and future RT agree.
- **Dispersion.** Imported glTF dispersion is currently compiled but not rendered.
  A raster approximation is added: per-pixel stochastic wavelength selection offsets
  the screen-space refraction lookup and TAA accumulates the result, on dispersive
  materials only. Physically complete dispersion (internal paths, gem fire) belongs
  to ray-traced transmission.
- **Spectral reference path tracer.** The M11 reference path tracer is spectral
  (hero-wavelength sampling), so every RGB approximation above, the sky, and the
  output pipeline can be measured against a physical reference.

## Consequences

- HDR users get a tone scale fitted to their display instead of a clipped 1000-nit
  image. This is the largest visible change.
- The LUT becomes a generated resource keyed by operator, display parameters and
  grade, not only a shipped asset. Shipped LUTs become verification oracles.
- `Color::OutputOperator` and the persisted output configuration gain an operator
  and a schema version bump; existing projects load as ACES 2.
- Output-transform changes that alter final pixels need new final-image baselines.
  Scene-linear captures are unchanged, because nothing before the output pass moves.
- The colour-evaluation set is new harness work and must exist before any default
  changes.
- M9c's grading deliverable widens. Its acceptance gate ("consistent across SDR and
  HDR") is restated as: authored and judged in HDR, verified in SDR.

## Related direction, not decided here

These follow from the same owner discussion. Each needs its own record or milestone
plan before work starts.

- **Stylised lighting closure.** Cel and other non-photorealistic shading as a
  closure type under ADR-0001, evaluated inside light integration: each light's
  shading-and-shadow term passes through an artist ramp, light colour stays
  continuous, and indirect light is a separate term with its own optional ramp.
  This requires lighting to keep direct diffuse, direct specular, shadow visibility
  and indirect terms separable until composition. It is not a post-process.
- **Vision effects.** Local exposure, low-light (scotopic) colour and acuity
  response, and an exposure-compensation curve keyed to metered luminance. All are
  scene-referred, driven by the absolute luminance that ADR-0007's photometric units
  provide, and set per post-process volume.

## Scheduling (owner decision 2026-12-14)

- **M9c (camera and post-process stack)** takes the core colour work, in this order:
  the colour-evaluation set and HDR screenshots first (every later comparison depends
  on them); the engine-owned, display-parameterised ACES 2 (decision 2); the operator
  interface (decision 3); grading with both the interchange set and the perceptual
  controls (decision 5); final-output dither (decision 6); and the Iridium Neutral
  versus ACES 2 comparison and breakdown (decision 4), after which the owner chooses
  the default.
- **M9d (colour fidelity)**, immediately after M9c: the calibration screen and
  viewing-surround setting, the perceived-brightness (Helmholtz-Kohlrausch) work for
  metering and emissive balance, input accuracy (texture colour-space tagging and the
  albedo plausibility view), blackbody colour temperature, physically based thin film,
  and the raster dispersion approximation.
- **M10b:** spectral sky and atmosphere (decision 7).
- **M11:** ray-traced dispersion and the spectral reference path tracer.

## Resolved questions

1. Accepted, with the M9c/M9d split above (owner, 2026-12-14).
2. Spectral treatment extends to blackbody emitters, thin film and dispersion, plus a
   spectral reference path tracer (owner, 2026-12-14); see decision 7.

## Rejected alternatives

- **Keep SDR as the reference and scale it up for HDR.** Produces false HDR and
  makes the future-facing path the derived one. M1.6c already rejected the scaling.
- **Adopt an OKLab-based operator as the default.** OKLab has no model of absolute
  luminance and is defined around SDR reference white. Good for grading, weak as the
  basis of an HDR output transform.
- **Replace ACES 2 outright with a custom operator.** Loses interchange and a
  maintained reference. A custom operator must first win on measured evidence.
- **Apply grading after the operator (display-referred).** The grade would differ
  between SDR and HDR and between displays, and would need re-authoring per target.
- **Per-volume output operators.** The operator depends on the display, not on where
  the camera is. Blending two operators has no defined meaning.

## Amendment 1: Iridium Neutral is the default (owner, 2026-12-15)

M9c owner gate 2 (`docs/milestones/M9c-gate2-report.md`) compared ACES 2 and Iridium
Neutral on the decision 4 evaluation set and on HDR captures. The owner chose
**Iridium Neutral with gamut compression focus 1** as the default operator.

- **Evidence.**
  - Neutral is better on chart reproduction: luminance-matched ΔE ITP 0.73–0.85
    against 6.47 at HDR 1000; ΔE 2000 0.37–0.38 against 1.66 in SDR.
  - It holds hue better at full saturation in the core exposure range.
  - With focus 1, its HDR chroma ramps are as smooth as ACES 2's: 1 significant
    reversal against 3.
  - ACES 2 remains better on HDR/SDR agreement in the highlights, on SDR chroma ramps
    at the AP1 blue corner, and for interchange.
- **Rule change (decision 3).** "Chroma is compressed at constant hue and lightness"
  becomes: chroma is compressed at constant hue. Out-of-gamut colours may trade
  lightness toward the lightness of the display gamut's cusp, along the ACES 2 focus
  geometry. The amount is set by Iridium Neutral's gamut compression focus: 0 is
  constant lightness (the original rule), 1 the default. Colours inside the display
  gamut are not affected. Reason: at constant lightness, AP1-edge blues keep the high
  lightness the appearance model gives them, and turn paler as they get more saturated
  (chroma reversals).
- **What does not change.**
  - ACES 2 stays available for interchange and a filmic look (Project Settings >
    Output operator, `--output-operator aces2`).
  - The measurement route pins ACES 2 with the Academy table.
  - A schema 1 `project.settings.json`, written before operators existed, keeps ACES 2.
  - Reference white stays an Iridium Neutral input: 203 nits by default (BT.2408),
    capped at the peak, so SDR uses 100.

## Amendment 2: The spectral foundation and its observers (owner, 2026-12-17)

Decision 7 approved spectral evaluation for blackbody emitters, thin-film interference,
dispersion and the sky, each projected to ACEScg once. This amendment fixes how that
projection is done, so that every spectral feature uses the same one
(`src/renderer/color/Spectral.h`, M9d D1).

- **One foundation.** Colour-matching tables, Planck's law, the spectrum to ACEScg
  projection and the CPU reference integrator live in one place. No feature carries its
  own tables or its own projection. Nothing in it runs per pixel.
- **The default observer is CIE 1931 2°.** ACEScg, sRGB, Rec.709, Rec.2020, the HDR10
  signal and display calibration are all defined in CIE 1931 coordinates. It is
  therefore the only observer with an exact route into the engine's colour space and
  out to the display.
- **CIE 2015 2° is a second, switchable observer** (CIE 170-2:2015, cone-fundamental
  based). The owner asked for the newer standard because it models the eye better,
  which matters most on narrow-primary displays such as QD-OLED.
  - No RGB colour space is defined by it, and no exact conversion to CIE 1931 exists.
  - Its XYZ is therefore aligned to CIE 1931 with a Bradford scaling, and the CIE 1931
    matrices are applied after that. This is an approximation and is documented as
    one.
  - The alignment white is the CIE D65 spectrum: the scaling puts D65 as CIE 2015 sees
    it on D65 as CIE 1931 sees it. Daylight is therefore the same colour under both
    observers, and they differ only on other spectra.
  - Which observer is the default is decided by the owner at M9d gate 3, from the
    measured and visible difference on blackbody lights, thin film and dispersion. Until
    then CIE 1931 is the default.
- **Light convention.** Emitted light adapts D65 to the ACES white with Bradford, the
  adaptation already inside the engine's Rec.709 to ACEScg matrix. Light with D65's
  chromaticity is RGB (1, 1, 1), and a light given as Rec.709 RGB and the same light
  given as a spectrum agree.
- **Surface convention.** A reflectance or transmittance spectrum is integrated under
  an illuminant, and that illuminant's white becomes RGB white. A factor of 1 at every
  wavelength is RGB (1, 1, 1).
- **Photometry does not follow the observer.** Luminance in cd/m² is defined by V(λ),
  the ȳ of CIE 1931, with 683.002 lm/W at its peak. ADR-0007's photometric units are
  unchanged whichever observer gives the colour.
- **Data.** The two observer tables and the D65 spectrum are the CIE's own 1 nm
  datasets, kept unmodified with their generated sources under
  `src/renderer/color/cie/`, under CC BY-SA 4.0 (see `THIRD_PARTY_NOTICES.md`). The
  generator checks each file against the SHA-256 the CIE publishes. Owner approval:
  2026-12-17.

## Amendment 3: Display calibration and input accuracy as built (owner, 2026-12-18)

Decision 7 approved a calibration screen with a surround setting, and texture colour
spaces "tagged and honoured at import". M9d built both (D2 and D3). This amendment
records the rules that came out of the owner's decisions on the way.

**Display calibration and surround (decision 2 and decision 7).**

- Calibration belongs to one screen in one room. It is stored per machine and per
  display (`display.calibration.json`, not in git, keyed by an identity read from the
  EDID), never in the project file and never in a volume. It reaches the image only
  as output-operator display parameters and as part of the output table's key.
- A display holds named profiles, because a monitor does not report its HDR mode:
  the owner's reports the same peak in True Black 400 and in Peak 1000. A profile is
  chosen by the command line, then by the user's saved pick, then automatically when
  it is the only one made at the peak Windows reports.
- Per value the order is: command line, calibration profile, then the existing
  sources (Windows, EDID, project). The measurement route pins the identity.
- The display parameters are peak, black level, reference white, a full-screen
  limit that caps the reference white, and the surround. Iridium Neutral and the
  engine's ACES 2 apply black level and surround; AgX, Khronos PBR Neutral and the
  pinned Academy tables do not.
- The default surround is dim (the reference: no change). The default method for a
  dark or bright room is the appearance model's surround constants (owner, gate 1);
  the gentler ITU-R BT.2390 rule stays selectable per profile.
- The HDR10 frame-average field stays "unknown". It describes the content, which
  depends on the scene, not the panel.

**Input accuracy (decision 7).**

- "Honoured at import" is refined for glTF. glTF 2.0 says colour information embedded
  in an image must be ignored, so a glTF image is read as sRGB by default. The model's
  import settings can set a colour space per image, including "from file", and an
  ignored wide gamut is reported at import (owner decision, 2026-12-17).
- A wide-gamut base colour, emissive or specular-glossiness diffuse texture is
  converted to ACEScg when it is cooked and stored that way; the material reads it
  without the Rec.709 matrix. Other colour inputs are converted to Rec.709. An
  untagged texture is cooked and rendered exactly as before, with the same cook key.
- A standalone colour texture is not bound by glTF's rule: it uses the gamut its own
  file declares, automatically, and is stored in ACEScg when that is wider than sRGB.
  It can be told to ignore the file, or given a gamut by hand. Only a texture whose
  embedded gamut is used gets a new cook key.
- Anything that shows a wide texture outside the material path converts it back for
  the display it draws on (asset thumbnails are sRGB).
- The tags are Display P3, Rec.2020, ACEScg, or a matrix taken from an ICC profile.
  HDR transfer functions are out of scope: colour textures are 8-bit.
- The albedo check view flags base colours outside the ranges of the Substance PBR
  Guide: darker than 30 sRGB (50 strict) or brighter than 240 sRGB for a non-metal,
  and under 180 sRGB for a metal's reflectance, tested on luminance.
- The glass attenuation colour is converted to ACEScg like every other authored
  colour. It was not before; two frozen fixtures changed and were re-baselined.

## Amendment 4: Blackbody lights and emission as built (M9d D4, 2026-12-18)

Decision 7 listed blackbody lights and emission. Director decisions 3 and 4 of M9d
fixed how. This amendment records what was built; the light schema itself is ADR-0007
Amendment 1.

**The observer is a project setting.**

- `--color-observer cie1931|cie2015`, project file `color.observer`, Project Settings
  "Standard observer". CIE 1931 is the default until the owner chooses at gate 3. The
  measurement route pins CIE 1931.
- It changes only colours computed from a spectrum: lights and emission set by a
  temperature today, thin film and dispersion when they arrive. A change takes effect
  on the next frame, with no reload: lights are re-extracted, and the backend
  re-derives the emission colour of loaded materials in place.

**Emission from a temperature is an Iridium material edit.**

- It is stored with the other material edits, under the glTF-style extension name
  `IRIDIUM_materials_emission_temperature` (`mode`, `temperature`, `emissivity`). The
  imported material is not changed, and turning the edit off restores it.
- Three modes. *Off* (the default): the imported emission. *Colour only*: the imported
  emission's brightness, with the hue of a blackbody at the temperature. *Physical*:
  the luminance Planck's law gives a body at that temperature, times an emissivity, on
  the same photometric scale as lights (a scene-linear 1 is 10,000 nits). Which of
  the two temperature modes the editor leads with is the owner's choice at gate 3.
- In both temperature modes the emissive texture is a mask: its luminance scales the
  emission and its hue is ignored, so the temperature alone sets the colour.
- Physical emission is limited to 200 million nits, so no channel can overflow the
  16-bit scene target. A blackbody passes that at about 4,300 K with emissivity 1.
  The material editor and the cook say when the limit applies.
- A temperature per texel (a heat map) is not built. The colour is one value per
  material.

**Off is bit-identical to absent.** A material that does not use the edit has the same
content hash, the same cooked record and the same packed GPU record as before, so
every existing cooked model and cache key stands. The cooked material record gains a
13-byte trailing block only when the edit is on; its schema version is unchanged.

**One shader helper.** `packedMaterialEmission` (`include/material_emission.glsl`)
replaces three copies of the emission code, in the standard surface, the complex
material and the reflection-probe capture. A packed feature bit selects the
temperature path. `evaluateMaterialSurface` is its CPU twin.

## Amendment 5: Spectral thin film as built (M9d D5, 2026-12-18)

Decision 7 listed spectral thin film, and director decision 5 of M9d made it a
correctness fix with shared material code and a CPU twin. This amendment records what
was built.

**The model.** A film on a base, seen from air. Its reflectance is the Airy formula,
written as an exact series of cosines in the optical path difference, per
polarisation, with exact Fresnel coefficients whose signs carry the half-wave phase
changes. Each cosine's colour is the eye's response to it under CIE D65, following
Belcour and Barla (2017): the response is fitted as Gaussians in wavenumber, whose
transform is a fading cosine. Two things differ from the published method and from
the glTF sample implementation:

- The response is our own fit, from the CIE tables of Amendment 2, with nine Gaussians
  (three per response) and the matrix to ACEScg folded in, for both observers. The
  four-Gaussian fit has about five times the error in ACEScg. The constants are
  generated (`tools/color/FitThinFilmSensitivity.py`), and no third-party code or
  constants are used.
- The series is not simply cut off. Two terms are summed exactly and the rest in closed
  form, per Gaussian, as a geometric series that keeps their oscillation. Cutting the
  series leaves an error of 0.13 at grazing angles over metal; the closed form brings
  it to 0.017.

**Modelling choices.** The base is described by its normal-incidence reflectance, as
everywhere else in the material model, so its index is the real index with that
reflectance, per colour channel. A metal is therefore a very dense dielectric: right
at normal incidence, with no phase change of its own on reflection. The spectral
reference shares this description, so the stated error is the error of the series and
the fit, not of this simplification. Zero thickness is exactly the bare base.

**Where it enters shading.** The film's reflectance at the view angle becomes the F0
whose Schlick curve passes through it, and that F0 replaces the base's in the specular
lobe for direct light and image-based light, as before. The film is evaluated once
per pixel, not per light.

**Controls.** Project settings: on or off, a strength that scales every material's
iridescence factor, and the model (spectral, or the three-cosine tint it replaced, as
a diagnostic). They are resolved into each material's packed record on the CPU with
the observer (`IRenderBackend::setMaterialProjectSettings`), so no shader reads a
global and a change needs no reload. Off, or a strength of zero, skips the lobe and
is byte-identical to a film factor of zero. The measurement route pins on, spectral,
strength 1.

**Corrected on the way.** Without a thickness texture, the CPU twin used the mean of
the minimum and maximum thickness, and the shader the maximum. glTF specifies the
maximum; the CPU twin now uses it.

## Amendment 6: Raster dispersion as built (M9d D6, 2026-12-19)

Decision 7 listed raster dispersion with a one-wavelength-per-pixel baseline resolved
by temporal anti-aliasing. This amendment records what was built and where it differs.

**The physics.** glTF KHR_materials_dispersion: dispersion = 20 / Abbe number, and the
index at a wavelength is n_d + (n_d - 1) / V * (523655 / lambda^2 - 1.5168), not below
one. Iridium evaluates that formula at each sampled wavelength.

**Sampling.** A pixel of dispersive glass makes its usual refraction lookup at the
material's index, then one lookup per wavelength, evenly spread over 380 to 730 nm.
Each is weighted by the colour its wavelength contributes (the response of Amendment
2's observers under CIE D65, in ACEScg, as a generated table), and the pixel is the
centre lookup plus the weighted differences from it. Glass over a uniform background
is therefore exactly neutral at any sample count.

**Eight wavelengths, not one.** Measured against 64 wavelengths, one wavelength per
pixel leaves 4% error and visible frame-to-frame variation even after the temporal
resolve; eight is within 0.6% on a fixed pattern and 0.2% with temporal
anti-aliasing, with the same variation as the reference, in thin glass and in layered
glass alike. The default is eight in both cases. The count is a project setting.

**Without temporal anti-aliasing** the wavelength set is fixed, so a still image is
the same every frame. With it, the set shifts per pixel and per frame.

**One shader, one branch.** Dispersion is a branch in the shared glass shader, taken
only by materials with a dispersion lobe, not a separate set of shader programs.
Images of non-dispersive content are byte-identical; the cost of the untaken branch
is measured with the milestone's batched timing.

**Controls.** Project settings: on or off, a strength that scales every material's
dispersion, and the two sample counts, resolved into each material's packed record
on the CPU with the other material project settings. Off, or a strength of zero, is
byte-identical to glass without dispersion. The measurement route pins on, strength
1, eight wavelengths.

**Limits.** Fresnel reflection and absorption use the centre index. Zero-distance
contact glass, weighted OIT and opaque materials have no refraction lookup and show
no dispersion. Ray-traced dispersion remains M11.

**Owner gate 3 (2026-12-19).** The project default observer is CIE 2015 (Amendment 2
carried both and left the choice to this gate); CIE 1931 stays selectable and stays the
pinned observer of the measurement route. Emission from temperature lists Physical
before Colour only in the editor.

## Amendment 7: Perceived brightness as built (M9d D7, 2026-12-19)

Decision 7 listed Helmholtz-Kohlrausch metering and emissive balance, to become
defaults only if the owner accepts a with/without comparison. Both are built and both
are off by default pending that gate.

**The model.** Nayatani (1997) for luminous colours, by the variable-achromatic-colour
method: a factor, from chromaticity alone, saying how much brighter a colour looks
than a grey of the same luminance. The white point is the scene neutral; the factor is
exactly 1 for neutral colours and is limited to 0.5 to 3, because the corners of wide
gamuts lie beyond the model's data. Fairchild and Pirrotta (1991) and High, Green and
Nussbaum (2023) are implemented for comparison; they agree in direction but need a
white level and run to 6 or 7 on pure blue, far outside their fitted ranges.

**Metering.** Auto exposure can weight each metered pixel's luminance by the factor,
with a strength from 0 (luminance, as before, same code path and result) to 1.

**Emissive balance.** A project setting that divides each emitter's strength by its
colour's factor (to a strength), so equally strong emitters look equally bright. It is
resolved into packed material records on the CPU. Emission from temperature and the
colours inside emissive textures are not changed.

**Order of operations.** Both act on scene-linear values before the output transform;
neither changes the output operators, which stay luminance-based.
