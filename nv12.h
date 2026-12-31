#pragma once
#include <emmintrin.h>

/* Convert straight into the top-down GDI bitmap. Two luma rows share each
   UV row. Q6 chroma coefficients; Q7 luma keeps white at 255 for Y=235.
   Caller checks even width/height, width >= 8, and both plane lengths. */
static inline __m128i channel(__m128i y,__m128i c) {
    __m128i v=_mm_srai_epi16(_mm_adds_epi16(y,c),6);
    return _mm_packus_epi16(v,v);
}
static void nv12_bgrx(unsigned char *dst,const unsigned char *src,int pitch,int rows,
                      int width,int height,int bt709,int full) {
    const __m128i zero=_mm_setzero_si128(),center=_mm_set1_epi16(128);
    const __m128i ys=_mm_set1_epi16(full?128:149),bias=_mm_set1_epi16(32-(full?0:1192));
    const __m128i ub=_mm_set1_epi16(full?(bt709?119:113):(bt709?135:129));
    const __m128i ug=_mm_set1_epi16(full?(bt709?-12:-22):(bt709?-14:-25));
    const __m128i vg=_mm_set1_epi16(full?(bt709?-30:-46):(bt709?-34:-52));
    const __m128i vr=_mm_set1_epi16(full?(bt709?101:90):(bt709?115:102));
    const unsigned char *uv=src+pitch*rows;
    for (int line=0;line<height;line+=2,src+=2*pitch,uv+=pitch,dst+=8*width) {
        for (int x=0;;x+=8) {
            if (x>width-8) x=width-8; /* Overlap the tail; never load past a row. */
            __m128i pair=_mm_loadl_epi64((const __m128i *)(uv+x));
            __m128i u=_mm_sub_epi16(_mm_and_si128(pair,_mm_set1_epi16(255)),center);
            __m128i v=_mm_sub_epi16(_mm_srli_epi16(pair,8),center);
            u=_mm_unpacklo_epi16(u,u); v=_mm_unpacklo_epi16(v,v);
            __m128i blue=_mm_mullo_epi16(u,ub),red=_mm_mullo_epi16(v,vr);
            __m128i green=_mm_add_epi16(_mm_mullo_epi16(u,ug),_mm_mullo_epi16(v,vg));
            for (int k=0;k<2;k++) {
                __m128i y=_mm_loadl_epi64((const __m128i *)(src+x+k*pitch));
                y=_mm_mullo_epi16(_mm_unpacklo_epi8(y,zero),ys);
                y=_mm_add_epi16(_mm_srli_epi16(y,1),bias);
                __m128i bg=_mm_unpacklo_epi8(channel(y,blue),channel(y,green));
                __m128i rx=_mm_unpacklo_epi8(channel(y,red),zero);
                unsigned char *p=dst+4*(x+k*width);
                _mm_storeu_si128((__m128i *)p,_mm_unpacklo_epi16(bg,rx));
                _mm_storeu_si128((__m128i *)(p+16),_mm_unpackhi_epi16(bg,rx));
            }
            if (x==width-8) break;
        }
    }
}
