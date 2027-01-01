/* test_noise.c  -  exercises the CATHODE noise module:
 *   (a) rng determinism             -  same seed reproduces the sequence
 *   (b) rng_f32 range               -  stays in [0,1) over 1e5 draws
 *   (c) rng_normal statistics       -  mean ~0, stddev ~1 over 1e5 draws
 *   (d) perlin2 continuity          -  tiny coord step => tiny output step
 *   (e) perlin/value range          -  within [-1.001, 1.001]
 *   (f) fbm2 finiteness             -  finite across a grid
 * plus sanity checks on perlin3, simplex2, fbm3, ridged2.
 */
#include "cathode/noise.h"
#include <stdio.h>
#include <math.h>
#include <float.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

static int failures = 0;
static int checks   = 0;

static void ok(const char *name) {
    checks++;
    printf("  ok   %s\n", name);
}
static void fail(const char *name, const char *why) {
    checks++;
    failures++;
    printf("  FAIL %s: %s\n", name, why);
}
#define CHECK(cond, name, why) do { if (cond) ok(name); else fail(name, why); } while (0)

/* Exhaustive oracle uses double local offsets and a sorted 7x7 set.
 * It does not share the production neighborhood or reducer. */
static u32 oracle_feature(u32 x, u32 y, u32 salt) {
    u32 v=(u32)((u64)x*0x8DA6B343ULL) ^
          (u32)((u64)y*0xD8163841ULL) ^
          (u32)((u64)salt*0x2545F491ULL);
    v=(u32)((u64)(v^(v>>15))*0x2C1B3C6DULL);
    v=(u32)((u64)(v^(v>>12))*0x297A2D39ULL);
    return (v^(v>>15))>>8;
}
static int distance_order(const void *a,const void *b) {
    const double x=*(const double*)a,y=*(const double*)b;
    return (x>y)-(x<y);
}
static u32 oracle_cell(double integer) {
    double v=fmod(integer,4294967296.0);
    if(v<0)v+=4294967296.0;
    return (u32)v;
}
static void exhaustive_cellular(f32 x,f32 y,double *f1,double *gap) {
    const double ix=floor((double)x), iy=floor((double)y);
    const double xf=(double)x-ix,yf=(double)y-iy;
    const u32 hx=oracle_cell(ix),hy=oracle_cell(iy);
    double distances[49];int n=0;
    for(int j=-3;j<=3;++j)for(int i=-3;i<=3;++i){
        const double px=(double)i+oracle_feature(hx+(u32)i,hy+(u32)j,0x1234u)/16777216.0;
        const double py=(double)j+oracle_feature(hx+(u32)i,hy+(u32)j,0x5678u)/16777216.0;
        distances[n++]=hypot(px-xf,py-yf);
    }
    qsort(distances,49,sizeof(double),distance_order);
    *f1=distances[0];*gap=distances[1]-distances[0];
}

/* Same coordinates, same outputs, one traversal versus two public
 * requests. Timing is reported as a native experiment, not a pass gate. */
static double timed_cellular(int paired, double *checksum) {
    volatile double sum=0.0;
    const clock_t start=clock();
    for(int i=0;i<32768;++i){
        const f32 x=(f32)(i%128)*.137f-5.0f,y=(f32)(i/128)*.091f-7.0f;
        f32 f1,gap;
        if(paired){
            const Worley2Sample v=worley2_sample(x,y);
            f1=v.f1;gap=v.f2_minus_f1;
        }else{
            f1=worley2(x,y);gap=worley2_f2f1(x,y);
        }
        sum+=(double)f1+(double)gap;
    }
    *checksum=sum;
    return (double)(clock()-start)/(double)CLOCKS_PER_SEC;
}

