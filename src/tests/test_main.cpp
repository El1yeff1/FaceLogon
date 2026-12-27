#include "facelogon/core.hpp"
#include "facelogon_version.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failed = 0;
int g_passed = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        ++g_passed;
        return;
    }
    ++g_failed;
    std::cerr << "FAIL " << file << ":" << line << " " << expression << "\n";
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

std::filesystem::path sourceDir() {
    return std::filesystem::path(FACELOGON_SOURCE_DIR);
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::vector<float> unitVector(float first) {
    std::vector<float> values(facelogon::kDefaultEmbeddingDim, 0.f);
    values[0] = first;
    values[1] = 0.25f;
    CHECK(facelogon::l2Normalize(values));
    return values;
}

void testSidAndText() {
    CHECK(facelogon::isSafeSid("S-1-5-21-1000-2000-3000-1001"));
    CHECK(!facelogon::isSafeSid("S-1-5-21-1000-2000-3000-1001 "));
    CHECK(!facelogon::isSafeSid("S-1-5"));
    CHECK(!facelogon::isSafeSid("not-a-sid"));
    CHECK(!facelogon::isSafeSid("S-1-5-21-1;whoami"));
    CHECK(!facelogon::isSafeSid("S-1-5-"));

    const std::u16string wide = u"Alex-用户";
    std::string utf8;
    std::string error;
    CHECK(facelogon::utf8FromUtf16(wide, &utf8, &error));
    std::u16string round;
    CHECK(facelogon::utf16FromUtf8(utf8, &round, &error));
    CHECK(round == wide);

    const std::u16string grin{0xD83D, 0xDE00};
    CHECK(facelogon::utf8FromUtf16(grin, &utf8, &error));
    CHECK(facelogon::utf16FromUtf8(utf8, &round, &error));
    CHECK(round == grin);
    CHECK(!facelogon::utf16FromUtf8("\xff", &round, &error));

    const auto hex = facelogon::hexEncode(reinterpret_cast<const std::uint8_t*>("AB"), 2);
    CHECK(hex == "4142");
    std::vector<std::uint8_t> decoded;
    CHECK(facelogon::hexDecode(hex, &decoded, &error));
    CHECK(decoded.size() == 2 && decoded[0] == 'A' && decoded[1] == 'B');
    CHECK(!facelogon::hexDecode("abc", &decoded, &error));
    CHECK(!facelogon::hexDecode("zz", &decoded, &error));
}

void testEmbeddings() {
    auto a = unitVector(1.f);
    auto b = a;
    const float same = facelogon::cosineSimilarity(a, b);
    CHECK(std::fabs(same - 1.f) < 1e-5f);

    std::vector<float> orthogonal(facelogon::kDefaultEmbeddingDim, 0.f);
    orthogonal[2] = 1.f;
    CHECK(std::fabs(facelogon::cosineSimilarity(a, orthogonal)) < 1e-5f);

    std::vector<float> opposite = a;
    for (float& value : opposite) {
        value = -value;
    }
    CHECK(std::fabs(facelogon::cosineSimilarity(a, opposite) + 1.f) < 1e-5f);
    CHECK(facelogon::cosineSimilarity(a, std::vector<float>{}) == 0.f);
    CHECK(facelogon::cosineSimilarity(std::vector<float>{0.f, 0.f}, std::vector<float>{0.f, 0.f}) == 0.f);

    std::vector<float> averaged;
    std::string error;
    CHECK(facelogon::averageEmbeddings({a, a, a}, &averaged, &error));
    CHECK(std::fabs(facelogon::cosineSimilarity(averaged, a) - 1.f) < 1e-5f);
    CHECK(!facelogon::averageEmbeddings({}, &averaged, &error));
    CHECK(!facelogon::averageEmbeddings({a, std::vector<float>{1.f}}, &averaged, &error));

    std::vector<float> zeros{0.f, 0.f};
    CHECK(!facelogon::l2Normalize(zeros));

    const auto at = facelogon::decideMatch(0.363f, 0.363f, false, false);
    CHECK(at.accept && at.aboveThreshold && !at.livenessPassed);
    const auto below = facelogon::decideMatch(0.362f, 0.363f, true, false);
    CHECK(!below.accept && !below.aboveThreshold);
    const auto liveRequired = facelogon::decideMatch(0.90f, 0.363f, false, true);
    CHECK(!liveRequired.accept && liveRequired.aboveThreshold && liveRequired.livenessRequired);
    const auto liveOk = facelogon::decideMatch(0.90f, 0.363f, true, true);
    CHECK(liveOk.accept);
    const auto bad = facelogon::decideMatch(std::numeric_limits<float>::quiet_NaN(), 0.363f, true, false);
    CHECK(!bad.accept);

    std::vector<facelogon::GalleryEntry> gallery{
        {"S-1-5-21-1-2-3-10", a},
        {"S-1-5-21-1-2-3-11", orthogonal},
        {"not a sid", a},
    };
    const auto match = facelogon::matchGallery(a, gallery, 0.363f, false, false);
    CHECK(match.accepted);
    CHECK(match.index == 0);
    CHECK(match.score > 0.99f);

    // A different enrolled person is a match. The sign-in screen decides which
    // SIDs are allowed before it calls this; the gallery itself does not.
    const auto otherUser = facelogon::matchGallery(orthogonal, gallery, 0.363f, false, false);
    CHECK(otherUser.accepted);
    CHECK(otherUser.index == 1);
    CHECK(otherUser.score > 0.99f);

    std::vector<float> stranger(facelogon::kDefaultEmbeddingDim, 0.f);
    stranger[3] = 1.f;
    const auto miss = facelogon::matchGallery(stranger, gallery, 0.363f, false, false);
    CHECK(!miss.accepted);
    CHECK(miss.score < 0.363f);

    std::vector<float> weak = a;
    weak[0] *= 0.1f;
    // Not renormalized: still closer to a than to orthogonal, but may fall under the threshold.
    const auto weakMatch = facelogon::matchGallery(weak, gallery, 0.99f, true, true);
    CHECK(weakMatch.index == 0);
    CHECK(!weakMatch.accepted);

    const auto empty = facelogon::matchGallery(a, {}, 0.363f, true, false);
    CHECK(!empty.accepted && empty.index < 0);
}

void testLiveness() {
    facelogon::Point still[4] = {{100.f, 80.f}, {100.f, 80.f}, {100.f, 80.f}, {100.2f, 80.1f}};
    const auto held = facelogon::evaluateLiveness(still, 4, 640.f);
    CHECK(!held.passed);
    CHECK(held.samples == 4);

    facelogon::Point moved[4] = {{100.f, 80.f}, {108.f, 80.f}, {116.f, 86.f}, {124.f, 90.f}};
    const auto motion = facelogon::evaluateLiveness(moved, 4, 640.f);
    CHECK(motion.passed);
    CHECK(motion.motion > 0.f);

    CHECK(!facelogon::evaluateLiveness(moved, 2, 640.f).passed);
    CHECK(!facelogon::evaluateLiveness(moved, 4, 0.f).passed);
    CHECK(!facelogon::evaluateLiveness(nullptr, 4, 640.f).passed);
}

void testEmbeddingFileAndProfile() {
    const auto dir = std::filesystem::temp_directory_path() / "facelogon-unit-tests";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    CHECK(!ec);

    facelogon::EmbeddingFile file;
    file.sampleCount = 5;
    file.flags = facelogon::kEmbedFlagLiveness;
    file.values = unitVector(1.f);
    const auto path = dir / "embedding.bin";
    std::string error;
    CHECK(facelogon::saveEmbeddingFile(path.string(), file, &error));

    facelogon::EmbeddingFile loaded;
    CHECK(facelogon::loadEmbeddingFile(path.string(), &loaded, &error));
    CHECK(loaded.sampleCount == 5);
    CHECK((loaded.flags & facelogon::kEmbedFlagLiveness) != 0);
    CHECK(loaded.values.size() == file.values.size());
    CHECK(std::fabs(facelogon::cosineSimilarity(loaded.values, file.values) - 1.f) < 1e-6f);

    std::vector<std::uint8_t> bytes;
    CHECK(facelogon::saveEmbeddingBytes(file, &bytes, &error));
    CHECK(bytes.size() == 32 + file.values.size() * 4);
    bytes.push_back(0);
    CHECK(!facelogon::loadEmbeddingBytes(bytes.data(), bytes.size(), &loaded, &error));
    bytes.pop_back();
    bytes[0] = 'X';
    CHECK(!facelogon::loadEmbeddingBytes(bytes.data(), bytes.size(), &loaded, &error));
    CHECK(!facelogon::loadEmbeddingBytes(bytes.data(), 8, &loaded, &error));

    facelogon::UserProfile profile;
    profile.sid = "S-1-5-21-9-8-7-6";
    profile.name = "Alex";
    profile.domain = "G16";
    const std::string text = facelogon::formatProfile(profile);
    facelogon::UserProfile parsed;
    CHECK(facelogon::parseProfile(text, &parsed, &error));
    CHECK(parsed.sid == profile.sid);
    CHECK(parsed.name == "Alex");
    CHECK(parsed.domain == "G16");
    CHECK(parsed.qualified == "G16\\Alex");
    CHECK(facelogon::parseProfile(
        "version=1\nsid=S-1-5-21-1-2-3-4\nname=Alex\ndomain=PC\n", &parsed, &error));
    CHECK(parsed.domain == "PC");
    CHECK(!facelogon::parseProfile("version=1\nsid=S-1-5\nname=Alex\ndomain=PC\n", &parsed, &error));
    CHECK(!facelogon::parseProfile("version=2\nsid=S-1-5-21-1-2-3-4\nname=Alex\ndomain=PC\n", &parsed, &error));
    CHECK(!facelogon::parseProfile("version=1\nsid=S-1-5-21-1-2-3-4\nname=Bad\nName\ndomain=PC\n", &parsed, &error));
}

void testSecretAndCommit() {
    facelogon::SecretBlob blob;
    blob.name = u"user@outlook.com";
    blob.domain = u"MicrosoftAccount";
    blob.password = u"correct horse";
    blob.password.push_back(static_cast<char16_t>(0xD83D));
    blob.password.push_back(static_cast<char16_t>(0xDE00));
    std::vector<std::uint8_t> bytes;
    std::string error;
    CHECK(facelogon::packSecret(blob, &bytes, &error));
    facelogon::SecretBlob back;
    CHECK(facelogon::unpackSecret(bytes.data(), bytes.size(), &back, &error));
    CHECK(back.name == blob.name);
    CHECK(back.domain == blob.domain);
    CHECK(back.password == blob.password);
    bytes[0] ^= 0xff;
    CHECK(!facelogon::unpackSecret(bytes.data(), bytes.size(), &back, &error));
    facelogon::SecretBlob emptyPass;
    emptyPass.name = u"Alex";
    CHECK(!facelogon::packSecret(emptyPass, &bytes, &error));

    back.wipe();
    CHECK(back.password.empty());

    facelogon::EmbeddingFile embedding;
    embedding.sampleCount = 3;
    embedding.values = {0.5f, 0.5f, 0.5f, 0.5f};
    CHECK(facelogon::l2Normalize(embedding.values));
    std::vector<std::uint8_t> embeddingBytes;
    CHECK(facelogon::saveEmbeddingBytes(embedding, &embeddingBytes, &error));

    facelogon::CommitRequest request;
    request.flags = facelogon::kCommitWriteEmbedding | facelogon::kCommitWritePassword;
    request.sid = "S-1-5-21-4-5-6-7";
    request.name = u"Alex";
    request.domain = u"G16";
    request.password = u"pw";
    request.embeddingFile = embeddingBytes;
    std::vector<std::uint8_t> packed;
    CHECK(facelogon::packCommitRequest(request, &packed, &error));
    facelogon::CommitRequest unpacked;
    CHECK(facelogon::unpackCommitRequest(packed.data(), packed.size(), &unpacked, &error));
    CHECK(unpacked.sid == request.sid);
    CHECK(unpacked.password == request.password);
    CHECK(unpacked.embeddingFile == embeddingBytes);
    CHECK((unpacked.flags & facelogon::kCommitWritePassword) != 0);

    packed.push_back(1);
    CHECK(!facelogon::unpackCommitRequest(packed.data(), packed.size(), &unpacked, &error));
    request.sid = "S-1-5-21-4-5-6-7 & calc";
    CHECK(!facelogon::packCommitRequest(request, &packed, &error));

    facelogon::CommitResponse response;
    response.code = 0;
    response.message = "stored";
    CHECK(facelogon::packCommitResponse(response, &packed, &error));
    facelogon::CommitResponse responseBack;
    CHECK(facelogon::unpackCommitResponse(packed.data(), packed.size(), &responseBack, &error));
    CHECK(responseBack.code == 0);
    CHECK(responseBack.message == "stored");

    std::string wiped = "secret";
    facelogon::secureWipe(wiped);
    CHECK(wiped.empty());
}

void testKerbPack() {
    const std::u16string domain = u"PC";
    const std::u16string user = u"alex";
    const std::u16string password = u"secret";
    facelogon::PackedKerb packed;
    std::string error;
    CHECK(facelogon::packKerbInteractiveUnlockLogon(
        domain, user, password, facelogon::LogonMessageType::Interactive, &packed, &error));

    const std::uint16_t domainMax = static_cast<std::uint16_t>((domain.size() + 1) * 2);
    const std::uint16_t userMax = static_cast<std::uint16_t>((user.size() + 1) * 2);
    const std::uint16_t passMax = static_cast<std::uint16_t>((password.size() + 1) * 2);
    const std::uint32_t domainAt = facelogon::KerbPackLayout::kSize;
    const std::uint32_t userAt = domainAt + domainMax;
    const std::uint32_t passAt = userAt + userMax;
    CHECK(packed.bytes.size() == passAt + passMax);
    CHECK(packed.bytes.size() == 64u + 6u + 10u + 14u);

    CHECK(packed.bytes[0] == 2);
    CHECK(packed.bytes[facelogon::KerbPackLayout::kDomainLen] == 4);
    CHECK(packed.bytes[facelogon::KerbPackLayout::kDomainMax] == 6);
    CHECK(packed.bytes[facelogon::KerbPackLayout::kUserLen] == 8);
    CHECK(packed.bytes[facelogon::KerbPackLayout::kPassLen] == 12);

    std::uint64_t domainOffset = 0;
    for (int i = 0; i < 8; ++i) {
        domainOffset |= static_cast<std::uint64_t>(packed.bytes[facelogon::KerbPackLayout::kDomainBuf + i]) << (8 * i);
    }
    CHECK(domainOffset == domainAt);
    CHECK(packed.bytes[domainAt] == 'P' && packed.bytes[domainAt + 1] == 0);
    CHECK(packed.bytes[domainAt + 2] == 'C' && packed.bytes[domainAt + 3] == 0);
    CHECK(packed.bytes[domainAt + 4] == 0 && packed.bytes[domainAt + 5] == 0);

    std::u16string gotDomain;
    std::u16string gotUser;
    std::u16string gotPassword;
    facelogon::LogonMessageType type = facelogon::LogonMessageType::WorkstationUnlock;
    CHECK(facelogon::unpackKerbInteractiveUnlockLogon(
        packed.bytes.data(), packed.bytes.size(), &gotDomain, &gotUser, &gotPassword, &type, &error));
    CHECK(type == facelogon::LogonMessageType::Interactive);
    CHECK(gotDomain == domain);
    CHECK(gotUser == user);
    CHECK(gotPassword == password);

    CHECK(facelogon::packKerbInteractiveUnlockLogon(
        domain, user, password, facelogon::LogonMessageType::WorkstationUnlock, &packed, &error));
    CHECK(packed.bytes[0] == 7);
    CHECK(!facelogon::packKerbInteractiveUnlockLogon(
        domain, user, u"", facelogon::LogonMessageType::Interactive, &packed, &error));

    packed.wipe();
    CHECK(packed.bytes.empty());
}

void testHelperProtocol() {
    facelogon::HelperResult result;
    result.status = facelogon::HelperStatus::Probe;
    result.score = 0.81f;
    result.liveness = true;
    result.samples = 2;
    result.needed = 2;
    result.sid = "S-1-5-21-1-2-3-4";
    result.message = "ok\nline";
    result.embedding = {1.f, -2.f, 0.5f, 0.25f};

    const std::string noisy = "OpenCV noise\n" + facelogon::formatProgressLine(1, 2) + "\n" +
                              facelogon::formatHelperResult(result);
    const auto progress = facelogon::parseProgressLine(facelogon::formatProgressLine(1, 2));
    CHECK(progress.valid && progress.captured == 1 && progress.needed == 2);
    CHECK(!facelogon::parseProgressLine("not progress").valid);

    facelogon::HelperResult parsed;
    std::string error;
    CHECK(facelogon::parseHelperResult(noisy, &parsed, &error));
    CHECK(parsed.status == facelogon::HelperStatus::Probe);
    CHECK(parsed.liveness);
    CHECK(parsed.samples == 2);
    CHECK(parsed.sid == result.sid);
    CHECK(parsed.message == "ok line");
    CHECK(parsed.embedding.size() == result.embedding.size());
    for (std::size_t i = 0; i < result.embedding.size(); ++i) {
        CHECK(parsed.embedding[i] == result.embedding[i]);
    }
    CHECK(!facelogon::parseHelperResult("status=match\n", &parsed, &error));

    facelogon::HelperResult badSid = result;
    badSid.embedding.clear();
    badSid.sid = "S-1-5-21-1-2-3-4;bad";
    CHECK(!facelogon::parseHelperResult(facelogon::formatHelperResult(badSid), &parsed, &error));
}

// Five landmarks of a simple head model, turned and projected with a mild
// perspective. With flat set, every point lies on one plane, like a photo.
facelogon::Landmarks5 modelFace(double yawDeg, double pitchDeg, double rollDeg, double cx, double scale, bool flat) {
    const double model[5][3] = {{-0.5, 0.0, 0.0}, {0.5, 0.0, 0.0}, {0.0, 0.45, 0.45}, {-0.4, 0.95, 0.05}, {0.4, 0.95, 0.05}};
    const double pi = 3.14159265358979323846;
    const double y = yawDeg * pi / 180.0;
    const double p = pitchDeg * pi / 180.0;
    const double r = rollDeg * pi / 180.0;
    facelogon::Landmarks5 face;
    for (int i = 0; i < 5; ++i) {
        double x0 = model[i][0];
        double y0 = model[i][1];
        double z0 = flat ? 0.0 : model[i][2];
        const double x1 = x0 * std::cos(y) + z0 * std::sin(y);
        const double z1 = -x0 * std::sin(y) + z0 * std::cos(y);
        const double y2 = y0 * std::cos(p) - z1 * std::sin(p);
        const double z2 = y0 * std::sin(p) + z1 * std::cos(p);
        const double x3 = x1 * std::cos(r) - y2 * std::sin(r);
        const double y3 = x1 * std::sin(r) + y2 * std::cos(r);
        const double depth = 600.0 / (600.0 - z2 * scale);
        face.p[i].x = static_cast<float>(cx + scale * x3 * depth);
        face.p[i].y = static_cast<float>(240.0 + scale * y3 * depth);
    }
    return face;
}

void testMotionCheck() {
    const facelogon::LivenessConfig config;
    std::vector<facelogon::Landmarks5> turning;
    for (int i = 0; i < 20; ++i) {
        turning.push_back(modelFace(16.0 * i / 19.0, 0.0, 0.0, 320.0, 70.0, false));
    }
    const auto real = facelogon::evaluateMotion(turning, config);
    CHECK(real.passed);
    CHECK(!real.staticFace);
    CHECK(real.turn >= config.minTurn);
    CHECK(real.nonRigid >= config.minNonRigid);

    // A photo turned, tilted, rolled and moved: big landmark motion, but it
    // stays planar.
    std::vector<facelogon::Landmarks5> photo;
    for (int i = 0; i < 20; ++i) {
        photo.push_back(modelFace(25.0 * i / 19.0, 10.0 * i / 19.0, 3.0 * i / 20.0, 320.0 + 2.0 * i, 70.0 + i, true));
    }
    const auto flat = facelogon::evaluateMotion(photo, config);
    CHECK(!flat.passed);
    CHECK(flat.spread > config.minSpread);
    CHECK(flat.nonRigid < config.minNonRigid);

    std::vector<facelogon::Landmarks5> still(20, modelFace(0.0, 0.0, 0.0, 320.0, 70.0, false));
    const auto held = facelogon::evaluateMotion(still, config);
    CHECK(!held.passed);
    CHECK(held.staticFace);

    const std::vector<facelogon::Landmarks5> few(turning.begin(), turning.begin() + 4);
    CHECK(!facelogon::evaluateMotion(few, config).passed);

    std::vector<facelogon::Landmarks5> broken = turning;
    broken[3].p[2].x = std::numeric_limits<float>::quiet_NaN();
    CHECK(facelogon::evaluateMotion(broken, config).samples == 19);
}

void testPassiveAndVerdict() {
    facelogon::LivenessConfig config;
    config.challengeMode = 2;
    facelogon::PassiveTracker live;
    for (float score : {0.9f, 0.95f, 0.92f, 0.94f, 0.91f}) {
        live.add(score, config);
    }
    CHECK(live.passed(config));
    CHECK(!live.spoofed(config));

    facelogon::PassiveTracker broken;
    for (float score : {0.9f, 0.5f, 0.9f, 0.9f, 0.4f}) {
        broken.add(score, config);
    }
    CHECK(!broken.passed(config));
    CHECK(broken.bestRealStreak == 2);

    facelogon::PassiveTracker screen;
    for (int i = 0; i < config.spoofFrames; ++i) {
        screen.add(0.05f, config);
    }
    CHECK(screen.spoofed(config));
    CHECK(!screen.passed(config));
    CHECK(screen.meanScore() < 0.1f);

    facelogon::PassiveTracker nanScore;
    nanScore.add(std::numeric_limits<float>::quiet_NaN(), config);
    CHECK(nanScore.lastScore == 0.f);

    // Mean and floor over the whole scan, not only the best run.
    facelogon::PassiveTracker dipped;
    for (float score : {0.99f, 0.99f, 0.99f, 0.45f, 0.99f}) {
        dipped.add(score, config);
    }
    CHECK(!dipped.passed(config));
    facelogon::PassiveTracker lowMean;
    for (float score : {0.86f, 0.87f, 0.86f, 0.88f, 0.87f}) {
        lowMean.add(score, config);
    }
    CHECK(lowMean.bestRealStreak == 5);
    CHECK(!lowMean.passed(config));

    facelogon::LivenessEvidence good;
    good.passive = live;
    good.challengeUsed = true;
    good.challengePassed = true;
    good.planarity.verified = true;
    good.planarity.planar = false;
    good.depthHits = 1;
    good.frames = 30;
    CHECK(facelogon::decideLiveness(good, config).passed);

    auto flat = good;
    flat.planarity.planar = true;
    CHECK(!facelogon::decideLiveness(flat, config).passed);
    CHECK(std::string(facelogon::decideLiveness(flat, config).reason) == "planar_motion");
    auto unverified = good;
    unverified.planarity.verified = false;
    CHECK(std::string(facelogon::decideLiveness(unverified, config).reason) == "depth_unverified");
    auto noChallenge = good;
    noChallenge.challengePassed = false;
    CHECK(std::string(facelogon::decideLiveness(noChallenge, config).reason) == "challenge_failed");
    auto notAsked = good;
    notAsked.challengeUsed = false;
    CHECK(!facelogon::decideLiveness(notAsked, config).passed);
    auto framed = good;
    framed.screenFrameHits = config.screenFrames;
    CHECK(std::string(facelogon::decideLiveness(framed, config).reason) == "screen_detected");
    auto fake = good;
    fake.passive = screen;
    CHECK(std::string(facelogon::decideLiveness(fake, config).reason) == "spoof_suspected");
    auto moire = good;
    moire.moire = 0.9f;
    CHECK(!facelogon::decideLiveness(moire, config).passed);
    facelogon::LivenessConfig moireOff = config;
    moireOff.moireLimit = 0.f;
    CHECK(facelogon::decideLiveness(moire, moireOff).passed);
    facelogon::LivenessConfig relaxed = config;
    relaxed.challengeMode = 0;
    relaxed.requirePlanarity = false;
    relaxed.rejectScreenFrame = false;
    CHECK(facelogon::decideLiveness(notAsked, relaxed).passed);
    CHECK(!facelogon::decideLiveness(facelogon::LivenessEvidence{}, relaxed).passed);

    facelogon::LivenessConfig bad;
    bad.realThreshold = 2.f;
    bad.realFrames = 0;
    bad.spoofThreshold = std::numeric_limits<float>::quiet_NaN();
    bad.minTurn = -1.f;
    bad.realMean = 7.f;
    bad.challengeTimeMs = 5;
    bad.minParallax = std::numeric_limits<float>::infinity();
    bad.minTrackPoints = 0;
    bad.screenFrames = -3;
    const auto fixed = facelogon::sanitizeLivenessConfig(bad);
    const facelogon::LivenessConfig defaults;
    CHECK(fixed.realMean == defaults.realMean);
    CHECK(fixed.challengeTimeMs == defaults.challengeTimeMs);
    CHECK(fixed.minParallax == defaults.minParallax);
    CHECK(fixed.minTrackPoints == defaults.minTrackPoints);
    CHECK(fixed.screenFrames == defaults.screenFrames);
    CHECK(defaults.challengeMode == 3 && defaults.requirePlanarity && defaults.rejectScreenFrame);
    facelogon::LivenessConfig badMode;
    badMode.challengeMode = 7;
    badMode.passiveWindowMs = 50;
    badMode.passiveDepthHits = 0;
    CHECK(facelogon::sanitizeLivenessConfig(badMode).challengeMode == 2);
    CHECK(facelogon::sanitizeLivenessConfig(badMode).passiveWindowMs == defaults.passiveWindowMs);
    CHECK(facelogon::sanitizeLivenessConfig(badMode).passiveDepthHits == defaults.passiveDepthHits);
    CHECK(defaults.realMean >= 0.9f);
    CHECK(fixed.realThreshold == defaults.realThreshold);
    CHECK(fixed.realFrames == defaults.realFrames);
    CHECK(fixed.spoofThreshold == defaults.spoofThreshold);
    CHECK(fixed.minTurn == defaults.minTurn);
    facelogon::LivenessConfig tuned;
    tuned.realThreshold = 0.9f;
    tuned.realFrames = 5;
    CHECK(facelogon::sanitizeLivenessConfig(tuned).realThreshold == 0.9f);
    CHECK(facelogon::sanitizeLivenessConfig(tuned).realFrames == 5);
}

// Feature points on a curved face surface with a nose bump, or on a plane.
std::vector<std::array<double, 3>> faceCloud(bool flat) {
    std::vector<std::array<double, 3>> cloud;
    unsigned seed = 12345u;
    auto next = [&seed]() {
        seed = seed * 1103515245u + 12345u;
        return static_cast<double>((seed >> 8) & 0xFFFF) / 65535.0;
    };
    while (cloud.size() < 80) {
        const double x = next() * 1.6 - 0.8;
        const double y = next() * 1.8 - 0.6;
        const double rx = x / 0.95;
        const double ry = (y - 0.3) / 1.05;
        if (rx * rx + ry * ry >= 1.0) {
            continue;
        }
        double z = 0.6 * std::sqrt(1.0 - rx * rx - ry * ry);
        z += 0.35 * std::exp(-((x / 0.18) * (x / 0.18) + ((y - 0.4) / 0.35) * ((y - 0.4) / 0.35)));
        cloud.push_back({x, y, flat ? 0.0 : z});
    }
    return cloud;
}

std::vector<facelogon::Point> projectCloud(const std::vector<std::array<double, 3>>& cloud, double yawDeg, double pitchDeg,
                                           double distance, double jitter) {
    const double pi = 3.14159265358979323846;
    const double y = yawDeg * pi / 180.0;
    const double p = pitchDeg * pi / 180.0;
    std::vector<facelogon::Point> out;
    int index = 0;
    for (const auto& point : cloud) {
        const double x1 = point[0] * std::cos(y) + point[2] * std::sin(y);
        const double z1 = -point[0] * std::sin(y) + point[2] * std::cos(y);
        const double y2 = point[1] * std::cos(p) - z1 * std::sin(p);
        const double z2 = point[1] * std::sin(p) + z1 * std::cos(p);
        const double depth = distance / (distance - z2);
        // Small deterministic jitter, about the size of tracking noise.
        const double jx = jitter * std::sin(index * 12.9898);
        const double jy = jitter * std::cos(index * 78.233);
        ++index;
        out.push_back(facelogon::Point{static_cast<float>(320.0 + 70.0 * x1 * depth + jx),
                                       static_cast<float>(240.0 + 70.0 * y2 * depth + jy)});
    }
    return out;
}

void testPlanarity() {
    const facelogon::LivenessConfig config;

    // An exact homography is recovered.
    std::vector<facelogon::Point> grid;
    std::vector<facelogon::Point> warped;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            const double x = 100.0 + i * 20.0;
            const double y = 80.0 + j * 25.0;
            const double w = 0.0004 * x + 0.0002 * y + 1.0;
            grid.push_back(facelogon::Point{static_cast<float>(x), static_cast<float>(y)});
            warped.push_back(facelogon::Point{static_cast<float>((1.1 * x + 0.05 * y + 7.0) / w),
                                              static_cast<float>((-0.03 * x + 0.95 * y + 3.0) / w)});
        }
    }
    const auto fit = facelogon::fitHomography(grid, warped);
    CHECK(fit.ok);
    CHECK(fit.medianError < 0.01f);
    CHECK(!facelogon::fitHomography(std::vector<facelogon::Point>(3), std::vector<facelogon::Point>(3)).ok);

    const auto real = faceCloud(false);
    const auto flat = faceCloud(true);

    // A real head turned about 12 degrees: parallax well above the noise.
    const auto headFrom = projectCloud(real, 0.0, 0.0, 8.0, 0.25);
    const auto headTo = projectCloud(real, 12.0, 0.0, 8.0, -0.25);
    const auto head = facelogon::evaluatePlanarity(headFrom, headTo, 0.3f, 70.f, config);
    CHECK(head.verified);
    CHECK(!head.planar);

    const auto upFrom = projectCloud(real, 0.0, 0.0, 8.0, 0.25);
    const auto upTo = projectCloud(real, 0.0, -12.0, 8.0, -0.25);
    CHECK(!facelogon::evaluatePlanarity(upFrom, upTo, 0.3f, 70.f, config).planar);

    // A phone close to the camera turned 25 degrees: strong perspective, but
    // still one plane.
    const auto phoneFrom = projectCloud(flat, 0.0, 0.0, 4.0, 0.25);
    const auto phoneTo = projectCloud(flat, 25.0, 8.0, 4.0, -0.25);
    const auto phone = facelogon::evaluatePlanarity(phoneFrom, phoneTo, 0.3f, 70.f, config);
    CHECK(phone.verified);
    CHECK(phone.planar);

    // Too few points or no movement cannot be judged.
    const std::vector<facelogon::Point> few(headFrom.begin(), headFrom.begin() + 10);
    const std::vector<facelogon::Point> fewTo(headTo.begin(), headTo.begin() + 10);
    CHECK(!facelogon::evaluatePlanarity(few, fewTo, 0.3f, 70.f, config).verified);
    CHECK(!facelogon::evaluatePlanarity(headFrom, headFrom, 0.3f, 70.f, config).verified);
}

