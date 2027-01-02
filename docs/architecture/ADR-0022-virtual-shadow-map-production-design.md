# ADR-0022: Virtual shadow map production design

- Status: **Accepted** (owner, M7.8 gate 1, 2027-01-02: approved as written, with no
  page border, the 8,192-page pool default until measured, coarser froxel marking
  for transparent receivers, the budget fallback for a light with no resident page,
  and removal of the old experimental flags). Proposed by the M7.8 lead the same day.
- Refines: ADR-0010 point 5 (sparse virtual shadow maps) without contradicting it.
  Keeps ADR-0008 and ADR-0009 (per-light visibility, cache validity, no stale
  projection), ADR-0007 (one light representation) and ADR-0010 points 4, 6 and 9.
- Related: ADR-0014 (GPU scene publication), ADR-0016/0017 (graph and History),
  ADR-0019 (compute cluster rasterizer), ADR-0021 (paged clusters), the M8b to M7.8
  hand-off, the plan `docs/milestones/M7.8-virtual-shadow-maps.md`.
- Owners: renderer, RHI, Vulkan backend, scene system, editor, profiling.

## Context

Conventional cascades cost 13.6 ms and 4.9 ms of GPU time in the two generated
dense scenes under camera motion, because every cascade is redrawn whenever the
camera moves and draws up to a million caster clusters a frame. The owner's Alfa
Romeo start level shows more than 16 screen pixels per shadow texel. A shadowed
point light costs +1.49 ms on PC3. The shadow row is 1.00 ms.

The earlier M7.8 (2026-09/10) froze a residency contract and qualified page marking
from depth (0.57 ms at 4K) and a parallel request compactor (0.15 ms). It built no
page raster and no sampling, its GPU residency reference is serial (10.5 ms,
rejected), and several of its sizes were qualification defaults, not a design.

What the source says today and the design must respect:

- Cluster casters are selected per view into five fixed-capacity lists per view
  (160 MiB per frame slot for cascades), the view index is 8 bits, the view matrix is
  a push constant per draw, and the lists are filled by atomics (order not
  reproducible).
- Shadow sampling exists as three per-kind functions with the per-light dispatch
  copied at three call sites, uses `gl_FragCoord` and implicit derivatives inside
  the samplers, and uses a static per-pixel hash for noise.
- Directional lights are limited to two shadow owners found by a uniform-buffer
  search; local lights carry a shadow-data slot in the packed light record.
- The cluster streaming residency revision is one counter for the whole pool.

## Decision

### 1. Virtual address space

- One **virtual map** is 16,384 x 16,384 texels, cut into 128 x 128 **pages** of
  128 x 128 texels. Pages have no border.
- **Directional light:** a stack of up to 16 **clip levels**, each one virtual map
  used at full resolution, all centred on the camera focus and snapped to whole
  pages. Level 0 spans 8 m (0.49 mm per texel); each level doubles the span
  (level 15: 262 km, 16 m per texel). The levels in use run from a project/profile
  first level to the smallest level whose half-span covers the project's directional
  coverage distance (ADR-0010 point 3). Depth is a fixed light-space interval
  derived from caster bounds with hysteresis; it does not follow the camera.
- **Spot light:** one virtual map with a mip chain (8 mips, 128 x 128 pages down to
  one page). **Point light:** six such maps, one per 90 degree cube face.
- **Level selection is by density, not containment.** A receiver asks for the clip
  level or mip whose texel footprint matches its screen pixel footprint, plus a
  profile **resolution bias** (0 means one shadow texel per output pixel). At 60
  degrees and 4K this is about two levels coarser than the finest level that
  contains the point, so the fine levels cost nothing until the camera is close to
  a surface.
- **Page identity** is (stable light identity, projection revision, map index,
  mip, page x, page y). Directional page coordinates are signed world-page
  coordinates, so scrolling a clip level changes nothing about a page that stays
  inside it. A projection revision changes only when the mapping itself changes
  (light direction or position, depth interval, resolution policy). This is the
  identity the old M7.8 froze.

### 2. Page table

- Device-local storage, read by shaders per element (M8b.8c lesson). One 32-bit
  entry per virtual page: physical page coordinate, a sampleable bit, and the
  number of levels to step down to the nearest coarser resident page.