int main(void) {
    printf("== CATHODE noise module tests ==\n");

    /* ---- (a) RNG determinism ---------------------------------------- */
    {
        Rng a, b;
        rng_seed(&a, 0xDEADBEEFCAFEBABEULL);
        rng_seed(&b, 0xDEADBEEFCAFEBABEULL);
        int match = 1;
        for (int i = 0; i < 10000; ++i)
            if (rng_next(&a) != rng_next(&b)) { match = 0; break; }
        CHECK(match, "rng determinism (same seed)", "sequences diverged");

        /* Different seeds should (almost surely) differ. */
        Rng c;
        rng_seed(&c, 0xDEADBEEFCAFEBABEULL);
        Rng d;
        rng_seed(&d, 0x1234567890ABCDEFULL);
        int differ = 0;
        for (int i = 0; i < 100; ++i)
            if (rng_next(&c) != rng_next(&d)) { differ = 1; break; }
        CHECK(differ, "rng distinct seeds differ", "different seeds gave identical stream");

        /* State must not be all-zero even for seed 0 (xoshiro would stick). */
        Rng z;
        rng_seed(&z, 0);
        int nonzero = z.s[0] | z.s[1] | z.s[2] | z.s[3];
        CHECK(nonzero != 0, "rng seed 0 non-degenerate", "state is all-zero for seed 0");
    }

    /* ---- (b) rng_f32 range ------------------------------------------ */
    {
        Rng r; rng_seed(&r, 42);
        int in_range = 1;
        double sum = 0.0;
        const int N = 100000;
        for (int i = 0; i < N; ++i) {
            f32 u = rng_f32(&r);
            if (!(u >= 0.0f && u < 1.0f)) { in_range = 0; break; }
            sum += u;
        }
        CHECK(in_range, "rng_f32 in [0,1) over 1e5", "value outside [0,1)");
        double mean = sum / N;
        CHECK(fabs(mean - 0.5) < 0.01, "rng_f32 mean ~0.5", "uniform mean off");

        /* rng_range respects bounds. */
        int rng_ok = 1;
        for (int i = 0; i < 10000; ++i) {
            f32 v = rng_range(&r, -3.0f, 7.0f);
            if (!(v >= -3.0f && v < 7.0f)) { rng_ok = 0; break; }
        }
        CHECK(rng_ok, "rng_range within bounds", "value outside [lo,hi)");
    }

    /* ---- (c) rng_normal statistics ---------------------------------- */
    {
        Rng r; rng_seed(&r, 7);
        const int N = 100000;
        double sum = 0.0, sumsq = 0.0;
        int finite = 1;
        for (int i = 0; i < N; ++i) {
            f32 g = rng_normal(&r);
            if (!isfinite(g)) { finite = 0; break; }
            sum += g;
            sumsq += (double)g * g;
        }
        CHECK(finite, "rng_normal all finite", "produced NaN/Inf");
        double mean = sum / N;
        double var  = sumsq / N - mean * mean;
        double sd   = sqrt(var);
        CHECK(fabs(mean) < 0.02, "rng_normal mean ~0", "mean too far from 0");
        CHECK(fabs(sd - 1.0) < 0.03, "rng_normal stddev ~1", "stddev too far from 1");
    }

    /* ---- (d) perlin2 continuity ------------------------------------- */
    {
        int cont = 1;
        f32 worst = 0.0f;
        for (int i = 0; i < 500; ++i) {
            f32 x = (f32)i * 0.137f - 20.0f;
            f32 y = (f32)i * 0.091f + 3.0f;
            f32 d = fabsf(perlin2(x, y) - perlin2(x + 1e-4f, y));
            if (d > worst) worst = d;
            if (d > 1e-2f) { cont = 0; break; }
        }
        CHECK(cont, "perlin2 continuity (dx=1e-4)", "large jump for tiny step");
        printf("       (perlin2 worst delta over dx=1e-4: %.3e)\n", worst);
    }

    /* ---- (e) perlin/value ranges ------------------------------------ */
    {
        int rng_ok = 1;
        f32 pmin = 1e9f, pmax = -1e9f, vmin = 1e9f, vmax = -1e9f;
        for (int gx = 0; gx < 120; ++gx) {
            for (int gy = 0; gy < 120; ++gy) {
                f32 x = (f32)gx * 0.13f - 5.3f;
                f32 y = (f32)gy * 0.17f + 2.1f;
                f32 p = perlin2(x, y);
                f32 v = noise2(x, y);
                if (p < pmin) pmin = p; if (p > pmax) pmax = p;
                if (v < vmin) vmin = v; if (v > vmax) vmax = v;
                if (p < -1.001f || p > 1.001f) rng_ok = 0;
                if (v < -1.001f || v > 1.001f) rng_ok = 0;
            }
        }
        CHECK(rng_ok, "perlin2/value within [-1.001,1.001]", "out of expected range");
        printf("       (perlin2 range [%.4f, %.4f]; value range [%.4f, %.4f])\n",
               pmin, pmax, vmin, vmax);

        /* perlin3 + simplex2 range as well. */
        int p3ok = 1, s2ok = 1;
        f32 p3min=1e9f,p3max=-1e9f, s2min=1e9f,s2max=-1e9f;
        for (int gx = 0; gx < 60; ++gx)
            for (int gy = 0; gy < 60; ++gy)
                for (int gz = 0; gz < 6; ++gz) {
                    f32 x=(f32)gx*0.21f, y=(f32)gy*0.19f, z=(f32)gz*0.33f;
                    f32 p = perlin3(x, y, z);
                    if (p<p3min)p3min=p; if(p>p3max)p3max=p;
                    if (p < -1.001f || p > 1.001f) p3ok = 0;
                    f32 sx = simplex2(x, y);
                    if (sx<s2min)s2min=sx; if(sx>s2max)s2max=sx;
                    if (sx < -1.001f || sx > 1.001f) s2ok = 0;
                }
        CHECK(p3ok, "perlin3 within [-1.001,1.001]", "out of range");
        CHECK(s2ok, "simplex2 within [-1.001,1.001]", "out of range");
        printf("       (perlin3 range [%.4f, %.4f]; simplex2 range [%.4f, %.4f])\n",
               p3min, p3max, s2min, s2max);
    }

    /* ---- (f) fbm2/fbm3/ridged2 finiteness --------------------------- */
    {
        int finite = 1;
        f32 fmin=1e9f, fmax=-1e9f;
        for (int gx = 0; gx < 128; ++gx) {
            for (int gy = 0; gy < 128; ++gy) {
                f32 x = (f32)gx * 0.05f;
                f32 y = (f32)gy * 0.05f;
                f32 f = fbm2(x, y, 6, 2.0f, 0.5f);
                if (!isfinite(f)) { finite = 0; break; }
                if (f<fmin)fmin=f; if(f>fmax)fmax=f;
                if (!isfinite(fbm3(x, y, x - y, 5, 2.0f, 0.5f))) { finite = 0; break; }
                if (!isfinite(ridged2(x, y, 5, 2.0f, 0.5f)))     { finite = 0; break; }
            }
            if (!finite) break;
        }
        CHECK(finite, "fbm2/fbm3/ridged2 finite on grid", "produced NaN/Inf");
        printf("       (fbm2 range [%.4f, %.4f])\n", fmin, fmax);

        /* fbm2 should itself be bounded in ~[-1,1] since we normalize. */
        CHECK(fmin >= -1.001f && fmax <= 1.001f, "fbm2 bounded [-1,1]", "fbm2 exceeded normalized range");

        /* Coherence: fbm should be deterministic (pure function). */
        CHECK(fbm2(1.23f, 4.56f, 4, 2.0f, 0.5f) == fbm2(1.23f, 4.56f, 4, 2.0f, 0.5f),
              "fbm2 deterministic", "same input gave different output");

        /* ridged2 non-negative by construction. */
        int rge = 1;
        for (int i = 0; i < 2000; ++i) {
            f32 x = (f32)i * 0.037f, y = (f32)i * 0.053f;
            f32 rr = ridged2(x, y, 5, 2.0f, 0.5f);
            if (rr < -1e-4f || rr > 1.001f) { rge = 0; break; }
        }
        CHECK(rge, "ridged2 within [0,1]", "ridged out of range");
    }


    /* Large finite binary32 coordinates are whole multiples of 256. The
     * periodic gradient lattice still has a well-defined wrapped cell.
     * The out-of-range conversion must not execute; UBSan is enabled
     * specifically for this native test binary. */
    {
        static const f32 far[]={0x1p31f,-0x1p31f,-0x1p32f,0x1p80f,-0x1p80f,FLT_MAX,-FLT_MAX,0x1p30f,-0x1p30f};
        int periodic=1;
        const f32 y=.37f,z=-.29f;
        for(size_t i=0;i<sizeof(far)/sizeof(far[0]);++i){
            f32 p2=perlin2(far[i],y),p3=perlin3(far[i],y,z);
            f32 q2=perlin2(y,far[i]),q3=perlin3(y,z,far[i]);
            f32 results[]={p2,p3,q2,q3};
            for(size_t k=0;k<sizeof(results)/sizeof(results[0]);++k){
                u32 bits;memcpy(&bits,&results[k],sizeof(bits));
                if((bits&0x7f800000u)==0x7f800000u)periodic=0;
            }
            if(fabsf(p2-perlin2(0,y))>1e-6f||fabsf(p3-perlin3(0,y,z))>1e-6f||
               fabsf(q2-perlin2(y,0))>1e-6f||fabsf(q3-perlin3(y,z,0))>1e-6f)periodic=0;
        }
        CHECK(periodic,"large finite gradient coordinates retain periodic lattice","wrapped value differs");
        static const u32 invalid_bits[]={0x7f800000u,0xff800000u,0x7fc00001u};
        int neutral=1;
        for(size_t i=0;i<sizeof(invalid_bits)/sizeof(invalid_bits[0]);++i){
            f32 bad;
            memcpy(&bad,&invalid_bits[i],sizeof(bad));
            f32 values[]={perlin2(bad,y),perlin2(y,bad),
                          perlin3(bad,y,z),perlin3(y,bad,z),perlin3(y,z,bad)};
            for(size_t j=0;j<sizeof(values)/sizeof(values[0]);++j){
                u32 bits;memcpy(&bits,&values[j],sizeof(bits));
                if(bits!=0u)neutral=0;
            }
        }
        CHECK(neutral,"nonfinite gradient coordinates return neutral zero","nonfinite result was not zero");
    }
    /* Independent unsigned lattice hash controls at represented integer
     * coordinates. Distances computed independently in cell-local space. */
    {
        const f32 coords[]={0x1p31f,-0x1p31f,0x1p32f,0x1p80f,FLT_MAX,0x1p30f,-0x1p30f};
        const int which[]={0,0,1,1,1,2,3};
        const f32 expected[4][3]={
            {0.980620980263f,0.264355670750f,0.173701138523f},
            {-1.00000000000f,0.337576102573f,0.426413376194f},
            {-0.00968956947327f,0.719518327402f,0.0933229209481f},
            {-0.0290989875793f,0.395791033093f,0.118035509044f}
        };
        int hashes=1;
        for(size_t i=0;i<sizeof(coords)/sizeof(coords[0]);++i){
            int k=which[i];f32 x=coords[i];
            if(fabsf(noise2(x,0)-expected[k][0])>1e-6f ||
               fabsf(worley2(x,0)-expected[k][1])>1e-6f ||
               fabsf(worley2_f2f1(x,0)-expected[k][2])>1e-6f)hashes=0;
        }
        CHECK(hashes,"hashed value/cellular lattice wraps modulo 2^32 without losing feature offsets","incorrect wrapped lattice");
        CHECK(simplex2(0x1p31f,0)==0.0f&&simplex2(-FLT_MAX,FLT_MAX)==0.0f,
              "simplex rejects unsupported skewed lattice coordinates","non-neutral extreme simplex");
        const u32 invalid[]={0x7f800000u,0xff800000u,0x7fc00001u};
        int neutral=1;
        for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i){
            f32 bad;memcpy(&bad,&invalid[i],sizeof(bad));
            f32 v[]={noise2(bad,.25f),noise2(.25f,bad),simplex2(bad,.25f),
                simplex2(.25f,bad),worley2(bad,.25f),worley2(.25f,bad),
                worley2_f2f1(bad,.25f),worley2_f2f1(.25f,bad)};
            for(size_t j=0;j<sizeof(v)/sizeof(v[0]);++j){u32 bits;memcpy(&bits,&v[j],sizeof(bits));if(bits!=0)neutral=0;}
        }
        CHECK(neutral,"nonfinite value/simplex/cellular inputs return neutral zero","nonfinite coordinate not rejected");
    }
    /* The second ring (offset +/-2) can win over all 3x3 points. */
    {
        const f32 targets[][2]={{3.125f,-8.0f},{-92.0f,-85.0f},{42.0f,-27.0f},{-3.0f,-14.0f},
                                {0x1p31f,.375f},{-0x1p31f,-.25f},{FLT_MAX,-FLT_MAX},{65536.0f,.5f}};
        int exact_targets=1, nearest_misses=0, gap_misses=0;
        double worst_f1=0,worst_gap=0;
        for(size_t i=0;i<sizeof(targets)/sizeof(targets[0]);++i){
            const f32 x=targets[i][0],y=targets[i][1]; double f1,gap;
            exhaustive_cellular(x,y,&f1,&gap);
            const double e1=fabs(worley2(x,y)-f1),eg=fabs(worley2_f2f1(x,y)-gap);
            printf("       cellular target (%g,%g): F1 %.9g / %.9g; gap %.9g / %.9g\n",
                   x,y,worley2(x,y),f1,worley2_f2f1(x,y),gap);
            if(e1>2e-5||eg>2e-5)exact_targets=0;
        }
        for(int y=-12;y<=12;++y)for(int x=-12;x<=12;++x)
            for(int sy=0;sy<8;++sy)for(int sx=0;sx<8;++sx){
                const f32 px=(f32)x+(f32)sx/8.0f,py=(f32)y+(f32)sy/8.0f;
                double f1,gap;exhaustive_cellular(px,py,&f1,&gap);
                const double e1=fabs(worley2(px,py)-f1),eg=fabs(worley2_f2f1(px,py)-gap);
                if(e1>2e-5)nearest_misses++;
                if(eg>2e-5)gap_misses++;
                if(e1>worst_f1)worst_f1=e1;if(eg>worst_gap)worst_gap=eg;
            }
        printf("       40000 exhaustive cellular queries: nearest misses=%d gap misses=%d worst=(%.9g,%.9g)\n",
               nearest_misses,gap_misses,worst_f1,worst_gap);
        CHECK(exact_targets,"cellular outer-ring nearest and second-nearest fixtures","distance disagrees with exhaustive oracle");
        CHECK(nearest_misses==0&&gap_misses==0,"40000 cellular queries agree with exhaustive oracle","omitted candidate points");
    }
    {
        int same=1;
        for(int i=0;i<32768;++i){
            const f32 x=(f32)(i%128)*.137f-5.0f,y=(f32)(i/128)*.091f-7.0f;
            const Worley2Sample v=worley2_sample(x,y);
            if(v.f1!=worley2(x,y)||v.f2_minus_f1!=worley2_f2f1(x,y))same=0;
        }
        double separate[5],paired[5],a,b;
        for(int i=0;i<5;++i){
            if(i%2){paired[i]=timed_cellular(1,&b);separate[i]=timed_cellular(0,&a);}
            else{separate[i]=timed_cellular(0,&a);paired[i]=timed_cellular(1,&b);}
            if(a!=b)same=0;
        }
        qsort(separate,5,sizeof(double),distance_order);
        qsort(paired,5,sizeof(double),distance_order);
        CHECK(same,"paired cellular distances match both wrappers on 32768 queries","paired API changed the result");
        printf("       cellular matched 32768-query CPU medians: separate %.6f s, paired %.6f s, ratio %.3f\n",
               separate[2],paired[2],paired[2]>0?separate[2]/paired[2]:0.0);
    }
    printf("\n%d checks, %d failures\n", checks, failures);
    if (failures == 0) printf("ALL PASS \xE2\x9C\x93\n");
    return failures ? 1 : 0;
}
