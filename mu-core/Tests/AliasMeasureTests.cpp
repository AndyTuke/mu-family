// Alias measurements of the voice drive stage and the wavetable oscillator: what each puts below Nyquist that is not a
// harmonic of the tone. Mostly logged measurements (finite output asserted); the drive stage's anti-aliasing is also asserted
// against the plain curve at drive 1.0 / 5 kHz. Numbers (strongest alias relative to the fundamental, and the floor of all
// non-harmonic power) are recorded in tests.md.

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <chrono>
#include <cmath>
#include <vector>

#include "AliasMeasure.h"
#include "Audio/MultiModeFilter.h"
#include "Audio/Wavetable/WavetableBank.h"
#include "Audio/Wavetable/WavetableOscillator.h"

namespace
{
    constexpr double kTwoPi  = 6.283185307179586476925286766559;
    constexpr double kSr     = 48000.0;
    constexpr int    kOrder  = 15;            // 32768-sample analysis window (0.68 s at 48 kHz)
    constexpr int    kLen    = 1 << kOrder;
    constexpr int    kSettle = 4096;          // past the drive smoother's 10 ms ramp

    // How far below the plain curve the product's anti-aliased drive must put its strongest alias below 15 kHz, at drive 1.0
    // and 5 kHz (the case the anti-aliasing was added for). Measured -43.7 dB against the plain curve's -29.9 (13.8 dB better);
    // a lost ADAA reads about level with the plain curve.
    constexpr double kDriveAliasMarginDb = 6.0;

    juce::String db(double v) { return juce::String(v, 1); }

    // The voice drive curve (MultiModeFilter): tanh above zero, x / (1 - x) below.
    double driveCurve(double y) { return y >= 0.0 ? std::tanh(y) : y / (1.0 - y); }

    // Its antiderivative: log cosh y above zero (written to stay finite for large y), -y - ln(1 - y) below; both are 0 at 0.
    double driveCurveAntiderivative(double y)
    {
        if (y >= 0.0) return y + std::log1p(std::exp(-2.0 * y)) - std::log(2.0);
        return -y - std::log1p(-y);
    }

    // First-order ADAA of the drive curve (Parker et al. 2016): the mean of the curve over the step from the previous input.
    struct AdaaDrive
    {
        double prevX = 0.0, prevF = 0.0;
        double process(double x)
        {
            const double f  = driveCurveAntiderivative(x);
            const double dx = x - prevX;
            // A tiny step would divide two nearly equal antiderivatives: use the curve at the midpoint instead.
            const double y  = std::abs(dx) > 1.0e-6 ? (f - prevF) / dx : driveCurve(0.5 * (x + prevX));
            prevX = x; prevF = f;
            return y;
        }
    };

    std::vector<float> sine(double hz, float amp, int n)
    {
        std::vector<float> x((size_t) n);
        for (int i = 0; i < n; ++i) x[(size_t) i] = amp * (float) std::sin(kTwoPi * hz * (double) i / kSr);
        return x;
    }

    juce::String reportText(const mu_test::alias::Report& r)
    {
        return "strongest " + db(r.strongestDb) + " dB at " + juce::String(r.strongestHz / 1000.0, 2) + " kHz, below 15 kHz "
             + db(r.audibleDb) + " dB at " + juce::String(r.audibleHz / 1000.0, 2) + " kHz, floor " + db(r.floorDb) + " dB";
    }
}

class DriveAliasMeasureTest : public juce::UnitTest
{
public:
    DriveAliasMeasureTest() : juce::UnitTest("Alias measure: voice filter drive, plain against ADAA", "DSP") {}

