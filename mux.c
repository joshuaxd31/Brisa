#include "mux.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PREFIX = 128 * 1024, PARTS = 8192 };
typedef uint64_t U64;
typedef struct { const BYTE *p; unsigned n; } Box;

static unsigned be(const BYTE *p) {
    return (unsigned)p[0]<<24 | (unsigned)p[1]<<16 | (unsigned)p[2]<<8 | p[3];
}

static U64 get_time(const BYTE *p, unsigned wide) {
    return wide ? (U64)be(p)<<32 | be(p+4) : be(p);
}

static void put(BYTE *p, unsigned n) {
    p[0]=n>>24; p[1]=n>>16; p[2]=n>>8; p[3]=n;
}

static BOOL set_time(BYTE *p, unsigned wide, U64 n) {
    if (wide) { put(p,(unsigned)(n>>32)); p+=4; }
    else if (n>UINT32_MAX) return FALSE;
    put(p,(unsigned)n);
    return TRUE;
}

static BOOL is(Box b, const char *type) {
    return b.n>=8 && !memcmp(b.p+4,type,4);
}

/* The small DASH boxes we copy must have explicit 32-bit sizes. Never walk
   beyond the last sidx: the supplied prefix may end in the middle of a box. */
static BOOL take(Box *list, Box *b) {
    if (list->n<8) return FALSE;
    unsigned n=be(list->p);
    if (n<8 || n>list->n) return FALSE;
    *b=(Box){list->p,n};
    list->p+=n; list->n-=n;
    return TRUE;
}

static BOOL scan(Box list, const char *type, Box *out) {
    Box b;
    *out=(Box){0};
    while (list.n) {
        if (!take(&list,&b)) return FALSE;
        if (is(b,type)) {
            if (out->n) return FALSE;
            *out=b;
        }
    }
    return TRUE;
}

static BOOL child(Box parent, const char *type, Box *out) {
    return parent.n>=8 && scan((Box){parent.p+8,parent.n-8},type,out) && out->n;
}

static BOOL versioned(Box b, unsigned base, unsigned extra) {
    return b.n>=base && b.p[8]<=1 && b.n==base+extra*b.p[8];
}

typedef struct {
    Box ftyp, mvhd, trak, tkhd, elst, trex, sidx;
    unsigned movie, scale, count, pos;
    U64 source, time, duration;
    BYTE *index, *last_size;
    U64 last_offset;
} Track;

static BOOL description(Box minf, unsigned audio) {
    Box stbl, stsd, config;
    unsigned start=16+(audio ? 36 : 86); /* stsd header + fixed sample entry */
    if (!child(minf,"stbl",&stbl) || !child(stbl,"stsd",&stsd) || stsd.n<start ||
        be(stsd.p+12)!=1 || be(stsd.p+16)!=stsd.n-16) return FALSE;
    const BYTE *type=stsd.p+20;
    if (audio ? memcmp(type,"mp4a",4) : (memcmp(type,"avc1",4) && memcmp(type,"avc3",4))) return FALSE;
    return scan((Box){stsd.p+start,stsd.n-start},audio ? "esds" : "avcC",&config) && config.n>=15;
}

