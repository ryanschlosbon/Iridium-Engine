# CIE observer and illuminant tables

Data for the spectral foundation (`src/renderer/color/Spectral.h`, M9d D1, ADR-0018
Amendment 2). Use `Spectral.h`; do not read these arrays directly.

| File | What it is |
|---|---|
| `CIE_xyz_1931_2deg.csv` | CIE 1931 colour-matching functions, 2° observer, 360–830 nm at 1 nm. Unmodified CIE file |
| `CIE_cfb_stv_2deg.csv` | CIE 2015 cone-fundamental-based spectral tristimulus values, 2° field (CIE 170-2:2015, Table 10.7a), 390–830 nm at 1 nm. Unmodified CIE file |
| `CIE_std_illum_D65.csv` | CIE standard illuminant D65, relative spectral power (ISO/CIE 11664-2:2022, Table B.1), 300–830 nm at 1 nm. Unmodified CIE file |
| `CieXyz1931TwoDegree.cpp`, `CieCfb2015TwoDegree.cpp`, `CieStandardIlluminantD65.cpp` | Generated from the CSV files. Do not edit |
| `CieTables.h` | Declarations of the three arrays (engine code, not CIE data) |

## Source and licence

The datasets are published by the International Commission on Illumination (CIE)
under **Creative Commons Attribution-ShareAlike 4.0 International**
(CC BY-SA 4.0, https://creativecommons.org/licenses/by-sa/4.0/). The three CSV files
and the three generated `.cpp` files are under that licence. The CSV files are unchanged;
the generated sources reformat the values as C++ arrays without changing them.

- CIE 2019, Colour-matching functions of CIE 1931 standard colorimetric observer,
  International Commission on Illumination (CIE), Vienna, AT,
  DOI: 10.25039/CIE.DS.xvudnb9b.
  SHA-256 `fa663e3535a7e0763a745993a1f0a192eb0275ac46ad2d1befd7626841e713c1`.
- CIE 2015, CIE cone-fundamental-based spectral tristimulus values for 2° field size,
  International Commission on Illumination (CIE), Vienna, AT,
  DOI: 10.25039/CIE.DS.548rw69q.
  SHA-256 `a10751ec8aecdb023f16ba079557e7fb794806884fe3da982dd63da285f872a9`.
- CIE 2019, CIE standard illuminant D65, International Commission on Illumination
  (CIE), Vienna, AT, DOI: 10.25039/CIE.DS.hjfjmt59.
  SHA-256 `e76f210bffff3d552ef7113025da5f325d5dfec200dd4b878b1a2f3a507032cb`.

The checksums are the ones CIE publishes in each dataset's metadata file. The CSV
files are stored byte-exact (`.gitattributes`).

## Regenerating

```
python tools/color/GenerateCieTables.py          # rewrite the .cpp files
python tools/color/GenerateCieTables.py --check  # fail if they are out of date
```

The script refuses to run if a CSV file's SHA-256 does not match.
