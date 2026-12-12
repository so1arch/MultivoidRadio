// MultivoidRadio v0.6 (stage 4) -- надстройка над Multivoid 0.9.292.
// Передача: ЛКМ с рацией в руках => включает передачу голоса Multi-Void (как PTT) и помечает кадры битом 0x04.
// Приём:    кадры с битом 0x04 звучат на полной громкости независимо от расстояния -- если у слушателя есть пульт
//           (Lua пишет MultivoidRadio.has). Без пульта: обычный голос по расстоянию.
// Звук:     голос радиопередачи обрабатывается цепочкой из ТЗ (DMR/FM), при нажатии/отпускании играют звуки рации.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#include <intrin.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "MinHook.h"
#include "radio_dsp.h"

// ---- RVA сборки Multivoid 0.9.292 (main.dll), найдены разбором бинарника ----
static constexpr uint64_t kRvaPushFrame    = 0x5500b0;  // Capture::PushFrame(this, frame*)
static constexpr uint64_t kRvaPttRet       = 0x54ff37;  // адрес возврата из GetAsyncKeyState(pttVk)
static constexpr uint64_t kRvaPttSite      = 0x54ff2b;
static constexpr uint64_t kRvaProcessFrame = 0x5509b0;  // Playback::ProcessFrame(this, channel*, frame*)
static constexpr uint64_t kRvaSetSpeakerPos= 0x551a90;  // Playback::SetSpeakerPos(this, slot, x, y, z, valid)
static constexpr uint64_t kRvaPushPcm      = 0x5518c0;  // Playback::PushPcm(this, channel*, int16* samples, int count)
static constexpr size_t   kChannelStride   = 0x18450;
static constexpr size_t   kListenerPos     = 0x61140;   // float x,y,z слушателя внутри Playback
static constexpr int      kMaxSlots        = 4;
static constexpr double   kVoiceRate       = 48000.0;

static const uint8_t kSigPushFrame[]    = {0x44,0x8b,0x89,0x3c,0x15,0x00,0x00,0x44,0x8b,0x81,0x38,0x15,0x00,0x00,0x41,0x8b,0xc1,0x41,0x2b,0xc0};
static const uint8_t kSigPttSite[]      = {0x8b,0x8b,0x54,0x15,0x00,0x00,0xff,0x15};
static const uint8_t kSigProcessFrame[] = {0x40,0x53,0x56,0x41,0x56,0x48,0x81,0xec,0x60,0x0f,0x00,0x00,0x48,0x8b,0x05};
static const uint8_t kSigSetSpeakerPos[]= {0x83,0xfa,0x03,0x77,0x37,0xf3,0x0f,0x10,0x44,0x24,0x28,0x48,0x63,0xc2,0x48,0x69,0xd0,0x50,0x84,0x01,0x00};
static const uint8_t kSigPushPcm[]      = {0x40,0x53,0x55,0x56,0x57,0x41,0x56,0x48,0x8b,0x9a,0x18,0x84,0x01,0x00};
static constexpr uint8_t kFlagRadio = 0x04;
static constexpr uint8_t kFlagStop  = 0x02;

static FILE* g_log = nullptr;
static char  g_dir[MAX_PATH];
static radio::Config g_cfg;
static radio::VoiceChain g_chain[kMaxSlots];
static std::vector<uint8_t> g_wavOn, g_wavOff;          // живут всё время игры (PlaySound читает их из памяти)
static std::atomic<bool> g_radio{false};
static std::atomic<bool> g_hasRemote{true};
static std::atomic<uint32_t> g_framesFlagged{0}, g_pttSpoofs{0};
static std::atomic<uint64_t> g_radioUntil[kMaxSlots];
static std::atomic<uint32_t> g_rxCount[kMaxSlots];
static uint64_t g_lastRadioMs[kMaxSlots];
static uintptr_t g_mvBase = 0;
static thread_local bool t_radioFrame = false;
static thread_local int  t_slot = -1;

static void Log(const char* fmt, ...) {
  if (!g_log) return;
  SYSTEMTIME t; GetLocalTime(&t);
  fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
  fputc('\n', g_log); fflush(g_log);
}

