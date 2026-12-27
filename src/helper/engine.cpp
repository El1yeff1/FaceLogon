#include "helper/engine.hpp"

#include "facelogon/core.hpp"
#include "helper/liveness_probe.hpp"
#include "win/nt_status.h"
#include "win/live_protocol.hpp"
#include "win/system.hpp"

#include <fcntl.h>
#include <io.h>
#include <cstdio>

#include <opencv2/core.hpp>
#include <opencv2/core/utils/logger.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>
#include <opencv2/videoio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <vector>
#include <future>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

constexpr wchar_t kYunetName[] = L"face_detection_yunet_2023mar.onnx";
constexpr wchar_t kSfaceName[] = L"face_recognition_sface_2021dec.onnx";
constexpr int kMaxProbeSamples = 5;
// Two frames of the same person, both looking roughly at the camera, are far
// above this. A different person is well below it.
constexpr float kSameFaceMin = 0.30f;
// How far the nose may sit from the middle of the eyes, in eye distances,
// for a frame to count as facing the camera.
constexpr float kFrontalYaw = 0.18f;
// Frames are scaled down to this width for face detection.
constexpr int kDetectWidth = 320;

void PrintResult(const facelogon::HelperResult& result) {
    std::cout << facelogon::formatHelperResult(result) << std::flush;
}

void PrintProgress(int captured, int needed) {
    std::cout << facelogon::formatProgressLine(captured, needed) << "\n" << std::flush;
}

bool Cancelled(HANDLE cancel) {
    return cancel != nullptr && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0;
}

using Clock = std::chrono::steady_clock;

long long MsSince(Clock::time_point start) {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}

enum class IdentityReply { Accept, Challenge, Reject, Error };

struct IdentityEvents {
    HANDLE accept = nullptr;
    HANDLE challenge = nullptr;
    HANDLE reject = nullptr;
    ~IdentityEvents() {
        if (accept) CloseHandle(accept);
        if (challenge) CloseHandle(challenge);
        if (reject) CloseHandle(reject);
    }
};

// Asks the sign-in screen whether the captured face clearly matches an
// enrolled account. Enrolled faces stay in the credential provider.
IdentityReply CheckIdentity(const std::wstring& base, const std::vector<std::vector<float>>& samples,
                            HANDLE cancel) {
    IdentityEvents events;
    events.accept = OpenEventW(SYNCHRONIZE, FALSE, (base + L".accept").c_str());
    events.challenge = OpenEventW(SYNCHRONIZE, FALSE, (base + L".challenge").c_str());
    events.reject = OpenEventW(SYNCHRONIZE, FALSE, (base + L".reject").c_str());
    if (!events.accept || !events.challenge || !events.reject) {
        return IdentityReply::Error;
    }
    std::vector<float> averaged;
    std::string error;
    if (!facelogon::averageEmbeddings(samples, &averaged, &error)) {
        return IdentityReply::Error;
    }
    std::string line = facelogon::formatIdentityLine(averaged);
    std::cout << line << "\n" << std::flush;
    std::fill(line.begin(), line.end(), '\0');
    std::fill(averaged.begin(), averaged.end(), 0.f);

    HANDLE handles[4] = {events.accept, events.challenge, events.reject, cancel};
    const DWORD count = cancel != nullptr ? 4 : 3;
    const DWORD waited = WaitForMultipleObjects(count, handles, FALSE, 2000);
    if (waited == WAIT_OBJECT_0) return IdentityReply::Accept;
    if (waited == WAIT_OBJECT_0 + 1) return IdentityReply::Challenge;
    if (waited == WAIT_OBJECT_0 + 2) return IdentityReply::Reject;
    return IdentityReply::Error;
}

