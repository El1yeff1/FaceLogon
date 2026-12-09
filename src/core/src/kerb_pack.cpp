#include "facelogon/core.hpp"

#include "binio.hpp"

namespace facelogon {
namespace {

constexpr std::size_t kMaxUnits = 256;

bool fitsString(const std::u16string& text, std::string* error, bool required) {
    if (required && text.empty()) {
        if (error) {
            *error = "logon field is empty";
        }
        return false;
    }
    if (text.size() > kMaxUnits) {
        if (error) {
            *error = "logon field is too long";
        }
        return false;
    }
    const std::size_t bytesWithNul = (text.size() + 1) * sizeof(char16_t);
    if (bytesWithNul > 0xffffu) {
        if (error) {
            *error = "logon field does not fit in a UNICODE_STRING";
        }
        return false;
    }
    return true;
}

}  // namespace

void PackedKerb::wipe() {
    secureWipe(bytes);
}

bool packKerbInteractiveUnlockLogon(const std::u16string& domain,
                                    const std::u16string& user,
                                    const std::u16string& password,
                                    LogonMessageType type,
                                    PackedKerb* out,
                                    std::string* error) {
    if (out == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    out->bytes.clear();
    if (type != LogonMessageType::Interactive && type != LogonMessageType::WorkstationUnlock) {
        if (error) {
            *error = "unsupported logon message type";
        }
        return false;
    }
    if (!fitsString(domain, error, true) || !fitsString(user, error, true) ||
        !fitsString(password, error, true)) {
        return false;
    }

    const std::uint16_t domainBytes = static_cast<std::uint16_t>(domain.size() * sizeof(char16_t));
    const std::uint16_t userBytes = static_cast<std::uint16_t>(user.size() * sizeof(char16_t));
    const std::uint16_t passBytes = static_cast<std::uint16_t>(password.size() * sizeof(char16_t));
    const std::uint16_t domainMax = static_cast<std::uint16_t>(domainBytes + sizeof(char16_t));
    const std::uint16_t userMax = static_cast<std::uint16_t>(userBytes + sizeof(char16_t));
    const std::uint16_t passMax = static_cast<std::uint16_t>(passBytes + sizeof(char16_t));

    const std::uint32_t domainAt = KerbPackLayout::kSize;
    const std::uint32_t userAt = domainAt + domainMax;
    const std::uint32_t passAt = userAt + userMax;
    const std::uint32_t total = passAt + passMax;

    out->bytes.assign(total, 0);
    std::uint8_t* base = out->bytes.data();
    detail::putU32(base + KerbPackLayout::kMessageType, static_cast<std::uint32_t>(type));

    detail::putU16(base + KerbPackLayout::kDomainLen, domainBytes);
    detail::putU16(base + KerbPackLayout::kDomainMax, domainMax);
    detail::putU64(base + KerbPackLayout::kDomainBuf, domainAt);

    detail::putU16(base + KerbPackLayout::kUserLen, userBytes);
    detail::putU16(base + KerbPackLayout::kUserMax, userMax);
    detail::putU64(base + KerbPackLayout::kUserBuf, userAt);

    detail::putU16(base + KerbPackLayout::kPassLen, passBytes);
    detail::putU16(base + KerbPackLayout::kPassMax, passMax);
    detail::putU64(base + KerbPackLayout::kPassBuf, passAt);

    auto writeString = [&](std::uint32_t at, const std::u16string& text) {
        for (std::size_t i = 0; i < text.size(); ++i) {
            detail::putU16(base + at + static_cast<std::uint32_t>(i * 2),
                           static_cast<std::uint16_t>(text[i]));
        }
    };
    writeString(domainAt, domain);
    writeString(userAt, user);
    writeString(passAt, password);
    return true;
}

bool unpackKerbInteractiveUnlockLogon(const std::uint8_t* data,
                                      std::size_t size,
                                      std::u16string* domain,
                                      std::u16string* user,
                                      std::u16string* password,
                                      LogonMessageType* type,
                                      std::string* error) {
    if (domain == nullptr || user == nullptr || password == nullptr || type == nullptr) {
        if (error) {
            *error = "missing output";
        }
        return false;
    }
    domain->clear();
    user->clear();
    password->clear();
    if (data == nullptr || size < KerbPackLayout::kSize) {
        if (error) {
            *error = "kerb blob is truncated";
        }
        return false;
    }
    const std::uint8_t* cursor = data + KerbPackLayout::kMessageType;
    std::uint32_t message = 0;
    if (!detail::readU32(cursor, data + size, &message)) {
        if (error) {
            *error = "kerb message type is truncated";
        }
        return false;
    }
    if (message != static_cast<std::uint32_t>(LogonMessageType::Interactive) &&
        message != static_cast<std::uint32_t>(LogonMessageType::WorkstationUnlock)) {
        if (error) {
            *error = "kerb message type is not supported";
        }
        return false;
    }
    *type = static_cast<LogonMessageType>(message);

    auto readField = [&](std::uint32_t lenAt, std::uint32_t maxAt, std::uint32_t bufAt, std::u16string* text) {
        std::uint16_t length = 0;
        std::uint16_t maximum = 0;
        std::uint64_t offset = 0;
        const std::uint8_t* lenCursor = data + lenAt;
        const std::uint8_t* maxCursor = data + maxAt;
        const std::uint8_t* bufCursor = data + bufAt;
        if (!detail::readU16(lenCursor, data + size, &length) ||
            !detail::readU16(maxCursor, data + size, &maximum) ||
            !detail::readU64(bufCursor, data + size, &offset)) {
            return false;
        }
        if ((length % 2) != 0 || maximum != length + 2 || offset > size || maximum > size - offset) {
            return false;
        }
        const std::size_t chars = length / 2;
        text->resize(chars);
        for (std::size_t i = 0; i < chars; ++i) {
            const std::uint8_t* unit = data + static_cast<std::size_t>(offset) + i * 2;
            std::uint16_t value = 0;
            const std::uint8_t* unitCursor = unit;
            if (!detail::readU16(unitCursor, data + size, &value)) {
                return false;
            }
            (*text)[i] = static_cast<char16_t>(value);
        }
        return true;
    };

    if (!readField(KerbPackLayout::kDomainLen, KerbPackLayout::kDomainMax, KerbPackLayout::kDomainBuf, domain) ||
        !readField(KerbPackLayout::kUserLen, KerbPackLayout::kUserMax, KerbPackLayout::kUserBuf, user) ||
        !readField(KerbPackLayout::kPassLen, KerbPackLayout::kPassMax, KerbPackLayout::kPassBuf, password)) {
        domain->clear();
        user->clear();
        secureWipe(*password);
        if (error) {
            *error = "kerb strings are not packed correctly";
        }
        return false;
    }
    return true;
}

}  // namespace facelogon
