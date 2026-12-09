#include "facelogon/core.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace facelogon {

float dotProduct(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) {
        return 0.f;
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += static_cast<double>(a[i]) * static_cast<double>(b[i]);
    }
    return static_cast<float>(sum);
}

float l2Norm(const std::vector<float>& values) {
    double sum = 0.0;
    for (float value : values) {
        sum += static_cast<double>(value) * static_cast<double>(value);
    }
    return static_cast<float>(std::sqrt(sum));
}

bool l2Normalize(std::vector<float>& values) {
    if (values.empty()) {
        return false;
    }
    double sum = 0.0;
    for (float value : values) {
        if (!std::isfinite(value)) {
            return false;
        }
        sum += static_cast<double>(value) * static_cast<double>(value);
    }
    if (!(sum > 0.0) || !std::isfinite(sum)) {
        return false;
    }
    const double inv = 1.0 / std::sqrt(sum);
    for (float& value : values) {
        value = static_cast<float>(static_cast<double>(value) * inv);
    }
    return true;
}

float cosineSimilarity(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.empty() || a.size() != b.size()) {
        return 0.f;
    }
    double dot = 0.0;
    double na = 0.0;
    double nb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i])) {
            return 0.f;
        }
        const double da = a[i];
        const double db = b[i];
        dot += da * db;
        na += da * da;
        nb += db * db;
    }
    if (!(na > 0.0) || !(nb > 0.0)) {
        return 0.f;
    }
    return static_cast<float>(dot / (std::sqrt(na) * std::sqrt(nb)));
}

bool averageEmbeddings(const std::vector<std::vector<float>>& samples,
                       std::vector<float>* out,
                       std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    if (samples.empty() || samples[0].empty()) {
        if (error) {
            *error = "no face samples";
        }
        return false;
    }
    const std::size_t dim = samples[0].size();
    out->assign(dim, 0.f);
    for (const auto& sample : samples) {
        if (sample.size() != dim) {
            out->clear();
            if (error) {
                *error = "embedding dimensions do not match";
            }
            return false;
        }
        for (std::size_t i = 0; i < dim; ++i) {
            if (!std::isfinite(sample[i])) {
                out->clear();
                if (error) {
                    *error = "embedding is not finite";
                }
                return false;
            }
            (*out)[i] += sample[i];
        }
    }
    const float scale = static_cast<float>(samples.size());
    for (float& value : *out) {
        value /= scale;
    }
    if (!l2Normalize(*out)) {
        out->clear();
        if (error) {
            *error = "embedding average has zero length";
        }
        return false;
    }
    return true;
}

MatchDecision decideMatch(float score, float threshold, bool livenessPassed, bool requireLiveness) {
    MatchDecision decision;
    decision.score = score;
    decision.livenessPassed = livenessPassed;
    decision.livenessRequired = requireLiveness;
    const bool numbers = std::isfinite(score) && std::isfinite(threshold);
    decision.aboveThreshold = numbers && score >= threshold;
    decision.accept = decision.aboveThreshold && (!requireLiveness || livenessPassed);
    return decision;
}

GalleryMatch matchGallery(const std::vector<float>& probe,
                          const std::vector<GalleryEntry>& gallery,
                          float threshold,
                          bool livenessPassed,
                          bool requireLiveness) {
    GalleryMatch match;
    if (probe.empty()) {
        return match;
    }
    float best = -std::numeric_limits<float>::infinity();
    int bestIndex = -1;
    for (int i = 0; i < static_cast<int>(gallery.size()); ++i) {
        if (gallery[static_cast<std::size_t>(i)].embedding.size() != probe.size()) {
            continue;
        }
        if (!isSafeSid(gallery[static_cast<std::size_t>(i)].sid)) {
            continue;
        }
        const float score = cosineSimilarity(probe, gallery[static_cast<std::size_t>(i)].embedding);
        if (score > best) {
            best = score;
            bestIndex = i;
        }
    }
    if (bestIndex < 0) {
        return match;
    }
    match.index = bestIndex;
    match.score = best;
    match.decision = decideMatch(best, threshold, livenessPassed, requireLiveness);
    match.accepted = match.decision.accept;
    return match;
}

LivenessResult evaluateLiveness(const Point* points, int count, float frameWidth) {
    LivenessResult result;
    result.samples = count;
    if (points == nullptr || count < 3 || !(frameWidth > 1.f) || !std::isfinite(frameWidth)) {
        return result;
    }
    double meanX = 0.0;
    double meanY = 0.0;
    for (int i = 0; i < count; ++i) {
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) {
            return result;
        }
        meanX += points[i].x;
        meanY += points[i].y;
    }
    meanX /= count;
    meanY /= count;
    double varX = 0.0;
    double varY = 0.0;
    float maxDisp = 0.f;
    for (int i = 0; i < count; ++i) {
        const double dx = static_cast<double>(points[i].x) - meanX;
        const double dy = static_cast<double>(points[i].y) - meanY;
        varX += dx * dx;
        varY += dy * dy;
        const float ddx = points[i].x - points[0].x;
        const float ddy = points[i].y - points[0].y;
        const float disp = std::sqrt(ddx * ddx + ddy * ddy);
        if (disp > maxDisp) {
            maxDisp = disp;
        }
    }
    varX /= count;
    varY /= count;
    const float motion = static_cast<float>(std::sqrt(varX) + std::sqrt(varY));
    result.motion = motion;
    const float need = std::max(4.f, frameWidth * 0.015f);
    result.passed = motion >= need || maxDisp >= need;
    return result;
}

}  // namespace facelogon
