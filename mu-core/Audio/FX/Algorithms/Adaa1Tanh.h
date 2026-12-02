#pragma once

#include <algorithm>
#include <cmath>

// First-order anti-derivative anti-aliased (ADAA) shapers, one instance per channel. Instead of f(x[n]) each returns the average of
// f over the step from x[n-1] to x[n], computed exactly from f's antiderivative, which cuts the aliasing a plain waveshaper folds
// back from its harmonics (Parker et al. 2016, "Reducing the aliasing of nonlinear waveshaping using continuous-time convolution").
// The antiderivative difference is taken in double: in float its rounding error, divided by a small step, came out as noise
// on quiet signals. The one-sample step average also gives a gentle high-frequency droop (about -2 dB at 10 kHz at 48 kHz).
// Allocation-free, safe on the audio thread.
namespace mu_audio
{
// tanh: the soft clip (SoftClip, Overdrive, Tape Sat).
struct Adaa1Tanh
{
    // log(cosh x), written in the large-|x| form that cannot overflow.
    static double antiderivative(double x) noexcept
    {
        const double a = std::abs(x);
        return a > 12.0 ? a - 0.6931471805599453 : std::log(std::cosh(x));
    }

    float process(float x) noexcept
    {
        float y;
        // Both points past the knee on the same side: tanh is flat at exactly +-1.
        if (x > 12.0f && xPrev > 12.0f)        y = 1.0f;
        else if (x < -12.0f && xPrev < -12.0f) y = -1.0f;
        else
        {
            const double dx = (double) x - (double) xPrev;
            y = std::abs(dx) < 1.0e-5 ? std::tanh(0.5f * (x + xPrev))
                                      : (float) ((antiderivative(x) - antiderivative(xPrev)) / dx);
        }
        xPrev = x;
        return y;
    }

    // The previous input a fresh stream is taken to start from; a caller whose silence is not 0 (an offset before the curve) passes it,
    // so the first sample has no step from 0.
    void reset(float x0 = 0.0f) noexcept { xPrev = x0; }

private:
    float xPrev = 0.0f;
};

// The hard clip at +-1 (Hard Clip, and Clipper on x / threshold). Its antiderivative is x^2 / 2 inside and |x| - 1/2 outside;
// a step wholly inside or wholly past one side has an exact closed form, so only a step that crosses the corner divides.
struct Adaa1Clip
{
    static double antiderivative(double x) noexcept
    {
        if (x >  1.0) return  x - 0.5;
        if (x < -1.0) return -x - 0.5;
        return 0.5 * x * x;
    }

    float process(float x) noexcept
    {
        float y;
        if (x >= 1.0f && xPrev >= 1.0f)                                y = 1.0f;
        else if (x <= -1.0f && xPrev <= -1.0f)                         y = -1.0f;
        else if (std::abs(x) <= 1.0f && std::abs(xPrev) <= 1.0f)       y = 0.5f * (x + xPrev);
        else
        {
            const double dx = (double) x - (double) xPrev;
            y = std::abs(dx) < 1.0e-5 ? std::clamp(0.5f * (x + xPrev), -1.0f, 1.0f)
                                      : (float) ((antiderivative(x) - antiderivative(xPrev)) / dx);
        }
        xPrev = x;
        return y;
    }

    void reset() noexcept { xPrev = 0.0f; }

private:
    float xPrev = 0.0f;
};
} // namespace mu_audio
