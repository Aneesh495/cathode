/* ==========================================================================
 * threadpool.c  -  persistent pthread pool. Workers sleep on a condvar until a
 * batch of bands is posted, run their band, and signal completion. Reused
 * every frame to avoid thread-spawn overhead in the hot render loop.
 * ========================================================================== */
#include "threadpool.h"
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

struct ThreadPool {
    pthread_t      *threads;
    i32             n;
    pthread_mutex_t mtx;
    pthread_cond_t  work_ready;
    pthread_cond_t  work_done;
    /* current job */
    BandFn          fn;
    void           *user;
    i32             height;
    i32             next_band;   /* dynamic work-stealing index */
    i32             nbands;
    i32             active;      /* workers still running the current job */
    i32             generation;  /* bumped per job so workers detect new work */
    int             shutdown;
};

/* Each worker grabs bands off next_band until exhausted (work stealing keeps
 * all cores busy even when band cost is uneven, e.g. SDF hot spots). */
static void *worker_main(void *arg) {
    ThreadPool *tp = (ThreadPool *)arg;
    i32 seen_gen = 0;
    for (;;) {
        pthread_mutex_lock(&tp->mtx);
        while (!tp->shutdown && tp->generation == seen_gen)
            pthread_cond_wait(&tp->work_ready, &tp->mtx);
        if (tp->shutdown) { pthread_mutex_unlock(&tp->mtx); return NULL; }
        seen_gen = tp->generation;
        pthread_mutex_unlock(&tp->mtx);

        /* Consume bands. */
        i32 band_h = tp->height / tp->nbands + (tp->height % tp->nbands != 0);
        for (;;) {
            pthread_mutex_lock(&tp->mtx);
            i32 b = tp->next_band++;
            pthread_mutex_unlock(&tp->mtx);
            if (b >= tp->nbands) break;
            if (b > (tp->height - 1) / band_h) break;
            i32 y0 = b * band_h;
            i32 y1 = band_h > tp->height - y0 ? tp->height : y0 + band_h;
            tp->fn(tp->user, y0, y1);
        }

        pthread_mutex_lock(&tp->mtx);
        if (--tp->active == 0) pthread_cond_signal(&tp->work_done);
        pthread_mutex_unlock(&tp->mtx);
    }
}

ThreadPool *tp_create(i32 nthreads) {
    if (nthreads <= 0) {
        long hw = sysconf(_SC_NPROCESSORS_ONLN);
        nthreads = (hw > 0) ? (i32)hw : 4;
    }
    ThreadPool *tp = (ThreadPool *)calloc(1, sizeof(ThreadPool));
    if (!tp) return NULL;
    tp->threads = (pthread_t *)calloc((size_t)nthreads, sizeof(pthread_t));
    if (!tp->threads) { free(tp); return NULL; }
    if (pthread_mutex_init(&tp->mtx, NULL)) {
        free(tp->threads); free(tp); return NULL;
    }
    if (pthread_cond_init(&tp->work_ready, NULL)) {
        pthread_mutex_destroy(&tp->mtx); free(tp->threads); free(tp); return NULL;
    }
    if (pthread_cond_init(&tp->work_done, NULL)) {
        pthread_cond_destroy(&tp->work_ready);
        pthread_mutex_destroy(&tp->mtx); free(tp->threads); free(tp); return NULL;
    }
    for (i32 i = 0; i < nthreads; ++i) {
        if (pthread_create(&tp->threads[i], NULL, worker_main, tp)) break;
        ++tp->n;
    }
    if (!tp->n) { tp_destroy(tp); return NULL; }
    return tp;
}

void tp_destroy(ThreadPool *tp) {
    if (!tp) return;
    pthread_mutex_lock(&tp->mtx);
    tp->shutdown = 1;
    pthread_cond_broadcast(&tp->work_ready);
    pthread_mutex_unlock(&tp->mtx);
    for (i32 i = 0; i < tp->n; ++i) pthread_join(tp->threads[i], NULL);
    pthread_mutex_destroy(&tp->mtx);
    pthread_cond_destroy(&tp->work_ready);
    pthread_cond_destroy(&tp->work_done);
    free(tp->threads);
    free(tp);
}

i32 tp_threads(const ThreadPool *tp) { return tp ? tp->n : 1; }

static i32 requested_bands(const ThreadPool *tp, i32 height) {
    if (!tp) return 1;
    /* More bands than threads => finer granularity for work stealing. */
    return tp->n > height / 4 ? height : tp->n * 4;
}

i32 tp_band_height(const ThreadPool *tp, i32 height) {
    if (height <= 0) return 0;
    const i32 n=requested_bands(tp,height);
    return height / n + (height % n != 0);
}

void tp_run_bands(ThreadPool *tp, i32 height, BandFn fn, void *user) {
    if (height <= 0 || !fn) return;
    if (!tp) { fn(user, 0, height); return; }
    i32 nbands = requested_bands(tp,height);

    pthread_mutex_lock(&tp->mtx);
    tp->fn = fn; tp->user = user; tp->height = height;
    tp->nbands = nbands; tp->next_band = 0;
    tp->active = tp->n;
    tp->generation++;
    pthread_cond_broadcast(&tp->work_ready);
    while (tp->active != 0)
        pthread_cond_wait(&tp->work_done, &tp->mtx);
    pthread_mutex_unlock(&tp->mtx);
}
