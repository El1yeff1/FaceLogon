#pragma once

// Portable FaceLogon core. No Windows headers, no OpenCV.
// The credential provider, the helper, and the unit tests all use this code
// for the decisions that decide whether a face is accepted and how secrets
// and logon blobs are laid out.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace facelogon {

constexpr float kDefaultThreshold = 0.363f;
constexpr int kDefaultEmbeddingDim = 128;
constexpr int kDefaultTimeoutSec = 12;
// One face scan on the sign-in screen runs for at most this long.
constexpr int kDefaultScanTimeoutSec = 10;
constexpr int kMinScanTimeoutSec = 3;
constexpr int kMaxScanTimeoutSec = 60;
// Extra time the sign-in screen gives the helper to report and exit before it
// is stopped by force.
constexpr int kScanWatchdogGraceMs = 1500;
constexpr int kDefaultMinSamples = 2;
constexpr int kEnrollSamples = 5;
constexpr int kEnrollMinSamples = 3;

constexpr uint32_t kSecretMagic = 0x57504C46u;  // 'FLPW' little-endian
constexpr uint32_t kCommitMagic = 0x4D434C46u;  // 'FLCM'
constexpr uint32_t kFormatVersion = 1;

constexpr uint32_t kCommitWriteEmbedding = 1u;
constexpr uint32_t kCommitWritePassword = 2u;
constexpr uint32_t kCommitCompare = 4u;
constexpr uint32_t kCommitAddSample = 8u;
constexpr uint32_t kCommitClearExtraSamples = 16u;

// Each account keeps up to this many face samples (for example with and
// without glasses). Matching uses the best score across all of them.
constexpr int kMaxFaceSamples = 3;

constexpr uint32_t kEmbedFlagLiveness = 1u;

// x64 MSVC layout of KERB_INTERACTIVE_UNLOCK_LOGON. The Windows build
// static_asserts that the SDK structure matches these offsets.
struct KerbPackLayout {
    static constexpr uint32_t kSize = 64;
    static constexpr uint32_t kMessageType = 0;
    static constexpr uint32_t kDomainLen = 8;
    static constexpr uint32_t kDomainMax = 10;
    static constexpr uint32_t kDomainBuf = 16;
    static constexpr uint32_t kUserLen = 24;
    static constexpr uint32_t kUserMax = 26;
    static constexpr uint32_t kUserBuf = 32;
    static constexpr uint32_t kPassLen = 40;
    static constexpr uint32_t kPassMax = 42;
    static constexpr uint32_t kPassBuf = 48;
    static constexpr uint32_t kLogonId = 56;
};

enum class LogonMessageType : uint32_t {
    Interactive = 2,
    WorkstationUnlock = 7,
};

void secureWipe(void* data, std::size_t size);
void secureWipe(std::string& text);
void secureWipe(std::u16string& text);
void secureWipe(std::vector<std::uint8_t>& bytes);

bool utf8FromUtf16(const std::u16string& in, std::string* out, std::string* error);
bool utf16FromUtf8(const std::string& in, std::u16string* out, std::string* error);

bool isSafeSid(const std::string& sid);

std::string hexEncode(const std::uint8_t* data, std::size_t size);
bool hexDecode(const std::string& hex, std::vector<std::uint8_t>* out, std::string* error);

float dotProduct(const std::vector<float>& a, const std::vector<float>& b);
float l2Norm(const std::vector<float>& values);
bool l2Normalize(std::vector<float>& values);
float cosineSimilarity(const std::vector<float>& a, const std::vector<float>& b);

// Element-wise mean, then L2-normalize. Fails if the list is empty or the
// rows do not share one positive dimension.
bool averageEmbeddings(const std::vector<std::vector<float>>& samples,
                       std::vector<float>* out,
                       std::string* error);

struct MatchDecision {
    bool accept = false;
    bool aboveThreshold = false;
    bool livenessPassed = false;
    bool livenessRequired = false;
    float score = 0.f;
};

MatchDecision decideMatch(float score, float threshold, bool livenessPassed, bool requireLiveness);

struct GalleryEntry {
    std::string sid;
    std::vector<float> embedding;
};

