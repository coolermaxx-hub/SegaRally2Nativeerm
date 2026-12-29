// Android port: COM's start and end, which the picture readers call around
// Windows' PNG decoder. There is none here
#pragma once
#include <windows.h>
#define COINIT_MULTITHREADED 0
inline int CoInitializeEx(void*, unsigned) { return -1; }
inline void CoUninitialize() {}
#define SUCCEEDED(r) ((r) >= 0)
#define FAILED(r) ((r) < 0)
using HRESULT = int;
