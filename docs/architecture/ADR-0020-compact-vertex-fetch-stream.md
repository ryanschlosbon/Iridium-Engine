# ADR-0020: Compact vertex stream for address-based vertex fetch

- Status: **Rejected** (owner, M8 gate 4, 2026-12-29; proposed by the M8 lead
  2026-12-28). Built as an opt-in candidate in M8.8 (`--vertex-fetch compact`) and
  timed at gate 4: GPU frame +0.007 ms on Intel Sponza, +0.002 ms on the Washington
  scan and -0.036 ms on the sphere grid (virtualized), for +36 to +310 MB of
  memory as built. No measurable gain, so the code was removed (it is in the
  history at commit `9b61b96`). This record keeps the format and the reasoning for
  anyone who revisits a compact *cooked* format, which would save memory rather
  than time.
- Related: ADR-0006 (visibility-buffer path; the resolve fetches three vertices per
  pixel), ADR-0019 (software cluster rasterizer), the M8 plan (D7, M8.8).

## Context

The canonical vertex (`Mesh.h` `Vertex`) is 72 bytes: eighteen floats. Three kinds of
shader fetch it by device address instead of through a vertex buffer: the visibility
resolve (three vertices for every shaded pixel), the cluster mesh shaders (up to 128
vertices per cluster, per view) and the software cluster rasterizers. For these the
vertex is pure memory traffic, and most of it is spent on values that do not need 32
bits a component: a unit normal, a unit tangent, a colour that is almost always white,
and a second texture coordinate set.

The lead prompt asks for a compact format (72 to about 32 bytes) as a measured,
fidelity-gated candidate, with positions kept at full precision and a high-precision
product still selectable.

## Decision (proposed)

Address-based fetch may read a compact copy of the vertex stream, 36 bytes (nine
words) a vertex:

| Words | Content | Encoding | Loss |
|---|---|---|---|
| 0-2 | position | fp32 x3 | none |
| 3 | normal | octahedral, snorm16 x2 | below 0.004 degrees |
| 4 | tangent and handedness | octahedral, snorm16 + snorm15, sign in bit 31 | below 0.006 degrees |
| 5-6 | uv0 | fp32 x2 | none |
| 7 | colour | unorm8 x4 | clamped to [0,1], 8 bits |
| 8 | uv1 | fp16 x2 | steps of 1/2048 just below 1.0 |

- Positions and the first texture coordinate set stay bit-exact, so depth, velocity,
  silhouettes and texture sampling of tiled or atlased surfaces do not change.
- The format is defined in one place on each side: `renderer/rhi/CompactVertex.h`
  (encode, and the decode used by tests) and `iridiumFetchVertex` in
  `include/gpu_scene_geometry_access.glsl`. Bit 0 of a geometry's vertex address in
  the address table marks the compact stream, so one shader handles both and a scene
  may mix them.
- `full` remains selectable and is the high-precision product.

### The candidate as built

The Vulkan resource registry builds the compact stream at upload time from the
72-byte stream (arena parts are converted as they arrive) and publishes its address
in the geometry address table. Vertex-buffer pipelines (the indexed raster, indexed
shadow and probe casters, forward and transparent passes) still bind the 72-byte
buffer. The candidate therefore **adds** memory (half as much again for vertices). It
exists to measure the fetch cost, not to save memory.

## What an accepted version would change

- The compact stream becomes a cooked product (a model schema step), so load does not
  convert, and the cook can refuse it per primitive when it would lose something:
  vertex colours outside [0,1] or needing more than 8 bits, second texture coordinates
  outside the fp16 range, or missing normals and tangents (which decode to +Z rather
  than staying zero).
- Memory only falls if the 72-byte stream can be dropped for a geometry, which needs
  every pass that draws it to fetch by address (vertex pulling) or its own compact
  vertex-buffer layout. That is a larger change than this ADR and is not proposed
  here.

## Evidence so far (correctness tier only)

- Unit test `CompactVertexTests`: positions and uv0 exact; worst normal error
  6.3e-5 radians and worst tangent error 9.7e-5 radians over 100,000 random
  directions; axes exact; colour and uv1 within their steps.
- 4K captures, `compact` against `full`, validation clean: at most 1/255 on 0.03% of
  pixels on the indexed path (sphere grid, Intel Sponza, Khronos Sponza; Washington
  byte-identical), none above 8/255. The cluster path shows the same plus its usual
  run-to-run variation. `full` is byte-identical to before.

## Open questions for gate 4

- Does it reduce the resolve and the cluster raster time on the reference system at
  native 4K, and by how much? This is the only reason to adopt it.
- Does the single runtime branch on the address bit cost anything measurable on the
  `full` path?
- Is 8-bit colour acceptable as a rule, or should colour be dropped from the compact
  stream (a per-primitive constant) and its word given to uv1 at fp32?

## Alternatives considered

- **32 bytes with fp16 uv0.** Rejected for the candidate: half floats cannot address
  a 4K texture beyond a few repeats, which would change texture sampling visibly.
- **Quantized positions (16 bits per axis in the bounding box).** Excluded by the
  lead prompt: positions stay full precision in M8 (cracks between clusters and
  velocity precision are not worth the risk here).
- **Dropping the tangent and deriving it in the resolve from screen-space
  derivatives.** Changes normal mapping on every surface; not a like-for-like
  candidate.
