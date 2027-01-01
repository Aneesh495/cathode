/* ==========================================================================
 * raster.c  -  AArch64 NEON CPU triangle rasterizer.
 *
 *  model -> world -> view -> clip  (MVP via NEON mat4_transform / mat4_mul)
 *  perspective divide -> NDC -> viewport
 *  barycentric edge-function fill, perspective-correct attribute interp,
 *  z-buffer test, Blinn-Phong shading (ambient + diffuse + specular).
 *  Backface culling by screen-space winding. Optional wireframe.
 *
 * Hot path: hand-written NEON mat4 (~4-7x vs portable C reference at -O3).
 * Performance scaling and benchmark gates documented in docs/BENCHMARKS.md.
 * ========================================================================== */
#include "cathode/raster.h"
#include "cathode/simd.h"
#include "threadpool.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* A vertex after MVP transform: clip-space position + world attrs for shading. */
typedef struct {
    Vec4 clip;
    Vec3 world_pos;
    Vec3 world_norm;
    Color3 color;
    Vec2 uv;
} VOut;

static inline Vec3 mat4_point(const Mat4 *m, Vec3 p) {
    /* transform a point (w=1) using NEON, return xyz */
    f32 in[4] = {p.x,p.y,p.z,1.0f}, out[4];
    mat4_transform_neon(out, m->m, in);
    return v3(out[0],out[1],out[2]);
}
static inline Vec4 mat4_point4(const Mat4 *m, Vec3 p) {
    f32 in[4] = {p.x,p.y,p.z,1.0f}, out[4];
    mat4_transform_neon(out, m->m, in);
    return v4(out[0],out[1],out[2],out[3]);
}
static inline Vec3 mat4_dir(const Mat4 *m, Vec3 d) {
    /* transform a direction (w=0); good enough for rigid+uniform-scale models */
    f32 in[4] = {d.x,d.y,d.z,0.0f}, out[4];
    mat4_transform_neon(out, m->m, in);
    return v3(out[0],out[1],out[2]);
}

static void draw_line(Framebuffer *fb, int x0,int y0,int x1,int y1, Color3 c) {
    int dx=abs(x1-x0), sx=x0<x1?1:-1;
    int dy=-abs(y1-y0), sy=y0<y1?1:-1;
    int err=dx+dy;
    for (;;) {
        fb_set(fb, x0, y0, c);
        if (x0==x1 && y0==y1) break;
        int e2=2*err;
        if (e2>=dy){ err+=dy; x0+=sx; }
        if (e2<=dx){ err+=dx; y0+=sy; }
    }
}

static inline f32 edge(f32 ax,f32 ay,f32 bx,f32 by,f32 cx,f32 cy){
    return (cx-ax)*(by-ay) - (cy-ay)*(bx-ax);
}

/* Rasterize one triangle already in screen space with clip.w kept for
 * perspective-correct interpolation. */
