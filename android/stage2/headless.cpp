// Android port, stage 2: the game with no window and no sound output, at full
// speed. It shows whether the ROM boots on the phone and how fast the phone
// runs the emulation. A short stand-in for app.cpp's --headless path.
//   headless FRAMES   (run from the project folder: it reads data/)
#include <pthread.h>

#include <cstdio>
#include <cstdlib>

#include "runtime.h"
#include "game_ram.h"
#include "ppc_rt.h"
#include "options.h"

static void* run_game(void*) {
    game_thread(nullptr);
    return nullptr;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    g_data_dir = "data";
    g_frame_limit = argc > 1 ? atoi(argv[1]) : 3000;
    g_realtime = false;
    g_collect_stats = true;

    std::vector<uint8_t> program, samples, dsb_program, dsb_mpeg;
    if (!load_rom("crom.bin", g_crom, true) || !load_rom("banked_crom.bin", g_banked, true) ||
        !load_rom("vrom.bin", g_vrom, true) || !load_rom("sound_program.bin", program, true) ||
        !load_rom("sound_samples.bin", samples, true))
        return 1;
    load_rom("drive_program.bin", g_drive_rom, false);
    g_sound.init(std::move(program), std::move(samples), nullptr);
    if (load_rom("dsb_program.bin", dsb_program, false) && load_rom("dsb_mpeg.bin", dsb_mpeg, false))
        g_sound.init_dsb(std::move(dsb_program), std::move(dsb_mpeg));
    g_ram = static_cast<uint8_t*>(calloc(RAM_SIZE + 8, 1));
    CreateDirectoryA("save", nullptr);
    CreateDirectoryA("out", nullptr);
    g_eeprom.load("save/eeprom.bin", false);
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_start_time);

    // The game code uses the original CPU's stack as memory and nests many
    // calls: a thread with 512 MB of native stack, as on Windows
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(512) << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, run_game, nullptr) != 0) {
        printf("Could not start the game's thread\n");
        return 1;
    }
    pthread_join(t, nullptr);
    return 0;
}
