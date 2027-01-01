/* test_raster.c  -  rasterizer + mesh generators, headless. */
#include "cathode/raster.h"
#include "cathode/framebuffer.h"
#include "cathode/vec.h"
#include "threadpool.h"
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

static int failures=0, checks=0;
static void ok(const char*n,int c){ checks++; if(c) printf("  ok   %s\n",n); else {printf("  FAIL %s\n",n);failures++;} }

static int count_nonblack(Framebuffer*fb){ int n=0; for(int i=0;i<fb->w*fb->h;++i){ if(fb->px[i*3]+fb->px[i*3+1]+fb->px[i*3+2]>1e-4f) n++; } return n; }
static int depth_written(Framebuffer*fb){ int n=0; for(int i=0;i<fb->w*fb->h;++i) if(fb->depth[i]<1e29f) n++; return n; }


static Color3 counted_tex(f32 u, f32 v, void *user) {
    int *count=user; ++*count;
    return col3(0.5f+0.0f*u,0.7f+0.0f*v,1.0f);
}

static void test_mesh_bands(const RasterCtx *camera) {
    enum { NW=65, NH=49, N=1300 };
    Vertex verts[12]={0};
    Vec3 positions[3]={v3(-1,-1,0),v3(1,-1,0),v3(0,1,0)};
    for (int k=0;k<9;++k) {
        verts[k].pos=positions[k%3];
        verts[k].normal=v3(0,0,1);
        verts[k].color=k<3?col3(1,0,0):(k<6?col3(0,0,1):col3(0,1,0));
    }
    /* Third face has non-unit clip w and crosses a side/near plane. */
    verts[6].pos=v3(-7,-1,0);
    verts[7].pos=v3(0.8f,-0.5f,3.95f);
    verts[8].pos=v3(0.1f,1.2f,0);
    /* A valid face completely outside the frustum must occupy a dead slot. */
    for(int k=9;k<12;++k) {
        verts[k]=verts[k-9];
        verts[k].pos.x+=1000;
    }
    Tri *faces=malloc(N*sizeof(*faces));
    Framebuffer *serial=fb_create(NW,NH),*parallel=fb_create(NW,NH);
    ok("band fixture allocated",faces && serial && parallel);
    if(!faces||!serial||!parallel) {free(faces);fb_destroy(serial);fb_destroy(parallel);return;}
    for (int k=0;k<N;++k) {
        if(k==0) faces[k]=(Tri){0,1,2};
        else if(k%11==0) faces[k]=(Tri){6,7,8};
        else if(k%23==0) faces[k]=(Tri){0,1,99};
        else if(k%17==0) faces[k]=(Tri){9,10,11};
        else faces[k]=(Tri){3,4,5};
    }
    Mesh m={verts,12,faces,N};
    RasterCtx ctx=*camera;
    ctx.model=mat4_identity();
    ctx.view=mat4_look_at(v3(0,0,4),v3(0,0,0),v3(0,1,0));
    ctx.proj=mat4_perspective(60*CT_DEG2RAD,(f32)NW/NH,0.1f,100.0f);
    ctx.ambient=col3(1,1,1); ctx.light_color=col3(0,0,0); ctx.specular=0;
    const size_t count=(size_t)NW*NH;
    const int workers[3]={1,2,4};
    for(int k=0;k<3;++k) {
        ThreadPool *pool=tp_create(workers[k]);
        ok("requested raster workers created",pool && tp_threads(pool)==workers[k]);
        for(int mode=0;mode<3;++mode) {
            int serial_samples=0, parallel_samples=0;
            ctx.wireframe=mode==1;ctx.texfn=mode==2?counted_tex:NULL;
            ctx.tex_user=&serial_samples;
            fb_clear(serial,col3(0,0,0));fb_clear_depth(serial,1e30f);
            raster_mesh(serial,&m,&ctx);
            ctx.tex_user=&parallel_samples;
            fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
            RasterBandProfile profile;
            u32 batches=raster_mesh_banded_profiled(parallel,&m,&ctx,pool,RASTER_BAND_VERTEX_CACHE,&profile);
            ok("banded mesh color/depth exactly matches serial",
               !memcmp(serial->px,parallel->px,count*3*sizeof(f32)) &&
               !memcmp(serial->depth,parallel->depth,count*sizeof(f32)));
            ok("banded mesh dispatch or ordered serial fallback as specified",
               mode==0 && workers[k]>1 ? batches>=2 && depth_written(serial)>0 : batches==0);
            if(mode!=0 || workers[k]==1) ok("serial fallback leaves vertex cache inactive",
                                               profile.vertex_cache_active==0 && profile.vertex_transforms==0);
            if(mode==2) ok("mutable texture callback preserves serial call count",
                           serial_samples>0 && serial_samples==parallel_samples);
            unsigned opts=RASTER_BAND_PARALLEL_PREPARE|RASTER_BAND_INDEX;
            parallel_samples=0;
            fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
            RasterBandProfile prep;
            u32 prepared=raster_mesh_banded_profiled(parallel,&m,&ctx,pool,opts,&prep);
            ok("parallel face preparation preserves full RGB/depth and source batches",
               prepared==batches &&
               !memcmp(serial->px,parallel->px,count*3*sizeof(f32)) &&
               !memcmp(serial->depth,parallel->depth,count*sizeof(f32)));
            fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
            parallel_samples=0;
            ctx.tex_user=&parallel_samples;
            RasterBandProfile dense;
            u32 dense_batches=raster_mesh_banded_profiled(parallel,&m,&ctx,pool,opts|RASTER_BAND_VERTEX_TABLE,&dense);
            ok("dense table preserves exact RGB/depth and observable callback order",
               dense_batches==batches && !memcmp(serial->px,parallel->px,count*3*sizeof(f32)) &&
               !memcmp(serial->depth,parallel->depth,count*sizeof(f32)) &&
               (mode!=2 || serial_samples==parallel_samples));
            if(mode==0 && workers[k]>1) {
                u64 valid=0;
                for(int i=0;i<N;++i)valid+=mesh_triangle_indices_valid(&m,faces[i]);
                ok("dense table transforms all twelve vertices once and reads valid face indices",
                   dense.vertex_table_active && dense.vertex_transforms==12 && dense.vertex_table_refs==3*valid &&
                   !dense.vertex_cache_active && !dense.vertex_cache_hits && dense.parallel_prepare_batches==2);
                ok("parallel face work preserves valid, clipped and invalid slots",
                   prep.parallel_prepare_batches==2 && prep.vertex_transforms==3*valid &&
                   prep.vertex_cache_hits==0 && prep.vertex_cache_active==0);
                fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
                raster_mesh_banded_profiled(parallel,&m,&ctx,pool,
                    opts|RASTER_BAND_VERTEX_CACHE,&prep);
                ok("shared cache takes precedence without losing output",
                   prep.vertex_cache_active && prep.parallel_prepare_batches==0 &&
                   !memcmp(serial->px,parallel->px,count*3*sizeof(f32)) &&
                   !memcmp(serial->depth,parallel->depth,count*sizeof(f32)));
            } else {
                ok("dense table disabled for serial fallback",!dense.vertex_table_active && !dense.vertex_table_refs && !dense.vertex_transforms);
                ok("serial preparation fallback preserves observable ordering",
                   prep.parallel_prepare_batches==0 && prep.vertex_transforms==0 &&
                   (mode!=2 || serial_samples==parallel_samples));
            }
        }
        ctx.wireframe=0;ctx.texfn=NULL;
        /* The scheduling threshold is deliberate, not a semantic boundary. */
        Mesh short_mesh=m;short_mesh.ntris=127;
        fb_clear(serial,col3(0,0,0));fb_clear_depth(serial,1e30f);
        fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
        raster_mesh(serial,&short_mesh,&ctx);
        RasterBandProfile tiny;
        raster_mesh_banded_profiled(parallel,&short_mesh,&ctx,pool,RASTER_BAND_PARALLEL_PREPARE,&tiny);
        ok("small preparation stays serial with exact output",
           tiny.parallel_prepare_batches==0 &&
           !memcmp(serial->px,parallel->px,count*3*sizeof(f32)) &&
           !memcmp(serial->depth,parallel->depth,count*sizeof(f32)));
        Tri outside={9,10,11};
        Tri culled[256];
        for(int i=0;i<256;++i)culled[i]=outside;
        Mesh empty=m;empty.tris=culled;empty.ntris=256;
        fb_clear(parallel,col3(0,0,0));fb_clear_depth(parallel,1e30f);
        u32 empty_draw=raster_mesh_banded_profiled(parallel,&empty,&ctx,pool,RASTER_BAND_PARALLEL_PREPARE,&tiny);
        ok("fully clipped batches prepare but do not dispatch raster work",
           empty_draw==0 && depth_written(parallel)==0 &&
           (workers[k]==1 ? tiny.parallel_prepare_batches==0 :
                tiny.parallel_prepare_batches==1 && tiny.vertex_transforms==768));
        tp_destroy(pool);
    }
    free(faces);fb_destroy(serial);fb_destroy(parallel);
}


