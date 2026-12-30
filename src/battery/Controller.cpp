// SPDX-License-Identifier: GPL-2.0-or-later
#include <battery/Controller.h>
#include <battery/jbdbms/Provider.h>
#include <battery/jkbms/Provider.h>
#include <battery/mqtt/Provider.h>
#include <battery/pylontech/Provider.h>
#include <battery/pytes/Provider.h>
#include <battery/sbs/Provider.h>
#include <battery/victronsmartshunt/Provider.h>
#include <battery/zendure/LocalMqttProvider.h>
#include <battery/zendure/ZendureMqttProvider.h>
#include <Configuration.h>
#include <MqttSettings.h>
#include <Utils.h>
#include <LogHelper.h>
#include <cmath>
#include <string>

#undef TAG
static const char* TAG = "battery";
static const char* SUBTAG = "Controller";

Batteries::Controller Battery;

namespace Batteries {

static constexpr char const* kChargeCurrentLimitTopic = "battery/cmd/charge_current_limit";

void Controller::subscribeTopics()
{
    String const topic = MqttSettings.getPrefix() + kChargeCurrentLimitTopic;
    MqttSettings.subscribe(topic, 0/*QoS*/,
            [this](espMqttClientTypes::MessageProperties const&, char const*,
                    uint8_t const* payload, size_t len) {
                onMqttChargeCurrentLimitOverride(payload, len);
            });
}

void Controller::unsubscribeTopics()
{
    MqttSettings.unsubscribe(MqttSettings.getPrefix() + kChargeCurrentLimitTopic);
    _chargeCurrentLimitOverride = FLT_MAX;
}

void Controller::onMqttChargeCurrentLimitOverride(uint8_t const* payload, size_t len)
{
    // an empty payload resets the override. publishing it retained also
    // removes a previously retained value from the broker.
    std::string const value = (len > 0) ? std::string(reinterpret_cast<char const*>(payload), len) : "";

    if (value.empty() || value == "reset") {
        _chargeCurrentLimitOverride = FLT_MAX;
        DTU_LOGI("Charge current limit override reset");
        return;
    }

    auto const amps = Utils::getFromString<float>(value.c_str(), true);
    if (!amps || !std::isfinite(*amps) || *amps < 0) {
        DTU_LOGW("Ignoring invalid charge current limit override '%s'", value.c_str());
        return;
    }

    _chargeCurrentLimitOverride = *amps;
    DTU_LOGI("Charge current limit override set to %.1f A", *amps);
}

std::shared_ptr<Stats const> Controller::getStats() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (!_upProvider) {
        static auto sspDummyStats = std::make_shared<Stats>();
        return sspDummyStats;
    }

    return _upProvider->getStats();
}

void Controller::init(Scheduler& scheduler)
{
    scheduler.addTask(_loopTask);
    _loopTask.setCallback(std::bind(&Controller::loop, this));
    _loopTask.setIterations(TASK_FOREVER);
    _loopTask.enable();

    this->updateSettings();
    this->subscribeTopics();
}

void Controller::updateSettings()
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (_upProvider) {
        _upProvider->deinit();
        _upProvider = nullptr;
    }

    auto const& config = Configuration.get();
    if (!config.Battery.Enabled) { return; }

    switch (config.Battery.Provider) {
        case 0:
            _upProvider = std::make_unique<Pylontech::Provider>();
            break;
        case 1:
            _upProvider = std::make_unique<JkBms::Provider>();
            break;
        case 2:
            _upProvider = std::make_unique<Mqtt::Provider>();
            break;
        case 3:
            _upProvider = std::make_unique<VictronSmartShunt::Provider>();
            break;
        case 4:
            _upProvider = std::make_unique<Pytes::Provider>();
            break;
        case 5:
            _upProvider = std::make_unique<SBS::Provider>();
            break;
        case 6:
            _upProvider = std::make_unique<JbdBms::Provider>();
            break;
        case 7:
            switch (config.Battery.Zendure.ConnectionType) {
                case BatteryZendureConfig::ConnectionType_t::LocalMqtt:
                    _upProvider = std::make_unique<Zendure::LocalMqttProvider>();
                    break;
                case BatteryZendureConfig::ConnectionType_t::ZendureMqtt:
                    _upProvider = std::make_unique<Zendure::ZendureMqttProvider>();
                    break;
                default:
                    DTU_LOGE("Unknown Zendure connection type: %d", config.Battery.Zendure.ConnectionType);
                    return;
            }
            break;
        default:
            DTU_LOGE("Unknown provider: %d", config.Battery.Provider);
            return;
    }

    if (!_upProvider->init()) { _upProvider = nullptr; }
}

void Controller::publishChargeCurrentLimit()
{
    if (!MqttSettings.getConnected()) {
        _oPublishedLimit = std::nullopt; // publish again after reconnecting
        return;
    }

    if ((millis() - _lastLimitCheck) < 1000) { return; }
    _lastLimitCheck = millis();

    // -1 means that no limit is in effect
    float limit = getChargeCurrentLimit();
    if (limit == FLT_MAX) { limit = -1; }

    // publish changes right away, otherwise once per publish interval
    auto const interval = Configuration.get().Mqtt.PublishInterval * 1000;
    if (_oPublishedLimit == limit && (millis() - _lastLimitPublish) < interval) { return; }

    MqttSettings.publish("battery/status/charge_current_limit", String(limit));
    _oPublishedLimit = limit;
    _lastLimitPublish = millis();
}