void testChallenge() {
    facelogon::LivenessConfig config;
    CHECK(facelogon::challengeFromRandom(0) == facelogon::Challenge::Left);
    CHECK(facelogon::challengeFromRandom(1) == facelogon::Challenge::Right);
    CHECK(facelogon::challengeFromRandom(5) == facelogon::Challenge::Up);
    facelogon::Challenge parsed = facelogon::Challenge::Up;
    CHECK(facelogon::parseChallenge("right", &parsed) && parsed == facelogon::Challenge::Right);
    CHECK(!facelogon::parseChallenge("down", &parsed));
    CHECK(std::string(facelogon::challengePrompt(facelogon::Challenge::Left)).find("LEFT") != std::string::npos);

    // yaw > 0 here turns the model face so the nose moves toward the image
    // right, which is the user's left in a camera image that is not mirrored.
    auto run = [&](facelogon::Challenge challenge, double yawPeak, double pitchPeak, const facelogon::LivenessConfig& cfg,
                   std::int64_t step) {
        facelogon::ChallengeTracker tracker(challenge, cfg);
        std::int64_t t = 0;
        for (int i = 0; i < 4; ++i) {
            tracker.add(modelFace(0.0, 0.0, 0.0, 320.0, 70.0, false), t);
            t += step;
        }
        for (int i = 1; i <= 8; ++i) {
            tracker.add(modelFace(yawPeak * i / 8.0, pitchPeak * i / 8.0, 0.0, 320.0, 70.0, false), t);
            t += step;
        }
        for (int i = 7; i >= 0; --i) {
            tracker.add(modelFace(yawPeak * i / 8.0, pitchPeak * i / 8.0, 0.0, 320.0, 70.0, false), t);
            t += step;
        }
        return tracker;
    };

    const auto left = run(facelogon::Challenge::Left, 14.0, 0.0, config, 60);
    CHECK(left.passed());
    CHECK(left.peak() >= config.challengeTurn);

    const auto right = run(facelogon::Challenge::Right, -14.0, 0.0, config, 60);
    CHECK(right.passed());

    // A small drift the wrong way is forgiven; a clear turn the other way is not.
    CHECK(!run(facelogon::Challenge::Left, -10.0, 0.0, config, 60).passed());
    CHECK(std::string(run(facelogon::Challenge::Left, -10.0, 0.0, config, 60).failure()).empty());
    const auto wrongWay = run(facelogon::Challenge::Left, -26.0, 0.0, config, 60);
    CHECK(!wrongWay.passed());
    CHECK(std::string(wrongWay.failure()) == "challenge_wrong_way");

    const auto tooSmall = run(facelogon::Challenge::Right, -3.0, 0.0, config, 60);
    CHECK(!tooSmall.passed());

    const auto up = run(facelogon::Challenge::Up, 0.0, 14.0, config, 60);
    CHECK(up.passed());
    const auto upButTurned = run(facelogon::Challenge::Up, 14.0, 0.0, config, 60);
    CHECK(!upButTurned.passed());

    const auto slow = run(facelogon::Challenge::Left, 14.0, 0.0, config, 600);
    CHECK(!slow.passed());
    CHECK(std::string(slow.failure()) == "challenge_timeout");

    facelogon::LivenessConfig mirrored = config;
    mirrored.cameraMirrored = true;
    CHECK(run(facelogon::Challenge::Right, 14.0, 0.0, mirrored, 60).passed());
    CHECK(!run(facelogon::Challenge::Left, 14.0, 0.0, mirrored, 60).passed());

    // Turned away and never back to the center.
    facelogon::ChallengeTracker stuck(facelogon::Challenge::Left, config);
    for (int i = 0; i < 4; ++i) {
        stuck.add(modelFace(0.0, 0.0, 0.0, 320.0, 70.0, false), i * 60);
    }
    for (int i = 0; i < 10; ++i) {
        stuck.add(modelFace(14.0, 0.0, 0.0, 320.0, 70.0, false), 300 + i * 60);
    }
    CHECK(stuck.state() == facelogon::ChallengeState::Returning);
    CHECK(!stuck.passed());

    const auto pose = facelogon::headPose(modelFace(0.0, 0.0, 0.0, 320.0, 70.0, false));
    CHECK(pose.valid);
    CHECK(std::fabs(pose.yaw) < 0.01f);
    CHECK(pose.pitch > 0.3f && pose.pitch < 0.7f);
}

