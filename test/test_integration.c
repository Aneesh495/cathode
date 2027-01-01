/* ==========================================================================
 * test_integration.c  -  end-to-end pipeline integration test.
 *
 * Unlike the per-module unit tests, this exercises the whole headless chain as
 * one flow and validates the artifacts it emits:
 *
 *   1. register scenes; for a representative sample, run init → update → render
 *      → crt_process for several frames at a real resolution;
 *   2. write the CRT-processed frame to PNG and check the emitted bytes form a
 *      structurally valid PNG (signature, IHDR geometry, IEND terminator);
 *   3. encode a multi-frame animation to GIF and check GIF89a header + trailer;
 *   4. render synth audio to WAV and re-parse the RIFF header;
 *   5. assert every frame the pipeline produced is finite and non-negative.
 *
 * This is the test that would catch a regression in how the pieces are wired
 * together (buffer sizes, byte order, chunk framing) even when each unit still
 * passes in isolation.
 * ========================================================================== */
#include "cathode/scene.h"
#include "cathode/terrain.h"
#include "cathode/framebuffer.h"
#include "cathode/crt.h"
#include "cathode/image.h"
#include "cathode/wav.h"
#include "cathode/raster.h"
#include "cathode/tui.h"
#include "threadpool.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int failures = 0, checks = 0;
static void check(const char *n, int ok) {
    checks++;
    if (ok) printf("  ok   %s\n", n);
    else { printf("  FAIL %s\n", n); failures++; }
}

