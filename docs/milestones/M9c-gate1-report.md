# M9c owner gate 1: engine-owned ACES 2 fitted to the display

Date: 2026-12-14. Branch `m9c-camera-post`. Plan: `docs/milestones/M9c-camera-and-post.md`
(decision log, C2 and C3 entries). HDR first; SDR is the derived check.

## What gate 1 asks

The lead prompt's gate 1: oracle agreement of the engine ACES 2, the colour-evaluation
set, and HDR captures at a few peaks, before the operator interface (C4).

## 1. Oracle agreement

The engine's C++ ACES 2.0 Output Transform reproduces both pinned Academy LUTs at every
one of their 2 × 128³ nodes:

| LUT | Max | p99 | Tolerance (plan) |
|---|---|---|---|
| SDR Rec.709 100-nit sRGB | 7.1e-6 | 6.7e-6 | 1.96e-3 (half an 8-bit code) |
| HDR P3-D65 1000-nit Rec.2100 PQ | 6.7e-5 | 6.0e-8 | 9.8e-4 (one 10-bit code) |

**One deliberate departure.** Four SDR nodes in the Academy LUT are exactly black, at
extremely bright greens around +9.5 stops; the HDR LUT has none. At those inputs, the
reference (and OpenColorIO 2.4.2) computes 0/0 where the tone scale lands exactly on the
peak, and the resulting NaN is stored as black. The engine resolves the limit (white),
as its neighbours are. The oracle tools list these four nodes separately, and a sweep
test checks that no bright input collapses to black at any peak from 100 to 4,000 nits.

## 2. Captures to judge (on the AW3225QF, Windows HDR on)

`out/m9c/gate1/`. Each scene is in three versions, as JPEG XR (open in Windows Photos) and
PQ PNG (open in Chrome or Edge):

| File suffix | What it is |
|---|---|
| `-today` | Academy table, peak 1000 (what the engine does today) |
| `-fitted-460` | Engine ACES 2 fitted to 460 nits (your True Black 400 mode) |
| `-fitted-1000` | Engine ACES 2 fitted to 1000 nits (Peak 1000 mode) |

Scenes: `car` (Belfast HDRI, product route, +1.024 EV), `chart`, `ramps` and
`bright-room` (88% of the frame at or above twice diffuse white).

| Scene | Today: MaxCLL / MaxFALL | Fitted 460 | Fitted 1000 |
|---|---|---|---|
| Car | 805 / 47 nits | 408 / 40 | = today |
| Chart | 100 / 17 | 82 / 15 | = today |
| Ramps | 1000 / 277 | 460 / 141 | = today |
| Bright room | 705 / 299 | 376 / 199 | = today |

What to look for, in True Black 400 mode:

- **Today:** everything from 460 to about 800 nits depends on the monitor's own
  handling, so highlights may clip or band.
- **Fitted 460:** highlights roll off inside the display's range.

In Peak 1000 mode, `-fitted-1000` equals today (the 1000-nit fit is the Academy table).

## 3. Colour evaluation (engine ACES 2)

From `IridiumColorEval` (`out/m9c/color/engine-aces2-main`):

- **Accuracy:** the engine LUT equals the pinned LUT on every metric, apart from the four
  resolved SDR nodes.
- **Grey and white placement:** scene 0.18 → 14.5 nits (1000), 13.0 (460), 10.0 (SDR).
  Chart white → 100.5 / 82.4 / 44.2 nits.
- **Hue:** ACES 2 holds hue exactly in its own model (JMh) below saturation 0.75. At full
  AP1 saturation it drifts up to 12° (ICtCp), from clipping to the display gamut.
- **Neutrals:** exactly neutral at every peak (max 0.0002 ΔE ITP).
- **Chart accuracy** (grey-anchored ΔE ITP mean / max): 16.0 / 50.5 (1000) and
  15.8 / 50.6 (460). SDR ΔE 2000: 2.4 / 6.6.

  These mostly measure ACES 2's tone curve (contrast and saturation boost), not errors.
  The C4 comparison with Iridium Neutral is where they matter.

## 4. LUT precision (ADR-0018 decision 7)

| | 128³ today | 128³ fitted shaper | **192³ fitted, RGBA16F (recommended)** |
|---|---|---|---|
| Memory | 34 MB | 34 MB | 57 MB |
| HDR 1000: dense p99.9 / share visible | 2.1 / 0.51% | 1.7 / 0.30% | 1.0 / 0.10% |
| HDR 460: dense p99.9 / share visible | 2.0 / 0.37% | 1.4 / 0.23% | 0.7 / 0.05% |
| Worst fixture patch (HDR 1000) | 1.54 | 0.96 | 0.60 |
| SDR | already invisible | | |

- **Where the errors are:** only on extreme, near-laser saturated colours (AP1 edge), in
  three regions: yellow near the peak, blue-violet at the gamut boundary, and red.
- **Cost of the recommendation:** per-pixel cost is unchanged (the same 4 fetches), and
  the bake takes about 0.6 s for HDR. It needs a 3D texture, because 192² is wider than the
  2D tiling allows.
- **Direct per-pixel evaluation is not recommended.** It would cost an estimated
  0.2–0.4 ms at 4K and would prevent folding the grade into the LUT.

## 5. Decisions for the owner

1. **Default output transform.** Recommendation: **fitted to the display, peak from the
   display**, for HDR. SDR is unchanged, apart from the four fixed nodes. The
   measurement route keeps the Academy table.
2. **LUT precision.** Recommendation: **192³ RGBA16F 3D LUT with the fitted shaper.**
   Its admission needs one timing run, which needs a display: the Kamvas, or covering
   the OLED with your OK.
3. **The reference transform's blue-violet edge.** A small hard edge (9–20 10-bit codes)
   where ACES 2's gamut compression switches off for blue-violets at the gamut boundary:
   `remapM` returns M uncompressed when gamutM/reachM ≥ 1. It is Academy/OpenColorIO
   behaviour.
   - **Keep:** exact Academy interchange.
   - **Smooth:** `min(m, gamutM)` removes every detected jump; a documented
     departure, like the singularity fix.

   Recommendation: **smooth it by default**, with an "ACES 2 reference-exact" switch for
   interchange comparisons.
4. **Scene reference white** (ADR-0018 decision 2). ACES 2 has no reference-white
   parameter, and it places white lower as the peak falls (100 → 82 nits at 460).
   Recommendation: **keep ACES 2 as defined**, and give Iridium Neutral (C4) the explicit
   reference-white input, so the gate-2 comparison shows both behaviours.