void testScanTimeout() {
    CHECK(facelogon::kDefaultScanTimeoutSec == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(10) == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(25) == 25);
    CHECK(facelogon::sanitizeScanTimeoutSec(0) == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(2) == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(61) == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(-5) == 10);
    CHECK(facelogon::sanitizeScanTimeoutSec(4294967295LL) == 10);

    const facelogon::ScanBudget budget(10, 1000);
    CHECK(budget.limitMs() == 10000);
    CHECK(!budget.expired(1000));
    CHECK(!budget.expired(10999));
    CHECK(budget.expired(11000));
    CHECK(budget.expired(60000));
    CHECK(budget.remainingMs(1000) == 10000);
    CHECK(budget.remainingMs(6000) == 5000);
    CHECK(budget.remainingMs(20000) == 0);

    const facelogon::ScanBudget broken(0, 0);
    CHECK(broken.limitMs() == 10000);

    // The watchdog only adds a short grace period on top of the scan time.
    CHECK(facelogon::scanWatchdogMs(10) == 10000 + facelogon::kScanWatchdogGraceMs);
    CHECK(facelogon::scanWatchdogMs(10) <= 12000);
    CHECK(facelogon::scanWatchdogMs(999) == facelogon::scanWatchdogMs(10));

    // A loop that runs frames until the budget is up stops at 10 seconds,
    // and the head-movement challenge fits inside that time.
    std::int64_t now = 0;
    int frames = 0;
    while (!budget.expired(1000 + now)) {
        now += 90;
        ++frames;
    }
    CHECK(now >= 10000 && now < 10090);
    CHECK(frames > 100);
    const facelogon::LivenessConfig config;
    CHECK(config.challengeTimeMs < budget.limitMs());
}

