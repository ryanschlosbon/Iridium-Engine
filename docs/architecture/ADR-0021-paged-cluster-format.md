# ADR-0021: Paged cluster format

- Status: **Accepted** (owner, M8b gate 2, 2026-12-30: approved as written, with
  the 40-byte vertex, 256 KiB pages, the project copy of `clusterlod.h` and the
  coarse indexed fallback). Proposed by the M8b lead the same day.
- Related: ADR-0006 (hybrid visibility), ADR-0014 (generation-safe GPU scene),
  ADR-0015 (task system), ADR-0019 (software cluster rasterizer), ADR-0020 (compact
  vertex fetch, Rejected: its vertex layout and its evidence are reused here for a
  different purpose), the M8b plan (D4, D5), the M8-to-M8b hand-off (section 2).

## Context

M8 cooks a cluster DAG per primitive and keeps all of it resident: one cluster
stream per model, plus the primitive's shared 72-byte vertex stream that every DAG
level indexes. Memory therefore grows with the scene, not with the view. M8b must
stream clusters, which needs a unit that can be read, installed, drawn and evicted
on its own. The shared vertex stream prevents that: any cluster of any level may
reference any vertex of the primitive.

The director's constraints (lead prompt, decision 4): fixed-size pages of whole
groups with their own vertex data; per-level vertex attributes; CLAS-readiness
(at most 128 triangles and 128 vertices, `uint8` local indices, positions that are
bit-exact fp32 when a CLAS build reads them, stable cluster ids); storage
compression in scope; deterministic cooks; resident-everything still works.

### Measurements

Taken with `tools/ClusterPageStudy.cpp` (a study tool for the old format, removed
when the format was implemented; it is in the history at commit `209e4e2`) from the
M8 cooks of the Washington scan (16.9M triangles, one primitive), the mammoth scan
(35.2M, one primitive) and Intel Sponza with ivy (3.7M, 401 primitives). Sizes are
MiB. The tool packs the existing DAG; it does not yet simplify per level, which
changes vertex values but not counts. Lucy is not converted yet and will be added
to this table during implementation.

**Vertex ownership.** Vertices counted over all DAG levels:

| | Shared stream (today) | Own vertices per cluster | Unique per group |
|---|---:|---:|---:|
| Washington | 9.02M | 23.50M (2.6x) | 19.87M |
| Mammoth | 17.61M | 46.57M (2.6x) | 38.12M |
| Intel Sponza | 2.03M | 5.23M (2.6x) | 4.36M |

Level 0 alone duplicates 1.24 to 1.28 times (border vertices); the coarser levels
together are about as large again. Sharing vertices inside a group saves only 15 to
18% of the vertex count and needs an index per cluster vertex.

**Resident size**, clusters own their vertices (records and indices included):

| | Today (cluster stream + vertex stream) | 72-byte vertex | 40-byte | 36-byte |
|---|---:|---:|---:|---:|
| Washington | 833 | 1,736 | 1,019 | 929 |
| Mammoth | 1,643 | 3,451 | 2,030 | 1,853 |
| Intel Sponza | 186 | 386 | 227 | 207 |

**Page size**, whole groups per page, 40-byte vertex:

| Page | Largest group | Groups too big for a page | Fill (W / M / S) | Pages (W / M / S) |
|---|---:|---:|---:|---:|
| 64 KiB | 108 KiB | 7,501 / 13,210 / 1,408 | - | - |
| 128 KiB | 108 KiB | 0 | 73% / 75% / 68% | 11,207 / 21,587 / 2,661 |
| 256 KiB | 108 KiB | 0 | 87% / 88% / 70% | 4,666 / 9,218 / 1,301 |

A group is 7 to 21 clusters (most often 17 or 18) and a cluster with its own
40-byte vertices is about 3.6 KiB, so groups run from 50 to 108 KiB. With 72-byte
vertices the largest group is 187 KiB, so 128 KiB pages cannot hold whole groups at
all. Intel Sponza's low fill comes from its 401 primitives: 232 to 254 of them fit
in a single page.

**Storage coding** of per-cluster vertices with meshoptimizer's vertex codec
(lossless, already linked):