struct GalleryMatch {
    int index = -1;
    float score = -1.f;
    bool accepted = false;
    MatchDecision decision{};
};

// Highest cosine wins. Equal scores keep the earlier entry.
// index stays set when the best score is below the threshold so the caller
// can show the number; accepted is the unlock decision.
GalleryMatch matchGallery(const std::vector<float>& probe,
                          const std::vector<GalleryEntry>& gallery,
                          float threshold,
                          bool livenessPassed,
                          bool requireLiveness);

struct Point {
    float x = 0.f;
    float y = 0.f;
};

struct LivenessResult {
    bool passed = false;
    float motion = 0.f;
    int samples = 0;
};

// Head-movement check from nose (or face-center) points across frames.
// A still photo has near-zero motion. This is a weak signal: it does not
// stop a video or a photo that is moved in front of the lens. Callers must
// not treat a failure as a hard reject unless the user opted in.
LivenessResult evaluateLiveness(const Point* points, int count, float frameWidth);

// Anti-spoofing used by the helper before it reports a live face. Every
// enabled check must pass:
//
// Passive: two small classifiers (MiniFASNetV2 and MiniFASNetV1SE) score
// each face crop with the probability that it is a live face and not a print
// or a screen. The two are averaged. The scan needs a run of good frames, a
// high mean over the whole scan, and no frame below a floor.
//
// Challenge: the sign-in tile asks for a random direction (left, right or
// up). The head has to turn that way and come back to the center in time.
//
// Planarity: feature points inside the face are tracked from the centered
// frame to the most turned frame. A photo or a phone screen is flat, so one
// homography explains all of that motion down to the tracking noise. A real
// head has depth, so the nose, eyes and cheeks move with parallax that no
// single homography can explain.
//
// Screen frame: a four-sided outline closely around the face in several
// frames (the edge of a phone, tablet or printed sheet) is a spoof. A
// high-frequency (moire) check is logged and can be turned on.
struct LivenessConfig {
    float realThreshold = 0.85f;
    int realFrames = 5;
    float realMean = 0.90f;
    float realFloor = 0.65f;
    float minModelScore = 0.75f;
    float spoofThreshold = 0.30f;
    int spoofFrames = 8;

    // 0: never ask for a head movement. 1: ask only when the passive checks
    // cannot decide within passiveWindowMs. 2: always ask.
    // 3: ask only when the face or the passive checks are uncertain.
    int challengeMode = 3;
    // How long the passive checks get before the head movement is asked for.
    int passiveWindowMs = 1200;
    // Without a challenge, depth must be seen in this many measurements.
    int passiveDepthHits = 2;
    float challengeTurn = 0.09f;
    float challengePitch = 0.055f;
    float challengeReturn = 0.06f;
    float challengeWrongWay = 0.15f;
    int challengeTimeMs = 7000;
    bool cameraMirrored = false;

    bool requirePlanarity = true;
    float minParallax = 0.018f;
    float minNoiseRatio = 2.2f;
    int minTrackPoints = 22;

    bool rejectScreenFrame = true;
    int screenFrames = 3;
    float moireLimit = 0.35f;  // 0 turns the moire rejection off
    float maxFaceHeightRatio = 0.62f;
    float minFaceHeightRatio = 0.14f;
    float maxFaceAreaRatio = 0.40f;
    float maxBrightnessJump = 45.f;

    // Older landmark-only motion check. Logged, not required by default.
    // Default adaptive mode: require natural 3D movement, a blink or a smile.
    bool naturalLiveness = true;

    bool requireMotion = false;
    float minTurn = 0.07f;
    float minNonRigid = 0.025f;
    float minSpread = 0.02f;
};

// YuNet landmark order: right eye, left eye, nose tip, right mouth corner,
// left mouth corner (image coordinates).
struct Landmarks5 {
    Point p[5];
};

struct PassiveTracker {
    int frames = 0;
    int realStreak = 0;
    int bestRealStreak = 0;
    int spoofStreak = 0;
    float lastScore = 0.f;
    float bestScore = 0.f;
    float minScore = 1.f;
    float sumScore = 0.f;
    int lowFrames = 0;

