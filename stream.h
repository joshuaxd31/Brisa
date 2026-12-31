#pragma once
#include <windows.h>

typedef struct Stream Stream;
/* Stream implements IStream; the UI and the decoder each own a reference. */
typedef Stream *(*StartStream)(const WCHAR *id,WCHAR *error,
                              const volatile LONG *generation,LONG token,void (*job)(HANDLE));
typedef void (*EndStream)(Stream *s);
typedef void (*ReadStream)(Stream *s,LONG *video,LONG *audio,LONG64 *bytes);
typedef const WCHAR *(*StreamProblem)(Stream *s);