| | 72-byte | 40-byte | 36-byte | Decode, one thread |
|---|---:|---:|---:|---:|
| Washington | 1,614 to 557 | 897 to 307 | 807 to 307 | about 7 GiB/s |
| Mammoth | 3,197 to 1,089 | 1,776 to 597 | 1,599 to 597 | about 7 GiB/s |
| Intel Sponza | 359 to 187 | 200 to 124 | 180 to 108 | about 5.5 GiB/s |

Indices code to about half (129 to 67 MiB on Washington) and cluster records to a
third (26 to 9). The decode speed is a single-run indication from the tool, not a
reportable timing; it is two to three orders of magnitude above what the admitted
64 MiB per frame install budget needs.

**Always-resident index** (hierarchy nodes and group records): Washington 1.2 MiB,
mammoth 2.4 MiB, Intel Sponza 0.3 MiB.

## Decision

### 1. Clusters own their vertices

Each cluster stores its own vertices contiguously, in the order its `uint8` local
indices address them. There is no vertex reference list and no shared stream on the
cluster path. Border vertices are duplicated between clusters.

- A cluster is self-contained: a mesh shader, the compute rasterizer, the visibility
  resolve and a CLAS build all read `vertexCount` vertices from one address.
- Per-level attributes cost nothing extra in the format, because a coarse cluster
  already stores whatever its level's simplification produced.
- One memory fetch is removed from every vertex read (today: reference, then vertex).
- Cost: 2.6 times the vertex count of the shared stream.

### 2. A 40-byte resident vertex

| Words | Content | Encoding | Loss |
|---|---|---|---|
| 0-2 | position | fp32 x3 | none |
| 3 | normal | octahedral, snorm16 x2 | below 0.004 degrees |
| 4 | tangent and handedness | octahedral, snorm16 + snorm15, sign bit | below 0.006 degrees |
| 5-6 | uv0 | fp32 x2 | none |
| 7 | colour | unorm8 x4 | clamped to [0,1], 8 bits |
| 8-9 | uv1 | fp32 x2 | none |

This is ADR-0020's layout with the second texture coordinate set kept exact
(lightmap coordinates at half precision would be off by about two texels in a 4K
atlas). ADR-0020 was rejected because a compact copy *beside* the 72-byte stream
bought no frame time and added memory. Here it replaces the stream, and the reason
is memory: with clusters owning their vertices, 72 bytes would more than double the
resident size of a scan (table above) and no page size up to 128 KiB could hold a
whole group. ADR-0020's evidence carries over: at most 1/255 on 0.03% of pixels
against the 72-byte path, and no measurable fetch-time difference.

- Positions stay fp32, so depth, velocity and silhouettes are unchanged and a CLAS
  build reads them directly.
- The cook refuses to cluster a primitive whose vertex colours fall outside [0,1]
  (it stays on the indexed path, with a diagnostic).
- The pages have one vertex format. The 72-byte `Vertex` remains the format of the
  indexed path.

### 3. Pages

