/*
 * hive_gbaemu.cc - Hive cell for GBA.emu (Rakashazi/emu-ex-plus-alpha), GBA only.
 *
 * Replaces GBA.emu's framework glue (Main.cc, VbamApi.cc, input.cc and the C++ module `system`) with a
 * plain implementation of hive-abi. The VBA-M core under GBA.emu/src/core is compiled unmodified except
 * for the `import` lines (cmake/patch_core.cmake). The parts below that mirror GBA.emu's VbamApi.cc and
 * Main.cc (ROM loading, save memory, game settings) follow that code and carry its license
 * (GPL-3.0-or-later, see upstream COPYING.GPL).
 */
#include "hive_abi.h"

#include <core/base/file_util.h>
#include <core/base/sound_driver.h>
#include <core/gba/gba.h>
#include <core/gba/gbaCheats.h>
#include <core/gba/gbaEeprom.h>
#include <core/gba/gbaFlash.h>
#include <core/gba/gbaGfx.h>
#include <core/gba/gbaRtc.h>
#include <core/gba/gbaSound.h>
#include "GBASys.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

using namespace EmuEx;

// ---- globals the VBA-M core expects the embedder to define (as GBA.emu's VbamApi.cc does) ----------------

GBASys gGba;
extern int romSize;
extern int pristineRomSize;
int systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
int emulating{};
CoreOptions coreOptions{.saveType = GBA_SAVE_NONE};

void CPUUpdateRenderBuffers(GBASys &gba, bool force);

static void debuggerOutput(const char *, uint32_t) {}
void (*dbgOutput)(const char *, uint32_t) = debuggerOutput;
void log(const char *, ...) {}

static int sensorX, sensorY, sensorZ;
static uint8_t darkness = 0xee;
void systemUpdateMotionSensor() {}
int systemGetSensorX() { return sensorX; }
int systemGetSensorY() { return sensorY; }
int systemGetSensorZ() { return sensorZ; }
uint8_t systemGetSensorDarkness() { return darkness; }
void systemCartridgeRumble(bool) {}
bool systemCanChangeSoundQuality() { return false; }
uint32_t systemGetClock() { return 0; }
void StartLink(uint16_t) {}
void StartGPLink(uint16_t) {}
bool agbPrintWrite(uint32_t, uint16_t) { return false; }
void agbPrintEnable(bool) {}
void agbPrintFlush() {}
int CheckEReaderRegion(void) { return 0; }
void EReaderWriteMemory(uint32_t, uint32_t) {}
void BIOS_EReader_ScanCard(int) {}
bool soundInit() { return true; }
void soundSetThrottle(unsigned short) {}
void soundPause() {}
void soundResume() {}
void soundShutdown() {}

const char *saveTypeStr(int type, int size)
{
	switch(type)
	{
		case GBA_SAVE_AUTO: return "Auto";
		case GBA_SAVE_EEPROM: return "EEPROM";
		case GBA_SAVE_SRAM: return "SRAM";
		case GBA_SAVE_FLASH: return size == SIZE_FLASH1M ? "Flash (128K)" : "Flash (64K)";
		case GBA_SAVE_EEPROM_SENSOR: return "EEPROM + Sensor";
		case GBA_SAVE_NONE: return "None";
	}
	return "Unknown";
}

void setSaveType(int type, int size)
{
	coreOptions.saveType = type;
	switch(type)
	{
		case GBA_SAVE_EEPROM:
		case GBA_SAVE_EEPROM_SENSOR:
			eepromSetSize(size == SIZE_EEPROM_8K ? SIZE_EEPROM_8K : SIZE_EEPROM_512);
			break;
		case GBA_SAVE_SRAM:
			g_flashSize = SIZE_SRAM;
			break;
		case GBA_SAVE_FLASH:
			flashSetSize(size == SIZE_FLASH1M ? SIZE_FLASH1M : SIZE_FLASH512);
			break;
	}
}

