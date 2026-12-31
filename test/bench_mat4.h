#ifndef CATHODE_BENCH_MAT4_H
#define CATHODE_BENCH_MAT4_H

#include "cathode/simd.h"
#include <math.h>
#include <stdio.h>
#include <time.h>

enum { MAT4_CASES = 256, MAT4_TRIALS = 5, MAT4_REPS = 2097152, MAT4_MAX_REPS = 536870912 };
extern void mat4_mul_neon_columns(float *, const float *, const float *);
typedef void (*Mat4Kernel)(float *, const float *, const float *);
typedef struct {
    float a[MAT4_CASES][16], b[MAT4_CASES][16], out[MAT4_CASES][16];
} Mat4Cases;

static double mat4_clock(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static double mat4_trial(Mat4Kernel kernel, Mat4Cases *cases, int reps) {
    for (int i = 0; i < MAT4_CASES; ++i)
        kernel(cases->out[i], cases->a[i], cases->b[i]);
    double begin = mat4_clock();
    for (int i = 0; i < reps; ++i) {
        unsigned j = (unsigned)i & (MAT4_CASES - 1);
        kernel(cases->out[j], cases->a[j], cases->b[j]);
        /* Both implementations expose the same complete result to the
           compiler each iteration, without adding a timed checksum. */
        __asm__ __volatile__("" : : "m"(cases->out[j]) : "memory");
    }
    return mat4_clock() - begin;
}

static double mat4_median(double x[MAT4_TRIALS]) {
    for (int i = 1; i < MAT4_TRIALS; ++i) {
        double v = x[i];
        int j = i;
        while (j && x[j-1] > v) { x[j] = x[j-1]; --j; }
        x[j] = v;
    }
    return x[MAT4_TRIALS/2];
}

static int benchmark_mat4(void) {
    _Alignas(64) Mat4Cases c;
    float expected[MAT4_CASES][16];
    double tn[MAT4_TRIALS], tr[MAT4_TRIALS], tb[MAT4_TRIALS];
    unsigned seed = 0xc0ffeeu;
    for (int j = 0; j < MAT4_CASES; ++j) {
        for (int i = 0; i < 16; ++i) {
            seed = 1664525u * seed + 1013904223u;
            c.a[j][i] = ((int)(seed >> 24) - 128) * (1.0f/64.0f);
            seed = 1664525u * seed + 1013904223u;
            c.b[j][i] = ((int)(seed >> 24) - 128) * (1.0f/64.0f);
        }
        mat4_mul_ref(expected[j], c.a[j], c.b[j]);
    }
    // Select one shared repetition count using the fastest observed trial.
    // This avoids claiming a stable comparison from only a few milliseconds.
    Mat4Kernel kernels[] = {mat4_mul_neon, mat4_mul_ref, mat4_mul_neon_columns};
    int reps = MAT4_REPS;
    for (;;) {
        double fastest = INFINITY;
        for (int k = 0; k < 3; ++k) {
            double t = mat4_trial(kernels[k], &c, reps);
            if (t < fastest) fastest = t;
        }
        if (fastest >= .100) break;
        if (reps >= MAT4_MAX_REPS) {
            fprintf(stderr, "matrix measurement failed to reach a 100ms interval\n");
            return 1;
        }
        reps *= 2;
    }
    double *times[] = {tn, tr, tb};
    for (int i = 0; i < MAT4_TRIALS; ++i) {
        for (int pass = 0; pass < 3; ++pass) {
            int k = (i + pass) % 3;
            double t = mat4_trial(kernels[k], &c, reps);
            if (!(t > 0.0)) return 1;
            times[k][i] = t;
            for (int j = 0; j < MAT4_CASES; ++j)
                for (int lane = 0; lane < 16; ++lane)
                    if (fabsf(c.out[j][lane] - expected[j][lane]) > 1e-5f) {
                        fprintf(stderr, "mat4 benchmark mismatch at case %d lane %d\n", j, lane);
                        return 1;
                    }
        }
        printf("mat4 trial %d: packed %.3f ms | C %.3f ms | column loads %.3f ms\n",
               i+1, tn[i]*1000.0, tr[i]*1000.0, tb[i]*1000.0);
    }
    double n = mat4_median(tn), r = mat4_median(tr), b = mat4_median(tb);
    printf("mat4_mul: %d distinct pairs, %d trials, %d products/trial, median packed %.2f Mproducts/s | C %.2f Mproducts/s | column loads %.2f Mproducts/s | packed/C %.2fx | packed/columns %.2fx\n",
           MAT4_CASES, MAT4_TRIALS, reps, reps/n/1e6, reps/r/1e6, reps/b/1e6, r/n, b/n);
    return 0;
}
#endif
