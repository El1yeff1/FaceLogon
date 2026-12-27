#include "helper/liveness_probe.hpp"

#include "win/system.hpp"

#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <future>

namespace {

constexpr wchar_t kV2Name[] = L"minifasnet_v2.onnx";
constexpr wchar_t kV1seName[] = L"minifasnet_v1se.onnx";
constexpr std::size_t kMotionWindow = 45;

bool LoadNet(const std::wstring& path, cv::dnn::Net* net) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    try {
        *net = cv::dnn::readNetFromONNX(facelogon::win::WideToUtf8(path));
        net->setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
        net->setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
        return !net->empty();
    } catch (const cv::Exception&) {
        return false;
    }
}

cv::Rect FaceRect(const cv::Mat& face) {
    return cv::Rect(static_cast<int>(face.at<float>(0, 0)), static_cast<int>(face.at<float>(0, 1)),
                    static_cast<int>(face.at<float>(0, 2)), static_cast<int>(face.at<float>(0, 3)));
}

facelogon::Landmarks5 LandmarksFromRow(const cv::Mat& face) {
    facelogon::Landmarks5 marks;
    for (int i = 0; i < 5; ++i) {
        marks.p[i].x = face.at<float>(0, 4 + i * 2);
        marks.p[i].y = face.at<float>(0, 5 + i * 2);
    }
    return marks;
}

// The crop the anti-spoofing models were trained on: the detector box
// scaled around its center, shifted to stay inside the frame.
cv::Rect ScaledBox(int frameW, int frameH, const cv::Mat& face, float scale) {
    const float x = face.at<float>(0, 0);
    const float y = face.at<float>(0, 1);
    const float w = face.at<float>(0, 2);
    const float h = face.at<float>(0, 3);
    if (!(w > 1.f) || !(h > 1.f)) {
        return cv::Rect();
    }
    scale = std::min(scale, std::min((frameH - 1) / h, (frameW - 1) / w));
    const float newW = w * scale;
    const float newH = h * scale;
    const float cx = x + w / 2.f;
    const float cy = y + h / 2.f;
    float left = cx - newW / 2.f;
    float top = cy - newH / 2.f;
    float right = cx + newW / 2.f;
    float bottom = cy + newH / 2.f;
    if (left < 0.f) {
        right -= left;
        left = 0.f;
    }
    if (top < 0.f) {
        bottom -= top;
        top = 0.f;
    }
    if (right > frameW - 1) {
        left -= right - frameW + 1;
        right = static_cast<float>(frameW - 1);
    }
    if (bottom > frameH - 1) {
        top -= bottom - frameH + 1;
        bottom = static_cast<float>(frameH - 1);
    }
    cv::Rect box(static_cast<int>(left), static_cast<int>(top), static_cast<int>(right) - static_cast<int>(left) + 1,
                 static_cast<int>(bottom) - static_cast<int>(top) + 1);
    return box & cv::Rect(0, 0, frameW, frameH);
}

cv::Mat Crop80(const cv::Mat& frame, const cv::Mat& face, float scale) {
    const cv::Rect box = ScaledBox(frame.cols, frame.rows, face, scale);
    if (box.width < 16 || box.height < 16) {
        return cv::Mat();
    }
    cv::Mat crop;
    cv::resize(frame(box), crop, cv::Size(80, 80));
    return crop;
}

// Live-class probability from a 3-class output. Class 1 is a live face and
// the other two are spoof types. The V2 export returns logits and the V1SE
// export already ends in a softmax.
float LiveProbability(cv::Mat out, bool logits) {
    if (out.total() != 3) {
        return 0.f;
    }
    out = out.reshape(1, 1);
    if (out.type() != CV_32F) {
        out.convertTo(out, CV_32F);
    }
    double p[3] = {out.at<float>(0, 0), out.at<float>(0, 1), out.at<float>(0, 2)};
    if (logits) {
        const double top = std::max(p[0], std::max(p[1], p[2]));
        double sum = 0.0;
        for (double& v : p) {
            v = std::exp(v - top);
            sum += v;
        }
        for (double& v : p) {
            v /= sum;
        }
    }
    const double live = p[1];
    return std::isfinite(live) ? static_cast<float>(std::clamp(live, 0.0, 1.0)) : 0.f;
}

