/* gcc -std=c11 -Os -Wall -Wextra -Werror tests/nv12.c -o nv12-test.exe */
#include "../nv12.h"
#include <stdio.h>
#include <string.h>

/* Derive Q6 chroma weights from Kr/Kb. Accumulate in Q7 and round once. */
static int q6(double weight) {
    return (int)(64*weight+0.5);
}

static unsigned char clip(int q7) {
    int value=(q7+64)/128;
    return value<0?0:value>255?255:(unsigned char)value;
}

enum { SIDE=512, GUARD=64, CANARY=0xa5 };
static unsigned char frame[SIDE*SIDE*3/2],input[sizeof frame];
static unsigned char output[2*GUARD+4*SIDE*SIDE+8];

static int intact(const unsigned char *dst,int begin,int end) {
    for (int i=begin;i<end;i++) {
        if (dst[i]!=CANARY) {
            fprintf(stderr,"Out-of-bounds write at dst[%d]\n",i);
            return 0;
        }
    }
    return 1;
}

static int check(int w,int h,int pitch,int rows,int bt709,int full) {
    double kr=bt709?0.2126:0.299,kb=bt709?0.0722:0.114,kg=1-kr-kb;
    double scale=full?1.0:255.0/224,b=2*(1-kb)*scale,r=2*(1-kr)*scale;
    int bu=q6(b),gu=q6(b*kb/kg),gv=q6(r*kr/kg),rv=q6(r);
    int ys=(int)(128*(full?1.0:255.0/219)+0.5);
    int plane=pitch*rows,bytes=4*w*h;
    /* Exercise unaligned stores and guard the entire cropped-away area. */
    unsigned char *dst=output+GUARD+w%8;
    memcpy(input,frame,plane*3/2);
    memset(dst-GUARD,CANARY,2*GUARD+4*plane);
    nv12_bgrx(dst,input,pitch,rows,w,h,bt709,full);
    if (memcmp(input,frame,plane*3/2)) {
        fprintf(stderr,"NV12 input modified\n");
        return 0;
    }
    if (!intact(dst,-GUARD,0) || !intact(dst,bytes,4*plane+GUARD)) return 0;
    for (int y=0;y<h;y++) for (int x=0;x<w;x++) {
        const unsigned char *uv=frame+plane+(y/2)*pitch+(x/2)*2;
        int luma=frame[y*pitch+x],lum=(luma-(full?0:16))*ys;
        int u=2*(uv[0]-128),v=2*(uv[1]-128);
        unsigned char expected[4]={clip(lum+bu*u),clip(lum-gu*u-gv*v),clip(lum+rv*v),0};
        const unsigned char *got=dst+4*(y*w+x);
        if (memcmp(got,expected,4)) {
            fprintf(stderr,"(%d,%d) YUV %d,%d,%d: BGRX %d,%d,%d,%d expected %d,%d,%d,%d\n",
                    x,y,luma,uv[0],uv[1],got[0],got[1],got[2],got[3],
                    expected[0],expected[1],expected[2],expected[3]);
            return 0;
        }
    }
    return 1;
}

static int run(int w,int h,int pitch,int rows,int phase) {
    memset(frame,0x5a,pitch*rows*3/2);
    /* On a 512x512 frame the odd strides permute all 256 U and V values.
       Each 2x2 block has all four Y residues mod 4, so 64 phases exhaust YUV. */
    for (int y=0;y<h;y++) for (int x=0;x<w;x++)
        frame[y*pitch+x]=(unsigned char)(phase+37*x+62*y);
    for (int y=0;y<h/2;y++) for (int x=0;x<w/2;x++) {
        unsigned char *pair=frame+(rows+y)*pitch+2*x;
        pair[0]=(unsigned char)(128+73*x);
        pair[1]=(unsigned char)(128+151*y);
    }
    for (int bt709=0;bt709<=1;bt709++) for (int full=0;full<=1;full++) {
        if (!check(w,h,pitch,rows,bt709,full)) {
            fprintf(stderr,"%dx%d pitch=%d rows=%d phase=%d BT.%d %s\n",
                    w,h,pitch,rows,phase,bt709?709:601,full?"full":"limited");
            return 0;
        }
    }
    return 1;
}

int main(void) {
    for (int w=8;w<=38;w+=2) {
        if (!run(w,2,w,2,16) || !run(w,10,w,10,235) ||
            !run(w,10,64,10,0) || !run(w,10,w,16,255) || !run(w,10,64,16,128)) return 1;
    }
    if (!run(510,478,512,480,17)) return 1;
    for (int phase=0;phase<256;phase+=4)
        if (!run(SIDE,SIDE,SIDE,SIDE,phase)) return 1;
    puts("NV12 OK: all 256^3 YUV values per matrix/range, BGRX tails, crop and guards");
    return 0;
}