static long slurp(const char *path, u8 **out) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = (u8 *)malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 0; }
    fclose(f); *out = b; return n;
}
static u32 be32(const u8 *p){ return ((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]; }

/* run one scene through init/update/render/crt for `frames`, return finiteness */
static int run_scene(Scene *sc, CrtState *crt, Framebuffer *scene_fb,
                     Framebuffer *disp_fb, int frames) {
    int ok = 1;
    if (sc->init) sc->init(sc, scene_fb->w, scene_fb->h);
    for (int f = 0; f < frames; ++f) {
        f32 t = (f32)f / 30.0f;
        if (sc->update) sc->update(sc, 1.0f/30.0f, t);
        if (sc->render) sc->render(sc, scene_fb);
        crt_process(crt, scene_fb, disp_fb);
        for (int i = 0; i < disp_fb->w*disp_fb->h*3 && ok; ++i) {
            f32 v = disp_fb->px[i];
            if (!(v == v) || v < -1e-3f || v > 1e5f) ok = 0;
        }
    }
    return ok;
}


/* Exercise the actual terrain scene's switch without relying on a screenshot
 * or changing a golden. The camera and mesh remain frozen across the toggle. */
static void check_terrain_row_bands(void) {
    const i32 w=223,h=137;
    Scene *sc=scene_terrain_create();
    Framebuffer *serial=fb_create(w,h), *other=fb_create(w,h);
    check("terrain banded scene allocated",sc && serial && other);
    if(!sc || !serial || !other) {
        if(sc&&sc->destroy)sc->destroy(sc);
        if(serial)fb_destroy(serial);if(other)fb_destroy(other);
        return;
    }
    const size_t pixels=(size_t)w*h;
    sc->init(sc,w,h); sc->update(sc,0.0f,0.25f); sc->render(sc,serial);
    sc->on_key(sc,KEY_ENTER);
    check("terrain Enter selects row-band mode",strstr(sc->description,"row bands active")!=NULL);
    sc->render(sc,other);
    check("terrain banded frame matches serial RGB and depth",
          !memcmp(serial->px,other->px,pixels*3*sizeof(f32)) &&
          !memcmp(serial->depth,other->depth,pixels*sizeof(f32)));
    sc->on_key(sc,KEY_ENTER);
    check("terrain Enter returns to serial",strstr(sc->description,"row bands active")==NULL);
    sc->render(sc,other);
    check("terrain serial mode restored exactly",
          !memcmp(serial->px,other->px,pixels*3*sizeof(f32)) &&
          !memcmp(serial->depth,other->depth,pixels*sizeof(f32)));
    sc->destroy(sc);fb_destroy(serial);fb_destroy(other);
}

static double mono_seconds(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
    return (double)ts.tv_sec+1e-9*(double)ts.tv_nsec;
}

static int terrain_frame_equal(const Framebuffer *a,const Framebuffer *b){
    const size_t pixels=(size_t)a->w*a->h;
    return a->w==b->w&&a->h==b->h&&
           !memcmp(a->px,b->px,pixels*3*sizeof(f32))&&
           !memcmp(a->depth,b->depth,pixels*sizeof(f32));
}

/* Count real heightfield work at scene callbacks, including paused frames.
 * The reference is a freshly initialized scene advanced directly to the
 * desired time and controls, not the same cached framebuffer. */
static void check_terrain_static_updates(void) {
    enum { W=223,H=137,REPEATS=12 };
    Scene *sc=scene_terrain_create(),*ref=scene_terrain_create();
    Framebuffer *a=fb_create(W,H),*b=fb_create(W,H);
    check("static terrain fixtures allocated",sc&&ref&&a&&b);
    if(!sc||!ref||!a||!b){if(sc)sc->destroy(sc);if(ref)ref->destroy(ref);
        if(a)fb_destroy(a);if(b)fb_destroy(b);return;}
    sc->init(sc,W,H);ref->init(ref,W,H);
    u64 initial=0,before=0,after=0;
    check("terrain initialization generates one grid",
          scene_terrain_height_samples(sc,&initial)&&initial==9216);
    sc->update(sc,0,.25f);sc->render(sc,a);
    ref->update(ref,0,.25f);ref->render(ref,b);
    check("terrain initial moving frame agrees",terrain_frame_equal(a,b));
    scene_terrain_height_samples(sc,&before);
    const double start=mono_seconds();
    for(int i=0;i<REPEATS;++i)sc->update(sc,0,.25f);
    const double frozen_elapsed=mono_seconds()-start;
    scene_terrain_height_samples(sc,&after);
    sc->render(sc,a);
    printf("  terrain frozen %d updates: %llu samples, %.4f ms\n",
           REPEATS,(unsigned long long)(after-before),1000*frozen_elapsed);
    check("paused terrain skips every redundant height sample",after==before);
    check("paused terrain retains exact RGB and depth",terrain_frame_equal(a,b));

    /* Camera-only input must not rebuild geometry, but must affect output. */
    sc->on_key(sc,KEY_U);sc->update(sc,0,.25f);sc->render(sc,a);
    check("camera altitude changes rendered pixels",!terrain_frame_equal(a,b));
    scene_terrain_height_samples(sc,&after);
    check("camera-only update does not resample heights",after==before);
    ref->on_key(ref,KEY_U);ref->update(ref,0,.25f);ref->render(ref,b);
    check("camera-only frame matches independent reference",terrain_frame_equal(a,b));

    const int keys[]={KEY_PLUS,KEY_F};
    for(int k=0;k<2;k++){
        scene_terrain_height_samples(sc,&before);
        sc->on_key(sc,keys[k]);sc->update(sc,0,.25f);sc->render(sc,a);
        check("height-driving control invalidates cache and changes frame",!terrain_frame_equal(a,b));
        scene_terrain_height_samples(sc,&after);
        check("height-driving control samples exactly one grid",after-before==9216);
        ref->on_key(ref,keys[k]);ref->update(ref,0,.25f);ref->render(ref,b);
        check("control-changed frame matches reference",terrain_frame_equal(a,b));
    }
    scene_terrain_height_samples(sc,&before);
    const double moving_start=mono_seconds();
    for(int i=0;i<REPEATS;i++)sc->update(sc,0,.5f+(f32)i*.125f);
    const double moving_elapsed=mono_seconds()-moving_start;
    scene_terrain_height_samples(sc,&after);
    sc->render(sc,a);
    ref->update(ref,0,.5f+(REPEATS-1)*.125f);ref->render(ref,b);
    printf("  terrain moving %d updates: %llu samples, %.4f ms\n",
           REPEATS,(unsigned long long)(after-before),1000*moving_elapsed);
    check("moving terrain resamples every distinct time",after-before==(u64)REPEATS*9216);
    check("moving terrain matches direct final update",terrain_frame_equal(a,b));
    sc->init(sc,W,H);ref->init(ref,W,H);
    scene_terrain_height_samples(sc,&before);
    sc->update(sc,0,0);sc->render(sc,a);ref->render(ref,b);
    scene_terrain_height_samples(sc,&after);
    check("terrain reinitialization resets mesh and cache accounting",before==9216&&after==before&&terrain_frame_equal(a,b));
    sc->destroy(sc);ref->destroy(ref);fb_destroy(a);fb_destroy(b);
}

static double median3(double a,double b,double c) {
    if(a>b){double x=a;a=b;b=x;}
    if(b>c){double x=b;b=c;c=x;}
    return a>b?a:b;
}

/* Match actual scene update and raster phases, including changing terrain
 * heights and control state. Only the persistent pool setup is excluded.
 * Timings are diagnostics; every displayed frame must be identical. */
static void measure_terrain_frames(void) {
    enum { W=480,H=360,MODES=4 };
    const char *names[MODES]={"serial","scan","cached","table"};
    Scene *sc[MODES]={scene_terrain_create(),scene_terrain_create(),scene_terrain_create(),scene_terrain_create()};
    Framebuffer *fb[MODES]={fb_create(W,H),fb_create(W,H),fb_create(W,H),fb_create(W,H)};
    int allocated=1;
    for(int k=0;k<MODES;++k)if(!sc[k]||!fb[k])allocated=0;
    check("terrain timing scenes and frames allocated",allocated);
    if(!allocated) {
        for(int k=0;k<MODES;++k){if(sc[k])sc[k]->destroy(sc[k]);if(fb[k])fb_destroy(fb[k]);}
        return;
    }
    for(int k=0;k<MODES;++k)sc[k]->init(sc[k],W,H);
    sc[1]->on_key(sc[1],KEY_ENTER);
    sc[2]->on_key(sc[2],KEY_P);
    sc[3]->on_key(sc[3],KEY_P);sc[3]->on_key(sc[3],KEY_P);
    const size_t pixels=(size_t)W*H;
    double update[MODES][3]={{0}},render[MODES][3]={{0}},total[MODES][3]={{0}};
    int exact=1,visible=1,profiles_ok=1,scratch_ok=1;
    u32 steady_allocations[MODES]={0};
    RasterBandProfile last[MODES]={{0}};
    for(int rep=-1;rep<3;++rep) {
        if(rep==1)for(int k=0;k<MODES;++k) {
            sc[k]->on_key(sc[k],KEY_PLUS);sc[k]->on_key(sc[k],KEY_F);sc[k]->on_key(sc[k],KEY_U);
        }
        if(rep==2)for(int k=0;k<MODES;++k)sc[k]->on_key(sc[k],KEY_D);
        /* Rotate mode order across frames. */
        for(int slot=0;slot<MODES;++slot) {
            int k=(slot+rep+1)%MODES;
            double t0=mono_seconds();
            sc[k]->update(sc[k],1.0f/30.0f,(rep+2)*.31f);
            double t1=mono_seconds();
            sc[k]->render(sc[k],fb[k]);
            double t2=mono_seconds();
            if(rep>=0){update[k][rep]=t1-t0;render[k][rep]=t2-t1;total[k][rep]=t2-t0;}
            u32 batches=0;
            if(!scene_terrain_raster_stats(sc[k],&last[k],&batches))profiles_ok=0;
            if(k==0) {
                if(batches||last[k].vertex_transforms)profiles_ok=0;
            } else if(batches==0 || last[k].vertex_cache_active!=(k==2) ||
                      last[k].vertex_table_active!=(k==3) ||
                      last[k].vertex_transforms!=(k>=2?9216u:54150u))profiles_ok=0;
            if(k==2 && last[k].vertex_cache_hits+last[k].vertex_transforms!=54150u)profiles_ok=0;
            if(k==3 && (last[k].vertex_table_refs!=54150u ||
                        last[k].vertex_cache_hits || last[k].parallel_prepare_batches!=18u))profiles_ok=0;
            if(rep<0 && last[k].scratch_allocations!=(u32)(k==3?2:k))scratch_ok=0;
            if(rep>=0)steady_allocations[k]+=last[k].scratch_allocations;
        }
        for(int k=1;k<MODES;++k) {
            if(memcmp(fb[0]->px,fb[k]->px,pixels*3*sizeof(f32)) ||
               memcmp(fb[0]->depth,fb[k]->depth,pixels*sizeof(f32))) {
                exact=0;
                size_t rgb=0,depth=0;f32 max_rgb=0,max_depth=0;
                for(size_t x=0;x<pixels*3;++x)if(memcmp(&fb[0]->px[x],&fb[k]->px[x],sizeof(f32))) {
                    ++rgb;max_rgb=fmaxf(max_rgb,fabsf(fb[0]->px[x]-fb[k]->px[x]));
                }
                for(size_t x=0;x<pixels;++x)if(memcmp(&fb[0]->depth[x],&fb[k]->depth[x],sizeof(f32))) {
                    ++depth;max_depth=fmaxf(max_depth,fabsf(fb[0]->depth[x]-fb[k]->depth[x]));
                }
                printf("  terrain frame %d %s mismatch: %zu RGB fields max %.8g, %zu depths max %.8g\n",
                    rep,names[k],rgb,max_rgb,depth,max_depth);
            }
        }
        size_t written=0;
        for(size_t i=0;i<pixels;++i)if(fb[0]->depth[i]<1e29f)++written;
        if(written<100)visible=0;
    }
    check("changing terrain serial, scan, cached and table frames are exact",exact&&visible);
    check("actual terrain dispatch uses cache or dense vertex table, not scan fallback",profiles_ok);
    printf("  terrain three warmed frame scratch allocations: serial %u, scan %u, cached %u, table %u\n",
           steady_allocations[0],steady_allocations[1],steady_allocations[2],steady_allocations[3]);
    check("warmed terrain reuses all projected-face and vertex scratch buffers",
          scratch_ok&&!steady_allocations[0]&&!steady_allocations[1]&&!steady_allocations[2]&&!steady_allocations[3]);
    printf("  terrain actual vertex work: scan %llu, cached %llu, reused %llu\n",
           (unsigned long long)last[1].vertex_transforms,
           (unsigned long long)last[2].vertex_transforms,
           (unsigned long long)last[2].vertex_cache_hits);
    printf("  terrain dense vertex work: transformed %llu, face refs %llu, parallel batches %u\n",
           (unsigned long long)last[3].vertex_transforms,(unsigned long long)last[3].vertex_table_refs,
           last[3].parallel_prepare_batches);
    for(int k=0;k<MODES;++k)printf("  terrain frame %s median-of-3 ms: update %.4f, render %.4f, total %.4f\n",
        names[k],1000*median3(update[k][0],update[k][1],update[k][2]),
        1000*median3(render[k][0],render[k][1],render[k][2]),
        1000*median3(total[k][0],total[k][1],total[k][2]));
    Framebuffer *tiny[MODES]={fb_create(9,7),fb_create(9,7),fb_create(9,7),fb_create(9,7)};
    check("terrain tiny frames allocated",tiny[0]&&tiny[1]&&tiny[2]&&tiny[3]);
    if(tiny[0]&&tiny[1]&&tiny[2]&&tiny[3]) {
        for(int k=0;k<MODES;++k)sc[k]->render(sc[k],tiny[k]);
        int tiny_exact=1;
        for(int k=1;k<MODES;++k)if(memcmp(tiny[0]->px,tiny[k]->px,9*7*3*sizeof(f32)) ||
            memcmp(tiny[0]->depth,tiny[k]->depth,9*7*sizeof(f32)))tiny_exact=0;
        check("terrain tiny view exact across all four modes",tiny_exact);
    }
    /* Explicit toggles retain the frozen frame; the HUD shows observed work. */
    sc[2]->on_key(sc[2],KEY_P);sc[2]->render(sc[2],fb[2]);
    char status[96];scene_terrain_status(sc[2],status,sizeof(status));
    check("terrain P advances cached to table",strstr(status,"rows:table ")!=NULL &&
          !memcmp(fb[0]->px,fb[2]->px,pixels*3*sizeof(f32)) &&
          !memcmp(fb[0]->depth,fb[2]->depth,pixels*sizeof(f32)));
    sc[2]->on_key(sc[2],KEY_P);sc[2]->render(sc[2],fb[2]);
    scene_terrain_status(sc[2],status,sizeof(status));
    check("terrain P returns table to scan",strstr(status,"rows:banded ")!=NULL);
    sc[2]->on_key(sc[2],KEY_ENTER);sc[2]->render(sc[2],fb[2]);
    scene_terrain_status(sc[2],status,sizeof(status));
    check("terrain Enter returns scan to serial",strstr(status,"rows:serial ")!=NULL);
    /* Reinitialize after control changes and actual worker execution. */
    for(int k=0;k<MODES;++k){sc[k]->init(sc[k],W,H);sc[k]->update(sc[k],0.0f,.25f);sc[k]->render(sc[k],fb[k]);}
    int restored=1;
    for(int k=0;k<MODES;++k){
        scene_terrain_status(sc[k],status,sizeof(status));
        if(!strstr(status,"rows:serial alt:3.5 rough:1.0 speed:3.0") ||
           memcmp(fb[0]->px,fb[k]->px,pixels*3*sizeof(f32)) ||
           memcmp(fb[0]->depth,fb[k]->depth,pixels*sizeof(f32)))restored=0;
    }
    check("terrain reset discards old controls and worker mode",restored);
    for(int k=0;k<MODES;++k){if(tiny[k])fb_destroy(tiny[k]);sc[k]->destroy(sc[k]);fb_destroy(fb[k]);}
}

/* Isolate topology reuse from noise sampling and drawing. Both paths use
 * the same input heights and normal algorithm; include fresh-mesh teardown
 * in measured cost. No claim based on pointer equality alone. */
static void measure_heightfield_reuse(void) {
    enum { N=96 };
    f32 *height=malloc(sizeof(f32)*N*N);
    if(!height){check("heightfield reuse timing allocated",0);return;}
    for(int i=0;i<N*N;++i)height[i]=0;
    Mesh *reuse=mesh_from_heightfield(height,N,N,18,2.2f);
    if(!reuse){check("heightfield reuse timing allocated",0);free(height);return;}
    Vertex *vp=reuse->verts; Tri *tp=reuse->tris;
    double fresh_ms[3]={0},reuse_ms[3]={0};
    int exact=1;
    for(int rep=-1;rep<3;++rep) {
        for(int y=0;y<N;++y)for(int x=0;x<N;++x)
            height[y*N+x]=sinf(x*.19f+(rep+1)*.3f)*cosf(y*.17f)*.3f;
        Mesh *fresh=NULL;double build=0,update=0;
        for(int slot=0;slot<2;++slot) {
            int k=(rep&1)?1-slot:slot;double start=mono_seconds();
            if(k) {
                if(!mesh_update_heightfield(reuse,height,N,N,18,2.2f))exact=0;
                update=mono_seconds()-start;
            } else {fresh=mesh_from_heightfield(height,N,N,18,2.2f);build=mono_seconds()-start;}
        }
        if(!fresh||reuse->verts!=vp||reuse->tris!=tp||
           memcmp(reuse->verts,fresh->verts,N*N*sizeof(Vertex))||
           memcmp(reuse->tris,fresh->tris,2*(N-1)*(N-1)*sizeof(Tri))) exact=0;
        const double start=mono_seconds();mesh_free(fresh);build+=mono_seconds()-start;
        if(rep>=0){fresh_ms[rep]=1000*build;reuse_ms[rep]=1000*update;}
    }
    check("heightfield reuse timing retains both buffers and exact geometry",exact);
    printf("  heightfield mesh median-of-3 ms: fresh %.4f, reused %.4f; 9216 vertices, 18050 faces\n",
          median3(fresh_ms[0],fresh_ms[1],fresh_ms[2]),median3(reuse_ms[0],reuse_ms[1],reuse_ms[2]));
    mesh_free(reuse);free(height);
}

/* Same native workload, same frozen camera, same exact output for each worker
 * count. Include transform, clipping, allocations, and synchronization;
 * exclude framebuffer initialization and persistent pool creation equally.
 * Timing is diagnostic, never a portable performance pass/fail threshold. */
static void measure_banded_raster(void) {
    enum { N=96, W=480, H=360 };
    f32 *height=malloc((size_t)N*N*sizeof(*height));
    if(!height){check("raster timing fixture allocated",0);return;}
    for(int y=0;y<N;++y)for(int x=0;x<N;++x)
        height[y*N+x]=sinf(x*.19f)*cosf(y*.17f)*.3f;
    Mesh *mesh=mesh_from_heightfield(height,N,N,18.0f,2.2f);
    free(height);
    Framebuffer *reference=fb_create(W,H), *frame=fb_create(W,H);
    check("raster timing mesh and frames allocated",mesh && reference && frame);
    if(!mesh||!reference||!frame) {
        if(mesh)mesh_free(mesh);if(reference)fb_destroy(reference);if(frame)fb_destroy(frame);return;
    }
    RasterCtx ctx={0};
    ctx.model=mat4_translate(v3(0,-1,0));
    ctx.view=mat4_look_at(v3(0,3.5f,-6),v3(0,1.5f,2),v3(0,1,0));
    ctx.proj=mat4_perspective(60*CT_DEG2RAD,(f32)W/H,.1f,80);
    ctx.light_dir=v3_norm(v3(.4f,.55f,.3f));ctx.light_color=col3(1,.9f,.8f);
    ctx.ambient=col3(.25f,.28f,.35f);ctx.cam_pos=v3(0,3.5f,-6);
    ctx.specular=.15f;ctx.shininess=8;
    fb_clear(reference,col3(0,0,0));fb_clear_depth(reference,1e30f);
    raster_mesh(reference,mesh,&ctx);
    const size_t pixels=(size_t)W*H;
    size_t written=0;
    for(size_t i=0;i<pixels;++i)if(reference->depth[i]<1e29f)++written;
    check("raster timing reference writes visible depth",written>100);
    /* Match each optimization independently with the same scan baseline,
     * actual band geometry and exact output. Reverse each trial's order. */
    enum { MODES=9 };
    const unsigned options[MODES]={0,0,RASTER_BAND_INDEX,RASTER_BAND_VERTEX_CACHE,RASTER_BAND_PARALLEL_PREPARE,
                                     0,RASTER_BAND_INDEX,RASTER_BAND_VERTEX_CACHE,RASTER_BAND_PARALLEL_PREPARE};
    double elapsed[MODES][3]={{0}};
    double medians[MODES]={0};
    int parity=1, executed=1, stable=1;
    ThreadPool *pools[2]={tp_create(2),tp_create(4)};
    if(!pools[0]||!pools[1]||tp_threads(pools[0])!=2||tp_threads(pools[1])!=4)executed=0;
    RasterBandProfile profiles[MODES]={{0}};
    for(int rep=-1;rep<3;++rep) {
        for(int slot=0;slot<MODES;++slot) {
            int k=(rep&1)?MODES-1-slot:slot;
            fb_clear(frame,col3(0,0,0));fb_clear_depth(frame,1e30f);
            RasterBandProfile profile={0};
            const double start=mono_seconds();
            u32 batches=0;
            if(k)batches=raster_mesh_banded_profiled(frame,mesh,&ctx,pools[(k-1)/4],options[k],&profile);
            else raster_mesh(frame,mesh,&ctx);
            const double duration=mono_seconds()-start;
            if(k&&batches==0)executed=0;
            if(rep>=0)elapsed[k][rep]=duration;
            if(rep==-1)profiles[k]=profile;
            else if(profile.candidate_visits!=profiles[k].candidate_visits ||
                    profile.scan_candidate_visits!=profiles[k].scan_candidate_visits ||
                    profile.indexed_batches!=profiles[k].indexed_batches ||
                    profile.scan_batches!=profiles[k].scan_batches ||
                    profile.vertex_transforms!=profiles[k].vertex_transforms ||
                    profile.vertex_cache_hits!=profiles[k].vertex_cache_hits ||
                    profile.vertex_cache_active!=profiles[k].vertex_cache_active ||
                    profile.parallel_prepare_batches!=profiles[k].parallel_prepare_batches)stable=0;
            if(memcmp(frame->px,reference->px,pixels*3*sizeof(f32)) ||
               memcmp(frame->depth,reference->depth,pixels*sizeof(f32))) parity=0;
        }
    }
    for(int k=0;k<MODES;++k)medians[k]=median3(elapsed[k][0],elapsed[k][1],elapsed[k][2]);
    tp_destroy(pools[0]);tp_destroy(pools[1]);
    check("all native timing repetitions are bit-identical",parity);
    check("native 2/4-worker timing dispatched actual batches",executed);
    check("terrain candidate counts stable and reduced by indexing",stable &&
          profiles[2].indexed_batches>0 && profiles[6].indexed_batches>0 &&
          profiles[2].scan_candidate_visits==profiles[1].candidate_visits &&
          profiles[6].scan_candidate_visits==profiles[5].candidate_visits &&
          profiles[2].candidate_visits<profiles[1].candidate_visits &&
          profiles[6].candidate_visits<profiles[5].candidate_visits);
    check("terrain shared vertex work reduced to exact distinct vertex count",stable &&
          profiles[1].vertex_transforms==(u64)mesh->ntris*3 &&
          profiles[5].vertex_transforms==profiles[1].vertex_transforms &&
          profiles[3].vertex_cache_active && profiles[7].vertex_cache_active &&
          profiles[3].vertex_transforms==mesh->nverts &&
          profiles[7].vertex_transforms==mesh->nverts &&
          profiles[3].vertex_cache_hits+profiles[3].vertex_transforms==profiles[1].vertex_transforms &&
          profiles[7].vertex_cache_hits+profiles[7].vertex_transforms==profiles[5].vertex_transforms &&
          profiles[3].candidate_visits==profiles[1].candidate_visits &&
          profiles[7].candidate_visits==profiles[5].candidate_visits);
    check("parallel preparation executes every large batch with identical work and output",stable &&
          profiles[4].parallel_prepare_batches==(mesh->ntris+1023)/1024 &&
          profiles[8].parallel_prepare_batches==profiles[4].parallel_prepare_batches &&
          profiles[4].vertex_transforms==profiles[1].vertex_transforms &&
          profiles[8].vertex_transforms==profiles[5].vertex_transforms &&
          profiles[4].candidate_visits==profiles[1].candidate_visits &&
          profiles[8].candidate_visits==profiles[5].candidate_visits);
    printf("  parallel face preparation: %u batches, 2 workers %.3f ms, 4 workers %.3f ms\n",
           profiles[4].parallel_prepare_batches,medians[4]*1000,medians[8]*1000);
    printf("  raster timing: %u triangles, %zu visible pixels, 480x360, median of 3 ms: serial %.3f, 2 scan %.3f, 2 indexed %.3f, 2 cached %.3f, 4 scan %.3f, 4 indexed %.3f, 4 cached %.3f\n",
           mesh->ntris,written,medians[0]*1000,medians[1]*1000,medians[2]*1000,medians[3]*1000,
           medians[5]*1000,medians[6]*1000,medians[7]*1000);
    printf("  candidate visits: 2 scan %llu, indexed %llu; 4 scan %llu, indexed %llu\n",
        (unsigned long long)profiles[1].candidate_visits,(unsigned long long)profiles[2].candidate_visits,
        (unsigned long long)profiles[5].candidate_visits,(unsigned long long)profiles[6].candidate_visits);
    printf("  vertex transforms: scan %llu, cached %llu; cache hits %llu\n",
        (unsigned long long)profiles[1].vertex_transforms,(unsigned long long)profiles[3].vertex_transforms,
        (unsigned long long)profiles[3].vertex_cache_hits);
    mesh_free(mesh);fb_destroy(reference);fb_destroy(frame);
}

int main(void) {
    printf("== CATHODE end-to-end integration test ==\n");
    scenes_register_all();
    check_terrain_row_bands();
    check_terrain_static_updates();
    measure_terrain_frames();
    measure_heightfield_reuse();
    measure_banded_raster();

    const i32 W = 96, H = 72;
    int nsc = scene_count();
    check("scenes registered (>= 30)", nsc >= 30);

    Framebuffer *scene_fb = fb_create(W, H);
    Framebuffer *disp_fb  = fb_create(W, H);
    CrtConfig cfg = crt_config_preset("trinitron");
    CrtState *crt = crt_create(W, H, &cfg);

    /* --- 1+5. run a representative sample of scenes end-to-end --- */
    const char *sample[] = { "solids", "plasma", "mandelbrot", "demoscene",
                             "hyperbolic", "credits", "bootscreen", "life" };
    int all_finite = 1, ran = 0;
    for (unsigned s = 0; s < sizeof(sample)/sizeof(sample[0]); ++s) {
        /* find the scene by name */
        int idx = -1;
        for (int i = 0; i < nsc; ++i)
            if (strcmp(scene_name_at(i), sample[s]) == 0) { idx = i; break; }
        if (idx < 0) continue;   /* scene not present in this build */
        Scene *sc = scene_create(idx);
        if (!sc) continue;
        if (!run_scene(sc, crt, scene_fb, disp_fb, 6)) all_finite = 0;
        if (sc->destroy) sc->destroy(sc);
        ran++;
    }
    check("ran a sample of scenes end-to-end", ran >= 5);
    check("every pipeline frame finite & non-negative", all_finite);

    /* --- 2. PNG: render 'solids' one more frame, write PNG, validate bytes --- */
    {
        int idx = -1;
        for (int i = 0; i < nsc; ++i) if (!strcmp(scene_name_at(i),"solids")) idx=i;
        if (idx < 0) idx = 0;
        Scene *sc = scene_create(idx);
        if (sc->init) sc->init(sc, W, H);
        if (sc->update) sc->update(sc, 0.033f, 0.5f);
        if (sc->render) sc->render(sc, scene_fb);
        crt_process(crt, scene_fb, disp_fb);
        const char *pp = "/tmp/cathode_integ.png";
        int rc = image_write_png(disp_fb, pp);
        check("image_write_png returns 0", rc == 0);
        u8 *b = NULL; long len = slurp(pp, &b);
        check("PNG file non-empty", len > 8);
        if (len > 8) {
            static const u8 SIG[8] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};
            check("PNG signature correct", memcmp(b, SIG, 8) == 0);
            /* first chunk must be IHDR with our width/height */
            check("first chunk is IHDR", memcmp(b+12, "IHDR", 4) == 0);
            check("IHDR width matches", (i32)be32(b+16) == W);
            check("IHDR height matches", (i32)be32(b+20) == H);
            /* file must end with an IEND chunk (type at len-8) */
            check("ends with IEND", len >= 12 && memcmp(b+len-8, "IEND", 4) == 0);
            free(b);
        }
        if (sc->destroy) sc->destroy(sc);
    }

    /* --- 3. GIF: encode a few frames, validate GIF89a header + trailer --- */
    {
        const char *gp = "/tmp/cathode_integ.gif";
        GifWriter *g = gif_begin(gp, W, H, 6, 1);
        check("gif_begin returns writer", g != NULL);
        int gok = (g != NULL);
        if (g) {
            int idx = -1;
            for (int i = 0; i < nsc; ++i) if (!strcmp(scene_name_at(i),"plasma")) idx=i;
            if (idx < 0) idx = 0;
            Scene *sc = scene_create(idx);
            if (sc->init) sc->init(sc, W, H);
            for (int f = 0; f < 4 && gok; ++f) {
                if (sc->update) sc->update(sc, 0.033f, f*0.1f);
                if (sc->render) sc->render(sc, scene_fb);
                crt_process(crt, scene_fb, disp_fb);
                if (gif_add_frame(g, disp_fb) != 0) gok = 0;
            }
            if (gif_end(g) != 0) gok = 0;
            if (sc->destroy) sc->destroy(sc);
        }
        check("gif encode succeeded", gok);
        u8 *b = NULL; long len = slurp(gp, &b);
        check("GIF file non-empty", len > 6);
        if (len > 6) {
            check("GIF89a header", memcmp(b, "GIF89a", 6) == 0);
            check("GIF trailer 0x3B", b[len-1] == 0x3B);
            free(b);
        }
    }

    /* --- 4. WAV via the tracker-independent one-shot path --- */
    {
        const char *wp = "/tmp/cathode_integ.wav";
        const u32 sr = 22050, N = 4096;
        f32 *s = (f32 *)malloc(sizeof(f32)*N);
        for (u32 i = 0; i < N; ++i) s[i] = 0.4f * sinf((float)i * 0.06f);
        int rc = wav_write_pcm16(wp, s, N, 1, sr);
        check("wav_write_pcm16 returns 0", rc == 0);
        free(s);
        u8 *b = NULL; long len = slurp(wp, &b);
        check("WAV file non-empty", len > 44);
        if (len > 44) {
            check("RIFF/WAVE header", memcmp(b,"RIFF",4)==0 && memcmp(b+8,"WAVE",4)==0);
            check("WAV data size matches", len == 44 + (long)N*2);
            free(b);
        }
    }

    crt_destroy(crt);
    fb_destroy(scene_fb);
    fb_destroy(disp_fb);

    printf("\n%d checks, %d failures\n", checks, failures);
    if (!failures) printf("ALL PASS\n");
    return failures ? 1 : 0;
}