// A four-sided outline closely around the face: the edge of a phone, a
// tablet or a printed sheet held up to the camera.
bool ScreenFrameAround(const cv::Mat& gray, const cv::Rect& face) {
    if (face.area() <= 0) {
        return false;
    }
    cv::Mat blurred;
    cv::GaussianBlur(gray, blurred, cv::Size(5, 5), 0);
    cv::Mat edges;
    cv::Canny(blurred, edges, 50, 150);
    cv::dilate(edges, edges, cv::Mat(), cv::Point(-1, -1), 1);
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(edges, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);
    const double faceArea = static_cast<double>(face.area());
    const double frameArea = static_cast<double>(gray.cols) * gray.rows;
    const cv::Point2f corners[4] = {
        cv::Point2f(static_cast<float>(face.x), static_cast<float>(face.y)),
        cv::Point2f(static_cast<float>(face.x + face.width), static_cast<float>(face.y)),
        cv::Point2f(static_cast<float>(face.x), static_cast<float>(face.y + face.height)),
        cv::Point2f(static_cast<float>(face.x + face.width), static_cast<float>(face.y + face.height)),
    };
    for (const auto& contour : contours) {
        if (contour.size() < 4) {
            continue;
        }
        std::vector<cv::Point> quad;
        cv::approxPolyDP(contour, quad, 0.03 * cv::arcLength(contour, true), true);
        if (quad.size() != 4 || !cv::isContourConvex(quad)) {
            continue;
        }
        const double area = std::fabs(cv::contourArea(quad));
        if (area < faceArea * 1.3 || area > faceArea * 8.0 || area > frameArea * 0.85) {
            continue;
        }
        bool encloses = true;
        for (const auto& corner : corners) {
            if (cv::pointPolygonTest(quad, corner, false) < 0) {
                encloses = false;
                break;
            }
        }
        if (encloses) {
            return true;
        }
    }
    return false;
}

// Share of spectral energy in the top half of the frequency range of the
// face crop. Screens add fine moire patterns; sensor noise in low light does
// too, which is why this is only a hint unless a limit is set.
float HighFrequencyShare(const cv::Mat& gray, const cv::Rect& face) {
    const cv::Rect box = face & cv::Rect(0, 0, gray.cols, gray.rows);
    if (box.width < 32 || box.height < 32) {
        return 0.f;
    }
    cv::Mat patch;
    cv::resize(gray(box), patch, cv::Size(128, 128));
    patch.convertTo(patch, CV_32F);
    cv::Mat window;
    cv::createHanningWindow(window, patch.size(), CV_32F);
    patch = patch.mul(window);
    cv::Mat spectrum;
    cv::dft(patch, spectrum, cv::DFT_COMPLEX_OUTPUT);
    double high = 0.0;
    double total = 0.0;
    for (int y = 0; y < 128; ++y) {
        const int fy = y < 64 ? y : y - 128;
        for (int x = 0; x < 128; ++x) {
            const int fx = x < 64 ? x : x - 128;
            const double r = std::sqrt(static_cast<double>(fx * fx + fy * fy)) / 64.0;
            if (r < 0.05) {
                continue;
            }
            const cv::Vec2f c = spectrum.at<cv::Vec2f>(y, x);
            const double energy = static_cast<double>(c[0]) * c[0] + static_cast<double>(c[1]) * c[1];
            total += energy;
            if (r >= 0.5) {
                high += energy;
            }
        }
    }
    return total > 0.0 ? static_cast<float>(high / total) : 0.f;
}

const char* StateName(facelogon::ChallengeState state) {
    switch (state) {
        case facelogon::ChallengeState::Baseline:
            return "baseline";
        case facelogon::ChallengeState::Turning:
            return "turning";
        case facelogon::ChallengeState::Returning:
            return "returning";
        case facelogon::ChallengeState::Passed:
            return "passed";
        case facelogon::ChallengeState::Failed:
            return "failed";
    }
    return "";
}

}  // namespace

