/*
 * Copyright (C) 2024 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "benchmark/benchmark.h"
#include "src/matchers/SimpleAtomMatchingTracker.h"
#include "tests/statsd_test_util.h"

using namespace std;
namespace android {
namespace os {
namespace statsd {

static void BM_OnLogEvent(benchmark::State& state) {
    StatsdConfig config;
    auto wakelockAcquireMatcher = CreateAcquireWakelockAtomMatcher();
    *config.add_atom_matcher() = wakelockAcquireMatcher;

    *config.add_event_metric() =
            createEventMetric("Event", wakelockAcquireMatcher.id(), /* condition */ nullopt);

    for (int atomId = 1000; atomId < 2000; atomId++) {
        auto matcher = CreateSimpleAtomMatcher("name" + to_string(atomId), atomId);
        *config.add_atom_matcher() = CreateSimpleAtomMatcher("name" + to_string(atomId), atomId);
        *config.add_event_metric() = createEventMetric("Event" + to_string(atomId), matcher.id(),
                                                       /* condition */ nullopt);
    }

    ConfigKey cfgKey;
    std::vector<std::unique_ptr<LogEvent>> events;
    vector<int> attributionUids = {111};
    vector<string> attributionTags = {"App1"};
    for (int i = 1; i <= 10; i++) {
        events.push_back(CreateAcquireWakelockEvent(2 + i, attributionUids, attributionTags,
                                                    "wl" + to_string(i)));
    }

    sp<StatsLogProcessor> processor = CreateStatsLogProcessor(1, 1, config, cfgKey);

    for (auto _ : state) {
        for (const auto& event : events) {
            processor->OnLogEvent(event.get());
        }
    }
}
BENCHMARK(BM_OnLogEvent);

static void BM_EventMatcherWizard(benchmark::State& state) {
    sp<UidMap> uidMap = new UidMap();
    std::vector<AtomMatcher> matchers;
    std::vector<sp<AtomMatchingTracker>> eventTrackers;

    const int pullAtomId = 1000;  // last one in the eventTrackers array
    // config will contain 1000 distinct matchers where is only one matcher for pullAtomId
    for (int atomId = 1; atomId <= pullAtomId; atomId++) {
        auto matcher = CreateSimpleAtomMatcher("matcher" + to_string(atomId), atomId);
        FieldValueMatcher* rootFvm =
                matcher.mutable_simple_atom_matcher()->add_field_value_matcher();
        rootFvm->set_field(2);
        rootFvm->set_eq_int(20000);

        matchers.push_back(matcher);
        SimpleAtomMatcher* simpleMatcher = matcher.mutable_simple_atom_matcher();
        eventTrackers.push_back(
                new SimpleAtomMatchingTracker(matcher.id(), atomId, *simpleMatcher, uidMap));
    }

    const int whatMatcherIndex = eventTrackers.size() - 1;

    sp<EventMatcherWizard> eventMatcherWizard = new EventMatcherWizard(eventTrackers);

    shared_ptr<LogEvent> event =
            makeUidLogEvent(pullAtomId, 2 * 60 * NS_PER_SEC, 10000, 20000, 30000);

    // mimic pulled metrics onDataPulled() flow
    for (auto _ : state) {
        for (int i = 0; i < 1000; i++) {
            benchmark::DoNotOptimize(eventMatcherWizard->matchLogEvent(*event, whatMatcherIndex));
        }
    }
}
BENCHMARK(BM_EventMatcherWizard);

static void BM_OnLogEventWithStates(benchmark::State& state) {
    const int numStates = state.range(0);
    StatsdConfig config;
    auto wakelockAcquireMatcher = CreateAcquireWakelockAtomMatcher();
    *config.add_atom_matcher() = wakelockAcquireMatcher;

    // Create a metric with multiple states
    auto metric = config.add_event_metric();
    metric->set_id(12345);
    metric->set_what(wakelockAcquireMatcher.id());

    for (int i = 0; i < numStates; ++i) {
        int32_t stateAtomId = 10000 + i;
        auto state_proto = config.add_state();
        state_proto->set_id(20000 + i);
        state_proto->set_atom_id(stateAtomId);

        auto link = metric->add_state_link();
        link->set_state_atom_id(stateAtomId);
        // Link on uid (field 1)
        link->mutable_fields_in_what()->set_field(wakelockAcquireMatcher.id());
        link->mutable_fields_in_what()->add_child()->set_field(1);
        link->mutable_fields_in_state()->set_field(stateAtomId);
        link->mutable_fields_in_state()->add_child()->set_field(1);
    }

    ConfigKey cfgKey;
    sp<StatsLogProcessor> processor = CreateStatsLogProcessor(1, 1, config, cfgKey);

    // Initialize states
    for (int i = 0; i < numStates; ++i) {
        int32_t stateAtomId = 10000 + i;
        auto stateEvent = makeUidLogEvent(stateAtomId, 2, 111 /*uid*/, i /*state*/, 0);
        processor->OnLogEvent(stateEvent.get());
    }

    vector<int> attributionUids = {111};
    vector<string> attributionTags = {"App1"};
    auto event = CreateAcquireWakelockEvent(100, attributionUids, attributionTags, "wl");

    for (auto _ : state) {
        processor->OnLogEvent(event.get());
    }
}
BENCHMARK(BM_OnLogEventWithStates)->Arg(0)->Arg(1)->Arg(3)->Arg(5)->Arg(10);

}  // namespace statsd
}  // namespace os
}  // namespace android
