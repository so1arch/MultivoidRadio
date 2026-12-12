// radio_dsp.h -- обработка голоса "рации" и синтез звуков по ТЗ (radio-sound-spec.md).
// Без зависимостей от Windows: проверяется отдельным тестом.
#pragma once
// windows.h определяет макросы min/max, которые ломают std::min/std::max -- убираем их (на случай любого порядка include)
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace radio {
constexpr double kPi = 3.14159265358979323846;

struct Config {
  bool   dmr = true;          // true: DMR (цифра), false: аналог FM
  double degrade = 65;        // «Ухудшение качества голоса», %
  double signal = 85;         // «Качество связи», %
  double mic = 85;            // «Громкость голоса», %
  double noise = 0;           // «Фоновый шум эфира», %
  double hiss = 55;           // «Шипение», %
  double hissLenMs = 140;     // «Длина шипения», мс
  int    permit = 0;          // 0 = Motorola Talk Permit, 1 = один писк, 2 = нет
  double soundVolume = 100;   // громкость звуков начала/конца, %
  double outVolume = 100;     // итоговая громкость обработанного голоса, %
  bool   dsp = true;          // обработка голоса включена
  bool   sounds = true;       // звуки начала/конца включены
};

// ---------- biquad (формулы как в браузере/Chromium) ----------
struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
  void reset() { z1 = z2 = 0; }
  void setNorm(double B0, double B1, double B2, double A0, double A1, double A2) {
    b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
  }
  // у lowpass/highpass в WebAudio "Q" задаётся в децибелах (резонанс)
  void lowpass(double f, double resDb, double sr) {
    double c = std::min(f / (sr * 0.5), 0.9999);
    double g = std::pow(10.0, 0.05 * std::max(0.0, resDb));
    double d = std::sqrt((4 - std::sqrt(std::max(0.0, 16 - 16 / (g * g)))) / 2);
    double th = kPi * c, sn = 0.5 * d * std::sin(th);
    double beta = 0.5 * (1 - sn) / (1 + sn), gamma = (0.5 + beta) * std::cos(th);
    double alpha = 0.25 * (0.5 + beta - gamma);
    setNorm(2 * alpha, 4 * alpha, 2 * alpha, 1, -2 * gamma, 2 * beta);
  }
  void highpass(double f, double resDb, double sr) {
    double c = std::min(f / (sr * 0.5), 0.9999);
    double g = std::pow(10.0, 0.05 * std::max(0.0, resDb));
    double d = std::sqrt((4 - std::sqrt(std::max(0.0, 16 - 16 / (g * g)))) / 2);
    double th = kPi * c, sn = 0.5 * d * std::sin(th);
    double beta = 0.5 * (1 - sn) / (1 + sn), gamma = (0.5 + beta) * std::cos(th);
    double alpha = 0.25 * (0.5 + beta + gamma);
    setNorm(2 * alpha, -4 * alpha, 2 * alpha, 1, -2 * gamma, 2 * beta);
  }
  void peaking(double f, double q, double dbGain, double sr) {
    double A = std::pow(10.0, dbGain / 40), w0 = 2 * kPi * f / sr;
    double alpha = std::sin(w0) / (2 * q), k = std::cos(w0);
    setNorm(1 + alpha * A, -2 * k, 1 - alpha * A, 1 + alpha / A, -2 * k, 1 - alpha / A);
  }
  inline double process(double x) {       // transposed direct form II
    double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

struct Rng {
  uint32_t s = 2463534242u;
  inline uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
  inline double uni() { return (next() >> 8) * (1.0 / 16777216.0); }          // [0,1)
  inline double bi() { return uni() * 2 - 1; }                                   // [-1,1)
};

// ---------- обработка голоса одного говорящего (состояние живёт между блоками одной передачи) ----------
class VoiceChain {
 public:
  void init(const Config& c, double sampleRate, uint32_t seed) {
    cfg_ = c; sr_ = sampleRate; rng_.s = seed ? seed : 1u;
    const double q = c.degrade / 100, bad = 1 - c.signal / 100;
    inGain_ = c.mic / 100 * 1.4;
    hp_.highpass(340 + q * 160, 1.1, sr_);
    // компрессор: порог -24 дБ, колено 8 дБ, ratio 6.5+6q, атака 5 мс, спад 120 мс
    thr_ = -24; knee_ = 8; ratio_ = 6.5 + 6 * q;
    atk_ = std::exp(-1.0 / (sr_ * 0.005)); rel_ = std::exp(-1.0 / (sr_ * 0.12));
    // автоусиление компрессора как в браузере: (1/выход_на_0dBFS)^0.6
    double yDb0 = thr_ + (0 - thr_) / ratio_;
    makeup_ = std::pow(10.0, (-yDb0) * 0.6 / 20.0);
    postGain_ = 1.35;
    const double k0 = (c.dmr ? 0.18 : 0.45) + q * 0.5;
    K_ = 1.2 + k0 * 5.5; invTanhK_ = 1.0 / std::tanh(K_);
    rate_ = (c.dmr ? 11500.0 : 14000.0) - q * 6500;
    step_ = sr_ / rate_;
    Q_ = c.dmr ? std::max(10.0, std::round(96 - q * 82)) : std::max(24.0, std::round(128 - q * 100));
    jitter_ = q * 0.2;
    bad_ = bad; dmr_ = c.dmr;
    mid_.peaking(1550, 1.9, 5.5, sr_);
    lp_.lowpass(2750 - q * 750, 1.1, sr_);
    noiseGain_ = c.noise / 100 * 0.25;
    outGain_ = 0.95 * c.outVolume / 100;
    reset();
  }
  void reset() {
    hp_.reset(); mid_.reset(); lp_.reset();
    env_ = 0; cnt_ = 0; hold_ = 0; drop_ = 0; held_ = 0; ph_ = 0; pink_ = 0;
  }
  // in-place, int16 моно
  void process(int16_t* s, int n) {
    for (int i = 0; i < n; ++i) {
      double x = s[i] / 32768.0 * inGain_;
      if (noiseGain_ > 0) { pink_ = 0.96 * pink_ + rng_.bi() * 0.15; x += pink_ * 0.18 * noiseGain_; }
      x = hp_.process(x);
      x = compress(x) * makeup_ * postGain_;
      x = std::max(-1.0, std::min(1.0, x));
      x = std::tanh(x * K_) * invTanhK_;
      x = crush(x);
      x = mid_.process(x);
      x = lp_.process(x);
      x = std::max(-1.0, std::min(1.0, x * outGain_));
      s[i] = (int16_t)std::lrint(x * 32767.0);
    }
  }

 private:
  double compress(double x) {
    double a = std::fabs(x);
    double xDb = 20 * std::log10(a + 1e-9);
    double over = xDb - thr_, yDb;
    if (2 * over < -knee_) yDb = xDb;
    else if (2 * std::fabs(over) <= knee_) { double t = over + knee_ / 2; yDb = xDb + (1 / ratio_ - 1) * t * t / (2 * knee_); }
    else yDb = thr_ + over / ratio_;
    double targetDb = std::min(0.0, yDb - xDb);                // <= 0 (уменьшение)
    double coef = (targetDb < env_) ? atk_ : rel_;             // атака при росте сжатия
    env_ = coef * env_ + (1 - coef) * targetDb;
    return x * std::pow(10.0, env_ / 20.0);
  }
  double crush(double s) {
    const double sr = sr_;
    if (drop_ > 0) {
      --drop_; ph_ += 0.24;
      return (drop_ > sr * 0.025) ? held_ * std::sin(ph_) * 0.55 : 0.0;
    }
    if (dmr_ && bad_ > 0.15 && rng_.uni() < std::pow(bad_, 1.8) * 3.2e-4) {
      drop_ = (int)std::floor(sr * (0.045 + rng_.uni() * 0.075)); held_ = hold_; ph_ = 0;
    }
    if (!dmr_ && bad_ > 0.2 && rng_.uni() < bad_ * 0.002) s += rng_.bi() * bad_ * 0.35;
    cnt_ += 1.0;
    double thr = step_ + (rng_.uni() < jitter_ ? 1.0 : 0.0);
    if (cnt_ >= thr) { cnt_ -= thr; hold_ = std::round(s * Q_) / Q_; }
    return std::max(-1.0, std::min(1.0, hold_));
  }

  Config cfg_; double sr_ = 48000; Rng rng_;
  Biquad hp_, mid_, lp_;
  double outGain_ = 0.95, inGain_ = 1, thr_ = -24, knee_ = 8, ratio_ = 10, atk_ = 0, rel_ = 0, env_ = 0, makeup_ = 1, postGain_ = 1.35;
  double K_ = 4, invTanhK_ = 1, rate_ = 7000, step_ = 7, Q_ = 43, jitter_ = 0.13, bad_ = 0.15, noiseGain_ = 0;
  bool dmr_ = true;
  double cnt_ = 0, hold_ = 0, held_ = 0, ph_ = 0, pink_ = 0; int drop_ = 0;
};

// ---------- синтез звуков начала/конца передачи (WAV 44100 Гц, 16 бит, моно) ----------
namespace synth {
constexpr double kSr = 44100.0;

inline void addTone(std::vector<float>& out, double t0, double f, double dur, bool triangle, double amp) {
  Biquad lp; lp.lowpass(2800, 1.0, kSr);
  size_t i0 = (size_t)(t0 * kSr), n = (size_t)((dur + 0.005) * kSr);
  double ph = 0;
  for (size_t i = 0; i < n && i0 + i < out.size(); ++i) {
    double t = i / kSr;
    double osc = triangle ? (2 * std::fabs(2 * (ph - std::floor(ph + 0.5))) - 1) : std::sin(2 * kPi * ph);
    ph += f / kSr;
    double g;
    if (t < 0.003) g = 0.001 + (amp - 0.001) * (t / 0.003);
    else if (t < dur - 0.006) g = amp;
    else if (t < dur) g = amp * std::pow(0.001 / amp, (t - (dur - 0.006)) / 0.006);
    else g = 0.001;
    out[i0 + i] += (float)(lp.process(osc) * g);
  }
}

inline void addHiss(std::vector<float>& out, double t0, double len, double k, uint32_t seed) {
  if (k <= 0) return;
  Rng r; r.s = seed;
  Biquad hp, lp; hp.highpass(700, 1.0, kSr); lp.lowpass(3600, 1.0, kSr);
  double a = 0.32 * k;
  size_t i0 = (size_t)(t0 * kSr), n = (size_t)((len + 0.05) * kSr);
  for (size_t i = 0; i < n && i0 + i < out.size(); ++i) {
    double t = i / kSr, g;
    if (t < 0.006) g = 0.0001 + (a - 0.0001) * (t / 0.006);
    else if (t < len * 0.3) g = a;
    else if (t < len) g = a * std::pow(0.0004 / a, (t - len * 0.3) / (len * 0.7));
    else g = 0.0004;
    out[i0 + i] += (float)(lp.process(hp.process(r.bi())) * g);
  }
}

inline std::vector<uint8_t> toWav(const std::vector<float>& x, double volumePct) {
  const uint32_t n = (uint32_t)x.size(), dataBytes = n * 2;
  std::vector<uint8_t> w(44 + dataBytes);
  auto p32 = [&](size_t o, uint32_t v) { std::memcpy(&w[o], &v, 4); };
  auto p16 = [&](size_t o, uint16_t v) { std::memcpy(&w[o], &v, 2); };
  std::memcpy(&w[0], "RIFF", 4); p32(4, 36 + dataBytes); std::memcpy(&w[8], "WAVEfmt ", 8);
  p32(16, 16); p16(20, 1); p16(22, 1); p32(24, 44100); p32(28, 44100 * 2); p16(32, 2); p16(34, 16);
  std::memcpy(&w[36], "data", 4); p32(40, dataBytes);
  const double gain = 0.95 * volumePct / 100.0;
  for (uint32_t i = 0; i < n; ++i) {
    double v = std::max(-1.0, std::min(1.0, x[i] * gain));
    int16_t s = (int16_t)std::lrint(v * (v < 0 ? 32768.0 : 32767.0));
    std::memcpy(&w[44 + i * 2], &s, 2);
  }
  return w;
}

// radio_on: Talk Permit (+шипение), как в страничке-эталоне
inline std::vector<uint8_t> makeOn(const Config& c) {
  const double hl = c.hissLenMs / 1000;
  std::vector<float> x((size_t)((0.2 + hl + 0.1) * kSr), 0.f);
  const double t = 0.001;
  if (c.permit == 0) { addTone(x, t + 0.014, 1320, 0.034, true, 0.2); addTone(x, t + 0.056, 1760, 0.042, true, 0.2); }
  else if (c.permit == 1) addTone(x, t + 0.015, 1480, 0.052, false, 0.18);
  addHiss(x, t, hl, c.hiss / 100, 12345u);
  return toWav(x, c.soundVolume);
}
// radio_off: только шипение (щелчок отключён)
inline std::vector<uint8_t> makeOff(const Config& c) {
  const double hl = c.hissLenMs / 1000;
  std::vector<float> x((size_t)((0.1 + hl + 0.1) * kSr), 0.f);
  addHiss(x, 0.002, hl, c.hiss / 100, 67890u);
  return toWav(x, c.soundVolume);
}
}  // namespace synth
}  // namespace radio
