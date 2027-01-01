/* ==========================================================================
 * scene_terrain.c  -  flight over an infinite scrolling fractal landscape.
 * A heightfield generated with fbm/ridged noise scrolls under the camera;
 * rasterized with altitude/slope coloring and distance fog.
 * ========================================================================== */
#include "cathode/terrain.h"
#include "cathode/tui.h"
#include "cathode/raster.h"
#include "cathode/noise.h"
#include "cathode/framebuffer.h"
#include "cathode/vec.h"
#include "threadpool.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#define GRID 96

typedef struct {
    Mesh *mesh;
    f32 *h;             /* GRID*GRID heights */
    i32 w,ht; f32 t;
    f32 speed, rough, alt;
    ThreadPool *pool;
    RasterWorkspace *workspace;
    enum { TERRAIN_SERIAL, TERRAIN_SCAN, TERRAIN_CACHED, TERRAIN_TABLE } mode;
    RasterBandProfile last_profile;
    u32 last_batches;
    u64 height_samples;
    f32 built_t,built_speed,built_rough;
    int built_valid;
} TerrainState;

static f32 sample_height(f32 x, f32 z, f32 rough){
    /* ridged mountains + rolling fbm hills */
    f32 r = ridged2(x*0.15f, z*0.15f, 6, 2.0f, 0.5f);
    f32 hills = fbm2(x*0.06f, z*0.06f, 5, 2.0f, 0.5f);
    return (r*1.6f + hills*0.6f) * rough;
}

static void rebuild(TerrainState*s){
    if(!s->h)return;
    /* A successful mesh publishes its exact height-driving inputs. Camera
     * altitude and raster mode do not change the generated geometry. */
    if(s->mesh && s->built_valid &&
       !memcmp(&s->t,&s->built_t,sizeof(f32)) &&
       !memcmp(&s->speed,&s->built_speed,sizeof(f32)) &&
       !memcmp(&s->rough,&s->built_rough,sizeof(f32)))return;
    /* domain offset scrolls forward with time to fake infinite flight */
    f32 off = s->t * s->speed;
    for (int j=0;j<GRID;++j)
        for (int i=0;i<GRID;++i){
            f32 wx=(f32)i*0.18f;
            f32 wz=(f32)j*0.18f + off;
            s->h[j*GRID+i]=sample_height(wx,wz,s->rough);
        }
    s->height_samples += (u64)GRID*GRID;
    if(!(s->mesh && mesh_update_heightfield(s->mesh,s->h,GRID,GRID,18.0f,2.2f))){
        Mesh *next=mesh_from_heightfield(s->h, GRID, GRID, 18.0f, 2.2f);
        if(!next)return; /* Keep the previous matching mesh/key, if any. */
        mesh_free(s->mesh);s->mesh=next;
    }
    s->built_t=s->t;s->built_speed=s->speed;s->built_rough=s->rough;
    s->built_valid=1;
}

static void te_init(Scene*sc,i32 w,i32 h){
    TerrainState*s=sc->state;
    /* Reinitializing a scene also drops prior resources and mode state. */
    tp_destroy(s->pool);raster_workspace_destroy(s->workspace);mesh_free(s->mesh);free(s->h);
    s->w=w;s->ht=h;s->t=0;
    s->speed=3.0f; s->rough=1.0f; s->alt=3.5f;
    s->h=malloc(sizeof(f32)*GRID*GRID);
    s->mesh=NULL;
    s->pool=NULL; s->workspace=NULL; s->mode=TERRAIN_SERIAL;
    memset(&s->last_profile,0,sizeof(s->last_profile));s->last_batches=0;s->height_samples=0;s->built_valid=0;
    sc->description="Flight over an infinite fractal landscape (Enter: row bands; P: geometry modes)";
    rebuild(s);
}
static void te_update(Scene*sc,f32 dt,f32 t){ (void)dt; TerrainState*s=sc->state; s->t=t; rebuild(s); }

static void te_render(Scene*sc, Framebuffer*fb){
    TerrainState*s=sc->state;
    Color3 sky=col3(0.5f,0.65f,0.9f);
    /* sky gradient */
    for (i32 y=0;y<fb->h;++y){
        f32 tt=(f32)y/fb->h;
        Color3 c=col_lerp(col3(0.35f,0.55f,0.95f), col3(0.8f,0.85f,0.95f), tt*0.7f);
        for (i32 x=0;x<fb->w;++x) fb_set(fb,x,y,c);
    }
    fb_clear_depth(fb,1e30f);
    RasterCtx ctx; memset(&ctx,0,sizeof(ctx));
    /* camera flies above the terrain looking forward+down */
    Vec3 eye=v3(0, s->alt, -6.0f);
    Vec3 target=v3(0, s->alt-2.0f, 2.0f);
    ctx.view=mat4_look_at(eye,target,v3(0,1,0));
    ctx.proj=mat4_perspective(60.0f*CT_DEG2RAD,(f32)fb->w/fb->h,0.1f,80.0f);
    ctx.light_dir=v3_norm(v3(0.4f,0.55f,0.3f));   /* low sun */
    ctx.light_color=col3(1.0f,0.92f,0.78f);
    ctx.ambient=col3(0.25f,0.28f,0.35f);
    ctx.cam_pos=eye; ctx.specular=0.15f; ctx.shininess=8.0f; ctx.wireframe=0;
    ctx.model=mat4_translate(v3(0,-1.0f,0));
    memset(&s->last_profile,0,sizeof(s->last_profile));
    s->last_batches=0;
    if(s->mode!=TERRAIN_SERIAL) {
        unsigned options=s->mode==TERRAIN_CACHED?RASTER_BAND_VERTEX_CACHE:
            s->mode==TERRAIN_TABLE?RASTER_BAND_VERTEX_TABLE:0;
        if(!s->workspace)s->workspace=raster_workspace_create();
        s->last_batches=raster_mesh_banded_workspace(fb,s->mesh,&ctx,s->pool,options,s->workspace,&s->last_profile);
    } else raster_mesh(fb,s->mesh,&ctx);
    (void)sky;
}
/* Keep scene navigation and CRT preset selection global. These aliases
 * retain direct scene-call compatibility while exposing separate keys in
 * the actual terminal. The pool is allocated once per scene instance. */