static void fill_tri(Framebuffer *fb, VOut A, VOut B, VOut C, const RasterCtx *ctx,
                     i32 y0, i32 y1) {
    /* screen coords (already viewport-mapped in .clip.x/.y; .z = ndc depth,
     * .w = clip w for perspective correction) */
    f32 ax=A.clip.x, ay=A.clip.y, bx=B.clip.x, by=B.clip.y, cx=C.clip.x, cy=C.clip.y;

    f32 area = edge(ax,ay,bx,by,cx,cy);
    if (area == 0.0f) return;
    /* backface cull: keep counter-clockwise (area>0) unless wireframe */
    if (!ctx->wireframe && area < 0.0f) return;
    f32 inv_area = 1.0f/area;

    int minx=(int)floorf(ct_minf(ax,ct_minf(bx,cx)));
    int maxx=(int)ceilf (ct_maxf(ax,ct_maxf(bx,cx)));
    int miny=(int)floorf(ct_minf(ay,ct_minf(by,cy)));
    int maxy=(int)ceilf (ct_maxf(ay,ct_maxf(by,cy)));
    if (minx<0) minx=0; if (miny<0) miny=0;
    if (maxx>fb->w-1) maxx=fb->w-1; if (maxy>fb->h-1) maxy=fb->h-1;
    if (miny<y0) miny=y0; if (maxy>=y1) maxy=y1-1;

    f32 iwa=1.0f/A.clip.w, iwb=1.0f/B.clip.w, iwc=1.0f/C.clip.w;

    for (int y=miny;y<=maxy;++y){
        for (int x=minx;x<=maxx;++x){
            f32 px=x+0.5f, py=y+0.5f;
            f32 w0=edge(bx,by,cx,cy,px,py);
            f32 w1=edge(cx,cy,ax,ay,px,py);
            f32 w2=edge(ax,ay,bx,by,px,py);
            /* inside test (allow either winding when wireframe off already culled) */
            int inside = (area>0) ? (w0>=0&&w1>=0&&w2>=0) : (w0<=0&&w1<=0&&w2<=0);
            if (!inside) continue;
            w0*=inv_area; w1*=inv_area; w2*=inv_area;

            /* perspective-correct interpolation weights */
            f32 iw = w0*iwa + w1*iwb + w2*iwc;
            f32 depth = w0*A.clip.z + w1*B.clip.z + w2*C.clip.z; /* NDC z, linear-ish for test */

            size_t di=(size_t)y*fb->w+x;
            if (depth >= fb->depth[di]) continue;  /* z-test: nearer wins */

            f32 pw0=w0*iwa/iw, pw1=w1*iwb/iw, pw2=w2*iwc/iw;

            Vec3 N = v3_norm(v3(
                pw0*A.world_norm.x+pw1*B.world_norm.x+pw2*C.world_norm.x,
                pw0*A.world_norm.y+pw1*B.world_norm.y+pw2*C.world_norm.y,
                pw0*A.world_norm.z+pw1*B.world_norm.z+pw2*C.world_norm.z));
            Vec3 WP = v3(
                pw0*A.world_pos.x+pw1*B.world_pos.x+pw2*C.world_pos.x,
                pw0*A.world_pos.y+pw1*B.world_pos.y+pw2*C.world_pos.y,
                pw0*A.world_pos.z+pw1*B.world_pos.z+pw2*C.world_pos.z);
            Color3 base = col3(
                pw0*A.color.r+pw1*B.color.r+pw2*C.color.r,
                pw0*A.color.g+pw1*B.color.g+pw2*C.color.g,
                pw0*A.color.b+pw1*B.color.b+pw2*C.color.b);

            /* Optional texture: modulate the base color by a sampled texel at
             * the perspective-correct UV. NULL texfn => unchanged (golden-safe). */
            if (ctx->texfn) {
                f32 u = pw0*A.uv.x + pw1*B.uv.x + pw2*C.uv.x;
                f32 vtex = pw0*A.uv.y + pw1*B.uv.y + pw2*C.uv.y;
                base = col_mul(base, ctx->texfn(u, vtex, ctx->tex_user));
            }

            /* Blinn-Phong */
            Vec3 L = ctx->light_dir;                 /* toward light (normalized) */
            f32 ndl = ct_maxf(0.0f, v3_dot(N,L));
            Vec3 V = v3_norm(v3_sub(ctx->cam_pos, WP));
            Vec3 H = v3_norm(v3_add(L,V));
            f32 ndh = ct_maxf(0.0f, v3_dot(N,H));
            f32 spec = ctx->specular * powf(ndh, ctx->shininess);

            Color3 lit = col_add(
                col_mul(base, col_add(ctx->ambient, col_scale(ctx->light_color, ndl))),
                col_scale(ctx->light_color, spec));

            fb->px[di*3+0]=lit.r; fb->px[di*3+1]=lit.g; fb->px[di*3+2]=lit.b;
            fb->depth[di]=depth;
        }
    }
}