LivenessProbe::LivenessProbe(const std::wstring& modelDir, const facelogon::LivenessConfig& config, bool haveChallenge,
                             facelogon::Challenge challenge, bool debug)
    : config_(config), debug_(debug), haveChallenge_(haveChallenge), challenge_(challenge) {
    // Both models load, and run once on a blank crop, at the same time.
    // The first run of a network is much slower than the rest.
    auto load = [](const std::wstring& path, cv::dnn::Net* net, bool nhwc) {
        if (!LoadNet(path, net)) {
            return false;
        }
        try {
            if (nhwc) {
                const int sizes[4] = {1, 80, 80, 3};
                net->setInput(cv::Mat(4, sizes, CV_32F, cv::Scalar(0)));
            } else {
                net->setInput(cv::dnn::blobFromImage(cv::Mat(80, 80, CV_8UC3, cv::Scalar(0, 0, 0))));
            }
            net->forward();
        } catch (const cv::Exception&) {
            return false;
        }
        return true;
    };
    auto v1se = std::async(std::launch::async, load, modelDir + L"\\" + kV1seName, &v1se_, true);
    haveV2_ = load(modelDir + L"\\" + kV2Name, &v2_, false);
    haveV1se_ = v1se.get();
    if (haveChallenge_ && config_.challengeMode == 2) {
        StartChallenge();
    }
}

void LivenessProbe::StartChallenge() {
    if (tracker_ || !haveChallenge_) {
        return;
    }
    tracker_ = std::make_unique<facelogon::ChallengeTracker>(challenge_, config_);
    evidence_.challengeUsed = true;
    promptPending_ = true;
    // Depth is measured again around the head movement.
    tracking_ = false;
    displayPoints_.clear();
    bestPeak_ = -1.f;
    if (config_.challengeMode == 3) {
        const char* reason = facelogon::adaptiveSuspicionReason(evidence_, config_);
        challengeReason_ = reason[0] != '\0' ? reason : "passive_timeout";
        wchar_t line[256];
        swprintf_s(line, L"challenge started reason=%hs frames=%d weak_frames=%d low_frames=%d",
                   challengeReason_, evidence_.frames, evidence_.weakModelFrames, evidence_.passive.lowFrames);
        facelogon::win::LogLine(L"helper", line);
        evidence_.planarity = facelogon::PlanarityResult{};
        evidence_.depthHits = 0;
        evidence_.uncertain = true;
    }
}

bool LivenessProbe::takePrompt() {
    const bool pending = promptPending_;
    promptPending_ = false;
    return pending;
}

float LivenessProbe::PassiveScore(const cv::Mat& frame, const cv::Mat& faceRow, float* v2, float* v1se) {
    *v2 = 0.f;
    *v1se = 0.f;
    if (haveV2_) {
        const cv::Mat crop = Crop80(frame, faceRow, 2.7f);
        if (!crop.empty()) {
            // NCHW, BGR, 0..255.
            cv::Mat blob = cv::dnn::blobFromImage(crop, 1.0, cv::Size(80, 80), cv::Scalar(), false, false);
            v2_.setInput(blob);
            *v2 = LiveProbability(v2_.forward(), true);
        }
    }
    if (haveV1se_) {
        const cv::Mat crop = Crop80(frame, faceRow, 4.0f);
        if (!crop.empty()) {
            // This export takes NHWC, BGR, 0..255.
            cv::Mat asFloat;
            crop.convertTo(asFloat, CV_32F);
            const int sizes[4] = {1, 80, 80, 3};
            cv::Mat blob(4, sizes, CV_32F, asFloat.ptr<float>());
            v1se_.setInput(blob.clone());
            *v1se = LiveProbability(v1se_.forward(), false);
        }
    }
    if (!modelsReady()) {
        return 0.f;
    }
    // Both anti-spoofing models must independently exceed minModelScore.
    return facelogon::combineAntispoofScores(*v2, *v1se, config_);
}

