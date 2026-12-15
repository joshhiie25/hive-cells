/*
 * EasyRPG Player as a Hive cell. The Player already separates "platform" from "game": a platform provides a BaseUi (screen and
 * input), an audio interface and a few small files. This is that platform for Hive, written against the Player's own classes
 * (no libretro). The Player's main loop is run one iteration per run_frame(), exactly what its libretro build does, and the
 * clock is a counter (hive_ui.h) so a step is always one frame.
 *
 * A game is a folder with RPG_RT.ldb. Comb lists a folder holding a ".easyrpg" marker file as one game; Hive hands this cell the
 * marker's path and the folder around it is the game. Saves (Save01.lsd ...) go to save_dir, so the game folder is never written.
 * The Player's Android code assumes SDL and JNI; the three small pieces of it that leak into other files are stubbed at the
 * bottom (EpAndroid) and in CMakeLists.txt (-U__ANDROID__ on the two files that only use it for APK/SAF paths).
 */
#include "hive_abi.h"

#include "audio.h"
#include "audio_generic.h"
#include "bitmap.h"
#include "color.h"
#include "game_clock.h"
#include "graphics.h"
#include "input.h"
#include "keys.h"
#include "options.h"
#include "output.h"
#include "player.h"
#include "scene.h"
#include "scene_logo.h"
#include "system.h"
#include "platform/android/android.h"
#include "registry.h"

#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0+hive.0"
#endif

// --- the Player's Android-only globals, defined here so player.cpp links without platform/android/android.cpp (which needs SDL)
JNIEnv* EpAndroid::env = nullptr;
std::function<void()> EpAndroid::android_fn;
std::mutex EpAndroid::android_mutex;