/* Clip while positions and attributes are still homogeneous. Intersections
 * interpolate every vertex attribute before the perspective divide. */
static VOut lerp_vout(VOut a, VOut b, double t) {
    VOut q;
#define LERP(member) q.member = (f32)((1.0-t)*(double)a.member + t*(double)b.member)
    LERP(clip.x); LERP(clip.y); LERP(clip.z); LERP(clip.w);
    LERP(world_pos.x); LERP(world_pos.y); LERP(world_pos.z);
    LERP(world_norm.x); LERP(world_norm.y); LERP(world_norm.z);
    LERP(color.r); LERP(color.g); LERP(color.b);
    LERP(uv.x); LERP(uv.y);
#undef LERP
    return q;
}

typedef enum {
    CLIP_POS_W, CLIP_NEAR, CLIP_FAR, CLIP_LEFT, CLIP_RIGHT, CLIP_BOTTOM, CLIP_TOP
} ClipPlane;

/* Three initial vertices plus at most one per half-space. Explicit bound
 * also guards degenerate floating-point input at polygon boundaries. */
enum { CLIP_CAPACITY = 10 };

static double clip_distance(VOut v, ClipPlane plane) {
    const double w=v.clip.w;
    switch(plane) {
        case CLIP_POS_W: return w - (double)1e-5f;
        case CLIP_NEAR: return w + (double)v.clip.z;
        case CLIP_FAR: return w - (double)v.clip.z;
        case CLIP_LEFT: return w + (double)v.clip.x;
        case CLIP_RIGHT: return w - (double)v.clip.x;
        case CLIP_BOTTOM: return w + (double)v.clip.y;
        case CLIP_TOP: return w - (double)v.clip.y;
    }
    return -1.0;
}

static void snap_clip_boundary(VOut *q, ClipPlane plane) {
    switch(plane) {
        case CLIP_POS_W: q->clip.w=1e-5f; break;
        case CLIP_NEAR: q->clip.z=-q->clip.w; break;
        case CLIP_FAR: q->clip.z=q->clip.w; break;
        case CLIP_LEFT: q->clip.x=-q->clip.w; break;
        case CLIP_RIGHT: q->clip.x=q->clip.w; break;
        case CLIP_BOTTOM: q->clip.y=-q->clip.w; break;
        case CLIP_TOP: q->clip.y=q->clip.w; break;
    }
}

static int clip_plane(const VOut *in, int n, VOut *out, ClipPlane plane) {
    int count=0;
    if (n==0) return 0;
    VOut prev=in[n-1];
    double dp=clip_distance(prev,plane);
    for(int k=0;k<n;++k) {
        VOut cur=in[k];
        double dc=clip_distance(cur,plane);
        if ((dp>=0.0)!=(dc>=0.0)) {
            VOut q=lerp_vout(prev,cur,dp/(dp-dc));
            snap_clip_boundary(&q,plane);
            if(count>=CLIP_CAPACITY) return -1;
            out[count++]=q;
        }
        if(dc>=0.0) {
            if(count>=CLIP_CAPACITY) return -1;
            out[count++]=cur;
        }
        prev=cur; dp=dc;
    }
    return count;
}

/* The renderer is built with -ffast-math, which can fold isfinite()
 * to true. Inspect the IEEE-754 binary32 exponent without floating-point
 * classification, using memcpy to avoid aliasing violations. */
static int finite_clip_scalar(f32 v) {
    _Static_assert(sizeof(f32)==sizeof(u32),"clip coordinates must be binary32");
    u32 bits;
    memcpy(&bits,&v,sizeof(bits));
    return (bits & 0x7f800000u)!=0x7f800000u;
}

static f32 clamp_ndc(f32 v) {
    return ct_maxf(-1.0f,ct_minf(1.0f,v));
}

