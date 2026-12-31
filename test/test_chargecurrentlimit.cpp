// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tests for the battery charge current limit and its MQTT override.
// Run with: make test_chargecurrentlimit
//
#undef NDEBUG
#include <cassert>
#include <cfloat>
#include <iostream>
#include <string>

#include "../include/battery/ChargeCurrentLimit.h"

namespace CCL = Batteries::ChargeCurrentLimit;
using Type = CCL::OverrideCommand::Type;

static CCL::OverrideCommand parse(std::string const& payload)
{
    return CCL::parseOverrideCommand(
            reinterpret_cast<uint8_t const*>(payload.data()), payload.size());
}

// limit as determined by the controller. configuredMax stands for the result
// of the SoC/voltage threshold evaluation.
struct Setup {
    bool enabled = true;
    float configuredMax = 50;
    bool useReported = true;
    uint32_t age = 0;
    float reported = 40;
    float configuredMin = 5;

    float limit(float mqttLimit = FLT_MAX) const
    {
        return CCL::select(enabled, mqttLimit,
                [this]() { return configuredMax; },
                [this]() { return CCL::batteryLimit(useReported, age, reported); },
                [this]() { return CCL::minLimit(useReported, configuredMin); });
    }
};

void testValidPayloads()
{
    std::cout << "Testing: valid payloads set the override" << std::endl;

    struct { char const* payload; float amps; } const cases[] = {
        { "0", 0 }, { "25", 25 }, { "12.5", 12.5f }, { "+7", 7 },
        { "1e1", 10 }, { " 8", 8 }, // leading whitespace is accepted by std::stof
    };

    for (auto const& c : cases) {
        auto command = parse(c.payload);
        assert(command.type == Type::Set);
        assert(command.amps == c.amps);
    }

    std::cout << "  PASSED" << std::endl;
}

void testResetPayloads()
{
    std::cout << "Testing: empty payload and \"reset\" clear the override" << std::endl;

    assert(parse("").type == Type::Reset);
    assert(CCL::parseOverrideCommand(nullptr, 0).type == Type::Reset);
    assert(parse("reset").type == Type::Reset);
    assert(parse("reset").amps == FLT_MAX);

    std::cout << "  PASSED" << std::endl;
}

void testInvalidPayloads()
{
    std::cout << "Testing: invalid payloads are ignored" << std::endl;

    for (char const* payload : { "abc", "-1", "-0.1", "nan", "inf", "-inf",
            "infinity", "1e100", "10\n", "10 ", "10A", "1,5", " ", "RESET",
            "reset\n" }) {
        auto command = parse(payload);
        assert(command.type == Type::Invalid);
        assert(command.value == payload);
    }

    std::cout << "  PASSED" << std::endl;
}

void testPayloadLength()
{
    std::cout << "Testing: payload is not read beyond its length" << std::endl;

    auto command = CCL::parseOverrideCommand(reinterpret_cast<uint8_t const*>("123"), 2);
    assert(command.type == Type::Set);
    assert(command.amps == 12);

    std::cout << "  PASSED" << std::endl;
}

void testDefaultLimit()
{
    std::cout << "Testing: without override the original selection applies" << std::endl;

    Setup s;
    assert(s.limit() == 40);       // reported limit is smaller
    s.configuredMax = 30;
    assert(s.limit() == 30);       // configured limit is smaller
    s.reported = 2;
    assert(s.limit() == 5);        // floor
    s.configuredMax = FLT_MAX;
    s.reported = 40;
    assert(s.limit() == 40);

    std::cout << "  PASSED" << std::endl;
}

void testOverride()
{
    std::cout << "Testing: override replaces the configured maximum" << std::endl;

    Setup s;
    s.configuredMax = 10;
    assert(s.limit(30) == 30);     // may exceed the configured maximum
    assert(s.limit(60) == 40);     // reported limit is the upper bound
    assert(s.limit(0) == 0);       // may be lower than the floor
    s.reported = 2;
    assert(s.limit(30) == 5);      // floor raises the upper bound
    assert(s.limit(3) == 3);

    std::cout << "  PASSED" << std::endl;
}

