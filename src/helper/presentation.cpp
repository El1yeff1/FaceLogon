#include "helper/presentation.hpp"

#include <opencv2/calib3d.hpp>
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

namespace {

cv::Mat Homogeneous(const cv::Mat& m) {
    cv::Mat h = cv::Mat::eye(3, 3, CV_64F);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            h.at<double>(y, x) = m.at<double>(y, x);
    return h;
}

cv::Point2f TransformPoint(const cv::Mat& m, cv::Point2f p) {
    return cv::Point2f(
        static_cast<float>(m.at<double>(0, 0) * p.x + m.at<double>(0, 1) * p.y + m.at<double>(0, 2)),
        static_cast<float>(m.at<double>(1, 0) * p.x + m.at<double>(1, 1) * p.y + m.at<double>(1, 2)));
}

float VerticalDetail(const cv::Mat& image, const cv::Rect& r) {
    cv::Mat gy;
    const cv::Mat kernel = (cv::Mat_<float>(3, 1) << -1.f, 0.f, 1.f);
    cv::filter2D(image(r), gy, CV_32F, kernel);
    return static_cast<float>(cv::norm(gy, cv::NORM_L1) / static_cast<double>(r.area()));
}

float LocalDifference(const cv::Mat& a, const cv::Mat& b, const cv::Rect& r) {
    cv::Mat diff;
    cv::subtract(a(r), b(r), diff);
    const float offset = static_cast<float>(cv::mean(diff)[0]);
    diff -= offset * 0.65f;
    return static_cast<float>(cv::norm(diff, cv::NORM_L1) / static_cast<double>(r.area()));
}

}  // namespace

void CorrectLocalLighting(cv::Mat& current, const cv::Mat& baseline, const cv::Rect& region,
                          int expandX, int expandY) {
    cv::Rect outer(region.x - expandX, region.y - expandY,
                   region.width + 2 * expandX, region.height + 2 * expandY);
    outer &= cv::Rect(0, 0, current.cols, current.rows);
    const double cx = region.x + region.width * 0.5;
    const double cy = region.y + region.height * 0.5;
    cv::Matx33d ata = cv::Matx33d::zeros();
    cv::Vec3d atb(0, 0, 0);
    std::vector<cv::Vec4d> samples;
    for (int y = outer.y; y < outer.y + outer.height; y += 2) {
        for (int x = outer.x; x < outer.x + outer.width; x += 2) {
            if (region.contains(cv::Point(x, y))) continue;
            const double b = baseline.at<float>(y, x);
            const double c = current.at<float>(y, x);
            samples.emplace_back(b, (x - cx) / 40.0, (y - cy) / 40.0, c - b);
        }
    }
    cv::Vec3d fit(0, 0, 0);
    for (int iteration = 0; iteration < 2; ++iteration) {
        ata = cv::Matx33d::zeros();
        atb = cv::Vec3d(0, 0, 0);
        for (const auto& p : samples) {
            const double residual = p[3] - (fit[0] * p[0] + fit[1] + fit[2] * p[1]);
            const double weight = iteration == 0 ? 1.0 : 1.0 / (1.0 + std::fabs(residual) / 0.04);
            const double v[3] = {p[0], 1.0, p[1]};
            for (int i = 0; i < 3; ++i) {
                atb[i] += weight * v[i] * p[3];
                for (int j = 0; j < 3; ++j) ata(i, j) += weight * v[i] * v[j];
            }
        }
        for (int i = 0; i < 3; ++i) ata(i, i) += 0.02;
        if (!cv::solve(ata, atb, fit, cv::DECOMP_SVD)) return;
    }
    if (!std::isfinite(fit[0]) || !std::isfinite(fit[1]) || !std::isfinite(fit[2]) ||
        std::fabs(fit[0]) > 0.6 || std::fabs(fit[1]) > 0.6 || std::fabs(fit[2]) > 0.6) return;
    for (int y = region.y; y < region.y + region.height; ++y) {
        for (int x = region.x; x < region.x + region.width; ++x) {
            current.at<float>(y, x) = static_cast<float>(
                (current.at<float>(y, x) - fit[1] - fit[2] * (x - cx) / 40.0) / (1.0 + fit[0]));
        }
    }
}

