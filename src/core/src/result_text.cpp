#include "facelogon/core.hpp"

#include "binio.hpp"

#include <cmath>
#include <cstdlib>
#include <sstream>

namespace facelogon {
namespace {

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool parseInt(const std::string& text, int* out) {
    if (text.empty() || out == nullptr) {
        return false;
    }
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    *out = static_cast<int>(value);
    return true;
}

bool parseFloat(const std::string& text, float* out) {
    if (text.empty() || out == nullptr) {
        return false;
    }
    char* end = nullptr;
    const float value = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    *out = value;
    return true;
}

std::string embeddingToHex(const std::vector<float>& values) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(values.size() * 4);
    for (float value : values) {
        detail::appendF32(bytes, value);
    }
    return hexEncode(bytes.data(), bytes.size());
}

bool embeddingFromHex(const std::string& hex, std::vector<float>* values, std::string* error) {
    std::vector<std::uint8_t> bytes;
    if (!hexDecode(hex, &bytes, error)) {
        return false;
    }
    if (bytes.size() % 4 != 0) {
        if (error) {
            *error = "embedding hex is not a sequence of floats";
        }
        return false;
    }
    values->clear();
    values->reserve(bytes.size() / 4);
    const std::uint8_t* cursor = bytes.data();
    const std::uint8_t* end = bytes.data() + bytes.size();
    while (cursor < end) {
        float value = 0.f;
        if (!detail::readF32(cursor, end, &value)) {
            values->clear();
            if (error) {
                *error = "embedding hex is truncated";
            }
            return false;
        }
        values->push_back(value);
    }
    return true;
}

}  // namespace

const char* helperStatusName(HelperStatus status) {
    switch (status) {
        case HelperStatus::Match:
            return "match";
        case HelperStatus::NoMatch:
            return "nomatch";
        case HelperStatus::Probe:
            return "probe";
        case HelperStatus::Enrolled:
            return "enrolled";
        case HelperStatus::Error:
            return "error";
        case HelperStatus::Unknown:
            break;
    }
    return "unknown";
}

HelperStatus helperStatusFromName(const std::string& name) {
    if (name == "match") {
        return HelperStatus::Match;
    }
    if (name == "nomatch") {
        return HelperStatus::NoMatch;
    }
    if (name == "probe") {
        return HelperStatus::Probe;
    }
    if (name == "enrolled") {
        return HelperStatus::Enrolled;
    }
    if (name == "error") {
        return HelperStatus::Error;
    }
    return HelperStatus::Unknown;
}

std::string formatProgressLine(int captured, int needed) {
    return "FACELOGON_PROGRESS captured=" + std::to_string(captured) + " needed=" + std::to_string(needed);
}

std::string formatIdentityLine(const std::vector<float>& embedding) {
    return "FACELOGON_IDENTITY " + embeddingToHex(embedding);
}