/* Project once into a caller-owned bounded polygon. Clipping and attribute
 * interpolation are shared by the serial and row-band entry points. */
static int project_polygon(const Framebuffer *fb, const VOut tri[3], VOut out[CLIP_CAPACITY]) {
    VOut scratch[CLIP_CAPACITY];
    VOut *poly=out, *tmp=scratch;
    int n=3;
    for(int k=0;k<3;++k) {
        Vec4 p=tri[k].clip;
        if(!finite_clip_scalar(p.x)||!finite_clip_scalar(p.y)||
           !finite_clip_scalar(p.z)||!finite_clip_scalar(p.w)) return 0;
        poly[k]=tri[k];
    }
    for(int plane=CLIP_POS_W;plane<=CLIP_TOP;++plane) {
        n=clip_plane(poly,n,tmp,(ClipPlane)plane);
        if(n<3) return 0;
        VOut *swap=poly; poly=tmp; tmp=swap;
    }
    for(int k=0;k<n;++k) {
        f32 iw=1.0f/poly[k].clip.w;
        /* Only remove roundoff at homogeneous clip boundaries, not arbitrary
         * offscreen coordinates. Raster and line conversions are now bounded. */
        f32 ndcx=clamp_ndc(poly[k].clip.x*iw);
        f32 ndcy=clamp_ndc(poly[k].clip.y*iw);
        f32 ndcz=clamp_ndc(poly[k].clip.z*iw);
        poly[k].clip.x=(ndcx*0.5f+0.5f)*fb->w;
        poly[k].clip.y=(1.0f-(ndcy*0.5f+0.5f))*fb->h;
        poly[k].clip.z=ndcz;
    }
    if (poly!=out) memcpy(out,poly,(size_t)n*sizeof(*out));
    return n;
}

static void draw_polygon(Framebuffer *fb, const VOut *poly, int n, const RasterCtx *ctx,
                         int wireframe, i32 y0, i32 y1) {
    if(wireframe) {
        Color3 wc=col3(0.2f,1.0f,0.4f);
        for(int k=0;k<n;++k) {
            int j=(k+1)%n;
            draw_line(fb,(int)poly[k].clip.x,(int)poly[k].clip.y,
                      (int)poly[j].clip.x,(int)poly[j].clip.y,wc);
        }
    } else {
        for(int k=1;k+1<n;++k) fill_tri(fb,poly[0],poly[k],poly[k+1],ctx,y0,y1);
    }
}

static void project_and_draw(Framebuffer *fb, const VOut tri[3], const RasterCtx *ctx,
                             int wireframe) {
    VOut poly[CLIP_CAPACITY];
    const int n=project_polygon(fb,tri,poly);
    if(n>=3) draw_polygon(fb,poly,n,ctx,wireframe,0,fb->h);
}

static inline void transform_vertex(const Vertex *v, const RasterCtx *ctx,
                                    const Mat4 *mvp, VOut *out) {
    out->clip=mat4_point4(mvp,v->pos);
    out->world_pos=mat4_point(&ctx->model,v->pos);
    out->world_norm=v3_norm(mat4_dir(&ctx->model,v->normal));
    out->color=v->color;
    out->uv=v->uv;
}

static void transform_face(const Mesh *m, Tri face, const RasterCtx *ctx,
                           const Mat4 *mvp, VOut out[3]) {
    const u32 ids[3]={face.a,face.b,face.c};
    for(int k=0;k<3;++k) transform_vertex(&m->verts[ids[k]],ctx,mvp,&out[k]);
}

enum { VERTEX_CACHE_SLOTS=1024 };
/* Per invocation, exact vertex identity (id+1; zero is empty). The mesh and
 * matrices are immutable for the banded call. A direct-map collision
 * overwrites the entry rather than reusing another vertex's attributes. */