void testScanAnimation() {
    using facelogon::OverlayGlyph;
    using facelogon::OverlayPhase;
    const facelogon::OverlayTiming timing;
    CHECK(timing.maxScanMs > facelogon::kDefaultScanTimeoutSec * 1000);
    CHECK(facelogon::easeOutCubic(0.f) == 0.f && facelogon::easeOutCubic(1.f) == 1.f);
    CHECK(facelogon::easeInCubic(0.f) == 0.f && facelogon::easeInCubic(2.f) == 1.f);
    CHECK(facelogon::easeOutCubic(0.5f) > 0.5f && facelogon::easeInCubic(0.5f) < 0.5f);

    // Idle: nothing to draw, results are ignored.
    facelogon::ScanAnimation idle;
    CHECK(!idle.active());
    CHECK(!idle.frame(0).visible);
    idle.finish(true, 10);
    idle.hide(20);
    CHECK(idle.phase() == OverlayPhase::Hidden);
    CHECK(!idle.frame(30).visible);

    // Success: slides down, scans, shows the check, slides up, hides.
    facelogon::ScanAnimation ok;
    ok.start(1000);
    auto f = ok.frame(1000);
    CHECK(f.visible && f.phase == OverlayPhase::Entering && f.slide == 0.f);
    f = ok.frame(1000 + timing.enterMs / 2);
    CHECK(f.slide > 0.5f && f.slide < 1.f);
    f = ok.frame(1000 + timing.enterMs);
    CHECK(f.phase == OverlayPhase::Scanning && f.slide == 1.f && f.glyph == OverlayGlyph::Scan);
    const float spinA = ok.frame(2000).spin;
    const float spinB = ok.frame(2200).spin;
    CHECK(spinA != spinB && spinA >= 0.f && spinA < 360.f);
    f = ok.frame(3000);
    CHECK(f.pulse >= 0.f && f.pulse <= 1.f && f.morph == 0.f && f.shake == 0.f);
    ok.finish(true, 4000);
    CHECK(ok.phase() == OverlayPhase::Result && ok.glyph() == OverlayGlyph::Success);
    f = ok.frame(4000 + timing.morphMs / 2);
    CHECK(f.morph > 0.f && f.morph < 1.f && f.slide == 1.f && f.shake == 0.f);
    f = ok.frame(4000 + timing.morphMs);
    CHECK(f.morph == 1.f);
    const std::int64_t leaveAt = 4000 + timing.morphMs + timing.holdMs;
    CHECK(ok.frame(leaveAt - 1).phase == OverlayPhase::Result);
    f = ok.frame(leaveAt + timing.leaveMs / 2);
    CHECK(f.phase == OverlayPhase::Leaving && f.slide > 0.f && f.slide < 1.f && f.glyph == OverlayGlyph::Success);
    CHECK(f.morph == 1.f);
    f = ok.frame(leaveAt + timing.leaveMs);
    CHECK(!f.visible && ok.phase() == OverlayPhase::Hidden && !ok.timedOut());
    ok.finish(false, leaveAt + timing.leaveMs + 10);
    CHECK(ok.phase() == OverlayPhase::Hidden);

    // Failure: red cross with a shake that settles, held a little longer.
    facelogon::ScanAnimation bad;
    bad.start(0);
    bad.frame(timing.enterMs + 10);
    bad.finish(false, 2000);
    CHECK(bad.glyph() == OverlayGlyph::Failure);
    float biggest = 0.f;
    for (std::int64_t t = 2000; t < 2000 + timing.morphMs + timing.shakeMs; t += 8) {
        biggest = std::max(biggest, std::fabs(bad.frame(t).shake));
    }
    CHECK(biggest > 0.02f && biggest < 0.07f);
    CHECK(bad.frame(2000 + timing.morphMs / 2 + timing.shakeMs).shake == 0.f);
    const std::int64_t badLeave = 2000 + timing.morphMs + timing.holdMs + timing.shakeMs;
    CHECK(bad.frame(badLeave - 1).phase == OverlayPhase::Result);
    CHECK(bad.frame(badLeave + 1).phase == OverlayPhase::Leaving);
    CHECK(!bad.frame(badLeave + timing.leaveMs).visible);

    // Timeout: no result ever arrives, so it fails on its own.
    facelogon::OverlayTiming shortScan;
    shortScan.maxScanMs = 10000;
    facelogon::ScanAnimation lost(shortScan);
    lost.start(500);
    CHECK(lost.frame(10499).phase == OverlayPhase::Scanning);
    f = lost.frame(10500);
    CHECK(f.phase == OverlayPhase::Result && f.glyph == OverlayGlyph::Failure && lost.timedOut());
    CHECK(!lost.frame(10500 + 20000).visible);
    CHECK(!lost.active());

    // A frame long after the timeout still ends hidden in one step.
    facelogon::ScanAnimation stalled(shortScan);
    stalled.start(0);
    CHECK(!stalled.frame(60000).visible);
    CHECK(stalled.timedOut());

    // Result while still sliding down keeps sliding down.
    facelogon::ScanAnimation quick;
    quick.start(0);
    quick.finish(true, 50);
    f = quick.frame(100);
    CHECK(f.phase == OverlayPhase::Result && f.slide > 0.f && f.slide < 1.f);
    CHECK(quick.frame(timing.enterMs + 1).slide == 1.f);

    // Hide during a scan slides up from where it is, without a result.
    facelogon::ScanAnimation away;
    away.start(0);
    away.frame(timing.enterMs);
    away.hide(1000);
    f = away.frame(1000);
    CHECK(f.phase == OverlayPhase::Leaving && f.slide == 1.f && f.morph == 0.f && f.glyph == OverlayGlyph::Scan);
    away.finish(true, 1010);
    CHECK(away.phase() == OverlayPhase::Leaving);
    CHECK(!away.frame(1000 + timing.leaveMs).visible);

    // Starting again while leaving comes back down from the current spot.
    facelogon::ScanAnimation again;
    again.start(0);
    again.frame(timing.enterMs);
    again.hide(1000);
    const float partway = again.frame(1000 + timing.leaveMs / 2).slide;
    again.start(1000 + timing.leaveMs / 2);
    f = again.frame(1000 + timing.leaveMs / 2);
    CHECK(f.phase == OverlayPhase::Entering && std::fabs(f.slide - partway) < 0.05f);
    CHECK(again.frame(1000 + timing.leaveMs / 2 + timing.enterMs).phase == OverlayPhase::Scanning);

    // Clicking again during the result restarts the scan.
    facelogon::ScanAnimation retry;
    retry.start(0);
    retry.frame(timing.enterMs);
    retry.finish(false, 1000);
    retry.frame(1100);
    retry.start(1200);
    f = retry.frame(1200);
    CHECK(f.glyph == OverlayGlyph::Scan && f.slide == 1.f && f.phase == OverlayPhase::Scanning);

    retry.reset();
    CHECK(!retry.active() && !retry.frame(1300).visible);

    // Bad timing values fall back to the defaults.
    facelogon::OverlayTiming broken;
    broken.enterMs = -5;
    broken.maxScanMs = 0;
    facelogon::ScanAnimation fixed(broken);
    fixed.start(0);
    CHECK(fixed.frame(timing.enterMs / 2).slide < 1.f);
    CHECK(fixed.frame(timing.maxScanMs - 1).phase == OverlayPhase::Scanning);
}