static void test_band_index(void) {
    enum { N=1300 };
    Vertex verts[9]={0};
    const Vec3 pos[9]={
        {-.8f,.72f,0},{-.2f,.72f,0},{-.5f,.96f,0},
        {.2f,-.86f,0},{.8f,-.86f,0},{.5f,-.55f,0},
        {-1,-1,0},{1,-1,0},{0,1,0}
    };
    for(int k=0;k<9;++k) {
        verts[k].pos=pos[k];verts[k].normal=v3(0,0,1);
        verts[k].color=k<3?col3(1,0,0):col3(0,1,0);
    }
    Tri *faces=malloc((size_t)N*sizeof(*faces));
    ok("band index fixture allocated",faces!=NULL);
    if(!faces)return;
    Mesh mesh={verts,9,faces,N};
    RasterCtx ctx={0};
    ctx.model=ctx.view=ctx.proj=mat4_identity();
    ctx.ambient=col3(1,1,1);ctx.light_dir=v3(0,0,1);
    ctx.cam_pos=v3(0,0,4);ctx.shininess=1;
    const i32 workers[]={1,2,4};
    for(int mode=0;mode<3;++mode) {
        i32 w=mode==2?9:65,h=mode==2?7:97;
        Framebuffer *serial=fb_create(w,h),*scan=fb_create(w,h),*indexed=fb_create(w,h);
        ok("band index frames allocated",serial&&scan&&indexed);
        if(!serial||!scan||!indexed) {fb_destroy(serial);fb_destroy(scan);fb_destroy(indexed);break;}
        for(int k=0;k<N;++k) {
            if(k%31==0)faces[k]=(Tri){0,1,99};
            else if(mode==0)faces[k]=k%2?(Tri){0,1,2}:(Tri){3,4,5};
            else faces[k]=(Tri){6,7,8};
        }
        fb_clear(serial,col3(0,0,0));fb_clear_depth(serial,1e30f);
        raster_mesh(serial,&mesh,&ctx);
        ok("band index fixture writes visible depth",depth_written(serial)>0);
        size_t count=(size_t)w*h;
        for(int k=0;k<3;++k) {
            ThreadPool *pool=tp_create(workers[k]);
            ok("band index worker pool allocated",pool&&tp_threads(pool)==workers[k]);
            RasterBandProfile base, fast;
            fb_clear(scan,col3(0,0,0));fb_clear_depth(scan,1e30f);
            fb_clear(indexed,col3(0,0,0));fb_clear_depth(indexed,1e30f);
            u32 sb=raster_mesh_banded_profiled(scan,&mesh,&ctx,pool,0,&base);
            u32 ib=raster_mesh_banded_profiled(indexed,&mesh,&ctx,pool,1,&fast);
            ok("indexed and scan schedulers exactly match serial",
                !memcmp(serial->px,scan->px,count*3*sizeof(f32)) &&
                !memcmp(serial->depth,scan->depth,count*sizeof(f32)) &&
                !memcmp(serial->px,indexed->px,count*3*sizeof(f32)) &&
                !memcmp(serial->depth,indexed->depth,count*sizeof(f32)));
            ok("same source batches in both schedules",sb==ib);
            if(k==0) {
                ok("one worker remains serial",sb==0&&fast.indexed_batches==0&&fast.candidate_visits==0);
            } else if(mode==0) {
                printf("  sparse visits (%d workers): scan %llu, indexed %llu\n",workers[k],
                       (unsigned long long)base.candidate_visits,(unsigned long long)fast.candidate_visits);
                ok("sparse batches reduce candidate visits",
                   fast.indexed_batches==ib && ib>=2 && fast.scan_batches==0 &&
                   fast.scan_candidate_visits==base.candidate_visits &&
                   fast.candidate_visits*4<base.candidate_visits*3);
            } else {
                ok("dense or low-resolution batches use bounded scan fallback",
                   fast.indexed_batches==0 && fast.scan_batches==ib &&
                   fast.candidate_visits==base.candidate_visits);
            }
            tp_destroy(pool);
        }
        fb_destroy(serial);fb_destroy(scan);fb_destroy(indexed);
    }
    free(faces);
}


