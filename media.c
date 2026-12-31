#define COBJMACROS
#include "media.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <wchar.h>
#include "nv12.h"

/* Resolve once on first use. A cancelled reader may finish on a worker after
   the UI has already opened another URL, so keep the modules mapped. */
#define PLATFORM(X) X(MFStartup) X(MFShutdown) X(MFCreateAttributes) X(MFCreateMediaType) X(MFCreateWaveFormatExFromMFMediaType)
#define COM_API(X) X(CoInitializeEx) X(CoUninitialize) X(CoTaskMemFree) X(PropVariantClear)
#define AUDIO(X) X(waveOutOpen) X(waveOutPrepareHeader) X(waveOutWrite) X(waveOutUnprepareHeader) \
    X(waveOutReset) X(waveOutPause) X(waveOutRestart) X(waveOutClose) X(waveOutGetPosition)
#define DECLARE(fn) static __typeof__(&fn) p##fn;
PLATFORM(DECLARE)
COM_API(DECLARE)
AUDIO(DECLARE)
DECLARE(MFCreateSourceReaderFromURL)
DECLARE(MFCreateSourceReaderFromByteStream)
static HRESULT (WINAPI *wrap_stream)(IStream *,IMFByteStream **);
static HRESULT load(void) {
    static HRESULT result=S_FALSE;
    if (result!=S_FALSE) return result;
    result=HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
#define RESOLVE(fn) if (!(p##fn=(void *)GetProcAddress(dll,#fn))) return result;
    HMODULE dll=LoadLibraryExW(L"mfplat.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return result;
    PLATFORM(RESOLVE)
    wrap_stream=(void *)GetProcAddress(dll,"MFCreateMFByteStreamOnStream");
    dll=LoadLibraryExW(L"mfreadwrite.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return result;
    RESOLVE(MFCreateSourceReaderFromURL)
    RESOLVE(MFCreateSourceReaderFromByteStream)
    dll=LoadLibraryExW(L"winmm.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return result;
    AUDIO(RESOLVE)
    dll=LoadLibraryExW(L"ole32.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return result;
    COM_API(RESOLVE)
    return result=S_OK;
}

enum { SLOTS=16, LEAD=160 };
#define VIDEO MF_SOURCE_READER_FIRST_VIDEO_STREAM
#define AUDIO_ID MF_SOURCE_READER_FIRST_AUDIO_STREAM
typedef struct {
    SRWLOCK lock;
    LONG refs;
    HWND win;
    HANDLE wake,thread;
    BOOL stop,ready,paused,ended,muted;
    int volume;
    LONGLONG pos,duration,seek;
    HRESULT error;
    const WCHAR *video,*audio;
    BITMAPINFO bitmap;
    BYTE *pixels;
    BOOL frame;
    IStream *source;
    WCHAR url[];
} Player;
/* Only the decoder thread touches the COM objects and waveOut headers. */
typedef struct {
    IMFSourceReader *reader;
    HWAVEOUT wave;
    WAVEHDR slots[SLOTS];
    unsigned next;
    DWORD rate,hz;
    int pitch,rows;
    BOOL nv12,bt709,full;
    IMFSample *sample;
    LONGLONG video_at,audio_until,bytes_queued;
    BOOL video_end,audio_end;
} Decoder;
static Player *current;
static HRESULT last_error;
static int volume=75;
#ifdef BRISA_MEDIA_TEST_MUTED
static BOOL muted=TRUE;
#else
static BOOL muted;
#endif

static void drop(Player *p) {
    if (InterlockedDecrement(&p->refs)) return;
    if (p->wake) CloseHandle(p->wake);
    if (p->source) IStream_Release(p->source);
    free(p->pixels);
    free(p);
}

static HRESULT stream(Decoder *d,DWORD id,IMFMediaType **out,GUID *codec) {
    IMFMediaType *t=NULL;
    HRESULT hr=IMFSourceReader_GetNativeMediaType(d->reader,id,0,&t);
    if (hr==MF_E_INVALIDSTREAMNUMBER) return S_FALSE;
    if (FAILED(hr)) return hr;
    hr=IMFMediaType_GetGUID(t,&MF_MT_SUBTYPE,codec);
    IMFMediaType_Release(t);
    if (SUCCEEDED(hr)) hr=IMFSourceReader_SetStreamSelection(d->reader,id,TRUE);
    if (SUCCEEDED(hr)) hr=pMFCreateMediaType(&t);
    if (FAILED(hr)) return hr;
    hr=IMFMediaType_SetGUID(t,&MF_MT_MAJOR_TYPE,id==VIDEO?&MFMediaType_Video:&MFMediaType_Audio);
    const GUID *format=id==VIDEO?(d->nv12?&MFVideoFormat_NV12:&MFVideoFormat_RGB32):&MFAudioFormat_PCM;
    if (SUCCEEDED(hr)) hr=IMFMediaType_SetGUID(t,&MF_MT_SUBTYPE,format);
    if (SUCCEEDED(hr)) hr=IMFSourceReader_SetCurrentMediaType(d->reader,id,NULL,t);
    IMFMediaType_Release(t);
    if (SUCCEEDED(hr)) hr=IMFSourceReader_GetCurrentMediaType(d->reader,id,out);
    return hr;
}

static BOOL surface(Decoder *d,IMFMediaType *t,int w,int h) {
    UINT32 stride=0;
    if (w<1 || h<1 || w>4096 || h>4096) return FALSE;
    IMFMediaType_GetUINT32(t,&MF_MT_DEFAULT_STRIDE,&stride);
    if (d->nv12) {
        if (w<8 || ((w|h)&1) || (stride && (stride<(UINT32)w || stride>8192))) return FALSE;
        UINT32 matrix=0,range=0;
        if (SUCCEEDED(IMFMediaType_GetUINT32(t,&MF_MT_YUV_MATRIX,&matrix)) && matrix)
            d->bt709=matrix==MFVideoTransferMatrix_BT709;
        if (SUCCEEDED(IMFMediaType_GetUINT32(t,&MF_MT_VIDEO_NOMINAL_RANGE,&range)) && range)
            d->full=range==MFNominalRange_0_255;
        d->pitch=stride?(int)stride:w;
    } else {
        if (stride && stride!=(UINT32)(4*w) && stride!=(UINT32)(-4*w)) return FALSE;
        d->pitch=stride?(LONG)stride:-4*w;
    }
    d->rows=h;
    return TRUE;
}

static HRESULT setup(Player *p,Decoder *d) {
    IMFAttributes *attrs=NULL;
    HRESULT hr=pMFCreateAttributes(&attrs,1);
    if (FAILED(hr)) return hr;
    /* AVC from our MP4 reader already decodes to NV12. No intermediate
       RGB transform or full-size RGB sample is needed on that path. */
    d->nv12=d->bt709=p->source!=NULL;
#ifdef BRISA_TEST_NV12
    d->nv12=TRUE;
#endif
    if (!d->nv12) hr=IMFAttributes_SetUINT32(attrs,&MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE);
    if (SUCCEEDED(hr) && p->source) {
        IMFByteStream *input=NULL;
        hr=wrap_stream?wrap_stream(p->source,&input):E_NOTIMPL;
        if (SUCCEEDED(hr)) {
            IMFAttributes *meta=NULL;
            if (SUCCEEDED(IMFByteStream_QueryInterface(input,&IID_IMFAttributes,(void **)&meta))) {
                IMFAttributes_SetString(meta,&MF_BYTESTREAM_CONTENT_TYPE,L"video/mp4");
                IMFAttributes_SetString(meta,&MF_BYTESTREAM_ORIGIN_NAME,L"brisa.mp4");
                IMFAttributes_Release(meta);
            }
            hr=pMFCreateSourceReaderFromByteStream(input,attrs,&d->reader);
            IMFByteStream_Release(input);
        }
    } else if (SUCCEEDED(hr)) hr=pMFCreateSourceReaderFromURL(p->url,attrs,&d->reader);
    IMFAttributes_Release(attrs);
    if (FAILED(hr)) return hr;
    PROPVARIANT v={0};
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(d->reader,MF_SOURCE_READER_MEDIASOURCE,&MF_PD_DURATION,&v)) && v.vt==VT_UI8)
        p->duration=(LONGLONG)(v.uhVal.QuadPart/10000);
    pPropVariantClear(&v);
    hr=IMFSourceReader_SetStreamSelection(d->reader,MF_SOURCE_READER_ALL_STREAMS,FALSE);
    if (FAILED(hr)) return hr;
    GUID codec;
    IMFMediaType *t=NULL;
    hr=stream(d,VIDEO,&t,&codec);
    if (FAILED(hr)) return hr;
    if (hr==S_OK) {
        UINT64 size=0;
        IMFMediaType_GetUINT64(t,&MF_MT_FRAME_SIZE,&size);
        int w=(int)(size>>32),h=(int)size;
        BOOL ok=surface(d,t,w,h);
        IMFMediaType_Release(t);
        if (!ok) return MF_E_INVALIDMEDIATYPE;
        p->bitmap.bmiHeader=(BITMAPINFOHEADER){.biSize=sizeof(BITMAPINFOHEADER),.biWidth=w,
            .biHeight=-h,.biBitCount=32,.biPlanes=1,.biSizeImage=w*h*4};
        p->pixels=malloc(w*h*4);
        if (!p->pixels) return E_OUTOFMEMORY;
        p->video=IsEqualGUID(&codec,&MFVideoFormat_H264)?L"H.264":IsEqualGUID(&codec,&MFVideoFormat_HEVC)?L"HEVC":L"Video";
    }
    hr=stream(d,AUDIO_ID,&t,&codec);
    if (FAILED(hr)) return hr;
    if (hr==S_OK) {
        WAVEFORMATEX *fmt=NULL;
        hr=pMFCreateWaveFormatExFromMFMediaType(t,&fmt,NULL,0);
        IMFMediaType_Release(t);
        if (FAILED(hr)) return hr;
        d->rate=fmt->nAvgBytesPerSec;
        d->hz=fmt->nSamplesPerSec;
        if (!d->rate || !d->hz || fmt->wBitsPerSample!=16) hr=MF_E_INVALIDMEDIATYPE;
        else if (pwaveOutOpen(&d->wave,WAVE_MAPPER,fmt,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR) hr=MF_E_NO_AUDIO_PLAYBACK_DEVICE;
        pCoTaskMemFree(fmt);
        if (FAILED(hr)) return hr;
        p->audio=IsEqualGUID(&codec,&MFAudioFormat_AAC)?L"AAC":IsEqualGUID(&codec,&MFAudioFormat_MP3)?L"MP3":L"Audio";
    }
    return p->audio || p->video?S_OK:MF_E_INVALIDMEDIATYPE;
}

static HRESULT submit(Player *p,Decoder *d,IMFSample *sample,BOOL video) {
    IMFMediaBuffer *b=NULL;
    HRESULT hr=IMFSample_ConvertToContiguousBuffer(sample,&b);
    if (FAILED(hr)) return hr;
    BYTE *data;
    DWORD len;
    hr=IMFMediaBuffer_Lock(b,&data,NULL,&len);
    if (SUCCEEDED(hr)) {
        if (video) {
            int w=p->bitmap.bmiHeader.biWidth,h=-p->bitmap.bmiHeader.biHeight;
            DWORD needed=abs(d->pitch)*d->rows;
            if (d->nv12) needed+=needed/2;
            if (len<needed) hr=MF_E_BUFFERTOOSMALL;
            else {
                if (d->pitch<0) data+=(d->rows-1)*-d->pitch;
                AcquireSRWLockExclusive(&p->lock);
                if (d->nv12) nv12_bgrx(p->pixels,data,d->pitch,d->rows,w,h,d->bt709,d->full);
                else for (int y=0;y<h;y++) memcpy(p->pixels+y*w*4,data+y*d->pitch,w*4);
                p->frame=TRUE;
                if (!p->stop) InvalidateRect(p->win,NULL,FALSE);
                ReleaseSRWLockExclusive(&p->lock);
            }
        } else if (len) {
            WAVEHDR *h=&d->slots[d->next];
            if ((h->dwFlags&WHDR_PREPARED) && pwaveOutUnprepareHeader(d->wave,h,sizeof *h)) hr=E_FAIL;
            char *copy=FAILED(hr)?NULL:realloc(h->lpData,len);
            if (!copy) { if (SUCCEEDED(hr)) hr=E_OUTOFMEMORY; }
            else {
                *h=(WAVEHDR){.lpData=copy,.dwBufferLength=len};
                AcquireSRWLockShared(&p->lock);
                int gain=p->muted || p->stop?0:p->volume;
                ReleaseSRWLockShared(&p->lock);
                if (!gain) memset(copy,0,len);
                else if (gain==100) memcpy(copy,data,len);
                else for (DWORD i=0;i<len/2;i++) ((short *)copy)[i]=(short)(((short *)data)[i]*gain/100);
                if (pwaveOutPrepareHeader(d->wave,h,sizeof *h) || pwaveOutWrite(d->wave,h,sizeof *h)) hr=E_FAIL;
                d->next=(d->next+1)%SLOTS;
            }
        }
        IMFMediaBuffer_Unlock(b);
    }
    IMFMediaBuffer_Release(b);
    return hr;
}

static HRESULT read_one(Player *p,Decoder *d,BOOL video,LONGLONG target) {
    DWORD flags=0;
    LONGLONG stamp=0;
    IMFSample *s=NULL;
    HRESULT hr=IMFSourceReader_ReadSample(d->reader,video?VIDEO:AUDIO_ID,0,NULL,&flags,&stamp,&s);
    if (FAILED(hr)) return hr;
    if (flags&MF_SOURCE_READERF_ENDOFSTREAM) {
        if (video) d->video_end=TRUE; else d->audio_end=TRUE;
    }
    if (flags&MF_SOURCE_READERF_ERROR) hr=E_FAIL;
    else if (flags&MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
        IMFMediaType *t=NULL;
        hr=IMFSourceReader_GetCurrentMediaType(d->reader,video?VIDEO:AUDIO_ID,&t);
        if (SUCCEEDED(hr)) {
            GUID subtype;
            hr=IMFMediaType_GetGUID(t,&MF_MT_SUBTYPE,&subtype);
            if (SUCCEEDED(hr) && video) {
                UINT64 size=0;
                IMFMediaType_GetUINT64(t,&MF_MT_FRAME_SIZE,&size);
                /* H.264 typically changes the decoder surface to a multiple
                   of 16. Keep the original visible region for the window. */
                int w=(int)(size>>32),h=(int)size;
                const GUID *want=d->nv12?&MFVideoFormat_NV12:&MFVideoFormat_RGB32;
                if (!IsEqualGUID(&subtype,want) || w<p->bitmap.bmiHeader.biWidth ||
                    h<-p->bitmap.bmiHeader.biHeight || !surface(d,t,w,h)) hr=MF_E_INVALIDMEDIATYPE;
            } else if (SUCCEEDED(hr)) {
                UINT32 rate=0;
                IMFMediaType_GetUINT32(t,&MF_MT_AUDIO_AVG_BYTES_PER_SECOND,&rate);
                if (!IsEqualGUID(&subtype,&MFAudioFormat_PCM) || rate!=d->rate) hr=MF_E_INVALIDMEDIATYPE;
            }
            IMFMediaType_Release(t);
        }
    }
    if (s) {
        /* MP4 seeks may return samples from the preceding keyframe. */
        if (SUCCEEDED(hr) && stamp/10000>=target-20) {
            if (video) {
                d->video_at=stamp/10000;
                d->sample=s;
                return S_OK;
            }
            DWORD bytes=0;
            IMFSample_GetTotalLength(s,&bytes);
            d->bytes_queued+=bytes;
            d->audio_until=target+d->bytes_queued*1000/d->rate;
            hr=submit(p,d,s,FALSE);
        }
        IMFSample_Release(s);
    }
    return hr;
}

/* Prefer the actual number of samples played to elapsed wall time. Video
   without a soundtrack (including a trailing video segment) uses ticks. */
static LONGLONG clock_ms(Decoder *d,LONGLONG target,LONGLONG fallback) {
    if (d->wave && !d->audio_end) {
        MMTIME t={.wType=TIME_SAMPLES};
        if (!pwaveOutGetPosition(d->wave,&t,sizeof t)) {
            if (t.wType==TIME_SAMPLES) return target+t.u.sample*1000LL/d->hz;
            if (t.wType==TIME_BYTES) return target+t.u.cb*1000LL/d->rate;
            if (t.wType==TIME_MS) return target+t.u.ms;
        }
    }
    return fallback;
}

static LONGLONG bound_seek(LONGLONG at,LONGLONG duration) {
    if (duration) at=min(at,duration-100);
    return max(0,min(at,MAXLONGLONG/10000));
}

static HRESULT play(Player *p,Decoder *d) {
    LONGLONG pos=0,target=0,then=GetTickCount64();
    BOOL paused=FALSE,preview=TRUE;
    HRESULT hr=S_OK;
    d->video_end=!p->video;
    d->audio_end=!p->audio;
    while (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&p->lock);
        BOOL stop=p->stop,pause=p->paused;
        LONGLONG seek=p->seek;
        p->seek=-1;
        /* Publish the target before the reader can block or paused audio sleeps. */
        if (seek>=0) pos=seek=bound_seek(seek,p->duration);
        if (!p->video && !stop && (!p->ready || pos/500!=p->pos/500)) InvalidateRect(p->win,NULL,FALSE);
        p->ready=TRUE;
        p->pos=pos;
        ReleaseSRWLockExclusive(&p->lock);
        if (stop) break;
        if (seek>=0) {
            if (d->wave) pwaveOutReset(d->wave);
            if (d->sample) { IMFSample_Release(d->sample); d->sample=NULL; }
            PROPVARIANT v={.vt=VT_I8};
            v.hVal.QuadPart=seek*10000;
            static const GUID time_format={0};
            hr=IMFSourceReader_SetCurrentPosition(d->reader,&time_format,&v);
            if (FAILED(hr)) break;
            d->video_end=!p->video;
            d->audio_end=!p->audio;
            target=d->audio_until=seek;
            d->bytes_queued=0;
            preview=TRUE;
            paused=FALSE;
            then=GetTickCount64();
        }
        if (pause!=paused) {
            if (d->wave) {
                if (pause) pwaveOutPause(d->wave); else pwaveOutRestart(d->wave);
            }
            paused=pause;
            then=GetTickCount64();
        }
        LONGLONG now=GetTickCount64();
        if (!paused && !preview) pos=clock_ms(d,target,pos+min(50,now-then));
        then=now;
        if (!d->video_end && !d->sample && (!paused || preview)) {
            hr=read_one(p,d,TRUE,target);
        } else if (d->sample && (preview || d->video_at<=pos)) {
            hr=submit(p,d,d->sample,TRUE);
            IMFSample_Release(d->sample);
            d->sample=NULL;
            preview=FALSE;
        } else if (!paused && !d->audio_end && d->audio_until<pos+LEAD && !(d->slots[d->next].dwFlags&WHDR_INQUEUE)) {
            hr=read_one(p,d,FALSE,target);
            preview=FALSE;
        } else if (d->video_end && d->audio_end && !d->sample && pos>=d->audio_until) {
            AcquireSRWLockExclusive(&p->lock);
            if (p->seek<0) p->paused=p->ended=TRUE;
            ReleaseSRWLockExclusive(&p->lock);
            WaitForSingleObject(p->wake,INFINITE);
        } else WaitForSingleObject(p->wake,paused?INFINITE:8);
    }
    return hr;
}

static DWORD WINAPI decode(void *arg) {
    Player *p=arg;
    Decoder d={0};
    HRESULT hr=pCoInitializeEx(NULL,COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        hr=pMFStartup(MF_VERSION,MFSTARTUP_FULL);
        if (SUCCEEDED(hr)) {
            hr=setup(p,&d);
            if (SUCCEEDED(hr)) hr=play(p,&d);
            if (d.wave) {
                pwaveOutReset(d.wave);
                for (int i=0;i<SLOTS;i++) {
                    WAVEHDR *h=&d.slots[i];
                    if (h->dwFlags&WHDR_PREPARED) pwaveOutUnprepareHeader(d.wave,h,sizeof *h);
                    free(h->lpData);
                }
                pwaveOutClose(d.wave);
            }
            if (d.sample) IMFSample_Release(d.sample);
            if (d.reader) IMFSourceReader_Release(d.reader);
            pMFShutdown();
        }
        pCoUninitialize();
    }
    AcquireSRWLockExclusive(&p->lock);
    p->error=hr;
    if (!p->stop) InvalidateRect(p->win,NULL,FALSE);
    ReleaseSRWLockExclusive(&p->lock);
    drop(p);
    return 0;
}

static void paint(HWND win,HDC dc) {
    RECT r;
    GetClientRect(win,&r);
    Player *p=current;
    if (!p) return;
    AcquireSRWLockShared(&p->lock);
    if (p->frame && SUCCEEDED(p->error)) {
        int w=p->bitmap.bmiHeader.biWidth,h=abs(p->bitmap.bmiHeader.biHeight);
        int dw=min(r.right,MulDiv(r.bottom,w,h)),dh=min(r.bottom,MulDiv(r.right,h,w));
        int x=(r.right-dw)/2,y=(r.bottom-dh)/2;
        StretchDIBits(dc,x,y,dw,dh,0,0,w,h,p->pixels,&p->bitmap,DIB_RGB_COLORS,SRCCOPY);
        int saved=SaveDC(dc);
        ExcludeClipRect(dc,x,y,x+dw,y+dh);
        FillRect(dc,&r,GetStockObject(BLACK_BRUSH));
        if (saved) RestoreDC(dc,saved);
        ReleaseSRWLockShared(&p->lock);
    } else {
        ReleaseSRWLockShared(&p->lock);
        WCHAR text[180];
        media_status(text,180);
        FillRect(dc,&r,GetStockObject(BLACK_BRUSH));
        SetTextColor(dc,RGB(220,230,235)); SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,text,-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
    }
}

static LRESULT CALLBACK window(HWND win,UINT msg,WPARAM w,LPARAM l) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: SetFocus(GetParent(win)); media_key(VK_SPACE); return 0;
    case WM_SIZE: InvalidateRect(win,NULL,FALSE); return 0;
    case WM_PRINTCLIENT: paint(win,(HDC)w); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc=BeginPaint(win,&ps);
        paint(win,dc);
        EndPaint(win,&ps);
        return 0;
    }
    }
    return DefWindowProcW(win,msg,w,l);
}

