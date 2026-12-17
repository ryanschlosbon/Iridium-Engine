# M9c to M9d hand-off

Status: **final (M9c accepted 2026-12-17).** Branch `m9c-camera-post`. Authoritative detail
lives in the M9c plan's decision log and completion report
(`docs/milestones/M9c-camera-and-post.md`). This document is the brief for the M9d lead
(colour fidelity, ROADMAP "M9d") and, after it, M8.

## 1. What M9c delivered

| Area | Delivered | Where |
|---|---|---|
| Camera | `CameraComponent` (aperture, shutter, ISO, focal length, sensor, focus distance, blades, curvature, rotation); the active camera and view-through; physical-camera exposure (EV100) beside auto-exposure; editor gizmos and Inspector. True camera settings are off by default (`physicalEnabled`), each with its own drive switch and strength. | `src/scene/components/CameraComponent.h`, `src/extraction/ViewCameraResolve.*`, C1 |
| Post-process volumes | Global and bounded volumes with priority, blend weight and falloff, serialized and edited through transactions; Project Settings values are the defaults volumes override. Grade, exposure, bloom, TAA and lens groups. | `src/extraction/PostProcessResolve.*`, `RenderFrame::post`, C1c / C5b / C9a |
| Output transform | Engine-owned ACES 2 parameterised by display peak, limiting gamut and reference white, matching the pinned Academy LUTs within 10x of tolerance; display peak from Windows, EDID or a setting; 192³ RGBA16F fitted-shaper LUT baked on Background workers and published without a frame drain (2D tile atlas). | `src/renderer/color/Aces2.*`, `src/app/OutputLutService.*`, `src/platform/DisplayCapabilities.*` |
| Operators | `Color::IOutputOperator`; **Iridium Neutral (default, gamut focus 1; owner gate 2, ADR-0018 Amendment 1)**, ACES 2, AgX and Khronos PBR Neutral (compatibility). The operator is a project and display decision, never per volume. | `IridiumNeutral.*`, `CompatibilityOperators.cpp`, `OutputOperator.h` |
| Grading | Scene-referred, after exposure and before the operator: white balance, ASC CDL, lift/gamma/gain, OKLab-family perceptual controls, authored `.cube` look LUTs in ACEScct, look presets. The project grade and settled volume grades fold into the output table (zero per-pixel cost). | `src/renderer/color/ColorGrade.*`, `src/assets/color/CubeLutImporter.*`, C5 |
| Dither | Final-integer-write dither (one PCG3D per pixel). | C6 |
| Motion blur | Tile-based reconstruction from M9 velocity, after TAA (D-C7a); Full and **Optimized (default)** qualities. Off by default. | `VulkanMotionBlurFeature`, `motion_blur.comp` |
| Depth of field | Thin-lens CoC, near/far fields, aperture-shaped bokeh, before TAA (D-C8a) with a TAA defocus-history variant; Full and **Optimized (default: half-resolution gather where blur ≥ 6 px)**. Off by default. | `VulkanDepthOfFieldFeature`, `depth_of_field_setup.comp`, `depth_of_field_gather.comp`, `taa_resolve_defocus_comp.spv` |
| Lens effects | Natural and stylistic vignette, lateral chromatic aberration, scene-referred grain in the output pass's lens variant; lens flare (ghosts and diffraction starburst) from its own thresholded quarter-resolution chain (D-C9b). All off by default; the `post_lens` volume component. | `output_lens_frag.spv`, `VulkanLensFlareFeature`, `lens_flare.comp` |
| Evidence | HDR screenshots (JPEG XR, PQ PNG, editor F9); the colour-evaluation set and `IridiumColorEval` HDR-first reports; shutter- and aperture-accumulation ground truth. | C2, C7a, C8a |

Budget lines (gate 3) are in `docs/performance/FRAME_BUDGET.md`, "Optional camera and lens
effect lines". Results per effect, on both opaque paths, are in the completion report.

## 2. Contracts M9d must keep

1. **HDR is the colour reference; SDR is derived** (ADR-0018). Author and judge colour in
   HDR on the reference display; verify SDR afterwards.
2. **One output transform.** Grading stays scene-referred before the operator; display
   adaptation (calibration, surround) belongs to the operator's display parameters, not to
   volumes.
3. **Operator interface.** New display inputs go into the operator's construction
   parameters and the output LUT key (`OutputLutRequest`), so any change rebakes off the
   frame through `OutputLutService` with no drain. Never bind a half-baked table.