static BOOL read_track(Track *t, const BYTE *data, size_t len, unsigned audio) {
    Box input={data,len>PREFIX ? PREFIX : (unsigned)len};
    Box moov, mvex, edts, mdia, mdhd, hdlr, minf;
    if (!data || !take(&input,&t->ftyp) || !is(t->ftyp,"ftyp") || t->ftyp.n<16 || t->ftyp.n%4 ||
        !take(&input,&moov) || !is(moov,"moov") || !take(&input,&t->sidx) || !is(t->sidx,"sidx") ||
        !child(moov,"mvhd",&t->mvhd) || !versioned(t->mvhd,108,12) ||
        !child(moov,"mvex",&mvex) || !child(mvex,"trex",&t->trex) || t->trex.n!=32 || be(t->trex.p+8) ||
        !child(moov,"trak",&t->trak) || !child(t->trak,"tkhd",&t->tkhd) || !versioned(t->tkhd,92,12) ||
        !child(t->trak,"mdia",&mdia) || !child(mdia,"mdhd",&mdhd) || !versioned(mdhd,32,12) ||
        !be(mdhd.p+20+8*mdhd.p[8]) || !child(mdia,"hdlr",&hdlr) || hdlr.n<32 ||
        memcmp(hdlr.p+16,audio ? "soun" : "vide",4) || !child(mdia,"minf",&minf) ||
        !description(minf,audio) || be(t->trex.p+16)!=1) return FALSE;

    if (!scan((Box){t->trak.p+8,t->trak.n-8},"edts",&edts)) return FALSE;
    if (edts.n) {
        if (!child(edts,"elst",&t->elst) || t->elst.n<16 || t->elst.p[8]>1 ||
            (U64)be(t->elst.p+12)*(12+8*t->elst.p[8])!=t->elst.n-16) return FALSE;
    }

    Box s=t->sidx;
    if (s.n<32 || s.p[8]>1 || s.n<32u+8*s.p[8]) return FALSE;
    unsigned wide=s.p[8], base=32+8*wide;
    unsigned id=be(t->tkhd.p+20+8*t->tkhd.p[8]);
    t->movie=be(t->mvhd.p+20+8*t->mvhd.p[8]);
    t->scale=be(s.p+16);
    t->time=get_time(s.p+20,wide);
    t->count=be(s.p+base-4)&65535;
    if (!id || be(t->trex.p+12)!=id || be(s.p+12)!=id || !t->movie || !t->scale ||
        !t->count || t->count>PARTS || base+12*t->count!=s.n) return FALSE;
    U64 skip=get_time(s.p+24+4*wide,wide);
    if (skip>INT64_MAX-PREFIX) return FALSE;
    t->source=(U64)(input.p-data)+skip;
    for (unsigned i=0;i<t->count;i++) {
        const BYTE *ref=s.p+base+12*i;
        unsigned size=be(ref), ticks=be(ref+4);
        /* Also excludes indirect (high bit set) references. */
        if (size<93 || size>MUX_FRAGMENT_LIMIT || !ticks) return FALSE;
        t->duration+=ticks;
    }
    return t->time<=INT64_MAX-t->duration;
}

static BOOL rescale(U64 n, unsigned from, unsigned to, U64 *result) {
    U64 fraction=((n%from)*to+from/2)/from;
    if (n/from>(INT64_MAX-fraction)/to) return FALSE;
    *result=n/from*to+fraction;
    return TRUE;
}

static BYTE *copy_box(BYTE **dst, Box b) {
    BYTE *p=*dst;
    memcpy(p,b.p,b.n);
    *dst+=b.n;
    return p;
}

/* tkhd and edit segment lengths use movie ticks. mdhd, edit media_time,
   tfdt and sample durations stay in the original media time base. */
static BOOL write_track(BYTE **dst, Track *t, unsigned id, unsigned movie, U64 *longest) {
    BYTE *trak=copy_box(dst,t->trak);
    BYTE *tkhd=trak+(t->tkhd.p-t->trak.p);
    unsigned wide=tkhd[8];
    put(tkhd+20+8*wide,id);
    BYTE *field=tkhd+28+8*wide;
    U64 duration=get_time(field,wide);
    BOOL known=duration && duration!=(wide ? UINT64_MAX : UINT32_MAX);
    if (!rescale(known ? duration : t->duration,known ? t->movie : t->scale,movie,&duration) ||
        !set_time(field,wide,duration)) return FALSE;
    if (duration>*longest) *longest=duration;
    if (t->elst.n && t->movie!=movie) {
        BYTE *elst=trak+(t->elst.p-t->trak.p);
        U64 end=0, previous=0, scaled;
        for (unsigned i=16;i<t->elst.n;i+=12+8*elst[8]) {
            U64 length=get_time(elst+i,elst[8]);
            if (length>INT64_MAX-end) return FALSE;
            end+=length;
            if (!rescale(end,t->movie,movie,&scaled) || !set_time(elst+i,elst[8],scaled-previous)) return FALSE;
            previous=scaled;
        }
    }
    return TRUE;
}