void testWithoutReportedLimit()
{
    std::cout << "Testing: unused or outdated battery-reported limit" << std::endl;

    Setup s;
    s.reported = 2;
    s.useReported = false;
    assert(s.limit() == 50);       // neither reported limit nor floor
    assert(s.limit(60) == 60);

    s.useReported = true;
    s.age = 60;
    assert(s.limit(60) == 5);      // still recent enough
    s.age = 61;
    assert(s.limit() == 50);
    assert(s.limit(60) == 60);

    s.configuredMax = FLT_MAX;
    assert(s.limit() == FLT_MAX);

    std::cout << "  PASSED" << std::endl;
}

void testInvalidMinLimit()
{
    std::cout << "Testing: negative floor is treated as zero" << std::endl;

    assert(CCL::minLimit(true, -3) == 0);
    assert(CCL::minLimit(true, 3) == 3);
    assert(CCL::minLimit(false, 3) == 0);

    std::cout << "  PASSED" << std::endl;
}

void testDisabledLimit()
{
    std::cout << "Testing: disabled limit yields override or unlimited" << std::endl;

    auto unexpected = []() -> float { assert(false); return 0; };

    assert(CCL::select(false, FLT_MAX, unexpected, unexpected, unexpected) == FLT_MAX);
    assert(CCL::select(false, 100.0f, unexpected, unexpected, unexpected) == 100);
    assert(CCL::select(false, 0.0f, unexpected, unexpected, unexpected) == 0);

    std::cout << "  PASSED" << std::endl;
}

void testStatusValue()
{
    std::cout << "Testing: status value, -1 if unlimited" << std::endl;

    CCL::StatusPublisher publisher;
    assert(publisher.update(FLT_MAX, 1000, 5000) == -1.0f);
    assert(publisher.update(0, 2000, 5000) == 0.0f);
    assert(publisher.update(12.5f, 3000, 5000) == 12.5f);

    std::cout << "  PASSED" << std::endl;
}

void testPublishDecision()
{
    std::cout << "Testing: publish on change, per interval and after reconnect" << std::endl;

    CCL::StatusPublisher publisher;
    assert(publisher.update(10, 1000, 5000));   // first value
    assert(!publisher.update(10, 2000, 5000));  // unchanged
    assert(!publisher.update(10, 5999, 5000));
    assert(publisher.update(10, 6000, 5000));   // interval elapsed
    assert(publisher.update(20, 7000, 5000));   // changed
    assert(!publisher.update(20, 11999, 5000)); // interval restarts
    publisher.reset();
    assert(publisher.update(20, 12000, 5000));  // republished
    assert(publisher.update(FLT_MAX, 13000, 5000));
    assert(!publisher.update(FLT_MAX, 14000, 5000));

    std::cout << "  PASSED" << std::endl;
}

void testCheckInterval()
{
    std::cout << "Testing: limit is checked once per second, millis() may wrap" << std::endl;

    CCL::StatusPublisher publisher;
    assert(publisher.isCheckDue(1000));
    assert(!publisher.isCheckDue(1999));
    assert(publisher.isCheckDue(2000));
    assert(publisher.isCheckDue(UINT32_MAX - 100));
    assert(!publisher.isCheckDue(500));
    assert(publisher.isCheckDue(900));

    assert(publisher.update(10, UINT32_MAX - 100, 5000));
    assert(!publisher.update(10, 4898, 5000));
    assert(publisher.update(10, 4899, 5000));

    std::cout << "  PASSED" << std::endl;
}

int main()
{
    std::cout << "=== Charge current limit tests ===" << std::endl;

    testValidPayloads();
    testResetPayloads();
    testInvalidPayloads();
    testPayloadLength();

    testDefaultLimit();
    testOverride();
    testWithoutReportedLimit();
    testInvalidMinLimit();
    testDisabledLimit();

    testStatusValue();
    testPublishDecision();
    testCheckInterval();

    std::cout << "All tests passed." << std::endl;
    return 0;
}
