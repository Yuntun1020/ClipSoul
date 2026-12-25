#pragma once
#include <array>
#include <optional>
#include <string_view>

namespace ClipSoul {
using ReleaseVersion = std::array<unsigned,3>;
constexpr std::optional<ReleaseVersion> ParseReleaseVersion(std::wstring_view tag) {
    if (!tag.starts_with(L"v")) return {};
    tag.remove_prefix(1);
    ReleaseVersion parts{};
    for (size_t i = 0; i < parts.size(); ++i) {
        size_t n = 0;
        while (n < tag.size() && tag[n] >= L'0' && tag[n] <= L'9') {
            if (n >= 5 || (n && tag.front() == L'0')) return {};
            parts[i] = parts[i] * 10 + static_cast<unsigned>(tag[n++] - L'0');
        }
        if (!n) return {};
        tag.remove_prefix(n);
        if (i < 2) {
            if (!tag.starts_with(L".")) return {};
            tag.remove_prefix(1);
        }
    }
    if (!tag.empty()) return {};
    return parts;
}
}
