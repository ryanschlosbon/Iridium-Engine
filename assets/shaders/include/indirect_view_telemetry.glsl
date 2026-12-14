// M7.12: device-side LOD telemetry of the shadow and probe compaction views.
//
// Each emitted command adds its triangle count and whether it draws below its
// base geometry (a reduced LOD) to three words after the view's count bins:
//   counts.values[telemetryBase + 0] triangles, low 32 bits
//   counts.values[telemetryBase + 1] triangles, high 32 bits (carry)
//   counts.values[telemetryBase + 2] commands below the base geometry
// The CPU reads these three words instead of every command (the command
// buffer is write-combined host memory that the CPU reads slowly). Sums are
// reduced per subgroup first so a view costs one atomic per subgroup.
//
// Requires GL_KHR_shader_subgroup_arithmetic and GL_KHR_shader_subgroup_basic,
// and a `counts` buffer with a `uint values[]` member.

void recordIndirectViewTelemetry(uint telemetryBase, uint triangles,
        uint reducedCommand) {
    uint subgroupTriangles = subgroupAdd(triangles);
    uint subgroupReduced = subgroupAdd(reducedCommand);
    if (subgroupElect()) {
        uint previous = atomicAdd(counts.values[telemetryBase],
            subgroupTriangles);
        if (previous + subgroupTriangles < previous)
            atomicAdd(counts.values[telemetryBase + 1u], 1u);
        if (subgroupReduced != 0u)
            atomicAdd(counts.values[telemetryBase + 2u], subgroupReduced);
    }
}
