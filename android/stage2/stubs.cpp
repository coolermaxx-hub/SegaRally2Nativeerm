// Android port, stage 2: what the emulation links against that the phone does
// not have yet (no picture, no sound output, no controller in this step) or
// never will (wheels, telemetry). Each one does nothing.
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

bool AudioOut::start() { return false; }
void AudioOut::stop() {}
void telemetry_frame(bool, int, int) {}
void pad_rumble_frame(float, bool) {}
void wheel_set_force(float, float) {}
void wheel_set_damper_load(float) {}
bool wheel_ffb_enhanced() { return false; }
FfbTuning wheel_ffb_tuning() { return {}; }
void write_achievements_csv(const std::vector<CsvAchievement>&) {}

// The replacement pictures (HD packs): none
PictureReader::PictureReader(std::function<void(Picture&)>) {}
PictureReader::~PictureReader() {}
void PictureReader::ask(const std::string&) {}
bool PictureReader::ready(const std::string&) { return false; }
PictureReader::Picture PictureReader::take(const std::string&) { return {}; }
bool png_load(const std::string&, int&, int&, std::vector<uint8_t>&) { return false; }
bool png_save(const std::string&, int, int, const uint8_t*) { return false; }
void list_hashes(const std::string&, std::unordered_set<uint64_t>&) {}
