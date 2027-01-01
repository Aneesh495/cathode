#ifndef CATHODE_TERRAIN_H
#define CATHODE_TERRAIN_H

#include <stddef.h>
#include "cathode/scene.h"
#include "cathode/raster.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Format the current flight controls and observed backend after rendering.
 * The caller supplies a terrain scene. Returns an empty string otherwise. */
void scene_terrain_status(const Scene *scene, char *out, size_t capacity);
/* The most recent raster dispatch, not an estimate from the selected mode.
 * Returns zero for a non-terrain scene; the outputs may be NULL. */
int scene_terrain_raster_stats(const Scene *scene, RasterBandProfile *profile,
                               u32 *batches);

/* Cumulative height samples since initialization, including failed mesh updates. */
int scene_terrain_height_samples(const Scene *scene, u64 *samples);

#ifdef __cplusplus
}
#endif
#endif