// Scores and depth numbers in the style of the real sign-in log.
facelogon::LivenessEvidence passiveEvidence(float score, int frames, bool depthVerified, bool planar, int depthHits) {
    const facelogon::LivenessConfig config;
    facelogon::LivenessEvidence evidence;
    for (int i = 0; i < frames; ++i) {
        evidence.passive.add(score, config);
    }
    evidence.frames = frames;
    evidence.planarity.verified = depthVerified;
    evidence.planarity.planar = planar;
    evidence.planarity.parallax = planar ? 0.0043f : 0.0288f;
    evidence.depthHits = depthHits;
    return evidence;
}

void testPassiveFirst() {
    using facelogon::PassiveStep;
    facelogon::LivenessConfig config;
    CHECK(config.challengeMode == 3);
    config.challengeMode = 1;

    // A live face that moved a little: passes without any prompt.
    auto live = passiveEvidence(0.998f, 12, true, false, 2);
    CHECK(facelogon::passiveStep(live, config, 400) == PassiveStep::Pass);
    CHECK(facelogon::decideLiveness(live, config).passed);

    // One depth hit is not enough without a head movement.
    auto once = passiveEvidence(0.998f, 12, true, false, 1);
    CHECK(facelogon::passiveStep(once, config, 400) == PassiveStep::Wait);
    CHECK(!facelogon::decideLiveness(once, config).passed);

    // Live-looking but too still to see depth: ask after the window.
    auto still = passiveEvidence(0.995f, 20, false, false, 0);
    CHECK(facelogon::passiveStep(still, config, config.passiveWindowMs - 1) == PassiveStep::Wait);
    CHECK(facelogon::passiveStep(still, config, config.passiveWindowMs) == PassiveStep::NeedChallenge);

    // Flat movement never passes; it leads to the head movement instead.
    auto flat = passiveEvidence(0.997f, 20, true, true, 0);
    CHECK(facelogon::passiveStep(flat, config, 300) == PassiveStep::Wait);
    CHECK(facelogon::passiveStep(flat, config, 2000) == PassiveStep::NeedChallenge);
    CHECK(!facelogon::decideLiveness(flat, config).passed);

    // The phone attempts from the log: the models score them far below live.
    for (float phone : {0.0f, 0.12f}) {
        auto shown = passiveEvidence(phone, 10, true, false, 3);
        CHECK(facelogon::passiveStep(shown, config, 500) == PassiveStep::Fail);
        CHECK(!facelogon::decideLiveness(shown, config).passed);
    }
    auto mixed = passiveEvidence(0.533f, 12, true, false, 3);
    CHECK(facelogon::passiveStep(mixed, config, 2000) == PassiveStep::Wait);
    CHECK(!facelogon::decideLiveness(mixed, config).passed);

    // A screen edge ends it at once.
    auto framed = live;
    framed.screenFrameHits = config.screenFrames;
    CHECK(facelogon::passiveStep(framed, config, 400) == PassiveStep::Fail);

    // Challenge always on: the passive result alone is not enough.
    facelogon::LivenessConfig always = config;
    always.challengeMode = 2;
    CHECK(facelogon::passiveStep(live, always, 400) == PassiveStep::NeedChallenge);
    CHECK(!facelogon::decideLiveness(live, always).passed);
    auto asked = live;
    asked.challengeUsed = true;
    asked.challengePassed = true;
    CHECK(facelogon::decideLiveness(asked, always).passed);

    // Fallback asked and failed: no pass even with good depth.
    auto askedFailed = live;
    askedFailed.challengeUsed = true;
    askedFailed.challengePassed = false;
    CHECK(!facelogon::decideLiveness(askedFailed, config).passed);
    CHECK(std::string(facelogon::decideLiveness(askedFailed, config).reason) == "challenge_failed");
    // Fallback asked and passed with one depth hit during the movement.
    auto askedPassed = once;
    askedPassed.challengeUsed = true;
    askedPassed.challengePassed = true;
    CHECK(facelogon::decideLiveness(askedPassed, config).passed);

    // Challenge off: still never asks, waits for depth until the time is up.
    facelogon::LivenessConfig off = config;
    off.challengeMode = 0;
    CHECK(facelogon::passiveStep(still, off, 5000) == PassiveStep::Wait);
    CHECK(facelogon::passiveStep(live, off, 400) == PassiveStep::Pass);

    // The genuine scores logged on this PC stay well above the average and
    // floor; the phone attempts stay well below.
    for (float genuineMin : {0.915f, 0.928f, 0.955f}) {
        facelogon::PassiveTracker t;
        for (int i = 0; i < 10; ++i) {
            t.add(i == 4 ? genuineMin : 0.99f, config);
        }
        CHECK(t.passed(config));
    }
}

void testFaceSamples() {
    CHECK(facelogon::kMaxFaceSamples == 3);
    CHECK(facelogon::faceSampleFileName(0) == "embedding.bin");
    CHECK(facelogon::faceSampleFileName(1) == "embedding-2.bin");
    CHECK(facelogon::faceSampleFileName(2) == "embedding-3.bin");
    CHECK(facelogon::faceSampleFileName(3).empty());
    CHECK(facelogon::faceSampleFileName(-1).empty());

    CHECK(facelogon::nextFreeSampleSlot({}) == 0);
    CHECK(facelogon::nextFreeSampleSlot({true}) == 1);
    CHECK(facelogon::nextFreeSampleSlot({true, false, true}) == 1);
    CHECK(facelogon::nextFreeSampleSlot({true, true, true}) == -1);

    CHECK(facelogon::parseEnrollMarkerSamples("enrolled=1\r\nversion=1\r\n") == 1);
    CHECK(facelogon::parseEnrollMarkerSamples(facelogon::formatEnrollMarker(2)) == 2);
    CHECK(facelogon::parseEnrollMarkerSamples(facelogon::formatEnrollMarker(7)) == 3);
    CHECK(facelogon::parseEnrollMarkerSamples("enrolled=1\nsamples=9\n") == 3);
    CHECK(facelogon::parseEnrollMarkerSamples("samples=x\n") == 1);

    // Best score across every sample of an account wins.
    std::vector<float> probe(facelogon::kDefaultEmbeddingDim, 0.f);
    probe[0] = 1.f;
    std::vector<float> glasses(facelogon::kDefaultEmbeddingDim, 0.f);
    glasses[0] = 0.9f;
    glasses[1] = 0.436f;
    std::vector<float> plain(facelogon::kDefaultEmbeddingDim, 0.f);
    plain[1] = 1.f;
    std::vector<float> other(facelogon::kDefaultEmbeddingDim, 0.f);
    other[0] = 0.3f;
    other[2] = 0.954f;
    facelogon::l2Normalize(glasses);
    facelogon::l2Normalize(other);
    std::vector<facelogon::GalleryEntry> gallery = {
        {"S-1-5-21-1-2-3-1001", plain},
        {"S-1-5-21-1-2-3-1002", other},
        {"S-1-5-21-1-2-3-1001", glasses},
    };
    const auto match = facelogon::matchGallery(probe, gallery, facelogon::kDefaultThreshold, true, true);
    CHECK(match.accepted);
    CHECK(match.index == 2);
    CHECK(gallery[static_cast<std::size_t>(match.index)].sid == "S-1-5-21-1-2-3-1001");
    CHECK(!facelogon::matchGallery(probe, gallery, facelogon::kDefaultThreshold, false, true).accepted);

    facelogon::EmbeddingFile file;
    file.sampleCount = 5;
    file.values = glasses;
    std::vector<std::uint8_t> bytes;
    std::string error;
    CHECK(facelogon::saveEmbeddingBytes(file, &bytes, &error));

    facelogon::CommitRequest add;
    add.flags = facelogon::kCommitAddSample;
    add.sid = "S-1-5-21-1-2-3-1001";
    add.embeddingFile = bytes;
    std::vector<std::uint8_t> packed;
    CHECK(facelogon::packCommitRequest(add, &packed, &error));
    facelogon::CommitRequest unpacked;
    CHECK(facelogon::unpackCommitRequest(packed.data(), packed.size(), &unpacked, &error));
    CHECK(unpacked.flags == facelogon::kCommitAddSample);
    CHECK(unpacked.embeddingFile == bytes);

    facelogon::CommitRequest empty = add;
    empty.embeddingFile.clear();
    CHECK(!facelogon::packCommitRequest(empty, &packed, &error));

    facelogon::CommitRequest mixed = add;
    mixed.flags = facelogon::kCommitAddSample | facelogon::kCommitWriteEmbedding;
    CHECK(!facelogon::packCommitRequest(mixed, &packed, &error));

    facelogon::CommitRequest clear;
    clear.flags = facelogon::kCommitClearExtraSamples;
    clear.sid = "S-1-5-21-1-2-3-1001";
    CHECK(facelogon::packCommitRequest(clear, &packed, &error));
    CHECK(facelogon::unpackCommitRequest(packed.data(), packed.size(), &unpacked, &error));
    CHECK(unpacked.flags == facelogon::kCommitClearExtraSamples);
}