    void add(float realScore, const LivenessConfig& config);
    bool passed(const LivenessConfig& config) const;
    bool spoofed(const LivenessConfig& config) const;
    float meanScore() const;
};

struct MotionResult {
    bool passed = false;
    bool staticFace = false;
    int samples = 0;
    float turn = 0.f;
    float nonRigid = 0.f;
    float spread = 0.f;
};

MotionResult evaluateMotion(const std::vector<Landmarks5>& frames, const LivenessConfig& config);

// Head pose proxies from the five landmarks. yaw is the nose position along
// the eye line, in eye distances, positive toward the image right. pitch is
// the nose position between the eye line and the mouth line, 0 at the eyes
// and 1 at the mouth.
struct HeadPose {
    bool valid = false;
    float yaw = 0.f;
    float pitch = 0.f;
    float eyeDistance = 0.f;
};

HeadPose headPose(const Landmarks5& face);

enum class Challenge {
    Left,
    Right,
    Up,
};

Challenge challengeFromRandom(std::uint32_t value);
const char* challengeName(Challenge challenge);
bool parseChallenge(const std::string& text, Challenge* challenge);
// Text for the sign-in tile and the enrollment window.
const char* challengePrompt(Challenge challenge);

enum class ChallengeState {
    Baseline,
    Turning,
    Returning,
    Passed,
    Failed,
};

// Follows one challenge. The first stable frames set the centered pose. The
// head must then move at least the configured amount in the asked direction,
// without a clear move the other way first, and come back near the center
// before the time limit. "Left" and "right" are the user's own left and right.
class ChallengeTracker {
public:
    ChallengeTracker(Challenge challenge, const LivenessConfig& config);

    // Returns true when this frame became the most turned frame so far.
    bool add(const Landmarks5& face, std::int64_t timeMs);

    ChallengeState state() const { return state_; }
    bool passed() const { return state_ == ChallengeState::Passed; }
    bool baselineReady() const { return state_ != ChallengeState::Baseline; }
    float peak() const { return peak_; }
    const char* failure() const { return failure_; }
    // Signed movement toward the asked direction, from the centered pose.
    float progress(const HeadPose& pose) const;

private:
    Challenge challenge_;
    LivenessConfig config_;
    ChallengeState state_ = ChallengeState::Baseline;
    std::vector<HeadPose> start_;
    float baseYaw_ = 0.f;
    float basePitch_ = 0.f;
    std::int64_t baseTime_ = 0;
    float peak_ = 0.f;
    const char* failure_ = "";
};

struct HomographyFit {
    bool ok = false;
    double h[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float medianError = 0.f;
    float rmsError = 0.f;
};

// Least-squares homography from `from` to `to` (normalized DLT), refit on the
// best 80% of the points so a few bad tracks cannot hide a flat surface.
// Errors are in the units of `to`, measured over all points.
HomographyFit fitHomography(const std::vector<Point>& from, const std::vector<Point>& to);

struct PlanarityResult {
    bool verified = false;  // enough points and enough movement to judge
    bool planar = false;    // one homography explains the motion
    int points = 0;
    float parallax = 0.f;    // median homography error / eye distance
    float noiseRatio = 0.f;  // median homography error / tracking noise
};

// noisePx is the median forward-backward tracking error for the same points.
PlanarityResult evaluatePlanarity(const std::vector<Point>& from, const std::vector<Point>& to, float noisePx,
                                  float eyeDistancePx, const LivenessConfig& config);

struct FacialSample {
    bool valid = false;
    float leftEye = 0.f;
    float rightEye = 0.f;
    float mouth = 0.f;
    float stable = 0.f;
    bool leftReduced = false;
    bool rightReduced = false;
    bool detailed = false;
    bool reset = false;
    bool trackingLost = false;
    float mouthBalance = 1.f;
};

// Counts localized facial changes. Whole-image changes do not count.
class FacialMotionTracker {
public:
    void add(const FacialSample& sample, std::int64_t timeMs);
    int blinks() const { return blinks_; }
    int smiles() const { return smiles_; }
    bool eyesClosed() const { return closed_; }

private:
    int openFrames_ = 0;
    int blinks_ = 0;
    int smiles_ = 0;
    int smileFrames_ = 0;
    bool closed_ = false;
    bool smileActive_ = false;
    std::int64_t closedAt_ = 0;
    int smileMisses_ = 0;
    float peakLeft_ = 0.f;
    float peakRight_ = 0.f;
    bool haveTime_ = false;
    std::int64_t lastTime_ = 0;
};

struct LivenessEvidence {
    PassiveTracker passive;
    bool challengeUsed = false;
    bool challengePassed = false;
    PlanarityResult planarity;
    // Depth measurements that showed a real 3D surface.
    int depthHits = 0;
    MotionResult motion;
    int frames = 0;
    int screenFrameHits = 0;
    float moire = 0.f;
    int tooCloseHits = 0;
    int tooFarHits = 0;
    bool brightnessJump = false;
    int modelFrames = 0;
    int screenChecks = 0;
    int moireChecks = 0;
    bool uncertain = false;
    bool checkFailed = false;
    int confidentStreak = 0;
    int weakModelFrames = 0;
    int weakModelStreak = 0;
    int planarHits = 0;
    bool passiveInterrupted = false;
    const char* suspicion = "";

