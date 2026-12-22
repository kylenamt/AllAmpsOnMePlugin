#include "MorphEngine.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace mercury
{
namespace
{
// Below this the one-pole has effectively arrived: snap, push once more, and stop
// touching the weights until the dot or a corner moves again.
constexpr float kSettleEps = 1.0e-9f;

// Below this sin(angle-between-directions) the two directions are close enough
// to parallel or antiparallel that the great-circle geodesic is numerically
// ill-defined (the SLERP weights would divide by ~0).
constexpr float kSlerpSinEps = 1.0e-6f;

// Spherical linear interpolation/extrapolation between two vectors of equal
// length, generalised to unequal magnitudes: direction is blended along the
// great-circle geodesic between the two unit directions (the classic SLERP
// formula, valid for any real t -- t outside [0,1] simply continues along the
// same arc, which is the extrapolation this is for), magnitude is blended
// linearly. For same-magnitude inputs (the case this exists for -- corners
// from a model with embeddingsNormalized()) the two are equal and the result
// sits exactly on that shared sphere for any t. `out` must not alias `a`/`b`.
void slerpInto(const float* a, const float* b, int n, float t, float* out)
{
    double na2 = 0.0, nb2 = 0.0;
    for (int i = 0; i < n; ++i)
    {
        na2 += double(a[i]) * double(a[i]);
        nb2 += double(b[i]) * double(b[i]);
    }
    const double na = std::sqrt(na2);
    const double nb = std::sqrt(nb2);

    if (na < 1.0e-9 || nb < 1.0e-9)
    {
        // A (near-)zero corner has no direction to blend against; fall back to
        // plain linear extrapolation (exact if both are zero, reasonable
        // otherwise -- real trained embeddings shouldn't hit this).
        for (int i = 0; i < n; ++i)
            out[i] = a[i] + t * (b[i] - a[i]);
        return;
    }

    double dot = 0.0;
    for (int i = 0; i < n; ++i)
        dot += (double(a[i]) / na) * (double(b[i]) / nb);
    dot = std::clamp(dot, -1.0, 1.0);

    const double theta = std::acos(dot);
    const double s = std::sin(theta);
    const double mag = na + double(t) * (nb - na);

    if (s < kSlerpSinEps)
    {
        // Directions are (near-)parallel or (near-)antiparallel -- the
        // geodesic itself is undefined here. Fall back to a normalised linear
        // blend of direction, still carrying the linear magnitude above.
        double outN2 = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double d = double(a[i]) / na + double(t) * (double(b[i]) / nb - double(a[i]) / na);
            out[i] = static_cast<float>(d);
            outN2 += d * d;
        }
        const double outN = std::sqrt(outN2);
        if (outN > 1.0e-9)
        {
            const double scale = mag / outN;
            for (int i = 0; i < n; ++i)
                out[i] = static_cast<float>(double(out[i]) * scale);
        }
        return;
    }

    const double wa = std::sin((1.0 - double(t)) * theta) / s;
    const double wb = std::sin(double(t) * theta) / s;
    for (int i = 0; i < n; ++i)
    {
        const double dir = wa * (double(a[i]) / na) + wb * (double(b[i]) / nb);
        out[i] = static_cast<float>(dir * mag);
    }
}
} // namespace