void testLivenessResultFields() {
    facelogon::HelperResult result;
    result.status = facelogon::HelperStatus::Probe;
    result.liveness = false;
    result.passive = true;
    result.motion = false;
    result.realScore = 0.875f;
    result.turn = 0.031f;
    result.message = "no_motion";
    result.challenge = true;
    result.depth = false;
    result.screen = true;
    result.parallax = 0.0125f;
    result.challengeAsked = "up";
    facelogon::HelperResult parsed;
    std::string error;
    CHECK(facelogon::parseHelperResult(facelogon::formatHelperResult(result), &parsed, &error));
    CHECK(!parsed.liveness);
    CHECK(parsed.passive);
    CHECK(!parsed.motion);
    CHECK(std::fabs(parsed.realScore - 0.875f) < 1e-4f);
    CHECK(std::fabs(parsed.turn - 0.031f) < 1e-4f);
    CHECK(parsed.message == "no_motion");
    CHECK(parsed.challenge);
    CHECK(!parsed.depth);
    CHECK(parsed.screen);
    CHECK(std::fabs(parsed.parallax - 0.0125f) < 1e-4f);
    CHECK(parsed.challengeAsked == "up");

    // Output from an older helper has no liveness detail lines.
    CHECK(facelogon::parseHelperResult("FACELOGON_RESULT 1\nstatus=probe\nliveness=1\n", &parsed, &error));
    CHECK(parsed.liveness);
    CHECK(!parsed.passive);
    CHECK(parsed.realScore == 0.f);
}

void testProductFilesAgree() {
    const auto root = sourceDir();
    const std::string header = readFile(root / "src" / "facelogon_version.h");
    const std::string install = readFile(root / "install.ps1");
    const std::string uninstall = readFile(root / "uninstall.ps1");
    const std::string nsi = readFile(root / "installer" / "FaceLogon.nsi");
    const std::string readme = readFile(root / "README.md");
    CHECK(header.find(FACELOGON_CLSID_STRING) != std::string::npos);
    CHECK(header.find(FACELOGON_VERSION_STR) != std::string::npos);
    CHECK(std::string(FACELOGON_VERSION_STR) == "1.3.0");
    CHECK(std::string(FACELOGON_NAME) == "FaceLogon");
    for (const std::string& text : {install, uninstall, nsi, readme}) {
        CHECK(text.find(FACELOGON_CLSID_STRING) != std::string::npos);
        CHECK(text.find(FACELOGON_VERSION_STR) != std::string::npos);
        CHECK(text.find("FaceLogon") != std::string::npos);
    }
    CHECK(install.find("Credential Providers") != std::string::npos);
    CHECK(uninstall.find("Credential Providers") != std::string::npos);
    CHECK(nsi.find("Uninstall") != std::string::npos);
    CHECK(readme.find("Safe Mode") != std::string::npos);
    CHECK(nsi.find("\"RequireLiveness\" 1") != std::string::npos);
    CHECK(nsi.find("\"ScanTimeoutSeconds\" 10") != std::string::npos);
    CHECK(nsi.find("\"ShowScanAnimation\" 1") != std::string::npos);
    CHECK(install.find("'ShowScanAnimation' -PropertyType DWord -Value 1") != std::string::npos);
    CHECK(install.find("'RequireLiveness' -PropertyType DWord -Value 1") != std::string::npos);
    const std::string build = readFile(root / "build.ps1");
    CHECK(build.find("minifasnet_v2.onnx") != std::string::npos);
    CHECK(build.find("minifasnet_v1se.onnx") != std::string::npos);
    const std::string notice = readFile(root / "NOTICE");
    CHECK(notice.find("Silent-Face-Anti-Spoofing") != std::string::npos);
    CHECK(notice.find("deepface_models") != std::string::npos);
    CHECK(readme.find("WinRE") != std::string::npos || readme.find("Windows Recovery") != std::string::npos);
}

void testUtfEdgeCases() {
    std::string utf8;
    std::u16string utf16;
    std::string error;

    // Characters outside the BMP survive a round trip as a surrogate pair.
    CHECK(facelogon::utf8FromUtf16(u"\U0001F600", &utf8, &error));
    CHECK(utf8 == "\xF0\x9F\x98\x80");
    CHECK(facelogon::utf16FromUtf8(utf8, &utf16, &error));
    CHECK(utf16 == u"\U0001F600");

    // Unpaired surrogates, encoded surrogates, overlong and truncated input fail.
    CHECK(!facelogon::utf8FromUtf16(std::u16string(1, char16_t(0xD800)), &utf8, &error));
    CHECK(utf8.empty());
    CHECK(!facelogon::utf8FromUtf16(std::u16string(1, char16_t(0xDC00)), &utf8, &error));
    CHECK(!facelogon::utf16FromUtf8("\xED\xA0\x80", &utf16, &error));
    CHECK(!facelogon::utf16FromUtf8("\xC0\xAF", &utf16, &error));
    CHECK(!facelogon::utf16FromUtf8("\xE2\x82", &utf16, &error));
    CHECK(utf16.empty());
}

void testHexEdgeCases() {
    std::vector<std::uint8_t> bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(i));
    }
    const std::string hex = facelogon::hexEncode(bytes.data(), bytes.size());
    CHECK(hex.size() == 512);

    std::vector<std::uint8_t> decoded;
    std::string error;
    CHECK(facelogon::hexDecode(hex, &decoded, &error));
    CHECK(decoded == bytes);
    CHECK(facelogon::hexDecode("ABff", &decoded, &error));
    CHECK(decoded.size() == 2 && decoded[0] == 0xAB && decoded[1] == 0xFF);
    CHECK(facelogon::hexDecode("", &decoded, &error));
    CHECK(decoded.empty());
    CHECK(!facelogon::hexDecode("00", nullptr, &error));
}

void testSidLimits() {
    CHECK(facelogon::isSafeSid("S-1-5-18"));
    CHECK(!facelogon::isSafeSid(""));
    CHECK(!facelogon::isSafeSid("S-1-5--18"));
    CHECK(!facelogon::isSafeSid("S-1-5-18-"));
    CHECK(!facelogon::isSafeSid("s-1-5-18"));
    CHECK(!facelogon::isSafeSid("S-1-5-21\\..\\x"));
    CHECK(facelogon::isSafeSid("S-1-" + std::string(180, '1')));
    CHECK(!facelogon::isSafeSid("S-1-" + std::string(181, '1')));
}


void testAntiSpoofV12() {
    facelogon::LivenessConfig cfg;
    cfg.challengeMode = 2;
    CHECK(cfg.challengeMode == 2);
    CHECK(cfg.realFrames == 5);
    CHECK(cfg.realThreshold >= 0.85f);
    CHECK(cfg.minModelScore >= 0.75f);
    CHECK(cfg.moireLimit > 0.f);

    // Dual-model consensus: both V2 and V1SE must pass minModelScore individually.
    CHECK(facelogon::combineAntispoofScores(0.95f, 0.92f, cfg) > 0.90f);
    CHECK(facelogon::combineAntispoofScores(0.99f, 0.60f, cfg) <= 0.60f);
    CHECK(facelogon::combineAntispoofScores(0.55f, 0.98f, cfg) <= 0.55f);

    // Face size / distance bounds: blocks close-up phone filling the frame.
    const auto normal = facelogon::evaluateFaceSize(200.f, 120.f, 180.f, 200.f, 640.f, 480.f, cfg);
    CHECK(normal.ok && !normal.tooClose && !normal.tooFar);

    const auto phoneClose = facelogon::evaluateFaceSize(90.f, 40.f, 360.f, 360.f, 640.f, 480.f, cfg);
    CHECK(!phoneClose.ok && phoneClose.tooClose);

    const auto clipped = facelogon::evaluateFaceSize(1.f, 20.f, 280.f, 270.f, 640.f, 480.f, cfg);
    CHECK(!clipped.ok && clipped.tooClose && clipped.clipped);

    const auto tooFar = facelogon::evaluateFaceSize(290.f, 210.f, 40.f, 45.f, 640.f, 480.f, cfg);
    CHECK(!tooFar.ok && tooFar.tooFar);

    // Sudden screen illumination jump.
    const auto steady = facelogon::evaluateBrightnessJump({100.f, 102.f, 101.f, 104.f, 103.f}, cfg.maxBrightnessJump);
    CHECK(!steady.jumpDetected);
    const auto flash = facelogon::evaluateBrightnessJump({80.f, 82.f, 81.f, 140.f, 145.f}, cfg.maxBrightnessJump);
    CHECK(flash.jumpDetected && flash.maxDelta >= 55.f);

    // Verdict enforcement: close-up face rejected even if passive + challenge passed.
    facelogon::LivenessEvidence ev;
    for (int i = 0; i < 6; ++i) {
        ev.passive.add(0.95f, cfg);
    }
    ev.challengeUsed = true;
    ev.challengePassed = true;
    ev.planarity.verified = true;
    ev.planarity.planar = false;
    ev.depthHits = 2;
    ev.frames = 10;
    CHECK(facelogon::decideLiveness(ev, cfg).passed);

    auto closeEv = ev;
    closeEv.tooCloseHits = 6;
    const auto closeVerdict = facelogon::decideLiveness(closeEv, cfg);
    CHECK(!closeVerdict.passed && !closeVerdict.faceSizeOk);
    CHECK(std::string(closeVerdict.reason) == "face_too_close");

    auto moireEv = ev;
    moireEv.moire = 0.42f;
    CHECK(!facelogon::decideLiveness(moireEv, cfg).passed);
    CHECK(std::string(facelogon::decideLiveness(moireEv, cfg).reason) == "screen_detected");

    // Without active challenge, default v1.3.0 config MUST NOT pass.
    auto noChal = ev;
    noChal.challengeUsed = false;
    noChal.challengePassed = false;
    CHECK(!facelogon::decideLiveness(noChal, cfg).passed);
    CHECK(std::string(facelogon::decideLiveness(noChal, cfg).reason) == "challenge_failed");
}

facelogon::LivenessEvidence adaptiveEvidence(float v2 = 0.98f, float v1se = 0.97f, int frames = 5) {
    facelogon::LivenessConfig config;
    config.naturalLiveness = false;
    facelogon::LivenessEvidence e;
    for (int i = 0; i < frames; ++i) {
        ++e.frames;
        e.passive.add(facelogon::combineAntispoofScores(v2, v1se, config), config);
        facelogon::recordAdaptiveScores(e, config, true, v2, v1se);
        if (i % 2 == 0) {
            ++e.screenChecks;
        }
        ++e.moireChecks;
    }
    return e;
}

