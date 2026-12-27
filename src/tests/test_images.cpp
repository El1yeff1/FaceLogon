#include "helper/liveness_probe.hpp"
#include "helper/presentation.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>

#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>

namespace {
int passed = 0;
int failed = 0;

void Check(bool ok, const std::string& name) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (ok) ++passed; else ++failed;
}

std::string Narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s.push_back(static_cast<char>(c));
    return s;
}

cv::Point2f Eye(const cv::Mat& f, int i) {
    return cv::Point2f(f.at<float>(0, 4 + i * 2), f.at<float>(0, 5 + i * 2));
}

facelogon::Landmarks5 Marks(const cv::Mat& f) {
    facelogon::Landmarks5 m;
    for (int i = 0; i < 5; ++i) {
        m.p[i].x = Eye(f, i).x;
        m.p[i].y = Eye(f, i).y;
    }
    return m;
}

cv::Mat Gray(const cv::Mat& image) {
    cv::Mat gray;
    cv::cvtColor(image, gray, cv::COLOR_BGR2GRAY);
    return gray;
}

cv::Mat CloseEyes(const cv::Mat& image, const cv::Mat& f) {
    cv::Mat out = image.clone();
    const float d = static_cast<float>(cv::norm(Eye(f, 1) - Eye(f, 0)));
    for (int i = 0; i < 2; ++i) {
        const auto e = Eye(f, i);
        const int x = cvRound(e.x), y = cvRound(e.y);
        cv::Rect cheek(x - cvRound(d * 0.15f), y + cvRound(d * 0.22f),
                       cvRound(d * 0.30f), cvRound(d * 0.12f));
        cheek &= cv::Rect(0, 0, image.cols, image.rows);
        const cv::Scalar skin = cv::mean(image(cheek));
        cv::ellipse(out, cv::Point(x, y), cv::Size(cvRound(d * 0.24f), cvRound(d * 0.13f)),
                    0, 0, 360, skin, cv::FILLED, cv::LINE_AA);
        cv::line(out, cv::Point(x - cvRound(d * 0.18f), y), cv::Point(x + cvRound(d * 0.18f), y),
                 skin * 0.7, 1, cv::LINE_AA);
    }
    return out;
}
}

