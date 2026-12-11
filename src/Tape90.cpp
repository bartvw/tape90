// Tape 90 - an MPC Sample Knob FX by uniqid
//
// A cassette effect: tone shaping, tape saturation and the dull, wandering
// top end of a worn tape. All code here is original.
//
// Chain (both channels get the same treatment and share the Wear process):
//   input -> fixed tone (resonant high-pass ~22 Hz with a low shelf: a
//            "head bump"; a broad +3.7 dB peak at 10 kHz; one-pole 17.3 kHz)
//         -> Tone (resonant high-pass rising with the knob; above 50 a
//            steep high cut)
//         -> Drive: pre-gain -> atan saturator -> post-gain
//         -> Wear: the signal blended with a one-pole low-pass of itself
//            whose cutoff drops in random, clocked dips below a ceiling
//         -> level
//
// Parameter 0 is "Level" on purpose: the MPC nudges parameter 0 when it
// prepares the plugin, and a brief level change is harmless (it is also
// held for 50 ms after a reset).

#include "mpc_plugin.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

enum ParamIndex
{
    kLevel = 0,  // dB
    kTone,       // 0..100
    kWear,       // 0..100
    kDrive,      // 0..100
    kPeakMeter,  // read-only meter: output peak / CLIP (value set by the plugin)
    kSatMeter,   // read-only meter: saturator gain reduction in dB (value set by the plugin)
    kNumParams
};

constexpr int    kMaxChannels = 2;
constexpr double kPi          = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Design values (see README.md, "How it works")
// ---------------------------------------------------------------------------
// Fixed tone, relative to 1 kHz.
constexpr double kBumpHpHz = 22.428, kBumpHpQ = 1.1324;
constexpr double kBumpShelfHz = 25.421, kBumpShelfDb = 2.8462, kBumpShelfS = 1.6221;
constexpr double kPeakHz = 9987.2, kPeakDb = 3.7056, kPeakQ = 0.7283;
constexpr double kTopLpHz = 17301.8;

// Tone, defined at 0 (no filter), 25, 50, 75 and 100: a two-pole high-pass
// (frequency and Q), a one-pole high-pass, a high shelf, a peak and a gain.
// The shelf and peak are 0 dB (no effect) up to 50 and fade in above it.
struct ToneDef
{
    double hpHz, hpQ, hp1Hz, cutHz, cutDb, cutS, pkHz, pkDb, pkQ, gainDb;
};
constexpr ToneDef kToneDef[4] = {   // Tone 25, 50, 75, 100
    { 99.57, 1.403,  25.78, 8153.9,   0.000, 1.390,  5972.5, 0.000, 1.024, 0.045},
    {181.05, 1.4034, 25.12, 8153.9,   0.000, 1.390,  5972.5, 0.000, 1.024, 0.082},
    {262.35, 1.393,  25.01, 8153.9, -11.582, 1.390,  5972.5, 2.166, 1.024, 0.149},
    {343.15, 1.378,  24.81, 4771.9, -32.100, 1.281, 10372.7, 3.627, 1.056, 0.239},
};
// Below 25 the high-pass starts from these (effectively off at Tone 0).
constexpr double kT0HpHz = 10.0, kT0HpQ = 0.7071, kT0Hp1Hz = 5.0;

// Drive: atan saturator, pre/post gains (dB) at Drive 0 / 25 / 50 / 75 / 100.
constexpr float kPreDb[5]  = {0.080f, 4.140f, 8.680f, 13.440f, 18.200f};
constexpr float kPostDb[5] = {2.086f, -1.237f, -4.212f, -6.820f, -9.281f};

