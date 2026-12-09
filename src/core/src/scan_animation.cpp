#include "facelogon/core.hpp"

#include <algorithm>
#include <cmath>

namespace facelogon {

namespace {

constexpr float kPi = 3.14159265358979323846f;

float clamp01(float value) {
    if (!(value > 0.f)) {
        return 0.f;
    }
    return value > 1.f ? 1.f : value;
}

float progress(std::int64_t nowMs, std::int64_t startMs, int lengthMs) {
    if (lengthMs <= 0) {
        return 1.f;
    }
    return clamp01(static_cast<float>(nowMs - startMs) / static_cast<float>(lengthMs));
}

OverlayTiming sanitizeTiming(OverlayTiming timing) {
    const OverlayTiming defaults;
    auto fix = [](int* value, int fallback, int low, int high) {
        if (*value < low || *value > high) {
            *value = fallback;
        }
    };
    fix(&timing.enterMs, defaults.enterMs, 0, 5000);
    fix(&timing.leaveMs, defaults.leaveMs, 0, 5000);
    fix(&timing.morphMs, defaults.morphMs, 0, 5000);
    fix(&timing.holdMs, defaults.holdMs, 0, 10000);
    fix(&timing.shakeMs, defaults.shakeMs, 0, 5000);
    fix(&timing.spinMs, defaults.spinMs, 100, 20000);
    fix(&timing.pulseMs, defaults.pulseMs, 100, 20000);
    fix(&timing.maxScanMs, defaults.maxScanMs, 1000, 120000);
    return timing;
}

}  // namespace

float easeOutCubic(float t) {
    const float u = 1.f - clamp01(t);
    return 1.f - u * u * u;
}

float easeInCubic(float t) {
    const float u = clamp01(t);
    return u * u * u;
}

ScanAnimation::ScanAnimation(const OverlayTiming& timing) : timing_(sanitizeTiming(timing)) {}

void ScanAnimation::start(std::int64_t nowMs) {
    // Coming back while the panel is still partly down continues from there
    // instead of jumping to the top.
    float from = 0.f;
    if (phase_ != OverlayPhase::Hidden) {
        from = slideAt(nowMs);
    }
    // Inverse of the ease-out curve, so the slide picks up at the same spot.
    const float t = from >= 1.f ? 1.f : 1.f - std::cbrt(1.f - from);
    const auto back = static_cast<std::int64_t>(static_cast<float>(timing_.enterMs) * t);
    enterStart_ = nowMs - back;
    scanStart_ = nowMs;
    phase_ = from >= 1.f ? OverlayPhase::Scanning : OverlayPhase::Entering;
    glyph_ = OverlayGlyph::Scan;
    timedOut_ = false;
}

void ScanAnimation::finish(bool success, std::int64_t nowMs) {
    if (phase_ != OverlayPhase::Entering && phase_ != OverlayPhase::Scanning) {
        return;
    }
    glyph_ = success ? OverlayGlyph::Success : OverlayGlyph::Failure;
    resultStart_ = nowMs;
    phase_ = OverlayPhase::Result;
}

void ScanAnimation::hide(std::int64_t nowMs) {
    if (phase_ == OverlayPhase::Hidden || phase_ == OverlayPhase::Leaving) {
        return;
    }
    beginLeave(nowMs);
}

void ScanAnimation::reset() {
    phase_ = OverlayPhase::Hidden;
    glyph_ = OverlayGlyph::Scan;
    timedOut_ = false;
}

void ScanAnimation::beginLeave(std::int64_t nowMs) {
    leaveFrom_ = slideAt(nowMs);
    morphAtLeave_ = phase_ == OverlayPhase::Result ? progress(nowMs, resultStart_, timing_.morphMs) : 0.f;
    leaveStart_ = nowMs;
    phase_ = OverlayPhase::Leaving;
}

float ScanAnimation::slideAt(std::int64_t nowMs) const {
    switch (phase_) {
        case OverlayPhase::Hidden:
            return 0.f;
        case OverlayPhase::Leaving:
            return leaveFrom_ * (1.f - easeInCubic(progress(nowMs, leaveStart_, timing_.leaveMs)));
        default:
            return easeOutCubic(progress(nowMs, enterStart_, timing_.enterMs));
    }
}

OverlayFrame ScanAnimation::frame(std::int64_t nowMs) {
    if (phase_ == OverlayPhase::Entering && nowMs - enterStart_ >= timing_.enterMs) {
        phase_ = OverlayPhase::Scanning;
    }
    if ((phase_ == OverlayPhase::Entering || phase_ == OverlayPhase::Scanning) &&
        nowMs - scanStart_ >= timing_.maxScanMs) {
        timedOut_ = true;
        finish(false, scanStart_ + timing_.maxScanMs);
    }
    if (phase_ == OverlayPhase::Result) {
        const std::int64_t done = resultStart_ + timing_.morphMs + timing_.holdMs +
                                  (glyph_ == OverlayGlyph::Failure ? timing_.shakeMs : 0);
        if (nowMs >= done) {
            beginLeave(done);
        }
    }
    if (phase_ == OverlayPhase::Leaving && nowMs - leaveStart_ >= timing_.leaveMs) {
        phase_ = OverlayPhase::Hidden;
    }

    OverlayFrame out;
    out.phase = phase_;
    out.glyph = glyph_;
    if (phase_ == OverlayPhase::Hidden) {
        return out;
    }
    out.visible = true;
    out.slide = slideAt(nowMs);
    const float sinceScan = static_cast<float>(nowMs - scanStart_);
    out.spin = std::fmod(sinceScan * 360.f / static_cast<float>(timing_.spinMs), 360.f);
    if (out.spin < 0.f) {
        out.spin += 360.f;
    }
    out.pulse = 0.5f - 0.5f * std::cos(2.f * kPi * sinceScan / static_cast<float>(timing_.pulseMs));
    if (phase_ == OverlayPhase::Result) {
        out.morph = easeOutCubic(progress(nowMs, resultStart_, timing_.morphMs));
        if (glyph_ == OverlayGlyph::Failure) {
            // A short damped side-to-side shake once the cross is drawn.
            const std::int64_t shakeStart = resultStart_ + timing_.morphMs / 2;
            const float q = progress(nowMs, shakeStart, timing_.shakeMs);
            if (nowMs >= shakeStart && q < 1.f) {
                out.shake = 0.06f * (1.f - q) * std::sin(q * kPi * 6.f);
            }
        }
    } else if (phase_ == OverlayPhase::Leaving) {
        out.morph = easeOutCubic(morphAtLeave_);
    }
    return out;
}

}  // namespace facelogon