bool parseIdentityLine(const std::string& line, std::vector<float>* embedding) {
    const std::string prefix = "FACELOGON_IDENTITY ";
    if (embedding == nullptr) {
        return false;
    }
    embedding->clear();
    if (line.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    if (!embeddingFromHex(line.substr(prefix.size()), embedding, nullptr) ||
        embedding->size() != static_cast<std::size_t>(kDefaultEmbeddingDim)) {
        embedding->clear();
        return false;
    }
    for (float value : *embedding) {
        if (!std::isfinite(value)) {
            embedding->clear();
            return false;
        }
    }
    return true;
}

ProgressLine parseProgressLine(const std::string& line) {
    ProgressLine progress;
    const std::string trimmed = trim(line);
    const std::string prefix = "FACELOGON_PROGRESS";
    if (trimmed.compare(0, prefix.size(), prefix) != 0) {
        return progress;
    }
    const std::string rest = trim(trimmed.substr(prefix.size()));
    int captured = -1;
    int needed = -1;
    std::size_t start = 0;
    while (start < rest.size()) {
        std::size_t space = rest.find(' ', start);
        if (space == std::string::npos) {
            space = rest.size();
        }
        const std::string token = rest.substr(start, space - start);
        const auto eq = token.find('=');
        if (eq != std::string::npos) {
            const std::string key = token.substr(0, eq);
            const std::string value = token.substr(eq + 1);
            if (key == "captured") {
                parseInt(value, &captured);
            } else if (key == "needed") {
                parseInt(value, &needed);
            }
        }
        start = space + 1;
    }
    if (captured >= 0 && needed >= 0) {
        progress.valid = true;
        progress.captured = captured;
        progress.needed = needed;
    }
    return progress;
}

std::string formatHelperResult(const HelperResult& result) {
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(6);
    out << "FACELOGON_RESULT 1\n";
    out << "status=" << helperStatusName(result.status) << "\n";
    out << "score=" << result.score << "\n";
    out << "liveness=" << (result.liveness ? 1 : 0) << "\n";
    out << "passive=" << (result.passive ? 1 : 0) << "\n";
    out << "motion=" << (result.motion ? 1 : 0) << "\n";
    out << "real=" << result.realScore << "\n";
    out << "turn=" << result.turn << "\n";
    out << "challenge=" << detail::sanitizeLine(result.challengeAsked) << "\n";
    out << "challenge_ok=" << (result.challenge ? 1 : 0) << "\n";
    out << "depth=" << (result.depth ? 1 : 0) << "\n";
    out << "natural_proof=" << detail::sanitizeLine(result.naturalProof) << "\n";
    out << "natural_identity=" << (result.naturalIdentity ? 1 : 0) << "\n";
    out << "screen=" << (result.screen ? 1 : 0) << "\n";
    out << "parallax=" << result.parallax << "\n";
    out << "samples=" << result.samples << "\n";
    out << "needed=" << result.needed << "\n";
    const int dim = result.embedding.empty() ? result.dim : static_cast<int>(result.embedding.size());
    out << "dim=" << dim << "\n";
    out << "sid=" << detail::sanitizeLine(result.sid) << "\n";
    out << "message=" << detail::sanitizeLine(result.message) << "\n";
    if (!result.embedding.empty()) {
        out << "embedding=" << embeddingToHex(result.embedding) << "\n";
    }
    return out.str();
}

bool parseHelperResult(const std::string& text, HelperResult* result, std::string* error) {
    if (result == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    *result = HelperResult{};
    const std::string marker = "FACELOGON_RESULT";
    const auto markerAt = text.rfind(marker);
    if (markerAt == std::string::npos) {
        if (error) {
            *error = "helper result header is missing";
        }
        return false;
    }
    std::string block = text.substr(markerAt);
    bool sawStatus = false;
    std::string embeddingHex;
    std::size_t lineStart = 0;
    bool first = true;
    while (lineStart <= block.size()) {
        std::size_t lineEnd = block.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = block.size();
        }
        std::string line = trim(block.substr(lineStart, lineEnd - lineStart));
        const bool last = lineEnd == block.size();
        lineStart = lineEnd + 1;
        if (line.empty()) {
            if (last) {
                break;
            }
            continue;
        }
        if (first) {
            first = false;
            if (line.compare(0, marker.size(), marker) != 0) {
                if (error) {
                    *error = "helper result header is missing";
                }
                return false;
            }
            const std::string version = trim(line.substr(marker.size()));
            if (version != "1") {
                if (error) {
                    *error = "unsupported helper result version";
                }
                return false;
            }
            if (last) {
                break;
            }
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            if (last) {
                break;
            }
            continue;
        }
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "status") {
            result->status = helperStatusFromName(value);
            sawStatus = result->status != HelperStatus::Unknown;
        } else if (key == "score") {
            if (!parseFloat(value, &result->score)) {
                if (error) {
                    *error = "helper score is not a number";
                }
                return false;
            }
        } else if (key == "liveness") {
            result->liveness = value == "1" || value == "true";
        } else if (key == "passive") {
            result->passive = value == "1" || value == "true";
        } else if (key == "motion") {
            result->motion = value == "1" || value == "true";
        } else if (key == "real") {
            parseFloat(value, &result->realScore);
        } else if (key == "turn") {
            parseFloat(value, &result->turn);
        } else if (key == "challenge") {
            result->challengeAsked = value;
        } else if (key == "challenge_ok") {
            result->challenge = value == "1" || value == "true";
        } else if (key == "natural_proof") {
            result->naturalProof = value;
        } else if (key == "natural_identity") {
            result->naturalIdentity = value == "1";
        } else if (key == "depth") {
            result->depth = value == "1" || value == "true";
        } else if (key == "screen") {
            result->screen = value == "1" || value == "true";
        } else if (key == "parallax") {
            parseFloat(value, &result->parallax);
        } else if (key == "samples") {
            parseInt(value, &result->samples);
        } else if (key == "needed") {
            parseInt(value, &result->needed);
        } else if (key == "dim") {
            parseInt(value, &result->dim);
        } else if (key == "sid") {
            result->sid = value;
        } else if (key == "message") {
            result->message = value;
        } else if (key == "embedding") {
            embeddingHex = value;
        }
        if (last) {
            break;
        }
    }
    if (!sawStatus) {
        if (error) {
            *error = "helper result has no status";
        }
        return false;
    }
    if (!embeddingHex.empty()) {
        if (!embeddingFromHex(embeddingHex, &result->embedding, error)) {
            return false;
        }
        result->dim = static_cast<int>(result->embedding.size());
    }
    if (!result->sid.empty() && !isSafeSid(result->sid)) {
        if (error) {
            *error = "helper result sid is not safe";
        }
        return false;
    }
    return true;
}

}  // namespace facelogon