size_t saveMemorySize()
{
	if(!coreOptions.saveType || coreOptions.saveType == GBA_SAVE_NONE)
		return 0;
	if(coreOptions.saveType == GBA_SAVE_FLASH)
		return g_flashSize;
	if(coreOptions.saveType == GBA_SAVE_SRAM)
		return 0x8000;
	return eepromSize; // eeprom
}

void setSaveMemory(IG::ByteBuffer buff)
{
	if(!coreOptions.saveType || coreOptions.saveType == GBA_SAVE_NONE)
		return;
	if(coreOptions.saveType == GBA_SAVE_FLASH || coreOptions.saveType == GBA_SAVE_SRAM)
		flashSaveMemory = std::move(buff);
	else
		eepromData = std::move(buff);
}

// save-state helpers used by the core
void utilWriteIntMem(uint8_t *&data, int val) { memcpy(data, &val, sizeof(int)); data += sizeof(int); }
void utilWriteMem(uint8_t *&data, const void *in, unsigned size) { memcpy(data, in, size); data += size; }
void utilWriteDataMem(uint8_t *&data, const variable_desc *desc)
{
	while(desc->address) { utilWriteMem(data, desc->address, desc->size); desc++; }
}
int utilReadIntMem(const uint8_t *&data) { int r; memcpy(&r, data, sizeof(int)); data += sizeof(int); return r; }
void utilReadMem(void *buf, const uint8_t *&data, unsigned size) { memcpy(buf, data, size); data += size; }
void utilReadDataMem(const uint8_t *&data, const variable_desc *desc)
{
	while(desc->address) { utilReadMem(desc->address, data, desc->size); desc++; }
}

// cheats are not supported: the state keeps its (empty) cheat block so its size stays the same
void cheatsSaveGame(uint8_t *&data)
{
	utilWriteIntMem(data, 0);
	CheatsData cheat{};
	for(int i = 0; i < 100; i++) utilWriteMem(data, &cheat, sizeof(cheat));
}
void cheatsReadGame(const uint8_t *&data)
{
	utilReadIntMem(data);
	CheatsData cheat{};
	for(int i = 0; i < 100; i++) utilReadMem(&cheat, data, sizeof(cheat));
}

const char *dispModeName(GBALCD::RenderLineFunc f)
{
	(void)f;
	return "?";
}

// ---- GBA.emu's per-game table (save type, RTC, mirroring); the data file is used as it is -------------------

struct GameSettings
{
	std::string_view gameName;
	std::string_view gameId;
	int saveSize;
	int saveType;
	bool rtcEnabled;
	bool mirroringEnabled;
	bool useBios;
};

static constexpr GameSettings gameSettings[]
{
#include "gba-over.inc"
};

// ---- the cell ----------------------------------------------------------------------------------------------

namespace
{

constexpr int AUDIO_RATE = 48000;
constexpr size_t STATE_SIZE = 734456; // GBA.emu's stateSizeVer11
constexpr size_t STATE_SIZE_V10 = 734424;
constexpr size_t MAX_ROM = 0x2000000;

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

struct Cell
{
	int state = ST_NEW;
	hive_host host{};
	std::string systemDir, saveDir;
	std::vector<uint32_t> video = std::vector<uint32_t>(240 * 160);
	bool rtcGame = false;
	uint8_t detectedSaveType = 0;
	int detectedSaveSize = 0;
} S;

EmuVideo videoSink;
EmuAudio audioSink;

void say(hive_log_level level, const char *msg)
{
	if(S.host.log) S.host.log(S.host.user, level, msg);
}

std::string batteryPath() { return S.saveDir + "/battery.sav"; }

bool readAll(int fd, std::vector<uint8_t> &out)
{
	struct stat st;
	if(fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > (off_t)(MAX_ROM * 4)) return false;
	out.resize(st.st_size);
	size_t got = 0;
	while(got < out.size()) // pread: independent of the offset the host's descriptor is at
	{
		ssize_t n = pread(fd, out.data() + got, out.size() - got, got);
		if(n <= 0) return false;
		got += n;
	}
	return true;
}

bool readFile(const std::string &path, std::vector<uint8_t> &out)
{
	FILE *f = fopen(path.c_str(), "rb");
	if(!f) return false;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	bool ok = n >= 0 && n <= (long)(MAX_ROM * 4);
	if(ok)
	{
		out.resize(n);
		ok = fread(out.data(), 1, n, f) == (size_t)n;
	}
	fclose(f);
	return ok;
}

bool writeFile(const std::string &path, const void *data, size_t size)
{
	std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "wb");
	if(!f) return false;
	bool ok = fwrite(data, 1, size, f) == size;
	ok = fclose(f) == 0 && ok;
	return ok && rename(tmp.c_str(), path.c_str()) == 0;
}

