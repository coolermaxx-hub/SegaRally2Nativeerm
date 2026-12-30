// Android port, stage 2: what the program links against that the phone does
// not have (wheels, telemetry; in the no-picture run also the sound output, the
// gamepads' vibration and the picture packs). Each one does nothing.
#include "../../src/audio/audio_out.h"
#include "../../src/runtime/achievements_csv.h"
#include "../../src/runtime/ffb_model.h"
#include "../../src/runtime/options.h"
#include "../../src/runtime/pad_rumble.h"
#include "../../src/runtime/telemetry.h"
#include "../../src/runtime/wheel.h"
#include "../../src/video/picture_reader.h"

Options g_opt;
void frame_log(const char*, ...) {}
void console_prompt() {}

#ifndef SR2_APP   // (the app has android/app/audio_android.cpp)
bool AudioOut::start() { return false; }
void AudioOut::stop() {}
#endif
void telemetry_frame(bool, int, int) {}
void wheel_set_force(float, float) {}
void wheel_set_damper_load(float) {}
bool wheel_ffb_enhanced() { return false; }
FfbTuning wheel_ffb_tuning() { return {}; }
void write_achievements_csv(const std::vector<CsvAchievement>&) {}

#ifdef SR2_APP   // the menus and the gamepads ask for these too (no wheels on the phone)
void wheels_init() {}
void wheels_added(uint32_t) {}
void wheels_removed(uint32_t) {}
bool wheel_is_ours(uint32_t) { return false; }
void wheels_poll(bool, bool, std::vector<PadKey>&) {}
void wheels_shutdown() {}
const WheelState& wheel_state() { static const WheelState none; return none; }
#else
void pad_rumble_frame(float, bool) {}
// The replacement pictures (HD packs): none
PictureReader::PictureReader(std::function<void(Picture&)>) {}
PictureReader::~PictureReader() {}
void PictureReader::ask(const std::string&) {}
bool PictureReader::ready(const std::string&) { return false; }
PictureReader::Picture PictureReader::take(const std::string&) { return {}; }
bool png_load(const std::string&, int&, int&, std::vector<uint8_t>&) { return false; }
bool png_save(const std::string&, int, int, const uint8_t*) { return false; }
std::vector<std::string> list_files(const std::string&, const char*) { return {}; }
void list_hashes(const std::string&, std::unordered_set<uint64_t>&) {}
#endif