// Finds the most confident face. Detection runs on a smaller copy of the
// frame, brightened when it is dark, and the result is scaled back to the
// full frame.
bool DetectFace(cv::FaceDetectorYN& detector, const cv::Mat& frame, cv::Mat* faceRow, bool* dark,
                bool* multiple = nullptr) {
    if (frame.empty()) {
        return false;
    }
    const double scale = frame.cols > kDetectWidth ? static_cast<double>(kDetectWidth) / frame.cols : 1.0;
    cv::Mat small;
    if (scale < 1.0) {
        cv::resize(frame, small, cv::Size(), scale, scale, cv::INTER_AREA);
    } else {
        small = frame;
    }
    cv::Mat gray;
    cv::cvtColor(small, gray, cv::COLOR_BGR2GRAY);
    const double brightness = cv::mean(gray)[0];
    *dark = brightness < 70.0;
    if (*dark) {
        // Gamma lift for a dark room; only used to find the face.
        static const cv::Mat lut = [] {
            cv::Mat table(1, 256, CV_8U);
            for (int i = 0; i < 256; ++i) {
                table.at<unsigned char>(i) = cv::saturate_cast<unsigned char>(std::pow(i / 255.0, 0.6) * 255.0);
            }
            return table;
        }();
        cv::Mat lifted;
        cv::LUT(small, lut, lifted);
        small = lifted;
    }
    detector.setInputSize(cv::Size(small.cols, small.rows));
    cv::Mat faces;
    detector.detect(small, faces);
    if (faces.empty() || faces.rows < 1 || faces.cols < 15) {
        return false;
    }
    if (faces.type() != CV_32F) {
        faces.convertTo(faces, CV_32F);
    }
    int best = 0;
    float bestScore = faces.at<float>(0, 14);
    for (int row = 1; row < faces.rows; ++row) {
        const float score = faces.at<float>(row, 14);
        if (score > bestScore) {
            bestScore = score;
            best = row;
        }
    }
    if (bestScore < 0.6f) {
        return false;
    }
    if (multiple != nullptr) {
        int count = 0;
        for (int i = 0; i < faces.rows; ++i) {
            if (faces.at<float>(i, 14) >= 0.8f) {
                ++count;
            }
        }
        *multiple = count > 1;
    }
    cv::Mat row = faces.row(best).clone();
    const float back = static_cast<float>(1.0 / scale);
    for (int c = 0; c < 14; ++c) {
        row.at<float>(0, c) *= back;
    }
    *faceRow = row;
    return true;
}

bool Embed(cv::FaceRecognizerSF& recognizer, const cv::Mat& frame, const cv::Mat& faceRow, std::vector<float>* embedding) {
    cv::Mat aligned;
    recognizer.alignCrop(frame, faceRow, aligned);
    if (aligned.empty()) {
        return false;
    }
    cv::Mat feature;
    recognizer.feature(aligned, feature);
    if (feature.empty()) {
        return false;
    }
    if (!feature.isContinuous()) {
        feature = feature.clone();
    }
    feature = feature.reshape(1, static_cast<int>(feature.total()));
    embedding->assign(feature.ptr<float>(), feature.ptr<float>() + feature.total());
    if (static_cast<int>(embedding->size()) != facelogon::kDefaultEmbeddingDim || !facelogon::l2Normalize(*embedding)) {
        embedding->clear();
        return false;
    }
    return true;
}

facelogon::Landmarks5 MarksFromRow(const cv::Mat& row) {
    facelogon::Landmarks5 marks;
    for (int i = 0; i < 5; ++i) {
        marks.p[i].x = row.at<float>(0, 4 + i * 2);
        marks.p[i].y = row.at<float>(0, 5 + i * 2);
    }
    return marks;
}

bool OpenWith(cv::VideoCapture& capture, int index, int api) {
    if (api == cv::CAP_MSMF) {
        // Media Foundation opens much faster without the hardware
        // transform search.
        _putenv_s("OPENCV_VIDEOIO_MSMF_ENABLE_HW_TRANSFORMS", "0");
    }
    try {
        capture.open(index, api);
    } catch (const cv::Exception&) {
        return false;
    }
    return capture.isOpened();
}

cv::VideoCapture OpenCamera(int index, int backend) {
    cv::VideoCapture capture;
    const bool dshowFirst = backend != 2;
    if (dshowFirst) {
        if (!OpenWith(capture, index, cv::CAP_DSHOW) && backend == 0) {
            OpenWith(capture, index, cv::CAP_MSMF);
        }
    } else {
        OpenWith(capture, index, cv::CAP_MSMF);
    }
    if (!capture.isOpened() && backend == 0) {
        try {
            capture.open(index);
        } catch (const cv::Exception&) {
        }
    }
    // Asking this webcam for another size or format takes up to a second
    // and is ignored anyway, so the camera keeps its own mode. Frames are
    // scaled down where the checks need it.
    return capture;
}

// Reads the camera on its own thread and keeps only the newest frame, so
// the slower face checks never work on an old picture.
class FrameGrabber {
public:
    explicit FrameGrabber(cv::VideoCapture& camera) : camera_(camera) {
        thread_ = std::thread([this] { Run(); });
    }
    ~FrameGrabber() { Stop(); }

    void Stop() {
        stop_.store(true);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    struct CapturedGray {
        cv::Mat image;
        Clock::time_point time;
    };

    // Waits up to waitMs for a frame newer than the last one returned.
    bool Next(cv::Mat* frame, int waitMs) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!ready_.wait_for(lock, std::chrono::milliseconds(waitMs), [this] { return seq_ != taken_ || stop_.load(); })) {
            return false;
        }
        if (seq_ != taken_) {
            taken_ = seq_;
            *frame = latest_;
            latest_ = cv::Mat();
            intermediate_.clear();
            if (!pending_.empty()) {
                currentTime_ = pending_.back().time;
                pending_.pop_back();
                intermediate_.assign(pending_.begin(), pending_.end());
                pending_.clear();
            }
            return !frame->empty();
        }
        return false;
    }

    const std::vector<CapturedGray>& intermediate() const { return intermediate_; }
    Clock::time_point currentTime() const { return currentTime_; }

    int failures() const { return failures_.load(); }