void MorphEngine::setModel(std::unique_ptr<MorphModel> model)
{
    model_ = std::move(model);
    knobs_.reset();
    assigned_.fill(false);
    cornerDirty_.fill(false);
    blendValid_ = false;
    settled_ = true;

    if (model_ == nullptr)
    {
        for (auto& c : corners_)
            c.clear();
        for (auto& f : foldedCorners_)
            f.clear();
        return;
    }

    const int E = model_->embeddingDim();
    // Preallocate corner storage to E so the RT drain path never reallocates.
    for (auto& c : corners_)
        c.assign(E, 0.0f);
    target_.assign(E, 0.0f);
    slerpBottomScratch_.assign(E, 0.0f);
    slerpTopScratch_.assign(E, 0.0f);
    cornerFifo_.resize(16, E);

    // Weight-space buffers. assign() gives them their full length up front, so the
    // foldEmbedding() calls on the audio thread only ever clear() and push_back()
    // into existing capacity.
    const std::size_t nw = model_->namWeightCount();
    for (auto& f : foldedCorners_)
        f.assign(nw, 0.0f);
    blendTarget_.assign(nw, 0.0f);
    currentWeights_.assign(nw, 0.0f);

    // Seed corners from available profiles: corner 0 gets the first profile
    // (usually "Table mean"), corners 1..3 the next few if present.
    const auto& profiles = model_->profiles();
    for (int i = 0; i < kNumCorners && i < static_cast<int>(profiles.size()); ++i)
        setCorner(i, profiles[i].embedding);
}

void MorphEngine::setCorner(int index, const std::vector<float>& embedding)
{
    if (model_ == nullptr || index < 0 || index >= kNumCorners)
        return;
    if (static_cast<int>(embedding.size()) != model_->embeddingDim())
        return; // silently ignore mismatched dim; the UI validates before calling
    corners_[index] = embedding;
    assigned_[index] = true;
    cornerDirty_[index] = true;
}

void MorphEngine::clearCorner(int index)
{
    if (index < 0 || index >= kNumCorners)
        return;
    corners_[index].clear();
    assigned_[index] = false;
    cornerDirty_[index] = true;
}

bool MorphEngine::cornerAssigned(int index) const
{
    return index >= 0 && index < kNumCorners && assigned_[index];
}

void MorphEngine::queueCorner(int index, const std::vector<float>& embedding)
{
    if (model_ == nullptr || index < 0 || index >= kNumCorners)
        return;
    if (static_cast<int>(embedding.size()) != model_->embeddingDim())
        return;
    cornerFifo_.push(index, embedding.data(), static_cast<int>(embedding.size()), false);
}

void MorphEngine::queueClear(int index)
{
    if (index < 0 || index >= kNumCorners)
        return;
    cornerFifo_.push(index, nullptr, 0, true);
}

void MorphEngine::setMorph(float x, float y)
{
    x_ = std::clamp(x, -1.0f, 2.0f);
    y_ = std::clamp(y, -1.0f, 2.0f);
}

void MorphEngine::setSmoothingTimeMs(float ms)
{
    smoothingMs_ = std::max(0.0f, ms);
    // Per-block one-pole coefficient. Approx: coeff = 1 - exp(-blockDur / tau).
    if (smoothingMs_ <= 0.0f || maxBlockSize_ <= 0 || sampleRate_ <= 0.0)
    {
        smoothCoeffPerBlock_ = 1.0f;
        return;
    }
    const double blockDurMs = 1000.0 * static_cast<double>(maxBlockSize_) / sampleRate_;
    smoothCoeffPerBlock_ = static_cast<float>(1.0 - std::exp(-blockDurMs / smoothingMs_));
    smoothCoeffPerBlock_ = std::clamp(smoothCoeffPerBlock_, 0.0f, 1.0f);
}

void MorphEngine::setKnobs(Knobs knobs)
{
    if (knobs.count() > kMaxKnobs)
        throw std::runtime_error("too many knobs");
    knobs_ = std::move(knobs);
}

void MorphEngine::setKnobAmount(int index, float amount)
{
    if (index >= 0 && index < kMaxKnobs)
        knobAmounts_[index] = amount;
}

bool MorphEngine::knobsActive() const
{
    if (!knobs_)
        return false;
    for (int i = 0; i < knobs_->count(); ++i)
        if (knobAmounts_[i] != 0.0f)
            return true;
    return false;
}

