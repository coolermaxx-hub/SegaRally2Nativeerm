// Android port: what the files of this folder share
#pragma once
#include <atomic>
#include <string>
#include <vector>

// vk_presenter_android.cpp
extern std::atomic<bool> g_android_surface_lost;   // the screen's surface is another one since (back from the background)
extern std::atomic<bool> g_android_resize;         // g_android_output has changed
extern float g_android_output;                     // size of the picture given to the screen, 1 = every pixel
// Until the next image may be prepared: the one before the last is drawn (all: the last one too). The time it took
double android_wait_image(bool all);
void android_show_at(double seconds);              // the next image is for the first refresh from then on (qpc_seconds)
struct AndroidShown { double meant, actual, earliest; };
std::vector<AndroidShown> android_shown();         // what became of images with android_show_at, a few refreshes later
void android_events();                             // lets SDL take the system's events (main.cpp)

// ui_android.cpp
void unpack_hd_texts();   // the HD pictures' text files, from the APK to the app's own folder

// report.cpp: the log, kept in the app's own folder, and what of it is safe to paste
void report_start();                    // everything printed goes to the log from here on; offers the last run's when it broke
void report_copy();                     // to the clipboard
int report_fail(const char* what);      // tells it, with the report copied; 1
void toast(const char* text);           // a short line over the app
extern const char *const LOG_ENDED, *const LOG_RESUMED;   // lines that say the app stopped (or went on) in order
