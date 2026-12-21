#pragma once

// Knobs — moves an amp embedding along the quality directions in knobs.json
// (gain, bass, mid, treble). JUCE-free, allocation-free in apply().
//
// Amps are points on a ball. `mean` is the average amp (length 1); each direction is
// at 90 degrees to it. apply() copies the embedding onto the flat sheet touching the
// ball at `mean`, adds amount * direction per knob, and copies it back onto the ball.
// The embedding keeps its own length, so blends of several amps work too.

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
        if (j.value("aaom_knobs", 0) != 1)
            throw std::runtime_error("not an aaom knobs file");
        if (j.at("run").get<std::string>() != runSha8)
            throw std::runtime_error("knobs.json was made for another model run");
        Knobs k;
        k.mean_ = j.at("mean").get<std::vector<float>>();
        for (const auto& e : j.at("knobs"))
        {
            k.names_.push_back(e.at("name").get<std::string>());
            k.directions_.push_back(e.at("direction").get<std::vector<float>>());
        }
        bool sizesOk = static_cast<int>(k.mean_.size()) == embeddingDim;
        for (const auto& d : k.directions_)
            sizesOk = sizesOk && static_cast<int>(d.size()) == embeddingDim;
        if (!sizesOk)
            throw std::runtime_error("knobs.json does not match the embedding size");
        return k;
    }

    int count() const { return static_cast<int>(directions_.size()); }
    const std::string& name(int i) const { return names_[static_cast<std::size_t>(i)]; }

    // Move `e` in place. `amounts` holds count() values in [-6, 6]; all zero leaves `e` untouched.
    void apply(std::vector<float>& e, const float* amounts) const
    {
        if (std::all_of(amounts, amounts + count(), [](float a) { return a == 0.0f; }))
            return;
        const std::size_t n = mean_.size();

        double len2 = 0.0, dot = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            len2 += double(e[i]) * e[i];
            dot += double(e[i]) * mean_[i];
        }
        const double len = std::sqrt(len2);
        if (len < 1.0e-6)
            return; // no amp loaded

        // onto the sheet, plus the knob steps
        const double c = std::clamp(dot / len, -1.0, 1.0);
        const double s = std::sqrt(1.0 - c * c);
        const double stretch = s > 1.0e-6 ? std::acos(c) / s : 1.0;
        double angle2 = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            double u = stretch * (e[i] / len - c * mean_[i]);
            for (int k = 0; k < count(); ++k)
                u += double(amounts[k]) * directions_[static_cast<std::size_t>(k)][i];
            e[i] = static_cast<float>(u);
            angle2 += u * u;
        }

        // back onto the ball, at the original length
        const double angle = std::sqrt(angle2);
        const double toMean = len * std::cos(angle);
        const double toSheet = len * (angle > 1.0e-6 ? std::sin(angle) / angle : 1.0);
        for (std::size_t i = 0; i < n; ++i)
            e[i] = static_cast<float>(toMean * mean_[i] + toSheet * e[i]);
    }

private:
    std::vector<float> mean_;
    std::vector<std::vector<float>> directions_;
    std::vector<std::string> names_;
};

} // namespace mercury
