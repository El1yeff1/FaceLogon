#pragma once

#include "facelogon/core.hpp"
#include "helper/presentation.hpp"
#include "win/live_protocol.hpp"

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Collects the liveness evidence for one scan: anti-spoofing model scores,
// the head-turn challenge, the depth (planarity) check on tracked feature
// points, and screen-frame and moire cues. See LivenessConfig in core.hpp.
class LivenessProbe {
public:
    LivenessProbe(const std::wstring& modelDir, const facelogon::LivenessConfig& config, bool haveChallenge,
                  facelogon::Challenge challenge, bool debug);

    bool modelsReady() const { return haveV2_ && haveV1se_; }
    float passiveScore(const cv::Mat& frame, const cv::Mat& faceRow, float* v2, float* v1se) {
        return PassiveScore(frame, faceRow, v2, v1se);
    }
    void addFrame(const cv::Mat& frame, const cv::Mat& faceRow, std::int64_t timeMs);
    // Analyze a captured frame that the main scan skipped, using the previous face position.
    void addFacialFrame(const cv::Mat& gray, std::int64_t captureMs);
    void setFacialTime(std::int64_t captureMs) { facialCaptureMs_ = captureMs; }
    void interruptFacial(std::int64_t captureMs);

    facelogon::LivenessVerdict verdict() const;
    // True once more frames cannot change the outcome: the challenge has
    // passed or failed, or the models have seen a steady run of spoof frames.
    bool settled() const;
    void fill(facelogon::HelperResult* result) const;
    // True once, when the scan starts asking for a head movement.
    bool takePrompt();
    bool challengeStarted() const { return tracker_ != nullptr; }
    void markUncertain(const char* reason = "uncertain_face") {
        if (config_.challengeMode == 3) {
            if (evidence_.suspicion[0] == '\0') {
                evidence_.suspicion = reason;
            }
            evidence_.uncertain = true;
        }
    }
    void interruptPassive() {
        if (config_.challengeMode == 3) {
            evidence_.confidentStreak = 0;
            evidence_.passiveInterrupted = true;
        }
    }
    void requireChallenge(const char* reason = "borderline_identity") {
        if (facelogon::usesNaturalLiveness(config_)) {
            evidence_.naturalIdentityRequired = true;
            evidence_.identityBlinkBaseline = evidence_.blinks + evidence_.smiles;
            naturalPromptPending_ = true;
            return;
        }
        markUncertain(reason);
        evidence_.uncertain = true;
        StartChallenge();
    }
    void failCheck() {
        evidence_.checkFailed = true;
        evidence_.uncertain = true;
    }
    bool naturalIdentityRequested() const { return evidence_.naturalIdentityRequired; }
    bool takeNaturalPrompt() {
        const bool pending = naturalPromptPending_;
        naturalPromptPending_ = false;
        return pending;
    }
    void fillLive(facelogon::win::LivePacketHeader* packet) const;
    void resetScan();
    facelogon::Challenge challenge() const { return challenge_; }
    std::wstring summary() const;
    float lastParallax() const { return evidence_.planarity.parallax; }
    bool depthVerified() const { return evidence_.planarity.verified; }
    bool depthPlanar() const { return evidence_.planarity.planar; }
    float lastMoire() const { return evidence_.moire; }
    int screenFrameHits() const { return evidence_.screenFrameHits; }
    bool brightnessJumpDetected() const { return evidence_.brightnessJump; }

private:
    float PassiveScore(const cv::Mat& frame, const cv::Mat& faceRow, float* v2, float* v1se);
    void StartTracking(const cv::Mat& gray, const cv::Rect& face, float eyeDistance);
    void TrackAndMeasure(const cv::Mat& gray, bool measure);
    void StartChallenge();

    facelogon::LivenessConfig config_;
    bool debug_ = false;
    bool haveChallenge_ = false;
    facelogon::Challenge challenge_ = facelogon::Challenge::Left;
    std::unique_ptr<facelogon::ChallengeTracker> tracker_;

    cv::dnn::Net v2_;
    cv::dnn::Net v1se_;
    bool haveV2_ = false;
    bool haveV1se_ = false;

    facelogon::LivenessEvidence evidence_;
    std::vector<facelogon::Landmarks5> marks_;
    std::vector<float> frameLumas_;
    double moireSum_ = 0.0;
    int moireFrames_ = 0;

    bool tracking_ = false;
    cv::Mat baseGray_;
    std::vector<cv::Point2f> basePoints_;
    std::vector<cv::Point2f> lastPoints_;
    float baseEye_ = 0.f;
    float bestPeak_ = -1.f;
    float peakNoise_ = 0.f;
    std::int64_t firstFaceMs_ = -1;
    std::int64_t lastMs_ = 0;
    int frameIndex_ = 0;
    bool promptPending_ = false;
    facelogon::PassiveStep step_ = facelogon::PassiveStep::Wait;
    int invalidPoseStreak_ = 0;
    const char* challengeReason_ = "none";

    FacialAnalyzer facial_;
    facelogon::Landmarks5 facialMarks_{};
    cv::Size facialSize_;
    bool haveFacialMarks_ = false;
    std::int64_t facialCaptureMs_ = -1;
    std::int64_t lastFacialMs_ = -1;
    ContextTracker context_;
    facelogon::FacialMotionTracker facialMotion_;
    std::vector<facelogon::win::LiveTrackPoint> displayPoints_;
    float lastV2_ = 0.f;
    float lastV1se_ = 0.f;
    float lastCombined_ = 0.f;
    float periodicSum_ = 0.f;
    float alternateScore_ = -1.f;
    bool naturalPromptPending_ = false;
    bool naturalPromptSent_ = false;
};