    std::int64_t elapsedMs = 0;
    int blinks = 0;
    int smiles = 0;
    bool eyesClosed = false;
    int nearHits = 0;
    int partialBorderHits = 0;
    int partialBorderChecks = 0;
    int periodicHits = 0;
    int periodicChecks = 0;
    int rigidContextHits = 0;
    int alternateChecks = 0;
    int alternateLow = 0;
    int alternateStreak = 0;
    bool naturalIdentityRequired = false;
    int identityBlinkBaseline = 0;
};

struct LivenessVerdict {
    bool passed = false;
    bool passive = false;
    bool motion = false;
    bool spoof = false;
    bool challenge = false;
    bool depth = false;
    bool screen = false;
    bool faceSizeOk = true;
    const char* reason = "";
};

// What the passive phase of a scan should do next.
enum class PassiveStep { Wait, Pass, NeedChallenge, Fail };
PassiveStep passiveStep(const LivenessEvidence& evidence, const LivenessConfig& config, std::int64_t sinceFirstFaceMs);


float combineAntispoofScores(float v2, float v1se, const LivenessConfig& config);
void recordAdaptiveScores(LivenessEvidence& evidence, const LivenessConfig& config, bool modelsReady,
                          float v2, float v1se);
bool adaptiveSuspicious(const LivenessEvidence& evidence, const LivenessConfig& config);
const char* adaptiveSuspicionReason(const LivenessEvidence& evidence, const LivenessConfig& config);
bool adaptivePassivePassed(const PassiveTracker& passive, const LivenessConfig& config);
bool confidentIdentity(const GalleryMatch& match, float threshold);
bool usesNaturalLiveness(const LivenessConfig& config);
const char* naturalProof(const LivenessEvidence& evidence, const LivenessConfig& config);
const char* presentationAttack(const LivenessEvidence& evidence, const LivenessConfig& config);

struct FaceSizeResult {
    bool ok = true;
    bool tooClose = false;
    bool tooFar = false;
    bool clipped = false;
    float heightRatio = 0.f;
    float areaRatio = 0.f;
};

FaceSizeResult evaluateFaceSize(float faceX, float faceY, float faceW, float faceH,
                                float frameW, float frameH, const LivenessConfig& config);

struct BrightnessJumpResult {
    bool jumpDetected = false;
    float maxDelta = 0.f;
};

BrightnessJumpResult evaluateBrightnessJump(const std::vector<float>& frameLumas, float maxJump);

LivenessVerdict decideLiveness(const LivenessEvidence& evidence, const LivenessConfig& config);

// Clamps registry values into a usable range. Anything out of range falls
// back to the safe default.
LivenessConfig sanitizeLivenessConfig(const LivenessConfig& config);

// Out-of-range values fall back to kDefaultScanTimeoutSec.
int sanitizeScanTimeoutSec(long long seconds);

// Time budget of one scan, measured from the moment the helper starts, so
// loading the models and opening the camera count against it too.
class ScanBudget {
public:
    ScanBudget(int timeoutSec, std::int64_t startMs);
    bool expired(std::int64_t nowMs) const;
    std::int64_t remainingMs(std::int64_t nowMs) const;
    std::int64_t limitMs() const { return limitMs_; }

private:
    std::int64_t startMs_ = 0;
    std::int64_t limitMs_ = 0;
};

// How long the caller waits for the helper before stopping it.
std::int64_t scanWatchdogMs(int timeoutSec);

struct EmbeddingFile {
    std::uint32_t version = kFormatVersion;
    std::uint32_t flags = 0;
    std::uint32_t sampleCount = 0;
    std::vector<float> values;
};

bool saveEmbeddingFile(const std::string& path, const EmbeddingFile& file, std::string* error);
bool loadEmbeddingFile(const std::string& path, EmbeddingFile* file, std::string* error);
bool saveEmbeddingBytes(const EmbeddingFile& file, std::vector<std::uint8_t>* out, std::string* error);
bool loadEmbeddingBytes(const std::uint8_t* data, std::size_t size, EmbeddingFile* file, std::string* error);

// Sample slot 0 is embedding.bin, the file older versions wrote, so an
// existing enrollment keeps working. Extra slots are embedding-2.bin and so
// on. Returns an empty string for a slot outside the cap.
std::string faceSampleFileName(int slot);
// First empty slot, or -1 when the account is full.
int nextFreeSampleSlot(const std::vector<bool>& present);
// Public enrollment marker. Markers written before sample counts existed
// have no samples line and count as one sample.
std::string formatEnrollMarker(int samples);
int parseEnrollMarkerSamples(const std::string& text);

struct UserProfile {
    std::string sid;
    std::string name;
    std::string domain;
    std::string qualified;
};

std::string formatProfile(const UserProfile& profile);
bool parseProfile(const std::string& text, UserProfile* profile, std::string* error);

struct SecretBlob {
    std::u16string name;
    std::u16string domain;
    std::u16string password;
    void wipe();
};

bool packSecret(const SecretBlob& blob, std::vector<std::uint8_t>* out, std::string* error);
bool unpackSecret(const std::uint8_t* data, std::size_t size, SecretBlob* blob, std::string* error);

struct CommitRequest {
    std::uint32_t flags = 0;
    std::string sid;
    std::u16string name;
    std::u16string domain;
    std::u16string password;
    std::vector<std::uint8_t> embeddingFile;
    void wipe();
};

struct CommitResponse {
    std::uint32_t code = 0;
    std::string message;
};

bool packCommitRequest(const CommitRequest& request, std::vector<std::uint8_t>* out, std::string* error);
bool unpackCommitRequest(const std::uint8_t* data, std::size_t size, CommitRequest* request, std::string* error);
bool packCommitResponse(const CommitResponse& response, std::vector<std::uint8_t>* out, std::string* error);
bool unpackCommitResponse(const std::uint8_t* data, std::size_t size, CommitResponse* response, std::string* error);

enum class HelperStatus {
    Unknown,
    Match,
    NoMatch,
    Probe,
    Enrolled,
    Error,
};

struct HelperResult {
    HelperStatus status = HelperStatus::Unknown;
    float score = 0.f;
    bool liveness = false;
    bool passive = false;
    bool motion = false;
    bool challenge = false;
    bool depth = false;
    bool screen = false;
    float realScore = 0.f;
    float turn = 0.f;
    float parallax = 0.f;
    std::string challengeAsked;
    std::string naturalProof;
    bool naturalIdentity = false;
    int samples = 0;
    int needed = 0;
    int dim = 0;
    std::string sid;
    std::string message;
    std::vector<float> embedding;
};

std::string formatHelperResult(const HelperResult& result);
// Parses the last FACELOGON_RESULT block. Lines before it are ignored so a
// noisy camera stack cannot break the protocol.
bool parseHelperResult(const std::string& text, HelperResult* result, std::string* error);

struct ProgressLine {
    bool valid = false;
    int captured = 0;
    int needed = 0;
};

std::string formatIdentityLine(const std::vector<float>& embedding);
bool parseIdentityLine(const std::string& line, std::vector<float>* embedding);
ProgressLine parseProgressLine(const std::string& line);
std::string formatProgressLine(int captured, int needed);

const char* helperStatusName(HelperStatus status);
HelperStatus helperStatusFromName(const std::string& name);

struct PackedKerb {
    std::vector<std::uint8_t> bytes;
    void wipe();
};

// Packs a KERB_INTERACTIVE_UNLOCK_LOGON the way Winlogon expects it on x64:
// UNICODE_STRING::Buffer fields are byte offsets from the start of the blob,
// and each string is stored as UTF-16LE including a trailing NUL.
// MaximumLength includes the NUL; Length does not.
bool packKerbInteractiveUnlockLogon(const std::u16string& domain,
                                    const std::u16string& user,
                                    const std::u16string& password,
                                    LogonMessageType type,
                                    PackedKerb* out,
                                    std::string* error);

// Reads the packed strings back. Used by tests and as a sanity check before submit.
bool unpackKerbInteractiveUnlockLogon(const std::uint8_t* data,
                                      std::size_t size,
                                      std::u16string* domain,
                                      std::u16string* user,
                                      std::u16string* password,
                                      LogonMessageType* type,
                                      std::string* error);

// Scan indicator shown at the top of the screen while a face scan runs.
// This part only keeps time and state, so it can be tested without a window.
enum class OverlayPhase { Hidden, Entering, Scanning, Result, Leaving };
enum class OverlayGlyph { Scan, Success, Failure };

struct OverlayTiming {
    int enterMs = 320;
    int leaveMs = 280;
    int morphMs = 380;
    int holdMs = 750;
    int shakeMs = 460;
    int spinMs = 1100;
    int pulseMs = 1400;
    // A scan that never reports back is shown as a failure after this long.
    int maxScanMs = (kDefaultScanTimeoutSec * 1000) + 3000;
};

struct OverlayFrame {
    bool visible = false;
    OverlayPhase phase = OverlayPhase::Hidden;
    OverlayGlyph glyph = OverlayGlyph::Scan;
    // 0 is fully above the screen edge, 1 is fully down.
    float slide = 0.f;
    // 0 shows the scan glyph, 1 the finished check or cross.
    float morph = 0.f;
    // Horizontal shake, in units of the panel width (failure only).
    float shake = 0.f;
    // Rotating highlight of the scan ring, in degrees.
    float spin = 0.f;
    // Breathing of the scan glyph, 0..1.
    float pulse = 0.f;
};

class ScanAnimation {
public:
    explicit ScanAnimation(const OverlayTiming& timing = OverlayTiming());

