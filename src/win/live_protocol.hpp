#pragma once

#include <cstdint>

namespace facelogon::win {

constexpr std::uint32_t kLivePacketMagic = 0x504D4C46u;  // "FLMP"
constexpr std::uint32_t kLivePacketVersion = 3u;
constexpr std::uint32_t kLiveMaxPoints = 150u;

constexpr std::uint32_t kLiveFlagFaceDetected   = 1u << 0;
constexpr std::uint32_t kLiveFlagHasEmbedding   = 1u << 1;
constexpr std::uint32_t kLiveFlagLivenessReady  = 1u << 2;
constexpr std::uint32_t kLiveFlagLowLight       = 1u << 3;
constexpr std::uint32_t kLiveFlagPoseValid      = 1u << 4;
constexpr std::uint32_t kLiveFlagFaceTooClose   = 1u << 5;
constexpr std::uint32_t kLiveFlagFaceTooFar     = 1u << 6;
constexpr std::uint32_t kLiveFlagDepthVerified  = 1u << 7;
constexpr std::uint32_t kLiveFlagDepthPlanar    = 1u << 8;
constexpr std::uint32_t kLiveFlagScreenFrame    = 1u << 9;
constexpr std::uint32_t kLiveFlagMoireHigh      = 1u << 10;
constexpr std::uint32_t kLiveFlagBrightnessJump = 1u << 11;
constexpr std::uint32_t kLiveFlagVerified       = 1u << 12;
constexpr std::uint32_t kLiveFlagRejected       = 1u << 13;
constexpr std::uint32_t kLiveFlagBlink          = 1u << 14;
constexpr std::uint32_t kLiveFlagSmile          = 1u << 15;
constexpr std::uint32_t kLiveFlagPartialBorder  = 1u << 16;
constexpr std::uint32_t kLiveFlagPeriodic       = 1u << 17;
constexpr std::uint32_t kLiveFlagRigidContext   = 1u << 18;
constexpr std::uint32_t kLiveFlagAntiSpoofPass  = 1u << 19;

#pragma pack(push, 1)
struct LiveTrackPoint {
    float x = 0.f;
    float y = 0.f;
    float originX = 0.f;
    float originY = 0.f;
};

struct LivePacketHeader {
    std::uint32_t magic = kLivePacketMagic;
    std::uint32_t version = kLivePacketVersion;
    std::uint32_t frameWidth = 0;
    std::uint32_t frameHeight = 0;
    std::uint32_t pixelBytes = 0;

    std::uint32_t flags = 0;
    float bboxX = 0.f;
    float bboxY = 0.f;
    float bboxW = 0.f;
    float bboxH = 0.f;
    float landmarks[10] = {};
    float detectConfidence = 0.f;

    float livenessV2 = 0.f;
    float livenessV1se = 0.f;
    float livenessCombined = 0.f;

    float yaw = 0.f;
    float pitch = 0.f;
    float brightness = 0.f;

    float faceHeightRatio = 0.f;
    float parallax = 0.f;
    float moire = 0.f;

    float fps = 0.f;
    float detectMs = 0.f;
    float embedMs = 0.f;
    float livenessMs = 0.f;

    float embedding[128] = {};

    std::uint32_t pointCount = 0;
    LiveTrackPoint points[kLiveMaxPoints] = {};
    std::uint32_t scanFrames = 0;
    std::uint32_t depthHits = 0;
    std::uint32_t planarHits = 0;
    float periodicScore = 0.f;
    float alternateScore = -1.f;
    char verification[32] = {};
};
#pragma pack(pop)

}  // namespace facelogon::win