void LivenessProbe::StartTracking(const cv::Mat& gray, const cv::Rect& face, float eyeDistance) {
    cv::Rect inner = face;
    inner.x += face.width * 15 / 100;
    inner.y += face.height * 10 / 100;
    inner.width = face.width * 70 / 100;
    inner.height = face.height * 85 / 100;
    inner &= cv::Rect(0, 0, gray.cols, gray.rows);
    basePoints_.clear();
    displayPoints_.clear();
    if (inner.width < 16 || inner.height < 16) {
        tracking_ = false;
        return;
    }
    cv::Mat mask = cv::Mat::zeros(gray.size(), CV_8U);
    mask(inner).setTo(255);
    cv::goodFeaturesToTrack(gray, basePoints_, 150, 0.002, 3.0, mask, 3);
    if (basePoints_.size() < 8) {
        basePoints_.clear();
        tracking_ = false;
        return;
    }
    cv::cornerSubPix(gray, basePoints_, cv::Size(5, 5), cv::Size(-1, -1),
                     cv::TermCriteria(cv::TermCriteria::EPS | cv::TermCriteria::COUNT, 20, 0.03));
    baseGray_ = gray.clone();
    lastPoints_ = basePoints_;
    baseEye_ = eyeDistance;
    tracking_ = true;
    for (const auto& p : basePoints_) {
        if (displayPoints_.size() >= facelogon::win::kLiveMaxPoints) break;
        const float x = p.x / static_cast<float>(gray.cols);
        const float y = p.y / static_cast<float>(gray.rows);
        displayPoints_.push_back(facelogon::win::LiveTrackPoint{x, y, x, y});
    }
}

void LivenessProbe::TrackAndMeasure(const cv::Mat& gray, bool measure) {
    if (!tracking_ || basePoints_.empty()) {
        return;
    }
    // Track straight from the base frame so errors do not add up from
    // frame to frame. The last positions are only the starting guess.
    std::vector<cv::Point2f> forward = lastPoints_;
    std::vector<unsigned char> okForward;
    std::vector<float> err;
    const cv::TermCriteria term(cv::TermCriteria::EPS | cv::TermCriteria::COUNT, 20, 0.02);
    cv::calcOpticalFlowPyrLK(baseGray_, gray, basePoints_, forward, okForward, err, cv::Size(21, 21), 3, term,
                             cv::OPTFLOW_USE_INITIAL_FLOW);
    std::vector<cv::Point2f> backward;
    std::vector<unsigned char> okBackward;
    cv::calcOpticalFlowPyrLK(gray, baseGray_, forward, backward, okBackward, err, cv::Size(21, 21), 3, term);
    std::vector<facelogon::Point> from;
    std::vector<facelogon::Point> to;
    std::vector<float> fb;
    displayPoints_.clear();
    for (std::size_t i = 0; i < basePoints_.size(); ++i) {
        if (!okForward[i] || !okBackward[i]) {
            continue;
        }
        const float e = static_cast<float>(cv::norm(backward[i] - basePoints_[i]));
        if (e > 1.5f) {
            continue;
        }
        lastPoints_[i] = forward[i];
        if (displayPoints_.size() < facelogon::win::kLiveMaxPoints) {
            displayPoints_.push_back(facelogon::win::LiveTrackPoint{
                forward[i].x / static_cast<float>(gray.cols),
                forward[i].y / static_cast<float>(gray.rows),
                basePoints_[i].x / static_cast<float>(gray.cols),
                basePoints_[i].y / static_cast<float>(gray.rows)});
        }
        from.push_back(facelogon::Point{basePoints_[i].x, basePoints_[i].y});
        to.push_back(facelogon::Point{forward[i].x, forward[i].y});
        fb.push_back(e);
    }
    if (static_cast<int>(from.size()) < std::max(8, config_.minTrackPoints)) {
        // Too many points lost; start again from this frame.
        tracking_ = false;
        displayPoints_.clear();
        return;
    }
    if (!measure) {
        return;
    }
    float noise = 0.f;
    if (!fb.empty()) {
        std::nth_element(fb.begin(), fb.begin() + static_cast<std::ptrdiff_t>(fb.size() / 2), fb.end());
        // Forward-backward error covers two tracking passes.
        noise = fb[fb.size() / 2] * 0.5f;
    }
    const auto measured = facelogon::evaluatePlanarity(from, to, noise, baseEye_, config_);
    if (!measured.verified) {
        return;
    }
    const bool solid = !measured.planar;
    if (!solid) {
        ++evidence_.planarHits;
    }
    const bool haveSolid = evidence_.planarity.verified && !evidence_.planarity.planar;
    if (solid) {
        ++evidence_.depthHits;
    }
    // Keep a 3D result once one is seen, otherwise the strongest one so far.
    if ((solid && (!haveSolid || measured.parallax > evidence_.planarity.parallax)) ||
        (!haveSolid && (!evidence_.planarity.verified || measured.parallax > evidence_.planarity.parallax))) {
        evidence_.planarity = measured;
        peakNoise_ = noise;
    }
}

