// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cfloat>
#include <memory>
#include <mutex>
#include <optional>
#include <TaskSchedulerDeclarations.h>
#include <battery/Provider.h>
#include <battery/Stats.h>

namespace Batteries {

class Controller {
public:
    void init(Scheduler&);
    void updateSettings();

    float getDischargeCurrentLimit();
    float getChargeCurrentLimit() const;

    void subscribeTopics();
    void unsubscribeTopics();

    std::shared_ptr<Stats const> getStats() const;

private:
    void loop();
    void publishChargeCurrentLimit();
    void onMqttChargeCurrentLimitOverride(uint8_t const* payload, size_t len);

    Task _loopTask;
    mutable std::mutex _mutex;
    std::unique_ptr<Provider> _upProvider = nullptr;

    // set from the MQTT task, read from the main loop. FLT_MAX: no override.
    std::atomic<float> _chargeCurrentLimitOverride { FLT_MAX };

    uint32_t _lastLimitCheck = 0;
    uint32_t _lastLimitPublish = 0;
    std::optional<float> _oPublishedLimit;
};

} // namespace Batteries

extern Batteries::Controller Battery;