- Directional levels are addressed **toroidally** (page coordinate modulo 128), so a
  scroll moves no entries; entries that leave the window are released.
- The table is an array of **map slots** of 21,845 entries (a full mip chain;
  87 KiB). A clip level uses one slot, a spot light one, a point light six. The slot
  count is a project/profile setting; the proposed default is 256 slots (22 MiB).
- A per-frame **propagation pass** writes the step-down count into every entry, so
  sampling a page that is not resident costs one extra fetch, not a search.

### 3. Physical pool

- One `D32_SFLOAT` depth image of 128-texel tiles, shared by every shadowed light.
  Size is a project/profile setting in pages: 2,048 / 4,096 / 8,192 / 16,384
  (128 / 256 / 512 / 1,024 MiB). **Proposed default 8,192 pages (512 MiB)**, to be
  replaced by a measured default at gate 4. For scale: the conventional maps it
  replaces reserve 528 MiB today (128 directional, 64 spot, 336 point), and a
  representation that is not selected allocates nothing.
- A device-local **physical page record** per page holds its owner (the full
  identity), the frame it was last requested, and its layer state.
- **Static and dynamic layers.** A page always has a static tile (casters whose
  GPU-scene mobility is static). Only when a movable caster overlaps the page does
  it get a second, merged tile: the static tile is copied and the movable casters
  are drawn on top. The page table points at the tile to sample, so sampling is one
  lookup either way, and memory follows need, not a fixed doubling.

### 4. Residency on the GPU

Per frame, in the graph, after the main-view depth exists and before lighting:

1. **Mark.** Every receiver sets a request bit for its page. Opaque receivers
   (deferred and forward) mark from the depth buffer, every pixel, no subsampling.
   Receivers that are not in the depth buffer (transparent surfaces, volumetric
   consumers) mark through a view froxel grid bounded by their depth interval, at a
   coarser bias set by the profile. Every marked receiver also marks the page four
   levels coarser (the **fallback page**), and every in-budget local light always
   requests its one-page top mip.
2. **Age and free.** One parallel pass over the physical page records refreshes
   pages requested this frame and bins the rest by age; a prefix sum turns the bins
   into one ordered list: free pages first, then pages from oldest to newest, ties
   by physical index. Pages requested this frame are never in it.
3. **Allocate.** New requests are compacted in priority order (fallback pages,
   then light priority, then receiver coverage, then address). Request *i* takes
   entry *i* of the ordered list. No locks, no search, and the same inputs give the
   same mapping.
4. **Publish.** Evicted owners' entries are cleared, new entries are written as
   pending, and the propagation pass runs. A pending page becomes sampleable only
   when its raster is recorded in the same frame; pages beyond the per-frame raster
   budget (a profile setting, fallback pages exempt) stay pending and are covered
   by a coarser level.

No step waits on the CPU. The only readback is a small statistics block
(requested, resident, allocated, evicted, rastered, over budget, unmapped samples),
host-cached and read after its frame slot retires. The allocator is tested against
a serial reference that is never part of a frame.

