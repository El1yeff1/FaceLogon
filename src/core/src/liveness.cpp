#include "facelogon/core.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace facelogon {
namespace {

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

Vec2 At(const Landmarks5& face, int index) {
    return Vec2{static_cast<double>(face.p[index].x), static_cast<double>(face.p[index].y)};
}

bool Finite(const Landmarks5& face) {
    for (const auto& point : face.p) {
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
            return false;
        }
    }
    return true;
}

double EyeDistance(const Landmarks5& face) {
    const Vec2 a = At(face, 0);
    const Vec2 b = At(face, 1);
    return std::hypot(b.x - a.x, b.y - a.y);
}

// Position of the nose along the eye line, in eye distances, measured from
// the midpoint between the eyes. Independent of in-plane rotation and scale.
double TurnRatio(const Landmarks5& face) {
    const Vec2 a = At(face, 0);
    const Vec2 b = At(face, 1);
    const Vec2 n = At(face, 2);
    const double ex = b.x - a.x;
    const double ey = b.y - a.y;
    const double len = std::hypot(ex, ey);
    const double mx = (a.x + b.x) * 0.5;
    const double my = (a.y + b.y) * 0.5;
    return ((n.x - mx) * ex + (n.y - my) * ey) / (len * len);
}

bool Solve3(double m[3][3], double rhs[3], double out[3]) {
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                       m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (!(std::fabs(det) > 1e-9)) {
        return false;
    }
    for (int col = 0; col < 3; ++col) {
        double t[3][3];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                t[r][c] = c == col ? rhs[r] : m[r][c];
            }
        }
        const double d = t[0][0] * (t[1][1] * t[2][2] - t[1][2] * t[2][1]) -
                         t[0][1] * (t[1][0] * t[2][2] - t[1][2] * t[2][0]) +
                         t[0][2] * (t[1][0] * t[2][1] - t[1][1] * t[2][0]);
        out[col] = d / det;
    }
    return true;
}

// RMS distance left after the best affine map from `from` to `to`, divided
// by the eye distance in `to`. A flat picture gives close to zero.
double AffineResidual(const Landmarks5& from, const Landmarks5& to) {
    double m[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    double rx[3] = {0, 0, 0};
    double ry[3] = {0, 0, 0};
    for (int i = 0; i < 5; ++i) {
        const Vec2 s = At(from, i);
        const Vec2 d = At(to, i);
        const double row[3] = {s.x, s.y, 1.0};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r][c] += row[r] * row[c];
            }
            rx[r] += row[r] * d.x;
            ry[r] += row[r] * d.y;
        }
    }
    double mx[3][3];
    double my[3][3];
    std::copy(&m[0][0], &m[0][0] + 9, &mx[0][0]);
    std::copy(&m[0][0], &m[0][0] + 9, &my[0][0]);
    double ax[3];
    double ay[3];
    if (!Solve3(mx, rx, ax) || !Solve3(my, ry, ay)) {
        return 0.0;
    }
    double sum = 0.0;
    for (int i = 0; i < 5; ++i) {
        const Vec2 s = At(from, i);
        const Vec2 d = At(to, i);
        const double px = ax[0] * s.x + ax[1] * s.y + ax[2];
        const double py = ay[0] * s.x + ay[1] * s.y + ay[2];
        sum += (px - d.x) * (px - d.x) + (py - d.y) * (py - d.y);
    }
    const double eye = EyeDistance(to);
    return eye > 0.0 ? std::sqrt(sum / 5.0) / eye : 0.0;
}

// Three-frame moving average to keep detector jitter from looking like motion.
std::vector<Landmarks5> Smooth(const std::vector<Landmarks5>& frames) {
    if (frames.size() < 3) {
        return frames;
    }
    std::vector<Landmarks5> out;
    out.reserve(frames.size() - 2);
    for (std::size_t i = 1; i + 1 < frames.size(); ++i) {
        Landmarks5 avg;
        for (int k = 0; k < 5; ++k) {
            avg.p[k].x = (frames[i - 1].p[k].x + frames[i].p[k].x + frames[i + 1].p[k].x) / 3.f;
            avg.p[k].y = (frames[i - 1].p[k].y + frames[i].p[k].y + frames[i + 1].p[k].y) / 3.f;
        }
        out.push_back(avg);
    }
    return out;
}

}  // namespace

void PassiveTracker::add(float realScore, const LivenessConfig& config) {
    if (!std::isfinite(realScore)) {
        realScore = 0.f;
    }
    ++frames;
    lastScore = realScore;
    if (realScore < config.realFloor) {
        ++lowFrames;
    }
    sumScore += realScore;
    bestScore = std::max(bestScore, realScore);
    minScore = std::min(minScore, realScore);
    if (realScore >= config.realThreshold) {
        ++realStreak;
        bestRealStreak = std::max(bestRealStreak, realStreak);
    } else {
        realStreak = 0;
    }
    if (realScore < config.spoofThreshold) {
        ++spoofStreak;
    } else {
        spoofStreak = 0;
    }
}

bool PassiveTracker::passed(const LivenessConfig& config) const {
    return frames > 0 && bestRealStreak >= std::max(1, config.realFrames) && meanScore() >= config.realMean &&
           minScore >= config.realFloor;
}

bool PassiveTracker::spoofed(const LivenessConfig& config) const {
    return spoofStreak >= std::max(1, config.spoofFrames);
}

float PassiveTracker::meanScore() const {
    return frames > 0 ? sumScore / static_cast<float>(frames) : 0.f;
}

