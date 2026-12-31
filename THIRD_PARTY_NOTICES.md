# Third-Party Notices

Iridium Engine includes or derives from the third-party work listed here. Each entry
gives the component, where it is used, and the notice its licence requires to be
retained in source and binary distributions. Libraries fetched at build time keep
their own licence files with their sources; entries still to be completed before
packaging (M14) are listed at the end.

## Academy Color Encoding System (ACES) — ACES 2.0 Output Transform

Used in `src/renderer/color/Aces2.*`: the engine-owned ACES 2.0 Output Transform is
written from the Academy reference algorithm (aces-core `lib/` at
`2d7af39344725aaa8ac3bf1746693c9a1d6c4792`, aces-output at
`aab74723f76728c37345ed01e51ebb24fb1f2f1f`, package v2.0.0+2025.04.04). The pinned
LUTs under `assets/color/` are renderings of the same transform. Owner approval:
M9c plan, 2026-12-14.

> # License Terms for Academy Color Encoding System Components #
>
> Academy Color Encoding System (ACES) software and tools are provided by the Academy under the following terms and conditions: A worldwide, royalty-free, non-exclusive right to copy, modify, create derivatives, and use, in source and binary forms, is hereby granted, subject to acceptance of this license.
>
> Copyright © 2015 Academy of Motion Picture Arts and Sciences (A.M.P.A.S.). Portions contributed by others as indicated. All rights reserved.
>
> Performance of any of the aforementioned acts indicates acceptance to be bound by the following terms and conditions:
>
> * Copies of source code, in whole or in part, must retain the above copyright notice, this list of conditions and the Disclaimer of Warranty.
>
> * Use in binary form must retain the above copyright notice, this list of conditions and the Disclaimer of Warranty in the documentation and/or other materials provided with the distribution.
>
> * Nothing in this license shall be deemed to grant any rights to trademarks, copyrights, patents, trade secrets or any other intellectual property of A.M.P.A.S. or any contributors, except as expressly stated herein.
>
> * Neither the name "A.M.P.A.S." nor the name of any other contributors to this software may be used to endorse or promote products derivative of or based on this software without express prior written permission of A.M.P.A.S. or the contributors, as appropriate.
>
> This license shall be construed pursuant to the laws of the State of California, and any disputes related thereto shall be subject to the jurisdiction of the courts therein.
>
> Disclaimer of Warranty: THIS SOFTWARE IS PROVIDED BY A.M.P.A.S. AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, AND NON-INFRINGEMENT ARE DISCLAIMED. IN NO EVENT SHALL A.M.P.A.S., OR ANY CONTRIBUTORS OR DISTRIBUTORS, BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, RESITUTIONARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
>
> WITHOUT LIMITING THE GENERALITY OF THE FOREGOING, THE ACADEMY SPECIFICALLY DISCLAIMS ANY REPRESENTATIONS OR WARRANTIES WHATSOEVER RELATED TO PATENT OR OTHER INTELLECTUAL PROPERTY RIGHTS IN THE ACADEMY COLOR ENCODING SYSTEM, OR APPLICATIONS THEREOF, HELD BY PARTIES OTHER THAN A.M.P.A.S.,WHETHER DISCLOSED OR UNDISCLOSED.

## Acknowledgement: OpenColorIO

OpenColorIO 2.4.2 (BSD-3-Clause, Copyright Contributors to the OpenColorIO Project)
baked the pinned LUTs under `assets/color/` (`tools/color/BakeAces2Lut.py`), and its
fixed-function ACES 2 implementation was read as a reference for table construction
and float32 precision choices in `src/renderer/color/Aces2.cpp`. No OpenColorIO code
is copied into or linked by Iridium.

## three.js — AgX tone mapping constants

Used in `src/renderer/color/CompatibilityOperators.cpp` (the AgX output operator, M9c
C4). The AgX inset and outset matrices, log2 window, polynomial sigmoid and the
Rec.709/Rec.2020 matrices are taken from three.js `src/renderers/shaders/ShaderChunk/
tonemapping_pars_fragment.glsl.js` (`AgXToneMapping`, `agxDefaultContrastApprox`).
AgX is Troy Sobotka's design; three.js credits Filament's implementation, which
follows Blender's, and the polynomial to the iolite minimal AgX implementation. Owner
approval: 2026-12-15.