static void test_vertex_cache(void) {
    enum { N=1300, W=65, H=49, COLLIDE=1024 };
    Tri *tri=malloc((size_t)N*sizeof(*tri));
    Vertex *vertices=calloc((size_t)3*N,sizeof(*vertices));
    Framebuffer *serial=fb_create(W,H), *scan=fb_create(W,H), *cached=fb_create(W,H);
    ok("vertex cache fixtures allocated",tri && vertices && serial && scan && cached);
    if(!tri||!vertices||!serial||!scan||!cached) {
        free(tri);free(vertices);fb_destroy(serial);fb_destroy(scan);fb_destroy(cached);return;
    }
    RasterCtx ctx={0};
    ctx.model=ctx.view=ctx.proj=mat4_identity();
    ctx.ambient=col3(1,1,1);ctx.light_dir=v3(0,0,1);
    ctx.cam_pos=v3(0,0,4);ctx.shininess=1;
    const size_t pixels=(size_t)W*H;
    const int workers[]={1,2,4};
    for(int mode=0;mode<3;++mode) {
        /* Three shared vertex sets: high reuse, deliberate slot collisions,
         * and unique indices (same geometry but no reusable vertex identity). */
        for(int i=0;i<N;++i) {
            u32 base=mode==0?(u32)((i%2)*3):mode==1?(u32)((i%2)*COLLIDE):(u32)i*3;
            const f32 shift=(i%2)?0.35f:-0.35f;
            Vec3 pos[3]={v3(shift-.2f,-.2f,0),v3(shift+.2f,-.2f,0),v3(shift,.2f,0)};
            for(int j=0;j<3;++j) {
                vertices[base+j].pos=pos[j];
                vertices[base+j].normal=v3(0,0,1);
                vertices[base+j].color=i%2?col3(0,1,0):col3(1,0,0);
            }
            tri[i]=(Tri){base,base+1,base+2};
        }
        Mesh mesh={vertices,(u32)3*N,tri,N};
        for(int frame=0;frame<2;++frame) {
            /* A second call with a different matrix cannot reuse a previous
             * invocation's transformed vertices. */
            ctx.model=mat4_translate(v3(0,frame*.15f,0));
            fb_clear(serial,col3(0,0,0));fb_clear_depth(serial,1e30f);
            raster_mesh(serial,&mesh,&ctx);
            ok("vertex cache control writes visible depth",depth_written(serial)>0);
            for(int k=0;k<3;++k) {
                ThreadPool *pool=tp_create(workers[k]);
                ok("vertex cache pool allocated",pool&&tp_threads(pool)==workers[k]);
                RasterBandProfile base,fast;
                fb_clear(scan,col3(0,0,0));fb_clear_depth(scan,1e30f);
                fb_clear(cached,col3(0,0,0));fb_clear_depth(cached,1e30f);
                u32 a=raster_mesh_banded_profiled(scan,&mesh,&ctx,pool,0,&base);
                u32 b=raster_mesh_banded_profiled(cached,&mesh,&ctx,pool,RASTER_BAND_VERTEX_CACHE,&fast);
                ok("cached and original transforms exactly match serial",
                   !memcmp(serial->px,scan->px,pixels*3*sizeof(f32)) &&
                   !memcmp(serial->depth,scan->depth,pixels*sizeof(f32)) &&
                   !memcmp(serial->px,cached->px,pixels*3*sizeof(f32)) &&
                   !memcmp(serial->depth,cached->depth,pixels*sizeof(f32)));
                ok("vertex caching preserves dispatch and scan visits",
                    a==b && base.candidate_visits==fast.candidate_visits);
                if(k==0) ok("one worker remains serial",a==0&&fast.vertex_cache_active==0);
                else {
                    u64 expected=(mode==0)?6:(u64)3*N;
                    printf("  vertex mode %d frame %d workers %d: %llu transforms, %llu hits\n",
                           mode,frame,workers[k],(unsigned long long)fast.vertex_transforms,
                           (unsigned long long)fast.vertex_cache_hits);
                    ok("exact cache miss/hit counts on reused, colliding and unique indices",
                       fast.vertex_cache_active && base.vertex_transforms==(u64)3*N &&
                       base.vertex_cache_hits==0 && fast.vertex_transforms==expected &&
                       fast.vertex_cache_hits==(u64)3*N-expected);
                }
                tp_destroy(pool);
            }
        }
    }
    free(tri);free(vertices);fb_destroy(serial);fb_destroy(scan);fb_destroy(cached);
}

