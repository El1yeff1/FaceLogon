#include "facelogon/core.hpp"

#include "binio.hpp"

#include <fstream>
#include <limits>

namespace facelogon {
namespace {

constexpr char kEmbedMagic[8] = {'F', 'L', 'O', 'G', 'E', 'M', 'B', '1'};
constexpr std::uint32_t kMaxDim = 4096;
constexpr std::uint32_t kMaxTextUnits = 256;
constexpr std::uint32_t kMaxEmbedFile = 1024 * 1024;
constexpr std::uint32_t kMaxCommitMessage = 8192;

bool readAll(const std::string& path, std::vector<std::uint8_t>* out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) {
            *error = "could not open file";
        }
        return false;
    }
    in.seekg(0, std::ios::end);
    const auto length = in.tellg();
    if (length < 0 || static_cast<unsigned long long>(length) > kMaxEmbedFile) {
        if (error) {
            *error = "embedding file has an unexpected size";
        }
        return false;
    }
    in.seekg(0, std::ios::beg);
    out->resize(static_cast<std::size_t>(length));
    if (!out->empty()) {
        in.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(out->size()));
        if (!in) {
            out->clear();
            if (error) {
                *error = "could not read file";
            }
            return false;
        }
    }
    return true;
}

bool fieldOk(const std::string& value) {
    if (value.empty() || value.size() > 512) {
        return false;
    }
    for (unsigned char ch : value) {
        if (ch < 0x20 || ch == 0x7f) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool saveEmbeddingBytes(const EmbeddingFile& file, std::vector<std::uint8_t>* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    if (file.version != kFormatVersion) {
        if (error) {
            *error = "unsupported embedding version";
        }
        return false;
    }
    if (file.values.empty() || file.values.size() > kMaxDim) {
        if (error) {
            *error = "embedding dimension is out of range";
        }
        return false;
    }
    out->insert(out->end(), kEmbedMagic, kEmbedMagic + 8);
    detail::appendU32(*out, file.version);
    detail::appendU32(*out, file.flags);
    detail::appendU32(*out, static_cast<std::uint32_t>(file.values.size()));
    detail::appendU32(*out, file.sampleCount);
    detail::appendU32(*out, 0);
    detail::appendU32(*out, 0);
    for (float value : file.values) {
        detail::appendF32(*out, value);
    }
    return true;
}

bool loadEmbeddingBytes(const std::uint8_t* data, std::size_t size, EmbeddingFile* file, std::string* error) {
    if (file == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    *file = EmbeddingFile{};
    if (data == nullptr || size < 32 || size > kMaxEmbedFile) {
        if (error) {
            *error = "embedding file is the wrong size";
        }
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        if (static_cast<char>(data[i]) != kEmbedMagic[i]) {
            if (error) {
                *error = "embedding file magic is wrong";
            }
            return false;
        }
    }
    const std::uint8_t* cursor = data + 8;
    const std::uint8_t* end = data + size;
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint32_t dim = 0;
    std::uint32_t samples = 0;
    std::uint32_t reserved0 = 0;
    std::uint32_t reserved1 = 0;
    if (!detail::readU32(cursor, end, &version) || !detail::readU32(cursor, end, &flags) ||
        !detail::readU32(cursor, end, &dim) || !detail::readU32(cursor, end, &samples) ||
        !detail::readU32(cursor, end, &reserved0) || !detail::readU32(cursor, end, &reserved1)) {
        if (error) {
            *error = "embedding header is truncated";
        }
        return false;
    }
    (void)reserved0;
    (void)reserved1;
    if (version != kFormatVersion || dim == 0 || dim > kMaxDim) {
        if (error) {
            *error = "embedding header is not supported";
        }
        return false;
    }
    if (static_cast<std::size_t>(end - cursor) != static_cast<std::size_t>(dim) * 4) {
        if (error) {
            *error = "embedding payload size does not match the header";
        }
        return false;
    }
    file->version = version;
    file->flags = flags;
    file->sampleCount = samples;
    file->values.resize(dim);
    for (std::uint32_t i = 0; i < dim; ++i) {
        if (!detail::readF32(cursor, end, &file->values[i])) {
            *file = EmbeddingFile{};
            if (error) {
                *error = "embedding payload is truncated";
            }
            return false;
        }
    }
    return true;
}

bool saveEmbeddingFile(const std::string& path, const EmbeddingFile& file, std::string* error) {
    std::vector<std::uint8_t> bytes;
    if (!saveEmbeddingBytes(file, &bytes, error)) {
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) {
            *error = "could not write embedding file";
        }
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        if (error) {
            *error = "could not write embedding file";
        }
        return false;
    }
    return true;
}

bool loadEmbeddingFile(const std::string& path, EmbeddingFile* file, std::string* error) {
    std::vector<std::uint8_t> bytes;
    if (!readAll(path, &bytes, error)) {
        return false;
    }
    return loadEmbeddingBytes(bytes.data(), bytes.size(), file, error);
}

std::string formatProfile(const UserProfile& profile) {
    std::string qualified = profile.qualified;
    if (qualified.empty() && !profile.domain.empty() && !profile.name.empty()) {
        qualified = profile.domain + "\\" + profile.name;
    }
    std::string text;
    text += "version=1\n";
    text += "sid=" + profile.sid + "\n";
    text += "name=" + profile.name + "\n";
    text += "domain=" + profile.domain + "\n";
    text += "qualified=" + qualified + "\n";
    return text;
}

bool parseProfile(const std::string& text, UserProfile* profile, std::string* error) {
    if (profile == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    *profile = UserProfile{};
    std::string sid;
    std::string name;
    std::string domain;
    std::string qualified;
    std::size_t lineStart = 0;
    while (lineStart <= text.size()) {
        std::size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = text.size();
        }
        std::string line = text.substr(lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lineStart = lineEnd + 1;
        if (line.empty() || line[0] == '#') {
            if (lineEnd == text.size()) {
                break;
            }
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            if (error) {
                *error = "profile line is missing '='";
            }
            return false;
        }
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "sid") {
            sid = value;
        } else if (key == "name") {
            name = value;
        } else if (key == "domain") {
            domain = value;
        } else if (key == "qualified") {
            qualified = value;
        } else if (key == "version") {
            if (value != "1") {
                if (error) {
                    *error = "unsupported profile version";
                }
                return false;
            }
        }
        if (lineEnd == text.size()) {
            break;
        }
    }
    if (!isSafeSid(sid) || !fieldOk(name) || !fieldOk(domain)) {
        if (error) {
            *error = "profile is missing a safe sid, name, or domain";
        }
        return false;
    }
    profile->sid = sid;
    profile->name = name;
    profile->domain = domain;
    profile->qualified = qualified.empty() ? (domain + "\\" + name) : qualified;
    return true;
}

void SecretBlob::wipe() {
    secureWipe(name);
    secureWipe(domain);
    secureWipe(password);
}

bool packSecret(const SecretBlob& blob, std::vector<std::uint8_t>* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    if (blob.name.empty() || blob.password.empty() || blob.name.size() > kMaxTextUnits ||
        blob.domain.size() > kMaxTextUnits || blob.password.size() > kMaxTextUnits) {
        if (error) {
            *error = "account name or password length is not allowed";
        }
        return false;
    }
    detail::appendU32(*out, kSecretMagic);
    detail::appendU32(*out, kFormatVersion);
    detail::appendU32(*out, static_cast<std::uint32_t>(blob.name.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(blob.domain.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(blob.password.size()));
    auto appendUnits = [&](const std::u16string& text) {
        for (char16_t unit : text) {
            detail::appendU16(*out, static_cast<std::uint16_t>(unit));
        }
    };
    appendUnits(blob.name);
    appendUnits(blob.domain);
    appendUnits(blob.password);
    return true;
}

bool unpackSecret(const std::uint8_t* data, std::size_t size, SecretBlob* blob, std::string* error) {
    if (blob == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    blob->wipe();
    if (data == nullptr || size < 20) {
        if (error) {
            *error = "secret blob is truncated";
        }
        return false;
    }
    const std::uint8_t* cursor = data;
    const std::uint8_t* end = data + size;
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t nameUnits = 0;
    std::uint32_t domainUnits = 0;
    std::uint32_t passUnits = 0;
    if (!detail::readU32(cursor, end, &magic) || !detail::readU32(cursor, end, &version) ||
        !detail::readU32(cursor, end, &nameUnits) || !detail::readU32(cursor, end, &domainUnits) ||
        !detail::readU32(cursor, end, &passUnits)) {
        if (error) {
            *error = "secret header is truncated";
        }
        return false;
    }
    if (magic != kSecretMagic || version != kFormatVersion) {
        if (error) {
            *error = "secret blob is not a FaceLogon password";
        }
        return false;
    }
    if (nameUnits == 0 || nameUnits > kMaxTextUnits || domainUnits > kMaxTextUnits || passUnits == 0 ||
        passUnits > kMaxTextUnits) {
        if (error) {
            *error = "secret field length is not allowed";
        }
        return false;
    }
    const std::uint64_t units =
        static_cast<std::uint64_t>(nameUnits) + domainUnits + static_cast<std::uint64_t>(passUnits);
    if (units > (std::numeric_limits<std::uint32_t>::max)() / 2 ||
        static_cast<std::size_t>(end - cursor) != units * 2) {
        if (error) {
            *error = "secret payload size does not match the header";
        }
        return false;
    }
    auto readUnits = [&](std::uint32_t count, std::u16string* text) {
        text->resize(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint16_t unit = 0;
            if (!detail::readU16(cursor, end, &unit)) {
                return false;
            }
            (*text)[i] = static_cast<char16_t>(unit);
        }
        return true;
    };
    if (!readUnits(nameUnits, &blob->name) || !readUnits(domainUnits, &blob->domain) ||
        !readUnits(passUnits, &blob->password)) {
        blob->wipe();
        if (error) {
            *error = "secret payload is truncated";
        }
        return false;
    }
    return true;
}

void CommitRequest::wipe() {
    secureWipe(name);
    secureWipe(domain);
    secureWipe(password);
    secureWipe(embeddingFile);
    flags = 0;
    sid.clear();
}

bool packCommitRequest(const CommitRequest& request, std::vector<std::uint8_t>* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    const bool writePassword = (request.flags & kCommitWritePassword) != 0;
    const bool writeEmbedding = (request.flags & kCommitWriteEmbedding) != 0;
    const bool compare = (request.flags & kCommitCompare) != 0;
    const bool addSample = (request.flags & kCommitAddSample) != 0;
    const bool clearExtra = (request.flags & kCommitClearExtraSamples) != 0;
    if (request.flags == 0 || (!writePassword && !writeEmbedding && !compare && !addSample && !clearExtra)) {
        if (error) {
            *error = "commit request has no action";
        }
        return false;
    }
    if (!isSafeSid(request.sid)) {
        if (error) {
            *error = "commit request sid is not safe";
        }
        return false;
    }
    if (writePassword && (request.password.empty() || request.name.empty())) {
        if (error) {
            *error = "password update needs an account name and a password";
        }
        return false;
    }
    if (addSample && (writeEmbedding || clearExtra)) {
        if (error) {
            *error = "commit request mixes sample actions";
        }
        return false;
    }
    if ((writeEmbedding || compare || addSample) && request.embeddingFile.empty()) {
        if (error) {
            *error = "face data is missing";
        }
        return false;
    }
    if (request.name.size() > kMaxTextUnits || request.domain.size() > kMaxTextUnits ||
        request.password.size() > kMaxTextUnits || request.embeddingFile.size() > kMaxEmbedFile) {
        if (error) {
            *error = "commit request is too large";
        }
        return false;
    }
    detail::appendU32(*out, kCommitMagic);
    detail::appendU32(*out, kFormatVersion);
    detail::appendU32(*out, request.flags);
    detail::appendU32(*out, static_cast<std::uint32_t>(request.sid.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(request.name.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(request.domain.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(request.password.size()));
    detail::appendU32(*out, static_cast<std::uint32_t>(request.embeddingFile.size()));
    out->insert(out->end(), request.sid.begin(), request.sid.end());
    for (char16_t unit : request.name) {
        detail::appendU16(*out, static_cast<std::uint16_t>(unit));
    }
    for (char16_t unit : request.domain) {
        detail::appendU16(*out, static_cast<std::uint16_t>(unit));
    }
    for (char16_t unit : request.password) {
        detail::appendU16(*out, static_cast<std::uint16_t>(unit));
    }
    out->insert(out->end(), request.embeddingFile.begin(), request.embeddingFile.end());
    return true;
}

bool unpackCommitRequest(const std::uint8_t* data, std::size_t size, CommitRequest* request, std::string* error) {
    if (request == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    request->wipe();
    if (data == nullptr || size < 32) {
        if (error) {
            *error = "commit request is truncated";
        }
        return false;
    }
    const std::uint8_t* cursor = data;
    const std::uint8_t* end = data + size;
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint32_t sidLen = 0;
    std::uint32_t nameUnits = 0;
    std::uint32_t domainUnits = 0;
    std::uint32_t passUnits = 0;
    std::uint32_t embedLen = 0;
    if (!detail::readU32(cursor, end, &magic) || !detail::readU32(cursor, end, &version) ||
        !detail::readU32(cursor, end, &flags) || !detail::readU32(cursor, end, &sidLen) ||
        !detail::readU32(cursor, end, &nameUnits) || !detail::readU32(cursor, end, &domainUnits) ||
        !detail::readU32(cursor, end, &passUnits) || !detail::readU32(cursor, end, &embedLen)) {
        if (error) {
            *error = "commit header is truncated";
        }
        return false;
    }
    if (magic != kCommitMagic || version != kFormatVersion) {
        if (error) {
            *error = "commit request magic is wrong";
        }
        return false;
    }
    if (sidLen == 0 || sidLen > 184 || nameUnits > kMaxTextUnits || domainUnits > kMaxTextUnits ||
        passUnits > kMaxTextUnits || embedLen > kMaxEmbedFile) {
        if (error) {
            *error = "commit field length is not allowed";
        }
        return false;
    }
    const std::uint64_t payload = static_cast<std::uint64_t>(sidLen) +
                                  static_cast<std::uint64_t>(nameUnits) * 2 +
                                  static_cast<std::uint64_t>(domainUnits) * 2 +
                                  static_cast<std::uint64_t>(passUnits) * 2 + embedLen;
    if (static_cast<std::uint64_t>(end - cursor) != payload) {
        if (error) {
            *error = "commit payload size does not match the header";
        }
        return false;
    }
    request->flags = flags;
    request->sid.assign(reinterpret_cast<const char*>(cursor), sidLen);
    cursor += sidLen;
    auto readUnits = [&](std::uint32_t count, std::u16string* text) {
        text->resize(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint16_t unit = 0;
            if (!detail::readU16(cursor, end, &unit)) {
                return false;
            }
            (*text)[i] = static_cast<char16_t>(unit);
        }
        return true;
    };
    if (!readUnits(nameUnits, &request->name) || !readUnits(domainUnits, &request->domain) ||
        !readUnits(passUnits, &request->password)) {
        request->wipe();
        if (error) {
            *error = "commit text is truncated";
        }
        return false;
    }
    request->embeddingFile.assign(cursor, cursor + embedLen);
    if (!isSafeSid(request->sid)) {
        request->wipe();
        if (error) {
            *error = "commit request sid is not safe";
        }
        return false;
    }
    return true;
}

bool packCommitResponse(const CommitResponse& response, std::vector<std::uint8_t>* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    if (response.message.size() > kMaxCommitMessage) {
        if (error) {
            *error = "commit response is too large";
        }
        return false;
    }
    detail::appendU32(*out, kCommitMagic);
    detail::appendU32(*out, kFormatVersion);
    detail::appendU32(*out, response.code);
    detail::appendU32(*out, static_cast<std::uint32_t>(response.message.size()));
    out->insert(out->end(), response.message.begin(), response.message.end());
    return true;
}

bool unpackCommitResponse(const std::uint8_t* data, std::size_t size, CommitResponse* response, std::string* error) {
    if (response == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    *response = CommitResponse{};
    if (data == nullptr || size < 16) {
        if (error) {
            *error = "commit response is truncated";
        }
        return false;
    }
    const std::uint8_t* cursor = data;
    const std::uint8_t* end = data + size;
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t code = 0;
    std::uint32_t length = 0;
    if (!detail::readU32(cursor, end, &magic) || !detail::readU32(cursor, end, &version) ||
        !detail::readU32(cursor, end, &code) || !detail::readU32(cursor, end, &length)) {
        if (error) {
            *error = "commit response header is truncated";
        }
        return false;
    }
    if (magic != kCommitMagic || version != kFormatVersion || length > kMaxCommitMessage ||
        static_cast<std::size_t>(end - cursor) != length) {
        if (error) {
            *error = "commit response is not valid";
        }
        return false;
    }
    response->code = code;
    response->message.assign(reinterpret_cast<const char*>(cursor), length);
    return true;
}

std::string faceSampleFileName(int slot) {
    if (slot < 0 || slot >= kMaxFaceSamples) {
        return std::string();
    }
    if (slot == 0) {
        return "embedding.bin";
    }
    return "embedding-" + std::to_string(slot + 1) + ".bin";
}

int nextFreeSampleSlot(const std::vector<bool>& present) {
    for (int slot = 0; slot < kMaxFaceSamples; ++slot) {
        if (static_cast<std::size_t>(slot) >= present.size() || !present[static_cast<std::size_t>(slot)]) {
            return slot;
        }
    }
    return -1;
}

std::string formatEnrollMarker(int samples) {
    if (samples < 1) {
        samples = 1;
    }
    if (samples > kMaxFaceSamples) {
        samples = kMaxFaceSamples;
    }
    return "enrolled=1\r\nversion=1\r\nsamples=" + std::to_string(samples) + "\r\n";
}

int parseEnrollMarkerSamples(const std::string& text) {
    const std::string key = "samples=";
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.compare(0, key.size(), key) == 0) {
            const std::string value = line.substr(key.size());
            if (value.size() == 1 && value[0] >= '1' && value[0] <= '9') {
                const int samples = value[0] - '0';
                return samples > kMaxFaceSamples ? kMaxFaceSamples : samples;
            }
            return 1;
        }
        at = end + 1;
    }
    return 1;
}

}  // namespace facelogon
