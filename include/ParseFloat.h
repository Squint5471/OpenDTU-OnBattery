// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>

// hardware-free implementation of Utils::getFromString<float>.
// strict: reject values with trailing characters, e.g., "1junk", and nan/inf
inline std::optional<float> parseFloat(char const* val, bool strict)
{
    if (val == nullptr) {
        return std::nullopt;
    }

    float res = 0;
    size_t parsedLen = 0;

    try {
        res = std::stof(val, &parsedLen);
    }
    catch (std::invalid_argument const&) {
        return std::nullopt;
    }
    catch (std::out_of_range const&) {
        return std::nullopt;
    }

    if (strict && (val[parsedLen] != '\0' || !std::isfinite(res))) {
        return std::nullopt;
    }

    return res;
}