void media_close(void) {
    Player *p=current;
    current=NULL;
    last_error=S_OK;
    if (!p) return;
    AcquireSRWLockExclusive(&p->lock);
    p->stop=TRUE;
    ReleaseSRWLockExclusive(&p->lock);
    if (p->wake) SetEvent(p->wake);
    if (p->win) DestroyWindow(p->win);
    if (p->thread) {
        WaitForSingleObject(p->thread,100);
        CloseHandle(p->thread);
    }
    drop(p);
}

static BOOL web_url(const WCHAR *s) {
    if (!s) return FALSE;
    if (!_wcsnicmp(s,L"https://",8)) s+=8;
    else if (!_wcsnicmp(s,L"http://",7)) s+=7;
    else return FALSE;
    size_t n=wcscspn(s,L"/?#");
    if (!n || *s==L':' || wcscspn(s,L"@%")<n) return FALSE;
    for (;*s;s++) if (*s<=32 || *s==127 || *s==L'\\') return FALSE;
    return TRUE;
}

static BOOL open_player(HWND parent,RECT r,const WCHAR *url,IStream *source) {
    media_close();
    if (!IsWindow(parent) || (!source && !web_url(url))) { last_error=E_INVALIDARG; return FALSE; }
    last_error=load();
    if (FAILED(last_error)) return FALSE;
    WNDCLASSW wc={.lpfnWndProc=window,.hInstance=GetModuleHandleW(NULL),
        .hCursor=LoadCursor(NULL,IDC_ARROW),.lpszClassName=L"BrisaMedia"};
    if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) {
        last_error=HRESULT_FROM_WIN32(GetLastError()); return FALSE;
    }
    Player *p=calloc(1,sizeof *p+(wcslen(url)+1)*sizeof(WCHAR));
    if (!p) { last_error=E_OUTOFMEMORY; return FALSE; }
    wcscpy(p->url,url);
    if (source) { IStream_AddRef(source); p->source=source; }
    current=p;
    p->volume=volume; p->muted=muted; p->seek=-1;
    p->wake=CreateEventW(NULL,FALSE,FALSE,NULL);
    if (p->wake) p->win=CreateWindowW(wc.lpszClassName,NULL,WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,
        r.left,r.top,max(0,r.right-r.left),max(0,r.bottom-r.top),parent,NULL,wc.hInstance,NULL);
    p->refs=2;
    if (p->win) p->thread=CreateThread(NULL,0,decode,p,0,NULL);
    if (p->thread) return TRUE;
    HRESULT hr=HRESULT_FROM_WIN32(GetLastError());
    p->refs=1;
    media_close();
    last_error=FAILED(hr)?hr:E_FAIL;
    return FALSE;
}

