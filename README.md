# Iridium Engine

High-end C++20/Vulkan game engine using ECS and Jolt.

## Built for HDR first

Iridium's colour pipeline is designed and judged on HDR displays. Tone mapping,
grading and look decisions are made at an HDR reference condition (1000-nit peak,
P3-D65 gamut, 203-nit paper white), and the SDR image is derived from the same
rendering.

The engine starts in SDR by default so it runs correctly on any display. To use
HDR, turn on HDR in Windows and choose `Auto`, `scRGB` or `HDR10` under
**Window > Project Settings**. See
`docs/architecture/ADR-0002-render-graph-hdr-color.md` and the proposed
`docs/architecture/ADR-0018-hdr-referenced-colour-operators-and-grading.md`.

## Launch on Windows

After building, double-click `launch-engine.bat` at the repository root. The
launcher selects the current Release build, falls back to Debug when necessary,
and establishes the repository root as the working directory.

From a Visual Studio x64 developer PowerShell:

```powershell
cmake --preset x64-release
cmake --build out/build/x64-release
.\launch-engine.bat
```

The canonical executable is
`out/build/x64-release/bin/IridiumEngine.exe`. Older suffixed build directories
such as `x64-release-m1` and `x64-release-m3` are historical milestone builds and
should not be used for normal launches.