MotionResult evaluateMotion(const std::vector<Landmarks5>& frames, const LivenessConfig& config) {
    MotionResult result;
    std::vector<Landmarks5> valid;
    for (const auto& face : frames) {
        if (Finite(face) && EyeDistance(face) >= 8.0) {
            valid.push_back(face);
        }
    }
    result.samples = static_cast<int>(valid.size());
    if (valid.size() < 5) {
        return result;
    }

    const double eye0 = EyeDistance(valid.front());
    double spread = 0.0;
    for (const auto& face : valid) {
        for (int k = 0; k < 5; ++k) {
            const double dx = static_cast<double>(face.p[k].x) - valid.front().p[k].x;
            const double dy = static_cast<double>(face.p[k].y) - valid.front().p[k].y;
            spread = std::max(spread, std::hypot(dx, dy) / eye0);
        }
    }
    result.spread = static_cast<float>(spread);
    result.staticFace = spread < config.minSpread;

    const auto smooth = Smooth(valid);
    double low = TurnRatio(smooth.front());
    double high = low;
    for (const auto& face : smooth) {
        const double ratio = TurnRatio(face);
        low = std::min(low, ratio);
        high = std::max(high, ratio);
    }
    result.turn = static_cast<float>(high - low);

    // For each frame, the largest residual against any other frame. The
    // second-largest value is used so one bad detection cannot pass alone.
    std::vector<double> residuals;
    for (std::size_t i = 0; i < smooth.size(); ++i) {
        double best = 0.0;
        for (std::size_t j = 0; j < smooth.size(); ++j) {
            if (i != j) {
                best = std::max(best, AffineResidual(smooth[j], smooth[i]));
            }
        }
        residuals.push_back(best);
    }
    std::sort(residuals.begin(), residuals.end());
    result.nonRigid = residuals.size() >= 2 ? static_cast<float>(residuals[residuals.size() - 2]) : 0.f;

    result.passed = !result.staticFace && result.turn >= config.minTurn && result.nonRigid >= config.minNonRigid;
    return result;
}

HeadPose headPose(const Landmarks5& face) {
    HeadPose pose;
    if (!Finite(face)) {
        return pose;
    }
    Vec2 a = At(face, 0);
    Vec2 b = At(face, 1);
    Vec2 mouthA = At(face, 3);
    Vec2 mouthB = At(face, 4);
    if (b.x < a.x) {
        std::swap(a, b);
        std::swap(mouthA, mouthB);
    }
    const Vec2 n = At(face, 2);
    const double ex = b.x - a.x;
    const double ey = b.y - a.y;
    const double len = std::hypot(ex, ey);
    if (len < 8.0) {
        return pose;
    }
    const double ux = ex / len;
    const double uy = ey / len;
    // Perpendicular to the eye line, pointing toward the mouth.
    const double px = -uy;
    const double py = ux;
    const double mx = (a.x + b.x) * 0.5;
    const double my = (a.y + b.y) * 0.5;
    const double mouthX = (mouthA.x + mouthB.x) * 0.5;
    const double mouthY = (mouthA.y + mouthB.y) * 0.5;
    const double mouthDepth = (mouthX - mx) * px + (mouthY - my) * py;
    if (!(mouthDepth > len * 0.2)) {
        return pose;
    }
    pose.yaw = static_cast<float>(((n.x - mx) * ux + (n.y - my) * uy) / len);
    pose.pitch = static_cast<float>(((n.x - mx) * px + (n.y - my) * py) / mouthDepth);
    pose.eyeDistance = static_cast<float>(len);
    pose.valid = true;
    return pose;
}

Challenge challengeFromRandom(std::uint32_t value) {
    switch (value % 3u) {
        case 0:
            return Challenge::Left;
        case 1:
            return Challenge::Right;
        default:
            return Challenge::Up;
    }
}

const char* challengeName(Challenge challenge) {
    switch (challenge) {
        case Challenge::Left:
            return "left";
        case Challenge::Right:
            return "right";
        case Challenge::Up:
            return "up";
    }
    return "left";
}

bool parseChallenge(const std::string& text, Challenge* challenge) {
    if (challenge == nullptr) {
        return false;
    }
    if (text == "left") {
        *challenge = Challenge::Left;
    } else if (text == "right") {
        *challenge = Challenge::Right;
    } else if (text == "up") {
        *challenge = Challenge::Up;
    } else {
        return false;
    }
    return true;
}

const char* challengePrompt(Challenge challenge) {
    switch (challenge) {
        case Challenge::Left:
            return "Turn your head slightly to your LEFT, then look back at the camera.";
        case Challenge::Right:
            return "Turn your head slightly to your RIGHT, then look back at the camera.";
        case Challenge::Up:
            return "Tilt your head slightly UP, then look back at the camera.";
    }
    return "";
}

ChallengeTracker::ChallengeTracker(Challenge challenge, const LivenessConfig& config)
    : challenge_(challenge), config_(config) {}

float ChallengeTracker::progress(const HeadPose& pose) const {
    // In a camera image that is not mirrored, the user's left is the image
    // right, so turning to the left moves the nose toward larger yaw.
    const float mirror = config_.cameraMirrored ? -1.f : 1.f;
    switch (challenge_) {
        case Challenge::Left:
            return (pose.yaw - baseYaw_) * mirror;
        case Challenge::Right:
            return (baseYaw_ - pose.yaw) * mirror;
        case Challenge::Up:
            return basePitch_ - pose.pitch;
    }
    return 0.f;
}