4. **Measurement route versus product route.** Product defaults: TAA, auto-exposure, bloom,
   16x anisotropy, Iridium Neutral with the generated LUT and the display's peak.
   Measurement tools (`Get-M7REngineBaseArgs`) pin the Academy ACES 2 SDR table, dither off
   and every M9c effect off; a later flag wins. Viewing and eye-check runs must not use those
   pins (`tools/m9c/Run-EyeCheck.ps1` shows how) and need `--frame-limit 0`, because
   benchmark fixtures exit after their own frame count.
5. **Frozen baseline.** TAA-off frozen set: `out/m7r/captures/m9c-c10-vis` and
   `m9c-c10-gb` (byte-identical to `m9c-c3g-*`; `m9c-c3g` carries C3's documented one-code
   rounding shift against `m9c-c0-*`). F4-woit varies within its `woit-order` class.
6. **Both opaque paths** (visibility default, `--opaque-path gbuffer` fallback) for every
   feature; M9 contracts (revealage alpha, velocity from every opaque writer, History
   through `createHistory`) still hold. Depth of field marks defocused opaque pixels with
   alpha 2 + amount for the TAA defocus variant: keep alpha in [0, 1] elsewhere.
7. **User control** (owner rule): every visual effect has an on/off switch and a strength;
   defaults are physical, true camera settings are off by default. Perceived-brightness
   (Helmholtz-Kohlrausch) metering becomes a default only after a with/without comparison the
   owner accepts (ROADMAP).
8. **Timing** (owner, 2026-12-16): admissions default to 3 processes per side, 300 + 2,000
   frames, one route per effect; 5 × 10,000 only when a delta is within noise or contested.
   Estimate run time up front. Ask before covering a screen; the AW3225QF is the only
   display (`-WindowMonitor 0`).
9. No test hooks in core runtime interfaces; files under 2,500 lines (nearest:
   `RenderExtractor.cpp` 2,445, `AssetBrowserPanel.cpp` 2,425, `InspectorPanel.cpp` 2,375).

## 3. Evidence tooling (reuse it)