    void runTest() override
    {
        beginTest("MultiModeFilter drive, filter wide open: alias at drive 0.5 and 1.0 (logged); at 1.0 / 5 kHz below the plain curve");
        {
            // A 0.5 sine at about 2, 5 and 9 kHz (1990 Hz, not 2000: 48 kHz is a multiple of 2 kHz and its aliases would land on
            // harmonics), through the product's filter (LP12 at 20 kHz, no resonance) and through the same curve computed here
            // plain and with first-order ADAA, all at the settled gain.
            for (const double hz : { 1990.0, 5000.0, 9000.0 })
                for (const float drive : { 0.5f, 1.0f })
                {
                    MultiModeFilter mmf;
                    mmf.prepare(kSr, 512, 2);
                    mmf.setType(0);
                    mmf.setCutoff(20000.0f);
                    mmf.setResonance(0.0f);
                    mmf.setDrive(drive);
                    const auto in = sine(hz, 0.5f, kSettle + kLen);
                    std::vector<float> out(in.size());
                    juce::AudioBuffer<float> buf(2, 512);
                    // The product path in 512-sample blocks, both channels fed the same sine.
                    for (int s = 0; s < (int) in.size(); s += 512)
                    {
                        const int n = juce::jmin(512, (int) in.size() - s);
                        for (int i = 0; i < n; ++i) { buf.setSample(0, i, in[(size_t) (s + i)]); buf.setSample(1, i, in[(size_t) (s + i)]); }
                        mmf.process(buf, n, 2);
                        for (int i = 0; i < n; ++i) out[(size_t) (s + i)] = buf.getSample(0, i);
                    }

                    // The same curve here, plain and ADAA, with the product's pre-gain and square-root makeup.
                    const double preGain = 1.0 + (double) drive * (double) drive * 5.0, makeup = 1.0 / std::sqrt(preGain);
                    std::vector<float> plain(in.size()), adaa(in.size());
                    AdaaDrive ad;
                    for (size_t i = 0; i < in.size(); ++i)
                    {
                        const double y = (double) in[i] * preGain;
                        plain[i] = (float) (driveCurve(y) * makeup);
                        adaa[i]  = (float) (ad.process(y) * makeup);
                    }

                    const auto rp = mu_test::alias::analyse(out,   kSettle, kOrder, hz, kSr);
                    const auto rq = mu_test::alias::analyse(plain, kSettle, kOrder, hz, kSr);
                    const auto ra = mu_test::alias::analyse(adaa,  kSettle, kOrder, hz, kSr);
                    logMessage("drive " + juce::String(drive, 1) + ", " + juce::String(hz, 0) + " Hz: product " + reportText(rp)
                               + " | plain " + reportText(rq) + " | ADAA " + reportText(ra));
                    expect(rp.finite && rq.finite && ra.finite, "the output is finite");
                    if (drive == 1.0f && hz == 5000.0)
                        expect(rp.audibleDb <= rq.audibleDb - kDriveAliasMarginDb,
                               "drive 1.0, 5 kHz: the product's strongest alias below 15 kHz (" + db(rp.audibleDb) + " dB) is not "
                                   + db(kDriveAliasMarginDb) + " dB below the plain curve's (" + db(rq.audibleDb) + " dB)");
                }
        }

        beginTest("Drive stage cost per sample, plain against ADAA (logged; Debug figures are ratios only)");
        {
            // Two channels' worth of the per-sample drive in float, as the product would run it, over a 2 ^ 20 sample sine.
            constexpr int n = 1 << 20;
            std::vector<float> x((size_t) n);
            for (int i = 0; i < n; ++i) x[(size_t) i] = 3.0f * (float) std::sin(kTwoPi * 997.0 * (double) i / kSr);
            volatile float sink = 0.0f;
            auto timeIt = [&](auto&& body)
            {
                const auto t0 = std::chrono::steady_clock::now();
                float acc = 0.0f;
                for (int i = 0; i < n; ++i) acc += body(x[(size_t) i]);
                sink = acc;
                return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / (double) n;
            };
            const double tPlain = timeIt([](float y) { return y >= 0.0f ? std::tanh(y) : y / (1.0f - y); });
            float prevX = 0.0f, prevF = 0.0f;
            const double tAdaa = timeIt([&](float y)
            {
                // Float ADAA: the stable log cosh above zero, -y - log1p(-y) below, midpoint fallback on a tiny step.
                const float f  = y >= 0.0f ? y + std::log1p(std::exp(-2.0f * y)) - 0.69314718f : -y - std::log1p(-y);
                const float dx = y - prevX;
                const float m  = 0.5f * (y + prevX);
                const float r  = std::abs(dx) > 1.0e-3f ? (f - prevF) / dx : (m >= 0.0f ? std::tanh(m) : m / (1.0f - m));
                prevX = y; prevF = f;
                return r;
            });
            logMessage("drive stage: plain " + juce::String(tPlain, 2) + " ns/sample, ADAA " + juce::String(tAdaa, 2)
                       + " ns/sample, ratio " + juce::String(tAdaa / juce::jmax(1.0e-9, tPlain), 2) + "x");
            expect(tPlain > 0.0 && tAdaa > 0.0, "both timings ran");
        }
    }
};

static DriveAliasMeasureTest driveAliasMeasureTest;

class WavetableAliasMeasureTest : public juce::UnitTest
{
public:
    WavetableAliasMeasureTest() : juce::UnitTest("Alias measure: wavetable oscillator, plain and under FM", "DSP") {}