private:
    void Run() {
        while (!stop_.load()) {
            cv::Mat frame;
            bool ok = false;
            try {
                ok = camera_.read(frame) && !frame.empty();
            } catch (const cv::Exception&) {
                ok = false;
            }
            if (!ok) {
                failures_.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                cv::Mat gray;
                if (frame.channels() == 3) {
                    cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
                } else if (frame.channels() == 4) {
                    cv::cvtColor(frame, gray, cv::COLOR_BGRA2GRAY);
                } else if (frame.channels() == 1) {
                    gray = frame.clone();
                }
                if (!gray.empty() && gray.cols > 640) {
                    const float shrink = 640.f / static_cast<float>(gray.cols);
                    cv::resize(gray, gray, cv::Size(), shrink, shrink, cv::INTER_AREA);
                }
                pending_.push_back(CapturedGray{gray, Clock::now()});
                while (pending_.size() > 9) pending_.pop_front();
                latest_ = frame;
                ++seq_;
            }
            ready_.notify_one();
        }
        ready_.notify_all();
    }

    cv::VideoCapture& camera_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable ready_;
    cv::Mat latest_;
    std::deque<CapturedGray> pending_;
    std::vector<CapturedGray> intermediate_;
    Clock::time_point currentTime_{};
    std::uint64_t seq_ = 0;
    std::uint64_t taken_ = 0;
    std::atomic<bool> stop_{false};
    std::atomic<int> failures_{0};
};

long long CaptureMs(Clock::time_point time) {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count());
}

void AddCapturedFacialFrames(LivenessProbe& probe, const FrameGrabber& grabber) {
    for (const auto& captured : grabber.intermediate()) {
        probe.addFacialFrame(captured.image, CaptureMs(captured.time));
    }
    probe.setFacialTime(CaptureMs(grabber.currentTime()));
}

}  // namespace

int RunCameraBench(int cameraIndex) {
    cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_SILENT);
    struct Variant {
        const char* name;
        int api;
        int config;  // 0 none, 1 size only, 2 MJPG and size, 3 size then MJPG
    };
    const Variant variants[] = {{"dshow-plain", cv::CAP_DSHOW, 0}, {"dshow-size", cv::CAP_DSHOW, 1},
                                {"dshow-mjpg-size", cv::CAP_DSHOW, 2}, {"dshow-size-mjpg", cv::CAP_DSHOW, 3},
                                {"msmf-plain", cv::CAP_MSMF, 0}, {"msmf-size", cv::CAP_MSMF, 1}};
    for (const auto& v : variants) {
        const auto start = Clock::now();
        cv::VideoCapture capture;
        bool opened = false;
        try {
            opened = capture.open(cameraIndex, v.api);
        } catch (const cv::Exception&) {
            opened = false;
        }
        const long long openMs = MsSince(start);
        if (!opened) {
            std::cout << v.name << " open_failed open_ms=" << openMs << "\n";
            continue;
        }
        if (v.config == 2) {
            capture.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
        }
        if (v.config >= 1) {
            capture.set(cv::CAP_PROP_FRAME_WIDTH, 640);
            capture.set(cv::CAP_PROP_FRAME_HEIGHT, 480);
        }
        if (v.config == 3) {
            capture.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
        }
        const long long configured = MsSince(start);
        long long firstMs = -1;
        long long tenMs = -1;
        int width = 0;
        int height = 0;
        int frames = 0;
        while (MsSince(start) < 6000 && frames < 10) {
            cv::Mat frame;
            if (capture.read(frame) && !frame.empty()) {
                ++frames;
                if (frames == 1) {
                    firstMs = MsSince(start);
                    width = frame.cols;
                    height = frame.rows;
                }
            }
        }
        if (frames >= 10) {
            tenMs = MsSince(start);
        }
        std::cout << v.name << " open_ms=" << openMs << " configured_ms=" << configured << " first_frame_ms=" << firstMs
                  << " ten_frames_ms=" << tenMs << " size=" << width << "x" << height << "\n";
        capture.release();
    }
    return 0;
}

