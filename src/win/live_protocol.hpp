#pragma once

#include <cstdint>

namespace facelogon::win {

constexpr std::uint32_t kLivePacketMagic = 0x504D4C46u;  // "FLMP"
constexpr std::uint32_t kLivePacketVersion = 1u;

constexpr std::uint32_t kLiveFlagFaceDetected  = 1u << 0;
constexpr std::uint32_t kLiveFlagHasEmbedding  = 1u << 1;
constexpr std::uint32_t kLiveFlagLivenessReady = 1u << 2;
constexpr std::uint32_t kLiveFlagLowLight      = 1u << 3;
constexpr std::uint32_t kLiveFlagPoseValid     = 1u << 4;

#pragma pack(push, 1)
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

    float fps = 0.f;
    float detectMs = 0.f;
    float embedMs = 0.f;
    float livenessMs = 0.f;

    float embedding[128] = {};
};
#pragma pack(pop)

}  // namespace facelogon::win