typedef struct {
    u32 keys[VERTEX_CACHE_SLOTS];
    VOut values[VERTEX_CACHE_SLOTS];
} VertexCache;

static u32 transform_face_cached(const Mesh *m, Tri face, const RasterCtx *ctx,
                                 const Mat4 *mvp, VertexCache *cache, VOut out[3]) {
    const u32 ids[3]={face.a,face.b,face.c};
    u32 misses=0;
    for(int k=0;k<3;++k) {
        const u32 id=ids[k], slot=id&(VERTEX_CACHE_SLOTS-1);
        /* The validated index is strictly less than nverts, so id+1
         * cannot wrap: nverts itself is a u32. */
        const u32 key=id+1;
        if(cache->keys[slot]!=key) {
            transform_vertex(&m->verts[id],ctx,mvp,&cache->values[slot]);
            cache->keys[slot]=key;
            ++misses;
        }
        out[k]=cache->values[slot];
    }
    return misses;
}

void raster_mesh(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx) {
    if (!fb || !m || !ctx || !m->verts || !m->tris) return;
    /* precompute MVP and model/normal matrices */
    Mat4 mv = mat4_mul(ctx->view, ctx->model);
    Mat4 mvp = mat4_mul(ctx->proj, mv);


    for (u32 t=0;t<m->ntris;++t){
        Tri face=m->tris[t];
        if (!mesh_triangle_indices_valid(m,face)) continue;
        VOut O[3];
        transform_face(m,face,ctx,&mvp,O);
        project_and_draw(fb,O,ctx,ctx->wireframe);
    }
}


/* Bounded source-face batches retain original order per output row. Each
 * worker writes only its band's RGB/depth, so no lock or atomic pixel is
 * needed and equal-depth first-wins ordering is identical to serial. */
enum { RASTER_FACE_BATCH=1024, RASTER_BIN_LIMIT=128, RASTER_REF_LIMIT=8192 };
typedef struct {
    VOut vertices[CLIP_CAPACITY];
    int n;
    i32 miny,maxy;
} ProjectedFace;

struct RasterWorkspace {
    ProjectedFace *faces;
    u32 face_capacity;
    VertexCache *cache;
    VOut *table;
    u32 table_capacity;
};

RasterWorkspace *raster_workspace_create(void) {
    return calloc(1,sizeof(RasterWorkspace));
}

void raster_workspace_destroy(RasterWorkspace *workspace) {
    if(!workspace)return;
    free(workspace->table);
    free(workspace->cache);
    free(workspace->faces);
    free(workspace);
}

/* Prepare one face into its own source-order slot. Negative n denotes an
 * invalid index; zero denotes a valid face completely clipped away. */
static u32 prepare_face(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                        const Mat4 *mvp, Tri face, VertexCache *cache,
                        const VOut *table, ProjectedFace *out) {
    if(!mesh_triangle_indices_valid(m,face)) { out->n=-1; return 0; }
    VOut tri[3];
    u32 transformed=3;
    if(table) {
        tri[0]=table[face.a]; tri[1]=table[face.b]; tri[2]=table[face.c];
        transformed=0;
    } else if(cache) transformed=transform_face_cached(m,face,ctx,mvp,cache,tri);
    else transform_face(m,face,ctx,mvp,tri);
    const int n=project_polygon(fb,tri,out->vertices);
    out->n=n;
    if(n>=3) {
        f32 lo=out->vertices[0].clip.y, hi=lo;
        for(int k=1;k<n;++k) {
            lo=ct_minf(lo,out->vertices[k].clip.y);
            hi=ct_maxf(hi,out->vertices[k].clip.y);
        }
        out->miny=(i32)floorf(lo); out->maxy=(i32)ceilf(hi);
    }
    return transformed;
}

typedef struct {
    Framebuffer *fb;
    const Mesh *mesh;
    const RasterCtx *ctx;
    const Mat4 *mvp;
    u32 start;
    ProjectedFace *faces;
    const VOut *table;
} PrepareJob;

