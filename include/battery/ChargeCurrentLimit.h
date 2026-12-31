// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// hardware-free logic of the battery charge current limit and its MQTT
// override, used by Batteries::Controller. FLT_MAX means unlimited.
namespace Batteries::ChargeCurrentLimit {

struct OverrideCommand {
    enum class Type { Set, Reset, Invalid };

    Type type;
    float amps; // the new override. FLT_MAX unless type is Set.
    std::string value; // the payload as string
};

// interprets the payload of the override command topic
OverrideCommand parseOverrideCommand(uint8_t const* payload, size_t len);

// the battery-reported limit, if it is to be used and recent enough
float batteryLimit(bool useReported, uint32_t ageSeconds, float reported);

// the floor of the limit, only in effect if the reported limit is used
float minLimit(bool useReported, float configuredMin);

// selects the limit in effect. the getters are only called if the configured
// limit is enabled, and the configured maximum only without an override.
template<typename MaxGetter, typename BatteryGetter, typename MinGetter>
float select(bool enabled, float mqttLimit, MaxGetter getConfiguredMaxLimit,
        BatteryGetter getBatteryLimit, MinGetter getConfiguredMinLimit)
{
    // an override applies even if the configured limit is disabled
    if (!enabled) { return mqttLimit; }

    if (mqttLimit != FLT_MAX) {
        return std::min(mqttLimit, std::max<float>(getBatteryLimit(), getConfiguredMinLimit()));
    }

    auto maxChargeLimit = std::min<float>(getConfiguredMaxLimit(), getBatteryLimit());
    return std::max<float>(maxChargeLimit, getConfiguredMinLimit());
}

// decides when to publish the status topic
class StatusPublisher {
public:
    // forget the published value, such that it is published again
    void reset() { _oPublished = std::nullopt; }

    // true at most once per second. the limit is only evaluated then.
    bool isCheckDue(uint32_t now);

    // returns the value to publish, if any, and remembers it as published.
    // changes are published right away, otherwise once per interval.
    std::optional<float> update(float limit, uint32_t now, uint32_t intervalMillis);

private:
    uint32_t _lastCheck = 0;
    uint32_t _lastPublish = 0;
    std::optional<float> _oPublished;
};

} // namespace Batteries::ChargeCurrentLimit