void LivenessProbe::addFrame(const cv::Mat& frame, const cv::Mat& faceRow, std::int64_t timeMs) {
    ++evidence_.frames;
    ++frameIndex_;
    if (firstFaceMs_ < 0) {
        firstFaceMs_ = timeMs;
    }
    lastMs_ = timeMs;
    const auto faceSize = facelogon::evaluateFaceSize(
        faceRow.at<float>(0, 0), faceRow.at<float>(0, 1),
        faceRow.at<float>(0, 2), faceRow.at<float>(0, 3),
        static_cast<float>(frame.cols), static_cast<float>(frame.rows), config_);
    if (faceSize.tooClose) {
        ++evidence_.tooCloseHits;
    }
    if (faceSize.tooFar) {
        ++evidence_.tooFarHits;
    }

    float v2 = 0.f;
    float v1se = 0.f;
    const float real = PassiveScore(frame, faceRow, &v2, &v1se);
    if (modelsReady()) {
        evidence_.passive.add(real, config_);
    }
    lastV2_ = v2;
    lastV1se_ = v1se;
    lastCombined_ = real;
    evidence_.elapsedMs = timeMs - firstFaceMs_;
    if (config_.challengeMode == 3) {
        facelogon::recordAdaptiveScores(evidence_, config_, modelsReady(), v2, v1se);
        // A face near the image edge is already checked by the proximity test.
        if (!facelogon::headPose(LandmarksFromRow(faceRow)).valid) {
            interruptPassive();
            if (++invalidPoseStreak_ >= 3) {
                markUncertain("invalid_pose");
            }
        } else {
            invalidPoseStreak_ = 0;
        }
    }

    // Tracking and the edge search work on a copy at most 640 wide; the
    // depth numbers are relative to the eye distance, so scale drops out.
    cv::Mat gray;
    cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
    if (frameLumas_.size() < 60) {
        frameLumas_.push_back(static_cast<float>(cv::mean(gray)[0]));
        const auto jump = facelogon::evaluateBrightnessJump(frameLumas_, config_.maxBrightnessJump);
        if (jump.jumpDetected) {
            evidence_.brightnessJump = true;
        }
    }
    float shrink = 1.f;
    if (gray.cols > 640) {
        shrink = 640.f / static_cast<float>(gray.cols);
        cv::resize(gray, gray, cv::Size(), shrink, shrink, cv::INTER_AREA);
    }
    cv::Rect face = FaceRect(faceRow);
    face = cv::Rect(static_cast<int>(face.x * shrink), static_cast<int>(face.y * shrink),
                    static_cast<int>(face.width * shrink), static_cast<int>(face.height * shrink));
    // The edge search is the slowest cue, so it runs on every other frame.
    bool screen = false;
    if (config_.rejectScreenFrame && (frameIndex_ % 2) == 1) {
        screen = ScreenFrameAround(gray, face);
        ++evidence_.screenChecks;
        if (screen) {
            ++evidence_.screenFrameHits;
        }
    }
    float moire = 0.f;
    if (config_.moireLimit > 0.f || debug_) {
        moire = HighFrequencyShare(gray, face);
        moireSum_ += moire;
        ++moireFrames_;
        evidence_.moire = static_cast<float>(moireSum_ / moireFrames_);
        if (config_.moireLimit > 0.f) {
            ++evidence_.moireChecks;
        }
    }

    const auto marks = LandmarksFromRow(faceRow);
    if (config_.naturalLiveness && config_.challengeMode > 0) {
        if (faceSize.heightRatio >= 0.45f || faceSize.areaRatio >= 0.25f) {
            ++evidence_.nearHits;
        }
        const std::int64_t facialTime = facialCaptureMs_ >= 0 ? facialCaptureMs_ : timeMs;
        facialCaptureMs_ = -1;
        facelogon::Landmarks5 scaled = marks;
        for (auto& p : scaled.p) {
            p.x *= shrink;
            p.y *= shrink;
        }
        const auto facial = facial_.analyze(gray, scaled, facialTime);
        facialMotion_.add(facial, facialTime);
        facialMarks_ = scaled;
        facialSize_ = gray.size();
        haveFacialMarks_ = true;
        lastFacialMs_ = facialTime;
        evidence_.blinks = facialMotion_.blinks();
        evidence_.smiles = facialMotion_.smiles();
        evidence_.eyesClosed = facialMotion_.eyesClosed();

        if ((frameIndex_ % 2) == 1) {
            if (config_.rejectScreenFrame) {
                ++evidence_.partialBorderChecks;
                if (PartialDeviceBorder(gray, face)) {
                    ++evidence_.partialBorderHits;
                }
            }
            const float periodic = PeriodicScreenScore(frame, FaceRect(faceRow));
            periodicSum_ += periodic;
            ++evidence_.periodicChecks;
            if (periodic >= 0.20f) {
                ++evidence_.periodicHits;
            }
        }
        const float eyeDistance = facelogon::headPose(marks).eyeDistance * shrink;
        if (context_.update(gray, face, eyeDistance)) {
            ++evidence_.rigidContextHits;
        }

        // A second crop checks the face itself when a close phone hides its edges.
        if (modelsReady() && (frameIndex_ % 3) == 1) {
            const cv::Mat crop = Crop80(frame, faceRow, 1.5f);
            if (crop.empty()) {
                evidence_.checkFailed = true;
            } else {
                cv::Mat blob = cv::dnn::blobFromImage(crop, 1.0, cv::Size(80, 80));
                v2_.setInput(blob);
                alternateScore_ = LiveProbability(v2_.forward(), true);
                ++evidence_.alternateChecks;
                if (alternateScore_ < 0.50f) {
                    ++evidence_.alternateLow;
                    ++evidence_.alternateStreak;
                } else {
                    evidence_.alternateStreak = 0;
                }
            }
        }
    }
    marks_.push_back(marks);
    if (marks_.size() > kMotionWindow) {
        marks_.erase(marks_.begin());
    }
    evidence_.motion = facelogon::evaluateMotion(marks_, config_);
    const float eye = facelogon::headPose(marks).eyeDistance * shrink;

    float progress = 0.f;
    if (!tracker_) {
        // Passive phase: depth from the small natural movements of the head.
        if (!tracking_) {
            StartTracking(gray, face, eye);
        } else {
            TrackAndMeasure(gray, true);
        }
        if (config_.challengeMode == 3 && facelogon::adaptiveSuspicious(evidence_, config_)) {
            markUncertain(facelogon::adaptiveSuspicionReason(evidence_, config_));
        }
        step_ = facelogon::passiveStep(evidence_, config_, timeMs - firstFaceMs_);
        if (step_ == facelogon::PassiveStep::NeedChallenge) {
            StartChallenge();
        }
        if (facelogon::usesNaturalLiveness(config_) && step_ == facelogon::PassiveStep::Wait &&
            timeMs - firstFaceMs_ >= 1200 && !naturalPromptSent_) {
            naturalPromptSent_ = true;
            naturalPromptPending_ = true;
        }
    }
    if (tracker_) {
        const bool wasReady = tracker_->baselineReady();
        const auto before = tracker_->state();
        const bool peak = tracker_->add(marks, timeMs);
        if (!wasReady && tracker_->baselineReady()) {
            StartTracking(gray, face, eye);
        } else if (before == facelogon::ChallengeState::Turning || before == facelogon::ChallengeState::Returning) {
            if (!tracking_) {
                StartTracking(gray, face, eye);
            } else {
                TrackAndMeasure(gray, peak && tracker_->peak() > bestPeak_);
                if (peak) {
                    bestPeak_ = std::max(bestPeak_, tracker_->peak());
                }
            }
        }
        evidence_.challengePassed = tracker_->passed();
        progress = tracker_->progress(facelogon::headPose(marks));
    }

    if (debug_) {
        wchar_t line[256];
        swprintf_s(line, L"frame t=%lld real=%.3f v2=%.3f v1se=%.3f state=%hs move=%.3f screen=%d depth_hits=%d",
                   static_cast<long long>(timeMs), real, v2, v1se, tracker_ ? StateName(tracker_->state()) : "passive",
                   progress, screen ? 1 : 0, evidence_.depthHits);
        facelogon::win::LogLine(L"helper", line);
    }
}