static void test_heightfield_reuse(void) {
    const f32 first[6]={-.1f,.2f,.3f,.4f,.5f,.6f};
    const f32 next[6]={.8f,-.5f,.1f,.2f,-.2f,1.0f};
    Mesh *m=mesh_from_heightfield(first,3,2,3,1);
    Mesh *fresh=mesh_from_heightfield(next,3,2,5,2);
    ok("fixed-topology fixture allocated",m&&fresh);
    if(!m||!fresh){mesh_free(m);mesh_free(fresh);return;}
    Vertex *vertices=m->verts;Tri *indices=m->tris;
    Tri saved[4];memcpy(saved,indices,sizeof(saved));
    ok("heightfield reuse updates exact geometry and normals in existing buffers",
       mesh_update_heightfield(m,next,3,2,5,2)&&m->verts==vertices&&m->tris==indices&&
       !memcmp(m->verts,fresh->verts,6*sizeof(Vertex))&&!memcmp(saved,indices,sizeof(saved)));
    Vertex preserved[6];memcpy(preserved,m->verts,sizeof(preserved));
    ok("transposed dimensions reject despite equal vertex and face counts",
       !mesh_update_heightfield(m,first,2,3,3,1)&&!memcmp(preserved,m->verts,sizeof(preserved))&&
       !memcmp(saved,indices,sizeof(saved)));
    indices[1].a=99;
    ok("noncanonical triangle rejects without changing attributes or indices",
       !mesh_update_heightfield(m,first,3,2,3,1)&&indices[1].a==99&&
       !memcmp(preserved,m->verts,sizeof(preserved)));
    memcpy(indices,saved,sizeof(saved));
    ok("invalid input rejects without touching previous frame",
       !mesh_update_heightfield(m,NULL,3,2,3,1)&&!mesh_update_heightfield(m,next,1,2,3,1)&&
       !memcmp(preserved,m->verts,sizeof(preserved)));
    Mesh *restored=mesh_from_heightfield(first,3,2,3,1);
    ok("repeated update restores exact original attributes",
       restored&&mesh_update_heightfield(m,first,3,2,3,1)&&m->verts==vertices&&m->tris==indices&&
       !memcmp(m->verts,restored->verts,6*sizeof(Vertex)));
    mesh_free(restored);mesh_free(fresh);mesh_free(m);
}


static void test_dense_table_bounds(const RasterCtx *camera) {
    const u32 max=RASTER_VERTEX_TABLE_LIMIT, nf=(max+3)/3;
    Vertex *v=calloc((size_t)max+1,sizeof(*v));
    Tri *f=calloc(nf,sizeof(*f));
    Framebuffer *a=fb_create(17,15),*b=fb_create(17,15);
    ThreadPool *pool=tp_create(4);
    RasterWorkspace *workspace=raster_workspace_create();
    ok("dense table boundary fixture allocated",v&&f&&a&&b&&pool&&workspace);
    if(!v||!f||!a||!b||!pool||!workspace)goto done;
    for(u32 j=0;j<max+1;++j){
        v[j].pos=v3(0,0,0);v[j].normal=v3(0,0,1);v[j].color=col3(1,0,0);
    }
    for(u32 j=0;j<nf;++j)f[j]=(Tri){0,1,2};
    const unsigned options=RASTER_BAND_VERTEX_TABLE|RASTER_BAND_VERTEX_CACHE;
    Mesh mesh={v,max,f,nf};
    RasterBandProfile profile;
    for(int k=0;k<4;++k){
        mesh.nverts=k==2?max+1:max;
        mesh.ntris=k==3?1:nf;
        fb_clear(a,col3(0,0,0));fb_clear_depth(a,1e30f);
        fb_clear(b,col3(0,0,0));fb_clear_depth(b,1e30f);
        raster_mesh(a,&mesh,camera);
        raster_mesh_banded_workspace(b,&mesh,camera,pool,options,workspace,&profile);
        ok("dense table boundary and fallback retain exact output",
           !memcmp(a->px,b->px,17*15*3*sizeof(f32))&&!memcmp(a->depth,b->depth,17*15*sizeof(f32)));
        if(k<2)ok("dense table capacity limit and warm reuse accounted",
            profile.vertex_table_active && profile.vertex_transforms==max &&
            profile.vertex_table_refs==(u64)nf*3 && !profile.vertex_cache_active &&
            profile.scratch_allocations==(k==0?2u:0u));
        else ok("oversized or sparse table falls back to bounded direct-map cache",
            !profile.vertex_table_active && !profile.vertex_table_refs && profile.vertex_cache_active &&
            profile.vertex_transforms==3 && profile.vertex_cache_hits==(u64)mesh.ntris*3-3);
    }
done:
    raster_workspace_destroy(workspace);tp_destroy(pool);
    fb_destroy(a);fb_destroy(b);free(v);free(f);
}

