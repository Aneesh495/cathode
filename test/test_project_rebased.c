/* Compare the portable graphics path to an independent local-coordinate oracle. */
#include "cathode/simd.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void) {
    enum { N = 129 };
    const double origins[][3] = {{0,0,0}, {65536,-65536,65536},
                                {16777216,-16777216,16777216}};
    float expected[N*3], relative[N*3], naive[N*3], screen[N*3], oracle[N*3];
    unsigned char vis[N], expected_vis[N];
    float m[16] = {0};
    m[0] = m[5] = 1.0f;
    m[10] = m[11] = -1.0f;
    for (unsigned i = 0; i < N; ++i) {
        expected[3*i] = ((int)i - 64) / 1024.0f;
        expected[3*i+1] = ((int)(i % 17) - 8) / 1024.0f;
        expected[3*i+2] = -5.0f;
    }
    project_points_ref(oracle, expected_vis, expected, N, m, 1024, 768, 1e-4f);
    for (unsigned o = 0; o < sizeof(origins)/sizeof(origins[0]); ++o) {
        double world[N*3];
        for (unsigned i=0;i<N*3;++i) {
            world[i] = origins[o][i%3] + (double)expected[i];
            /* Materialize narrowed inputs; fast-math must not optimize
             * the storage counterfactual back into double subtraction. */
            volatile float stored_world = (float)world[i];
            volatile float stored_origin = (float)origins[o][i%3];
            naive[i] = stored_world - stored_origin;
        }
        rebase_points_f64(relative, world, N, origins[o]);
        for (unsigned i=0;i<N*3;++i) assert(relative[i] == expected[i]);
        project_points_ref(screen, vis, relative, N, m, 1024, 768, 1e-4f);
        for (unsigned i=0;i<N;++i) {
            assert(vis[i] == expected_vis[i] && vis[i]);
            for (unsigned j=0;j<3;++j) assert(screen[3*i+j] == oracle[3*i+j]);
        }
        if (o == 2) {
            unsigned lost = 0;
            for (unsigned i=0;i<N;++i)
                if (expected[3*i] != 0 && naive[3*i] == 0) ++lost;
            assert(lost == N-1);
            printf("absolute float32 lost %u/%u nonzero x displacements\n",lost,N-1);
        }
    }
    /* A zero-count call must not dereference either input. */
    rebase_points_f64(NULL, NULL, 0, NULL);
    puts("camera-relative projection agrees with local oracle for all 387 points");
    return 0;
}
