#include "../../apps/worldloom-host/host_app.hpp"

#include <worldloom/core/json.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/qa/chaos_fault_injection.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <string>

using namespace worldloom::apps;
using namespace worldloom::core;
using namespace worldloom::external;
using namespace worldloom::kernel;
using namespace worldloom::qa;

namespace {

void TestChaosInjection() {
    ChaosTestHarnessRunner<16> chaos;
    ChaosFaultProfilePOD net_drop{};
    net_drop.fault_type = ChaosFaultType::FAULT_NET_PACKET_DROP;
    net_drop.trigger_start_tick = 1;
    net_drop.duration_ticks = 20;
    net_drop.probability_rate = 0.5f;
    assert(chaos.AddFaultProfile(net_drop));
    std::mt19937 rng(20261209u);
    int dropped = 0;
    for (u32 t = 1; t <= 20; ++t) {
        float jitter = 0.0f;
        if (!chaos.InterceptOutboundPacket(t, t, rng, jitter)) ++dropped;
    }
    assert(dropped > 0 && chaos.GetReport().injected_fault_count == static_cast<u32>(dropped));
}

} // namespace

int main() {
    TestChaosInjection();
    std::cout << "test_chaos_injection passed\n";
    return 0;
}
