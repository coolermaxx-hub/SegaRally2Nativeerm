// Android port: <mmsystem.h>'s sound from memory (the achievements' chime), in android/app/audio_android.cpp
#pragma once
#include <windows.h>
#define SND_MEMORY 4
#define SND_ASYNC 1
#define SND_NODEFAULT 2
BOOL PlaySoundW(LPCWSTR wav, HINSTANCE, DWORD flags);   // (null: silence)