bool ChallengeTracker::add(const Landmarks5& face, std::int64_t timeMs) {
    if (state_ == ChallengeState::Passed || state_ == ChallengeState::Failed) {
        return false;
    }
    const HeadPose pose = headPose(face);
    if (!pose.valid) {
        return false;
    }
    if (state_ == ChallengeState::Baseline) {
        start_.push_back(pose);
        if (start_.size() > 3) {
            start_.erase(start_.begin());
        }
        if (start_.size() < 3) {
            return false;
        }
        float lowYaw = start_[0].yaw;
        float highYaw = start_[0].yaw;
        float lowPitch = start_[0].pitch;
        float highPitch = start_[0].pitch;
        float sumYaw = 0.f;
        float sumPitch = 0.f;
        for (const auto& item : start_) {
            lowYaw = std::min(lowYaw, item.yaw);
            highYaw = std::max(highYaw, item.yaw);
            lowPitch = std::min(lowPitch, item.pitch);
            highPitch = std::max(highPitch, item.pitch);
            sumYaw += item.yaw;
            sumPitch += item.pitch;
        }
        if (highYaw - lowYaw > 0.06f || highPitch - lowPitch > 0.06f) {
            return false;
        }
        baseYaw_ = sumYaw / 3.f;
        basePitch_ = sumPitch / 3.f;
        baseTime_ = timeMs;
        state_ = ChallengeState::Turning;
        return false;
    }
    if (timeMs - baseTime_ > config_.challengeTimeMs) {
        state_ = ChallengeState::Failed;
        failure_ = "challenge_timeout";
        return false;
    }
    const float moved = progress(pose);
    if (state_ == ChallengeState::Turning && moved <= -config_.challengeWrongWay) {
        state_ = ChallengeState::Failed;
        failure_ = "challenge_wrong_way";
        return false;
    }
    const bool newPeak = moved > peak_;
    if (newPeak) {
        peak_ = moved;
    }
    const float need = challenge_ == Challenge::Up ? config_.challengePitch : config_.challengeTurn;
    if (state_ == ChallengeState::Turning && moved >= need) {
        state_ = ChallengeState::Returning;
    } else if (state_ == ChallengeState::Returning) {
        const bool centered = std::fabs(pose.yaw - baseYaw_) <= config_.challengeReturn &&
                              std::fabs(pose.pitch - basePitch_) <= config_.challengeReturn * 1.5f;
        if (centered) {
            state_ = ChallengeState::Passed;
        }
    }
    return newPeak;
}

namespace {

struct Norm {
    double cx = 0.0;
    double cy = 0.0;
    double scale = 1.0;
};

Norm Normalizer(const std::vector<Point>& pts, const std::vector<std::size_t>& use) {
    Norm n;
    for (std::size_t i : use) {
        n.cx += pts[i].x;
        n.cy += pts[i].y;
    }
    n.cx /= static_cast<double>(use.size());
    n.cy /= static_cast<double>(use.size());
    double dist = 0.0;
    for (std::size_t i : use) {
        dist += std::hypot(pts[i].x - n.cx, pts[i].y - n.cy);
    }
    dist /= static_cast<double>(use.size());
    n.scale = dist > 1e-9 ? std::sqrt(2.0) / dist : 1.0;
    return n;
}

bool SolveLinear(std::vector<double>& a, std::vector<double>& b, int n) {
    for (int col = 0; col < n; ++col) {
        int pivot = col;
        for (int row = col + 1; row < n; ++row) {
            if (std::fabs(a[row * n + col]) > std::fabs(a[pivot * n + col])) {
                pivot = row;
            }
        }
        if (std::fabs(a[pivot * n + col]) < 1e-12) {
            return false;
        }
        if (pivot != col) {
            for (int k = 0; k < n; ++k) {
                std::swap(a[col * n + k], a[pivot * n + k]);
            }
            std::swap(b[col], b[pivot]);
        }
        for (int row = col + 1; row < n; ++row) {
            const double f = a[row * n + col] / a[col * n + col];
            for (int k = col; k < n; ++k) {
                a[row * n + k] -= f * a[col * n + k];
            }
            b[row] -= f * b[col];
        }
    }
    for (int row = n - 1; row >= 0; --row) {
        double sum = b[row];
        for (int k = row + 1; k < n; ++k) {
            sum -= a[row * n + k] * b[k];
        }
        b[row] = sum / a[row * n + row];
    }
    return true;
}

bool SolveHomography(const std::vector<Point>& from, const std::vector<Point>& to, const std::vector<std::size_t>& use,
                     double out[9]) {
    if (use.size() < 4) {
        return false;
    }
    const Norm nf = Normalizer(from, use);
    const Norm nt = Normalizer(to, use);
    std::vector<double> ata(64, 0.0);
    std::vector<double> atb(8, 0.0);
    for (std::size_t i : use) {
        const double x = (from[i].x - nf.cx) * nf.scale;
        const double y = (from[i].y - nf.cy) * nf.scale;
        const double u = (to[i].x - nt.cx) * nt.scale;
        const double v = (to[i].y - nt.cy) * nt.scale;
        const double r1[8] = {x, y, 1, 0, 0, 0, -u * x, -u * y};
        const double r2[8] = {0, 0, 0, x, y, 1, -v * x, -v * y};
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                ata[r * 8 + c] += r1[r] * r1[c] + r2[r] * r2[c];
            }
            atb[r] += r1[r] * u + r2[r] * v;
        }
    }
    if (!SolveLinear(ata, atb, 8)) {
        return false;
    }
    const double hn[9] = {atb[0], atb[1], atb[2], atb[3], atb[4], atb[5], atb[6], atb[7], 1.0};
    // H = inverse(Tto) * Hn * Tfrom
    const double tf[9] = {nf.scale, 0, -nf.scale * nf.cx, 0, nf.scale, -nf.scale * nf.cy, 0, 0, 1};
    const double ti[9] = {1.0 / nt.scale, 0, nt.cx, 0, 1.0 / nt.scale, nt.cy, 0, 0, 1};
    double tmp[9];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            tmp[r * 3 + c] = hn[r * 3] * tf[c] + hn[r * 3 + 1] * tf[3 + c] + hn[r * 3 + 2] * tf[6 + c];
        }
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r * 3 + c] = ti[r * 3] * tmp[c] + ti[r * 3 + 1] * tmp[3 + c] + ti[r * 3 + 2] * tmp[6 + c];
        }
    }
    return std::isfinite(out[8]) && std::fabs(out[8]) > 1e-12;
}

std::vector<double> ProjectionErrors(const double h[9], const std::vector<Point>& from, const std::vector<Point>& to) {
    std::vector<double> errors;
    errors.reserve(from.size());
    for (std::size_t i = 0; i < from.size(); ++i) {
        const double x = from[i].x;
        const double y = from[i].y;
        const double w = h[6] * x + h[7] * y + h[8];
        if (std::fabs(w) < 1e-12) {
            errors.push_back(1e9);
            continue;
        }
        const double u = (h[0] * x + h[1] * y + h[2]) / w;
        const double v = (h[3] * x + h[4] * y + h[5]) / w;
        errors.push_back(std::hypot(u - to[i].x, v - to[i].y));
    }
    return errors;
}

