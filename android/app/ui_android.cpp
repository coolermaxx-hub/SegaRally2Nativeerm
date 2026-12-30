// Android port: what Windows does for the project's menus and picture packs,
// done here with SDL and stb_truetype:
// - the menus' letters (GDI: src/ui/ui_draw.cpp and the fonts of <windows.h>)
// - PNG files (WIC: src/video/image_io.cpp, Frontend::load_image)
// - the splash video (Media Foundation: src/ui/splash_video.cpp): never there,
//   so the menu shows the splash picture instead
#include <SDL3/SDL.h>
#include <dirent.h>
#include <fnmatch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>

#include "../../src/ui/frontend.h"
#include "../../src/ui/ui_draw.h"
#include "../../src/video/image_io.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../../third_party/stb/stb_truetype.h"

// ---- Fonts ----
namespace {
struct Face {
    stbtt_fontinfo info{};
    std::string family;   // name 1, as Windows knows it
    int weight = 400;
    int ascent = 0, descent = 0;   // Windows' (usWinAscent, usWinDescent), in the font's units
};
std::vector<std::unique_ptr<Face>> g_faces;   // (kept: the menus and the notices load the same files)

uint16_t be16(const unsigned char* p) { return uint16_t(p[0] << 8 | p[1]); }

// (its name in the font file is UTF-16: only the ASCII of it is compared)
std::string name_of(const stbtt_fontinfo& f, int id) {
    int n = 0;
    const char* s = stbtt_GetFontNameString(&f, &n, STBTT_PLATFORM_ID_MICROSOFT, STBTT_MS_EID_UNICODE_BMP, 0x409, id);
    std::string out;
    for (int i = 1; s && i < n; i += 2) out += s[i];
    return out;
}
}  // namespace

struct HFONT__ {
    const Face* face;
    int px;   // the em's height
};

HANDLE AddFontMemResourceEx(void* data, DWORD, void*, DWORD* count) {
    auto face = std::make_unique<Face>();
    auto* bytes = static_cast<const unsigned char*>(data);
    if (!stbtt_InitFont(&face->info, bytes, stbtt_GetFontOffsetForIndex(bytes, 0))) return nullptr;
    face->family = name_of(face->info, 1);
    if (stbtt_uint32 os2 = stbtt__find_table(face->info.data, uint32_t(face->info.fontstart), "OS/2")) {
        face->weight = be16(face->info.data + os2 + 4);
        face->ascent = be16(face->info.data + os2 + 74);
        face->descent = be16(face->info.data + os2 + 76);
    } else {
        int gap;
        stbtt_GetFontVMetrics(&face->info, &face->ascent, &face->descent, &gap);
        face->descent = -face->descent;
    }
    *count = 1;
    g_faces.push_back(std::move(face));
    return g_faces.back().get();
}

BOOL RemoveFontMemResourceEx(HANDLE font) {
    std::erase_if(g_faces, [&](const auto& f) { return f.get() == font; });
    return TRUE;
}

HFONT CreateFontW(int height, int, int, int, int weight, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR wanted) {
    std::string family;
    for (const wchar_t* c = wanted; *c; c++) family += char(*c);
    const Face* best = nullptr;
    int best_far = 0;
    for (const auto& f : g_faces) {   // that family, the nearest weight; else any
        const int far = (f->family == family ? 0 : 10000) + std::abs(f->weight - weight);
        if (!best || far < best_far) best = f.get(), best_far = far;
    }
    if (!best) return nullptr;
    if (best_far >= 10000) printf("[menu] no font %s: %s instead\n", family.c_str(), best->family.c_str());
    return new HFONT__{best, std::max(1, std::abs(height))};
}

BOOL DeleteObject(HFONT font) {
    delete font;
    return TRUE;
}