// ---------------- настройки (MultivoidRadio.ini рядом с папкой dlls) ----------------
static double IniNum(const char* path, const char* key, double def) {
  char b[64], d[64]; snprintf(d, sizeof d, "%g", def);
  GetPrivateProfileStringA("radio", key, d, b, sizeof b, path);
  return atof(b);
}
static void LoadConfig() {
  char self[MAX_PATH]; HMODULE m = nullptr;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&LoadConfig, &m);
  GetModuleFileNameA(m, self, MAX_PATH);
  char* s = strrchr(self, '\\'); if (s) *s = 0;          // ...\MultivoidRadio\dlls
  s = strrchr(self, '\\'); if (s) *s = 0;                // ...\MultivoidRadio
  char ini[MAX_PATH]; snprintf(ini, MAX_PATH, "%s\\MultivoidRadio.ini", self);
  if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) {          // создаём файл с настройками по умолчанию
    if (FILE* f = fopen(ini, "w")) {
      fputs("; Настройки звука рации (те же ползунки, что на странице-эталоне). Менять можно в любой момент, вступает в силу при запуске игры.\n"
            "[radio]\n"
            "mode=dmr                ; dmr (цифра) или analog (FM)\n"
            "degrade=65              ; Ухудшение качества голоса, %\n"
            "signal=85               ; Качество связи (выпадения), %  (при <85 появляются выпадения)\n"
            "mic=85                  ; Громкость голоса (вход обработки), %\n"
            "noise=0                 ; Фоновый шум эфира, %\n"
            "hiss=55                 ; Шипение в начале и конце, %\n"
            "hiss_len_ms=140         ; Длина шипения, мс\n"
            "permit=motorola         ; Звук нажатия: motorola / single / none\n"
            "sound_volume=100        ; Громкость звуков нажатия/отпускания, %\n"
            "output_volume=100       ; Итоговая громкость обработанного голоса, % (если слишком громко -- уменьшите)\n"
            "dsp=1                   ; 1 = обрабатывать голос рации, 0 = выключить\n"
            "sounds=1                ; 1 = играть звуки нажатия/отпускания, 0 = выключить\n", f);
      fclose(f);
    }
  }
  char b[32];
  GetPrivateProfileStringA("radio", "mode", "dmr", b, sizeof b, ini);
  g_cfg.dmr = (_strnicmp(b, "analog", 6) != 0 && _strnicmp(b, "fm", 2) != 0);
  g_cfg.degrade = IniNum(ini, "degrade", 65);
  g_cfg.signal = IniNum(ini, "signal", 85);
  g_cfg.mic = IniNum(ini, "mic", 85);
  g_cfg.noise = IniNum(ini, "noise", 0);
  g_cfg.hiss = IniNum(ini, "hiss", 55);
  g_cfg.hissLenMs = IniNum(ini, "hiss_len_ms", 140);
  GetPrivateProfileStringA("radio", "permit", "motorola", b, sizeof b, ini);
  g_cfg.permit = (_strnicmp(b, "single", 6) == 0) ? 1 : (_strnicmp(b, "none", 4) == 0 ? 2 : 0);
  g_cfg.soundVolume = IniNum(ini, "sound_volume", 100);
  g_cfg.outVolume = IniNum(ini, "output_volume", 100);
  g_cfg.dsp = IniNum(ini, "dsp", 1) != 0;
  g_cfg.sounds = IniNum(ini, "sounds", 1) != 0;
  Log("config: %s degrade=%g signal=%g mic=%g noise=%g hiss=%g/%gms out=%g%% dsp=%d sounds=%d", g_cfg.dmr ? "DMR" : "FM",
      g_cfg.degrade, g_cfg.signal, g_cfg.mic, g_cfg.noise, g_cfg.hiss, g_cfg.hissLenMs, g_cfg.outVolume, g_cfg.dsp, g_cfg.sounds);
}

// ---------------- передача ----------------
static SHORT (WINAPI* o_GetAsyncKeyState)(int) = nullptr;
static SHORT WINAPI h_GetAsyncKeyState(int vk) {
  SHORT r = o_GetAsyncKeyState(vk);
  if (g_radio.load(std::memory_order_relaxed) &&
      (uintptr_t)_ReturnAddress() == g_mvBase + kRvaPttRet) {  // только вызов PTT внутри Multivoid
    if (g_pttSpoofs.fetch_add(1) == 0) Log("PTT spoof: first activation (vk=0x%X)", vk);
    return (SHORT)0x8001;
  }
  return r;
}

static void (*o_PushFrame)(void*, uint8_t*) = nullptr;
static void h_PushFrame(void* self, uint8_t* frame) {
  if (g_radio.load(std::memory_order_relaxed) && frame && frame[0] == 0) {
    frame[0] |= kFlagRadio;
    uint32_t n = g_framesFlagged.fetch_add(1) + 1;
    if (n == 1 || n % 250 == 0) Log("frames flagged radio: %u", n);
  }
  o_PushFrame(self, frame);
}

