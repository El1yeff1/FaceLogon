#include "helper/presentation.hpp"

#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>

namespace {

struct Segment {
    float position;
    float slope;
    float low;
    float high;
};

float MedianOf(std::vector<float> values) {
    if (values.empty()) return 0.f;
    const auto mid = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), mid, values.end());
    return *mid;
}

struct Side {
    bool found = false;
    float position = 0.f;
    float slope = 0.f;
    float coverage = 0.f;
};

void Consider(Side& side, float position, float slope, float coverage) {
    if (!side.found || coverage > side.coverage) {
        side.found = true;
        side.position = position;
        side.slope = slope;
        side.coverage = coverage;
    }
}

float PatchDifference(const cv::Mat& a, const cv::Mat& b, const cv::Rect& r, float shift) {
    cv::Mat diff;
    cv::subtract(a(r), b(r), diff);
    diff -= shift;
    return static_cast<float>(cv::norm(diff, cv::NORM_L1) / static_cast<double>(r.area()));
}

float EyeDetail(const cv::Mat& image, const cv::Rect& r) {
    cv::Mat gx;
    const cv::Mat patch = image(r); const cv::Mat kernel = (cv::Mat_<float>(1, 3) << -1.f, 0.f, 1.f); cv::filter2D(patch, gx, CV_32F, kernel);
    cv::Scalar mean, deviation;
    cv::meanStdDev(image(r), mean, deviation);
    return static_cast<float>(cv::norm(gx, cv::NORM_L1) / static_cast<double>(r.area())) * 0.25f +
           static_cast<float>(deviation[0]) * 0.5f;
}

void Track(const cv::Mat& base, const cv::Mat& gray, const std::vector<cv::Point2f>& from,
           std::vector<cv::Point2f>& last, std::vector<facelogon::Point>& a,
           std::vector<facelogon::Point>& b, std::vector<int>* indices = nullptr) {
    if (from.empty()) return;
    std::vector<cv::Point2f> forward = last;
    std::vector<cv::Point2f> backward;
    std::vector<unsigned char> ok1, ok2;
    std::vector<float> err1, err2;
    const cv::TermCriteria term(cv::TermCriteria::EPS | cv::TermCriteria::COUNT, 20, 0.02);
    cv::calcOpticalFlowPyrLK(base, gray, from, forward, ok1, err1, cv::Size(21, 21), 3, term,
                             cv::OPTFLOW_USE_INITIAL_FLOW);
    cv::calcOpticalFlowPyrLK(gray, base, forward, backward, ok2, err2, cv::Size(21, 21), 3, term);
    for (std::size_t i = 0; i < from.size(); ++i) {
        if (!ok1[i] || !ok2[i] || cv::norm(backward[i] - from[i]) > 1.5) continue;
        last[i] = forward[i];
        a.push_back(facelogon::Point{from[i].x, from[i].y});
        b.push_back(facelogon::Point{forward[i].x, forward[i].y});
        if (indices != nullptr) indices->push_back(static_cast<int>(i));
    }
}

}  // namespace