namespace ui_draw {

std::vector<char> read_file(const std::string& path) {   // (the app's own folder, else what the APK carries)
    size_t size = 0;
    char* data = static_cast<char*>(SDL_LoadFile(path.c_str(), &size));
    if (!data) return {};
    std::vector<char> out(data, data + size);
    SDL_free(data);
    return out;
}

TextRaster rasterise_text(HDC, HFONT font, const std::wstring& s, int pad) {
    TextRaster r;
    if (!font) return r;
    const stbtt_fontinfo& info = font->face->info;
    const float scale = stbtt_ScaleForMappingEmToPixels(&info, float(font->px));
    r.tm.tmAscent = int(std::lround(float(font->face->ascent) * scale));
    r.tm.tmDescent = int(std::lround(float(font->face->descent) * scale));
    r.tm.tmHeight = r.tm.tmAscent + r.tm.tmDescent;
    r.tm.tmInternalLeading = r.tm.tmHeight - font->px;
    std::vector<int> at(s.size() + 1, 0);   // each letter's place (whole pixels, as Windows does)
    for (size_t i = 0; i < s.size(); i++) {
        int advance, left;
        stbtt_GetCodepointHMetrics(&info, int(s[i]), &advance, &left);
        at[i + 1] = at[i] + int(std::lround(float(advance) * scale));
    }
    r.text_w = at.back();
    r.text_h = r.tm.tmHeight;
    r.w = r.text_w + 2 * pad;
    r.h = r.text_h + 2 * pad;
    r.a.assign(size_t(r.w) * r.h, 0);
    std::vector<uint8_t> glyph;
    for (size_t i = 0; i < s.size(); i++) {
        int x0, y0, x1, y1;
        const int g = stbtt_FindGlyphIndex(&info, int(s[i]));
        stbtt_GetGlyphBitmapBox(&info, g, scale, scale, &x0, &y0, &x1, &y1);
        const int w = x1 - x0, h = y1 - y0;
        if (w <= 0 || h <= 0) continue;
        glyph.assign(size_t(w) * h, 0);
        stbtt_MakeGlyphBitmap(&info, glyph.data(), w, h, w, scale, scale, g);
        for (int y = 0; y < h; y++) {
            const int ty = pad + r.tm.tmAscent + y0 + y;
            if (ty < 0 || ty >= r.h) continue;
            for (int x = 0; x < w; x++) {
                const int tx = pad + at[i] + x0 + x;
                if (tx < 0 || tx >= r.w) continue;
                uint8_t& d = r.a[size_t(ty) * r.w + tx];
                d = std::max(d, glyph[size_t(y) * w + x]);
            }
        }
    }
    return r;
}

}  // namespace ui_draw

// ---- Pictures ----
static bool load_png(const std::string& path, SDL_PixelFormat format, int& w, int& h, void* (*room)(void* out, size_t pixels), void* out) {
    const std::vector<char> file = ui_draw::read_file(path);
    if (file.empty()) return false;
    SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(file.data(), file.size()), true);
    if (!s) return printf("[picture] %s: %s\n", path.c_str(), SDL_GetError()), false;
    w = s->w, h = s->h;
    const bool ok = SDL_ConvertPixels(w, h, s->format, s->pixels, s->pitch, format, room(out, size_t(w) * h), w * 4);
    SDL_DestroySurface(s);
    return ok;
}

bool png_load(const std::string& path, int& w, int& h, std::vector<uint8_t>& rgba) {
    return load_png(path, SDL_PIXELFORMAT_RGBA32, w, h, [](void* v, size_t n) -> void* {
        auto& pixels = *static_cast<std::vector<uint8_t>*>(v);
        pixels.resize(n * 4);
        return pixels.data();
    }, &rgba);
}

bool png_save(const std::string& path, int w, int h, const uint8_t* rgba) {
    SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, const_cast<uint8_t*>(rgba), w * 4);
    const bool ok = s && SDL_SavePNG_IO(s, SDL_IOFromFile(path.c_str(), "wb"), true);
    SDL_DestroySurface(s);
    return ok;
}

std::vector<std::string> list_files(const std::string& dir, const char* pattern) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d))
            if (fnmatch(pattern, e->d_name, 0) == 0) out.push_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());   // (as Windows gives them)
    return out;
}

void list_hashes(const std::string& dir, std::unordered_set<uint64_t>& out) {
    for (const std::string& name : list_files(dir, "*.png")) {
        unsigned long long hash = 0;
        if (sscanf(name.c_str(), "%16llx", &hash) == 1) out.insert(hash);
    }
}

bool Frontend::load_image(const std::wstring& path, std::vector<uint32_t>& px, int& w_out, int& h_out) {
    w_out = h_out = 0;
    return load_png(std::string(path.begin(), path.end()), SDL_PIXELFORMAT_BGRA32, w_out, h_out, [](void* v, size_t n) -> void* {
        auto& pixels = *static_cast<std::vector<uint32_t>*>(v);
        pixels.resize(n);
        return pixels.data();
    }, &px);
}

// ---- The splash video ----
bool SplashVideo::open(const std::wstring&) { return false; }
void SplashVideo::close() {}
void SplashVideo::play() {}
void SplashVideo::set_volume(float) {}
bool SplashVideo::failed() const { return true; }
bool SplashVideo::ended() const { return true; }
double SplashVideo::position() const { return 0; }
bool SplashVideo::size(int&, int&) const { return false; }
bool SplashVideo::frame(int, int, std::vector<uint32_t>&, bool) { return false; }