    // Starts (or restarts) the scanning animation.
    void start(std::int64_t nowMs);
    // Shows the result. Ignored unless a scan is being shown.
    void finish(bool success, std::int64_t nowMs);
    // Slides the panel away without a result.
    void hide(std::int64_t nowMs);
    // Removes the panel at once.
    void reset();

    // Advances the state to nowMs and returns what to draw.
    OverlayFrame frame(std::int64_t nowMs);

    OverlayPhase phase() const { return phase_; }
    OverlayGlyph glyph() const { return glyph_; }
    bool timedOut() const { return timedOut_; }
    bool active() const { return phase_ != OverlayPhase::Hidden; }

private:
    float slideAt(std::int64_t nowMs) const;
    void beginLeave(std::int64_t nowMs);

    OverlayTiming timing_;
    OverlayPhase phase_ = OverlayPhase::Hidden;
    OverlayGlyph glyph_ = OverlayGlyph::Scan;
    std::int64_t enterStart_ = 0;
    std::int64_t scanStart_ = 0;
    std::int64_t resultStart_ = 0;
    std::int64_t leaveStart_ = 0;
    float leaveFrom_ = 1.f;
    float morphAtLeave_ = 0.f;
    bool timedOut_ = false;
};

float easeOutCubic(float t);
float easeInCubic(float t);

}  // namespace facelogon