| Tool | Use |
|---|---|
| `IridiumColorEval` (`tools/color/ColorEval.cpp`), `tools/m9c/Run-ColorCaptures.ps1`, `M9cColorFixtures.ps1` | The colour-evaluation set (charts, ramps, gamut sweeps, the car); HDR-first per-operator reports |
| `IridiumColorVerify` (`ColorVerifyCapture.cpp`) | GPU against the CPU operator for a capture |
| `IridiumAces2Oracle`, `Aces2Probe` | ACES 2 against the Academy tables; probes at any peak |
| Editor F9 / `--qualification-output-screenshot` | HDR screenshots (JPEG XR, PQ PNG, JSON sidecar) for the owner |
| `tools/m9c/Run-MotionBlurEvaluation.ps1`, `Run-DepthOfFieldEvaluation.ps1`, `Evaluate-*.py` | Shutter and aperture references and scoring; `--benchmark-shutter-samples`, `--benchmark-aperture-samples`, `--capture-accumulate` |
| `tools/m9/Run-FeatureAdmission.ps1` | Feature admission (A/B interleaved, per-pass GPU ranges, M9 / M9c fixtures as routes) |
| `tools/m9c/Run-EyeCheck.ps1` | Live owner eye checks on the reference display (template for M9d's viewing gates) |
| `tools/m7r/Run-FrozenCaptures.ps1`, `Compare-FrozenCaptures.ps1` | Refactor-tier identity |

Kept evidence (everything else of M9c is pruned to summaries): frozen images
`out/m7r/captures/m9c-c0-*` and `m9c-c10-*`; the motion-blur shutter reference
`out/m9/captures/c7b-ref` with `c7b-taa-nomb`; the depth-of-field aperture references
`c8b-ref-*` with `c8b-taa-{lab,gate,occl}`; the owner's viewing captures `out/m9c/gate2` and
`out/m9c/hdr-screenshots`.

## 4. Known limits and open items

- **Transparent surfaces write no velocity:** glass is not motion-blurred (M9 limit).
- **D-C7b per-volume shutter-angle override** not built; motion blur takes the camera's
  shutter or the project setting.
- **Lens flare starburst** is soft at a quarter of the scene (about 8 px spikes at 4K);
  half resolution or a streak filter is the candidate.
- **Depth of field** has no volume group of its own; it follows the camera's true settings
  or the project setting.
- **C3 follow-ups:** keep the other transport class's table for an instant switch back;
  mDCV primaries should follow the limiting gamut (fixed P3-D65 now); a sidecar operator id
  for generated tables; a C++ manifest test for the M9c fixtures; hide grid and selection in
  screenshots.
- **Licence text:** the Khronos ToneMapping Apache-2.0 licence text must be included in
  `THIRD_PARTY_NOTICES.md` before distribution (M14 packaging).
- **T02 non-determinism** (TAA on the moving shadowed hetero scene, found in C0) has no
  assigned root cause; it has a tolerance class.
- **Carried from M9:** sub-pixel wires, shadow ghosting, the WeightedOIT halo, motion
  sharpening; the Porsche mixed-class glass ordering defect.

## 5. What M9d needs

The M9c plan listed "hooks designed in now". Source was checked on 2026-12-17: most exist
only in part, so M9d builds them. Entry points:

| M9d item | In source now | M9d adds |
|---|---|---|
| Calibration and surround | `DisplayCapabilities` (`src/platform/DisplayCapabilities.h`: max, min and full-frame nits, primaries, EDID values; DXGI query); the peak override layer `DisplayPeakSource {Setting, WindowsProfile, MonitorEdid}` (`src/app/OutputLutSettings.h`; CLI `--display-peak-source`, project settings, editor "Peak from"; `FrameOrchestrator::effectivePeakNits`); the LUT key `OutputLutRequest` (`src/app/OutputLutService.h`). Min nits feeds only HDR10 metadata. Surround is fixed at "dim" inside the ACES 2 JMh model (`Aces2.h`). | A display-parameters struct (min, full-frame, surround, calibration source) in `OutputOperatorParameters` and `OutputLutRequest`; overrides for every field, not only peak; Neutral and ACES 2 consume surround; the calibration screen |
| Helmholtz-Kohlrausch | `exposure_histogram.comp`: push block `{extent, range}`, `range.z` centre weight, `range.w` unused; luminance hard-coded in `binOf()`; C++ `HistogramPushConstants` (`VulkanExposureFeature.cpp`, 32-byte assert) | A metering-mode field (in `range.w`), an HK weight function, an HK model in `ColorScience`; the with/without comparison for the owner |
| Input accuracy | `ColorScience.h` primaries, whites, `rgbToXyzMatrix`, `chromaticAdaptationMatrix` (Bradford, CAT02), `rgbToRgbMatrix`; import tagging `SourceTextureTransfer`, `TextureColorInterpretation {SRGB, Linear}`, `TextureViewColorSpace` | Wide-gamut source tags (P3, Rec.2020, ACEScg) through import and cook to ACEScg; the plausibility debug view (`RenderDebugView` slot 27 is free) |
| Blackbody | `planckianXy(kelvin, duv)` (`ColorGrade.h`, Krystek; grade white balance only); light schema `light.currentSourceVersion = 2` with `migrateLightV1` (`CoreSceneComponentAdapters.cpp`), `LightComponent::colorLinearRec709` | CIE 1931 2° matching functions, spectral Planck integration, XYZ → ACEScg; Kelvin on lights (schema 3 with migration); temperature-driven emission |
| Thin film | `materialIridescenceTint(ior, thicknessNm, cosTheta)` (`material_complex.glsl`, RGB cosine at 650 / 510 / 475 nm), called for lobe type 3 in `complex_material_body.glsl`; CPU twin `src/material/ComplexMaterialShading.h` | Spectrally integrated Airy model in the shared material code, with a CPU reference |
| Dispersion | Parsed and cooked: `KHR_materials_dispersion` → `ComplexLobeType::Dispersion` (6) in `MaterialCompiler.cpp`, `CompiledMaterialProduct.cpp`; the compiler reports `MATERIAL_DISPERSION_TRANSPORT_DEFERRED_M6`. Refraction: `transparent.refraction-pyramids` (`transparency_pyramid.comp`), consumed by `transparent.layered.local-compose` and compatibility forward; lookup `iridiumProjectTransparencyRay` (`include/transparency_transport.glsl`) and the pyramid sampling in `complex_material_body.glsl`. TAA reactive: `taa_resolve.comp` (1 − revealage, 3 × 3 dilation), `reactiveHistoryWeight` | A lobe-6 branch; per-pixel stochastic wavelength on the refraction lookup; reactive handling so TAA accumulates it; zero cost on non-dispersive materials |

## 6. Notes for M8 (after M9d)

- The post stack reads only scene colour, depth, velocity and alpha; M8's mesh-shader path
  must keep writing them as both current opaque paths do.
- Motion blur and depth of field cost scales with blur, not geometry; their admissions
  (FRAME_BUDGET) are the baselines if M8 changes the scene-colour format or resolution.