void LivenessProbe::addFacialFrame(const cv::Mat& gray, std::int64_t captureMs) {
    if (!config_.naturalLiveness || config_.challengeMode <= 0 || !haveFacialMarks_ ||
        gray.empty() || gray.size() != facialSize_ || captureMs <= lastFacialMs_ ||
        captureMs - lastFacialMs_ > 500) {
        return;
    }
    const auto facial = facial_.analyze(gray, facialMarks_, captureMs);
    facialMotion_.add(facial, captureMs);
    lastFacialMs_ = captureMs;
    evidence_.blinks = facialMotion_.blinks();
    evidence_.smiles = facialMotion_.smiles();
    evidence_.eyesClosed = facialMotion_.eyesClosed();
}

void LivenessProbe::interruptFacial(std::int64_t captureMs) {
    facialMotion_.add(facelogon::FacialSample{}, captureMs);
    evidence_.eyesClosed = facialMotion_.eyesClosed();
    haveFacialMarks_ = false;
    lastFacialMs_ = captureMs;
}

facelogon::LivenessVerdict LivenessProbe::verdict() const {
    return facelogon::decideLiveness(evidence_, config_);
}

bool LivenessProbe::settled() const {
    if (config_.challengeMode == 3 && evidence_.checkFailed) {
        return true;
    }
    if (facelogon::presentationAttack(evidence_, config_)[0] != '\0') {
        return true;
    }
    if (evidence_.passive.spoofed(config_)) {
        return true;
    }
    if (!tracker_) {
        return step_ == facelogon::PassiveStep::Fail;
    }
    return tracker_->state() == facelogon::ChallengeState::Passed || tracker_->state() == facelogon::ChallengeState::Failed;
}