void RunFacialSequenceTests(const cv::Mat& image, const cv::Mat& face,
                            const std::function<void(bool, const std::string&)>& check);

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::cerr << "usage: facelogon_image_tests <models> <image directory>\n";
        return 2;
    }
    const std::wstring models = argv[1];
    const std::string dir = Narrow(argv[2]);
    auto detector = cv::FaceDetectorYN::create(Narrow(models) + "/face_detection_yunet_2023mar.onnx",
                                               "", cv::Size(320, 320), 0.6f, 0.3f, 5000);
    const cv::Mat image = cv::imread(dir + "/image_T1.jpg");
    if (image.empty()) return 2;
    detector->setInputSize(image.size());
    cv::Mat faces;
    detector->detect(image, faces);
    if (faces.empty()) return 2;
    const cv::Mat face = faces.row(0).clone();
    const cv::Rect box(cvRound(face.at<float>(0, 0)), cvRound(face.at<float>(0, 1)),
                       cvRound(face.at<float>(0, 2)), cvRound(face.at<float>(0, 3)));
    const cv::Mat gray = Gray(image);
    const cv::Mat closed = CloseEyes(image, face);

    Check(!PartialDeviceBorder(gray, box), "unobstructed sample has no partial device border");
    Check(PeriodicScreenScore(image, box) < 0.20f, "unobstructed sample has no periodic screen pattern");

    cv::Mat phone = image.clone();
    const int left = std::max(2, box.x - 25);
    const int right = std::min(image.cols - 3, box.x + box.width + 25);
    phone(cv::Rect(0, 0, left, image.rows)).setTo(cv::Scalar(235, 235, 235));
    phone(cv::Rect(right, 0, image.cols - right, image.rows)).setTo(cv::Scalar(235, 235, 235));
    cv::line(phone, cv::Point(left, 0), cv::Point(left, image.rows - 1), cv::Scalar(5, 5, 5), 3);
    cv::line(phone, cv::Point(right, 0), cv::Point(right, image.rows - 1), cv::Scalar(5, 5, 5), 3);
    Check(PartialDeviceBorder(Gray(phone), box), "phone borders extending beyond the image are detected");

    cv::Mat patterned = image.clone();
    for (int y = 0; y < patterned.rows; ++y) {
        for (int x = 0; x < patterned.cols; ++x) {
            auto& p = patterned.at<cv::Vec3b>(y, x);
            const double delta = 12.0 * std::sin(2.0 * CV_PI * (x / 5.0 + y / 9.0));
            for (int c = 0; c < 3; ++c) p[c] = cv::saturate_cast<unsigned char>(p[c] + delta);
        }
    }
    Check(PeriodicScreenScore(patterned, box) >= 0.20f, "periodic screen pattern is detected");

    FacialAnalyzer analyzer;
    facelogon::FacialMotionTracker tracker;
    for (int i = 0; i < 10; ++i) {
        const auto sample = analyzer.analyze(Gray(i == 4 || i == 5 ? closed : image), Marks(face));
        std::cout << "eye frame " << i << " left=" << sample.leftEye << " right=" << sample.rightEye
                  << " stable=" << sample.stable << " reduced=" << sample.leftReduced << sample.rightReduced << "\n";
        tracker.add(sample, i * 50);
    }
    Check(tracker.blinks() == 1, "localized closure and reopening of both eyes is detected");

    FacialAnalyzer stillAnalyzer;
    facelogon::FacialMotionTracker stillTracker;
    for (int i = 0; i < 20; ++i) {
        cv::Mat changed;
        gray.convertTo(changed, -1, i % 2 == 0 ? 0.9 : 1.1, 0);
        stillTracker.add(stillAnalyzer.analyze(changed, Marks(face)), i * 50);
    }
    Check(stillTracker.blinks() == 0 && stillTracker.smiles() == 0,
          "static image and uniform lighting changes do not create facial movement");

    const facelogon::LivenessConfig config;
    {
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        Check(probe.modelsReady(), "anti-spoofing models load");
        for (int i = 0; i < 30; ++i) probe.addFrame(image, face, i * 50);
        facelogon::win::LivePacketHeader packet{};
        probe.fillLive(&packet);
        Check(!probe.verdict().passed, "static image with high model scores is not accepted");
        Check(!probe.challengeStarted(), "default mode does not request a head turn");
        Check(packet.pointCount > 0 && packet.pointCount <= 150, "live packet contains actual tracked points");
        bool valid = true;
        for (std::uint32_t i = 0; i < packet.pointCount; ++i) {
            const auto& p = packet.points[i];
            valid = valid && p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1;
        }
        Check(valid, "tracked points are normalized to the image");
        std::cout << "static points=" << packet.pointCount << "\n";
    }
    {
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        for (int i = 0; i < 12; ++i) probe.addFrame(i == 4 || i == 5 ? closed : image, face, i * 50);
        facelogon::HelperResult result;
        probe.fill(&result);
        facelogon::win::LivePacketHeader packet{};
        probe.fillLive(&packet);
        std::cout << "blink result=" << result.liveness << " proof=" << result.naturalProof
                  << " reason=" << probe.verdict().reason << "\n";
        Check(result.liveness && result.naturalProof == "blink", "live-looking sequence with a blink passes");
        Check((packet.flags & facelogon::win::kLiveFlagVerified) != 0, "live view receives the same verified result");
        probe.resetScan();
        facelogon::win::LivePacketHeader reset{};
        probe.fillLive(&reset);
        Check(reset.pointCount == 0 && !probe.verdict().passed, "new verification cycle clears previous evidence");
    }
    {
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        for (int i = 0; i < 12; ++i) {
            probe.addFrame(i == 4 || i == 5 ? CloseEyes(patterned, face) : patterned, face, i * 50);
        }
        Check(!probe.verdict().passed, "screen pattern is rejected even when a blink is present");
    }
    for (const char* name : {"image_F1.jpg", "image_F2.jpg"}) {
        const cv::Mat spoof = cv::imread(dir + "/" + name);
        if (spoof.empty()) {
            Check(false, std::string("load ") + name);
            continue;
        }
        detector->setInputSize(spoof.size());
        cv::Mat detected;
        detector->detect(spoof, detected);
        if (detected.empty()) {
            Check(false, std::string("detect ") + name);
            continue;
        }
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        const cv::Mat f = detected.row(0).clone();
        for (int i = 0; i < 16; ++i) {
            probe.addFrame(i == 4 || i == 5 ? CloseEyes(spoof, f) : spoof, f, i * 50);
        }
        Check(!probe.verdict().passed, std::string("spoof sample rejected: ") + name);
    }
    {
        ContextTracker context;
        int rigid = 0;
        cv::RNG rng(1234);
        cv::Mat background = image.clone();
        for (int i = 0; i < 500; ++i) {
            const int x = rng.uniform(0, background.cols);
            const int y = rng.uniform(0, background.rows);
            if (!box.contains(cv::Point(x, y))) {
                cv::circle(background, cv::Point(x, y), 2,
                           cv::Scalar(rng.uniform(0, 255), rng.uniform(0, 255), rng.uniform(0, 255)), cv::FILLED);
            }
        }
        for (int i = 0; i < 12; ++i) {
            const double dx = static_cast<double>(i * 2);
            const cv::Mat transform = (cv::Mat_<double>(2, 3) << 1, 0, dx, 0, 1, 0);
            cv::Mat moved;
            cv::warpAffine(background, moved, transform, background.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
            const cv::Rect b = box + cv::Point(cvRound(dx), 0);
            if (context.update(Gray(moved), b, static_cast<float>(cv::norm(Eye(face, 1) - Eye(face, 0))))) ++rigid;
        }
        Check(rigid >= 3, "face and surroundings moving together are detected");
    }

    {
        // Enlarge the sample until the face fills most of the camera frame.
        const double scale = std::min(0.58 * image.rows / std::max(1, box.height),
                                      0.80 * image.cols / std::max(1, box.width));
        const double cx = box.x + box.width * 0.5;
        const double cy = box.y + box.height * 0.5;
        const double tx = image.cols * 0.5 - scale * cx;
        const double ty = image.rows * 0.5 - scale * cy;
        const cv::Mat transform = (cv::Mat_<double>(2, 3) << scale, 0, tx, 0, scale, ty);
        cv::Mat closeImage;
        cv::warpAffine(image, closeImage, transform, image.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
        cv::Mat closeFace = face.clone();
        closeFace.at<float>(0, 0) = static_cast<float>(face.at<float>(0, 0) * scale + tx);
        closeFace.at<float>(0, 1) = static_cast<float>(face.at<float>(0, 1) * scale + ty);
        closeFace.at<float>(0, 2) = static_cast<float>(face.at<float>(0, 2) * scale);
        closeFace.at<float>(0, 3) = static_cast<float>(face.at<float>(0, 3) * scale);
        for (int k = 0; k < 5; ++k) {
            closeFace.at<float>(0, 4 + k * 2) = static_cast<float>(face.at<float>(0, 4 + k * 2) * scale + tx);
            closeFace.at<float>(0, 5 + k * 2) = static_cast<float>(face.at<float>(0, 5 + k * 2) * scale + ty);
        }
        const cv::Mat closeBlink = CloseEyes(closeImage, closeFace);
        LivenessProbe still(models, config, true, facelogon::Challenge::Left, false);
        LivenessProbe blinking(models, config, true, facelogon::Challenge::Left, false);
        for (int i = 0; i < 20; ++i) {
            still.addFrame(closeImage, closeFace, i * 50);
            blinking.addFrame(i == 4 || i == 5 ? closeBlink : closeImage, closeFace, i * 50);
        }
        std::wcout << L"close static: " << still.summary() << L"\nclose blink: " << blinking.summary() << L"\n";
        Check(!still.verdict().passed, "close-up static face is not accepted");
        facelogon::HelperResult result;
        blinking.fill(&result);
        Check(result.liveness && (result.naturalProof == "blink" || result.naturalProof == "blink_depth"),
              "close-up live-looking face with a blink passes");
    }

    RunFacialSequenceTests(image, face, [](bool ok, const std::string& name) { Check(ok, name); });
    {
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        for (int i = 0; i < 12; ++i) {
            const std::int64_t time = 1000 + i * 150;
            if (i == 4) probe.addFacialFrame(Gray(closed), time - 75);
            probe.setFacialTime(time);
            probe.addFrame(image, face, i * 150);
        }
        facelogon::HelperResult result;
        probe.fill(&result);
        facelogon::win::LivePacketHeader packet{};
        probe.fillLive(&packet);
        Check(result.liveness && result.naturalProof == "blink",
              "blink captured only in an intermediate frame passes");
        Check((packet.flags & facelogon::win::kLiveFlagBlink) != 0 &&
                  (packet.flags & facelogon::win::kLiveFlagVerified) != 0,
              "verification view shows the blink captured in an intermediate frame");
    }
    {
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        const cv::Mat patternedClosed = CloseEyes(patterned, face);
        for (int i = 0; i < 16; ++i) {
            const std::int64_t time = 1000 + i * 150;
            if (i == 4) probe.addFacialFrame(Gray(patternedClosed), time - 75);
            probe.setFacialTime(time);
            probe.addFrame(patterned, face, i * 150);
        }
        Check(!probe.verdict().passed, "screen pattern is rejected with an intermediate blink");
    }
    {
        FacialAnalyzer recoveryAnalyzer;
        facelogon::FacialMotionTracker recoveryTracker;
        for (int i = 0; i < 3; ++i) recoveryTracker.add(recoveryAnalyzer.analyze(gray, Marks(face), i * 50), i * 50);
        recoveryTracker.add(recoveryAnalyzer.analyze(Gray(closed), Marks(face), 150), 150);
        recoveryTracker.add(facelogon::FacialSample{}, 200);
        recoveryTracker.add(recoveryAnalyzer.analyze(gray, Marks(face), 250), 250);
        Check(recoveryTracker.blinks() == 0, "lost tracking does not complete an interrupted blink");
        recoveryTracker.add(recoveryAnalyzer.analyze(Gray(closed), Marks(face), 300), 300);
        recoveryTracker.add(recoveryAnalyzer.analyze(gray, Marks(face), 350), 350);
        Check(recoveryTracker.blinks() == 1, "a new blink is detected after tracking recovers");
    }

    {
        FacialAnalyzer initialAnalyzer;
        facelogon::FacialMotionTracker initialTracker;
        for (int i = 0; i < 12; ++i) {
            const bool shut = i < 2 || i == 6 || i == 7;
            const auto sample = initialAnalyzer.analyze(shut ? Gray(closed) : gray, Marks(face), i * 50);
            initialTracker.add(sample, i * 50);
        }
        Check(initialTracker.blinks() == 1, "blink is detected when the scan starts with closed eyes");
    }

    if (argc >= 4) {
        // Export an offline synthetic frame for rendering the verification view.
        cv::Mat synthetic(480, 640, CV_8UC3, cv::Scalar(48, 43, 39));
        cv::ellipse(synthetic, cv::Point(320, 390), cv::Size(190, 120), 0, 0, 360, cv::Scalar(75, 70, 65), cv::FILLED);
        cv::ellipse(synthetic, cv::Point(320, 230), cv::Size(112, 145), 0, 0, 360, cv::Scalar(150, 175, 200), cv::FILLED);
        cv::ellipse(synthetic, cv::Point(278, 205), cv::Size(23, 10), 0, 0, 360, cv::Scalar(225, 225, 225), cv::FILLED);
        cv::ellipse(synthetic, cv::Point(362, 205), cv::Size(23, 10), 0, 0, 360, cv::Scalar(225, 225, 225), cv::FILLED);
        cv::circle(synthetic, cv::Point(278, 205), 8, cv::Scalar(45, 45, 45), cv::FILLED);
        cv::circle(synthetic, cv::Point(362, 205), 8, cv::Scalar(45, 45, 45), cv::FILLED);
        cv::line(synthetic, cv::Point(320, 210), cv::Point(310, 260), cv::Scalar(105, 125, 150), 4);
        cv::line(synthetic, cv::Point(310, 260), cv::Point(330, 260), cv::Scalar(105, 125, 150), 4);
        cv::ellipse(synthetic, cv::Point(320, 295), cv::Size(40, 15), 0, 0, 180, cv::Scalar(70, 75, 110), 4);
        cv::RNG random(42);
        for (int i = 0; i < 180; ++i) {
            const int x = random.uniform(225, 416);
            const int y = random.uniform(110, 351);
            const double nx = (x - 320) / 105.0, ny = (y - 230) / 138.0;
            if (nx * nx + ny * ny < 1.0) {
                const int shade = random.uniform(115, 190);
                cv::circle(synthetic, cv::Point(x, y), 1, cv::Scalar(shade - 25, shade, shade + 15), cv::FILLED);
            }
        }
        cv::Mat f = face.clone();
        const float values[15] = {208, 85, 224, 290, 278, 205, 362, 205, 320, 258, 280, 295, 360, 295, 0.99f};
        for (int i = 0; i < 15; ++i) f.at<float>(0, i) = values[i];
        LivenessProbe probe(models, config, true, facelogon::Challenge::Left, false);
        for (int i = 0; i < 12; ++i) {
            cv::Mat moved;
            const cv::Mat transform = (cv::Mat_<double>(2, 3) << 1, 0, i * 0.7, 0, 1, i * 0.2);
            cv::warpAffine(synthetic, moved, transform, synthetic.size(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
            cv::Mat current = f.clone();
            for (int k = 0; k < 5; ++k) {
                current.at<float>(0, 4 + k * 2) += static_cast<float>(i * 0.7);
                current.at<float>(0, 5 + k * 2) += static_cast<float>(i * 0.2);
            }
            current.at<float>(0, 0) += static_cast<float>(i * 0.7);
            current.at<float>(0, 1) += static_cast<float>(i * 0.2);
            probe.addFrame(moved, current, i * 50);
            if (i == 11) {
                facelogon::win::LivePacketHeader packet{};
                probe.fillLive(&packet);
                packet.flags |= facelogon::win::kLiveFlagFaceDetected | facelogon::win::kLiveFlagLivenessReady |
                                facelogon::win::kLiveFlagPoseValid;
                packet.frameWidth = 640;
                packet.frameHeight = 480;
                packet.pixelBytes = 640 * 480 * 3;
                packet.bboxX = current.at<float>(0, 0) / 640.f;
                packet.bboxY = current.at<float>(0, 1) / 480.f;
                packet.bboxW = current.at<float>(0, 2) / 640.f;
                packet.bboxH = current.at<float>(0, 3) / 480.f;
                packet.detectConfidence = 0.99f;
                packet.faceHeightRatio = 290.f / 480.f;
                packet.moire = probe.lastMoire();
                packet.parallax = probe.lastParallax();
                packet.fps = 20.f;
                std::ofstream out(Narrow(argv[3]), std::ios::binary);
                out.write(reinterpret_cast<const char*>(&packet), sizeof(packet));
                out.write(reinterpret_cast<const char*>(moved.data), packet.pixelBytes);
                Check(static_cast<bool>(out), "offline preview data exported");
            }
        }
    }

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
