#pragma once
#include "dr_math.h"

typedef struct dr_vertex {
    dr_v3 P, N;
    dr_v4 Color;
    f32 Metallic, Roughness;
} dr_vertex;

typedef struct dr_mesh {
    dr_vertex *Vertices;
    u32 *Indices;
    u32 VertexCount, IndexCount;
} dr_mesh;
