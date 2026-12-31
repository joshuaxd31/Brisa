/* gcc -std=c11 -Wall -Wextra -Werror -O2 mux.c tests/mux.c -o mux-test.exe
   mux-test video-prefix.mp4 audio-prefix.mp4 output.mp4
   Writes through the last consecutive complete fragment in the inputs. */
#include "../mux.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned word(const BYTE *p) {
    return (unsigned)p[0]<<24 | (unsigned)p[1]<<16 | (unsigned)p[2]<<8 | p[3];
}

static void check_index(const Mux *m, unsigned track) {
    const BYTE *p=m->header+word(m->header);
    p+=word(p);
    if (word(p+12)!=track+1) p+=word(p);
    assert(!memcmp(p+4,"sidx",4) && word(p+12)==track+1);
    unsigned base=32+8*p[8], n=word(p+base-4)&65535;
    unsigned long long offset=(p-m->header)+word(p)+word(p+base-8);
    unsigned j=0;
    for (unsigned i=0;i<m->count;i++) {
        if (m->parts[i].track!=track) continue;
        assert(j<n && m->parts[i].offset==offset);
        offset+=word(p+base+12*j++);
    }
    assert(j==n && offset==m->size);
}

static void inherited_size(void) {
    /* Two 4-byte samples. Neither tfhd nor trun specifies sample sizes. */
    BYTE part[100]={
        [3]=84,'m','o','o','f', [11]=16,'m','f','h','d',
        [27]=60,'t','r','a','f', [35]=16,'t','f','h','d', [47]=1,
        [51]=16,'t','f','d','t', [67]=20,'t','r','u','n', [75]=1,[79]=2,[83]=92,
        [87]=16,'m','d','a','t',1,2,3,4,5,6,7,8
    };
    Mux m={.sample_size={3,4}};
    BYTE copy[sizeof part]; memcpy(copy,part,sizeof part);
    assert(!mux_fragment(&m,part,sizeof part,0,3));
    assert(!mux_fragment(&m,part,MUX_FRAGMENT_LIMIT+1,1,3));
    assert(!mux_fragment(&m,part,sizeof part-1,1,3));
    assert(!memcmp(part,copy,sizeof part));
    assert(mux_fragment(&m,part,sizeof part,1,3));
    assert(word(part+20)==3 && word(part+44)==2 && !memcmp(part+92,copy+92,8));
    puts("MP4: inherited sample size, fragment bounds and track IDs passed.");
}

int main(int argc, char **argv) {
    if (argc==1) { inherited_size(); return 0; }
    if (argc!=4) return 2;
    static BYTE input[2][655360];
    size_t len[2];
    for (unsigned k=0;k<2;k++) {
        FILE *f=fopen(argv[k+1],"rb");
        if (!f) return 2;
        len[k]=fread(input[k],1,sizeof input[k],f);
        fclose(f);
    }
    Mux m;
    assert(!mux_start(&m,input[0],7,input[1],len[1]));
    assert(!mux_start(&m,input[1],len[1],input[0],len[0]));
    assert(mux_start(&m,input[0],min(len[0],131072),input[1],min(len[1],131072)));
    check_index(&m,0);
    check_index(&m,1);
    FILE *out=fopen(argv[3],"wb");
    if (!out) return 2;
    assert(fwrite(m.header,1,m.head_size,out)==m.head_size);
    unsigned long long end=m.head_size, next[2]={0};
    unsigned written[2]={0};
    BOOL complete=TRUE;
    for (unsigned i=0;i<m.count;i++) {
        Segment s=m.parts[i];
        unsigned k=s.track;
        assert(k<=1 && end==s.offset && (!next[k] || next[k]==s.source));
        end+=s.size;
        next[k]=s.source+s.size;
        if (next[k]>len[k]) complete=FALSE;
        if (!complete) continue;
        BYTE *p=input[k]+s.source;
        assert(!mux_fragment(&m,p,s.size-1,k,i+1));
        assert(!mux_fragment(&m,p,s.size,2,i+1));
        assert(mux_fragment(&m,p,s.size,k,i+1));
        assert(fwrite(p,1,s.size,out)==s.size);
        written[k]++;
    }
    assert(end==m.size && written[0] && written[1]);
    printf("%u parts, %llu bytes; wrote %u AVC + %u AAC fragments\n",m.count,m.size,written[0],written[1]);
    mux_free(&m);
    mux_free(&m);
    assert(!m.header && !m.parts && !m.count && !m.size);
    return fclose(out)!=0;
}