void Controller::loop()
{
    // must run without holding _mutex, as determining the limit locks it
    publishChargeCurrentLimit();

    std::lock_guard<std::mutex> lock(_mutex);

    if (!_upProvider) { return; }

    _upProvider->loop();

    _upProvider->getStats()->mqttLoop();

    auto spHassIntegration = _upProvider->getHassIntegration();
    if (spHassIntegration) { spHassIntegration->hassLoop(); }
}

float Controller::getDischargeCurrentLimit()
{
    auto const& config = Configuration.get();

    if (!config.Battery.EnableDischargeCurrentLimit) { return FLT_MAX; }

    /**
     * we are looking at two limits: (1) the static discharge current limit
     * setup by the user as part of the configuration, which is effective below
     * a (SoC or voltage) threshold, and (2) the dynamic discharge current
     * limit reported by the BMS.
     *
     * for both types of limits, we will determine its value, then test a bunch
     * of excuses why the limit might not be applicable.
     *
     * the smaller limit will be enforced, i.e., returned here.
     */
    auto spStats = getStats();

    auto getConfiguredLimit = [&config,&spStats]() -> float {
        auto configuredLimit = config.Battery.DischargeCurrentLimit;
        if (configuredLimit <= 0.0f) { return FLT_MAX; } // invalid setting

        bool useSoC = spStats->getSoCAgeSeconds() <= 60 && !config.PowerLimiter.IgnoreSoc;

        if (useSoC) {
            auto threshold = config.Battery.DischargeCurrentLimitBelowSoc;
            if (spStats->getSoC() >= threshold) { return FLT_MAX; }

            return configuredLimit;
        }

        bool voltageValid = spStats->getVoltageAgeSeconds() <= 60;
        if (voltageValid) {
            auto threshold = config.Battery.DischargeCurrentLimitBelowVoltage;
            if (spStats->getVoltage() >= threshold) { return FLT_MAX; }
        }

        return configuredLimit;
    };

    auto getBatteryLimit = [&config,&spStats]() -> float {
        if (!config.Battery.UseBatteryReportedDischargeCurrentLimit) { return FLT_MAX; }

        if (spStats->getDischargeCurrentLimitAgeSeconds() > 60) { return FLT_MAX; } // unusable

        return spStats->getDischargeCurrentLimit();
    };

    return std::min(getConfiguredLimit(), getBatteryLimit());
}

float Controller::getChargeCurrentLimit() const
{
    auto const& config = Configuration.get();

    // an override applies even if the configured limit is disabled
    float const mqttLimit = _chargeCurrentLimitOverride.load();

    if (!config.Battery.EnableChargeCurrentLimit) { return mqttLimit; }

    /**
     * we are looking at three limits: (1) the static max charge current limit
     * setup by the user as part of the configuration, which is effective below
     * a (SoC or voltage) threshold, (2) the dynamic charge current
     * limit reported by the BMS and (3) the static min charge current limit, setup by
     * the user which defines the lowest possible charge current limit.
     * for the first both types of limits, we will determine its value, then test a bunch
     * of excuses why the limit might not be applicable.
     *
     * the smaller limit will be enforced.
     * If the resulting limit is smaller than (3), (3) will be used instead
     *
     * an MQTT override replaces (1), including its SoC or voltage threshold,
     * while (2), subject to (3), remains the upper bound.
     */
    auto spStats = getStats();

    auto getConfiguredMinLimit = [&config]() -> float {
        if (!config.Battery.UseBatteryReportedChargeCurrentLimit) { return 0.0f; }

        auto configuredMinLimit = config.Battery.MinChargeCurrentLimit;
        if (configuredMinLimit < 0.0f) { return 0.0f; } // invalid setting

        return configuredMinLimit;
    };

    auto getConfiguredMaxLimit = [&config,&spStats]() -> float {
        auto configuredMaxLimit = config.Battery.MaxChargeCurrentLimit;
        if (configuredMaxLimit <= 0.0f) { return FLT_MAX; } // invalid setting

        bool useSoC = spStats->getSoCAgeSeconds() <= 60 && !config.PowerLimiter.IgnoreSoc;
        if (useSoC) {
            auto threshold = config.Battery.ChargeCurrentLimitBelowSoc;
            if (spStats->getSoC() >= threshold) { return FLT_MAX; }

            return configuredMaxLimit;
        }

        bool voltageValid = spStats->getVoltageAgeSeconds() <= 60;
        if (voltageValid) {
            auto threshold = config.Battery.ChargeCurrentLimitBelowVoltage;
            if (spStats->getVoltage() >= threshold) { return FLT_MAX; }

            return configuredMaxLimit;
        }
        return configuredMaxLimit;
    };

    auto getBatteryLimit = [&config,&spStats]() -> float {
        if (!config.Battery.UseBatteryReportedChargeCurrentLimit) { return FLT_MAX; }

        if (spStats->getChargeCurrentLimitAgeSeconds() > 60) { return FLT_MAX; } // unusable

        return spStats->getChargeCurrentLimit();
    };

    if (mqttLimit != FLT_MAX) {
        return std::min(mqttLimit, std::max(getBatteryLimit(), getConfiguredMinLimit()));
    }

    auto maxChargeLimit = std::min(getConfiguredMaxLimit(), getBatteryLimit());
    return std::max(maxChargeLimit, getConfiguredMinLimit());
}
} // namespace Batteries