// the same data the core would write to a .sav: eeprom, or flash/sram
const IG::ByteBuffer &backupMemory() { return eepromInUse ? eepromData : flashSaveMemory; }

bool writeBattery()
{
	if(coreOptions.saveType == GBA_SAVE_NONE || !backupMemory()) return true;
	return writeFile(batteryPath(), backupMemory().data(), backupMemory().size());
}

void loadBattery()
{
	size_t size = saveMemorySize();
	if(!size) return;
	IG::ByteBuffer buff{size};
	memset(buff.data(), 0xFF, size);
	std::vector<uint8_t> file;
	if(readFile(batteryPath(), file))
		memcpy(buff.data(), file.data(), std::min(size, file.size())); // a short or long file is padded/cut, as GBA.emu does
	setSaveMemory(std::move(buff));
}

// mirrors GBA.emu's CPULoadRomWithIO (VbamApi.cc)
bool loadRom(const std::vector<uint8_t> &data)
{
	GBASys &gba = gGba;
	systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
	memset(gba.mem.workRAM, 0, sizeof(gba.mem.workRAM));
	memset(gba.mem.rom, 0, sizeof(gba.mem.rom));
	romSize = data.size();
	if(romSize < 72 * 1024) return false;
	pristineRomSize = romSize;
	memcpy(gba.mem.rom, data.data(), std::min<size_t>(SIZE_ROM, romSize));
	if(romSize > SIZE_ROM)
	{
		if(data[0xAC] != 'M' || romSize > (int)(SIZE_ROM * 4)) return false; // only GBA Matrix is bigger than 32MB
		gba.mem.rom2 = IG::ByteBuffer{data.size()};
		memcpy(gba.mem.rom2.data(), data.data(), data.size());
		romSize = 0x01000000;
	}
	uint16_t *temp = (uint16_t *)(gba.mem.rom + ((romSize + 1) & ~1));
	for(int i = (romSize + 1) & ~1; i < romSize; i += 2)
	{
		WRITE16LE(temp, (i >> 1) & 0xFFFF);
		temp++;
	}
	memset(gba.mem.bios, 0, sizeof(gba.mem.bios));
	memset(gba.mem.internalRAM, 0, sizeof(gba.mem.internalRAM));
	memset(gba.mem.ioMem.b, 0, sizeof(gba.mem.ioMem));
	gba.lcd.reset();
	flashInit();
	eepromInit();
	CPUUpdateRenderBuffers(gba, true);
	return true;
}

// mirrors GbaSystem::setGameSpecificSettings (Main.cc)
void applyGameSettings()
{
	GBASys &gba = gGba;
	rtcEnable(0);
	g_flashSize = SIZE_FLASH512;
	eepromSize = SIZE_EEPROM_512;
	std::string_view gameId{(char *)&gba.mem.rom[0xac], 4};
	GameSettings found{};
	for(const auto &s : gameSettings)
		if(s.gameId == gameId) { found = s; break; }
	S.rtcGame = found.rtcEnabled;
	S.detectedSaveType = found.saveType;
	S.detectedSaveSize = found.saveSize;
	doMirroring(gba, found.mirroringEnabled);
	if(S.detectedSaveType == GBA_SAVE_AUTO)
	{
		flashDetectSaveType(gba.mem.rom, romSize);
		S.detectedSaveType = coreOptions.saveType;
		S.detectedSaveSize = coreOptions.saveType == GBA_SAVE_FLASH ? g_flashSize : 0;
	}
	setSaveType(S.detectedSaveType, S.detectedSaveSize);
	rtcEnable(S.rtcGame); // RTC "auto": on for the games the table lists
}