- **A page holds whole groups** of one primitive: their cluster records, local
  indices and vertices. Groups are packed coarsest level first, and in build order
  within a level (the builder already sorts a level's groups spatially).
- **Page size 256 KiB** (the largest decoded size; pool slots are this size). At
  128 KiB a page holds one or two groups and a quarter of every slot is empty; at
  256 KiB it holds about four groups (roughly 60 clusters, 7,500 triangles) with 87
  to 88% fill on the scans. The size is a cook constant in the format header, so it
  can be re-measured at gate 4 without another format change.
- **Root page.** The first page of every primitive holds its coarsest whole groups
  up to 64 KiB (always at least the top group). Root pages are always resident, are
  variable in size and are packed tightly in a root arena, not in pool slots. A
  small primitive is nothing but a root page: Intel Sponza's roots total about
  11 MiB, the scans' under 0.1 MiB each.
- **Always-resident index** per primitive: header, hierarchy nodes (48 bytes, as
  today), group records and the page table.
  - One word per cluster names its page, so a cluster's stable index reaches its
    record in two loads (as built; the proposal put the page on the group record,
    but the visible lists and the marks name clusters, not groups).
  - A cluster record keeps today's 96 bytes; a spare word takes the page of the
    group it refines to, and its vertex and index offsets are relative to its page.
    Selection can then test "is the finer page resident" without touching that page.
  - A page table entry carries where the page is (zero when not resident) and its
    first cluster, so residency is one load. With everything resident it is an
    offset from the primitive's cluster data; M8b.4 makes it address the pool.
- **With streaming off**, every page is installed at load, packed tightly like the
  root arena, so the fill loss does not apply: Washington 1,019 MiB against 833
  today (+22%), mammoth 2,030 against 1,643, Intel Sponza 227 against 186. The same
  shaders and the same page table are used either way.

### 4. Identity

- A cluster's stable id stays its index within the primitive's DAG, as today. Pages
  and groups are numbered within the primitive. None of these depend on pool slots,
  which are transient (ADR-0014).
- **The visibility payload changes by one bit** (corrected during implementation:
  the payload never named clusters, it names a triangle's three vertices in the
  shared stream). A cluster draw now sets bit 30 of the payload's first word and
  names its three vertices by where they start in the primitive's cluster data; the
  resolve reads that data's address from the geometry address table, which gains a
  third address per record. Indexed draws are unchanged. The primitive index keeps
  30 bits. M8b.4 must keep these names valid while a page is resident and must not
  reuse a slot while a frame that named it can still resolve.

### 5. Per-level vertex attributes

- Simplification moves the surviving vertices and updates their attributes
  (`meshopt_simplifyWithUpdate`, in the pinned meshoptimizer 1.3) instead of only
  removing vertices. Coarse levels then carry positions and normals fitted to that
  level, which is what hand-off items 14 (coarse levels reusing original normals)
  and 1 (thin geometry) need.
- Group borders stay locked, so a border vertex has the same bits in every cluster
  that shares it and cuts stay crack-free.
- Normals are refitted and renormalised, and tangents are made perpendicular to
  them again. Texture coordinates keep their protected, zero-weight role in the
  simplifier, so a moved vertex keeps its own coordinates (the simplifier only
  refits attributes with a weight); the shift is bounded by the level's error.
- **`clusterlod.h` cannot do this as shipped**: upstream (v1.3 and current master)
  only calls `meshopt_simplifyWithAttributes` and has no update option. Proposed: a
  project copy of the header (about 700 lines, MIT) under `src/vendor/clusterlod/`
  with one marked change (the simplify call, and vertex arrays the callback copies
  from), recorded in `THIRD_PARTY_NOTICES.md`. This modifies an approved library
  rather than adding one; it is called out here because it needs the owner's
  agreement all the same. The alternative is our own driver of the same loop, which
  is more code to own for no benefit today.
- A cook setting turns the update off (vertices are then exactly the source's, as in
  M8), so the owner can compare both at gate 3.

### 6. Storage and I/O

- **On disk each page is coded losslessly with meshoptimizer's vertex codec**
  (`meshopt_encodeVertexBuffer`; indices and records through the same codec as
  fixed-size elements). No new library. Decoding restores the resident bytes
  exactly, so fp32 positions are bit-exact by construction.
- **Decode on the CPU, on the task system**, after the read and before the staged
  upload. At several GiB/s per thread it is far faster than the drive, so a GPU
  decode pass would add machinery for no gain. GDeflate or other hardware
  decompression is not proposed.
- **Child artifact** `iridium.model-clusters` stays one per primitive, with the same
  cook-key granularity. Section `MCP1` replaces `MCD1`: the index, then the page
  table (each page's group, cluster, vertex and index ranges, and the offset, size
  and CRC-32C of its coded bytes), then the coded pages. The runtime reads the index whole and pages by
  range; a page is verified by its own checksum, not by hashing the file.
- Expected disk size: Washington about 385 MiB of pages (today: a 213 MiB cluster
  child plus its share of a 1.16 GiB parent), mammoth about 750 MiB.

### 7. Mapping to CLAS (M11)

- One CLAS per cluster. A page install is one batched cluster build over the page's
  clusters; a page eviction frees them together. This matches NVIDIA's streaming
  samples (per resident page), without their code.
- Build inputs come straight from the page: vertex address and count, stride 40 with
  fp32 positions at offset 0, `uint8` indices, at most 128 triangles and vertices.
- The cluster's stable id is its CLAS cluster id; the primitive's material gives the
  per-triangle geometry index. Nothing in the page needs to change for M11.

### 8. Versions and rejection

- Model schema 10; child section `MCP1` (cluster schema 6 since M8b.4: each page
  lists its parent pages, the child carries the indexed fallback mesh, and the
  index has its own size and checksum for ranged reads; reference section schema
  2); cooker feature `model-clusters-v6`; builder ABI 7; GPU layout ABI 4.
- Older products are rejected and recooked. A stale or invalid cluster child becomes
  a **visible diagnostic** instead of today's silent fall-back to the indexed path
  (plan finding 4).
- Cooks stay byte-deterministic and independent of thread count; the determinism
  test is extended to the paged child.

## Consequences

- **Disk and resident-everything memory rise** against M8 (about +22% resident with
  streaming off). Streaming is what bounds memory; the pool budget, not the model
  size, sets the cost when it is on.
- **The primitive's full-detail 72-byte stream must not be resident when streaming
  is on**, or memory is not bounded. The indexed path for a clustered primitive then
  draws only coarse levels cut from the DAG (hand-off item 17, planned for M8b.5).
  That work is pulled forward as far as M8b.4 needs it: a clustered primitive keeps
  a small indexed fallback level, not its source mesh.
- **Images change slightly with streaming off**: packed normals and tangents (at
  most 1/255 on a small share of pixels), and per-level attributes change coarse
  level shading on purpose. Both are shown to the owner at gate 3; the second has a
  switch.
- **The shared-stream cluster path is removed** once the paged path matches it;
  there is one cluster format, not two.
- Selection, both rasterizers and the resolve change how they reach a vertex (page
  address plus offset, 40-byte decode). The visibility payload gains the
  cluster-vertices bit (section 4), and the resolve gains one branch on it, which
  the pinned measurement route never takes; its cost is timed at gate 4.

## Alternatives considered

- **Keep the shared vertex stream and page only the cluster records.** Rejected: the
  vertices are 75% of the data and would stay fully resident.
- **72-byte vertices in pages.** Rejected on the numbers: twice the memory and I/O,
  and groups up to 187 KiB.
- **36-byte vertices (uv1 at half precision).** 9% smaller in memory, the same size
  on disk for the scans. Rejected as the default for lightmap precision; it is the
  option to take if memory matters more than a second exact UV set.
- **Share vertices within a group.** Saves 15 to 18% for an index per vertex and
  breaks the direct cluster-to-CLAS mapping.
- **Quantized positions.** Excluded by the lead prompt unless lossless to fp32; the
  vertex codec already gets storage to about a third without touching them.
- **128 KiB pages.** Works for whole groups with the 40-byte vertex but wastes about
  a quarter of each pool slot. **Groups spanning pages** (as Unreal's format allows)
  would fix the fill at the price of a page not being self-contained.
- **zstd or GDeflate for storage.** Each is a new library; not needed while the
  linked codec reaches a third and decodes at several GiB/s.
- **Our own DAG driver instead of a patched `clusterlod.h`.** Kept as the fallback
  if the patch proves awkward.

## Questions put to the owner at gate 2 (all four accepted as recommended)

1. **Vertex size: 40 bytes (recommended) or 36?**
2. **Page size 256 KiB**, twice the range the lead prompt names, for the fill
   reason above. Accept, or hold at 128 KiB?
3. **A project copy of `clusterlod.h` with a marked change** for per-level
   attributes: agreed?
4. **Clustered primitives lose their full-detail indexed mesh when streaming is on**
   (a coarse indexed fallback remains). Agreed as the direction?

## Verification planned

- Cook determinism (two cooks, two thread counts, byte-identical children) and
  cook-time and cache-size numbers for the three scans, Intel Sponza and Lucy.
- Codec round trip is bit-exact on every page (checked in the cook).
- Resident-everything from pages against the M8 cluster path on the 31 dense
  fixtures, within the tolerance agreed at gate 2 for the packed normals; with the
  update switch off, positions bit-identical to M8.
- Frozen sets `m8-vis` and `m8-gb` stay identical (cluster path off on that route).
