#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace facelogon {
namespace detail {

inline void appendU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

inline void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffu));
}

inline void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }
}

inline void appendF32(std::vector<std::uint8_t>& out, float value) {
    static_assert(sizeof(float) == 4, "float must be 32-bit");
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits);
}

inline bool need(const std::uint8_t* cursor, const std::uint8_t* end, std::size_t n) {
    return cursor != nullptr && end != nullptr && cursor <= end &&
           static_cast<std::size_t>(end - cursor) >= n;
}

inline bool readU16(const std::uint8_t*& cursor, const std::uint8_t* end, std::uint16_t* value) {
    if (!need(cursor, end, 2)) {
        return false;
    }
    *value = static_cast<std::uint16_t>(cursor[0] | (static_cast<std::uint16_t>(cursor[1]) << 8));
    cursor += 2;
    return true;
}

inline bool readU32(const std::uint8_t*& cursor, const std::uint8_t* end, std::uint32_t* value) {
    if (!need(cursor, end, 4)) {
        return false;
    }
    *value = static_cast<std::uint32_t>(cursor[0]) |
             (static_cast<std::uint32_t>(cursor[1]) << 8) |
             (static_cast<std::uint32_t>(cursor[2]) << 16) |
             (static_cast<std::uint32_t>(cursor[3]) << 24);
    cursor += 4;
    return true;
}

inline bool readU64(const std::uint8_t*& cursor, const std::uint8_t* end, std::uint64_t* value) {
    if (!need(cursor, end, 8)) {
        return false;
    }
    std::uint64_t out = 0;
    for (int i = 0; i < 8; ++i) {
        out |= static_cast<std::uint64_t>(cursor[i]) << (8 * i);
    }
    cursor += 8;
    *value = out;
    return true;
}

inline bool readF32(const std::uint8_t*& cursor, const std::uint8_t* end, float* value) {
    std::uint32_t bits = 0;
    if (!readU32(cursor, end, &bits)) {
        return false;
    }
    std::memcpy(value, &bits, sizeof(bits));
    return true;
}

inline void putU16(std::uint8_t* dest, std::uint16_t value) {
    dest[0] = static_cast<std::uint8_t>(value & 0xffu);
    dest[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

inline void putU32(std::uint8_t* dest, std::uint32_t value) {
    dest[0] = static_cast<std::uint8_t>(value & 0xffu);
    dest[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    dest[2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    dest[3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

inline void putU64(std::uint8_t* dest, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        dest[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
    }
}

inline std::string sanitizeLine(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        if (ch == '\r' || ch == '\n' || ch == '\0') {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

}  // namespace detail
}  // namespace facelogon
