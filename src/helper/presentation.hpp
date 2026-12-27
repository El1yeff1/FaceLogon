#pragma once

#include "facelogon/core.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <vector>

// Additional image checks for phones and printed photos.
bool PartialDeviceBorder(const cv::Mat& gray, const cv::Rect& face);
float PeriodicScreenScore(const cv::Mat& frame, const cv::Rect& face);

class FacialAnalyzer {
public:
    facelogon::FacialSample analyze(const cv::Mat& gray, const facelogon::Landmarks5& marks,
                                    std::int64_t timeMs = -1);

private:
    void setBaseline(const cv::Mat& gray, const cv::Mat& transform, const cv::Mat& aligned,
                     const cv::Rect& mouth);
    cv::Mat baseline_;
    cv::Mat baseGray_;
    cv::Mat baseTransform_;
    std::vector<cv::Point2f> basePoints_;
    cv::Rect mouth_;
    float contrastGain_ = 1.f;
    int unstable_ = 0;
    int changed_ = 0;
    int opening_ = 0;
    std::int64_t changedSince_ = -1;
};

class ContextTracker {
public:
    // True when the area around the face moves as the same flat surface.
    bool update(const cv::Mat& gray, const cv::Rect& face, float eyeDistance);

private:
    void start(const cv::Mat& gray, const cv::Rect& face);
    cv::Mat base_;
    std::vector<cv::Point2f> faceBase_;
    std::vector<cv::Point2f> contextBase_;
    std::vector<cv::Point2f> faceLast_;
    std::vector<cv::Point2f> contextLast_;
    int age_ = 0;
};