typedef struct {
    const Mesh *mesh;
    const RasterCtx *ctx;
    const Mat4 *mvp;
    VOut *table;
} TransformJob;

/* Disjoint ranges own all outputs. The pool joins before any face reads
 * the table, and it is not rewritten until the next exclusive dispatch. */
static void transform_range(void *user, i32 first, i32 last) {
    const TransformJob *job=user;
    for(i32 j=first;j<last;++j)
        transform_vertex(&job->mesh->verts[j],job->ctx,job->mvp,&job->table[j]);
}

/* Workers write disjoint source-index slots. The framebuffer is read only
 * for its dimensions; no rendering and no shared cache are involved. */
static void prepare_range(void *user, i32 first, i32 last) {
    const PrepareJob *job=user;
    for(i32 j=first;j<last;++j)
        prepare_face(job->fb,job->mesh,job->ctx,job->mvp,
                     job->mesh->tris[job->start+(u32)j],NULL,job->table,&job->faces[j]);
}

/* Compact CSR index of face IDs in original primitive order. Storage is
 * bounded independently of framebuffer height and mesh size. */
typedef struct {
    u32 offsets[RASTER_BIN_LIMIT+1];
    u16 refs[RASTER_REF_LIMIT];
} BandIndex;

typedef struct {
    Framebuffer *fb;
    const RasterCtx *ctx;
    const ProjectedFace *faces;
    u32 count;
    const BandIndex *index;
    i32 band_height;
} BandJob;

static int face_band_span(const ProjectedFace *face, i32 height, i32 band_height,
                          i32 *first, i32 *last) {
    i32 lo=face->miny<0?0:face->miny;
    i32 hi=face->maxy>=height?height-1:face->maxy;
    if(lo>hi) return 0;
    *first=lo/band_height; *last=hi/band_height;
    return 1;
}

static int build_band_index(BandIndex *index, const ProjectedFace *faces, u32 count,
                            i32 height, i32 band_height, i32 band_count) {
    if(band_count>RASTER_BIN_LIMIT || band_count<=1) return 0;
    u32 cursors[RASTER_BIN_LIMIT]={0};
    /* Cache the two band endpoints so the scatter pass does not repeat
     * integer divisions for every clipped face. 128 is the empty sentinel. */
    u8 first_band[RASTER_FACE_BATCH], last_band[RASTER_FACE_BATCH];
    u32 total=0;
    for(u32 f=0;f<count;++f) {
        i32 first,last;
        if(!face_band_span(&faces[f],height,band_height,&first,&last)) {
            first_band[f]=RASTER_BIN_LIMIT;
            continue;
        }
        first_band[f]=(u8)first; last_band[f]=(u8)last;
        u32 span=(u32)(last-first+1);
        if(span>RASTER_REF_LIMIT-total) return 0;
        total+=span;
        for(i32 b=first;b<=last;++b) ++cursors[b];
    }
    /* The high-overlap case does not benefit enough to repay indexing. */
    if((u64)total*4 >= (u64)count*(u32)band_count*3) return 0;
    index->offsets[0]=0;
    for(i32 b=0;b<band_count;++b) {
        index->offsets[b+1]=index->offsets[b]+cursors[b];
        cursors[b]=index->offsets[b];
    }
    for(u32 f=0;f<count;++f) {
        if(first_band[f]==RASTER_BIN_LIMIT) continue;
        for(u32 b=first_band[f];b<=last_band[f];++b) index->refs[cursors[b]++]=(u16)f;
    }
    return 1;
}

