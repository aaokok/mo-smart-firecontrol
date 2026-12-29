#pragma once

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace sfc {

// Compatibility checksum, not an authentication primitive or a full map digest.
// Reserve zero for unknown / not ready. Serialize numbers, never addresses or padding.
class CoreRulesHasher {
    uint32_t hash_ = 2166136261u;
    bool valid_ = true;

public:
    void Byte(uint8_t b) noexcept { hash_ = (hash_ ^ b) * 16777619u; }
    void Number(uint32_t n) noexcept {
        for (int shift = 0; shift < 32; shift += 8) Byte(static_cast<uint8_t>(n >> shift));
    }
    void Real(double n) noexcept {
        if (!std::isfinite(n)) { valid_ = false; return; }
        const auto bits = std::bit_cast<uint64_t>(n == 0.0 ? 0.0 : n);
        Number(static_cast<uint32_t>(bits));
        Number(static_cast<uint32_t>(bits >> 32));
    }
    void Name(std::string_view s) noexcept {
        if (s.empty()) { valid_ = false; return; }
        Number(static_cast<uint32_t>(s.size()));
        for (unsigned char c : s) {
            Byte(c >= 'A' && c <= 'Z' ? static_cast<uint8_t>(c - 'A' + 'a') : c);
        }
    }
    uint32_t Result() const noexcept { return valid_ ? hash_ : 0u; }
};

// AbstractTypeClass::ID may occupy all 24 bytes without an in-field terminator.
inline std::string_view RuleTypeId(const char (&id)[24]) noexcept {
    const std::string_view field{id, sizeof id};
    return field.substr(0, field.find('\0'));
}

template <std::size_t N>
std::string_view BoundedRuleName(const char (&text)[N]) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
        if (text[i] == '\0') return {text, i};
    }
    return {};
}

template<class Table>
bool CoreTableReady(const Table& table) noexcept {
    return table.Items && table.Count > 0 && table.Count <= table.Capacity;
}

template<class Table, class HashRow>
bool AddCoreTable(CoreRulesHasher& h, const Table& table, HashRow hashRow) noexcept {
    if (!CoreTableReady(table)) return false;
    h.Number(static_cast<uint32_t>(table.Count));
    for (int i = 0; i < table.Count; ++i) {
        if (!table.Items[i] || !hashRow(h, *table.Items[i])) return false;
    }
    return h.Result() != 0;
}

template<class Key>
class CoreRulesCache {
    Key key_{};
    uint32_t signature_ = 0;
    int lastFrame_ = -1;
    int sampledAt_ = -1;

public:
    static constexpr int RecheckFrames = 150;
    static constexpr int RetryFrames = 30;
    void Reset() noexcept { *this = {}; }

    template<class Compute>
    uint32_t Refresh(bool inputsReady, const Key& key, int frame, Compute compute) noexcept {
        if (!inputsReady || frame < 0) {
            Reset();
            return 0;
        }
        if (frame < lastFrame_) {
            // A rollback without an explicit match reset is not a verified continuation.
            Reset();
            return 0;
        }
        lastFrame_ = frame;
        if (signature_ && !(key_ == key)) {
            // Invalidate before observing anything with the new bindings. A frozen
            // admission will block until the regular match reset clears it.
            Reset();
            return 0;
        }
        const int interval = signature_ ? RecheckFrames : RetryFrames;
        if (sampledAt_ < 0 || !(key_ == key) || frame - sampledAt_ >= interval) {
            const uint32_t next = compute();
            if (signature_ && next != signature_) {
                Reset();
                return 0;
            }
            signature_ = next; // Zero is never an admissible cached value.
            key_ = key;
            sampledAt_ = frame;
        }
        return signature_;
    }
};

} // namespace sfc