double Median(std::vector<double> values) {
    if (values.empty()) {
        return 0.0;
    }
    const std::size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
    return values[mid];
}

}  // namespace

HomographyFit fitHomography(const std::vector<Point>& from, const std::vector<Point>& to) {
    HomographyFit fit;
    if (from.size() != to.size() || from.size() < 4) {
        return fit;
    }
    for (std::size_t i = 0; i < from.size(); ++i) {
        if (!std::isfinite(from[i].x) || !std::isfinite(from[i].y) || !std::isfinite(to[i].x) || !std::isfinite(to[i].y)) {
            return fit;
        }
    }
    std::vector<std::size_t> all(from.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        all[i] = i;
    }
    double h[9];
    if (!SolveHomography(from, to, all, h)) {
        return fit;
    }
    std::vector<double> errors = ProjectionErrors(h, from, to);
    const std::size_t keep = std::max<std::size_t>(4, (from.size() * 4) / 5);
    if (keep < from.size()) {
        std::vector<std::size_t> order = all;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return errors[a] < errors[b]; });
        order.resize(keep);
        double refit[9];
        if (SolveHomography(from, to, order, refit)) {
            std::copy(refit, refit + 9, h);
            errors = ProjectionErrors(h, from, to);
        }
    }
    double sum = 0.0;
    for (double e : errors) {
        sum += e * e;
    }
    std::copy(h, h + 9, fit.h);
    fit.medianError = static_cast<float>(Median(errors));
    fit.rmsError = static_cast<float>(std::sqrt(sum / static_cast<double>(errors.size())));
    fit.ok = true;
    return fit;
}

PlanarityResult evaluatePlanarity(const std::vector<Point>& from, const std::vector<Point>& to, float noisePx,
                                  float eyeDistancePx, const LivenessConfig& config) {
    PlanarityResult result;
    result.points = static_cast<int>(std::min(from.size(), to.size()));
    if (from.size() != to.size() || result.points < std::max(8, config.minTrackPoints) || !(eyeDistancePx > 8.f)) {
        return result;
    }
    double moved = 0.0;
    for (std::size_t i = 0; i < from.size(); ++i) {
        moved += std::hypot(static_cast<double>(to[i].x) - from[i].x, static_cast<double>(to[i].y) - from[i].y);
    }
    moved /= static_cast<double>(from.size());
    const HomographyFit fit = fitHomography(from, to);
    if (!fit.ok || moved / eyeDistancePx < 0.03) {
        return result;
    }
    const float noise = std::max(std::isfinite(noisePx) ? noisePx : 0.f, 0.05f);
    result.parallax = fit.medianError / eyeDistancePx;
    result.noiseRatio = fit.medianError / noise;
    result.verified = true;
    result.planar = result.parallax < config.minParallax || result.noiseRatio < config.minNoiseRatio;
    return result;
}


float combineAntispoofScores(float v2, float v1se, const LivenessConfig& config) {
    const float a = std::isfinite(v2) ? std::clamp(v2, 0.f, 1.f) : 0.f;
    const float b = std::isfinite(v1se) ? std::clamp(v1se, 0.f, 1.f) : 0.f;
    const float low = std::min(a, b);
    if (low < config.minModelScore) {
        return low;
    }
    return (a + b) * 0.5f;
}

FaceSizeResult evaluateFaceSize(float faceX, float faceY, float faceW, float faceH,
                                float frameW, float frameH, const LivenessConfig& config) {
    FaceSizeResult r;
    if (!(frameW > 1.f) || !(frameH > 1.f) || !(faceW > 1.f) || !(faceH > 1.f)) {
        r.ok = false;
        r.tooFar = true;
        return r;
    }
    r.heightRatio = faceH / frameH;
    r.areaRatio = (faceW * faceH) / (frameW * frameH);
    const float margin = 4.f;
    r.clipped = (faceX < margin) || (faceY < margin) ||
                (faceX + faceW > frameW - margin) || (faceY + faceH > frameH - margin);
    r.tooClose = (r.heightRatio > config.maxFaceHeightRatio) ||
                 (r.areaRatio > config.maxFaceAreaRatio) ||
                 (r.clipped && r.heightRatio > config.maxFaceHeightRatio * 0.85f);
    r.tooFar = r.heightRatio < config.minFaceHeightRatio;
    r.ok = !r.tooClose && !r.tooFar;
    return r;
}

BrightnessJumpResult evaluateBrightnessJump(const std::vector<float>& frameLumas, float maxJump) {
    BrightnessJumpResult r;
    if (frameLumas.size() < 4 || !(maxJump > 0.f)) {
        return r;
    }
    float baseline = frameLumas.front();
    for (std::size_t i = 1; i < frameLumas.size(); ++i) {
        const float cur = frameLumas[i];
        if (!std::isfinite(cur)) {
            continue;
        }
        const float delta = cur - baseline;
        if (delta > r.maxDelta) {
            r.maxDelta = delta;
        }
        if (delta >= maxJump) {
            r.jumpDetected = true;
        }
        if (i < 3) {
            baseline = std::min(baseline, cur);
        }
    }
    return r;
}

void recordAdaptiveScores(LivenessEvidence& evidence, const LivenessConfig& config, bool modelsReady,
                          float v2, float v1se) {
    if (!modelsReady || !std::isfinite(v2) || !std::isfinite(v1se) ||
        v2 < 0.f || v2 > 1.f || v1se < 0.f || v1se > 1.f) {
        evidence.checkFailed = true;
        evidence.uncertain = true;
        evidence.suspicion = "liveness_check_failed";
        return;
    }
    ++evidence.modelFrames;
    const float combined = combineAntispoofScores(v2, v1se, config);
    const float individual = std::max(0.80f, config.minModelScore);
    if (v2 >= individual && v1se >= individual && combined >= config.realThreshold &&
        std::fabs(v2 - v1se) < 0.25f) {
        ++evidence.confidentStreak;
        evidence.weakModelStreak = 0;
    } else {
        evidence.confidentStreak = 0;
        ++evidence.weakModelFrames;
        ++evidence.weakModelStreak;
    }
}