bool MorphEngine::computeBlendWeights(float (&w)[kNumCorners]) const
{
    // Bilinear weights over the 4 corners: bottom-left, bottom-right, top-left,
    // top-right. These four polynomials sum to 1 for any x,y (not just inside
    // [0,1]), so a dot outside the corner square extrapolates -- some weights
    // go negative -- rather than clamping to the nearest corner. Unassigned
    // corners drop out and the rest renormalise, so the returned weights always
    // sum to 1 -- which is what makes blending folded corners equal to folding
    // the blended embedding.
    w[0] = (1.0f - x_) * (1.0f - y_);
    w[1] = x_ * (1.0f - y_);
    w[2] = (1.0f - x_) * y_;
    w[3] = x_ * y_;

    float sum = 0.0f;
    for (int i = 0; i < kNumCorners; ++i)
    {
        if (!assigned_[i])
            w[i] = 0.0f;
        sum += w[i];
    }

    if (sum <= 1.0e-12f)
    {
        for (int i = 0; i < kNumCorners; ++i)
            w[i] = 0.0f;
        return false; // nothing assigned near the dot
    }

    const float inv = 1.0f / sum;
    for (int i = 0; i < kNumCorners; ++i)
        w[i] *= inv;
    return true;
}

void MorphEngine::rebuildBlendTarget(const float (&w)[kNumCorners])
{
    const std::size_t n = blendTarget_.size();
    std::fill(blendTarget_.begin(), blendTarget_.end(), 0.0f);
    for (int i = 0; i < kNumCorners; ++i)
    {
        if (w[i] == 0.0f)
            continue;
        const float wi = w[i];
        const float* src = foldedCorners_[i].data();
        for (std::size_t t = 0; t < n; ++t)
            blendTarget_[t] += wi * src[t];
    }
    std::copy(w, w + kNumCorners, lastBlendW_);
    blendValid_ = true;
}

void MorphEngine::slerpCorners()
{
    // Nested pairwise SLERP over the same corner pairing the bilinear weights
    // imply: bottom row = corners 0 (BL), 1 (BR), top row = corners 2 (TL),
    // 3 (TR); slerp each row across x, then slerp the two rows across y. A row
    // with only one corner assigned collapses to that corner (no x-dependence,
    // same as the linear path renormalising it away); a row with neither
    // assigned drops out and the result is just the other row -- mirroring how
    // the linear weights renormalise over whichever corners are assigned.
    const int E = model_->embeddingDim();
    if (static_cast<int>(target_.size()) != E)
        target_.assign(E, 0.0f);

    const bool haveBL = assigned_[0], haveBR = assigned_[1];
    const bool haveTL = assigned_[2], haveTR = assigned_[3];

    const float* bottom = nullptr;
    const bool bottomValid = haveBL || haveBR;
    if (haveBL && haveBR)
    {
        slerpInto(corners_[0].data(), corners_[1].data(), E, x_, slerpBottomScratch_.data());
        bottom = slerpBottomScratch_.data();
    }
    else if (haveBL)
        bottom = corners_[0].data();
    else if (haveBR)
        bottom = corners_[1].data();

    const float* top = nullptr;
    const bool topValid = haveTL || haveTR;
    if (haveTL && haveTR)
    {
        slerpInto(corners_[2].data(), corners_[3].data(), E, x_, slerpTopScratch_.data());
        top = slerpTopScratch_.data();
    }
    else if (haveTL)
        top = corners_[2].data();
    else if (haveTR)
        top = corners_[3].data();

    if (bottomValid && topValid)
        slerpInto(bottom, top, E, y_, target_.data());
    else if (bottomValid)
        std::copy(bottom, bottom + E, target_.begin());
    else if (topValid)
        std::copy(top, top + E, target_.begin());
    else
        std::fill(target_.begin(), target_.end(), 0.0f); // caller only calls this when computeBlendWeights() found "any"
}