static void draw_band(void *user, i32 y0, i32 y1) {
    const BandJob *job=user;
    if(job->index) {
        i32 b=y0/job->band_height;
        u32 end=job->index->offsets[b+1];
        for(u32 i=job->index->offsets[b];i<end;++i) {
            const ProjectedFace *f=&job->faces[job->index->refs[i]];
            draw_polygon(job->fb,f->vertices,f->n,job->ctx,0,y0,y1);
        }
        return;
    }
    for(u32 i=0;i<job->count;++i) {
        const ProjectedFace *f=&job->faces[i];
        if(f->maxy<y0 || f->miny>=y1) continue;
        draw_polygon(job->fb,f->vertices,f->n,job->ctx,0,y0,y1);
    }
}

u32 raster_mesh_banded_workspace(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                                  ThreadPool *pool, unsigned options,
                                  RasterWorkspace *workspace, RasterBandProfile *profile) {
    if(profile) memset(profile,0,sizeof(*profile));
    if (!fb || !m || !ctx || !m->verts || !m->tris || !m->ntris ||
        fb->w<=0 || fb->h<=0) return 0;
    /* Wireframe lines cross row boundaries, and texture callbacks may
     * depend on traversal order or mutate caller state. Keep both serial. */
    if (!pool || tp_threads(pool)<=1 || ctx->wireframe || ctx->texfn) {
        raster_mesh(fb,m,ctx);
        return 0;
    }
    const u32 cap=m->ntris<RASTER_FACE_BATCH?m->ntris:RASTER_FACE_BATCH;
    ProjectedFace *faces=NULL;
    if(workspace && workspace->face_capacity>=cap) {
        faces=workspace->faces;
    } else {
        /* The capacity is bounded by RASTER_FACE_BATCH, independent of mesh
         * and viewport size. Failed growth retains old workspace ownership. */
        faces=realloc(workspace?workspace->faces:NULL,(size_t)cap*sizeof(*faces));
        if(!faces) { raster_mesh(fb,m,ctx); return 0; }
        if(workspace){workspace->faces=faces;workspace->face_capacity=cap;}
        if(profile) ++profile->scratch_allocations;
    }
    const i32 band_height=tp_band_height(pool,fb->h);
    const i32 band_count=fb->h/band_height+(fb->h%band_height!=0);
    BandIndex index;
    VertexCache *cache=NULL;
    VOut *table=NULL;
    Mat4 mvp=mat4_mul(ctx->proj,mat4_mul(ctx->view,ctx->model));
    /* Dense preparation is strictly bounded even for sparse/malformed
     * face lists. Transform each reported vertex at most once; skip the
     * table when it would exceed the maximum possible face references. */
    if((options&RASTER_BAND_VERTEX_TABLE) && m->nverts &&
       m->nverts<=RASTER_VERTEX_TABLE_LIMIT && (u64)m->nverts<=(u64)m->ntris*3) {
        if(workspace && workspace->table_capacity>=m->nverts) table=workspace->table;
        else {
            table=realloc(workspace?workspace->table:NULL,(size_t)m->nverts*sizeof(*table));
            if(table) {
                if(workspace){workspace->table=table;workspace->table_capacity=m->nverts;}
                if(profile)++profile->scratch_allocations;
            }
        }
        if(table) {
            TransformJob transform={m,ctx,&mvp,table};
            tp_run_bands(pool,(i32)m->nverts,transform_range,&transform);
            if(profile){profile->vertex_table_active=1;profile->vertex_transforms=m->nverts;}
        }
    }
    if(!table && (options&RASTER_BAND_VERTEX_CACHE)) {
        cache=workspace?workspace->cache:NULL;
        if(!cache) {
            cache=malloc(sizeof(*cache));
            if(cache) {
                if(workspace)workspace->cache=cache;
                if(profile)++profile->scratch_allocations;
            }
        }
        if(cache) {
            /* Scratch lifetime may span frames, but vertex identity does
             * not. Invalidate all slots before using new mesh/matrices. */
            memset(cache->keys,0,sizeof(cache->keys));
            if(profile)profile->vertex_cache_active=1;
        }
    }
    u32 dispatched=0;
    for(u32 start=0;start<m->ntris;) {
        const u32 remain=m->ntris-start;
        const u32 chunk=remain<cap?remain:cap;
        u32 count=0;
        if((options&(RASTER_BAND_PARALLEL_PREPARE|RASTER_BAND_VERTEX_TABLE)) && !cache && chunk>=128) {
            PrepareJob prep={fb,m,ctx,&mvp,start,faces,table};
            tp_run_bands(pool,(i32)chunk,prepare_range,&prep);
            if(profile) ++profile->parallel_prepare_batches;
            /* Stable compaction after join; no worker completion order can
             * change depth ties or emission order, even across batches. */
            for(u32 j=0;j<chunk;++j) {
                if(profile && faces[j].n>=0) {
                    if(table)profile->vertex_table_refs+=3;
                    else profile->vertex_transforms+=3;
                }
                if(faces[j].n<3) continue;
                if(count!=j) memcpy(&faces[count],&faces[j],sizeof(faces[j]));
                ++count;
            }
        } else {
            for(u32 j=0;j<chunk;++j) {
                ProjectedFace *out=&faces[count];
                u32 transformed=prepare_face(fb,m,ctx,&mvp,m->tris[start+j],cache,table,out);
                if(profile && out->n>=0) {
                    if(table)profile->vertex_table_refs+=3;
                    else {
                        profile->vertex_transforms+=transformed;
                        profile->vertex_cache_hits+=3-transformed;
                    }
                }
                if(out->n>=3) ++count;
            }
        }
        if(count) {
            int indexed=(options&RASTER_BAND_INDEX) && fb->h>=32 &&
                build_band_index(&index,faces,count,fb->h,band_height,band_count);
            BandJob job={fb,ctx,faces,count,indexed?&index:NULL,band_height};
            if(profile) {
                u64 scans=(u64)count*(u32)band_count;
                profile->scan_candidate_visits+=scans;
                if(indexed) {
                    ++profile->indexed_batches;
                    profile->candidate_visits+=index.offsets[band_count];
                } else {
                    ++profile->scan_batches;
                    profile->candidate_visits+=scans;
                }
            }
            /* Join before reusing either index or face buffer. This preserves
             * equal-depth first-wins order across both bins and batches. */
            tp_run_bands(pool,fb->h,draw_band,&job);
            ++dispatched;
        }
        start+=chunk;
    }
    if(!workspace){ free(table); free(cache); free(faces); }
    return dispatched;
}

