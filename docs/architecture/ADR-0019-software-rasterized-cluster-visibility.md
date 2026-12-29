# ADR-0019: Software-Rasterized Cluster Visibility and Its Payload

- Status: **Accepted** (owner, 2026-12-28; proposed by the M8 lead 2026-12-20). The owner also approved the timing runs that decide mesh-only against hybrid and whether the software path covers cluster shadow casters; each timing run is announced first so the PC is idle.
  Implemented as the M8.6 candidate (`--geometry-raster hybrid`). Owner gate 3
  (2026-12-28): it stays an opt-in candidate with `mesh` the default; its fixed cost
  is cut in the gate 4 optimisation batch and the default is decided after that.
  Owner gate 4 (2026-12-29): after two optimisation steps (a GPU-skipped,
  self-emptying merge, then a merge restricted to marked 64-pixel tiles) the fixed
  cost fell to 0.01 to 0.05 ms, and **hybrid is the default** for the main view and
  for directional shadow casters; `mesh` stays selectable for both.
- Date: 2026-12-20
- Owners: Renderer (geometry)
- Refines: ADR-0006 (visibility buffer). It does not change the visibility payload
  that the resolve reads; it adds a second way to produce it.
- Depends on: M8.3 and M8.4 (cluster selection and the mesh-shader raster).

## Context

M8 draws cluster geometry with mesh shaders into the visibility payload
(`R32G32B32A32_UINT`: dense primitive index with a front-facing bit, and three vertex
indices). The director decision for M8 requires a compute software rasterizer as a
**measured candidate**, because hardware rasterization is inefficient for triangles
near or below a pixel: each triangle pays set-up, and each pixel of a 2 x 2 quad is
shaded.

Facts from the M8 work that shape the design:

- Selection already produces lists of visible clusters, one entry per cluster
  (work item, cluster index), with no readback.
- A cut at one pixel of error leaves triangles a few pixels across (triangle view,
  M8.4), so a large share of clusters are candidates for a software path.
- The payload is 128 bits, written by the fragment stage with the hardware depth
  test. A compute rasterizer cannot use the hardware depth test, and Vulkan has no
  128-bit atomic.
- Indexed geometry, masked clusters and large triangles keep the hardware path, so
  the two rasterizers must share one depth buffer and one payload.

## Decision (proposed)

1. **A 64-bit intermediate, not a new payload.** The compute rasterizer writes one
   `uint64` per pixel into a screen-sized buffer with `atomicMin`: depth in the high
   32 bits (the IEEE bits of the 0-near, 1-far depth, which order as unsigned
   integers), and in the low 32 bits a triangle name: the visible-list entry (20
   bits), the triangle within the cluster (7 bits), which pass's list (1 bit), and
   the front-facing bit. The resolve's payload stays exactly as ADR-0006 defines it.
2. **A merge draw converts it.** Inside the visibility raster passes a full-screen
   triangle reads the buffer, discards empty pixels, expands the triangle name into
   the standard payload (primitive index and the three vertex-stream indices, read
   from the cluster data as the mesh shader reads them), and writes the depth through
   `gl_FragDepth` under the normal depth test. Hardware- and software-rasterized
   surfaces then meet in one depth buffer, and everything after the raster (resolve,
   velocity, shading, the occlusion pyramid) is unchanged.
3. **Which clusters go where.** The cluster test sends a cluster to the software
   list when all of these hold, else to the mesh-shader lists: the pipeline class is
   opaque (masked clusters need the fragment stage); its bounding sphere is wholly in
   front of the near plane and inside a guard band (no clipping in the software
   path); and its projected size divided by its triangle count is below a threshold
   in pixels (a setting, to be found by measurement).
4. **The rasterizer.** One workgroup per cluster, one thread per triangle; fixed-point
   edge functions with eight sub-pixel bits and the top-left rule, matching the
   hardware so that neighbouring clusters drawn by different paths leave no crack
   and no double hit; back-face test from the signed area for one-sided classes;
   depth interpolated in screen space.
5. **Two-pass occlusion stays.** The first pass's software clusters are rasterized at
   the end of "vgeo.select" and merged in "visibility.raster"; the late pass's at the
   end of "vgeo.reselect" and merged in "vgeo.raster.late". The buffer is cleared
   once per frame; the late merge re-reads it and the depth test rejects what the
   first merge already wrote.
6. **Device requirements.** `shaderInt64` and `shaderBufferInt64Atomics` (64-bit
   atomics on a storage buffer). Without them the hybrid is unavailable and the
   mesh-shader path is used alone. A storage-image variant
   (`VK_EXT_shader_image_atomic_int64`) is not proposed: a buffer indexed by pixel is
   enough and needs one fewer extension.
7. **Switch.** `--geometry-raster mesh|hybrid`, default `hybrid` since gate 4 (2026-12-29; `mesh` until then).

## Consequences

- One more full-resolution buffer: 8 bytes per pixel (66 MB at 3840 x 2160), one for
  the whole renderer (frames execute in order on the GPU), plus its per-frame clear.
- A full-screen merge draw in each visibility raster pass. Its cost is the main
  thing the hybrid has to earn back.
- The software path produces the same payload through a different route, so the
  resolve cannot tell which rasterizer drew a pixel. Images are expected to match
  the mesh-shader path except at depth ties and sub-pixel coverage differences; the
  M8.6 evidence must show how close.
- Masked clusters, two-sided-masked clusters and anything crossing the near plane
  never take the software path.
- Shadow views are out of scope for the first candidate (depth only, no payload; a
  32-bit atomic depth would do), and are a possible follow-up.

## Open questions for gate 3

- Does the hybrid beat mesh shaders alone on the reference system at native 4K, by
  how much, and at which triangle-size threshold? Measured 2026-12-28 (M8 plan,
  decision log): a fixed cost of 0.2 to 0.3 ms a frame; 0.19 to 0.29 ms slower on
  views with a few thousand clusters, 0.30 ms faster with 36,000 small clusters
  (first raster pass 0.637 to 0.123 ms); thresholds of 4 to 8 pixels take nearly
  every eligible cluster.
- Is the merge draw better than writing the payload from compute into a storage image
  and letting the hardware path depth-test against a copied depth? The proposal
  prefers the merge because it keeps one depth buffer and one writer of the payload
  attachment.
- Whether the eventual hybrid should also cover cluster shadow casters. Built as an
  opt-in candidate for directional cascades 2026-12-28 (`--geometry-shadow-raster
  hybrid`, depth only into a 32-bit texel buffer; M8 plan, decision log M8.7d). Its
  images match the mesh casters. Timed at gate 4 and made the default 2026-12-29
  (+0.01 to +0.03 ms on sparse moving views, -1.17 ms with tens of thousands of
  small clusters in the cascades). Spot, point and probe casters stay on mesh
  shaders.

## Alternatives considered

- **Compute writes the 128-bit payload directly.** Needs a lock or two atomics per
  pixel and a separate depth; not safe without 128-bit atomics.
- **A 64-bit visibility payload everywhere** (depth plus cluster and triangle), with
  the resolve decoding it. Halves the attachment, but changes ADR-0006's payload for
  the indexed path too, where no cluster exists; rejected for M8, worth revisiting
  if the indexed path is retired.
- **Mesh shaders only.** The current state, and the fallback if the measurement does
  not justify the hybrid.