// Wear: the signal blended with a one-pole low-pass of itself,
// (1 - mix) * dry + mix * low-pass. The low-pass's log-cutoff sits at a
// ceiling and drops in random dips, from a clocked two-state process. The
// knob sets the blend and how often and how long the cutoff dips.
struct WearParams
{
    double wear, mix, ceilingHz, tickMs, pStayDull, pStayClear, depthLo, depthHi, tauMs;
};
constexpr int kNumWear = 8;
constexpr WearParams kWearDef[kNumWear] = {
    {  1.6667, 0.09, 5749.0, 25.0, 0.815, 0.9933, 2.0, 2.45, 15.0},
    {  5.0,    0.20, 5805.0, 25.0, 0.839, 0.9844, 2.0, 2.45, 15.0},
    {  8.3333, 0.30, 5853.0, 25.0, 0.832, 0.9814, 2.0, 2.45, 15.0},
    { 16.6667, 0.50, 5801.0, 25.0, 0.803, 0.9703, 2.0, 2.45, 15.0},
    { 25.0,    0.63, 5805.0, 25.0, 0.825, 0.9366, 2.0, 2.45, 15.0},
    { 50.0,    0.86, 5761.0, 75.0, 0.450, 0.5000, 2.0, 2.45, 10.0},
    { 75.0,    0.94, 5781.0, 50.0, 0.600, 0.3500, 2.0, 2.45, 20.0},
    {100.0,    0.97, 5386.0, 25.0, 0.450, 0.2000, 2.0, 2.45, 15.0},
};

constexpr int kCtrlBlock = 16;   // samples between Wear cutoff / Tone coefficient updates

// ---------------------------------------------------------------------------
struct Biquad
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    void set(double B0, double B1, double B2, double A0, double A1, double A2)
    {
        b0 = (float)(B0 / A0); b1 = (float)(B1 / A0); b2 = (float)(B2 / A0);
        a1 = (float)(A1 / A0); a2 = (float)(A2 / A0);
    }
    float process(float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }
    void flushDenormals()
    {
        if (std::fabs(z1) < 1e-20f) z1 = 0;
        if (std::fabs(z2) < 1e-20f) z2 = 0;
    }
    static double clampF(double rate, double f) { return std::fmin(f, 0.45 * rate); }

    void identity() { set(1, 0, 0, 1, 0, 0); }
    void gain(double gdb) { set(std::pow(10.0, gdb / 20.0), 0, 0, 1, 0, 0); }
    void shelf(double rate, double f0, double gdb, double S, bool high)
    {
        f0 = clampF(rate, f0);
        const double A = std::pow(10.0, gdb / 40.0), w = 2 * kPi * f0 / rate, c = std::cos(w);
        const double al = std::sin(w) / 2 * std::sqrt(std::fmax(1e-9, (A + 1 / A) * (1 / S - 1) + 2));
        const double sa = 2 * std::sqrt(A) * al;
        if (!high)
            set(A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa),
                (A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa);
        else
            set(A * ((A + 1) + (A - 1) * c + sa), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sa),
                (A + 1) - (A - 1) * c + sa, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sa);
    }
    void peak(double rate, double f0, double gdb, double Q)
    {
        f0 = clampF(rate, f0);
        const double A = std::pow(10.0, gdb / 40.0), w = 2 * kPi * f0 / rate, al = std::sin(w) / (2 * Q), c = std::cos(w);
        set(1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
    }
    void highPass2(double rate, double f0, double Q)
    {
        const double w = 2 * kPi * f0 / rate, al = std::sin(w) / (2 * Q), c = std::cos(w);
        set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
    }
    void highPass1(double rate, double fc)
    {
        const double K = std::tan(kPi * fc / rate);
        set(1, -1, 0, 1 + K, K - 1, 0);
    }
    void lowPass1(double rate, double fc)
    {
        fc = clampF(rate, fc);
        const double K = std::tan(kPi * fc / rate);
        set(K, K, 0, 1 + K, K - 1, 0);
    }
};

// Small, fast random numbers (xorshift32).
struct Rng
{
    uint32_t s = 0x6D2B79F5u;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    double uniform() { return (double)(next() >> 8) * (1.0 / 16777216.0); }   // [0,1)
};

