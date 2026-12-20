# M9d to M8 hand-off

Status: **final (M9d accepted 2026-12-19).** Branch `m9d-colour-fidelity`; merged to `main`
as PR #18, with PR #17 (cook cancel), PR #19 (dispersion without a volume) and the gate 4
follow-up. Authoritative detail lives in the M9d plan's decision log and completion report
(`docs/milestones/M9d-colour-fidelity.md`). This document is the brief for the M8 lead
(meshlet cooker and mesh-shader path, ROADMAP "M8").

## 1. What M9d delivered

| Area | Delivered | Where |
|---|---|---|
| Spectral foundation | CIE 1931 and CIE 2015 2° observers, CIE D65, Planck integration, spectrum to ACEScg. Product default observer CIE 2015; the measurement route pins CIE 1931. | `src/renderer/color/Spectral.*`, `src/renderer/color/cie/`, `tools/color/GenerateCieTables.py` |
| Display calibration and surround | Per-machine, per-display profiles in gitignored `display.calibration.json`; black level, full-frame limit and room surround inside the operator and the output-table key; the calibration window and screen. | `src/app/DisplayCalibration*.{h,cpp}`, `src/renderer/color/DisplayAdaptation.*`, `src/editor/DisplayCalibrationSession.*` |
| Input accuracy | Wide-gamut textures (Display P3, Rec.2020, ACEScg) to ACEScg; embedded tags; per-image setting; albedo check view (debug view 27). | `TextureColorGamut`, `TextureSourceColor`, `GltfImageColorSpace`, `include/albedo_plausibility.glsl` |
| Blackbody | Light schema 3 (RGB or Temperature with tint); emission from temperature as a material edit. RGB lights normalised by luminance. | `renderer/lighting/LightColor.h`, `include/material_emission.glsl`, ADR-0007 Amendment 1 |
| Spectral thin film | Airy series with a nine-Gaussian response, GPU and CPU twins. | `material/ThinFilm.h`, `include/thin_film.glsl`, `tools/color/FitThinFilmSensitivity.py` |
| Raster dispersion | glTF dispersion drawn, 8 wavelengths, jittered under TAA. | `material/Dispersion.h`, `include/dispersion.glsl` |
| Perceived brightness | Nayatani factor for metering and emissive balance; both off by default (owner). | `renderer/color/PerceivedBrightness.h`, `include/perceived_brightness.glsl` |

Costs are in `docs/performance/FRAME_BUDGET.md`, "M9d colour-fidelity costs".

## 2. Contracts M8 must keep

1. **Frozen baseline.** TAA-off frozen set: `out/m7r/captures/m9d-d4-vis` and `m9d-d4-gb`
   (full images, kept). F4-woit varies within its `woit-order` class. They differ from
   `m9c-c10-*` only in F4-ord2, F4-cine8, F5-hetero, F5-point, F6-probe and F6-probecap.
2. **Measurement route.** `Get-M7REngineBaseArgs` now also pins the display adaptation to
   identity, the CIE 1931 observer, thin film on at strength 1, dispersion on at strength 1
   with 8 and 8 wavelengths, and both perceived-brightness uses off. A later flag wins.
   Viewing runs must not use the pins and need `--frame-limit 0`
   (`tools/m9d/Run-EyeCheck.ps1`).
3. **Material project settings are resolved on the CPU into packed records**
   (`IRenderBackend::setMaterialProjectSettings`; feature bits 23–26). A new geometry path
   reads the same packed records and must not re-derive them in a shader.
4. **Shared material shader code.** `complex_material_body.glsl` is shared by the forward,
   layered and probe passes. A constant-bound loop in an untaken branch slowed every
   material sharing it by 37% at gate 4 (the GPU compiler unrolled it). Give such loops a
   run-time bound from the packed record, keep heavy branches out of the lobe loop behind
   `[[dont_flatten]]`, and time a route that does **not** use the new feature.
5. **Light schema 3.** Cooked scenes are recooked; version 1 and 2 lights migrate.
6. **Both opaque paths** for every feature; the M9 and M9c contracts in
   `M9c-to-M9d-handoff.md` section 2 still hold (velocity from every opaque writer,
   revealage alpha, history through `createHistory`).