/* Compare rational times without overflowing a 64-bit product. On aligned
   DASH streams, sidx earliest time + accumulated durations tracks tfdt. */
static BOOL earlier(const Track *a, const Track *b) {
    U64 x=a->time/a->scale, y=b->time/b->scale;
    if (x!=y) return x<y;
    return (a->time%a->scale)*b->scale < (b->time%b->scale)*a->scale;
}

/* Each output sidx references its own track's moofs. A byte range extends
   through all intervening fragments up to the next moof of that track. */
static BOOL boundary(Track *t, U64 offset) {
    if (t->last_size) {
        U64 span=offset-t->last_offset;
        if (span>INT32_MAX) return FALSE;
        put(t->last_size,(unsigned)span);
    } else {
        unsigned wide=t->index[8];
        if (!set_time(t->index+24+4*wide,wide,offset-t->last_offset)) return FALSE;
    }
    t->last_offset=offset;
    return TRUE;
}

BOOL mux_start(Mux *out, const BYTE *v, size_t nv, const BYTE *a, size_t na) {
    Track t[2]={0};
    if (!out) return FALSE;
    *out=(Mux){0};
    if (!read_track(t,v,nv,0) || !read_track(t+1,a,na,1) || t[0].count+t[1].count>PARTS) return FALSE;
    unsigned mvex=8+t[0].trex.n+t[1].trex.n;
    unsigned moov=8+t[0].mvhd.n+t[0].trak.n+t[1].trak.n+mvex;
    out->head_size=t[0].ftyp.n+moov+t[0].sidx.n+t[1].sidx.n;
    out->count=t[0].count+t[1].count;
    out->header=malloc(out->head_size);
    out->parts=calloc(out->count,sizeof *out->parts);
    if (!out->header || !out->parts) goto fail;

    BYTE *p=out->header;
    copy_box(&p,t[0].ftyp);
    put(p,moov); memcpy(p+4,"moov",4); p+=8;
    BYTE *mvhd=copy_box(&p,t[0].mvhd);
    U64 longest=0;
    for (unsigned i=0;i<2;i++) if (!write_track(&p,t+i,i+1,t[0].movie,&longest)) goto fail;
    if (!set_time(mvhd+24+8*mvhd[8],mvhd[8],longest)) goto fail;
    put(mvhd+t[0].mvhd.n-4,3);
    put(p,mvex); memcpy(p+4,"mvex",4); p+=8;
    for (unsigned i=0;i<2;i++) {
        out->sample_size[i]=be(t[i].trex.p+24);
        put(copy_box(&p,t[i].trex)+12,i+1);
    }
    /* The index for the first fragment must be last: readers such as
       FFmpeg use first_offset == 0 to detect a complete fragment index. */
    unsigned first=earlier(t+1,t)?1:0;
    for (unsigned j=0;j<2;j++) {
        unsigned i=j?first:1-first;
        t[i].index=copy_box(&p,t[i].sidx);
        put(t[i].index+12,i+1);
        t[i].last_offset=(U64)(p-out->header);
    }
    out->size=out->head_size;
    for (unsigned i=0;i<out->count;i++) {
        unsigned k=t[0].pos==t[0].count || (t[1].pos<t[1].count && earlier(t+1,t));
        Track *s=t+k;
        if (!boundary(s,out->size)) goto fail;
        s->last_size=s->index+32+8*s->index[8]+12*s->pos++;
        unsigned size=be(s->last_size);
        if (s->source>(U64)INT64_MAX-size) goto fail;
        out->parts[i]=(Segment){s->source,out->size,size,k};
        out->size+=size;
        s->source+=size;
        s->time+=be(s->last_size+4);
    }
    if (!boundary(t,out->size) || !boundary(t+1,out->size)) goto fail;
    return TRUE;
fail:
    mux_free(out);
    return FALSE;
}