    void runTest() override
    {
        mu_wavetable::WavetableBank bank;
        bank.loadFactoryBank();
        constexpr int kSaw = 1;   // "Saw Morph": at position 1 a band-limited saw

        beginTest("Saw Morph at position 1, 1010 and 4040 Hz: unmodulated and under FM (logged)");
        {
            // 1010 and 4040 Hz rather than 1 and 4 kHz, so the folded harmonics fall between true ones and can be seen.
            for (const double hz : { 1010.0, 4040.0 })
            {
                const double inc = hz / kSr;
                // The mip size the bank reads at this base increment (WavetableBank::mipForInc): the largest table whose
                // harmonics all sit below Nyquist, else the smallest (8).
                int mip = 8;
                for (int s = mu_wavetable::WavetableBank::kFrameSize; s >= 8; s /= 2)
                    if (s / 2 <= (int) std::floor(0.5 / inc)) { mip = s; break; }

                // The mip's harmonics: a DFT of its samples, read at whole table positions (where the interpolation is exact).
                std::vector<double> re((size_t) mip / 2 + 1, 0.0), im((size_t) mip / 2 + 1, 0.0);
                for (int k = 0; k <= mip / 2; ++k)
                    for (int i = 0; i < mip; ++i)
                    {
                        const double g = (double) bank.frameSample(kSaw, inc, 63, (float) i / (float) mip);
                        re[(size_t) k] += g * std::cos(kTwoPi * k * i / mip);
                        im[(size_t) k] -= g * std::sin(kTwoPi * k * i / mip);
                    }

                // The ideal output: the mip's harmonics with the linear-interpolation droop (sinc^2 (k / mip)) at phase ph,
                // dropping (gated) or keeping (ungated) any harmonic whose instantaneous frequency is past Nyquist.
                auto ideal = [&](double ph, double instInc, bool gated)
                {
                    double y = re[0] / mip;
                    for (int k = 1; k <= mip / 2; ++k)
                    {
                        if (gated && (double) k * std::abs(instInc) >= 0.5) continue;
                        const double xk = juce::MathConstants<double>::pi * k / mip;
                        const double droop = (std::sin(xk) / xk) * (std::sin(xk) / xk);
                        const double scale = (k == mip / 2 ? 1.0 : 2.0) / mip * droop;
                        y += scale * (re[(size_t) k] * std::cos(kTwoPi * k * ph) - im[(size_t) k] * std::sin(kTwoPi * k * ph));
                    }
                    return y;
                };

                // Three runs: unmodulated, exponential FM one octave either way (x0.5 .. x2), and through-zero linear FM
                // (x-1 .. x3), both from a 137 Hz sine modulator.
                const char* names[] = { "unmodulated", "FM x0.5..x2", "TZFM x-1..x3" };
                for (int mode = 0; mode < 3; ++mode)
                {
                    mu_wavetable::WavetableOscillator osc;
                    osc.prepare(kSr);
                    osc.setBank(&bank);
                    osc.setTable(kSaw);
                    osc.setPosition(1.0f);
                    osc.setFrequency((float) hz);
                    const int n = kSettle + kLen;
                    std::vector<float> out((size_t) n);
                    double phase = 0.0, errPow = 0.0, refPow = 0.0, foldPow = 0.0;
                    // Render the oscillator and the ideal side by side, mirroring its phase accumulation.
                    for (int i = 0; i < n; ++i)
                    {
                        const double m = std::sin(kTwoPi * 137.0 * (double) i / kSr);
                        const double incMul = mode == 0 ? 1.0 : (mode == 1 ? std::exp2(m) : 1.0 + 2.0 * m);
                        out[(size_t) i] = osc.render(0.0f, incMul);
                        const double instInc = inc * incMul;
                        const double refGated = ideal(phase, instInc, true), refAll = ideal(phase, instInc, false);
                        if (i >= kSettle)
                        {
                            errPow  += ((double) out[(size_t) i] - refGated) * ((double) out[(size_t) i] - refGated);
                            refPow  += refGated * refGated;
                            foldPow += (refAll - refGated) * (refAll - refGated);
                        }
                        phase += instInc;
                        phase -= std::floor(phase);
                    }
                    const double errDb  = mu_test::alias::powerDb(errPow / juce::jmax(1.0e-30, refPow));
                    const double foldDb = mu_test::alias::powerDb(foldPow / juce::jmax(1.0e-30, refPow));
                    juce::String line = juce::String(hz, 0) + " Hz (mip " + juce::String(mip) + "), " + names[mode]
                                      + ": spurious (images + folds) " + db(errDb) + " dB of the ideal, of which harmonics past Nyquist "
                                      + db(foldDb) + " dB";
                    bool finite = true;
                    for (const float v : out) finite = finite && std::isfinite(v);
                    if (mode == 0)
                    {
                        const auto r = mu_test::alias::analyse(out, kSettle, kOrder, hz, kSr);
                        line += " | spectrum: " + reportText(r);
                        finite = finite && r.finite;
                    }
                    logMessage(line);
                    expect(finite, "the oscillator output is finite");
                }
            }
        }
    }
};

static WavetableAliasMeasureTest wavetableAliasMeasureTest;