int RunHelper(const HelperOptions& options) {
    const auto processStart = Clock::now();
    cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_SILENT);
    cv::setNumThreads(4);

    facelogon::HelperResult result;
    result.status = facelogon::HelperStatus::Error;
    result.needed = options.enroll ? options.samples : options.minSamples;

    const std::wstring yunet = options.modelDir + L"\\" + kYunetName;
    const std::wstring sface = options.modelDir + L"\\" + kSfaceName;
    if (GetFileAttributesW(yunet.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(sface.c_str()) == INVALID_FILE_ATTRIBUTES) {
        result.message = "model_missing";
        PrintResult(result);
        return 14;
    }

    HANDLE cancel = nullptr;
    if (!options.cancelEvent.empty() && options.cancelEvent != L"none") {
        cancel = OpenEventW(SYNCHRONIZE, FALSE, options.cancelEvent.c_str());
    }
    auto finish = [&](int code) {
        if (cancel) {
            CloseHandle(cancel);
            cancel = nullptr;
        }
        return code;
    };

    try {
        const bool checkLiveness = !options.enroll && options.requireLiveness;
        facelogon::Challenge challenge = facelogon::Challenge::Left;
        const bool haveChallenge = facelogon::parseChallenge(facelogon::win::WideToUtf8(options.challenge), &challenge);

        // The camera opens while the networks load; both take a while.
        auto cameraJob = std::async(std::launch::async, [&] {
            const auto start = Clock::now();
            cv::VideoCapture capture = OpenCamera(options.cameraIndex, options.cameraBackend);
            return std::make_pair(std::move(capture), MsSince(start));
        });
        auto recognizerJob = std::async(std::launch::async, [&] {
            auto net = cv::FaceRecognizerSF::create(facelogon::win::WideToUtf8(sface), "", cv::dnn::DNN_BACKEND_OPENCV,
                                                    cv::dnn::DNN_TARGET_CPU);
            if (!net.empty()) {
                // One run on a blank face so the first real one is fast.
                cv::Mat blank(112, 112, CV_8UC3, cv::Scalar(0, 0, 0));
                cv::Mat feature;
                net->feature(blank, feature);
            }
            return net;
        });
        std::unique_ptr<LivenessProbe> liveness;
        std::future<void> livenessJob;
        if (checkLiveness) {
            livenessJob = std::async(std::launch::async, [&] {
                liveness = std::make_unique<LivenessProbe>(options.modelDir, options.liveness, haveChallenge, challenge,
                                                           options.livenessDebug);
            });
        }
        auto detector = cv::FaceDetectorYN::create(facelogon::win::WideToUtf8(yunet), "", cv::Size(kDetectWidth, 240), 0.8f,
                                                   0.3f, 5000, cv::dnn::DNN_BACKEND_OPENCV, cv::dnn::DNN_TARGET_CPU);
        if (!detector.empty()) {
            cv::Mat blank(240, kDetectWidth, CV_8UC3, cv::Scalar(0, 0, 0));
            cv::Mat faces;
            detector->detect(blank, faces);
        }
        auto recognizer = recognizerJob.get();
        if (livenessJob.valid()) {
            livenessJob.get();
        }
        const long long modelsMs = MsSince(processStart);
        auto opened = cameraJob.get();
        cv::VideoCapture camera = std::move(opened.first);
        const long long cameraMs = opened.second;
        const long long readyMs = MsSince(processStart);

        if (detector.empty() || recognizer.empty()) {
            result.message = "model_missing";
            PrintResult(result);
            return finish(14);
        }
        if (checkLiveness && !liveness->modelsReady()) {
            facelogon::win::LogLine(L"helper", L"anti-spoofing model missing");
        }
        if (!camera.isOpened()) {
            result.message = "camera_open_failed";
            PrintResult(result);
            facelogon::win::LogLine(L"helper", L"camera_open_failed index " + std::to_wstring(options.cameraIndex));
            return finish(11);
        }

        std::vector<std::vector<float>> samples;
        std::vector<float> samplePrime;
        bool faceChanged = false;
        bool identityRejected = false;
        const auto started = Clock::now();
        const facelogon::ScanBudget budget(options.timeoutSec, 0);
        bool timedOut = false;
        const int target = options.enroll ? options.samples : options.minSamples;
        const int minimum = options.enroll ? facelogon::kEnrollMinSamples : 1;
        facelogon::LivenessVerdict verdict;
        const int keepSamples = options.enroll ? target : std::max(target, kMaxProbeSamples);
        long long firstFrameMs = -1;
        long long firstFaceMs = -1;
        long long decidedMs = -1;
        long long processMs = 0;
        int frames = 0;
        int faceFrames = 0;
        int embedded = 0;
        bool anyDark = false;
        int missedFaces = 0;
        int multipleFaces = 0;
        int embeddingFailures = 0;

        FrameGrabber grabber(camera);
        while (true) {
            if (Cancelled(cancel)) {
                grabber.Stop();
                camera.release();
                result.message = "cancelled";
                PrintResult(result);
                return finish(0);
            }
            // A sign-in scan has a hard time limit that also covers model
            // loading and opening the camera. Enrollment keeps its own.
            const long long since = options.enroll ? MsSince(started) : MsSince(processStart);
            if (budget.expired(since)) {
                timedOut = true;
                break;
            }
            cv::Mat frame;
            if (!grabber.Next(&frame, 200)) {
                continue;
            }
            const auto frameStart = Clock::now();
            ++frames;
            if (firstFrameMs < 0) {
                firstFrameMs = MsSince(processStart);
            }
            cv::Mat faceRow;
            bool dark = false;
            bool multiple = false;
            if (!DetectFace(*detector, frame, &faceRow, &dark, &multiple)) {
                if (checkLiveness && faceFrames > 0) {
                    liveness->interruptPassive();
                    if (++missedFaces >= 5) {
                        liveness->markUncertain("face_lost");
                    }
                    if (missedFaces == 3) {
                        liveness->interruptFacial(CaptureMs(grabber.currentTime()));
                    }
                }
                processMs += MsSince(frameStart);
                continue;
            }
            missedFaces = 0;
            multipleFaces = multiple ? multipleFaces + 1 : 0;
            anyDark = anyDark || dark;
            ++faceFrames;
            if (firstFaceMs < 0) {
                firstFaceMs = MsSince(processStart);
            }
            const auto marks = MarksFromRow(faceRow);
            const auto pose = facelogon::headPose(marks);
            const bool frontal = pose.valid && std::fabs(pose.yaw) <= kFrontalYaw;
            // The recognizer is the slowest network, so it only runs on
            // frames facing the camera: for the samples, and now and then
            // to check that the same person is still there.
            const bool wantSample = static_cast<int>(samples.size()) < keepSamples &&
                                    (frontal || options.enroll || (MsSince(started) > 1500 && samples.empty()));
            const bool wantCheck = checkLiveness && frontal && !samplePrime.empty() && (faceFrames % 4) == 0;
            if (wantSample || wantCheck) {
                std::vector<float> embedding;
                if (Embed(*recognizer, frame, faceRow, &embedding)) {
                    ++embedded;
                    if (samplePrime.empty()) {
                        samplePrime = embedding;
                    } else if (facelogon::cosineSimilarity(samplePrime, embedding) < kSameFaceMin) {
                        faceChanged = true;
                    }
                    if (wantSample) {
                        samples.push_back(std::move(embedding));
                        PrintProgress(static_cast<int>(samples.size()), target);
                    }
                } else if (checkLiveness) {
                    liveness->interruptPassive();
                    if (++embeddingFailures >= 3) {
                        liveness->markUncertain("face_features_failed");
                    }
                }
            }
            const bool enough = static_cast<int>(samples.size()) >= target;
            if (!checkLiveness) {
                processMs += MsSince(frameStart);
                if (enough) {
                    decidedMs = MsSince(processStart);
                    break;
                }
                continue;
            }
            if (multiple) {
                liveness->interruptPassive();
                if (multipleFaces >= 2) {
                    liveness->markUncertain("multiple_faces");
                }
            }
            AddCapturedFacialFrames(*liveness, grabber);
            liveness->addFrame(frame, faceRow, MsSince(started));
            if (liveness->takePrompt()) {
                std::cout << "FACELOGON_PROMPT challenge=" << facelogon::challengeName(liveness->challenge()) << "\n"
                          << std::flush;
            }
            if (liveness->takeNaturalPrompt()) {
                std::cout << "FACELOGON_PROMPT natural=blink\n" << std::flush;
            }
            verdict = liveness->verdict();
            processMs += MsSince(frameStart);
            if (faceChanged) {
                decidedMs = MsSince(processStart);
                break;
            }
            if (enough && verdict.passed) {
                if (options.liveness.challengeMode == 3 && !liveness->challengeStarted() &&
                    !liveness->naturalIdentityRequested() &&
                    !options.identityEvents.empty()) {
                    const auto reply = CheckIdentity(options.identityEvents, samples, cancel);
                    if (reply == IdentityReply::Challenge) {
                        liveness->requireChallenge();
                        if (liveness->naturalIdentityRequested()) {
                            if (liveness->takeNaturalPrompt()) {
                                std::cout << "FACELOGON_PROMPT natural=blink\n" << std::flush;
                            }
                            continue;
                        }
                        if (liveness->takePrompt()) {
                            std::cout << "FACELOGON_PROMPT challenge="
                                      << facelogon::challengeName(liveness->challenge()) << "\n" << std::flush;
                        }
                        if (!liveness->challengeStarted()) {
                            liveness->failCheck();
                        } else {
                            continue;
                        }
                    } else if (reply == IdentityReply::Error || reply == IdentityReply::Reject) {
                        liveness->failCheck();
                        if (reply == IdentityReply::Reject) {
                            identityRejected = true;
                        }
                        decidedMs = MsSince(processStart);
                        break;
                    }
                }
                verdict = liveness->verdict();
                if (verdict.passed) {
                    decidedMs = MsSince(processStart);
                    break;
                }
            }
            // Once the outcome is fixed, more frames do not change it.
            if (enough && liveness->settled()) {
                decidedMs = MsSince(processStart);
                break;
            }
        }
        grabber.Stop();
        camera.release();
        if (checkLiveness) {
            verdict = liveness->verdict();
        }
        wchar_t timing[320];
        swprintf_s(timing,
                   L"timing models_ms=%lld camera_open_ms=%lld ready_ms=%lld first_frame_ms=%lld first_face_ms=%lld "
                   L"decided_ms=%lld total_ms=%lld frames=%d face_frames=%d embedded=%d avg_frame_ms=%.1f dark=%d",
                   modelsMs, cameraMs, readyMs, firstFrameMs, firstFaceMs, decidedMs, MsSince(processStart), frames,
                   faceFrames, embedded, frames > 0 ? static_cast<double>(processMs) / frames : 0.0, anyDark ? 1 : 0);
        std::cout << "FACELOGON_TIMING " << facelogon::win::WideToUtf8(timing) << "\n" << std::flush;

        if (static_cast<int>(samples.size()) < minimum) {
            result.message = samples.empty() ? "no_face" : "not_enough_samples";
            result.samples = static_cast<int>(samples.size());
            result.liveness = false;
            PrintResult(result);
            facelogon::win::LogLine(L"helper", std::wstring(L"no usable face | ") + timing);
            return finish(12);
        }

        std::vector<float> averaged;
        std::string averageError;
        if (!facelogon::averageEmbeddings(samples, &averaged, &averageError)) {
            result.message = "average_failed";
            PrintResult(result);
            return finish(16);
        }

        facelogon::EmbeddingFile file;
        file.sampleCount = static_cast<std::uint32_t>(samples.size());
        file.flags = checkLiveness && verdict.passed ? facelogon::kEmbedFlagLiveness : 0;
        file.values = averaged;
        std::vector<std::uint8_t> bytes;
        if (!facelogon::saveEmbeddingBytes(file, &bytes, &averageError)) {
            result.message = "save_failed";
            PrintResult(result);
            return finish(16);
        }
        if (options.enroll) {
            std::wstring writeError;
            if (!facelogon::win::WriteBinaryFile(options.outputPath, bytes, &writeError)) {
                result.message = "save_failed";
                PrintResult(result);
                return finish(16);
            }
            result.status = facelogon::HelperStatus::Enrolled;
        } else {
            result.status = facelogon::HelperStatus::Probe;
            result.embedding = averaged;
        }
        result.samples = static_cast<int>(samples.size());
        if (checkLiveness) {
            liveness->fill(&result);
        }
        result.dim = static_cast<int>(averaged.size());
        result.message = "ok";
        if (checkLiveness && faceChanged) {
            result.liveness = false;
            result.message = "face_changed";
        } else if (checkLiveness && identityRejected) {
            result.message = "not_recognized";
        } else if (checkLiveness && !result.liveness) {
            result.message = liveness->modelsReady() ? verdict.reason : "antispoof_model_missing";
            if (result.message.empty()) {
                result.message = "spoof_suspected";
            }
        }
        PrintResult(result);
        if (checkLiveness) {
            facelogon::win::LogLine(L"helper", liveness->summary() + (faceChanged ? L" | face_changed" : L"") +
                                                   (timedOut ? L" | timeout" : L"") + L" | " + timing);
        } else {
            facelogon::win::LogLine(L"helper", timing);
        }
        facelogon::win::LogLine(L"helper", options.enroll ? L"enroll capture ok" : L"probe capture ok");
        return finish(0);
    } catch (const cv::Exception&) {
        result.message = "opencv_error";
        PrintResult(result);
    } catch (const std::exception&) {
        result.message = "internal_error";
        PrintResult(result);
    } catch (...) {
        result.message = "internal_error";
        PrintResult(result);
    }
    return finish(16);
}

