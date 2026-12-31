#ifndef CATHODE_BENCH_MAT4_H
#define CATHODE_BENCH_MAT4_H

#include "cathode/simd.h"
#include <math.h>
#include <stdio.h>
#include <time.h>

enum { MAT4_CASES = 256, MAT4_TRIALS = 5, MAT4_REPS = 2097152 };
typedef void (*Mat4Kernel)(float *, const float *, const float *);
typedef struct {
    float a[MAT4_CASES][16], b[MAT4_CASES][16], out[MAT4_CASES][16];
} Mat4Cases;

static double mat4_clock(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static double mat4_trial(Mat4Kernel kernel, Mat4Cases *cases) {
    for (int i = 0; i < MAT4_CASES; ++i)
        kernel(cases->out[i], cases->a[i], cases->b[i]);
    double begin = mat4_clock();
    for (int i = 0; i < MAT4_REPS; ++i) {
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
    double tn[MAT4_TRIALS], tr[MAT4_TRIALS];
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
    for (int i = 0; i < MAT4_TRIALS; ++i) {
        for (int pass = 0; pass < 2; ++pass) {
            int neon = (i + pass) % 2 == 0;
            double t = mat4_trial(neon ? mat4_mul_neon : mat4_mul_ref, &c);
            if (!(t > 0.0)) return 1;
            if (neon) tn[i] = t; else tr[i] = t;
            for (int j = 0; j < MAT4_CASES; ++j)
                for (int k = 0; k < 16; ++k)
                    if (fabsf(c.out[j][k] - expected[j][k]) > 1e-5f) {
                        fprintf(stderr, "mat4 benchmark mismatch at case %d lane %d\n", j, k);
                        return 1;
                    }
        }
        printf("mat4 trial %d: NEON %.3f ms | C %.3f ms\n", i+1, tn[i]*1000.0, tr[i]*1000.0);
    }
    double n = mat4_median(tn), r = mat4_median(tr);
    printf("mat4_mul: %d distinct pairs, %d trials, %d products/trial, median NEON %.2f Mproducts/s | C %.2f Mproducts/s | %.2fx\n",
           MAT4_CASES, MAT4_TRIALS, MAT4_REPS, MAT4_REPS/n/1e6, MAT4_REPS/r/1e6, r/n);
    return 0;
}
#endif