inline double lerp(double a, double b, double t) { return a + (b - a) * t; }
inline double loglerp(double a, double b, double t) { return std::exp(lerp(std::log(a), std::log(b), t)); }

} // namespace

class Tape90 : public mpc::Plugin
{
public:
    Tape90() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::floatParam("level", "Level", -24.0f, 12.0f, 0.0f, "dB", 1));
        addParam(mpc::floatParam("tone", "Tone", 0.0f, 100.0f, 0.0f, "", 0));
        addParam(mpc::floatParam("wear", "Wear", 0.0f, 100.0f, 50.0f, "", 0));
        addParam(mpc::floatParam("drive", "Drive", 0.0f, 100.0f, 50.0f, "", 0));
        // Read-only meters. The DSP ignores their values; the plugin moves
        // them itself so the knob shows the reading (see updateMeters()).
        addParam(mpc::floatParam("peakmeter", "Peak", 0.0f, 1.0f, 0.0f, "", 2));
        addParam(mpc::floatParam("satmeter", "Sat", 0.0f, 1.0f, 0.0f, "", 2));

        addProgram("Default",   {0.0f, 0.0f, 50.0f, 50.0f, 0.0f, 0.0f});
        addProgram("Clean",     {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f});
        addProgram("Worn Out",  {0.0f, 50.0f, 100.0f, 100.0f, 0.0f, 0.0f});
        addProgram("Telephone", {0.0f, 100.0f, 0.0f, 50.0f, 0.0f, 0.0f});
    }

    void prepare(double sampleRate, int maxBlockSize) override
    {
        (void)maxBlockSize;
        rate_ = sampleRate;
        inFadeStep_ = (float)(1.0 / (0.005 * rate_));   // 5 ms fade-in after a reset
        smooth_ = 1.0f - (float)std::exp(-1.0 / (0.02 * rate_));                 // 20 ms knob smoothing
        smoothCtrl_ = 1.0f - (float)std::exp(-(double)kCtrlBlock / (0.02 * rate_));
        for (int ch = 0; ch < kMaxChannels; ++ch)
        {
            bumpHp_[ch].highPass2(rate_, kBumpHpHz, kBumpHpQ);
            bumpShelf_[ch].shelf(rate_, kBumpShelfHz, kBumpShelfDb, kBumpShelfS, false);
            peak_[ch].peak(rate_, kPeakHz, kPeakDb, kPeakQ);
            topLp_[ch].lowPass1(rate_, kTopLpHz);
        }
        setLatency(0);
        reset();
    }

    void reset() override
    {
        for (int ch = 0; ch < kMaxChannels; ++ch)
        {
            bumpHp_[ch].reset(); bumpShelf_[ch].reset(); peak_[ch].reset(); topLp_[ch].reset();
            for (auto& b : tone_[ch]) b.reset();
            wearZ_[ch] = 0.0f;
        }
        tone_s_ = get(kTone);
        toneFor_ = -1.0f;
        updateTone(tone_s_);
        wear_s_ = get(kWear);
        wearFor_ = -1.0f;
        updateWear(wear_s_);
        wearMix_ = wearMixT_;
        drive_s_ = get(kDrive);
        driveGains(drive_s_, pre_, post_);
        // Wear process: start clear, at the ceiling.
        wearState_ = 0; wearTarget_ = 0; wearS1_ = wearS2_ = 0; tickAcc_ = 0;
        wearG_ = cutoffCoef(wearPar_.ceilingHz);
        ctrlCount_ = 0;
        inFade_ = 0.0f;
        levelHold_ = (int)(0.05 * rate_);              // ignore the parameter-0 nudge
        level_ = dbToGain(get(kLevel));
        peakDb_ = -120.0f; clipHold_ = 0.0f; satMeter_ = 0.0f; meterTimer_ = 0.0f;
    }

    void process(mpc::ProcessContext& ctx) override
    {
        const int n   = ctx.numFrames;
        const int nch = mpc::clamp(ctx.numOutputs, 0, kMaxChannels);
        if (nch == 0) return;

        const float levelT = levelHold_ > 0 ? level_ : dbToGain(get(kLevel));
        levelHold_ = levelHold_ > n ? levelHold_ - n : 0;
        const float toneT = get(kTone), wearT = get(kWear), driveT = get(kDrive);
        float preT, postT;
        driveGains(driveT, preT, postT);

        float blockPeak = 0.0f, satSum = 0.0f;
        int   satCount = 0;
        for (int i = 0; i < n; ++i)
        {
            // In-place processing: read every input of this frame first.
            float in[kMaxChannels] = {0, 0};
            for (int ch = 0; ch < nch; ++ch)
            {
                const bool has = ctx.inputs && ch < ctx.numInputs && ctx.inputs[ch];
                in[ch] = has ? ctx.inputs[ch][i] : (ch > 0 ? in[0] : 0.0f);   // mono in -> both
            }

            // Control rate: knob smoothing for Tone and Wear, Wear cutoff.
            if (ctrlCount_ == 0)
            {
                tone_s_ += smoothCtrl_ * (toneT - tone_s_);
                wear_s_  += smoothCtrl_ * (wearT - wear_s_);
                if (std::fabs(tone_s_ - toneFor_) > 0.01f) updateTone(tone_s_);
                if (std::fabs(wear_s_ - wearFor_) > 0.01f) updateWear(wear_s_);
                wearG_ = cutoffCoef(std::exp2(logCeiling_ - (double)wearS2_));
            }
            if (++ctrlCount_ == kCtrlBlock) ctrlCount_ = 0;

            level_ += smooth_ * (levelT - level_);
            wearMix_ += smooth_ * (wearMixT_ - wearMix_);
            pre_   += smooth_ * (preT - pre_);
            post_  += smooth_ * (postT - post_);

            // Wear process (shared by both channels).
            if (wearOn_)
            {
                tickAcc_ += 1.0;
                if (tickAcc_ >= tickLen_)
                {
                    tickAcc_ -= tickLen_;
                    if (wearState_) wearState_ = rng_.uniform() < wearPar_.pStayDull ? 1 : 0;
                    else           wearState_ = rng_.uniform() < wearPar_.pStayClear ? 0 : 1;
                    wearTarget_ = wearState_ ? (float)lerp(wearPar_.depthLo, wearPar_.depthHi, rng_.uniform()) : 0.0f;
                }
                wearS1_ = wearA_ * wearS1_ + (1 - wearA_) * wearTarget_;
                wearS2_ = wearA_ * wearS2_ + (1 - wearA_) * wearS1_;
            }

            for (int ch = 0; ch < nch; ++ch)
            {
                float x = in[ch] * inFade_;
                x = topLp_[ch].process(peak_[ch].process(bumpShelf_[ch].process(bumpHp_[ch].process(x))));
                for (int k = 0; k < toneStages_; ++k) x = tone_[ch][k].process(x);
                const float u = pre_ * x;
                float y = post_ * std::atan(u);
                if (ch == 0 && std::fabs(u) > 1e-4f)
                {
                    satSum += std::fabs(u) * std::fabs(u);
                    satCount += 1;
                    satAtan_ += std::fabs(std::atan(u)) * std::fabs(std::atan(u));
                }
                if (wearOn_)
                {
                    // Switched on (Wear moved up from 0): start the filter
                    // settled on the current sample, so it doesn't click.
                    if (wearInit_) wearZ_[ch] = y;
                    // One-pole low-pass, TPT form (stable while the cutoff moves).
                    const float v = (y - wearZ_[ch]) * wearG_;
                    const float lp = v + wearZ_[ch];
                    wearZ_[ch] = lp + v;
                    y += wearMix_ * (lp - y);   // blend: (1 - mix) * dry + mix * low-pass
                }
                const float o = y * level_;
                ctx.outputs[ch][i] = o;
                blockPeak = std::fmax(blockPeak, std::fabs(o));
            }
            wearInit_ = false;
            if (inFade_ < 1.0f) inFade_ = std::fmin(1.0f, inFade_ + inFadeStep_);
        }
        drive_s_ = driveT;
        for (int ch = 0; ch < nch; ++ch)
        {
            bumpHp_[ch].flushDenormals(); bumpShelf_[ch].flushDenormals();
            peak_[ch].flushDenormals(); topLp_[ch].flushDenormals();
            for (auto& b : tone_[ch]) b.flushDenormals();
            if (std::fabs(wearZ_[ch]) < 1e-20f) wearZ_[ch] = 0;
        }
        // Saturator gain reduction over the block: RMS of atan(u) vs RMS of u.
        float satDb = 0.0f;
        if (satCount > 0 && satSum > 0.0f)
            satDb = 10.0f * std::log10(std::fmax(1e-12f, satAtan_) / satSum);
        satAtan_ = 0.0f;
        updateMeters(n, blockPeak, satDb);
    }

    // Meter text, asked for by the host (any thread): reads only atomics.
    bool formatValue(int index, float plainValue, std::string& out) override
    {
        (void)plainValue;
        char buf[16];
        if (index == kPeakMeter)
        {
            if (clipShown_.load(std::memory_order_relaxed)) { out = "CLIP"; return true; }
            const float db = peakDbShown_.load(std::memory_order_relaxed);
            if (db <= -60.0f) out = "-inf";
            else { std::snprintf(buf, sizeof buf, "%.1fdB", db); out = buf; }
            return true;
        }
        if (index == kSatMeter)
        {
            std::snprintf(buf, sizeof buf, "%.0fdB", satShown_.load(std::memory_order_relaxed));
            out = buf;
            return true;
        }
        return false;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Tape 90";
        info.vendor       = "uniqid";      // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 1100;
        info.isInstrument = false;
        info.numInputs    = 2;
        info.numOutputs   = 2;
        info.tailSamples  = 9600;          // ~0.2 s: the 22 Hz resonance rings briefly
        return info;
    }
    static constexpr char kUid[5] = "XwHj";

    static float dbToGain(float dB) { return std::pow(10.0f, dB * 0.05f); }

    float cutoffCoef(double fc) const
    {
        return (float)(std::tan(kPi * std::fmin(fc, 0.45 * rate_) / rate_)
                       / (1.0 + std::tan(kPi * std::fmin(fc, 0.45 * rate_) / rate_)));
    }

    static void driveGains(float drive, float& pre, float& post)
    {
        const float d  = mpc::clamp(drive, 0.0f, 100.0f);
        const int   lo = std::min(3, (int)(d / 25.0f));
        const float t  = (d - 25.0f * (float)lo) / 25.0f;
        pre  = dbToGain(kPreDb[lo] + (kPreDb[lo + 1] - kPreDb[lo]) * t);
        post = dbToGain(kPostDb[lo] + (kPostDb[lo + 1] - kPostDb[lo]) * t);
    }

    // Tone filters for a knob value. Defined at 0 (none), 25, 50, 75 and
    // 100. In between: the two-pole high-pass's frequency and Q linearly
    // (its frequency is linear in the knob), the other frequencies in log,
    // gains in dB linearly.
    void updateTone(float tone)
    {
        toneFor_ = tone;
        Biquad b[5];
        int    nst = 0;
        if (tone > 0.0f && tone < 25.0f)
        {
            const double t = tone / 25.0;
            const ToneDef& e = kToneDef[0];
            b[0].highPass2(rate_, lerp(kT0HpHz, e.hpHz, t), lerp(kT0HpQ, e.hpQ, t));
            b[1].highPass1(rate_, loglerp(kT0Hp1Hz, e.hp1Hz, t));
            b[2].gain(lerp(0.0, e.gainDb, t));
            nst = 3;
        }
        else if (tone >= 25.0f)
        {
            const double v = std::fmin(tone, 100.0f);
            const int    lo = std::min(2, (int)((v - 25.0) / 25.0));
            const double t = (v - 25.0 - 25.0 * lo) / 25.0;
            const ToneDef& a = kToneDef[lo];
            const ToneDef& e = kToneDef[lo + 1];
            b[0].highPass2(rate_, lerp(a.hpHz, e.hpHz, t), lerp(a.hpQ, e.hpQ, t));
            b[1].highPass1(rate_, loglerp(a.hp1Hz, e.hp1Hz, t));
            b[2].gain(lerp(a.gainDb, e.gainDb, t));
            b[3].shelf(rate_, loglerp(a.cutHz, e.cutHz, t), lerp(a.cutDb, e.cutDb, t), lerp(a.cutS, e.cutS, t), true);
            b[4].peak(rate_, loglerp(a.pkHz, e.pkHz, t), lerp(a.pkDb, e.pkDb, t), lerp(a.pkQ, e.pkQ, t));
            nst = 5;
        }
        // Keep each channel's filter state; only the coefficients change.
        for (int ch = 0; ch < kMaxChannels; ++ch)
            for (int k = 0; k < 5; ++k)
            {
                Biquad& d = tone_[ch][k];
                if (k < nst) { d.b0 = b[k].b0; d.b1 = b[k].b1; d.b2 = b[k].b2; d.a1 = b[k].a1; d.a2 = b[k].a2; }
                else if (k >= toneStages_) d.reset();
            }
        if (nst < toneStages_)
            for (int ch = 0; ch < kMaxChannels; ++ch)
                for (int k = nst; k < 5; ++k) tone_[ch][k].reset();
        toneStages_ = nst;
    }

    // Wear parameters for a knob value. Defined at the points in kWearDef;
    // in between, the ceiling is interpolated in log and everything else
    // linearly. Below the first point the blend fades out, reaching no
    // effect at 0.
    void updateWear(float wear)
    {
        wearFor_ = wear;
        if (wear > 0.0f && !wearOn_) wearInit_ = true;
        wearOn_ = wear > 0.0f;
        WearParams p = kWearDef[0];
        const double w = std::fmin(wear, 100.0f);
        if (w < kWearDef[0].wear)
            p.mix = kWearDef[0].mix * std::fmax(0.0, w) / kWearDef[0].wear;
        else
        {
            int lo = 0;
            while (lo < kNumWear - 2 && w > kWearDef[lo + 1].wear) ++lo;
            const WearParams& a = kWearDef[lo];
            const WearParams& b = kWearDef[lo + 1];
            const double t = std::fmin(1.0, (w - a.wear) / (b.wear - a.wear));
            p.wear       = w;
            p.mix        = lerp(a.mix, b.mix, t);
            p.ceilingHz  = loglerp(a.ceilingHz, b.ceilingHz, t);
            p.tickMs     = lerp(a.tickMs, b.tickMs, t);
            p.pStayDull  = lerp(a.pStayDull, b.pStayDull, t);
            p.pStayClear = lerp(a.pStayClear, b.pStayClear, t);
            p.depthLo    = lerp(a.depthLo, b.depthLo, t);
            p.depthHi    = lerp(a.depthHi, b.depthHi, t);
            p.tauMs      = lerp(a.tauMs, b.tauMs, t);
        }
        wearPar_ = p;
        wearMixT_ = wearOn_ ? (float)p.mix : 0.0f;
        logCeiling_ = std::log2(p.ceilingHz);
        tickLen_ = p.tickMs * 1e-3 * rate_;
        wearA_ = (float)std::exp(-1.0 / (p.tauMs * 1e-3 * rate_));
        if (!wearOn_) { wearS1_ = wearS2_ = 0; wearTarget_ = 0; wearState_ = 0; }
    }

    // Meters: peak with a 20 dB/s fall, CLIP held for 2 s after any output
    // sample over full scale; saturator gain reduction smoothed over ~150 ms.
    // About 4 times a second, if the shown text would change, the meter
    // parameters are moved to match and the host is told.
    void updateMeters(int n, float blockPeak, float blockSatDb)
    {
        const float sec = (float)n / (float)rate_;
        if (blockPeak > 1.0f) clipHold_ = 2.0f;
        else clipHold_ = std::fmax(0.0f, clipHold_ - sec);
        const float pdb = blockPeak > 1e-6f ? 20.0f * std::log10(blockPeak) : -120.0f;
        peakDb_ = std::fmax(pdb, peakDb_ - 20.0f * sec);
        const float k = 1.0f - std::exp(-sec / 0.15f);
        satMeter_ += k * (blockSatDb - satMeter_);

        meterTimer_ += sec;
        if (meterTimer_ < 0.25f) return;
        meterTimer_ = 0.0f;

        const bool  clip  = clipHold_ > 0.0f;
        const float pShow = std::round(std::fmax(peakDb_, -60.0f) * 10.0f) / 10.0f;
        const float sShow = std::round(satMeter_) + 0.0f;   // + 0.0f turns -0 into 0
        const bool  peakChanged = clip != clipShown_.load(std::memory_order_relaxed)
                               || pShow != peakDbShown_.load(std::memory_order_relaxed);
        const bool  satChanged = sShow != satShown_.load(std::memory_order_relaxed);
        clipShown_.store(clip, std::memory_order_relaxed);
        peakDbShown_.store(pShow, std::memory_order_relaxed);
        satShown_.store(sShow, std::memory_order_relaxed);
        if (peakChanged)
        {
            setNormalised(kPeakMeter, clip ? 1.0f : mpc::clamp((pShow + 60.0f) / 66.0f, 0.0f, 1.0f));
            notifyHostParameterChanged(kPeakMeter);
        }
        if (satChanged)
        {
            setNormalised(kSatMeter, mpc::clamp(-sShow / 24.0f, 0.0f, 1.0f));
            notifyHostParameterChanged(kSatMeter);
        }
    }

    double rate_ = 44100.0;
    Biquad bumpHp_[kMaxChannels], bumpShelf_[kMaxChannels], peak_[kMaxChannels], topLp_[kMaxChannels];
    Biquad tone_[kMaxChannels][5];
    int    toneStages_ = 0;
    float  tone_s_ = 0, toneFor_ = -1, wear_s_ = 0, wearFor_ = -1, drive_s_ = 0;
    float  pre_ = 1, post_ = 1;

    WearParams wearPar_ = kWearDef[5];
    float  wearMix_ = 0, wearMixT_ = 0;
    bool   wearOn_ = false, wearInit_ = false;
    double logCeiling_ = 12.5, tickLen_ = 1200, tickAcc_ = 0;
    int    wearState_ = 0;
    float  wearTarget_ = 0, wearS1_ = 0, wearS2_ = 0, wearA_ = 0.99f, wearG_ = 0.5f;
    float  wearZ_[kMaxChannels] = {0, 0};
    int    ctrlCount_ = 0;
    Rng    rng_;

    float smooth_ = 0.001f, smoothCtrl_ = 0.01f;
    float level_ = 1;
    float inFade_ = 1, inFadeStep_ = 0.01f;
    int   levelHold_ = 0;

    float satAtan_ = 0.0f;
    float peakDb_ = -120.0f, clipHold_ = 0.0f, satMeter_ = 0.0f, meterTimer_ = 0.0f;
    std::atomic<bool>  clipShown_{false};
    std::atomic<float> peakDbShown_{-60.0f};
    std::atomic<float> satShown_{0.0f};
};

MPC_PLUGIN_ENTRY(Tape90)
