// Android port: the few things of <windows.h> that the emulation side of the
// program (runtime.cpp and what it uses) asks for, by their Windows names.
// Only on the include path of the Android build; the Windows build never sees it.
#pragma once
#include <sys/stat.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <wctype.h>

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>

using BOOL = int;
using DWORD = unsigned long;   // (as volk.h declares the types it needs)
using UINT = uint32_t;
using LONG = int32_t;
using LONGLONG = long long;
using ULONGLONG = unsigned long long;
using LPVOID = void*;
using HANDLE = void*;
using HWND = struct HWND__*;   // (the app's window: an SDL_Window)
using HINSTANCE = struct HINSTANCE__*;
using HMONITOR = struct HMONITOR__*;
using LPCWSTR = const wchar_t*;
using LPWSTR = wchar_t*;
using BYTE = uint8_t;
using WORD = uint16_t;
using HRESULT = int32_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
struct RECT { LONG left, top, right, bottom; };
struct POINT { LONG x, y; };
inline BOOL PtInRect(const RECT* r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
struct WINDOWPLACEMENT { UINT length; };
#define WINAPI
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define INFINITE 0xFFFFFFFFu

union LARGE_INTEGER {
    struct {
        uint32_t LowPart;
        LONG HighPart;
    };
    LONGLONG QuadPart;
};

inline uint64_t sr2_monotonic_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000u + uint64_t(t.tv_nsec);
}
inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* f) { f->QuadPart = 1000000000; return TRUE; }
inline BOOL QueryPerformanceCounter(LARGE_INTEGER* c) { c->QuadPart = LONGLONG(sr2_monotonic_ns()); return TRUE; }
inline ULONGLONG GetTickCount64() { return sr2_monotonic_ns() / 1000000u; }
inline void Sleep(DWORD ms) { usleep(useconds_t(ms) * 1000u); }
inline BOOL CreateDirectoryA(const char* path, void*) { return mkdir(path, 0755) == 0; }
#define MOVEFILE_REPLACE_EXISTING 1
inline BOOL MoveFileExA(const char* from, const char* to, DWORD) { return rename(from, to) == 0; }
inline BOOL IsWindowVisible(HWND) { return TRUE; }
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
inline HANDLE GetCurrentThread() { return nullptr; }
inline BOOL SetThreadPriority(HANDLE, int p) { return setpriority(PRIO_PROCESS, 0, p < 0 ? 10 : 0) == 0; }   // (this thread's)
#define ExitProcess(code) (_Exit(int(code)))
#define _environ environ
#define localtime_s(out, in) localtime_r((in), (out))
#define _stricmp strcasecmp
#define _strnicmp strncasecmp

// Virtual key codes (bindings.cpp)
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_NUMPAD0 0x60
#define VK_NUMPAD9 0x69
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_F24 0x87
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE
#define VK_OEM_102 0xE2
#define MAPVK_VK_TO_VSC 0
inline UINT MapVirtualKeyW(UINT, UINT) { return 0; }
inline int GetKeyNameTextW(LONG, wchar_t*, int) { return 0; }
inline LPWSTR CharUpperW(LPWSTR letter) { return LPWSTR(uintptr_t(towupper(wint_t(uintptr_t(letter))))); }   // (one letter, as bindings.cpp gives it)

// The app's window and a keyboard, if there is one (android/app/main.cpp)
HWND GetForegroundWindow();
short GetAsyncKeyState(int vk);
inline short GetKeyState(int vk) { return GetAsyncKeyState(vk); }
inline DWORD GetWindowThreadProcessId(HWND, DWORD* pid) { *pid = 0; return 0; }

// GDI's fonts, for the menus (android/app/ui_android.cpp: made with stb_truetype)
using HDC = void*;
using HFONT = struct HFONT__*;
struct TEXTMETRICW { LONG tmHeight, tmAscent, tmDescent, tmInternalLeading; };
#define FW_NORMAL 400
#define FW_MEDIUM 500
#define FW_SEMIBOLD 600
#define FW_BOLD 700
#define DEFAULT_CHARSET 1
#define OUT_TT_ONLY_PRECIS 7
#define CLIP_DEFAULT_PRECIS 0
#define ANTIALIASED_QUALITY 4
#define DEFAULT_PITCH 0
HANDLE AddFontMemResourceEx(void* data, DWORD size, void*, DWORD* count);
BOOL RemoveFontMemResourceEx(HANDLE font);
HFONT CreateFontW(int height, int, int, int, int weight, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR face);
BOOL DeleteObject(HFONT font);
inline HDC CreateCompatibleDC(HDC) { static int dc; return &dc; }
inline BOOL DeleteDC(HDC) { return TRUE; }