// ---------------- приём ----------------
static void (*o_ProcessFrame)(void*, uint8_t*, const uint8_t*) = nullptr;
static void h_ProcessFrame(void* self, uint8_t* ch, const uint8_t* f) {
  bool radio = false; int slot = -1;
  if (f && ch >= (uint8_t*)self) {
    size_t d = (size_t)(ch - (uint8_t*)self);
    if (d % kChannelStride == 0 && d / kChannelStride < kMaxSlots) slot = (int)(d / kChannelStride);
  }
  if (slot >= 0) {
    if (f[0] & kFlagStop) {
      g_chain[slot].reset();                                   // конец передачи: сбрасываем состояние фильтров
    } else if (f[0] & kFlagRadio) {
      uint64_t now = GetTickCount64();
      if (now > g_lastRadioMs[slot] + 400) g_chain[slot].reset();   // новая передача после паузы
      g_lastRadioMs[slot] = now;
      g_radioUntil[slot].store(now + 500);
      radio = true;
      uint32_t n = g_rxCount[slot].fetch_add(1) + 1;
      if (n == 1 || n % 250 == 0) Log("RX radio frames from slot %d: %u", slot, n);
    } else {
      g_radioUntil[slot].store(0);
    }
  }
  t_radioFrame = radio; t_slot = slot;
  o_ProcessFrame(self, ch, f);
  t_radioFrame = false;
}

// единственное место, где декодированный голос (int16, моно, 48 кГц) уходит на воспроизведение
static void (*o_PushPcm)(void*, uint8_t*, int16_t*, int) = nullptr;
static void h_PushPcm(void* self, uint8_t* ch, int16_t* samples, int count) {
  if (t_radioFrame && g_cfg.dsp && t_slot >= 0 && samples && count > 0 && count <= 1920) {
    static std::atomic<bool> logged[kMaxSlots];
    if (!logged[t_slot].exchange(true)) Log("DSP: processing radio voice from slot %d (block of %d samples)", t_slot, count);
    g_chain[t_slot].process(samples, count);
  }
  o_PushPcm(self, ch, samples, count);
}

static void (*o_SetSpeakerPos)(void*, int, float, float, float, bool) = nullptr;
static void h_SetSpeakerPos(void* self, int slot, float x, float y, float z, bool valid) {
  if (valid && g_hasRemote.load(std::memory_order_relaxed) && slot >= 0 && slot < kMaxSlots &&
      GetTickCount64() < g_radioUntil[slot].load()) {
    // говорящий по рации "стоит" в точке слушателя: расстояние 0 => полная громкость (направление звука игра берёт сама)
    const float* L = (const float*)((const uint8_t*)self + kListenerPos);
    x = L[0]; y = L[1]; z = L[2];
  }
  o_SetSpeakerPos(self, slot, x, y, z, valid);
}

static bool Matches(uintptr_t addr, const uint8_t* sig, size_t n) {
  __try { return memcmp((void*)addr, sig, n) == 0; } __except (1) { return false; }
}

static uintptr_t FindMultivoid() {
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     (LPCWSTR)&FindMultivoid, &self);
  HMODULE mods[1024]; DWORD need = 0;
  if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) return 0;
  for (DWORD i = 0; i < need / sizeof(HMODULE); ++i) {
    if (mods[i] == self) continue;
    if (GetProcAddress(mods[i], "start_mod") && GetProcAddress(mods[i], "SteamNetworkingSockets_LibV12"))
      return (uintptr_t)mods[i];
  }
  return 0;
}

