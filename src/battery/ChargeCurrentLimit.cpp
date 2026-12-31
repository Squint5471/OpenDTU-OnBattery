// SPDX-License-Identifier: GPL-2.0-or-later
#include <battery/ChargeCurrentLimit.h>
#include <ParseFloat.h>
#include <cmath>

namespace Batteries::ChargeCurrentLimit {

OverrideCommand parseOverrideCommand(uint8_t const* payload, size_t len)
{
    using Type = OverrideCommand::Type;

    // an empty payload resets the override. publishing it retained also
    // removes a previously retained value from the broker.
    std::string const value = (len > 0) ? std::string(reinterpret_cast<char const*>(payload), len) : "";

    if (value.empty() || value == "reset") {
        return { Type::Reset, FLT_MAX, value };
    }

    auto const amps = parseFloat(value.c_str(), true);
    if (!amps || !std::isfinite(*amps) || *amps < 0) {
        return { Type::Invalid, FLT_MAX, value };
    }

    return { Type::Set, *amps, value };
}

float batteryLimit(bool useReported, uint32_t ageSeconds, float reported)
{
    if (!useReported) { return FLT_MAX; }

    if (ageSeconds > 60) { return FLT_MAX; } // unusable

    return reported;
}

float minLimit(bool useReported, float configuredMin)
{
    if (!useReported) { return 0.0f; }

    if (configuredMin < 0.0f) { return 0.0f; } // invalid setting

    return configuredMin;
}

bool StatusPublisher::isCheckDue(uint32_t now)
{
    if ((now - _lastCheck) < 1000) { return false; }
    _lastCheck = now;
    return true;
}

std::optional<float> StatusPublisher::update(float limit, uint32_t now, uint32_t intervalMillis)
{
    // -1 means that no limit is in effect
    if (limit == FLT_MAX) { limit = -1; }

    if (_oPublished == limit && (now - _lastPublish) < intervalMillis) { return std::nullopt; }

    _oPublished = limit;
    _lastPublish = now;
    return limit;
}

} // namespace Batteries::ChargeCurrentLimit
