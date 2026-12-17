# M9c owner gate 2: ACES 2 versus Iridium Neutral

Date: 2026-12-15. Branch `m9c-camera-post`. Plan: `docs/milestones/M9c-camera-and-post.md`
(C4 and its decision-log entries); ADR-0018 decisions 3 and 4. HDR first; SDR is the
derived check.

## What gate 2 asks

The breakdown of where each operator is better, for colour accuracy and for artistic
flexibility, with HDR captures of the chart, the ramps, a car under the Belfast sunset,
a high-average-luminance scene and a saturated-emissive scene. The owner chooses the
default operator.

## 1. The two operators

Both bake into the same 192³ table, so the choice does not change the per-frame cost.
Both fit the display's peak, from 100 to 10,000 nits.

- **ACES 2** (the current default): the Academy's interchange standard. It has a filmic
  look: mid grey shows at about 15 nits in HDR and 10 nits in SDR, darker than the scene
  value, and highlights roll off gradually. Captures match other ACES 2 tools.
- **Iridium Neutral** (new): a minimal look.
  - Scene 1.0 (a white surface at the current exposure) shows at the reference white:
    203 nits in HDR, 100 nits in SDR. Mid grey shows at 36.5 nits in HDR and 18 nits in
    SDR.
  - Up to that white (HDR) or 80% of it (SDR), colours show exactly as authored:
    lightness, colourfulness and hue unchanged in the ACES 2 appearance model (JMh).
  - Above it, brightness rolls off smoothly toward the peak.
  - Colours beyond the display's gamut are compressed at constant hue. The compression
    starts 80% of the way to the gamut edge; colours inside that are unchanged.
  - **Gamut compression focus** (0 to 1): at 0 (ADR-0018's rule), out-of-gamut colours
    keep their lightness and lose chroma. At 1 they move toward the lightness where the
    display is most colourful and keep more chroma, as ACES 2 does.

## 2. Captures (on the AW3225QF, Windows HDR on)

`out/m9c/gate2/`: JPEG XR (Windows Photos) and PQ PNG (Chrome or Edge), HDR10.

| File | What it is |
|---|---|
| `<scene>-aces2-<peak>` | ACES 2 fitted to the peak |
| `<scene>-neutral-<peak>` | Iridium Neutral, focus 0 |
| `<scene>-neutral-focus1-<peak>` | Iridium Neutral, focus 1 |
| `<scene>-neutral[-focus1]-matched-460` | Neutral at lower exposure, so mid grey matches ACES 2 (car and bright room) |

Peaks: `460` is your True Black 400 mode, `1000` your Peak 1000 mode.

Scenes:
- `car`: Belfast sunset HDRI, product route, +1.024 EV, auto exposure.
- `chart`: ColorChecker under neutral light.
- `ramps`: the saturated-emissive scene. Emissive strips at full and half Rec.709
  saturation, 12 hues, from −8 to +12 stops.
- `bright-room`: the high-average-luminance scene.

Brightness, as MaxCLL / MaxFALL in nits:

| Scene | ACES 2 460 | Neutral 460 | ACES 2 1000 | Neutral 1000 |
|---|---|---|---|---|
| Car | 409 / 41 | 522 / 103 (matched: 489 / 41) | 808 / 48 | 1054 / 104 |
| Chart | 82 / 17 | 192 / 42 | 101 / 19 | 192 / 42 |
| Ramps | 540 / 146 | 535 / 178 | 1167 / 286 | 1160 / 341 |
| Bright room | 377 / 199 | 453 / 337 (matched: 411 / 230) | 705 / 300 | 833 / 464 |

Focus 1 measures within 2 nits of focus 0 in every scene.

**At the same exposure, Neutral is about a stop brighter.** That is its definition: it
does not darken mid-tones. Compare the `-matched` files to judge the rendering at equal
brightness. In the bright room, Neutral's frame average (337 nits at 460, 464 at 1000)
exceeds what the AW3225QF holds full-screen (about 240–277 nits), so the monitor dims it.
ACES 2's darker mid-tones stay under that limit.

What to look for:
- **Chart:** Neutral shows the patches as authored. ACES 2 is darker, with a
  contrastier look.
- **Ramps:** how the most saturated strips roll into white. Also how blue and violet
  behave at the top of the range, and between Neutral focus 0 and focus 1.
- **Car:** paint, sky and sunset colour. Neutral is brighter unless you use the matched
  file.
- **Bright room:** the dimming above.

## 3. Colour evaluation

`IridiumColorEval`, `out/m9c/color/c4-operators-d/`. Both operators are evaluated
directly at the same three displays.

| Measure | ACES 2 HDR 1000 | Neutral HDR 1000 | Neutral focus 1 HDR 1000 | ACES 2 SDR | Neutral SDR | Neutral focus 1 SDR |
|---|---|---|---|---|---|---|
| Chart, luminance-matched mean / max (ΔE ITP; SDR ΔE 2000) | 6.47 / 24.8 | **0.73 / 5.45** | 0.85 / 8.0 | 1.66 / 5.0 | **0.37 / 3.45** | 0.38 / 3.6 |
| Chart, grey-anchored mean | 16.0 | **0.95** | 1.12 | 2.41 | **0.42** | 0.45 |
| Hue drift, full saturation (JMh degrees) | 11.9 | **3.4** | 14.6 | 7.1 | **1.1** | 36.1 |
| Hue drift, half saturation (JMh degrees) | **0.7** | 1.4 | 2.9 | 0.4 | **0.1** | 2.5 |
| Ramp reversals, significant | 3 | 62 | **1** | **11** | 50 | 44 |
| Neutral axis error (ΔE ITP) | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 |
| Outside the display gamut | 0% | 0% | 0% | 0% | 0% | 0% |

- **Colour accuracy.** Neutral reproduces the chart 5–9 times more accurately than
  ACES 2, even after matching brightness. ACES 2's look departs from the patches on
  purpose.
- **Hue.** Over the whole −8 to +12 stop sweep, Neutral at focus 0 holds hue best at
  full saturation. Focus 1's larger maxima come from the exposure extremes. In the core
  range (−4 to +3 stops), focus 1 has the lowest ICtCp hue drift of all at full
  saturation: 6.5° HDR and 5.2° SDR, against 8.8° for both ACES 2 and Neutral focus 0.
- **Smoothness.** Neutral's reversals are all in one place: blue and violet chroma ramps
  at the very edge of ACEScg (AP1), more saturated than any Rec.709 or P3 colour.
  - At focus 0, these colours keep their lightness, which the appearance model rates
    high. The display's blue gamut is narrow there, so they turn paler as they get
    more saturated.
  - Focus 1 removes this in HDR: 1 significant reversal, against ACES 2's 3.
  - In SDR both Neutral settings keep about 45–50, against ACES 2's 11. The Rec.709 blue
    corner is the hardest case for any operator.
- **HDR/SDR agreement.** ACES 2's HDR and SDR renderings agree more closely in the
  highlights. ΔE ITP p95 over all bands: 57.5 for ACES 2, 108.9 for Neutral. Neutral's
  HDR keeps diffuse white at 203 nits while SDR has only 100, so their highlights differ
  more.
- **Table precision** (192³ RGBA16F against direct evaluation), ΔE ITP p99:
  - In general Neutral matches ACES 2's precision: 0.35 against 0.52.
  - At the gamut edge Neutral is weaker: 0.93 against 0.51.
  - The engine's GPU output equals the CPU table for both operators: SDR within 0.6 of a
    code, HDR10 within 0.094%.
- **Cost.** No per-frame change. A Neutral bake builds its boundary tables in 0.12 s,
  then evaluates at 0.26 µs per node, against ACES 2's 0.35 µs.

## 4. Where each is better

| | ACES 2 | Iridium Neutral |
|---|---|---|
| Colour accuracy | Deliberately departs (look) | Much better: authored colours shown as authored |
| Hue holding | Good; drifts at full saturation | Better at focus 0 |
| Gradients at extreme blue/violet | Smoother, especially in SDR | Weaker in SDR; focus 1 fixes HDR |
| Bright scenes on an OLED | Darker mid-tones stay under the panel's full-frame limit | Brighter; very bright scenes trigger the panel's dimming |
| Interchange | Matches other ACES 2 tools and pipelines | Iridium-only |
| Artistic flexibility | A fixed filmic look; grade on top | A neutral base: the look comes from the grade (C5) and exposure. Reference white, gamut start and gamut focus are adjustable. |
| Peak range | 100–10,000 nits | 100–10,000 nits |

## 5. Decisions for the owner

1. **The default operator** for new projects: ACES 2 (unchanged) or Iridium Neutral.
   Either way, the other is one setting away (Project Settings > Output operator), and
   the measurement route always pins ACES 2.
2. **If Neutral:** the default gamut compression focus, 0 (constant lightness, ADR-0018's
   rule as written) or 1 (keeps chroma; smoother in HDR).

Recommendation: **Iridium Neutral with focus 1 as the default**, if the matched
captures look right to you. It is the more faithful rendering of what the scene and its
materials say, which fits the project's fidelity-first direction. Its weaknesses sit at
colours beyond any real display, and in a look choice (brighter mid-tones) that exposure
controls. Keep ACES 2 for interchange and for a filmic look.

Choosing focus 1 as the default amends ADR-0018 decision 3's "constant lightness" rule
for out-of-gamut colours. I would record that as a dated amendment to the ADR.

## 6. After the decision: AgX and Khronos PBR Neutral (owner request, 2026-12-15)

Two compatibility operators were added at the owner's request. ADR-0018 decision 3
allows per-channel operators as options; they are never the default. Both bake into
the same table, so there is still no per-frame cost. Choose them in Project Settings >
Output operator, or with `--output-operator agx|pbr-neutral`.

- **AgX:** the three.js/Blender form (MIT constants, `THIRD_PARTY_NOTICES.md`).
  - In SDR it equals three.js `AgXToneMapping` exactly (tested).
  - In HDR it is peak-aware: the log window keeps its 10 stops below mid grey, and its
    top rises so that mid grey shows at its SDR luminance × reference white / 100 and
    the curve reaches the peak. The window top is 4.03 in SDR, about 6.8 at 460 nits
    and about 8.8 at 1000 nits.
- **Khronos PBR Neutral:** the published reference (Apache-2.0).
  - In SDR it equals the Khronos function exactly (tested), so renders match glTF
    viewers such as model-viewer.
  - In HDR scene 1.0 shows at the reference white, and the curve's ceiling becomes
    peak / reference white, with the published 0.24-wide compression band below it.

Evaluation (`out/m9c/color/c4-operators-e`), same measures as section 3:

| Measure | AgX HDR 1000 | AgX SDR | PBR Neutral HDR 1000 | PBR Neutral SDR |
|---|---|---|---|---|
| Chart, luminance-matched mean / max (ΔE ITP; SDR ΔE 2000) | 8.72 / 26.2 | 4.04 / 9.1 | 13.45 / 42.2 | 2.77 / 8.3 |
| Hue drift, full saturation (JMh degrees) | 45.1 | 60.2 | 15.5 | 15.6 |
| Ramp reversals, significant | 0 | 2 | 247 | 95 |
| Neutral axis error (ΔE ITP) | 0.006 | 0.009 | 0.000 | 0.000 |

- **AgX** has a distinct look. Saturated colours bend in hue as they fade to white, by
  design. Its ramps are the smoothest of the four operators. It is not colorimetric:
  the chart sits between ACES 2 and Neutral.
- **PBR Neutral** is less faithful than its name suggests, for two reasons that are
  both part of the published function:
  - Its 0.04 black offset darkens dark colours.
  - It clips colours beyond Rec.709 channel by channel, which reverses many chroma
    ramps.
  It exists for parity with glTF viewers, not as a better neutral.
- GPU = CPU for both (`IridiumColorVerify --operator agx|pbr-neutral`): SDR within 0.6
  of a code, HDR10 within 0.1%.

Captures, `out/m9c/gate2/<scene>-agx-<peak>` and `<scene>-pbr-neutral-<peak>`, for the
same four scenes at 460 and 1000 nits.

**HDR10 metadata.** The swapchain's HDR10 static metadata now gives MaxCLL = peak and
the display's reported black level as the mastering minimum. Before, both were 0.
Every operator is fitted to the peak and the output pass clamps to it, so MaxCLL is a
true bound. MaxFALL stays 0, which means "unknown" under CTA-861.3. A display that
honours metadata can then skip its own tone mapping. In a desktop window, Windows
composition may not pass an app's metadata to the monitor.