static void test_reusable_workspace(const RasterCtx *camera){
    Mesh *small=mesh_cube(1.0f),*large=mesh_sphere(1.0f,16,24);
    Framebuffer *a=fb_create(79,55),*b=fb_create(79,55);
    ThreadPool *pool=tp_create(4);
    RasterWorkspace *workspace=raster_workspace_create();
    ok("reusable workspace fixtures allocated",small&&large&&a&&b&&pool&&workspace);
    if(!small||!large||!a||!b||!pool||!workspace)goto done;
    if(tp_threads(pool)<=1){ok("reusable workspace workers",0);goto done;}
    const size_t px=79u*55u;
    const unsigned options=RASTER_BAND_VERTEX_CACHE;
    const u32 allocation_counts[]={2,1,0,0,0,0};
    for(int k=0;k<6;k++){
        Mesh *m=(k==0||k>=4)?small:large;
        RasterCtx ctx=*camera;
        ctx.model=mat4_rotate_y(.1f*(f32)k);
        ctx.wireframe=k==3;
        if(k==2)for(u32 i=0;i<large->nverts;i++)large->verts[i].color=col3(.2f,.7f,.3f);
        fb_clear(a,col3(0,0,0));fb_clear_depth(a,1e30f);
        fb_clear(b,col3(0,0,0));fb_clear_depth(b,1e30f);
        raster_mesh(a,m,&ctx);
        RasterBandProfile profile;
        u32 batches=raster_mesh_banded_workspace(b,m,&ctx,pool,options,workspace,&profile);
        ok("workspace reuse matches serial after growth, changed colors and mode",
           !memcmp(a->px,b->px,px*3*sizeof(f32))&&!memcmp(a->depth,b->depth,px*sizeof(f32)));
        ok("workspace allocates only on first use or bounded growth",
           profile.scratch_allocations==allocation_counts[k]&&
           (ctx.wireframe ? batches==0 : batches>0&&profile.vertex_cache_active));
    }
    RasterBandProfile one_shot;
    fb_clear(b,col3(0,0,0));fb_clear_depth(b,1e30f);
    raster_mesh_banded_profiled(b,small,camera,pool,options,&one_shot);
    ok("legacy one-shot entry still owns both buffers",one_shot.scratch_allocations==2);
done:
    raster_workspace_destroy(workspace);tp_destroy(pool);
    mesh_free(small);mesh_free(large);fb_destroy(a);fb_destroy(b);
}