void mux_free(Mux *mux) {
    if (!mux) return;
    free(mux->header);
    free(mux->parts);
    *mux=(Mux){0};
}

/* Accept contiguous runs covering exactly one mdat. An explicit data offset
   on the first run lets us relocate the fragment without growing the moof. */
static BOOL runs(Box traf, unsigned sample_size, unsigned offset, unsigned end) {
    Box list={traf.p+8,traf.n-8}, run;
    BOOL first=TRUE;
    while (list.n) {
        if (!take(&list,&run)) return FALSE;
        if (!is(run,"trun")) continue;
        if (run.n<16 || run.p[8]>1) return FALSE;
        unsigned flags=be(run.p+8)&0xffffff, count=be(run.p+12);
        if (!count || (flags&~0xf05u) || ((flags&4) && (flags&0x400))) return FALSE;
        unsigned base=16+4*!!(flags&1)+4*!!(flags&4);
        unsigned step=4*(!!(flags&256)+!!(flags&512)+!!(flags&1024)+!!(flags&2048));
        if (base+(U64)step*count!=run.n) return FALSE;
        if (flags&1) {
            if (be(run.p+16)!=offset) return FALSE;
        } else if (first) return FALSE;
        first=FALSE;
        if (flags&512) {
            unsigned pos=base+4*!!(flags&256);
            for (unsigned i=0;i<count;i++,pos+=step) {
                unsigned n=be(run.p+pos);
                if (!n || n>end-offset) return FALSE;
                offset+=n;
            }
        } else {
            if (!sample_size || count>(end-offset)/sample_size) return FALSE;
            offset+=count*sample_size;
        }
    }
    return !first && offset==end;
}

BOOL mux_fragment(const Mux *mux, BYTE *buf, size_t len, unsigned track, unsigned number) {
    if (!mux || !buf || track>1 || len>MUX_FRAGMENT_LIMIT) return FALSE;
    Box list={buf,(unsigned)len}, moof, mfhd, traf, tfhd, tfdt, mdat;
    if (!take(&list,&moof)) return FALSE;
    if (is(moof,"styp") && !take(&list,&moof)) return FALSE;
    if (!is(moof,"moof") || !take(&list,&mdat) || !is(mdat,"mdat") || list.n ||
        !child(moof,"mfhd",&mfhd) || mfhd.n!=16 || be(mfhd.p+8) ||
        !child(moof,"traf",&traf) || !child(traf,"tfdt",&tfdt) || !versioned(tfdt,16,4) ||
        !child(traf,"tfhd",&tfhd) || tfhd.n<16 || !be(tfhd.p+12)) return FALSE;
    unsigned flags=be(tfhd.p+8);
    if (flags&~0x02003bu) return FALSE;
    unsigned pos=16+8*(flags&1)+4*!!(flags&2)+4*!!(flags&8);
    if (tfhd.n!=pos+4*!!(flags&16)+4*!!(flags&32)) return FALSE;
    if ((flags&2) && be(tfhd.p+16+8*(flags&1))!=1) return FALSE;
    unsigned size=(flags&16) ? be(tfhd.p+pos) : mux->sample_size[track];
    if (!runs(traf,size,moof.n+8,moof.n+mdat.n)) return FALSE;

    BYTE *h=buf+(tfhd.p-buf);
    if (flags&1) {
        /* Remove the absolute base_data_offset, leaving a free box so all
           original trun offsets and HTTP byte counts remain unchanged. */
        memmove(h+16,h+24,tfhd.n-24);
        put(h,tfhd.n-8);
        put(h+tfhd.n-8,8);
        memcpy(h+tfhd.n-4,"free",4);
    }
    put(h+8,(flags&~1u)|0x020000u);
    put(h+12,track+1);
    put(buf+(mfhd.p-buf)+12,number);
    return TRUE;
}