BOOL media_open(HWND parent,RECT r,const WCHAR *url) { return open_player(parent,r,url,NULL); }
BOOL media_stream(HWND parent,RECT r,IStream *source) { return open_player(parent,r,L"",source); }

BOOL media_snapshot(LONGLONG *position,BOOL *paused) {
    Player *p=current;
    if (!p || !position || !paused) return FALSE;
    AcquireSRWLockShared(&p->lock);
    BOOL ok=p->ready && !p->stop && SUCCEEDED(p->error);
    if (ok) {
        *position=p->seek>=0?p->seek:p->pos;
        *paused=p->paused;
    }
    ReleaseSRWLockShared(&p->lock);
    return ok;
}

void media_resume_at(LONGLONG position,BOOL paused) {
    Player *p=current;
    if (!p) return;
    AcquireSRWLockExclusive(&p->lock);
    /* setup owns duration until ready. A fresh reader already starts at zero. */
    if (p->ready) p->seek=bound_seek(position,p->duration);
    else p->seek=position>0?position:-1;
    p->paused=!!paused;
    p->ended=FALSE;
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->wake);
    InvalidateRect(p->win,NULL,FALSE);
}

void media_resize(RECT r) {
    if (current) MoveWindow(current->win,r.left,r.top,max(0,r.right-r.left),max(0,r.bottom-r.top),TRUE);
}