void LivenessProbe::fill(facelogon::HelperResult* result) const {
    const auto v = verdict();
    result->liveness = v.passed;
    result->passive = v.passive && !v.spoof;
    result->motion = evidence_.motion.passed;
    result->challenge = v.challenge;
    result->depth = v.depth;
    result->screen = v.screen;
    result->realScore = evidence_.passive.meanScore();
    result->turn = tracker_ ? tracker_->peak() : evidence_.motion.turn;
    result->parallax = evidence_.planarity.parallax;
    result->challengeAsked = tracker_ ? facelogon::challengeName(challenge_) : "";
    result->naturalProof = facelogon::usesNaturalLiveness(config_) && v.passed
                               ? facelogon::naturalProof(evidence_, config_) : "";
    result->naturalIdentity = evidence_.naturalIdentityRequired && v.passed;
}

std::wstring LivenessProbe::summary() const {
    const auto v = verdict();
    const auto& p = evidence_.passive;
    const auto& d = evidence_.planarity;
    wchar_t line[1024];
    swprintf_s(line,
               L"liveness %ls reason=%hs | models v2=%d v1se=%d real mean=%.3f min=%.3f best_streak=%d spoof_streak=%d "
               L"frames=%d | challenge=%hs state=%hs reason=%hs peak=%.3f | depth verified=%d planar=%d points=%d "
               L"parallax=%.4f noise_ratio=%.2f noise_px=%.2f hits=%d | path=%hs | screen_hits=%d/%d moire=%.3f | landmarks turn=%.3f "
               L"nonrigid=%.3f | challenge_trigger=%hs weak_frames=%d low_frames=%d close=%d far=%d flash=%d",
               v.passed ? L"pass" : L"fail", v.reason, haveV2_ ? 1 : 0, haveV1se_ ? 1 : 0, p.meanScore(),
               p.frames > 0 ? p.minScore : 0.f, p.bestRealStreak, p.spoofStreak, evidence_.frames,
               haveChallenge_ ? facelogon::challengeName(challenge_) : "none",
               tracker_ ? StateName(tracker_->state()) : "none", tracker_ ? tracker_->failure() : "",
               tracker_ ? tracker_->peak() : 0.f, d.verified ? 1 : 0, d.planar ? 1 : 0, d.points, d.parallax,
               d.noiseRatio, peakNoise_, evidence_.depthHits, tracker_ ? "challenge" : "passive", evidence_.screenFrameHits, evidence_.frames, evidence_.moire,
               evidence_.motion.turn, evidence_.motion.nonRigid, challengeReason_, evidence_.weakModelFrames,
               p.lowFrames, evidence_.tooCloseHits, evidence_.tooFarHits, evidence_.brightnessJump ? 1 : 0);
    wchar_t extra[384];
    swprintf_s(extra,
               L" | natural=%hs blinks=%d smiles=%d near=%d partial_borders=%d periodic=%d/%.3f rigid=%d alternate=%d/%d",
               facelogon::naturalProof(evidence_, config_), evidence_.blinks, evidence_.smiles,
               evidence_.nearHits, evidence_.partialBorderHits, evidence_.periodicHits,
               evidence_.periodicChecks > 0 ? periodicSum_ / static_cast<float>(evidence_.periodicChecks) : 0.f,
               evidence_.rigidContextHits, evidence_.alternateLow, evidence_.alternateChecks);
    return std::wstring(line) + extra;
}