void testAdaptiveChallenge() {
    using facelogon::PassiveStep;
    facelogon::LivenessConfig config;
    config.naturalLiveness = false;
    CHECK(config.challengeMode == 3);

    const auto confident = adaptiveEvidence();
    CHECK(!facelogon::adaptiveSuspicious(confident, config));
    CHECK(facelogon::passiveStep(confident, config, 400) == PassiveStep::Pass);
    const auto verdict = facelogon::decideLiveness(confident, config);
    CHECK(verdict.passed);
    CHECK(!verdict.depth);

    const auto early = adaptiveEvidence(0.98f, 0.97f, 4);
    CHECK(!facelogon::decideLiveness(early, config).passed);
    CHECK(facelogon::passiveStep(early, config, 200) == PassiveStep::Wait);
    CHECK(!facelogon::decideLiveness(facelogon::LivenessEvidence{}, config).passed);

    std::vector<facelogon::LivenessEvidence> suspicious;
    suspicious.push_back(adaptiveEvidence(0.90f, 0.79f));
    suspicious.push_back(adaptiveEvidence(0.99f, 0.79f));
    suspicious.push_back(adaptiveEvidence(1.0f, 0.74f));
    { auto e = confident; e.screenFrameHits = 2; suspicious.push_back(e); }
    { auto e = confident; e.moire = 0.26f; suspicious.push_back(e); }
    { auto e = confident; e.tooCloseHits = 2; suspicious.push_back(e); }
    { auto e = confident; e.tooFarHits = 2; suspicious.push_back(e); }
    { auto e = confident; e.brightnessJump = true; suspicious.push_back(e); }
    { auto e = confident; e.uncertain = true; suspicious.push_back(e); }
    {
        auto e = confident;
        e.planarity.verified = true;
        e.planarity.planar = true;
        e.planarHits = 3;
        suspicious.push_back(e);
    }
    for (auto e : suspicious) {
        CHECK(facelogon::adaptiveSuspicious(e, config));
        CHECK(!facelogon::decideLiveness(e, config).passed);
        if (e.passive.passed(config)) {
            CHECK(facelogon::passiveStep(e, config, 400) == PassiveStep::NeedChallenge);
        } else {
            CHECK(facelogon::passiveStep(e, config, config.passiveWindowMs) == PassiveStep::NeedChallenge);
        }

        // Once asked, the challenge and its depth check must both pass.
        e.challengeUsed = true;
        CHECK(!facelogon::decideLiveness(e, config).passed);
        CHECK(facelogon::passiveStep(e, config, 500) == PassiveStep::NeedChallenge);
        e.challengePassed = true;
        e.planarity = facelogon::PlanarityResult{};
        e.depthHits = 0;
        CHECK(!facelogon::decideLiveness(e, config).passed);
        e.planarity.verified = true;
        e.planarity.planar = false;
        e.depthHits = 1;
        CHECK(facelogon::decideLiveness(e, config).passed == e.passive.passed(config));
        e.planarity.planar = true;
        CHECK(!facelogon::decideLiveness(e, config).passed);
    }

    // Clear spoofs are rejected even after a completed challenge.
    std::vector<facelogon::LivenessEvidence> rejected;
    rejected.push_back(adaptiveEvidence(0.10f, 0.12f, 8));
    rejected.push_back(adaptiveEvidence(0.99f, 0.40f, 5));
    { auto e = confident; e.screenFrameHits = config.screenFrames; rejected.push_back(e); }
    { auto e = confident; e.moire = config.moireLimit; rejected.push_back(e); }
    { auto e = confident; e.tooCloseHits = e.frames; rejected.push_back(e); }
    { auto e = confident; e.tooFarHits = e.frames; rejected.push_back(e); }
    {
        auto e = confident;
        facelogon::recordAdaptiveScores(e, config, false, 0.f, 0.f);
        rejected.push_back(e);
    }
    {
        auto e = confident;
        facelogon::recordAdaptiveScores(e, config, true, std::numeric_limits<float>::quiet_NaN(), 0.99f);
        rejected.push_back(e);
    }
    { auto e = confident; e.modelFrames = 0; rejected.push_back(e); }
    { auto e = confident; e.screenChecks = 0; rejected.push_back(e); }
    { auto e = confident; e.moireChecks = 0; rejected.push_back(e); }
    { auto e = confident; e.moire = std::numeric_limits<float>::quiet_NaN(); rejected.push_back(e); }
    for (auto e : rejected) {
        CHECK(!facelogon::decideLiveness(e, config).passed);
        CHECK(facelogon::passiveStep(e, config, 2000) != PassiveStep::Pass);
        e.challengeUsed = true;
        e.challengePassed = true;
        e.planarity.verified = true;
        e.planarity.planar = false;
        e.depthHits = 2;
        CHECK(!facelogon::decideLiveness(e, config).passed);
    }

    auto flash = confident;
    flash.brightnessJump = true;
    CHECK(!facelogon::decideLiveness(flash, config).passed);

    // Undecided checks lead to a challenge after the passive window.
    auto undecided = adaptiveEvidence(0.91f, 0.90f, 5);
    undecided.passive = facelogon::PassiveTracker{};
    for (int i = 0; i < 5; ++i) {
        undecided.passive.add(0.89f, config);
    }
    CHECK(!facelogon::decideLiveness(undecided, config).passed);
    CHECK(facelogon::passiveStep(undecided, config, config.passiveWindowMs) == PassiveStep::Wait);
    CHECK(facelogon::passiveStep(undecided, config, 3000) == PassiveStep::NeedChallenge);

    facelogon::GalleryMatch match;
    CHECK(!facelogon::confidentIdentity(match, config.realThreshold));
    match.index = 0;
    match.score = 0.30f;
    CHECK(!facelogon::confidentIdentity(match, facelogon::kDefaultThreshold));
    match.score = facelogon::kDefaultThreshold;
    CHECK(!facelogon::confidentIdentity(match, facelogon::kDefaultThreshold));
    match.score = 0.50f;
    CHECK(!facelogon::confidentIdentity(match, facelogon::kDefaultThreshold));
    match.score = 0.70f;
    CHECK(facelogon::confidentIdentity(match, facelogon::kDefaultThreshold));
    match.score = std::numeric_limits<float>::quiet_NaN();
    CHECK(!facelogon::confidentIdentity(match, facelogon::kDefaultThreshold));

    std::vector<float> embedding(static_cast<std::size_t>(facelogon::kDefaultEmbeddingDim), 0.f);
    embedding[0] = 1.f;
    std::vector<float> decoded;
    CHECK(facelogon::parseIdentityLine(facelogon::formatIdentityLine(embedding), &decoded));
    CHECK(decoded == embedding);
    CHECK(!facelogon::parseIdentityLine("FACELOGON_IDENTITY zz", &decoded));
    CHECK(decoded.empty());
    embedding[1] = std::numeric_limits<float>::infinity();
    CHECK(!facelogon::parseIdentityLine(facelogon::formatIdentityLine(embedding), &decoded));

    facelogon::LivenessConfig always = config;
    always.challengeMode = 2;
    CHECK(facelogon::passiveStep(confident, always, 0) == PassiveStep::NeedChallenge);
    CHECK(!facelogon::decideLiveness(confident, always).passed);
}

void addAdaptiveFrame(facelogon::LivenessEvidence& e, float v2, float v1se) {
    facelogon::LivenessConfig config;
    config.naturalLiveness = false;
    ++e.frames;
    e.passive.add(facelogon::combineAntispoofScores(v2, v1se, config), config);
    facelogon::recordAdaptiveScores(e, config, true, v2, v1se);
    if (e.frames % 2 == 1) {
        ++e.screenChecks;
    }
    ++e.moireChecks;
}

void testAdaptiveTransientFrames() {
    using facelogon::PassiveStep;
    facelogon::LivenessConfig config;
    config.naturalLiveness = false;

    // Normal differences between the two models should not ask for movement.
    const auto normal = adaptiveEvidence(0.99f, 0.89f, 5);
    CHECK(facelogon::passiveStep(normal, config, 300) == PassiveStep::Pass);
    const auto moderate = adaptiveEvidence(0.98f, 0.84f, 5);
    CHECK(facelogon::passiveStep(moderate, config, 300) == PassiveStep::Pass);
    const auto belowMean = adaptiveEvidence(0.92f, 0.84f, 5);
    CHECK(!facelogon::decideLiveness(belowMean, config).passed);
    CHECK(facelogon::passiveStep(belowMean, config, 3000) == PassiveStep::NeedChallenge);

    // Isolated low frames observed in genuine scans.
    for (float low : {0.676f, 0.516f, 0.330f, 0.161f}) {
        auto e = adaptiveEvidence(0.98f, 0.97f, 1);
        addAdaptiveFrame(e, low, low);
        CHECK(!facelogon::decideLiveness(e, config).passed);
        CHECK(facelogon::passiveStep(e, config, 1300) == PassiveStep::Wait);
        for (int i = 0; i < 7; ++i) {
            addAdaptiveFrame(e, 0.98f, 0.97f);
            CHECK(facelogon::passiveStep(e, config, 1300) == PassiveStep::Wait);
        }
        addAdaptiveFrame(e, 0.98f, 0.97f);
        if (e.passive.meanScore() < config.realMean) {
            CHECK(facelogon::passiveStep(e, config, 1500) == PassiveStep::Wait);
            addAdaptiveFrame(e, 0.98f, 0.97f);
        }
        CHECK(facelogon::passiveStep(e, config, 1500) == PassiveStep::Pass);
        CHECK(!e.challengeUsed);
    }

    // A single screen, proximity or planarity indication only delays acceptance.
    for (int kind = 0; kind < 4; ++kind) {
        auto e = adaptiveEvidence();
        if (kind == 0) e.screenFrameHits = 1;
        if (kind == 1) e.tooCloseHits = 1;
        if (kind == 2) e.tooFarHits = 1;
        if (kind == 3) {
            e.planarity.verified = true;
            e.planarity.planar = true;
            e.planarHits = 1;
        }
        CHECK(!facelogon::adaptiveSuspicious(e, config));
        for (int i = 0; i < 3; ++i) addAdaptiveFrame(e, 0.98f, 0.97f);
        CHECK(facelogon::passiveStep(e, config, 500) == PassiveStep::Pass);
    }

    // Repeated weak frames still require a challenge.
    auto repeated = adaptiveEvidence(0.98f, 0.97f, 2);
    for (int i = 0; i < 3; ++i) addAdaptiveFrame(repeated, 0.90f, 0.78f);
    CHECK(facelogon::adaptiveSuspicious(repeated, config));
    CHECK(std::string(facelogon::adaptiveSuspicionReason(repeated, config)) == "uncertain_liveness");
    CHECK(facelogon::passiveStep(repeated, config, 1200) == PassiveStep::NeedChallenge);

    auto alternating = facelogon::LivenessEvidence{};
    for (int i = 0; i < 12; ++i) {
        if (i % 2 == 0) addAdaptiveFrame(alternating, 0.99f, 0.99f);
        else addAdaptiveFrame(alternating, 0.90f, 0.78f);
    }
    CHECK(facelogon::adaptiveSuspicious(alternating, config));
    CHECK(!facelogon::decideLiveness(alternating, config).passed);

    // Several low frames remain rejected, even if later frames look live.
    auto manyLow = facelogon::LivenessEvidence{};
    for (int i = 0; i < 4; ++i) {
        addAdaptiveFrame(manyLow, 0.40f, 0.40f);
        for (int j = 0; j < 10; ++j) addAdaptiveFrame(manyLow, 0.99f, 0.99f);
    }
    CHECK(!facelogon::decideLiveness(manyLow, config).passed);
    manyLow.challengeUsed = true;
    manyLow.challengePassed = true;
    manyLow.planarity.verified = true;
    manyLow.depthHits = 2;
    CHECK(!facelogon::decideLiveness(manyLow, config).passed);

    // The recorded unknown face had a mean liveness of 0.409.
    auto unknown = facelogon::LivenessEvidence{};
    for (int i = 0; i < 20; ++i) {
        if (i % 3 == 0) addAdaptiveFrame(unknown, 0.70f, 0.70f);
        else addAdaptiveFrame(unknown, 0.30f, 0.30f);
    }
    addAdaptiveFrame(unknown, 0.70f, 0.70f);
    CHECK(!facelogon::decideLiveness(unknown, config).passed);
    CHECK(facelogon::passiveStep(unknown, config, 3000) == PassiveStep::Wait);
    facelogon::GalleryMatch unknownMatch;
    unknownMatch.index = 0;
    unknownMatch.score = 0.172258f;
    CHECK(!facelogon::confidentIdentity(unknownMatch, facelogon::kDefaultThreshold));

    // Other modes keep their original rule for low frames.
    auto legacy = adaptiveEvidence(0.98f, 0.97f, 1);
    addAdaptiveFrame(legacy, 0.33f, 0.33f);
    for (int i = 0; i < 10; ++i) addAdaptiveFrame(legacy, 0.98f, 0.97f);
    CHECK(facelogon::decideLiveness(legacy, config).passed);
    legacy.challengeUsed = true;
    legacy.challengePassed = true;
    legacy.planarity.verified = true;
    legacy.depthHits = 2;
    facelogon::LivenessConfig always = config;
    always.challengeMode = 2;
    CHECK(!facelogon::decideLiveness(legacy, always).passed);
    CHECK(facelogon::decideLiveness(legacy, config).passed);
}