bool PartialDeviceBorder(const cv::Mat& gray, const cv::Rect& face) {
    if (gray.empty() || face.width < 20 || face.height < 20) return false;
    cv::Mat blurred, edges;
    cv::GaussianBlur(gray, blurred, cv::Size(5, 5), 0);
    cv::Canny(blurred, edges, 40, 120);
    std::vector<cv::Vec4i> lines;
    cv::HoughLinesP(edges, lines, 1, CV_PI / 180.0, 30,
                    std::max(25.0, std::min(face.width, face.height) * 0.25), 18.0);
    if (lines.size() > 200) {
        std::sort(lines.begin(), lines.end(), [](const cv::Vec4i& a, const cv::Vec4i& b) {
            return std::hypot(a[2] - a[0], a[3] - a[1]) > std::hypot(b[2] - b[0], b[3] - b[1]);
        });
        lines.resize(200);
    }

    const float cx = static_cast<float>(face.x) + static_cast<float>(face.width) * 0.5f;
    const float cy = static_cast<float>(face.y) + static_cast<float>(face.height) * 0.5f;
    Side sides[4];
    for (int axis = 0; axis < 2; ++axis) {
        const bool vertical = axis == 0;
        std::vector<Segment> segments;
        for (const auto& line : lines) {
            const float x1 = static_cast<float>(line[0]);
            const float y1 = static_cast<float>(line[1]);
            const float x2 = static_cast<float>(line[2]);
            const float y2 = static_cast<float>(line[3]);
            const float dx = x2 - x1;
            const float dy = y2 - y1;
            if (vertical && std::fabs(dy) > std::fabs(dx) * 2.5f) {
                const float slope = dx / dy;
                segments.push_back({x1 + (cy - y1) * slope, slope, std::min(y1, y2), std::max(y1, y2)});
            } else if (!vertical && std::fabs(dx) > std::fabs(dy) * 2.5f) {
                const float slope = dy / dx;
                segments.push_back({y1 + (cx - x1) * slope, slope, std::min(x1, x2), std::max(x1, x2)});
            }
        }
        for (const auto& segment : segments) {
            int side = -1;
            const float p = segment.position;
            const float x = static_cast<float>(face.x), y = static_cast<float>(face.y);
            const float w = static_cast<float>(face.width), h = static_cast<float>(face.height);
            if (vertical) {
                if (p >= x - 0.65f * w && p <= x + 0.10f * w) side = 0;
                if (p >= x + 0.90f * w && p <= x + 1.65f * w) side = 1;
            } else {
                if (p >= y - 0.65f * h && p <= y + 0.10f * h) side = 2;
                if (p >= y + 0.90f * h && p <= y + 1.65f * h) side = 3;
            }
            if (side < 0) continue;
            const float begin = vertical ? y : x;
            const float length = vertical ? h : w;
            const float limit = static_cast<float>((vertical ? gray.rows : gray.cols) - 1);
            const float low = std::max(0.f, begin - 0.15f * length);
            const float high = std::min(limit, begin + 1.15f * length);
            int covered = 0;
            constexpr int samples = 32;
            for (int i = 0; i < samples; ++i) {
                const float t = low + (high - low) * (static_cast<float>(i) + 0.5f) / samples;
                for (const auto& other : segments) {
                    if (std::fabs(other.position - p) <= 8.f && std::fabs(other.slope - segment.slope) < 0.12f &&
                        t >= other.low - 8.f && t <= other.high + 8.f) {
                        ++covered;
                        break;
                    }
                }
            }
            const float coverage = static_cast<float>(covered) / samples;
            if (coverage >= 0.70f) Consider(sides[side], p, segment.slope, coverage);
        }
    }

    // Opposite long edges, including edges that leave the camera image.
    if ((sides[0].found && sides[1].found && std::fabs(sides[0].slope - sides[1].slope) < 0.20f) ||
        (sides[2].found && sides[3].found && std::fabs(sides[2].slope - sides[3].slope) < 0.20f)) {
        return true;
    }

    // One visible corner is enough to require additional liveness evidence.
    for (int v = 0; v < 2; ++v) {
        for (int h = 2; h < 4; ++h) {
            if (!sides[v].found || !sides[h].found) continue;
            const float cornerX = sides[v].position + (sides[h].position - cy) * sides[v].slope;
            const float cornerY = sides[h].position + (sides[v].position - cx) * sides[h].slope;
            if (cornerX >= 0.f && cornerY >= 0.f && cornerX < static_cast<float>(gray.cols) &&
                cornerY < static_cast<float>(gray.rows) &&
                sides[v].coverage >= 0.85f && sides[h].coverage >= 0.85f) {
                return true;
            }
        }
    }
    return false;
}

float PeriodicScreenScore(const cv::Mat& frame, const cv::Rect& face) {
    if (frame.empty() || frame.type() != CV_8UC3) return 0.f;
    const cv::Rect box = face & cv::Rect(0, 0, frame.cols, frame.rows);
    const int size = std::min(128, std::min(box.width, box.height));
    if (size < 32) return 0.f;
    const int x = box.x + (box.width - size) / 2;
    const int y = box.y + (box.height - size) / 2;
    const cv::Mat crop = frame(cv::Rect(x, y, size, size));
    std::vector<cv::Mat> channels;
    cv::split(crop, channels);
    cv::Mat gray;
    cv::cvtColor(crop, gray, cv::COLOR_BGR2GRAY);
    std::vector<cv::Mat> inputs(3);
    gray.convertTo(inputs[0], CV_32F);
    cv::Mat b, g, r;
    channels[0].convertTo(b, CV_32F);
    channels[1].convertTo(g, CV_32F);
    channels[2].convertTo(r, CV_32F);
    inputs[1] = r - g;
    inputs[2] = b - g;

    float best = 0.f;
    for (auto& input : inputs) {
        if (input.cols != 128) cv::resize(input, input, cv::Size(128, 128), 0, 0, cv::INTER_LINEAR);
        input -= cv::mean(input)[0];
        cv::Mat window;
        cv::createHanningWindow(window, input.size(), CV_32F);
        input = input.mul(window);
        cv::Mat spectrum;
        cv::dft(input, spectrum, cv::DFT_COMPLEX_OUTPUT);
        cv::Mat power(128, 128, CV_32F);
        for (int row = 0; row < 128; ++row) {
            for (int col = 0; col < 128; ++col) {
                const cv::Vec2f c = spectrum.at<cv::Vec2f>(row, col);
                power.at<float>(row, col) = c[0] * c[0] + c[1] * c[1];
            }
        }
        cv::Mat local;
        cv::Mat padded, paddedLocal;
        cv::copyMakeBorder(power, padded, 5, 5, 5, 5, cv::BORDER_WRAP);
        cv::blur(padded, paddedLocal, cv::Size(11, 11));
        local = paddedLocal(cv::Rect(5, 5, 128, 128));
        double total = 0.0, peaks = 0.0;
        for (int row = 0; row < 128; ++row) {
            for (int col = 0; col < 128; ++col) {
                const int fy = row < 64 ? row : row - 128;
                const int fx = col < 64 ? col : col - 128;
                if (fx * fx + fy * fy < 144) continue;
                const float p = power.at<float>(row, col);
                total += p;
                if (p > 18.f * local.at<float>(row, col) && p > 0.f) peaks += p;
            }
        }
        if (total > 1000.0) best = std::max(best, static_cast<float>(peaks / total));
    }
    return best;
}

