/* ==========================================================================
 * cathode/raster.h  -  AArch64 NEON CPU triangle rasterizer.
 * Transform pipeline uses NEON mat4 (~4-7x vs C ref). Barycentric,
 * perspective-correct, z-buffered, Phong-ish shading. Performance scaling
 * and benchmark gates documented in docs/BENCHMARKS.md.
 * ========================================================================== */
#ifndef CATHODE_RASTER_H
#define CATHODE_RASTER_H

#include "cathode/framebuffer.h"
#include "cathode/vec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { Vec3 pos; Vec3 normal; Color3 color; Vec2 uv; } Vertex;
typedef struct { u32 a, b, c; } Tri;

typedef struct {
    Vertex *verts; u32 nverts;
    Tri    *tris;  u32 ntris;
} Mesh;

/* Validate the reported vertex span before dereferencing a face. */
static inline int mesh_triangle_indices_valid(const Mesh *m, Tri t) {
    return t.a < m->nverts && t.b < m->nverts && t.c < m->nverts;
}

/* Optional texture sampler: given perspective-correct UV (any range; wrap or
 * clamp as you like) return a color that MODULATES the interpolated base color.
 * NULL disables texturing (identical output to the untextured path). */
typedef Color3 (*TexFn)(f32 u, f32 v, void *user);

typedef struct {
    Mat4  model, view, proj;
    Vec3  light_dir;      /* normalized, world space */
    Color3 light_color;
    Color3 ambient;
    Vec3  cam_pos;
    f32   specular;       /* specular strength */
    f32   shininess;
    int   wireframe;
    TexFn texfn;          /* optional; NULL = untextured */
    void *tex_user;       /* passed to texfn */
} RasterCtx;

/* Procedural mesh generators return heap meshes or NULL for unrepresentable
 * counts/allocation failure; free successful results with mesh_free. */
Mesh *mesh_cube(f32 size);
Mesh *mesh_sphere(f32 radius, int stacks, int slices);
Mesh *mesh_torus(f32 R, f32 r, int nmaj, int nmin);
Mesh *mesh_icosphere(f32 radius, int subdiv);
/* h points to nx*ny readable samples; dimensions <2, null input or
 * unrepresentable vertex/face counts return NULL without reading samples. */
Mesh *mesh_from_heightfield(const f32 *h, int nx, int ny, f32 scale, f32 zscale);
/* Update an existing canonical row-major heightfield in place. Source
 * samples must not overlap mesh storage. The original buffers, dimensions
 * and triangle indices are retained; 0 rejects malformed topology or input
 * without changing the mesh, 1 means all vertices and normals updated. */
int mesh_update_heightfield(Mesh *m,const f32 *h,int nx,int ny,f32 scale,f32 zscale);
void  mesh_free(Mesh *m);
/* Ignore out-of-range faces while accumulating normals over valid geometry. */
void  mesh_compute_normals(Mesh *m);

/* Draw a mesh into fb using ctx. Invalid face indices are ignored;
 * valid geometry is near-clipped before projection and depth-tested. */
void  raster_mesh(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx);
/* Optional persistent row-worker path. Returns the number of nonempty
 * projected batches dispatched; zero means empty geometry or serial fallback.
 * The caller owns and exclusively submits to the worker pool. Both ctx and m
 * must remain immutable until return. Wireframe and texture callbacks are
 * deliberately serial, as their call order may be observable. */
struct ThreadPool;
u32   raster_mesh_banded(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                          struct ThreadPool *pool);
/* Optional diagnostic counters for the same native workload. These count
 * candidate polygon visits, not covered pixels or elapsed time. */
typedef struct {
    u64 candidate_visits;
    u64 scan_candidate_visits;
    u32 indexed_batches;
    u32 scan_batches;
    u64 vertex_transforms;
    u64 vertex_cache_hits;
    u32 vertex_cache_active;
    u32 parallel_prepare_batches;
    u32 scratch_allocations; /* successful scratch buffer allocations during this dispatch */
    u32 vertex_table_active;
    u64 vertex_table_refs; /* face vertex references served by the dense table */
} RasterBandProfile;
enum { RASTER_BAND_INDEX=1u, RASTER_BAND_VERTEX_CACHE=2u,
       RASTER_BAND_PARALLEL_PREPARE=4u, RASTER_BAND_VERTEX_TABLE=8u };
enum { RASTER_VERTEX_TABLE_LIMIT=16384 };
/* Opt into the bounded face index, vertex cache or parallel face preparation.
 * The dense vertex table (up to RASTER_VERTEX_TABLE_LIMIT) is transformed
 * in parallel then read immutably by face workers. If unavailable, the
 * requested direct-map cache or uncached preparation is used instead.
 * Parallel face preparation runs on batches of at least 128 source faces.
 * options=0 measures the original scan scheduler. Vertex counters are source
 * vertex work, not pixel work; serial fallback reports zero. */
u32 raster_mesh_banded_profiled(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                                 struct ThreadPool *pool, unsigned options,
                                 RasterBandProfile *profile);
/* Optional scratch lifetime owned by the caller. One exclusive dispatch at a
 * time; caches are invalidated each call, no borrowed mesh or context is
 * retained. NULL workspace preserves the one-call allocation path. */
typedef struct RasterWorkspace RasterWorkspace;
RasterWorkspace *raster_workspace_create(void);
void raster_workspace_destroy(RasterWorkspace *workspace);
u32 raster_mesh_banded_workspace(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                                  struct ThreadPool *pool, unsigned options,
                                  RasterWorkspace *workspace, RasterBandProfile *profile);
/* Draw a single triangle in homogeneous clip-space coordinates, near-clipped. */
void  raster_triangle_clip(Framebuffer *fb, Vec4 a, Vec4 b, Vec4 c,
                           Color3 ca, Color3 cb, Color3 cc,
                           Vec3 na, Vec3 nb, Vec3 nc, const RasterCtx *ctx);

#ifdef __cplusplus
}
#endif
#endif /* CATHODE_RASTER_H */