static void PlayRadioSound(const std::vector<uint8_t>& wav) {
  if (g_cfg.sounds && !wav.empty())
    PlaySoundA((LPCSTR)wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

static DWORD WINAPI Worker(LPVOID) {
  GetModuleFileNameA(nullptr, g_dir, MAX_PATH);
  char* s = strrchr(g_dir, '\\'); if (s) *s = 0;
  char p[MAX_PATH]; snprintf(p, MAX_PATH, "%s\\MultivoidRadio.log", g_dir);
  g_log = fopen(p, "w");
  Log("MultivoidRadio stage4 v0.6 started");
  LoadConfig();
  for (int i = 0; i < kMaxSlots; ++i) g_chain[i].init(g_cfg, kVoiceRate, 0x9E3779B9u * (i + 1));
  g_wavOn = radio::synth::makeOn(g_cfg);
  g_wavOff = radio::synth::makeOff(g_cfg);

  for (int i = 0; i < 480 && !g_mvBase; ++i) { g_mvBase = FindMultivoid(); if (!g_mvBase) Sleep(500); }
  if (!g_mvBase) { Log("Multivoid module not found -- giving up"); return 0; }
  Log("Multivoid module at %p", (void*)g_mvBase);

  if (!Matches(g_mvBase + kRvaPushFrame,     kSigPushFrame,     sizeof(kSigPushFrame)) ||
      !Matches(g_mvBase + kRvaPttSite,       kSigPttSite,       sizeof(kSigPttSite)) ||
      !Matches(g_mvBase + kRvaProcessFrame,  kSigProcessFrame,  sizeof(kSigProcessFrame)) ||
      !Matches(g_mvBase + kRvaSetSpeakerPos, kSigSetSpeakerPos, sizeof(kSigSetSpeakerPos)) ||
      !Matches(g_mvBase + kRvaPushPcm,       kSigPushPcm,       sizeof(kSigPushPcm))) {
    Log("UNSUPPORTED Multivoid build (signatures differ from 0.9.292) -- hooks NOT installed");
    return 0;
  }
  Log("signatures OK (0.9.292)");

  MH_Initialize();
  HMODULE u32 = GetModuleHandleA("user32.dll");
  bool ok = MH_CreateHook((void*)GetProcAddress(u32, "GetAsyncKeyState"), (void*)h_GetAsyncKeyState, (void**)&o_GetAsyncKeyState) == MH_OK
         && MH_CreateHook((void*)(g_mvBase + kRvaPushFrame),     (void*)h_PushFrame,     (void**)&o_PushFrame) == MH_OK
         && MH_CreateHook((void*)(g_mvBase + kRvaProcessFrame),  (void*)h_ProcessFrame,  (void**)&o_ProcessFrame) == MH_OK
         && MH_CreateHook((void*)(g_mvBase + kRvaSetSpeakerPos), (void*)h_SetSpeakerPos, (void**)&o_SetSpeakerPos) == MH_OK
         && MH_CreateHook((void*)(g_mvBase + kRvaPushPcm),       (void*)h_PushPcm,       (void**)&o_PushPcm) == MH_OK
         && MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
  Log("hooks installed: %s", ok ? "yes" : "NO");

  char sp[MAX_PATH]; snprintf(sp, MAX_PATH, "%s\\MultivoidRadio.state", g_dir);
  char hp[MAX_PATH]; snprintf(hp, MAX_PATH, "%s\\MultivoidRadio.has", g_dir);
  bool last = false, lastHas = true; int tick = 0;
  for (;;) {                       // опрос файла состояния от Lua
    // файл читаем только если изменилось время записи (не открываем файл 100 раз в секунду)
    static FILETIME lastWrite{};
    static bool on_cached = false;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExA(sp, GetFileExInfoStandard, &fad) &&
        CompareFileTime(&fad.ftLastWriteTime, &lastWrite) != 0) {
      lastWrite = fad.ftLastWriteTime;
      if (FILE* f = fopen(sp, "rb")) { on_cached = (fgetc(f) == '1'); fclose(f); }
    }
    bool on = on_cached;
    if (on != last) {
      Log("radio %s", on ? "PRESSED (LMB with radio)" : "released");
      last = on;
      PlayRadioSound(on ? g_wavOn : g_wavOff);       // звук нажатия / отпускания
    }
    g_radio.store(on);
    if (++tick % 17 == 0) {          // раз в ~250 мс: есть ли пульт у игрока (файл от Lua; нет файла => считаем, что есть)
      bool has = true;
      if (FILE* f = fopen(hp, "rb")) { has = (fgetc(f) == '1'); fclose(f); }
      if (has != lastHas) { Log("listener has remote: %s", has ? "yes" : "no"); lastHas = has; }
      g_hasRemote.store(has);
    }
    Sleep(15);
  }
}

static uint64_t Stub() { return 0; }
static void* g_vtbl[64];
struct Dummy { void** vtbl; };
static Dummy g_dummy{g_vtbl};

extern "C" __declspec(dllexport) void* start_mod() {
  static std::atomic<bool> once{false};
  if (!once.exchange(true)) {
    for (auto& p : g_vtbl) p = (void*)&Stub;
    CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
  }
  return &g_dummy;
}
extern "C" __declspec(dllexport) void uninstall_mod(void*) {}