void fillColorMap()
{
	auto up = [](uint32_t v) { return (v << 3) | (v >> 2); }; // 5 -> 8 bits
	for(uint32_t i = 0; i < 0x10000; i++)
	{
		uint32_t r = up(i & 0x1f), g = up((i >> 5) & 0x1f), b = up((i >> 10) & 0x1f);
		gGba.lcd.systemColorMap.map32[i] = r | (g << 8) | (b << 16) | 0xFF000000u; // bytes R,G,B,X in memory
	}
}

hive_result cell_init(const hive_host *host, const hive_init_params *p)
{
	if(S.state != ST_NEW) return HIVE_ERR_STATE;
	if(!host || host->struct_size < sizeof(hive_host) || !host->video_frame || !host->audio_push) return HIVE_ERR_INVALID_ARG;
	if(!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir) return HIVE_ERR_INVALID_ARG;
	if(strcmp(p->system_id, "gba") != 0) return HIVE_ERR_UNSUPPORTED;
	S.host = *host;
	S.systemDir = p->system_dir ? p->system_dir : "";
	S.saveDir = p->save_dir;
	fillColorMap();
	soundSetSampleRate(gGba, AUDIO_RATE);
	S.state = ST_READY;
	return HIVE_OK;
}

hive_result cell_load(const hive_content *c)
{
	if(S.state != ST_READY) return HIVE_ERR_STATE;
	if(!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
	std::vector<uint8_t> rom;
	if(c->fd >= 0 ? !readAll(c->fd, rom) : (!c->path || !readFile(c->path, rom))) return HIVE_ERR_IO;
	if(!loadRom(rom)) return HIVE_ERR_CONTENT;
	applyGameSettings();

	std::vector<uint8_t> bios;
	if(!S.systemDir.empty()) readFile(S.systemDir + "/gba_bios.bin", bios);
	if(bios.size() != 0x4000)
	{
		bios.clear();
		say(HIVE_LOG_INFO, "gba_bios.bin not found, using the built-in BIOS");
	}
	CPUInit(gGba, std::span<uint8_t>{bios});
	CPUReset(gGba);
	loadBattery();
	S.state = ST_LOADED;
	return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out)
{
	if(!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
	if(S.state < ST_READY) return HIVE_ERR_STATE;
	out->video_mode = HIVE_VIDEO_SOFTWARE;
	out->pixel_format = HIVE_PIXEL_RGBX8888;
	out->base_width = 240;
	out->base_height = 160;
	out->aspect_ratio = 0.0f;
	out->fps = 16777216.0 / 280896.0;
	out->sample_rate = AUDIO_RATE;
	return HIVE_OK;
}

hive_result cell_run_frame()
{
	if(S.state != ST_LOADED) return HIVE_ERR_STATE;
#ifdef HIVE_TEST_CRASH
	*(volatile int *)0 = 1;
#endif
	CPULoop(gGba, {}, &videoSink, &audioSink); // draws and flushes audio through the two callbacks below
	if(systemSaveUpdateCounter == SYSTEM_SAVE_UPDATED)
	{
		writeBattery();
		systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
	}
	return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *pad)
{
	if(port != 0 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) return;
	static const struct { uint32_t hive; unsigned bit; } map[] = {
		{HIVE_BTN_A, 0}, {HIVE_BTN_B, 1}, {HIVE_BTN_SELECT, 2}, {HIVE_BTN_START, 3}, {HIVE_BTN_RIGHT, 4},
		{HIVE_BTN_LEFT, 5}, {HIVE_BTN_UP, 6}, {HIVE_BTN_DOWN, 7}, {HIVE_BTN_R, 8}, {HIVE_BTN_L, 9},
	};
	uint32_t pressed = 0;
	for(const auto &m : map)
		if(pad->buttons & m.hive) pressed |= 1u << m.bit;
	auto &P1 = gGba.mem.ioMem.P1; // active low: a pressed key clears its bit
	P1 = (P1 & ~0x3FF) | (0x3FF ^ pressed);
}

hive_result cell_save_state(const char *path)
{
	if(S.state != ST_LOADED) return HIVE_ERR_STATE;
	if(!path) return HIVE_ERR_INVALID_ARG;
	std::vector<uint8_t> buf(STATE_SIZE + 4096);
	size_t n = CPUWriteState(gGba, buf.data());
	if(n == 0 || n > buf.size()) return HIVE_ERR_INTERNAL;
	return writeFile(path, buf.data(), n) ? HIVE_OK : HIVE_ERR_IO;
}

hive_result cell_load_state(const char *path)
{
	if(S.state != ST_LOADED) return HIVE_ERR_STATE;
	if(!path) return HIVE_ERR_INVALID_ARG;
	std::vector<uint8_t> buf;
	if(!readFile(path, buf)) return HIVE_ERR_IO;
	// CPUReadState trusts its input, so only a file of exactly a known state size gets that far
	if(buf.size() != STATE_SIZE && buf.size() != STATE_SIZE_V10) return HIVE_ERR_CONTENT;
	return CPUReadState(gGba, buf.data()) ? HIVE_OK : HIVE_ERR_CONTENT;
}

hive_result cell_reset()
{
	if(S.state != ST_LOADED) return HIVE_ERR_STATE;
	CPUReset(gGba);
	return HIVE_OK;
}

hive_result cell_flush_saves()
{
	if(S.state != ST_LOADED) return HIVE_ERR_STATE;
	return writeBattery() ? HIVE_OK : HIVE_ERR_IO;
}

void cell_unload()
{
	if(S.state != ST_LOADED) return;
	writeBattery();
	CPUCleanUp();
	coreOptions.saveType = GBA_SAVE_NONE;
	gGba.cpu.matrix = {};
	gGba.mem.rom2.reset();
	S.state = ST_READY;
}

void cell_shutdown()
{
	cell_unload();
	S.state = ST_NEW;
	S.host = {};
}

const hive_cell_api API = {
	sizeof(hive_cell_api), HIVE_ABI_VERSION, "gba_emu", HIVE_CELL_VERSION,
	cell_init, cell_load, cell_get_av_info,
	nullptr, // set_surface: software video only
	cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
	nullptr, nullptr, // set_option, set_paused
	cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

// ---- callbacks the core calls while it runs a frame -------------------------------------------------------

bool systemReadJoypads() { return false; } // input is written straight into P1 by cell_set_pad
uint32_t systemReadJoypad(int) { return 0; }

extern "C++" void systemDrawScreen(const GBALCD &lcd, EmuEx::EmuSystemTaskContext, EmuEx::EmuVideo &)
{
	uint32_t *dst = S.video.data();
	for(int i = 0; i < 240 * 160; i++)
		dst[i] = lcd.systemColorMap.map32[lcd.pix[i]];
	S.host.video_frame(S.host.user, dst, 240, 160, 240 * sizeof(uint32_t));
}

extern "C++" void systemOnWriteDataToSoundBuffer(EmuEx::EmuAudio *, const uint16_t *finalWave, int length)
{
	if(length > 0) // `length` counts int16 values, two per stereo frame
		S.host.audio_push(S.host.user, reinterpret_cast<const int16_t *>(finalWave), (size_t)length >> 1);
}

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version)
{
	return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}