*Amended 2027-01-02 (M7.8.1, lead; for the owner's acknowledgement at gate 2):* as
first written this named the old serial residency **shader** as that reference. Its
records (48-byte full-identity keys, 256 pages, priority in the eviction key) do not
describe this design's page records, so it was removed with the other superseded
passes (it remains in history at `d04295c`). The reference is a serial CPU model of
sections 4.2 to 4.4 in the test tree, and the kept CPU planner
(`buildVirtualShadowPagePlan`) still tests the frozen contract.

### 5. Page raster

- **One draw per caster class for all dirty pages.** The pool is one depth
  attachment with one full-size viewport. The vertex or mesh stage reads a **page
  view record** (crop matrix of the page and its physical tile) by index, places
  the vertex inside the tile, and clips to the tile with four clip distances. Depth
  testing, the positions-only opaque pipelines and the alpha-mask pipelines stay as
  they are.
- **Cluster casters.** A new caster-set kind, `Virtual`. Selection views are the
  maps and mips that have dirty pages (not one view per page); selection tests
  instances, nodes and clusters against the view's **dirty-page mask** as well as
  its frustum, with the page's texel density as the error scale. A selected cluster
  is written once per dirty page it overlaps into **one shared list** with per-class
  offsets (count, prefix sum, write, as `vgeo_compact.comp` does), so the order is
  reproducible and memory follows the budget, not views x capacity. The view index
  grows beyond 8 bits (at least 4,096 views). Clusters dropped for capacity are
  counted, and their pages are left pending, never published incomplete.
  *Amended 2027-01-02 (M7.8.2d, lead; for the owner's acknowledgement at gate 2):*
  as built, the shared list is four class lists common to every level, filled
  with atomic appends as the existing caster selection does, not by count, prefix
  sum and write. Depth output does not depend on the order of the entries (the
  depth test keeps the nearest), so images are reproducible; the entry order is
  not. A count pass would run the hierarchy traversal twice. Memory follows the
  list capacity (two frame slots of 21 MiB), not views x capacity, as intended.
  Not yet built: leaving pages pending when the list overflows. Overflow is
  counted (`shadow.virtual.clusters.overflow`) and was zero in every run so far;
  the guard belongs to M7.8.4 with the other re-raster paths.
- **Indexed casters.** The existing GPU compaction emits one command per caster
  and dirty page it overlaps, with the LOD chosen from the page's texel density
  (ADR-0010 point 4; this makes density LOD the rule on pages, where conventional
  maps still default to LOD 0). Commands per frame are counted.
- **Kept caster rules:** one-sided materials cast one-sided, mirrored instances
  two-sided, point faces use the other winding, the sloppy simplifier stays off.
- **Measured candidate:** the compute caster rasterizer writing pages through the
  page table, for small pages and for large indexed casters that overlap many
  pages. It is adopted only on matched evidence.

### 6. Invalidation

- The GPU scene publishes a **changed-instance list** each frame (it already knows
  which records it uploads). A compute pass projects each changed instance's
  current and previous world bounds into every shadowed light's maps and clears the
  matching layer of the resident pages it overlaps: the merged layer for a movable
  instance, the static layer for an edited static one. Loops have run-time bounds;
  an instance that would touch more than a set number of pages in a level
  invalidates that level and is counted.
- A light change (direction, position, cone, depth interval) is a new projection
  revision: that light's pages are invalid, nobody else's.
- Material and geometry revisions arrive through the same changed-instance list.
- **Cluster streaming.** A caster view draws the resident level and does not keep
  requesting a page the pool refused. When a cluster page arrives, the shadow pages
  overlapped by that page's groups, per instance, are invalidated, and only where
  the shadow page's texel density would select the arrived level. The pool-wide
  residency revision is not used by virtual shadows.
- Camera motion invalidates nothing.

### 7. Sampling and filtering

- **One entry point.** `shadow_visibility.glsl` provides one function taking the
  light record, a receiver (position, shading and geometric normal, explicit
  position derivatives, pixel coordinate and frame sequence index) and returning
  visibility. It dispatches on the light's shadow representation. Deferred
  lighting, forward and complex-forward materials, transparency, probe capture and
  later volumetric consumers all call it; no sampler reads `gl_FragCoord` or
  implicit derivatives, so it also works from compute. The conventional samplers
  move behind it unchanged (byte-identical).
- **Light table.** The packed light record's shadow-data slot indexes one
  virtual-shadow light table entry for every light kind, directional included
  (first map slot, map count, projection, source size, fade weight, fallback
  policy). The two-owner directional search is not used by virtual shadows.
- **Every tap goes through the page table.** A pixel picks one level for all its
  taps; a tap on a page that is not resident uses that entry's step-down count and
  scales its bias and kernel to the texel size actually sampled. Taps that leave a
  cube face are re-projected to the neighbouring face. Between levels there is a
  narrow transition band: dithered per pixel under TAA, cross-faded when TAA is off.
- **Filter.** Penumbrae come from the physical light size. Two filters are built
  on pages and judged against the accumulated area-light ground truth and by eye in
  motion at gate 2: (a) the accepted conventional filter carried over (bilinear
  reconstructed comparisons, receiver-plane bias, blocker-search floor), and (b) a
  shadow-map ray-marching (SMRT-class) filter. The better one becomes the default;
  the other stays selectable only if it has a use. Stochastic filters use the M9
  sequences with a frame index. Sample counts are run-time uniforms under constant
  caps.
- **Bias** is expressed in texels of the level sampled: receiver-plane depth
  gradient, bounded geometric-normal offset, no global constant increases.

### 8. Fallback rules

In order, per tap:

1. the requested page, if sampleable;
2. the nearest coarser resident page (step-down count);
3. the fallback page (always requested, highest allocation priority, exempt from
   the raster budget);
4. if a light has no resident page at all for the receiver (counted as an unmapped
   sample), the light takes its **budget fallback**: contact shadows only, or
   unshadowed, as set per light or by project policy.

Step 4 replaces the old contract's "fully lit, fail-visible" with a counted,
policy-driven fallback that is the same one used for lights below the shadow
budget. Stale depth under an old projection is never sampled (ADR-0008).

### 9. Budget, control and selection

- `shadows.representation` (`conventional` | `virtual`) is a project and
  quality-profile setting (`ShadowRepresentation` in `VisibilityContracts.h`). The
  two are never rendered over the same coverage. With `conventional`, no virtual
  resource is allocated and no virtual pass or shader branch runs: frames are
  byte-identical to a build without the feature. Conventional stays the default
  until the timing gate (ADR-0010 point 5).
- Project/profile settings: pool pages, map slots, first clip level, resolution
  bias, transparent-receiver bias, raster pages per frame, filter and its sample
  counts, maximum shadowed lights, fallback policy, contact shadows on/off and
  length. Per light: casts shadows, source size, priority, quality override,
  fallback policy.
- An **importance-ranked shadow budget** (screen coverage, intensity, distance)
  decides which lights hold pages each frame, with hysteresis and a short fade.
  Lights below the cut take their budget fallback and are counted and shown in a
  debug view.

## Consequences

- Shadow cost follows pages that changed, not the number of cascades or the number
  of casters in view. A still scene under a moving camera redraws only pages that
  enter view.
- A moving sun redraws every requested page of that light each frame. This is the
  known weak case of any cached shadow method and is measured, not hidden.
- Memory: pool 512 MiB (proposed), page table 22 MiB, page records under 1 MiB, one
  shared caster list sized by budget instead of 320 MiB of per-view lists.
- Without page borders, a filter tap near a page edge costs a second table lookup.
- Large indexed casters overlapping many fine pages are drawn once per page. The
  count is reported; the compute rasterizer candidate exists for this case.
- The shared sampling entry point changes three call sites and the conventional
  sampler signatures in a behaviour-preserving step before any virtual sampling.
- Transparent and volumetric receivers get shadow at a coarser density than opaque
  ones, by a visible setting.

## Rejected alternatives

- **Page borders** (the old 136-texel tile): 13% more memory, and a page view
  would have to draw its neighbours' casters, which breaks drawing one page set in
  one pass.
- **One selection view per dirty page:** the seed is instances x views; thousands
  of page views multiply it past use.
- **A fixed two-layer pool** (static and dynamic for every page): doubles the pool
  for pages no movable caster touches.
- **CPU-driven allocation from readback:** a frame or more of latency in the
  critical path and a host round trip every frame (old M7.8 already rejected it).
- **A global sort of requests or pages:** measured at about 845 ms for 65,536
  marks in 2026-09; binning and prefix sums give the same deterministic order.
- **Rendering conventional and virtual maps over the same coverage:** ruled out by
  ADR-0010 point 5.

## Verification required

- Allocator parity with the serial oracle and the CPU planner (tests only).
- Images against the accumulated area-light ground truth: blocker-distance sweeps,
  the M7.7 contact matrix, the Alfa start level, dense scenes; page and clip
  boundaries under slow camera motion; TAA stability.
- Pages marked, allocated, evicted and rastered per frame under camera motion and
  with moving casters, with and without cluster streaming.
- The frozen set byte-identical with `conventional` selected.
- At gate 4: matched 4K timing, memory and the pool default.