namespace {

constexpr int kSampleRate = 48000;
constexpr int kFps = 60;
constexpr int kFrameMicros = 16667; // one step of the counter clock

hive_host g_host{};
bool g_have_host = false;
std::string g_system_dir, g_save_dir, g_cache_dir;
bool g_loaded = false;
bool g_ended = false;
uint32_t g_buttons = 0;
int16_t g_axes[HIVE_AXIS_COUNT] = {};
std::vector<int16_t> g_audio(kSampleRate / kFps * 2);

class HiveAudio;
HiveAudio* g_audio_out = nullptr;

#ifdef SUPPORT_AUDIO
class HiveAudio final : public GenericAudio {
public:
	explicit HiveAudio(const Game_ConfigAudio& cfg) : GenericAudio(cfg) {
		SetFormat(kSampleRate, AudioDecoder::Format::S16, 2);
		g_audio_out = this;
	}
	~HiveAudio() override { g_audio_out = nullptr; }
	void LockMutex() const override { mutex_.lock(); }
	void UnlockMutex() const override { mutex_.unlock(); }
	// one frame of stereo int16 PCM, mixed on the caller's thread
	void Pull(int16_t* out, int frames) {
		LockMutex();
		Decode(reinterpret_cast<uint8_t*>(out), frames * 4);
		UnlockMutex();
	}
private:
	mutable std::mutex mutex_;
};
#endif

void hive_log(hive_log_level level, const std::string& msg) {
	if (g_have_host && g_host.log) g_host.log(g_host.user, level, msg.c_str());
}

void player_log(LogLevel lvl, std::string const& msg, LogCallbackUserData) {
	hive_log_level level = HIVE_LOG_DEBUG;
	if (lvl == LogLevel::Error) level = HIVE_LOG_ERROR;
	else if (lvl == LogLevel::Warning) level = HIVE_LOG_WARN;
	else if (lvl == LogLevel::Info) level = HIVE_LOG_INFO;
	hive_log(level, msg);
}

bool is_dir(const std::string& p) {
	struct stat st;
	return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// RPG Maker 2000/2003 games name the database RPG_RT.ldb, in any case
bool has_database(const std::string& dir) {
	DIR* d = opendir(dir.c_str());
	if (!d) return false;
	bool found = false;
	while (dirent* e = readdir(d)) {
		std::string n = e->d_name;
		std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
		if (n == "rpg_rt.ldb") { found = true; break; }
	}
	closedir(d);
	return found;
}

hive_result cell_init(const hive_host* host, const hive_init_params* params) {
	if (!host || !params || host->abi_version != HIVE_ABI_VERSION) return HIVE_ERR_INVALID_ARG;
	g_host = *host; // a copy: the host may not keep its struct alive
	g_have_host = true;
	g_system_dir = params->system_dir ? params->system_dir : "";
	g_save_dir = params->save_dir ? params->save_dir : "";
	g_cache_dir = params->cache_dir ? params->cache_dir : "";
	Output::SetLogCallback(player_log);
	// filefinder_rtp.cpp (built with -U__ANDROID__) looks for an RTP under $HOME/.local/share and crashes on a NULL HOME; Android has none
	setenv("HOME", g_cache_dir.c_str(), 0);
	return HIVE_OK;
}

hive_result cell_load(const hive_content* c) {
	if (!c || !c->path) return HIVE_ERR_INVALID_ARG;
	if (g_loaded) return HIVE_ERR_STATE;
	std::string dir = c->path;
	if (!is_dir(dir)) {
		size_t cut = dir.find_last_of('/');
		dir = cut == std::string::npos ? "." : dir.substr(0, cut);
	}
	if (!has_database(dir)) return HIVE_ERR_CONTENT;

	const std::string config_dir = g_cache_dir + "/easyrpg-config";
	mkdir(config_dir.c_str(), 0777);
	// the Player skips argv[0] (the program name), so something must stand in its place or the first option is lost
	std::vector<std::string> args = {"easyrpg", "--project-path", dir, "--config-path", config_dir, "--no-log-color"};
	if (!g_save_dir.empty()) { args.push_back("--save-path"); args.push_back(g_save_dir); }
	const std::string rtp = g_system_dir + "/rtp";
	if (is_dir(rtp)) { args.push_back("--rtp-path"); args.push_back(rtp); }

	Output::IgnorePause(true); // a missing file is a warning in the log, not a modal "press a key" nobody could answer
	Player::exit_flag = false;
	Player::Init(args);
	if (!DisplayUi) return HIVE_ERR_INTERNAL;

	// the body of Player::Run() minus its blocking loop (the Player skips the loop in its libretro build; run_frame is ours)
	Scene::Push(std::make_shared<Scene_Logo>());
	Graphics::UpdateSceneCallback();
	Player::reset_flag = false;
	Game_Clock::ResetFrame(Game_Clock::now());

	g_loaded = true;
	g_ended = false;
	return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info* out) {
	if (!out || !g_loaded) return HIVE_ERR_STATE;
	std::memset(out, 0, sizeof(*out));
	out->struct_size = sizeof(*out);
	out->video_mode = HIVE_VIDEO_SOFTWARE;
	out->pixel_format = HIVE_PIXEL_XRGB8888;
	out->base_width = DisplayUi->GetWidth();
	out->base_height = DisplayUi->GetHeight();
	out->aspect_ratio = 0.f;
	out->fps = kFps;
	out->sample_rate = kSampleRate;
	return HIVE_OK;
}

hive_result cell_run_frame(void) {
	if (!g_loaded || g_ended || !DisplayUi) return HIVE_ERR_STATE;
	StdClock::ticks_us += kFrameMicros;
	Player::MainLoop(); // draws through HiveUi::UpdateDisplay -> host->video_frame
	if (!DisplayUi) { // the game chose "exit" in its title menu
		g_ended = true;
		return HIVE_ERR_STATE;
	}
#ifdef SUPPORT_AUDIO
	if (g_audio_out && g_host.audio_push) {
		g_audio_out->Pull(g_audio.data(), kSampleRate / kFps);
		g_host.audio_push(g_host.user, g_audio.data(), kSampleRate / kFps);
	}
#endif
	return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state* s) {
	if (port != 0 || !s) return;
	g_buttons = s->buttons;
	std::memcpy(g_axes, s->axes, sizeof(g_axes));
}

// RPG Maker games keep their own save slots (menu Save, or Start -> settings), so the host's state slots do not apply
hive_result cell_save_state(const char*) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_load_state(const char*) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_set_option(const char*, const char*) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_set_paused(int) { return HIVE_OK; }
hive_result cell_reset(void) {
	if (!g_loaded) return HIVE_ERR_STATE;
	Player::reset_flag = true; // back to the title screen on the next step, as the Player's own reset key
	return HIVE_OK;
}
hive_result cell_flush_saves(void) { return HIVE_OK; } // the Player writes a .lsd the moment the game saves

void cell_unload(void) {
	if (g_loaded && DisplayUi) Player::Exit();
	g_loaded = false;
}

void cell_shutdown(void) { cell_unload(); }

const hive_cell_api API = {
	sizeof(hive_cell_api), HIVE_ABI_VERSION, "easyrpg", HIVE_CELL_VERSION,
	cell_init, cell_load, cell_get_av_info, nullptr,
	cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
	cell_set_option, cell_set_paused,
	cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

// filefinder_rtp.cpp is built with -U__ANDROID__ (see CMakeLists.txt), which makes system.h pick the Wine registry lookup for the
// RTP path; there is no Wine here, so it finds nothing and the Player goes on without an installed RTP (games ship their own, or the
// optional system_dir/rtp folder is passed as --rtp-path).
std::string Registry::ReadStrValue(HKEY, std::string_view, std::string_view, REGVIEW) { return {}; }
int Registry::ReadBinValue(HKEY, std::string_view, std::string_view, unsigned char*, REGVIEW) { return 0; }

// --- HiveUi: what the Player calls to show a frame and read the pad ------------------------------------------------------------

HiveUi::HiveUi(int width, int height, const Game_Config& cfg) : BaseUi(cfg) {
	SetIsFullscreen(true); // the host owns the window
	current_display_mode.width = width;
	current_display_mode.height = height;
	current_display_mode.bpp = 32;
	SetFrameRateSynchronized(true); // the host calls us once per frame

	// bytes B,G,R,X in memory: little endian 0x00RRGGBB, HIVE_PIXEL_XRGB8888
	const DynamicFormat format(32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000, PF::NoAlpha);
	Bitmap::SetFormat(Bitmap::ChooseFormat(format));
	main_surface = Bitmap::Create(current_display_mode.width, current_display_mode.height, false, current_display_mode.bpp);

#ifdef SUPPORT_AUDIO
	audio_ = std::make_unique<HiveAudio>(cfg.audio);
#endif
}

#ifdef SUPPORT_AUDIO
AudioInterface& HiveUi::GetAudio() { return *audio_; }
#endif

void HiveUi::UpdateDisplay() {
	if (g_have_host && g_host.video_frame) {
		g_host.video_frame(g_host.user, main_surface->pixels(), current_display_mode.width, current_display_mode.height,
		                   main_surface->pitch());
	}
}

// the game switched its resolution (a 427x240 widescreen game): the host takes the new size from the next video_frame
bool HiveUi::vChangeDisplaySurfaceResolution(int new_width, int new_height) {
	if (new_width > 1920 || new_height > 1080) return false;
	BitmapRef surface = Bitmap::Create(new_width, new_height, false, current_display_mode.bpp);
	if (!surface) return false;
	main_surface = surface;
	current_display_mode.width = new_width;
	current_display_mode.height = new_height;
	return true;
}

bool HiveUi::ProcessEvents() {
#if defined(USE_JOYSTICK) && defined(SUPPORT_JOYSTICK)
	namespace K = Input::Keys;
	auto set = [this](Input::Keys::InputKey key, bool down) { keys[key] = down; };
	set(K::JOY_DPAD_UP, g_buttons & HIVE_BTN_UP);
	set(K::JOY_DPAD_DOWN, g_buttons & HIVE_BTN_DOWN);
	set(K::JOY_DPAD_LEFT, g_buttons & HIVE_BTN_LEFT);
	set(K::JOY_DPAD_RIGHT, g_buttons & HIVE_BTN_RIGHT);
	set(K::JOY_A, g_buttons & HIVE_BTN_A);
	set(K::JOY_B, g_buttons & HIVE_BTN_B);
	set(K::JOY_X, g_buttons & HIVE_BTN_X);
	set(K::JOY_Y, g_buttons & HIVE_BTN_Y);
	set(K::JOY_SHOULDER_LEFT, g_buttons & HIVE_BTN_L);
	set(K::JOY_SHOULDER_RIGHT, g_buttons & HIVE_BTN_R);
	set(K::JOY_LSTICK, g_buttons & HIVE_BTN_L3);
	set(K::JOY_RSTICK, g_buttons & HIVE_BTN_R3);
	set(K::JOY_START, g_buttons & HIVE_BTN_START);
	set(K::JOY_BACK, g_buttons & HIVE_BTN_SELECT);
#endif
#if defined(USE_JOYSTICK_AXIS) && defined(SUPPORT_JOYSTICK_AXIS)
	auto norm = [](int v) { return static_cast<float>(v) / 32768.f; };
	analog_input.primary.x = norm(g_axes[HIVE_AXIS_LX]);
	analog_input.primary.y = norm(g_axes[HIVE_AXIS_LY]);
	analog_input.secondary.x = norm(g_axes[HIVE_AXIS_RX]);
	analog_input.secondary.y = norm(g_axes[HIVE_AXIS_RY]);
	analog_input.trigger_left = norm(g_axes[HIVE_AXIS_LT]);
	analog_input.trigger_right = norm(g_axes[HIVE_AXIS_RT]);
#endif
	return true;
}

void HiveUi::vGetConfig(Game_ConfigVideo& cfg) const {
	cfg.renderer.Lock("Hive (Software)");
	cfg.game_resolution.SetOptionVisible(true);
}

extern "C" HIVE_EXPORT const hive_cell_api* hive_cell_entry(uint32_t host_abi_version) {
	return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}