bool adaptivePassivePassed(const PassiveTracker& passive, const LivenessConfig& config) {
    if (passive.passed(config)) {
        return true;
    }
    if (passive.frames <= 0 || passive.spoofed(config)) {
        return false;
    }
    // A genuine face can produce an isolated low frame. Recover only after a
    // longer run of live frames and only while the whole scan still looks live.
    const int allowedLow = std::max(1, std::min(3, passive.frames / 5));
    return passive.lowFrames <= allowedLow && passive.meanScore() >= config.realMean &&
           passive.realStreak >= std::max(8, config.realFrames);
}

const char* adaptiveSuspicionReason(const LivenessEvidence& evidence, const LivenessConfig& config) {
    if (evidence.checkFailed) return "liveness_check_failed";
    if (evidence.uncertain) {
        return evidence.suspicion[0] != '\0' ? evidence.suspicion : "uncertain_face";
    }
    if (evidence.weakModelStreak >= 3 ||
        (evidence.weakModelFrames >= 3 && evidence.weakModelFrames * 3 > evidence.modelFrames)) {
        return "uncertain_liveness";
    }
    if (config.rejectScreenFrame && evidence.screenFrameHits >= 2) return "screen_edge";
    if (config.moireLimit > 0.f && evidence.frames >= 5 &&
        !(evidence.moire >= 0.f && evidence.moire < config.moireLimit * 0.7f)) {
        return "screen_pattern";
    }
    if (evidence.tooCloseHits >= 2) return "face_close";
    if (evidence.tooFarHits >= 2) return "face_far";
    if (evidence.brightnessJump) return "brightness_jump";
    if (config.requirePlanarity && evidence.planarity.verified && evidence.planarity.planar &&
        evidence.planarHits >= 3 && evidence.depthHits == 0) {
        return "flat_motion";
    }
    return "";
}

bool adaptiveSuspicious(const LivenessEvidence& evidence, const LivenessConfig& config) {
    return adaptiveSuspicionReason(evidence, config)[0] != '\0';
}

bool confidentIdentity(const GalleryMatch& match, float threshold) {
    if (match.index < 0 || !std::isfinite(match.score) || !std::isfinite(threshold)) {
        return false;
    }
    return match.score >= threshold && match.score >= threshold + 0.15f;
}

void FacialMotionTracker::add(const FacialSample& sample, std::int64_t timeMs) {
    const bool finite = std::isfinite(sample.leftEye) && std::isfinite(sample.rightEye) &&
                        std::isfinite(sample.mouth) && std::isfinite(sample.stable) &&
                        std::isfinite(sample.mouthBalance);
    const bool gap = haveTime_ && (timeMs < lastTime_ || timeMs - lastTime_ > 750);
    lastTime_ = timeMs;
    haveTime_ = true;
    if (!sample.valid || !finite || gap || sample.reset) {
        closed_ = false;
        openFrames_ = 0;
        smileFrames_ = 0;
        smileMisses_ = 0;
        if (!sample.valid || !finite) return;
        if (sample.reset) {
            openFrames_ = 1;
            smileActive_ = false;
            return;
        }
        if (gap && !sample.reset) {
            // The current frame can start a new observation after a gap.
            smileActive_ = false;
        }
    }
    const float stable = std::max(0.f, sample.stable);
    if (stable > (sample.detailed ? 0.18f : 0.16f)) {
        closed_ = false;
        openFrames_ = 0;
        smileFrames_ = 0;
        smileMisses_ = 0;
        return;
    }

    if (!sample.detailed) {
        const float eyeLimit = std::max(0.085f, stable * 1.8f + 0.025f);
        const bool bothClosed = sample.leftReduced && sample.rightReduced &&
                                sample.leftEye >= eyeLimit && sample.rightEye >= eyeLimit;
        const float openLimit = std::max(0.060f, stable * 1.3f + 0.015f);
        const bool bothOpen = sample.leftEye < openLimit && sample.rightEye < openLimit;
        if (closed_) {
            if (timeMs - closedAt_ > 800 || timeMs < closedAt_) {
                closed_ = false;
                openFrames_ = 0;
            } else if (bothOpen) {
                ++blinks_;
                closed_ = false;
                openFrames_ = 1;
            }
        } else if (bothClosed && openFrames_ >= 2) {
            closed_ = true;
            closedAt_ = timeMs;
        } else if (bothOpen) {
            ++openFrames_;
        } else {
            openFrames_ = 0;
        }
        const float mouthLimit = std::max(0.12f, stable * 2.0f + 0.035f);
        if (!closed_ && sample.mouth >= mouthLimit) {
            ++smileFrames_;
            if (smileFrames_ >= 3 && !smileActive_) {
                ++smiles_;
                smileActive_ = true;
            }
        } else {
            smileFrames_ = 0;
            if (sample.mouth < 0.06f) smileActive_ = false;
        }
        return;
    }

    const float eyeLimit = std::max(0.048f, stable * 1.65f + 0.018f);
    const float weaker = std::min(sample.leftEye, sample.rightEye);
    const float stronger = std::max(sample.leftEye, sample.rightEye);
    const bool bothClosed = sample.leftReduced && sample.rightReduced &&
                            ((weaker >= eyeLimit) ||
                             (stronger >= eyeLimit * 1.35f && weaker >= eyeLimit * 0.62f));
    const float openLimit = std::max(0.036f, stable * 1.25f + 0.012f);
    bool bothOpen = sample.leftEye < openLimit && sample.rightEye < openLimit;

    if (closed_) {
        if (timeMs - closedAt_ > 1100 || timeMs < closedAt_) {
            closed_ = false;
            openFrames_ = 0;
        } else {
            const bool returned =
                sample.leftEye <= std::max(openLimit, peakLeft_ * 0.38f) &&
                sample.rightEye <= std::max(openLimit, peakRight_ * 0.38f) &&
                sample.leftEye < peakLeft_ * 0.70f && sample.rightEye < peakRight_ * 0.70f;
            if (bothOpen || returned) {
                ++blinks_;
                closed_ = false;
                openFrames_ = 1;
                bothOpen = true;
            } else {
                peakLeft_ = std::max(peakLeft_, sample.leftEye);
                peakRight_ = std::max(peakRight_, sample.rightEye);
            }
        }
    } else if (bothClosed && openFrames_ >= 1) {
        closed_ = true;
        closedAt_ = timeMs;
        peakLeft_ = sample.leftEye;
        peakRight_ = sample.rightEye;
    } else if (bothOpen) {
        ++openFrames_;
    } else if (weaker < eyeLimit * 0.65f && stronger < eyeLimit) {
        // A small transition does not erase the preceding open-eye observation.
        if (openFrames_ > 0) --openFrames_;
    } else if (stronger >= eyeLimit && weaker < eyeLimit * 0.5f) {
        // A wink or a one-sided disturbance is not a blink.
        openFrames_ = 0;
    }

    const float mouthLimit = std::max(0.045f, stable * 1.65f + 0.020f);
    const bool smiling = sample.mouth >= mouthLimit && sample.mouthBalance >= 0.38f;
    if (smiling) {
        ++smileFrames_;
        smileMisses_ = 0;
        if (smileFrames_ >= 2 && !smileActive_) {
            ++smiles_;
            smileActive_ = true;
        }
    } else {
        if (smileFrames_ > 0 && smileMisses_ == 0 && sample.mouth >= mouthLimit * 0.65f) {
            ++smileMisses_;
        } else {
            smileFrames_ = 0;
            smileMisses_ = 0;
        }
        if (sample.mouth < std::max(0.032f, mouthLimit * 0.55f)) {
            smileActive_ = false;
        }
    }
}