int main(void){
    printf("== CATHODE rasterizer ==\n");

    /* Guarded backing storage makes the previous silent dimension clamp
     * observable without reading outside physical memory. Logical 1x2 and
     * 2x1 arrays are not quadrilateral heightfields. */
    const f32 heights[4]={0,1,90,91};
    Mesh *bad_width=mesh_from_heightfield(heights,1,2,1,1);
    Mesh *bad_height=mesh_from_heightfield(heights,2,1,1,1);
    Mesh *bad_zero=mesh_from_heightfield(heights,0,2,1,1);
    ok("heightfield rejects one-column logical span",bad_width==NULL);
    ok("heightfield rejects one-row logical span",bad_height==NULL);
    ok("heightfield rejects empty logical span",bad_zero==NULL);
    mesh_free(bad_width);mesh_free(bad_height);mesh_free(bad_zero);
    Mesh *quad=mesh_from_heightfield(heights,2,2,2,1);
    ok("valid four-sample heightfield uses exact topology and values",
       quad&&quad->nverts==4&&quad->ntris==2&&quad->verts[3].pos.y==91&&
       quad->tris[0].a==0&&quad->tris[0].b==2&&quad->tris[0].c==1);
    mesh_free(quad);

    ok("missing heightfield samples rejected",mesh_from_heightfield(NULL,2,2,1,1)==NULL);
    ok("overflowing heightfield counts rejected before touching samples",
       mesh_from_heightfield(heights,65537,65537,1,1)==NULL);
    ok("overflowing heightfield face count rejected",
       mesh_from_heightfield(heights,65536,32770,1,1)==NULL);
    ok("overflowing procedural mesh counts rejected",
       mesh_sphere(1,65536,65536)==NULL && mesh_torus(1,1,65536,65536)==NULL &&
       mesh_icosphere(1,20)==NULL);

    /* generator sanity */
    Mesh *cube=mesh_cube(1.0f);
    Mesh *sph=mesh_sphere(1.0f,16,24);
    Mesh *tor=mesh_torus(1.0f,0.4f,24,16);
    Mesh *ico=mesh_icosphere(1.0f,2);
    ok("cube verts/tris", cube->nverts==24 && cube->ntris==12);
    ok("sphere counts>0", sph->nverts>0 && sph->ntris>0);
    ok("torus counts>0", tor->nverts>0 && tor->ntris>0);
    ok("icosphere subdiv grows", ico->ntris==20*16); /* 4^2 * 20 */

    /* normals unit length */
    mesh_compute_normals(sph);
    int bad=0; for(u32 i=0;i<sph->nverts;++i){ float l=v3_len(sph->verts[i].normal); if(fabsf(l-1.0f)>1e-3f) bad++; }
    ok("sphere normals unit", bad==0);

    /* render a cube facing camera */
    int W=80,H=80;
    Framebuffer *fb=fb_create(W,H);
    fb_clear(fb, col3(0,0,0)); fb_clear_depth(fb,1e30f);
    RasterCtx ctx; memset(&ctx,0,sizeof(ctx));
    ctx.model=mat4_mul(mat4_rotate_y(0.7f),mat4_rotate_x(0.5f));
    ctx.view=mat4_look_at(v3(0,0,4),v3(0,0,0),v3(0,1,0));
    ctx.proj=mat4_perspective(60.0f*CT_DEG2RAD,(f32)W/H,0.1f,100.0f);
    ctx.light_dir=v3_norm(v3(0.5f,0.7f,1.0f));
    ctx.light_color=col3(1,1,1); ctx.ambient=col3(0.15f,0.15f,0.2f);
    ctx.cam_pos=v3(0,0,4); ctx.specular=0.6f; ctx.shininess=32.0f; ctx.wireframe=0;
    raster_mesh(fb, cube, &ctx);
    int nb=count_nonblack(fb);
    ok("cube renders pixels", nb>50);
    ok("depth buffer written", depth_written(fb)>50);

    /* finite check */
    int fin=1; for(int i=0;i<W*H*3;++i){ float v=fb->px[i]; if(!(v==v)||v>1e30f){fin=0;break;} }
    ok("output finite", fin);


    /* A fourth physical vertex is deliberately outside the declared logical
     * mesh span. The fixture exposes invalid indexing without UB on the old
     * implementation, and checks both rendering and normal accumulation. */
    Vertex guarded[4]={0}, reference[4]={0};
    Vec3 points[4]={v3(-0.6f,-0.6f,0),v3(0.6f,-0.6f,0),
                    v3(0,0.6f,0),v3(0,0.6f,0)};
    for(int k=0;k<4;++k){
        guarded[k].pos=points[k];
        guarded[k].normal=v3(0,0,1);
        guarded[k].color=col3(1,1,1);
    }
    guarded[3].normal=v3(7,8,9);
    memcpy(reference,guarded,sizeof(guarded));
    Tri faces[2]={{0,1,2},{0,1,3}};
    Mesh valid_mesh={reference,3,faces,1};
    Mesh malformed_mesh={guarded,3,faces,2};
    mesh_compute_normals(&valid_mesh);
    mesh_compute_normals(&malformed_mesh);
    ok("normal accumulation preserves vertex outside declared span",
       guarded[3].normal.x==7 && guarded[3].normal.y==8 && guarded[3].normal.z==9);
    int normals_equal=1;
    for(int k=0;k<3;++k)
        if(memcmp(&guarded[k].normal,&reference[k].normal,sizeof(Vec3))) normals_equal=0;
    ok("invalid triangle does not change valid normals",normals_equal);

    RasterCtx identity=ctx;
    identity.model=mat4_identity(); identity.view=mat4_identity(); identity.proj=mat4_identity();
    identity.ambient=col3(1,1,1); identity.light_color=col3(0,0,0); identity.specular=0;
    Framebuffer *invalid_fb=fb_create(W,H), *valid_fb=fb_create(W,H);
    fb_clear(invalid_fb,col3(0,0,0)); fb_clear_depth(invalid_fb,1e30f);
    fb_clear(valid_fb,col3(0,0,0)); fb_clear_depth(valid_fb,1e30f);
    Mesh invalid_only={guarded,3,&faces[1],1};
    raster_mesh(invalid_fb,&invalid_only,&identity);
    ok("invalid-only mesh writes no pixels",depth_written(invalid_fb)==0);
    raster_mesh(valid_fb,&valid_mesh,&identity);
    ok("valid mesh control renders",depth_written(valid_fb)>50);
    fb_clear(invalid_fb,col3(0,0,0)); fb_clear_depth(invalid_fb,1e30f);
    raster_mesh(invalid_fb,&malformed_mesh,&identity);
    ok("mixed mesh matches valid-only color and depth",
       !memcmp(invalid_fb->px,valid_fb->px,(size_t)W*H*3*sizeof(f32)) &&
       !memcmp(invalid_fb->depth,valid_fb->depth,(size_t)W*H*sizeof(f32)));
    fb_clear(invalid_fb,col3(0,0,0)); fb_clear_depth(invalid_fb,1e30f);
    Tri extreme={0,1,0xffffffffu};
    Mesh impossible={guarded,3,&extreme,1};
    raster_mesh(invalid_fb,&impossible,&identity);
    mesh_compute_normals(&impossible);
    ok("maximum face index cannot write pixels or sentinel",
       depth_written(invalid_fb)==0 && guarded[3].normal.x==7);
    Mesh missing={guarded,3,NULL,1};
    raster_mesh(invalid_fb,&missing,&identity);
    mesh_compute_normals(&missing);
    ok("missing face storage writes no pixels",depth_written(invalid_fb)==0);
    fb_destroy(invalid_fb); fb_destroy(valid_fb);

    /* occlusion: near triangle should win over far one regardless of order.
       Draw FAR blue first, then NEAR red, both covering screen center. */
    Framebuffer *f2=fb_create(W,H); fb_clear(f2,col3(0,0,0)); fb_clear_depth(f2,1e30f);
    RasterCtx c2=ctx; c2.ambient=col3(1,1,1); c2.light_color=col3(0,0,0); c2.specular=0; /* flat = base color */
    /* far blue quad at z ndc ~ +0.5 */
    Vec4 fa=v4(-0.8f,-0.8f,0.5f,1), fb2=v4(0.8f,-0.8f,0.5f,1), fc=v4(0.0f,0.8f,0.5f,1);
    raster_triangle_clip(f2, fa,fb2,fc, col3(0,0,1),col3(0,0,1),col3(0,0,1), v3(0,0,1),v3(0,0,1),v3(0,0,1),&c2);
    /* near red quad at z ndc ~ -0.5 (nearer) */
    Vec4 na=v4(-0.8f,-0.8f,-0.5f,1), nb2=v4(0.8f,-0.8f,-0.5f,1), nc=v4(0.0f,0.8f,-0.5f,1);
    raster_triangle_clip(f2, na,nb2,nc, col3(1,0,0),col3(1,0,0),col3(1,0,0), v3(0,0,1),v3(0,0,1),v3(0,0,1),&c2);
    Color3 ctr = fb_get(f2, W/2, H/2+8);
    ok("near occludes far (red wins)", ctr.r>0.5f && ctr.b<0.5f);

    /* draw order independence: reverse */
    Framebuffer *f3=fb_create(W,H); fb_clear(f3,col3(0,0,0)); fb_clear_depth(f3,1e30f);
    raster_triangle_clip(f3, na,nb2,nc, col3(1,0,0),col3(1,0,0),col3(1,0,0), v3(0,0,1),v3(0,0,1),v3(0,0,1),&c2);
    raster_triangle_clip(f3, fa,fb2,fc, col3(0,0,1),col3(0,0,1),col3(0,0,1), v3(0,0,1),v3(0,0,1),v3(0,0,1),&c2);
    Color3 ctr2 = fb_get(f3, W/2, H/2+8);
    ok("occlusion order-independent", ctr2.r>0.5f && ctr2.b<0.5f);


    /* Homogeneous near clipping: literal intersection of the two edges at
       z=-w produces a quadrilateral. Compare to its independently specified
       two triangles, not to the old renderer's unclipped output. */
    Framebuffer *near_a=fb_create(W,H), *near_b=fb_create(W,H);
    fb_clear(near_a,col3(0,0,0)); fb_clear_depth(near_a,1e30f);
    fb_clear(near_b,col3(0,0,0)); fb_clear_depth(near_b,1e30f);
    Vec4 qa=v4(-0.8f,-0.8f,0.0f,1), qb=v4(0.8f,-0.8f,0.0f,1);
    Vec4 qc=v4(0.0f,0.8f,-2.0f,1);
    Vec4 qi=v4(-0.4f,0.0f,-1.0f,1), qj=v4(0.4f,0.0f,-1.0f,1);
    Color3 white=col3(1,1,1); Vec3 norm=v3(0,0,1);
    raster_triangle_clip(near_a,qa,qb,qc,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(near_b,qi,qa,qb,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(near_b,qi,qb,qj,white,white,white,norm,norm,norm,&c2);
    int same=1, valid_depth=1;
    for(int k=0;k<W*H;++k) {
        if (fabsf(near_a->px[3*k]-near_b->px[3*k])>1e-4f) same=0;
        if (near_a->depth[k]<1e29f && near_a->depth[k]<-1.000001f) valid_depth=0;
    }
    ok("near plane crossing matches literal clipped polygon", same && count_nonblack(near_b)>50);
    ok("near plane never writes out-of-range depth", valid_depth);
    fb_clear(near_a,col3(0,0,0)); fb_clear_depth(near_a,1e30f);
    raster_triangle_clip(near_a,v4(-0.5f,-0.5f,-2,1),v4(0.5f,-0.5f,-2,1),
                         v4(0,0.5f,-2,1),white,white,white,norm,norm,norm,&c2);
    ok("fully outside near plane writes no pixels", depth_written(near_a)==0);
    fb_destroy(near_a); fb_destroy(near_b);

    /* Far plane uses the same homogeneous z <= w convention as the
       projection. The independent quadrilateral is obtained at t=1/2. */
    Framebuffer *clip_a=fb_create(W,H), *clip_b=fb_create(W,H);
    fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
    fb_clear(clip_b,col3(0,0,0)); fb_clear_depth(clip_b,1e30f);
    Vec4 za=v4(-0.8f,-0.8f,0,1), zb=v4(0.8f,-0.8f,0,1), zc=v4(0,0.8f,2,1);
    Vec4 zi=v4(-0.4f,0,1,1), zj=v4(0.4f,0,1,1);
    raster_triangle_clip(clip_a,za,zb,zc,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,zi,za,zb,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,zi,zb,zj,white,white,white,norm,norm,norm,&c2);
    same=1; valid_depth=1;
    for(int k=0;k<W*H;++k) {
        if(fabsf(clip_a->px[3*k]-clip_b->px[3*k])>1e-4f) same=0;
        if(clip_a->depth[k]<1e29f && clip_a->depth[k]>1.000001f) valid_depth=0;
    }
    ok("far plane crossing matches literal clipped polygon",same && count_nonblack(clip_b)>50);
    ok("far plane never writes out-of-range depth",valid_depth);
    fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
    raster_triangle_clip(clip_a,v4(-0.5f,-0.5f,2,1),v4(0.5f,-0.5f,2,1),
                         v4(0,0.5f,2,1),white,white,white,norm,norm,norm,&c2);
    ok("fully outside far plane writes no pixels",depth_written(clip_a)==0);

    fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
    fb_clear(clip_b,col3(0,0,0)); fb_clear_depth(clip_b,1e30f);
    Vec4 sa=v4(-0.5f,-0.5f,0,1), sb=v4(2,-0.5f,0,1), sc=v4(-0.5f,0.5f,0,1);
    Vec4 si=v4(1,-0.5f,0,1), sj=v4(1,-0.1f,0,1);
    raster_triangle_clip(clip_a,sa,sb,sc,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,sa,si,sj,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,sa,sj,sc,white,white,white,norm,norm,norm,&c2);
    same=1;
    for(int k=0;k<W*H;++k)
        if(fabsf(clip_a->px[3*k]-clip_b->px[3*k])>1e-4f) same=0;
    ok("right plane crossing matches literal clipped polygon",same && count_nonblack(clip_b)>50);
    /* A non-unit w changes the homogeneous far-plane intersection.
       The literal endpoints have w=z=4/3, not an NDC-space midpoint. */
    fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
    fb_clear(clip_b,col3(0,0,0)); fb_clear_depth(clip_b,1e30f);
    Vec4 pa=v4(-0.5f,-0.5f,0,1), pb=v4(0.5f,-0.5f,0,1), pc=v4(0,1,4,2);
    Vec4 pi=v4(-1.0f/3,0,4.0f/3,4.0f/3), pj=v4(1.0f/3,0,4.0f/3,4.0f/3);
    raster_triangle_clip(clip_a,pa,pb,pc,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,pi,pa,pb,white,white,white,norm,norm,norm,&c2);
    raster_triangle_clip(clip_b,pi,pb,pj,white,white,white,norm,norm,norm,&c2);
    same=1;
    for(int k=0;k<W*H;++k) {
        if(fabsf(clip_a->px[3*k]-clip_b->px[3*k])>1e-4f) same=0;
        if(clip_a->depth[k]<1e29f && fabsf(clip_a->depth[k]-clip_b->depth[k])>1e-5f) same=0;
    }
    ok("non-unit-w far crossing matches homogeneous intersections",same && count_nonblack(clip_b)>50);
    int outside=1;
    for(int plane=0;plane<4;++plane) {
        fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
        Vec4 a=v4(-0.5f,-0.5f,0,1), b=v4(0.5f,-0.5f,0,1), c=v4(0,0.5f,0,1);
        float sign=(plane&1)?1.0f:-1.0f;
        if(plane<2) a.x=b.x=c.x=sign*1e30f;
        else a.y=b.y=c.y=sign*1e30f;
        raster_triangle_clip(clip_a,a,b,c,white,white,white,norm,norm,norm,&c2);
        if(depth_written(clip_a)!=0) outside=0;
    }
    ok("all four extreme side-plane outsiders rejected before integer conversion",outside);
    /* Construct exact IEEE-754 encodings as bytes; nonfinite input must
       remain observable even in the optimized raster build. */
    const u32 nonfinite_bits[3]={0x7fc00000u,0x7f800000u,0xff800000u};
    int rejected=1;
    for(int q=0;q<3;++q) {
        f32 bad;
        memcpy(&bad,&nonfinite_bits[q],sizeof(bad));
        for(int component=0;component<4;++component) {
            fb_clear(clip_a,col3(0,0,0)); fb_clear_depth(clip_a,1e30f);
            Vec4 v=pa;
            if(component==0) v.x=bad;
            else if(component==1) v.y=bad;
            else if(component==2) v.z=bad;
            else v.w=bad;
            raster_triangle_clip(clip_a,v,pb,pc,white,white,white,norm,norm,norm,&c2);
            int written=depth_written(clip_a);
            if(written!=0) {
                printf("nonfinite input 0x%08x component %d wrote %d pixels\n",
                       nonfinite_bits[q],component,written);
                rejected=0;
            }
        }
    }
    ok("nonfinite clip geometry rejected under fast-math",rejected);
    fb_destroy(clip_a); fb_destroy(clip_b);

    test_dense_table_bounds(&ctx);
    test_reusable_workspace(&ctx);
    test_heightfield_reuse();
    test_mesh_bands(&ctx);
    test_band_index();
    test_vertex_cache();
    mesh_free(cube);mesh_free(sph);mesh_free(tor);mesh_free(ico);
    fb_destroy(fb);fb_destroy(f2);fb_destroy(f3);

    printf("\n%d checks, %d failures\n",checks,failures);
    if(!failures) printf("ALL PASS\n");
    return failures?1:0;
}