u32 raster_mesh_banded_profiled(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                                 ThreadPool *pool, unsigned options, RasterBandProfile *profile) {
    return raster_mesh_banded_workspace(fb,m,ctx,pool,options,NULL,profile);
}

u32 raster_mesh_banded(Framebuffer *fb, const Mesh *m, const RasterCtx *ctx,
                       ThreadPool *pool) {
    /* Keep the established scan schedule until a matched workload shows a
     * repeatable wall-clock benefit, not merely fewer candidate visits. */
    return raster_mesh_banded_profiled(fb,m,ctx,pool,0,NULL);
}

/* Draw a triangle given clip-space coords directly (used by tests). */
void raster_triangle_clip(Framebuffer *fb, Vec4 a, Vec4 b, Vec4 c,
                          Color3 ca, Color3 cb, Color3 cc,
                          Vec3 na, Vec3 nb, Vec3 nc, const RasterCtx *ctx) {
    VOut O[3];
    Vec4 cl[3]={a,b,c}; Color3 co[3]={ca,cb,cc}; Vec3 nn[3]={na,nb,nc};
    for (int k=0;k<3;++k){
        O[k].clip=cl[k];
        O[k].world_pos=v3(cl[k].x,cl[k].y,cl[k].z);
        O[k].world_norm=nn[k];
        O[k].color=co[k];
        O[k].uv=(Vec2){0,0};
    }
    project_and_draw(fb,O,ctx,0);
}
