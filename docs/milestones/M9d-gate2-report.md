# M9d gate 2: perceived brightness, with and without

Date: 2026-12-19. Decision asked of the owner: should either of the two uses below
become a default, and at what strength? Both are built, switchable, and OFF today.

## What this is

A saturated colour looks brighter than a white or grey that a light meter reads as
equally bright. This is the Helmholtz-Kohlrausch effect. The model built for M9d
(Nayatani 1997) puts a number on it per colour:

| Colour (full Rec.709) | Looks this many times brighter than its measured brightness |
|---|---|
| white, grey | 1.00 |
| yellow | 1.15 |
| cyan | 1.17 |
| green | 1.31 |
| orange | 1.35 |
| magenta | 1.68 |
| red | 1.95 |
| blue | 2.34 |

Pastel colours are much closer to 1 (a half-saturated blue is 1.17).

## Use 1: emissive balance

A project setting from 0 to 1. At 1, every glowing surface is dimmed by its colour's
number above, so signs of equal authored strength look equally bright. It changes
emitters only, not lights and not reflected colour.

- **With it off (today):** a blue sign authored as bright as a white one looks clearly
  brighter than the white one.
- **With it on:** the blue sign is dimmed to 43% of its measured brightness, red to 51%,
  magenta to 60%, green to 77%, yellow to 87%; white is unchanged.
- **Cost:** none per pixel. **Risk:** if the model overshoots for your eyes or display,
  saturated emitters look too dim; that is what the half-strength case is for.
- **Limits:** it sees an emitter's colour factor, not the colours inside an emissive
  texture, and it leaves emission from temperature alone.

## Use 2: auto exposure by perceived brightness

An auto-exposure setting from 0 to 1. At 1, the meter counts saturated colours for more.

| Frame | Change in exposure at 1 |
|---|---|
| Neutral content | none (identical) |
| A mix of eight coloured signs | 0.19 stop darker |
| Mostly red and blue signs | 0.46 stop darker |

- **What you will see:** almost nothing on ordinary scenes; frames dominated by
  saturated light are exposed up to about half a stop darker.
- **Honest note on the captures:** in the red-and-blue close-up, auto exposure drives the
  signs into the top of the display's range either way, so the two captures differ by
  only a few percent on screen (red 389 against 386 nits at a 460-nit peak, 804 against
  772 at 1,000). The effect is clearer live than in the stills.
- **Cost:** a little arithmetic on 1 pixel in 256, only when on (not yet timed; gate 4).

## How to look

Live, in HDR, seven cases (Esc moves on):

    powershell -ExecutionPolicy Bypass -File tools/m9d/Run-EyeCheck.ps1 -Gate 2

HDR stills (16-bit PNG, BT.2100 PQ, 3840x2160) in `out/m9d/gate2`, made for each of the
display's two modes; use the set that matches the mode Windows is in:

| File | What it shows |
|---|---|
| `hdr460-signs-authored.png`, `hdr1000-signs-authored.png` | Eight equal-luminance signs as authored |
| `hdr460-signs-balanced.png`, `hdr1000-signs-balanced.png` | The same with emissive balance at 1 |
| `hdr460-redblue-luminance.png`, `hdr1000-redblue-luminance.png` | Red and blue signs, auto exposure by luminance |
| `hdr460-redblue-perceived.png`, `hdr1000-redblue-perceived.png` | The same, auto exposure by perceived brightness |

Sign levels in the stills (largest channel, nits; the same at both peaks to within a
few nits): as authored white 30, yellow 33, cyan 38, green 40, orange 56, red 91,
magenta 95 to 97, blue 341 to 349. Balanced: white 30, yellow 29, green 30, cyan 33,
orange 41, red 47, magenta 57, blue 149 to 151.

## Recommendation

Keep both OFF by default. Emissive balance changes authored content, so it should be a
choice per project; the metering change is small and only matters on unusual frames.
If the balanced signs look right to you, the setting is there for projects that want
it. If you want either on by default, say at what strength.

## Verification

Emissive balance on the GPU matches an independent evaluation of the model within
0.031%. A neutral frame meters identically. 156 of 156 tests pass on Release (Debug:
one known flaky test, passes on rerun). The frozen image set is byte-identical on both
opaque paths with 0 validation messages. The editor controls themselves have not been
clicked.