> The MIT License
>
> Copyright © 2010-2026 three.js authors
>
> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Khronos PBR Neutral tone mapper

Used in `src/renderer/color/CompatibilityOperators.cpp` (the Khronos PBR Neutral
output operator, M9c C4): written from the reference function in KhronosGroup/
ToneMapping `PBR_Neutral/pbrNeutral.glsl` (Apache-2.0, as the repository states).
Owner approval: 2026-12-15.

## CIE colorimetric datasets

Used in `src/renderer/color/cie/` (the spectral foundation, M9d D1, ADR-0018 Amendment
2). The three CSV files there are the unmodified datasets, and the three generated
`.cpp` files are the same values reformatted as C++ arrays
(`tools/color/GenerateCieTables.py`). Owner approval: 2026-12-17.

- CIE 2019, Colour-matching functions of CIE 1931 standard colorimetric observer,
  International Commission on Illumination (CIE), Vienna, AT,
  DOI: [10.25039/CIE.DS.xvudnb9b](https://doi.org/10.25039/CIE.DS.xvudnb9b).
  File `CIE_xyz_1931_2deg.csv`.
- CIE 2015, CIE cone-fundamental-based spectral tristimulus values for 2° field size,
  International Commission on Illumination (CIE), Vienna, AT,
  DOI: [10.25039/CIE.DS.548rw69q](https://doi.org/10.25039/CIE.DS.548rw69q).
  File `CIE_cfb_stv_2deg.csv`.
- CIE 2019, CIE standard illuminant D65, International Commission on Illumination
  (CIE), Vienna, AT,
  DOI: [10.25039/CIE.DS.hjfjmt59](https://doi.org/10.25039/CIE.DS.hjfjmt59).
  File `CIE_std_illum_D65.csv`.

Licence: Creative Commons Attribution-ShareAlike 4.0 International
([CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)). The six data files
named above stay under that licence. Changes: none to the CSV files; the generated
sources reformat the values without changing them.

## meshoptimizer and clusterlod

The meshoptimizer library (meshlet building, partitioning, simplification, bounds, and
since M8b.3 its vertex codec) and the single header `clusterlod.h` from the same
repository, which drives the cluster hierarchy:

- `src/assets/model/ModelClusterBuilder.cpp` builds the cluster DAG for virtualized
  geometry at cook time (M8.2).
- `src/assets/model/ModelClusterProduct.cpp` codes and decodes cluster pages with the
  vertex codec (M8b.3, ADR-0021); decoding also runs when a cooked model is loaded, so
  the library is part of the engine runtime, not only the cook.
- meshoptimizer itself is fetched at build time at the v1.3 commit
  (`cmake/IridiumDependencies.cmake`), unmodified, and is not vendored.
- `clusterlod.h` is a **modified project copy** of v1.3's `demo/clusterlod.h`, at
  `src/vendor/clusterlod/clusterlod.h` (ADR-0021). Two changes, marked `IRIDIUM` in
  the file: the `simplify_update` option (simplification that moves the vertices a
  level keeps), and `simplify_dilate_passes` (M8b.5: border dilation repeated until a
  simplified group has its border area back). The header's copyright and licence text
  are kept.

Owner approval: 2026-12-20 (M8 lead prompt); the modified copy 2026-12-30 (M8b gate 2).

> MIT License
>
> Copyright (c) 2016-2026 Arseny Kapoulkine
>
> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## To complete before packaging (M14)

- Khronos ToneMapping (Apache-2.0): include its licence text (the repository's
  `LICENSE.md`, not yet retrieved) and any NOTICE with the PBR Neutral entry above.

- CIE datasets (CC BY-SA 4.0): confirm with the owner how the tables are shipped in a
  binary distribution, since the licence's share-alike term applies to the tables.

- bc7e (`bc7enc_rdo`, Apache-2.0) used by the texture cooker: its licence text and
  NOTICE (M7.9.2c).
- Dear ImGui and ImGuizmo: licence files are in `src/vendor/imgui` and
  `src/vendor/imguizmo`.
