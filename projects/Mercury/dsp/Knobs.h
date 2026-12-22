#pragma once

// Knobs — slide an amp embedding toward one "max" point per knob (gain, bass, mid,
// treble), from knobs.json. JUCE-free, allocation-free in apply().
//
// Amps are points on a ball. An amp x lies on one half circle that runs from a knob's
// max point M (the average of the amps with the most of that quality) to the point
// opposite M. The knob's place on it is
//
//     progress = 1 - angle(x, M) / 180 degrees      (0 = opposite M, 1 = at M)
//
// apply() slides the amp along that half circle by an offset in progress units, one
// knob after the other in file order, and keeps the end between lo_deg and hi_deg from
// M. The embedding keeps its own length, so blends of several amps work too.

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"

namespace mercury
{

class Knobs
{
public:
    // Throws std::runtime_error if the file does not belong to this model.
    static Knobs fromJson(const std::string& text, int embeddingDim, const std::string& runSha8)
    {
        const auto j = nlohmann::json::parse(text);
        if (j.value("aaom_knobs", 0) != 2)
            throw std::runtime_error("not an aaom knobs file (version 2)");
        if (j.at("run").get<std::string>() != runSha8)
            throw std::runtime_error("knobs.json was made for another model run");
        Knobs k;
        k.lo_ = j.at("lo_deg").get<double>() * kPi / 180.0;
        k.hi_ = j.at("hi_deg").get<double>() * kPi / 180.0;
        for (const auto& e : j.at("knobs"))
        {
            k.names_.push_back(e.at("name").get<std::string>());
            k.points_.push_back(e.at("point").get<std::vector<float>>());
            if (static_cast<int>(k.points_.back().size()) != embeddingDim)
                throw std::runtime_error("knobs.json does not match the embedding size");
        }
        return k;
    }

    int count() const { return static_cast<int>(points_.size()); }
    const std::string& name(int i) const { return names_[static_cast<std::size_t>(i)]; }

    // The range apply() keeps a knob's position in, in progress units (0.2 .. 0.8).
    double minProgress() const { return 1.0 - hi_ / kPi; }
    double maxProgress() const { return 1.0 - lo_ / kPi; }

    // Where `e` sits on knob k's half circle, 0..1. Real amps sit between about 0.36 and
    // 0.71; the knob can reach 1 - hi_deg/180 .. 1 - lo_deg/180 (0.2 .. 0.8).
    double progress(const std::vector<float>& e, int k) const
    {
        const auto& m = points_[static_cast<std::size_t>(k)];
        double len2 = 0.0, dot = 0.0;
        for (std::size_t i = 0; i < m.size(); ++i)
        {
            len2 += double(e[i]) * e[i];
            dot += double(e[i]) * m[i];
        }
        if (len2 <= 0.0)
            return 0.5;
        return 1.0 - std::acos(std::clamp(dot / std::sqrt(len2), -1.0, 1.0)) / kPi;
    }

    // Move `e` in place. `offsets` holds count() values in progress units; all zero
    // leaves `e` untouched.
    void apply(std::vector<float>& e, const float* offsets) const
    {
        if (std::all_of(offsets, offsets + count(), [](float a) { return a == 0.0f; }))
            return;
        const std::size_t n = e.size();
        double len2 = 0.0;
        for (std::size_t i = 0; i < n; ++i)
            len2 += double(e[i]) * e[i];
        const double len = std::sqrt(len2);
        if (len < 1.0e-6)
            return; // no amp loaded
        for (std::size_t i = 0; i < n; ++i)
            e[i] = static_cast<float>(e[i] / len);

        for (int k = 0; k < count(); ++k)
        {
            if (offsets[k] == 0.0f)
                continue;
            const auto& m = points_[static_cast<std::size_t>(k)];
            double c = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                c += double(e[i]) * m[i];
            double s2 = 0.0; // |e - c m|^2: the sideways part, which fixes the half circle
            for (std::size_t i = 0; i < n; ++i)
            {
                const double v = e[i] - c * m[i];
                s2 += v * v;
            }
            const double s = std::sqrt(s2);
            if (s < 1.0e-9)
                continue; // exactly at M or opposite it: no half circle to slide along
            const double from = std::acos(std::clamp(c, -1.0, 1.0));
            const double to = std::clamp(from - kPi * double(offsets[k]), lo_, hi_);
            const double toM = std::cos(to), toSide = std::sin(to) / s;
            for (std::size_t i = 0; i < n; ++i)
                e[i] = static_cast<float>(toM * m[i] + toSide * (e[i] - c * m[i]));
        }

        for (std::size_t i = 0; i < n; ++i)
            e[i] = static_cast<float>(e[i] * len);
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    std::vector<std::vector<float>> points_;
    std::vector<std::string> names_;
    double lo_ = 0.0, hi_ = 0.0;
};

} // namespace mercury