static void te_key(Scene*sc,int key){
    TerrainState*s=sc->state;
    if(key==KEY_ENTER || key==KEY_P) {
        if(key==KEY_ENTER && s->mode!=TERRAIN_SERIAL) s->mode=TERRAIN_SERIAL;
        else {
            if(!s->pool) s->pool=tp_create(4);
            if(s->pool && tp_threads(s->pool)>1) {
                if(key==KEY_ENTER || s->mode==TERRAIN_TABLE) s->mode=TERRAIN_SCAN;
                else if(s->mode==TERRAIN_CACHED) s->mode=TERRAIN_TABLE;
                else s->mode=TERRAIN_CACHED;
            } else s->mode=TERRAIN_SERIAL;
        }
        sc->description=s->mode==TERRAIN_TABLE?
            "Flight over an infinite fractal landscape (parallel vertex table selected)":s->mode==TERRAIN_CACHED?
            "Flight over an infinite fractal landscape (row bands active; vertex cache selected)":
            s->mode==TERRAIN_SCAN?"Flight over an infinite fractal landscape (row bands active; Enter: serial)":
            "Flight over an infinite fractal landscape (Enter: row bands; P: geometry modes)";
    } else if(key==KEY_PLUS)s->speed*=1.3f; else if(key==KEY_MINUS)s->speed/=1.3f;
    else if(key==KEY_U || key==KEY_UP)s->alt+=0.5f;
    else if(key==KEY_D || key==KEY_DOWN)s->alt-=0.5f;
    else if(key==KEY_F || key==KEY_TAB){ s->rough = s->rough>1.5f?1.0f:2.0f; }
    if(s->speed<0.3f)s->speed=0.3f; if(s->speed>15)s->speed=15;
    if(s->alt<1.5f)s->alt=1.5f; if(s->alt>10)s->alt=10;
}

int scene_terrain_raster_stats(const Scene*sc,RasterBandProfile*profile,u32*batches){
    if(!sc||!sc->name||strcmp(sc->name,"terrain")||!sc->state)return 0;
    const TerrainState*s=sc->state;
    if(profile)*profile=s->last_profile;
    if(batches)*batches=s->last_batches;
    return 1;
}

int scene_terrain_height_samples(const Scene*sc,u64*samples){
    if(!sc||!sc->name||strcmp(sc->name,"terrain")||!sc->state||!samples)return 0;
    const TerrainState*s=sc->state;
    *samples=s->height_samples;
    return 1;
}

void scene_terrain_status(const Scene*sc,char*out,size_t cap){
    if(!out||!cap)return;
    out[0]='\0';
    if(!sc||!sc->name||strcmp(sc->name,"terrain")||!sc->state)return;
    const TerrainState*s=sc->state;
    const char *label="serial";
    if(s->mode!=TERRAIN_SERIAL) {
        if(!s->last_batches)label="no-batches";
        else if(s->last_profile.vertex_table_active)label="table";
        else if(s->last_profile.vertex_cache_active)label="cached";
        else label=s->mode!=TERRAIN_SCAN?"banded-fallback":"banded";
    }
    snprintf(out,cap," rows:%s alt:%.1f rough:%.1f speed:%.1f",label,
             (double)s->alt,(double)s->rough,(double)s->speed);
}
static CrtConfig te_crt(Scene*sc){(void)sc;return crt_config_preset("broadcast");}
static void te_destroy(Scene*sc){ if(sc){ TerrainState*s=sc->state; if(s->mesh)mesh_free(s->mesh); tp_destroy(s->pool); raster_workspace_destroy(s->workspace); free(s->h); free(s); free(sc);} }

Scene *scene_terrain_create(void){
    Scene*sc=calloc(1,sizeof(Scene));
    if(!sc)return NULL;
    sc->name="terrain"; sc->description="Flight over an infinite fractal landscape (Enter: row bands; P: geometry modes)";
    sc->state=calloc(1,sizeof(TerrainState));
    if(!sc->state){free(sc);return NULL;}
    sc->init=te_init;sc->update=te_update;sc->render=te_render;sc->on_key=te_key;
    sc->destroy=te_destroy;sc->preferred_crt=te_crt;
    return sc;
}