7. **User control** (owner rule): every visual effect has a switch and a strength, and
   disabled is byte-identical to absent.
8. **Timing** is batched to the end of the milestone and needs the owner's go-ahead; ask
   before covering the screen every time. The Kamvas was not connected on 2026-12-19, so
   the AW3225QF is the only display (`-WindowMonitor 0`). Let the machine settle about a
   minute before a `-RequireQuiet` run: the desktop app drawing a reply trips the 5% limit.

## 3. Evidence tooling (reuse it)

| Tool | Use |
|---|---|
| `tools/m9d/Run-CostTiming.ps1` | Template for batched effect timing: one admission per effect, pre-milestone baseline included |
| `tools/m9/Run-FeatureAdmission.ps1` | Now takes one fixture as the only route (`-FixtureId`, `-FixtureManifest`) with a cooked model per side (`-ModelArtifactA`, `-ModelArtifactB`) |
| `tools/m9d/Run-{Gamut,Blackbody,Emission,ThinFilm,Dispersion,PerceivedBrightness}Evaluation.ps1` | Each feature against an independent Python reference, with validation |
| `tools/m9d/Run-EyeCheck.ps1` | Live owner eye checks in HDR on the product route |
| `IridiumThinFilmEval`, `IridiumDisplayAdaptationEval` | CPU model sweeps |
| `VulkanShaderParityTests` | GLSL against the C++ twin on the GPU (thin film, dispersion, perceived brightness); add a case for any new shared function |
| `tools/m7r/Run-FrozenCaptures.ps1`, `Compare-FrozenCaptures.ps1` | Refactor-tier identity |

Hidden-window runs are present-bound on this machine, but their per-pass GPU timers rank
passes correctly: they are good for bisecting a cost, not for reporting one.

Kept evidence: the frozen images `m9d-d4-vis` and `m9d-d4-gb`. Everything else of M9d is
pruned to summaries.

## 4. Known limits and open items

- **`BenchmarkManifestTests` fails** and the `T-PC2-glass-*` routes do not load while the
  owner's edited Porsche 930 sidecar (`porsche911930t.gltf.iridium.meta`) differs from its
  pinned content hash. Owner decides: re-pin or revert. Use `T-TF-glass` meanwhile.
- **Timing-sensitive tests:** `TaskSystemTests` (FIFO-order check) and
  `AssetEnvironmentPreparationServiceTests` fail occasionally under load; rerun alone.
- **Dispersion:** Fresnel and absorption at the centre index; none in zero-distance contact
  glass, weighted OIT or opaque materials.
- **Thin film:** a metal base is a dense dielectric; evaluated at the view angle once per
  pixel.
- **Emission:** one temperature per material; emissive balance sees only the factor colour.
- **HDR10 `MaxFALL`** is left 0. No runtime path binds a standalone texture to a material.
- **Editor controls** added by M9d have no automated test that clicks them.
- **Packaging (M14):** CIE tables are CC BY-SA 4.0 (attribution and share-alike note);
  Khronos ToneMapping Apache-2.0 licence text, carried from M9c.
- Carried from M9c and M9: see `M9c-to-M9d-handoff.md` section 4.

## 5. Notes for M8

- The mesh-shader path must write what both current opaque paths write: scene colour,
  depth, velocity, alpha, and the material identity the visibility resolve reads. All M9d
  material work is in packed records and shared GLSL includes, so a meshlet path that
  shades through `complex_material_body.glsl` and the standard resolve gets it unchanged.
- Texture gamut is a per-binding flag in the packed record; meshlet material tables must
  carry it.
- The visibility resolve loses 4–8% on scenes dominated by one large, cheaply shaded
  surface (M7.11); the fused path is M8 work.
- M9d's cost on scenes that use none of it is +0.5% to +1.5% GPU frame (gate 4). Use the
  post-M9d build as M8's baseline, not `730ad4e`.
- Files nearest the 2,500-line cap: `GltfModelImporterTests.cpp` 2,463,
  `RenderExtractor.cpp` 2,445, `AssetBrowserPanel.cpp` 2,432.
