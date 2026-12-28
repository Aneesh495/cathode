/* blur_ref.c  -  C reference + kernel builder for the NEON separable blur. */
#include "cathode/blur.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

int blur_gaussian_kernel(float *ker, int r, float sigma){
    if (r<0) r=0; if (r>15) r=15;
    /* Inspect the IEEE binary32 representation: fast-math may assume
     * floating-point comparisons never receive NaN. */
    uint32_t bits;
    memcpy(&bits,&sigma,sizeof bits);
    if ((bits & UINT32_C(0x80000000)) || bits==0 || bits>UINT32_C(0x7f800000))
        sigma=(float)r*0.5f+0.5f;
    /* The center has exact unnormalized weight 1 even when sigma^2
     * underflows. In that limit all noncentral taps round to zero. */
    const float denom=2.0f*sigma*sigma;
    ker[0]=1.0f;
    float sum=1.0f;
    for (int k=1;k<=r;++k){
        ker[k]=denom==0.0f?0.0f:expf(-(float)(k*k)/denom);
        sum += 2.0f*ker[k];   /* symmetric: each side counted */
    }
    for (int k=0;k<=r;++k) ker[k]/=sum;
    return r;
}

void blur_h_ref(float *dst, const float *src, int w, int h, const float *ker, int r){
    for (int y=0;y<h;++y){
        const float *row=&src[(size_t)y*w];
        float *out=&dst[(size_t)y*w];
        for (int x=0;x<w;++x){
            float acc=ker[0]*row[x];
            for (int k=1;k<=r;++k){
                int lo=x-k; if(lo<0)lo=0;
                int hi=x+k; if(hi>w-1)hi=w-1;
                acc += ker[k]*(row[lo]+row[hi]);
            }
            out[x]=acc;
        }
    }
}

void blur_v_ref(float *dst, const float *src, int w, int h, const float *ker, int r){
    for (int y=0;y<h;++y){
        for (int x=0;x<w;++x){
            float acc=ker[0]*src[(size_t)y*w+x];
            for (int k=1;k<=r;++k){
                int lo=y-k; if(lo<0)lo=0;
                int hi=y+k; if(hi>h-1)hi=h-1;
                acc += ker[k]*(src[(size_t)lo*w+x]+src[(size_t)hi*w+x]);
            }
            dst[(size_t)y*w+x]=acc;
        }
    }
}