void LivenessProbe::fillLive(facelogon::win::LivePacketHeader* packet) const {
    using namespace facelogon::win;
    const auto v = verdict();
    packet->pointCount = static_cast<std::uint32_t>(
        std::min<std::size_t>(displayPoints_.size(), kLiveMaxPoints));
    for (std::uint32_t i = 0; i < packet->pointCount; ++i) {
        packet->points[i] = displayPoints_[i];
    }
    packet->scanFrames = static_cast<std::uint32_t>(evidence_.frames);
    packet->depthHits = static_cast<std::uint32_t>(evidence_.depthHits);
    packet->planarHits = static_cast<std::uint32_t>(evidence_.planarHits);
    packet->periodicScore = evidence_.periodicChecks > 0
                                ? periodicSum_ / static_cast<float>(evidence_.periodicChecks) : 0.f;
    packet->alternateScore = alternateScore_;
    packet->livenessV2 = lastV2_;
    packet->livenessV1se = lastV1se_;
    packet->livenessCombined = lastCombined_;
    if (v.passed) packet->flags |= kLiveFlagVerified;
    if (settled() && !v.passed) packet->flags |= kLiveFlagRejected;
    if (evidence_.blinks > 0) packet->flags |= kLiveFlagBlink;
    if (evidence_.smiles > 0) packet->flags |= kLiveFlagSmile;
    if (evidence_.partialBorderHits >= 2) packet->flags |= kLiveFlagPartialBorder;
    if (evidence_.periodicHits >= 3) packet->flags |= kLiveFlagPeriodic | kLiveFlagScreenFrame;
    if (evidence_.rigidContextHits >= 3) packet->flags |= kLiveFlagRigidContext;
    if (v.passive && !v.spoof) packet->flags |= kLiveFlagAntiSpoofPass;
    const char* state = v.passed ? facelogon::naturalProof(evidence_, config_) : v.reason;
    if (v.passed && state[0] == '\0') state = "verified";
    std::snprintf(packet->verification, sizeof(packet->verification), "%s", state);
}

void LivenessProbe::resetScan() {
    evidence_ = facelogon::LivenessEvidence{};
    tracker_.reset();
    marks_.clear();
    frameLumas_.clear();
    moireSum_ = 0.0;
    moireFrames_ = 0;
    tracking_ = false;
    baseGray_.release();
    basePoints_.clear();
    lastPoints_.clear();
    displayPoints_.clear();
    bestPeak_ = -1.f;
    peakNoise_ = 0.f;
    firstFaceMs_ = -1;
    lastMs_ = 0;
    frameIndex_ = 0;
    promptPending_ = false;
    step_ = facelogon::PassiveStep::Wait;
    invalidPoseStreak_ = 0;
    challengeReason_ = "none";
    facial_ = FacialAnalyzer{};
    context_ = ContextTracker{};
    facialMotion_ = facelogon::FacialMotionTracker{};
    haveFacialMarks_ = false;
    facialCaptureMs_ = -1;
    lastFacialMs_ = -1;
    periodicSum_ = 0.f;
    alternateScore_ = -1.f;
    naturalPromptPending_ = false;
    naturalPromptSent_ = false;
}