int RunLiveStream(const HelperOptions& options) {
    cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_SILENT);
    _setmode(_fileno(stdout), _O_BINARY);

    HANDLE cancel = nullptr;
    if (!options.cancelEvent.empty()) {
        cancel = OpenEventW(SYNCHRONIZE, FALSE, options.cancelEvent.c_str());
    }
    auto finish = [&](int code) {
        if (cancel != nullptr) {
            CloseHandle(cancel);
        }
        return code;
    };

    const std::wstring yunetPath = options.modelDir + L"\\" + kYunetName;
    const std::wstring sfacePath = options.modelDir + L"\\" + kSfaceName;
    if (GetFileAttributesW(yunetPath.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(sfacePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return finish(14);
    }

    try {
        auto cameraFuture = std::async(std::launch::async, [&] {
            return OpenCamera(options.cameraIndex, options.cameraBackend);
        });
        auto detectorFuture = std::async(std::launch::async, [&] {
            return cv::FaceDetectorYN::create(facelogon::win::WideToUtf8(yunetPath), "", cv::Size(320, 320), 0.6f, 0.3f, 5000);
        });
        auto recognizerFuture = std::async(std::launch::async, [&] {
            return cv::FaceRecognizerSF::create(facelogon::win::WideToUtf8(sfacePath), "");
        });
        auto livenessFuture = std::async(std::launch::async, [&] {
            return std::make_unique<LivenessProbe>(options.modelDir, options.liveness, false, facelogon::Challenge::Left, false);
        });

        cv::VideoCapture camera = cameraFuture.get();
        cv::Ptr<cv::FaceDetectorYN> detector = detectorFuture.get();
        cv::Ptr<cv::FaceRecognizerSF> recognizer = recognizerFuture.get();
        std::unique_ptr<LivenessProbe> liveness = livenessFuture.get();

        if (!camera.isOpened() || detector.empty() || recognizer.empty()) {
            return finish(10);
        }

        FrameGrabber grabber(camera);
        auto lastFpsTick = Clock::now();
        long long liveFinishedMs = -1;
        int liveMissedFaces = 0;
        int fpsFrames = 0;
        float currentFps = 0.f;

        while (!Cancelled(cancel)) {
            cv::Mat frame;
            if (!grabber.Next(&frame, 200)) {
                if (grabber.failures() > 30) {
                    break;
                }
                continue;
            }

            facelogon::win::LivePacketHeader hdr{};
            hdr.magic = facelogon::win::kLivePacketMagic;
            hdr.version = facelogon::win::kLivePacketVersion;
            if (liveness && liveness->modelsReady()) {
                hdr.flags |= facelogon::win::kLiveFlagLivenessReady;
            }

            // Compute frame brightness on a fast downsampled copy.
            cv::Mat displayFrame;
            if (frame.cols > 640) {
                const double s = 640.0 / static_cast<double>(frame.cols);
                cv::resize(frame, displayFrame, cv::Size(640, static_cast<int>(frame.rows * s + 0.5)), 0, 0, cv::INTER_AREA);
            } else {
                displayFrame = frame.isContinuous() ? frame : frame.clone();
            }
            if (displayFrame.channels() == 4) {
                cv::cvtColor(displayFrame, displayFrame, cv::COLOR_BGRA2BGR);
            } else if (displayFrame.channels() == 1) {
                cv::cvtColor(displayFrame, displayFrame, cv::COLOR_GRAY2BGR);
            }
            if (!displayFrame.isContinuous()) {
                displayFrame = displayFrame.clone();
            }

            {
                cv::Mat graySmall;
                cv::cvtColor(displayFrame, graySmall, cv::COLOR_BGR2GRAY);
                hdr.brightness = static_cast<float>(cv::mean(graySmall)[0]);
            }

            const auto tDet0 = Clock::now();
            cv::Mat faceRow;
            bool dark = false;
            bool multiple = false;
            const bool found = DetectFace(*detector, frame, &faceRow, &dark, &multiple);
            if (liveness && multiple) {
                liveness->markUncertain("multiple_faces");
            }
            if (liveness && !found && liveFinishedMs >= 0) {
                liveness->resetScan();
                liveFinishedMs = -1;
            }
            if (liveness && !found) {
                ++liveMissedFaces;
                if (liveMissedFaces == 3) {
                    liveness->interruptFacial(CaptureMs(grabber.currentTime()));
                }
            } else if (found) {
                liveMissedFaces = 0;
            }
            hdr.detectMs = static_cast<float>(std::chrono::duration<double, std::milli>(Clock::now() - tDet0).count());
            if (dark) {
                hdr.flags |= facelogon::win::kLiveFlagLowLight;
            }

            if (found) {
                hdr.flags |= facelogon::win::kLiveFlagFaceDetected;
                const float invW = 1.f / static_cast<float>(frame.cols);
                const float invH = 1.f / static_cast<float>(frame.rows);
                hdr.bboxX = faceRow.at<float>(0, 0) * invW;
                hdr.bboxY = faceRow.at<float>(0, 1) * invH;
                hdr.bboxW = faceRow.at<float>(0, 2) * invW;
                hdr.bboxH = faceRow.at<float>(0, 3) * invH;
                for (int i = 0; i < 5; ++i) {
                    hdr.landmarks[i * 2]     = faceRow.at<float>(0, 4 + i * 2) * invW;
                    hdr.landmarks[i * 2 + 1] = faceRow.at<float>(0, 5 + i * 2) * invH;
                }
                hdr.detectConfidence = faceRow.at<float>(0, 14);

                const auto marks = MarksFromRow(faceRow);
                const auto pose = facelogon::headPose(marks);
                if (pose.valid) {
                    hdr.flags |= facelogon::win::kLiveFlagPoseValid;
                    hdr.yaw = pose.yaw;
                    hdr.pitch = pose.pitch;
                }

                const auto tEmb0 = Clock::now();
                std::vector<float> emb;
                if (Embed(*recognizer, frame, faceRow, &emb) && static_cast<int>(emb.size()) == facelogon::kDefaultEmbeddingDim) {
                    hdr.flags |= facelogon::win::kLiveFlagHasEmbedding;
                    std::copy(emb.begin(), emb.end(), hdr.embedding);
                }
                hdr.embedMs = static_cast<float>(std::chrono::duration<double, std::milli>(Clock::now() - tEmb0).count());

                const auto fsz = facelogon::evaluateFaceSize(
                    faceRow.at<float>(0, 0), faceRow.at<float>(0, 1),
                    faceRow.at<float>(0, 2), faceRow.at<float>(0, 3),
                    static_cast<float>(frame.cols), static_cast<float>(frame.rows), options.liveness);
                hdr.faceHeightRatio = fsz.heightRatio;
                if (fsz.tooClose) {
                    hdr.flags |= facelogon::win::kLiveFlagFaceTooClose;
                }
                if (fsz.tooFar) {
                    hdr.flags |= facelogon::win::kLiveFlagFaceTooFar;
                }

                if (liveness && liveness->modelsReady()) {
                    const auto tLive0 = Clock::now();
                    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
                    if (liveFinishedMs >= 0 && nowMs - liveFinishedMs >= 1500) {
                        liveness->resetScan();
                        liveFinishedMs = -1;
                    }
                    AddCapturedFacialFrames(*liveness, grabber);
                    liveness->addFrame(frame, faceRow, nowMs);
                    liveness->fillLive(&hdr);
                    if (liveFinishedMs < 0 && (liveness->verdict().passed || liveness->settled())) {
                        liveFinishedMs = nowMs;
                    }
                    hdr.parallax = liveness->lastParallax();
                    hdr.moire = liveness->lastMoire();
                    if (liveness->depthVerified()) {
                        hdr.flags |= facelogon::win::kLiveFlagDepthVerified;
                        if (liveness->depthPlanar()) {
                            hdr.flags |= facelogon::win::kLiveFlagDepthPlanar;
                        }
                    }
                    if (liveness->screenFrameHits() >= options.liveness.screenFrames) {
                        hdr.flags |= facelogon::win::kLiveFlagScreenFrame;
                    }
                    if (options.liveness.moireLimit > 0.f && hdr.moire >= options.liveness.moireLimit) {
                        hdr.flags |= facelogon::win::kLiveFlagMoireHigh;
                    }
                    if (liveness->brightnessJumpDetected()) {
                        hdr.flags |= facelogon::win::kLiveFlagBrightnessJump;
                    }
                    hdr.livenessMs = static_cast<float>(std::chrono::duration<double, std::milli>(Clock::now() - tLive0).count());
                }
            }

            ++fpsFrames;
            const auto now = Clock::now();
            const double elapsedSec = std::chrono::duration<double>(now - lastFpsTick).count();
            if (elapsedSec >= 0.4) {
                currentFps = static_cast<float>(fpsFrames / elapsedSec);
                fpsFrames = 0;
                lastFpsTick = now;
            }
            hdr.fps = currentFps;

            hdr.frameWidth = static_cast<std::uint32_t>(displayFrame.cols);
            hdr.frameHeight = static_cast<std::uint32_t>(displayFrame.rows);
            hdr.pixelBytes = hdr.frameWidth * hdr.frameHeight * 3u;

            if (std::fwrite(&hdr, 1, sizeof(hdr), stdout) != sizeof(hdr)) {
                break;
            }
            if (hdr.pixelBytes > 0 && std::fwrite(displayFrame.data, 1, hdr.pixelBytes, stdout) != hdr.pixelBytes) {
                break;
            }
            if (std::fflush(stdout) != 0) {
                break;
            }
        }

        grabber.Stop();
        camera.release();
        return finish(0);
    } catch (...) {
        return finish(16);
    }
}