float AlignmentScore(const cv::Mat& gray, const cv::Mat& transform, const cv::Mat& baseline) {
    cv::Mat image;
    cv::warpAffine(gray, image, transform, baseline.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    image.convertTo(image, CV_32F);
    cv::GaussianBlur(image, image, cv::Size(5, 5), 0);
    const cv::Rect patches[] = {
        cv::Rect(70, 35, 60, 22), cv::Rect(88, 62, 24, 64),
        cv::Rect(25, 100, 30, 35), cv::Rect(145, 100, 30, 35),
        cv::Rect(75, 188, 50, 20)};
    std::vector<float> scores;
    for (const auto& r : patches) {
        cv::Scalar ma, da, mb, db;
        cv::meanStdDev(image(r), ma, da);
        cv::meanStdDev(baseline(r), mb, db);
        cv::Mat x = (image(r) - ma[0]) / std::max(8.0, da[0]);
        cv::Mat y = (baseline(r) - mb[0]) / std::max(0.06, db[0]);
        cv::Mat diff;
        cv::absdiff(x, y, diff);
        scores.push_back(static_cast<float>(cv::mean(diff)[0]));
    }
    std::sort(scores.begin(), scores.end());
    return (scores[0] + scores[1] + scores[2] + scores[3]) / 4.f;
}

void FacialAnalyzer::setBaseline(const cv::Mat& gray, const cv::Mat& transform, const cv::Mat& aligned,
                                 const cv::Rect& mouth) {
    baseGray_ = gray.clone();
    baseTransform_ = transform.clone();
    baseline_ = aligned.clone();
    mouth_ = mouth;
    changed_ = 0;
    unstable_ = 0;
    opening_ = 0;
    changedSince_ = -1;

    cv::Mat mask = cv::Mat::zeros(aligned.size(), CV_8U);
    cv::ellipse(mask, cv::Point(100, 100), cv::Size(76, 91), 0, 0, 360, cv::Scalar(255), cv::FILLED);
    cv::rectangle(mask, cv::Rect(28, 59, 145, 40), cv::Scalar(0), cv::FILLED);
    // The bridge of the nose remains stable while the eyes close.
    cv::rectangle(mask, cv::Rect(91, 59, 18, 40), cv::Scalar(255), cv::FILLED);
    cv::Rect mouthMask(mouth.x - 12, mouth.y - 15, mouth.width + 24, mouth.height + 30);
    mouthMask &= cv::Rect(0, 0, mask.cols, mask.rows);
    cv::rectangle(mask, mouthMask, cv::Scalar(0), cv::FILLED);

    cv::Mat image;
    aligned.convertTo(image, CV_8U, 127.0);
    cv::Mat enhanced;
    cv::normalize(image, enhanced, 0, 255, cv::NORM_MINMAX);
    std::vector<cv::Point2f> points;
    cv::goodFeaturesToTrack(enhanced, points, 100, 0.005, 4.0, mask, 3);
    if (points.size() < 20) {
        cv::goodFeaturesToTrack(enhanced, points, 100, 0.001, 3.0, mask, 3);
    }
    cv::Mat inverse;
    cv::invertAffineTransform(transform, inverse);
    basePoints_.clear();
    for (const auto& p : points) basePoints_.push_back(TransformPoint(inverse, p));

    cv::Scalar mean, deviation;
    cv::meanStdDev(aligned(cv::Rect(35, 40, 130, 150)), mean, deviation);
    contrastGain_ = std::clamp(0.15f / std::max(0.04f, static_cast<float>(deviation[0])), 1.0f, 1.6f);
}

facelogon::FacialSample FacialAnalyzer::analyze(const cv::Mat& gray, const facelogon::Landmarks5& marks,
                                                std::int64_t timeMs) {
    facelogon::FacialSample sample;
    if (gray.empty() || gray.type() != CV_8U) return sample;
    for (const auto& p : marks.p) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) return sample;
    }
    cv::Point2f a(marks.p[0].x, marks.p[0].y);
    cv::Point2f b(marks.p[1].x, marks.p[1].y);
    if (b.x < a.x) std::swap(a, b);
    const float distance = static_cast<float>(cv::norm(b - a));
    if (!(distance >= 12.f)) return sample;
    const cv::Point2f u = (b - a) * (1.f / distance);
    const cv::Point2f v(-u.y, u.x);
    const cv::Point2f mid = (a + b) * 0.5f;
    const float scale = 80.f / distance;
    cv::Mat landmark = (cv::Mat_<double>(2, 3) <<
        u.x * scale, u.y * scale, 100.f - (u.x * mid.x + u.y * mid.y) * scale,
        v.x * scale, v.y * scale, 80.f - (v.x * mid.x + v.y * mid.y) * scale);

    const cv::Point2f mouthMid(
        (marks.p[3].x + marks.p[4].x) * 0.5f,
        (marks.p[3].y + marks.p[4].y) * 0.5f);
    const cv::Point2f relative = mouthMid - mid;
    const int mouthX = static_cast<int>(std::lround(100.f + relative.dot(u) * scale));
    const int mouthY = static_cast<int>(std::lround(80.f + relative.dot(v) * scale));
    const cv::Rect initialMouth(std::clamp(mouthX - 39, 0, 122), std::clamp(mouthY - 19, 0, 180), 78, 40);

    cv::Mat transform = landmark.clone();
    bool tracked = false;
    if (!baseline_.empty() && baseGray_.size() == gray.size() && basePoints_.size() >= 6) {
        const cv::Mat mapping = Homogeneous(landmark).inv() * Homogeneous(baseTransform_);
        const cv::Mat prediction = mapping(cv::Rect(0, 0, 3, 2)).clone();
        std::vector<cv::Point2f> forward, backward;
        for (const auto& p : basePoints_) forward.push_back(TransformPoint(prediction, p));
        std::vector<unsigned char> ok1, ok2;
        std::vector<float> err1, err2;
        const cv::TermCriteria term(cv::TermCriteria::EPS | cv::TermCriteria::COUNT, 25, 0.02);
        cv::calcOpticalFlowPyrLK(baseGray_, gray, basePoints_, forward, ok1, err1, cv::Size(21, 21), 3, term,
                                 cv::OPTFLOW_USE_INITIAL_FLOW);
        backward = basePoints_;
        cv::calcOpticalFlowPyrLK(gray, baseGray_, forward, backward, ok2, err2, cv::Size(21, 21), 3, term,
                                 cv::OPTFLOW_USE_INITIAL_FLOW);
        std::vector<cv::Point2f> from, to;
        const float tolerance = std::max(0.8f, distance * 0.025f);
        for (std::size_t i = 0; i < basePoints_.size(); ++i) {
            if (!ok1[i] || !ok2[i]) continue;
            if (!std::isfinite(forward[i].x) || !std::isfinite(forward[i].y)) continue;
            if (cv::norm(backward[i] - basePoints_[i]) > tolerance) continue;
            from.push_back(basePoints_[i]);
            to.push_back(forward[i]);
        }
        if (from.size() >= 6) {
            cv::Mat inliers;
            const cv::Mat motion = cv::estimateAffinePartial2D(
                from, to, inliers, cv::RANSAC, std::max(1.0, static_cast<double>(distance) * 0.025), 150, 0.99);
            if (!motion.empty() && cv::countNonZero(inliers) >= 6) {
                const double s = std::hypot(motion.at<double>(0, 0), motion.at<double>(1, 0));
                if (s > 0.55 && s < 1.8) {
                    const cv::Mat combined = Homogeneous(baseTransform_) * Homogeneous(motion).inv();
                    const cv::Mat candidate = combined(cv::Rect(0, 0, 3, 2)).clone();
                    const cv::Point2f center = TransformPoint(candidate, mid);
                    if (std::isfinite(center.x) && std::isfinite(center.y) &&
                        cv::norm(center - cv::Point2f(100.f, 80.f)) < 35.f) {
                        transform = candidate;
                        tracked = true;
                    }
                }
            }
        }
    }

    float alignmentScore = 0.f;
    if (!baseline_.empty()) {
        float bestScore = AlignmentScore(gray, transform, baseline_);
        if (tracked) {
            const float landmarkScore = AlignmentScore(gray, landmark, baseline_);
            if (landmarkScore + 0.03f < bestScore) {
                transform = landmark.clone();
                bestScore = landmarkScore;
            }
        }
        if (bestScore > 0.35f) {
            for (const int step : {4, 2, 1}) {
                const cv::Mat center = transform.clone();
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        cv::Mat candidate = center.clone();
                        candidate.at<double>(0, 2) += dx * step;
                        candidate.at<double>(1, 2) += dy * step;
                        const float score = AlignmentScore(gray, candidate, baseline_);
                        if (score < bestScore) {
                            bestScore = score;
                            transform = candidate;
                        }
                    }
                }
            }
        }
        alignmentScore = bestScore;
    }

    cv::Mat aligned;
    cv::warpAffine(gray, aligned, transform, cv::Size(200, 220), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    aligned.convertTo(aligned, CV_32F);
    cv::GaussianBlur(aligned, aligned, cv::Size(5, 5), 0);

    const cv::Rect left(43, 71, 35, 19);
    const cv::Rect right(122, 71, 35, 19);
    const cv::Rect forehead(72, 35, 56, 20);
    const cv::Rect nose(90, 78, 20, 48);
    const cv::Rect chin(78, 190, 44, 18);

    const float reference = static_cast<float>(
        (cv::mean(aligned(forehead))[0] + cv::mean(aligned(nose))[0] + cv::mean(aligned(chin))[0]) / 3.0);
    if (reference < 8.f) return sample;
    aligned /= std::max(12.f, reference);

    if (baseline_.empty()) {
        setBaseline(gray, transform, aligned, initialMouth);
        sample.valid = true;
        return sample;
    }

    // Fit brightness, contrast and a gradual lighting change on stable parts of the face.
    cv::Matx<double, 4, 4> ata = cv::Matx<double, 4, 4>::zeros();
    cv::Vec<double, 4> atb(0, 0, 0, 0);
    for (const auto& r : {forehead, nose, chin}) {
        for (int y = r.y; y < r.y + r.height; y += 2) {
            for (int x = r.x; x < r.x + r.width; x += 2) {
                const double values[4] = {
                    baseline_.at<float>(y, x), 1.0, (x - 100) / 100.0, (y - 100) / 100.0};
                const double target = aligned.at<float>(y, x);
                for (int i = 0; i < 4; ++i) {
                    atb[i] += values[i] * target;
                    for (int j = 0; j < 4; ++j) ata(i, j) += values[i] * values[j];
                }
            }
        }
    }
    for (int i = 0; i < 4; ++i) ata(i, i) += 0.01;
    cv::Vec<double, 4> light;
    if (cv::solve(ata, atb, light, cv::DECOMP_SVD) && light[0] > 0.65 && light[0] < 1.5 &&
        std::fabs(light[1]) < 0.8 && std::fabs(light[2]) < 0.8 && std::fabs(light[3]) < 0.8) {
        for (int y = 0; y < aligned.rows; ++y) {
            float* row = aligned.ptr<float>(y);
            for (int x = 0; x < aligned.cols; ++x) {
                const double offset = light[1] + light[2] * (x - 100) / 100.0 + light[3] * (y - 100) / 100.0;
                row[x] = static_cast<float>((row[x] - offset) / light[0]);
            }
        }
    } else {
        const float shift = static_cast<float>(cv::mean(aligned(nose))[0] - cv::mean(baseline_(nose))[0]);
        aligned -= shift;
    }

    CorrectLocalLighting(aligned, baseline_, left, 12, 12);
    CorrectLocalLighting(aligned, baseline_, right, 12, 12);
    CorrectLocalLighting(aligned, baseline_, mouth_, 12, 12);

    std::vector<float> stableValues = {
        PatchDifference(aligned, baseline_, forehead, 0.f),
        PatchDifference(aligned, baseline_, nose, 0.f),
        PatchDifference(aligned, baseline_, chin, 0.f)};
    std::sort(stableValues.begin(), stableValues.end());
    sample.stable = (stableValues[0] + stableValues[1]) * 0.5f * contrastGain_;

    sample.leftEye = LocalDifference(aligned, baseline_, left) * contrastGain_;
    sample.rightEye = LocalDifference(aligned, baseline_, right) * contrastGain_;
    sample.mouth = LocalDifference(aligned, baseline_, mouth_) * contrastGain_;

    const cv::Rect mouthLeft(mouth_.x, mouth_.y, mouth_.width / 2, mouth_.height);
    const cv::Rect mouthRight(mouth_.x + mouth_.width / 2, mouth_.y, mouth_.width / 2, mouth_.height);
    const float ml = LocalDifference(aligned, baseline_, mouthLeft) * contrastGain_;
    const float mr = LocalDifference(aligned, baseline_, mouthRight) * contrastGain_;
    sample.mouthBalance = std::min(ml, mr) / std::max(0.001f, std::max(ml, mr));

    auto eyeChanged = [&](const cv::Rect& r, float difference) {
        const float detail = EyeDetail(aligned, r);
        const float before = EyeDetail(baseline_, r);
        const float vertical = VerticalDetail(aligned, r);
        const float verticalBefore = VerticalDetail(baseline_, r);
        return detail < before * 0.97f || vertical < verticalBefore * 0.97f ||
               difference > std::max(0.045f, sample.stable * 1.8f + 0.015f);
    };
    sample.leftReduced = eyeChanged(left, sample.leftEye);
    sample.rightReduced = eyeChanged(right, sample.rightEye);
    sample.valid = true;
    sample.detailed = true;

    if (!tracked && basePoints_.size() >= 6 && alignmentScore > 0.35f) {
        // Landmark alignment is still usable, but repeated loss starts a new reference.
        sample.trackingLost = true;
    }

    // If the scan began with closed eyes, use the subsequently opened eyes as the reference.
    const bool openedLeft = EyeDetail(aligned, left) > EyeDetail(baseline_, left) * 1.35f &&
                            sample.leftEye > 0.06f;
    const bool openedRight = EyeDetail(aligned, right) > EyeDetail(baseline_, right) * 1.35f &&
                             sample.rightEye > 0.06f;
    opening_ = openedLeft && openedRight && sample.stable < 0.10f ? opening_ + 1 : 0;
    if (opening_ >= 2) {
        setBaseline(gray, transform, aligned, mouth_);
        sample = facelogon::FacialSample{};
        sample.valid = true;
        sample.detailed = true;
        sample.reset = true;
        return sample;
    }

    const bool quiet = sample.stable < 0.08f && sample.leftEye < 0.035f &&
                       sample.rightEye < 0.035f && sample.mouth < 0.040f;
    if (quiet) {
        cv::addWeighted(baseline_, 0.94, aligned, 0.06, 0.0, baseline_);
        changed_ = 0;
        unstable_ = 0;
        changedSince_ = -1;
    } else {
        ++changed_;
        if (changedSince_ < 0) changedSince_ = timeMs;
        unstable_ = (sample.stable > 0.18f || sample.trackingLost) ? unstable_ + 1 : 0;
        const bool expired = timeMs >= 0 && changedSince_ >= 0
                                 ? timeMs - changedSince_ >= 3500
                                 : changed_ >= 70;
        if (unstable_ >= 3 || expired) {
            setBaseline(gray, transform, aligned, tracked ? mouth_ : initialMouth);
            sample = facelogon::FacialSample{};
            sample.valid = true;
            sample.detailed = true;
            sample.reset = true;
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
