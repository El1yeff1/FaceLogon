#include "facelogon/core.hpp"

#include "binio.hpp"

#include <cctype>

namespace facelogon {

void secureWipe(void* data, std::size_t size) {
    volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(data);
    while (size > 0) {
        *bytes++ = 0;
        --size;
    }
}

void secureWipe(std::string& text) {
    if (!text.empty()) {
        secureWipe(&text[0], text.size());
    }
    text.clear();
    text.shrink_to_fit();
}

void secureWipe(std::u16string& text) {
    if (!text.empty()) {
        secureWipe(&text[0], text.size() * sizeof(char16_t));
    }
    text.clear();
    text.shrink_to_fit();
}

void secureWipe(std::vector<std::uint8_t>& bytes) {
    if (!bytes.empty()) {
        secureWipe(bytes.data(), bytes.size());
    }
    bytes.clear();
    bytes.shrink_to_fit();
}

namespace {

bool appendUtf8(std::string& out, char32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return false;
    }
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return true;
}

bool nextUtf16(const std::u16string& in, std::size_t& index, char32_t* cp) {
    if (index >= in.size()) {
        return false;
    }
    const char16_t lead = in[index++];
    if (lead >= 0xD800 && lead <= 0xDBFF) {
        if (index >= in.size()) {
            return false;
        }
        const char16_t trail = in[index++];
        if (trail < 0xDC00 || trail > 0xDFFF) {
            return false;
        }
        *cp = 0x10000 + ((static_cast<char32_t>(lead - 0xD800) << 10) |
                         static_cast<char32_t>(trail - 0xDC00));
        return true;
    }
    if (lead >= 0xDC00 && lead <= 0xDFFF) {
        return false;
    }
    *cp = lead;
    return true;
}

bool nextUtf8(const std::string& in, std::size_t& index, char32_t* cp) {
    if (index >= in.size()) {
        return false;
    }
    const auto byte = static_cast<unsigned char>(in[index++]);
    if (byte <= 0x7F) {
        *cp = byte;
        return true;
    }
    int extra = 0;
    char32_t value = 0;
    if ((byte & 0xE0) == 0xC0) {
        extra = 1;
        value = byte & 0x1F;
        if (value < 0x02) {
            return false;
        }
    } else if ((byte & 0xF0) == 0xE0) {
        extra = 2;
        value = byte & 0x0F;
    } else if ((byte & 0xF8) == 0xF0) {
        extra = 3;
        value = byte & 0x07;
        if (value > 0x04) {
            return false;
        }
    } else {
        return false;
    }
    if (index + static_cast<std::size_t>(extra) > in.size()) {
        return false;
    }
    for (int i = 0; i < extra; ++i) {
        const auto cont = static_cast<unsigned char>(in[index++]);
        if ((cont & 0xC0) != 0x80) {
            return false;
        }
        value = (value << 6) | (cont & 0x3F);
    }
    if (value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return false;
    }
    if (extra == 2 && value < 0x800) {
        return false;
    }
    if (extra == 3 && value < 0x10000) {
        return false;
    }
    *cp = value;
    return true;
}

void appendUtf16(std::u16string& out, char32_t cp) {
    if (cp <= 0xFFFF) {
        out.push_back(static_cast<char16_t>(cp));
        return;
    }
    const char32_t adjusted = cp - 0x10000;
    out.push_back(static_cast<char16_t>(0xD800 + ((adjusted >> 10) & 0x3FF)));
    out.push_back(static_cast<char16_t>(0xDC00 + (adjusted & 0x3FF)));
}

int hexValue(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

}  // namespace

bool utf8FromUtf16(const std::u16string& in, std::string* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    std::size_t index = 0;
    while (index < in.size()) {
        char32_t cp = 0;
        if (!nextUtf16(in, index, &cp) || !appendUtf8(*out, cp)) {
            out->clear();
            if (error) {
                *error = "invalid UTF-16";
            }
            return false;
        }
    }
    return true;
}

bool utf16FromUtf8(const std::string& in, std::u16string* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    std::size_t index = 0;
    while (index < in.size()) {
        char32_t cp = 0;
        if (!nextUtf8(in, index, &cp)) {
            out->clear();
            if (error) {
                *error = "invalid UTF-8";
            }
            return false;
        }
        appendUtf16(*out, cp);
    }
    return true;
}

bool isSafeSid(const std::string& sid) {
    if (sid.size() < 8 || sid.size() > 184) {
        return false;
    }
    if (sid.compare(0, 4, "S-1-") != 0) {
        return false;
    }
    bool digit = false;
    for (std::size_t i = 4; i < sid.size(); ++i) {
        const char ch = sid[i];
        if (ch >= '0' && ch <= '9') {
            digit = true;
            continue;
        }
        if (ch == '-' && digit) {
            digit = false;
            continue;
        }
        return false;
    }
    return digit;
}

std::string hexEncode(const std::uint8_t* data, std::size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out[i * 2] = kDigits[data[i] >> 4];
        out[i * 2 + 1] = kDigits[data[i] & 0x0f];
    }
    return out;
}

bool hexDecode(const std::string& hex, std::vector<std::uint8_t>* out, std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->clear();
    if (hex.size() % 2 != 0) {
        if (error) {
            *error = "hex length must be even";
        }
        return false;
    }
    out->reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = hexValue(hex[i]);
        const int lo = hexValue(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out->clear();
            if (error) {
                *error = "invalid hex";
            }
            return false;
        }
        out->push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

}  // namespace facelogon