bool usesNaturalLiveness(const LivenessConfig& config) {
    return config.challengeMode == 3 && config.naturalLiveness;
}

const char* presentationAttack(const LivenessEvidence& e, const LivenessConfig& config) {
    if (!config.naturalLiveness || config.challengeMode <= 0) {
        return "";
    }
    if (config.rejectScreenFrame && e.screenFrameHits >= std::max(1, config.screenFrames)) {
        return "screen_detected";
    }
    if (e.periodicHits >= 3) {
        return "screen_detected";
    }
    if (e.rigidContextHits >= 3 && e.depthHits < 2) {
        return "planar_motion";
    }
    if (e.alternateStreak >= 3) {
        return "spoof_suspected";
    }
    return "";
}

const char* naturalProof(const LivenessEvidence& e, const LivenessConfig& config) {
    const bool depth = e.planarity.verified && !e.planarity.planar &&
                       e.depthHits >= std::max(2, config.passiveDepthHits) &&
                       e.depthHits * 2 >= e.planarHits;
    const bool flat = config.requirePlanarity && e.planarHits >= 3 && !depth;
    const bool facial = e.blinks > 0 || e.smiles > 0;
    const bool near = e.nearHits >= 3 && e.nearHits * 2 >= e.frames;
    const bool borderHint = config.rejectScreenFrame && e.partialBorderHits >= 2;
    const bool suspicious = adaptiveSuspicious(e, config) || e.alternateLow > 0 ||
                            e.periodicHits > 0 || e.rigidContextHits > 0;

    if (flat || e.eyesClosed) {
        return "";
    }
    if (e.naturalIdentityRequired) {
        if (e.blinks + e.smiles <= e.identityBlinkBaseline) {
            return "";
        }
    }
    // A close face or a possible device edge needs a localized facial change.
    // Repeated border hints also need independent depth.
    if (borderHint) {
        if (facial && depth) {
            return "blink_depth";
        }
        return "";
    }
    if (e.brightnessJump && !(facial && depth)) {
        return "";
    }
    if (facial && (near || suspicious || e.naturalIdentityRequired || !depth)) {
        return e.blinks > 0 ? "blink" : "smile";
    }
    if (depth && !near && !suspicious && !e.naturalIdentityRequired) {
        return "depth";
    }
    return "";
}

PassiveStep passiveStep(const LivenessEvidence& evidence, const LivenessConfig& config, std::int64_t sinceFirstFaceMs) {
    if (evidence.passive.spoofed(config)) {
        return PassiveStep::Fail;
    }
    if (config.rejectScreenFrame && evidence.screenFrameHits >= std::max(1, config.screenFrames)) {
        return PassiveStep::Fail;
    }
    if (presentationAttack(evidence, config)[0] != '\0') {
        return PassiveStep::Fail;
    }
    if (usesNaturalLiveness(config)) {
        if (evidence.checkFailed ||
            (config.moireLimit > 0.f && evidence.frames >= std::max(5, config.realFrames) &&
             !(evidence.moire < config.moireLimit))) {
            return PassiveStep::Fail;
        }
        return decideLiveness(evidence, config).passed ? PassiveStep::Pass : PassiveStep::Wait;
    }
    if (config.challengeMode == 3) {
        if (evidence.checkFailed ||
            (config.moireLimit > 0.f && evidence.frames >= std::max(5, config.realFrames) &&
             !(evidence.moire < config.moireLimit))) {
            return PassiveStep::Fail;
        }
        if (evidence.challengeUsed) {
            return PassiveStep::NeedChallenge;
        }
        if (decideLiveness(evidence, config).passed) {
            return PassiveStep::Pass;
        }
        const bool suspicious = adaptiveSuspicious(evidence, config);
        if (suspicious && evidence.frames >= 3 && adaptivePassivePassed(evidence.passive, config)) {
            return PassiveStep::NeedChallenge;
        }
        const int window = std::max(config.passiveWindowMs, 3000);
        if ((suspicious || sinceFirstFaceMs >= window) && sinceFirstFaceMs >= config.passiveWindowMs &&
            evidence.passive.frames > 0 && evidence.passive.lastScore >= config.spoofThreshold &&
            evidence.passive.meanScore() >= config.realFloor) {
            return PassiveStep::NeedChallenge;
        }
        return PassiveStep::Wait;
    }
    if (config.challengeMode >= 2) {
        return PassiveStep::NeedChallenge;
    }
    LivenessEvidence passiveOnly = evidence;
    passiveOnly.challengeUsed = false;
    if (decideLiveness(passiveOnly, config).passed) {
        return PassiveStep::Pass;
    }
    if (sinceFirstFaceMs < config.passiveWindowMs) {
        return PassiveStep::Wait;
    }
    // A head movement only helps when the face itself already looks live.
    if (config.challengeMode == 1 && evidence.passive.passed(config)) {
        return PassiveStep::NeedChallenge;
    }
    return PassiveStep::Wait;
}

