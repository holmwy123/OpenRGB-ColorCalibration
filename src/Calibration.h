/*---------------------------------------------------------*\
| Calibration.h                                             |
|                                                           |
|   Color correction math. No Qt or OpenRGB dependencies.   |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>

/*---------------------------------------------------------*\
| What the LEDs look like compared to the reference. Each   |
| nudge moves the correction the opposite way.              |
\*---------------------------------------------------------*/
enum class Nudge
{
    TooYellow, TooBlue, TooRed, TooGreen, TooPink, TooCyan, TooBright, TooDim
};

struct Calibration
{
    /*-----------------------------------------------------*\
    | Channel balance, 0..1. LEDs cannot go past full power |
    | so a color cast is removed by turning the too-strong  |
    | channels down, never by boosting the weak one.        |
    \*-----------------------------------------------------*/
    double red        = 1.0;
    double green      = 1.0;
    double blue       = 1.0;
    double brightness = 1.0;

    /*-----------------------------------------------------*\
    | Midtone curve. Above 1 darkens midtones, below 1      |
    | lifts them. Black and full power are not affected.    |
    \*-----------------------------------------------------*/
    double gamma      = 1.0;

    static constexpr double MIN_LEVEL = 0.05;
    static constexpr double MIN_GAMMA = 0.40;
    static constexpr double MAX_GAMMA = 2.50;

    bool IsIdentity() const
    {
        const double e = 0.0005;
        return std::fabs(red - 1.0) < e && std::fabs(green - 1.0) < e && std::fabs(blue - 1.0) < e
            && std::fabs(brightness - 1.0) < e && std::fabs(gamma - 1.0) < e;
    }

    void Clamp()
    {
        auto fix = [](double v, double lo, double hi){ return std::isfinite(v) ? std::min(hi, std::max(lo, v)) : 1.0; };

        red        = fix(red,        MIN_LEVEL, 1.0);
        green      = fix(green,      MIN_LEVEL, 1.0);
        blue       = fix(blue,       MIN_LEVEL, 1.0);
        brightness = fix(brightness, MIN_LEVEL, 1.0);
        gamma      = fix(gamma,      MIN_GAMMA, MAX_GAMMA);
    }

    void Apply(Nudge nudge, double step)
    {
        const double up = 1.0 / (1.0 - step);

        switch(nudge)
        {
            case Nudge::TooYellow:  blue  *= up;                break;
            case Nudge::TooCyan:    red   *= up;                break;
            case Nudge::TooPink:    green *= up;                break;
            case Nudge::TooBlue:    blue  *= 1.0 - step;        break;
            case Nudge::TooRed:     red   *= 1.0 - step;        break;
            case Nudge::TooGreen:   green *= 1.0 - step;        break;
            case Nudge::TooBright:  brightness *= 1.0 - step;   break;
            case Nudge::TooDim:     brightness *= up;           break;
        }

        /*-------------------------------------------------*\
        | Keep the strongest channel at full power so that  |
        | repeated nudges do not quietly eat brightness     |
        \*-------------------------------------------------*/
        if(nudge != Nudge::TooBright && nudge != Nudge::TooDim)
        {
            const double top = std::max(red, std::max(green, blue));
            red /= top; green /= top; blue /= top;
        }

        Clamp();
    }

    nlohmann::json ToJson() const
    {
        return {{"red", red}, {"green", green}, {"blue", blue}, {"brightness", brightness}, {"gamma", gamma}};
    }

    static Calibration FromJson(const nlohmann::json& j)
    {
        Calibration c;
        auto get = [&j](const char* key, double& out)
        {
            if(j.is_object() && j.contains(key) && j[key].is_number()) out = j[key].get<double>();
        };
        get("red", c.red); get("green", c.green); get("blue", c.blue);
        get("brightness", c.brightness); get("gamma", c.gamma);
        c.Clamp();
        return c;
    }
};

/*---------------------------------------------------------*\
| Precomputed per-channel tables, so correcting a color is  |
| three array reads. Colors are 0x00BBGGRR like OpenRGB's.  |
\*---------------------------------------------------------*/
class CalibrationTable
{
public:
    CalibrationTable() : CalibrationTable(Calibration()) {}

    explicit CalibrationTable(const Calibration& c)
    {
        Fill(r, c.red   * c.brightness, c.gamma);
        Fill(g, c.green * c.brightness, c.gamma);
        Fill(b, c.blue  * c.brightness, c.gamma);
    }

    unsigned int Correct(unsigned int color) const
    {
        return  (unsigned int)r[color & 0xFF]
             | ((unsigned int)g[(color >> 8)  & 0xFF] << 8)
             | ((unsigned int)b[(color >> 16) & 0xFF] << 16);
    }

private:
    std::array<unsigned char, 256> r, g, b;

    static void Fill(std::array<unsigned char, 256>& table, double gain, double gamma)
    {
        for(int i = 0; i < 256; i++)
        {
            const double out = 255.0 * gain * std::pow(i / 255.0, gamma);
            table[i] = (unsigned char)std::min(255.0, std::max(0.0, std::floor(out + 0.5)));
        }
    }
};
