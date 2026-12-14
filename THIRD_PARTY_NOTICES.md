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

## To complete before packaging (M14)

- bc7e (`bc7enc_rdo`, Apache-2.0) used by the texture cooker: its licence text and
  NOTICE (M7.9.2c).
- Dear ImGui and ImGuizmo: licence files are in `src/vendor/imgui` and
  `src/vendor/imguizmo`.