LivenessVerdict decideLiveness(const LivenessEvidence& evidence, const LivenessConfig& config) {
    LivenessVerdict verdict;
    verdict.passive = config.challengeMode == 3 ? adaptivePassivePassed(evidence.passive, config)
                                                : evidence.passive.passed(config);
    verdict.spoof = evidence.passive.spoofed(config);
    if (config.challengeMode <= 0) {
        verdict.challenge = true;
    } else if (config.challengeMode == 1) {
        verdict.challenge = !evidence.challengeUsed || evidence.challengePassed;
    } else if (config.challengeMode == 3) {
        verdict.challenge = evidence.challengeUsed ? evidence.challengePassed
                                                   : !adaptiveSuspicious(evidence, config);
    } else {
        verdict.challenge = evidence.challengeUsed && evidence.challengePassed;
    }
    // Without a head movement, depth has to show up more than once.
    const int hitsNeeded = evidence.challengeUsed ? 1 : std::max(1, config.passiveDepthHits);
    verdict.depth = !config.requirePlanarity || (evidence.planarity.verified && !evidence.planarity.planar &&
                                                 evidence.depthHits >= hitsNeeded);
    verdict.screen = (config.rejectScreenFrame && evidence.screenFrameHits >= std::max(1, config.screenFrames)) ||
                     (config.moireLimit > 0.f && evidence.moire >= config.moireLimit);
    verdict.motion = !config.requireMotion || evidence.motion.passed;
    const bool tooClose = evidence.frames > 0 && evidence.tooCloseHits * 2 >= evidence.frames;
    const bool tooFar = evidence.frames > 0 && evidence.tooFarHits * 2 >= evidence.frames;
    verdict.faceSizeOk = !tooClose && !tooFar;
    const bool flashFail = evidence.brightnessJump && !evidence.challengePassed;
    bool depthAccepted = verdict.depth;
    bool checksComplete = true;
    if (config.challengeMode == 3) {
        checksComplete = !evidence.checkFailed && evidence.frames >= std::max(5, config.realFrames) &&
                         evidence.passive.frames == evidence.frames &&
                         evidence.modelFrames == evidence.frames &&
                         (!config.rejectScreenFrame || evidence.screenChecks >= 2) &&
                         (config.moireLimit <= 0.f || evidence.moireChecks == evidence.frames) &&
                         std::isfinite(evidence.moire);
        // A still face has no measurable parallax. Only a confident passive
        // result may finish without depth; every challenge still requires it.
        if (!evidence.challengeUsed && !adaptiveSuspicious(evidence, config)) {
            depthAccepted = true;
        }
        if (!evidence.challengeUsed) {
            const bool interrupted = evidence.weakModelFrames > 0 || evidence.screenFrameHits > 0 ||
                                     evidence.tooCloseHits > 0 || evidence.tooFarHits > 0 ||
                                     evidence.passiveInterrupted;
            const int needed = interrupted ? std::max(8, config.realFrames)
                                           : std::max(5, config.realFrames);
            if (evidence.confidentStreak < needed) {
                verdict.challenge = false;
            }
            // Wait for another frame when the latest frame was out of range.
            if (config.moireLimit > 0.f &&
                !(evidence.moire >= 0.f && evidence.moire < config.moireLimit * 0.7f)) {
                verdict.challenge = false;
            }
        }
    }
    const char* attack = presentationAttack(evidence, config);
    bool naturalMissing = false;
    bool naturalFlash = flashFail;
    if (usesNaturalLiveness(config)) {
        checksComplete = checksComplete && evidence.frames >= std::max(8, config.realFrames) &&
                         evidence.elapsedMs >= 350 &&
                         evidence.periodicChecks >= 2 && evidence.alternateChecks >= 1 &&
                         (!config.rejectScreenFrame || evidence.partialBorderChecks >= 2);
        const bool proof = naturalProof(evidence, config)[0] != '\0';
        naturalMissing = !proof;
        depthAccepted = proof;
        verdict.challenge = true;
        const bool interrupted = evidence.weakModelFrames > 0 || evidence.screenFrameHits > 0 ||
                                 evidence.tooCloseHits > 0 || evidence.tooFarHits > 0 ||
                                 evidence.passiveInterrupted || adaptiveSuspicious(evidence, config);
        const int needed = interrupted ? std::max(8, config.realFrames) : std::max(5, config.realFrames);
        if (evidence.confidentStreak < needed) {
            naturalMissing = true;
        }
        if (config.moireLimit > 0.f &&
            !(evidence.moire >= 0.f && evidence.moire < config.moireLimit * 0.7f)) {
            naturalMissing = true;
        }
        naturalFlash = evidence.brightnessJump && !proof;
    }
    if (std::string(attack) == "screen_detected") {
        verdict.screen = true;
    }
    verdict.passed = checksComplete && verdict.passive && !verdict.spoof && verdict.challenge && depthAccepted &&
                     !verdict.screen && verdict.motion && verdict.faceSizeOk && !naturalFlash &&
                     !naturalMissing && attack[0] == '\0';
    if (attack[0] != '\0') {
        verdict.reason = attack;
    } else if (verdict.passed) {
        verdict.reason = "";
    } else if (tooClose) {
        verdict.reason = "face_too_close";
    } else if (tooFar) {
        verdict.reason = "face_too_far";
    } else if (!checksComplete || verdict.spoof || !verdict.passive) {
        verdict.reason = "spoof_suspected";
    } else if (verdict.screen) {
        verdict.reason = "screen_detected";
    } else if (naturalFlash) {
        verdict.reason = "screen_flash";
    } else if (!verdict.challenge) {
        verdict.reason = "challenge_failed";
    } else if (usesNaturalLiveness(config) && naturalMissing) {
        verdict.reason = evidence.planarHits >= 3 && evidence.depthHits < 2 ? "planar_motion" : "natural_liveness_needed";
    } else if (!verdict.depth) {
        verdict.reason = evidence.planarity.verified ? "planar_motion" : "depth_unverified";
    } else {
        verdict.reason = "no_motion";
    }
    return verdict;
}