void MorphEngine::rebuildBlendTargetRefold(const float (&w)[kNumCorners])
{
    if (slerpActive())
        slerpCorners();
    else
        computeTarget();
    if (knobsActive())
        knobs_->apply(target_, knobAmounts_.data());

    model_->foldEmbedding(target_, blendTarget_);
    std::copy(w, w + kNumCorners, lastBlendW_);
    blendValid_ = true;
}

void MorphEngine::computeTarget()
{
    const int E = model_->embeddingDim();
    if (static_cast<int>(target_.size()) != E)
        target_.assign(E, 0.0f);

    float w[kNumCorners];
    const bool any = computeBlendWeights(w);

    std::fill(target_.begin(), target_.end(), 0.0f);
    if (!any)
        return;

    for (int i = 0; i < kNumCorners; ++i)
    {
        if (w[i] == 0.0f)
            continue;
        const float* c = corners_[i].data();
        for (int e = 0; e < E; ++e)
            target_[e] += w[i] * c[e];
    }
}

bool MorphEngine::blendCorners(const std::array<const std::vector<float>*, kNumCorners>& corners, float x, float y,
                               bool slerp, std::vector<float>& out)
{
    // Same clamp as setMorph(), same weights as computeBlendWeights(), same
    // pairing as slerpCorners(): kept in step with those by the self-test.
    x = std::clamp(x, -1.0f, 2.0f);
    y = std::clamp(y, -1.0f, 2.0f);
    int E = -1;
    for (const auto* c : corners)
        if (c != nullptr)
            E = static_cast<int>(c->size());
    if (E < 0)
        return false;

    if (!slerp)
    {
        float w[kNumCorners] = {(1.0f - x) * (1.0f - y), x * (1.0f - y), (1.0f - x) * y, x * y};
        float sum = 0.0f;
        for (int i = 0; i < kNumCorners; ++i)
        {
            if (corners[static_cast<std::size_t>(i)] == nullptr)
                w[i] = 0.0f;
            sum += w[i];
        }
        if (sum <= 1.0e-12f)
            return false;
        out.assign(static_cast<std::size_t>(E), 0.0f);
        for (int i = 0; i < kNumCorners; ++i)
        {
            if (w[i] == 0.0f)
                continue;
            const float wi = w[i] / sum;
            const float* c = corners[static_cast<std::size_t>(i)]->data();
            for (int e = 0; e < E; ++e)
                out[static_cast<std::size_t>(e)] += wi * c[e];
        }
        return true;
    }

    // Nested pairwise SLERP: each row across x, then the rows across y.
    std::vector<float> bottomBuf, topBuf;
    auto row = [&](const std::vector<float>* a, const std::vector<float>* b, std::vector<float>& buf) -> const float* {
        if (a != nullptr && b != nullptr)
        {
            buf.resize(static_cast<std::size_t>(E));
            slerpInto(a->data(), b->data(), E, x, buf.data());
            return buf.data();
        }
        return a != nullptr ? a->data() : b != nullptr ? b->data() : nullptr;
    };
    const float* bottom = row(corners[0], corners[1], bottomBuf);
    const float* top = row(corners[2], corners[3], topBuf);
    out.resize(static_cast<std::size_t>(E));
    if (bottom != nullptr && top != nullptr)
        slerpInto(bottom, top, E, y, out.data());
    else
        std::copy(bottom != nullptr ? bottom : top, (bottom != nullptr ? bottom : top) + E, out.begin());
    return true;
}