facelogon::FacialSample FacialAnalyzer::analyze(const cv::Mat& gray, const facelogon::Landmarks5& marks) {
    facelogon::FacialSample sample;
    if (gray.empty()) return sample;
    cv::Point2f a(marks.p[0].x, marks.p[0].y);
    cv::Point2f b(marks.p[1].x, marks.p[1].y);
    if (b.x < a.x) std::swap(a, b);
    const float distance = static_cast<float>(cv::norm(b - a));
    if (!(distance >= 16.f)) return sample;
    const cv::Point2f u = (b - a) * (1.f / distance);
    const cv::Point2f v(-u.y, u.x);
    const cv::Point2f mid = (a + b) * 0.5f;
    const float scale = 80.f / distance;
    cv::Mat transform = (cv::Mat_<double>(2, 3) <<
        u.x * scale, u.y * scale, 100.f - (u.x * mid.x + u.y * mid.y) * scale,
        v.x * scale, v.y * scale, 80.f - (v.x * mid.x + v.y * mid.y) * scale);
    cv::Mat aligned;
    cv::warpAffine(gray, aligned, transform, cv::Size(200, 220), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    aligned.convertTo(aligned, CV_32F);
    cv::GaussianBlur(aligned, aligned, cv::Size(3, 3), 0);

    const cv::Rect left(42, 70, 37, 21);
    const cv::Rect right(122, 70, 37, 21);
    const cv::Rect nose(88, 88, 24, 40);
    const cv::Rect cheekLeft(35, 108, 30, 22);
    const cv::Rect cheekRight(135, 108, 30, 22);

    const cv::Point2f mouthMid(
        (marks.p[3].x + marks.p[4].x) * 0.5f,
        (marks.p[3].y + marks.p[4].y) * 0.5f);
    const cv::Point2f relative = mouthMid - mid;
    const int mouthX = static_cast<int>(std::lround(100.f + relative.dot(u) * scale));
    const int mouthY = static_cast<int>(std::lround(80.f + relative.dot(v) * scale));
    const cv::Rect mouth(std::clamp(mouthX - 34, 0, 132), std::clamp(mouthY - 15, 0, 190), 68, 30);

    const float reference = static_cast<float>(
        (cv::mean(aligned(nose))[0] + cv::mean(aligned(cheekLeft))[0] + cv::mean(aligned(cheekRight))[0]) / 3.0);
    if (reference < 15.f) return sample;
    aligned /= std::max(25.f, reference);

    if (baseline_.empty()) {
        baseline_ = aligned.clone();
        sample.valid = true;
        return sample;
    }

    std::vector<float> shifts;
    for (const auto& r : {nose, cheekLeft, cheekRight}) {
        shifts.push_back(static_cast<float>(cv::mean(aligned(r))[0] - cv::mean(baseline_(r))[0]));
    }
    const float shift = MedianOf(shifts);
    sample.stable = (PatchDifference(aligned, baseline_, nose, shift) +
                     PatchDifference(aligned, baseline_, cheekLeft, shift) +
                     PatchDifference(aligned, baseline_, cheekRight, shift)) / 3.f;
    sample.leftEye = PatchDifference(aligned, baseline_, left, shift);
    sample.rightEye = PatchDifference(aligned, baseline_, right, shift);
    sample.mouth = PatchDifference(aligned, baseline_, mouth, shift);
    sample.leftReduced = EyeDetail(aligned, left) < EyeDetail(baseline_, left) * 0.88f;
    sample.rightReduced = EyeDetail(aligned, right) < EyeDetail(baseline_, right) * 0.88f;
    sample.valid = true;

    const bool quiet = sample.stable < 0.08f && sample.leftEye < 0.055f &&
                       sample.rightEye < 0.055f && sample.mouth < 0.07f;
    if (quiet) {
        cv::addWeighted(baseline_, 0.90, aligned - shift, 0.10, 0.0, baseline_);
        changed_ = 0;
        unstable_ = 0;
    } else {
        ++changed_;
        unstable_ = sample.stable > 0.16f ? unstable_ + 1 : 0;
        // Adapt after a sustained change of pose or expression.
        if (unstable_ >= 2 || changed_ >= 30) {
            baseline_ = aligned.clone();
            changed_ = 0;
            unstable_ = 0;
            sample.valid = false;
        }
    }
    return sample;
}

void ContextTracker::start(const cv::Mat& gray, const cv::Rect& face) {
    base_ = gray.clone();
    faceBase_.clear();
    contextBase_.clear();
    age_ = 0;
    const cv::Rect bounds(0, 0, gray.cols, gray.rows);
    cv::Rect inner(face.x + face.width / 10, face.y + face.height / 10,
                   face.width * 8 / 10, face.height * 8 / 10);
    inner &= bounds;
    cv::Rect outer(face.x - face.width / 2, face.y - face.height / 3,
                   face.width * 2, face.height * 5 / 3);
    outer &= bounds;
    cv::Rect excluded(face.x - face.width / 12, face.y - face.height / 12,
                      face.width + face.width / 6, face.height + face.height / 6);
    excluded &= bounds;
    if (inner.area() > 0) {
        cv::Mat mask = cv::Mat::zeros(gray.size(), CV_8U);
        mask(inner).setTo(255);
        cv::goodFeaturesToTrack(gray, faceBase_, 60, 0.01, 4.0, mask, 3);
    }
    if (outer.area() > 0) {
        cv::Mat mask = cv::Mat::zeros(gray.size(), CV_8U);
        mask(outer).setTo(255);
        if (excluded.area() > 0) mask(excluded).setTo(0);
        cv::goodFeaturesToTrack(gray, contextBase_, 80, 0.01, 4.0, mask, 3);
    }
    faceLast_ = faceBase_;
    contextLast_ = contextBase_;
}

bool ContextTracker::update(const cv::Mat& gray, const cv::Rect& face, float eyeDistance) {
    if (base_.empty() || base_.size() != gray.size() || age_ > 45) {
        start(gray, face);
        return false;
    }
    ++age_;
    std::vector<facelogon::Point> fa, fb, ca, cb;
    Track(base_, gray, faceBase_, faceLast_, fa, fb);
    Track(base_, gray, contextBase_, contextLast_, ca, cb);
    if (fa.size() < 12 || ca.size() < 10) {
        if (fa.size() < 12 || age_ > 10) start(gray, face);
        return false;
    }
    std::vector<float> movements;
    for (std::size_t i = 0; i < fa.size(); ++i) {
        movements.push_back(std::hypot(fb[i].x - fa[i].x, fb[i].y - fa[i].y));
    }
    if (!(eyeDistance > 8.f) || MedianOf(movements) < eyeDistance * 0.06f) return false;
    const auto fit = facelogon::fitHomography(fa, fb);
    if (!fit.ok) return false;

    int matching = 0;
    int moving = 0;
    int sides = 0;
    const float cx = static_cast<float>(face.x) + static_cast<float>(face.width) * 0.5f;
    const float cy = static_cast<float>(face.y) + static_cast<float>(face.height) * 0.5f;
    for (std::size_t i = 0; i < ca.size(); ++i) {
        const double x = ca[i].x, y = ca[i].y;
        const double z = fit.h[6] * x + fit.h[7] * y + fit.h[8];
        if (std::fabs(z) < 1e-8) continue;
        const double px = (fit.h[0] * x + fit.h[1] * y + fit.h[2]) / z;
        const double py = (fit.h[3] * x + fit.h[4] * y + fit.h[5]) / z;
        const double moved = std::hypot(cb[i].x - ca[i].x, cb[i].y - ca[i].y);
        if (std::hypot(px - cb[i].x, py - cb[i].y) <= std::max(1.5f, eyeDistance * 0.025f) &&
            moved >= eyeDistance * 0.035f) {
            ++matching;
            if (ca[i].x < cx) sides |= 1; else sides |= 2;
            if (ca[i].y < cy) sides |= 4; else sides |= 8;
        }
        if (moved >= eyeDistance * 0.035f) ++moving;
    }
    (void)moving;
    const int sideCount = ((sides & 1) ? 1 : 0) + ((sides & 2) ? 1 : 0) +
                          ((sides & 4) ? 1 : 0) + ((sides & 8) ? 1 : 0);
    return matching >= 10 && matching * 10 >= static_cast<int>(ca.size()) * 7 && sideCount >= 3;
}