LivenessConfig sanitizeLivenessConfig(const LivenessConfig& config) {
    const LivenessConfig defaults;
    LivenessConfig out = config;
    auto inRange = [](float value, float low, float high) { return std::isfinite(value) && value >= low && value <= high; };
    if (!inRange(out.realThreshold, 0.5f, 0.999f)) {
        out.realThreshold = defaults.realThreshold;
    }
    if (out.realFrames < 1 || out.realFrames > 30) {
        out.realFrames = defaults.realFrames;
    }
    if (!inRange(out.spoofThreshold, 0.f, 0.5f) || out.spoofThreshold >= out.realThreshold) {
        out.spoofThreshold = defaults.spoofThreshold;
    }
    if (out.spoofFrames < 1 || out.spoofFrames > 100) {
        out.spoofFrames = defaults.spoofFrames;
    }
    if (!inRange(out.minTurn, 0.f, 0.5f)) {
        out.minTurn = defaults.minTurn;
    }
    if (!inRange(out.minNonRigid, 0.f, 0.3f)) {
        out.minNonRigid = defaults.minNonRigid;
    }
    if (!inRange(out.minSpread, 0.f, 0.5f)) {
        out.minSpread = defaults.minSpread;
    }
    if (!inRange(out.realMean, 0.5f, 0.999f)) {
        out.realMean = defaults.realMean;
    }
    if (!inRange(out.realFloor, 0.f, 0.99f)) {
        out.realFloor = defaults.realFloor;
    }
    if (!inRange(out.challengeTurn, 0.02f, 0.4f)) {
        out.challengeTurn = defaults.challengeTurn;
    }
    if (!inRange(out.challengePitch, 0.02f, 0.4f)) {
        out.challengePitch = defaults.challengePitch;
    }
    if (!inRange(out.challengeReturn, 0.005f, 0.2f)) {
        out.challengeReturn = defaults.challengeReturn;
    }
    if (!inRange(out.challengeWrongWay, 0.01f, 0.4f)) {
        out.challengeWrongWay = defaults.challengeWrongWay;
    }
    if (out.challengeMode < 0 || out.challengeMode > 3) {
        out.challengeMode = 2;
    }
    if (out.passiveWindowMs < 300 || out.passiveWindowMs > 5000) {
        out.passiveWindowMs = defaults.passiveWindowMs;
    }
    if (out.passiveDepthHits < 1 || out.passiveDepthHits > 20) {
        out.passiveDepthHits = defaults.passiveDepthHits;
    }
    if (out.challengeTimeMs < 2000 || out.challengeTimeMs > 30000) {
        out.challengeTimeMs = defaults.challengeTimeMs;
    }
    if (!inRange(out.minParallax, 0.f, 0.2f)) {
        out.minParallax = defaults.minParallax;
    }
    if (!inRange(out.minNoiseRatio, 0.f, 20.f)) {
        out.minNoiseRatio = defaults.minNoiseRatio;
    }
    if (out.minTrackPoints < 8 || out.minTrackPoints > 500) {
        out.minTrackPoints = defaults.minTrackPoints;
    }
    if (out.screenFrames < 1 || out.screenFrames > 100) {
        out.screenFrames = defaults.screenFrames;
    }
    if (!inRange(out.moireLimit, 0.f, 1.f)) {
        out.moireLimit = defaults.moireLimit;
    }
    if (!inRange(out.minModelScore, 0.3f, 0.99f)) {
        out.minModelScore = defaults.minModelScore;
    }
    if (!inRange(out.maxFaceHeightRatio, 0.3f, 0.95f)) {
        out.maxFaceHeightRatio = defaults.maxFaceHeightRatio;
    }
    if (!inRange(out.minFaceHeightRatio, 0.05f, 0.5f) || out.minFaceHeightRatio >= out.maxFaceHeightRatio) {
        out.minFaceHeightRatio = defaults.minFaceHeightRatio;
    }
    if (!inRange(out.maxFaceAreaRatio, 0.1f, 0.9f)) {
        out.maxFaceAreaRatio = defaults.maxFaceAreaRatio;
    }
    if (!inRange(out.maxBrightnessJump, 0.f, 200.f)) {
        out.maxBrightnessJump = defaults.maxBrightnessJump;
    }
    return out;
}

int sanitizeScanTimeoutSec(long long seconds) {
    if (seconds < kMinScanTimeoutSec || seconds > kMaxScanTimeoutSec) {
        return kDefaultScanTimeoutSec;
    }
    return static_cast<int>(seconds);
}

ScanBudget::ScanBudget(int timeoutSec, std::int64_t startMs)
    : startMs_(startMs), limitMs_(static_cast<std::int64_t>(sanitizeScanTimeoutSec(timeoutSec)) * 1000) {}

bool ScanBudget::expired(std::int64_t nowMs) const {
    return nowMs - startMs_ >= limitMs_;
}

std::int64_t ScanBudget::remainingMs(std::int64_t nowMs) const {
    const std::int64_t left = limitMs_ - (nowMs - startMs_);
    return left > 0 ? left : 0;
}

std::int64_t scanWatchdogMs(int timeoutSec) {
    return static_cast<std::int64_t>(sanitizeScanTimeoutSec(timeoutSec)) * 1000 + kScanWatchdogGraceMs;
}

}  // namespace facelogon