BOOL media_key(UINT vk) {
    Player *p=current;
    if (!p) return FALSE;
    BOOL handled=TRUE;
    AcquireSRWLockExclusive(&p->lock);
    if (vk==VK_UP || vk==VK_DOWN) {
        volume+=vk==VK_UP?5:-5;
        p->volume=volume=max(0,min(volume,100));
    } else if (vk=='M') p->muted=muted=!muted;
    else if (vk==VK_SPACE || vk==VK_MEDIA_PLAY_PAUSE) {
        if (p->ended) { p->ended=FALSE; p->seek=0; }
        p->paused=!p->paused;
    } else if (vk==VK_LEFT || vk==VK_RIGHT || vk==VK_HOME) {
        if (p->ready) {
            LONGLONG at=p->seek>=0?p->seek:p->pos;
            at=vk==VK_HOME?0:at+(vk==VK_LEFT?-5000:5000);
            p->seek=bound_seek(at,p->duration);
            p->ended=FALSE;
        }
    } else handled=FALSE;
    ReleaseSRWLockExclusive(&p->lock);
    if (handled) { SetEvent(p->wake); InvalidateRect(p->win,NULL,FALSE); }
    return handled;
}

void media_status(WCHAR *buf,int cap) {
    if (!buf || cap<=0) return;
    WCHAR text[180]={0};
    Player *p=current;
    if (p) AcquireSRWLockShared(&p->lock);
    HRESULT hr=p?p->error:last_error;
    if (FAILED(hr)) swprintf(text,180,L"Media error 0x%08lX",(DWORD)hr);
    else if (p && !p->ready) lstrcpyW(text,L"Loading media...");
    else if (p) {
        const WCHAR *state=p->ended?L"End":p->paused?L"Paused":L"Playing";
        LONGLONG ds=p->pos/100,s=p->duration/1000;
        WCHAR size[40]={0};
        if (p->video) swprintf(size,40,L" %ldx%d",p->bitmap.bmiHeader.biWidth,abs(p->bitmap.bmiHeader.biHeight));
        swprintf(text,180,L"%ls · %ls%ls%ls%ls · %lld:%02lld.%lld / %lld:%02lld · %ls%d%%",
            state,p->video?p->video:L"",p->video && p->audio?L"/":L"",p->audio?p->audio:L"",size,
            ds/600,ds/10%60,ds%10,s/60,s%60,muted?L"M ":L"",volume);
    }
    if (p) ReleaseSRWLockShared(&p->lock);
    lstrcpynW(buf,text,cap);
}
