// Force-included into every Player source file (see CMakeLists.txt). Two jobs, both so the upstream tree stays untouched:
//  1. the Player's clock: the guard of its std_clock.h is defined first, so the StdClock below is the one every file sees. It is a
//     counter that run_frame() advances by exactly one frame, so one run_frame = one game step (a real clock would drop or double steps).
//  2. the declaration of HiveUi, the screen/input class the Player builds through -DPLAYER_UI=HiveUi (baseui.cpp only knows the
//     classes of its own platforms and calls std::make_shared<PLAYER_UI>).
#ifndef HIVE_EASYRPG_UI_H
#define HIVE_EASYRPG_UI_H

#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

#define EP_STD_CLOCK_H
struct StdClock {
	using rep = int64_t;
	using period = std::micro;
	using duration = std::chrono::duration<rep, period>;
	using time_point = std::chrono::time_point<StdClock, duration>;
	static constexpr bool is_steady = true;
	static inline int64_t ticks_us = 0;
	static time_point now() { return time_point(duration(ticks_us)); }
	template <typename R, typename P>
	static void SleepFor(std::chrono::duration<R, P>) {}
	static constexpr const char* Name() { return "HiveClock"; }
};

#include "audio.h"
#include "baseui.h"
#include "game_config.h"

class HiveUi final : public BaseUi {
public:
	HiveUi(int width, int height, const Game_Config& cfg);

	bool vChangeDisplaySurfaceResolution(int new_width, int new_height) override;
	void UpdateDisplay() override;
	bool ProcessEvents() override;
	void vGetConfig(Game_ConfigVideo& cfg) const override;
#ifdef SUPPORT_AUDIO
	AudioInterface& GetAudio() override;
	std::unique_ptr<AudioInterface> audio_;
#endif
};

#endif