void MorphEngine::prepare(double sampleRate, int maxBlockSize)
{
    if (model_ == nullptr)
        return;

    sampleRate_ = sampleRate;
    maxBlockSize_ = std::max(1, maxBlockSize);
    setSmoothingTimeMs(smoothingMs_);

    computeTarget();
    model_->buildDsp(target_, sampleRate_, maxBlockSize_);

    // Fold every assigned corner once. From here the audio thread only ever
    // blends these streams; it re-folds solely when a corner is reassigned.
    float w[kNumCorners];
    const bool any = computeBlendWeights(w);
    for (int i = 0; i < kNumCorners; ++i)
    {
        cornerDirty_[i] = false;
        if (assigned_[i])
            model_->foldEmbedding(corners_[i], foldedCorners_[i]);
    }

    lastUsedSlerp_ = slerpActive();
    lastKnobAmounts_ = knobAmounts_;
    if (any)
    {
        if (needsRefold())
            rebuildBlendTargetRefold(w);
        else
            rebuildBlendTarget(w);
    }
    else
        model_->foldEmbedding(target_, blendTarget_); // degenerate: no corners assigned

    // buildDsp loaded fold(blended embedding); the blend of folded corners is the
    // same number up to float rounding. Push the blend so "currentWeights_ is what
    // the WaveNet holds" is exact rather than nearly true.
    currentWeights_ = blendTarget_;
    model_->setWeights(currentWeights_);
    settled_ = true;
    prepared_ = true;
}

void MorphEngine::reset()
{
    if (model_)
        model_->reset(sampleRate_, maxBlockSize_);
}

void MorphEngine::processBlock(NAM_SAMPLE* in, NAM_SAMPLE* out, int numFrames)
{
    if (model_ == nullptr || !prepared_)
    {
        if (in != out && numFrames > 0)
            std::copy(in, in + numFrames, out);
        return;
    }

    // Apply any pending corner updates from the message thread (RT-safe).
    cornerFifo_.drain([this](int index, bool clear, const std::vector<float>& emb) {
        if (index < 0 || index >= kNumCorners)
            return;
        if (clear)
        {
            assigned_[index] = false;
        }
        else
        {
            corners_[index] = emb;
            assigned_[index] = true;
        }
        cornerDirty_[index] = true;
    });

    // Re-fold at most one dirty corner per block. A preset load dirties all four
    // at once and a fold costs several times a blend, so spreading them over a
    // few blocks keeps the worst-case callback bounded.
    for (int i = 0; i < kNumCorners; ++i)
    {
        if (!cornerDirty_[i])
            continue;
        if (assigned_[i])
            model_->foldEmbedding(corners_[i], foldedCorners_[i]);
        cornerDirty_[i] = false;
        blendValid_ = false; // a cached stream changed; the blend must be redone
        break;
    }

    float w[kNumCorners];
    if (computeBlendWeights(w))
    {
        const bool wantSlerp = slerpActive();
        bool moved = !blendValid_ || wantSlerp != lastUsedSlerp_
                     || (knobs_.has_value() && knobAmounts_ != lastKnobAmounts_);
        for (int i = 0; i < kNumCorners && !moved; ++i)
            moved = (w[i] != lastBlendW_[i]);

        if (moved)
        {
            if (needsRefold())
                rebuildBlendTargetRefold(w);
            else
                rebuildBlendTarget(w);
            lastUsedSlerp_ = wantSlerp;
            lastKnobAmounts_ = knobAmounts_;
            settled_ = false;
        }
    }
    // else: nothing assigned near the dot -- hold whatever the WaveNet has.

    if (!settled_)
    {
        // One-pole toward the target, in weight space. Identical to smoothing the
        // embedding and re-folding (the fold is affine, the smoother is LTI), and
        // it also glides a corner reassignment instead of stepping to it.
        const float a = smoothCoeffPerBlock_;
        const std::size_t n = currentWeights_.size();
        float maxDelta = 0.0f;
        for (std::size_t t = 0; t < n; ++t)
        {
            const float d = blendTarget_[t] - currentWeights_[t];
            maxDelta = std::max(maxDelta, std::fabs(d));
            currentWeights_[t] += a * d;
        }
        if (maxDelta <= kSettleEps)
        {
            currentWeights_ = blendTarget_; // same length: no reallocation
            settled_ = true;
        }
        model_->setWeights(currentWeights_);
    }

    model_->process(in, out, numFrames);
}

} // namespace mercury