facelogon::LivenessEvidence naturalEvidence(int frames = 10) {
    auto e = adaptiveEvidence(0.98f, 0.97f, frames);
    e.elapsedMs = 600;
    e.periodicChecks = (frames + 1) / 2;
    e.partialBorderChecks = (frames + 1) / 2;
    e.alternateChecks = 3;
    return e;
}

void testNaturalLiveness() {
    using facelogon::PassiveStep;
    const facelogon::LivenessConfig config;
    CHECK(facelogon::usesNaturalLiveness(config));

    // High anti-spoofing scores alone, as in the recorded 1.2.0 log, are insufficient.
    auto still = naturalEvidence();
    CHECK(!facelogon::decideLiveness(still, config).passed);
    CHECK(facelogon::passiveStep(still, config, 600) == PassiveStep::Wait);
    CHECK(facelogon::passiveStep(still, config, 5000) == PassiveStep::Wait);

    auto depth = naturalEvidence();
    depth.planarity.verified = true;
    depth.planarity.planar = false;
    depth.depthHits = 2;
    CHECK(facelogon::decideLiveness(depth, config).passed);
    CHECK(std::string(facelogon::naturalProof(depth, config)) == "depth");

    auto blink = naturalEvidence();
    blink.blinks = 1;
    CHECK(facelogon::decideLiveness(blink, config).passed);
    CHECK(facelogon::passiveStep(blink, config, 600) == PassiveStep::Pass);

    auto smile = naturalEvidence();
    smile.smiles = 1;
    CHECK(facelogon::decideLiveness(smile, config).passed);

    auto close = depth;
    close.nearHits = close.frames;
    CHECK(!facelogon::decideLiveness(close, config).passed);
    close.blinks = 1;
    CHECK(facelogon::decideLiveness(close, config).passed);

    auto early = blink;
    early.elapsedMs = 200;
    CHECK(!facelogon::decideLiveness(early, config).passed);
    auto few = naturalEvidence(5);
    few.blinks = 1;
    CHECK(!facelogon::decideLiveness(few, config).passed);

    auto incomplete = blink;
    incomplete.periodicChecks = 0;
    CHECK(!facelogon::decideLiveness(incomplete, config).passed);
    incomplete = blink;
    incomplete.alternateChecks = 0;
    CHECK(!facelogon::decideLiveness(incomplete, config).passed);

    // Screen and photo evidence overrides a blink, including a replayed blink.
    std::vector<facelogon::LivenessEvidence> attacks;
    { auto e = blink; e.screenFrameHits = 3; attacks.push_back(e); }
    { auto e = blink; e.periodicHits = 3; attacks.push_back(e); }
    { auto e = blink; e.rigidContextHits = 3; attacks.push_back(e); }
    { auto e = blink; e.alternateLow = 3; e.alternateStreak = 3; attacks.push_back(e); }
    { auto e = blink; e.moire = config.moireLimit; attacks.push_back(e); }
    {
        auto e = blink;
        e.planarity.verified = true;
        e.planarity.planar = true;
        e.planarHits = 3;
        attacks.push_back(e);
    }
    {
        auto e = adaptiveEvidence(0.10f, 0.12f, 10);
        e.elapsedMs = 600;
        e.periodicChecks = 5;
        e.partialBorderChecks = 5;
        e.alternateChecks = 3;
        e.blinks = 1;
        attacks.push_back(e);
    }
    { auto e = blink; e.checkFailed = true; attacks.push_back(e); }
    { auto e = blink; e.tooCloseHits = e.frames; attacks.push_back(e); }
    for (const auto& e : attacks) {
        CHECK(!facelogon::decideLiveness(e, config).passed);
        CHECK(facelogon::passiveStep(e, config, 1000) != PassiveStep::Pass);
    }

    auto border = depth;
    border.partialBorderHits = 2;
    CHECK(!facelogon::decideLiveness(border, config).passed);
    border.blinks = 1;
    CHECK(facelogon::decideLiveness(border, config).passed);

    auto uncertain = depth;
    uncertain.uncertain = true;
    CHECK(!facelogon::decideLiveness(uncertain, config).passed);
    CHECK(facelogon::passiveStep(uncertain, config, 1000) == PassiveStep::Wait);
    uncertain.blinks = 1;
    CHECK(facelogon::decideLiveness(uncertain, config).passed);

    auto identity = blink;
    identity.naturalIdentityRequired = true;
    identity.identityBlinkBaseline = 1;
    CHECK(!facelogon::decideLiveness(identity, config).passed);
    identity.blinks = 2;
    CHECK(facelogon::decideLiveness(identity, config).passed);

    facelogon::GalleryMatch unknown;
    unknown.index = -1;
    unknown.score = 0.17f;
    CHECK(!facelogon::confidentIdentity(unknown, facelogon::kDefaultThreshold));

    facelogon::FacialSample open;
    open.valid = true;
    facelogon::FacialSample closed = open;
    closed.leftEye = 0.18f;
    closed.rightEye = 0.17f;
    closed.leftReduced = true;
    closed.rightReduced = true;

    facelogon::FacialMotionTracker tracker;
    tracker.add(open, 0);
    tracker.add(open, 40);
    tracker.add(closed, 80);
    CHECK(tracker.blinks() == 0);
    CHECK(tracker.eyesClosed());
    tracker.add(open, 160);
    CHECK(tracker.blinks() == 1);
    CHECK(!tracker.eyesClosed());

    facelogon::FacialMotionTracker wink;
    auto oneEye = open;
    oneEye.leftEye = 0.18f;
    oneEye.leftReduced = true;
    wink.add(open, 0);
    wink.add(open, 40);
    wink.add(oneEye, 80);
    wink.add(open, 120);
    CHECK(wink.blinks() == 0);

    facelogon::FacialMotionTracker global;
    auto changed = closed;
    changed.stable = 0.25f;
    global.add(open, 0);
    global.add(open, 40);
    global.add(changed, 80);
    global.add(open, 120);
    CHECK(global.blinks() == 0);

    facelogon::FacialMotionTracker prolonged;
    prolonged.add(open, 0);
    prolonged.add(open, 40);
    prolonged.add(closed, 80);
    prolonged.add(open, 1100);
    CHECK(prolonged.blinks() == 0);

    facelogon::FacialMotionTracker smiling;
    auto smileSample = open;
    smileSample.mouth = 0.20f;
    smiling.add(open, 0);
    smiling.add(smileSample, 40);
    smiling.add(smileSample, 80);
    CHECK(smiling.smiles() == 0);
    smiling.add(smileSample, 120);
    smiling.add(smileSample, 160);
    CHECK(smiling.smiles() == 1);

    facelogon::HelperResult result;
    result.status = facelogon::HelperStatus::Probe;
    result.liveness = true;
    result.naturalProof = "blink";
    result.naturalIdentity = true;
    facelogon::HelperResult parsed;
    std::string error;
    CHECK(facelogon::parseHelperResult(facelogon::formatHelperResult(result), &parsed, &error));
    CHECK(parsed.naturalProof == "blink");
    CHECK(parsed.naturalIdentity);
    result.naturalProof.clear();
    result.naturalIdentity = false;
    CHECK(facelogon::parseHelperResult(facelogon::formatHelperResult(result), &parsed, &error));
    CHECK(parsed.naturalProof.empty());
    CHECK(!parsed.naturalIdentity);
}

}  // namespace

int main() {
    testSidAndText();
    testEmbeddings();
    testLiveness();
    testEmbeddingFileAndProfile();
    testSecretAndCommit();
    testKerbPack();
    testHelperProtocol();
    testMotionCheck();
    testPassiveAndVerdict();
    testPlanarity();
    testScanTimeout();
    testScanAnimation();
    testPassiveFirst();
    testChallenge();
    testFaceSamples();
    testLivenessResultFields();
    testProductFilesAgree();
    testUtfEdgeCases();
    testHexEdgeCases();
    testSidLimits();
    testAntiSpoofV12();
    testAdaptiveChallenge();
    testAdaptiveTransientFrames();
    testNaturalLiveness();
    std::cout << g_passed << " passed, " << g_failed << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
