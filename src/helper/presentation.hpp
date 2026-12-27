#pragma once

#include "facelogon/core.hpp"

#include <opencv2/core.hpp>

#include <vector>

// Additional image checks for phones and printed photos.
bool PartialDeviceBorder(const cv::Mat& gray, const cv::Rect& face);
float PeriodicScreenScore(const cv::Mat& frame, const cv::Rect& face);

class FacialAnalyzer {
public:
    facelogon::FacialSample analyze(const cv::Mat& gray, const facelogon::Landmarks5& marks);

private:
    cv::Mat baseline_;
    int unstable_ = 0;
    int changed_ = 0;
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
