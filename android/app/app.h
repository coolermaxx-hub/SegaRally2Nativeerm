// Android port: what main.cpp and vk_presenter_android.cpp share
#pragma once
#include <atomic>

extern std::atomic<bool> g_android_surface_lost;   // the screen's surface is another one since (back from the background)
extern float g_android_output;                     // size of the picture given to the screen, 1 = every pixel
void android_events();                             // reads SDL's events (main.cpp)
