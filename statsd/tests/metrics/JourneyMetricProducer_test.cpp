// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "src/metrics/JourneyMetricProducer.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "metrics_test_helper.h"
#include "tests/statsd_test_util.h"

using namespace testing;
using android::sp;
using std::shared_ptr;
using std::unordered_map;
using std::vector;

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

namespace {
const ConfigKey kConfigKey(0, 12345);
const uint64_t protoHash = 0x1234567890;

const int kStartIndex = 0;
const int kEndIndex = 1;
const int kInterIndex = 2;

const int kStartAtomId = 100;
const int kEndAtomId = 101;
const int kInterAtomId = 102;

LogEvent makeSimpleLogEvent(int atomId, int64_t timestampNs, int value1) {
    LogEvent event(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event, atomId, timestampNs, value1, 0);
    return event;
}

LogEvent makeTwoValueLogEvent(int atomId, int64_t timestampNs, int value1, int value2) {
    LogEvent event(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event, atomId, timestampNs, value1, value2);
    return event;
}
}  // anonymous namespace

TEST(JourneyMetricProducerTest, TestBasicLifecycle) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    // Maps each matcher index to the matcher fields that extract the Join Key.
    // The extracted join key connects matching Start, End, and Intermediary events
    // together into the same logical Critical User Journey (CUJ) session context.
    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};
    std::unordered_map<int, Metric2Condition> eventLinkMappings;
    eventLinkMappings[kEndIndex] = {.conditionId = 0,
                                    .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                    .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};
    eventLinkMappings[kInterIndex] = {.conditionId = 0,
                                      .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                      .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex}, startJoinKeyFields,
                                   eventLinkMappings, wizard, protoHash, startTimeNs, provider);

    LogEvent startEvent = makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555);
    // Matching the configured kStartIndex initiates an active CUJ.
    producer.onMatchedLogEvent(kStartIndex, startEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 0u);

    LogEvent interEvent = makeSimpleLogEvent(kInterAtomId, startTimeNs + 20, 555);
    // Matching kInterIndex appends details to the ongoing CUJ session.
    producer.onMatchedLogEvent(kInterIndex, interEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    auto activeIt = producer.mActiveCujs.begin();
    EXPECT_EQ(activeIt->second.intermediaryEvents.size(), 1u);

    LogEvent endEvent = makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555);
    // Matching the configured kEndIndex completes the active CUJ workflow.
    producer.onMatchedLogEvent(kEndIndex, endEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.front().intermediaryEvents.size(), 1u);
}

TEST(JourneyMetricProducerTest, TestNoJoinKeyEvents) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    const std::unordered_map<int, Metric2Condition> noEventLinkMappings = {};
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex}, startJoinKeyFields,
                                   noEventLinkMappings, wizard, protoHash, startTimeNs, provider);

    // Initiate two concurrent active journey sessions with different join keys (111 and 222).
    // This sets up the scenario to verify that subsequent events without join keys
    // are correctly distributed or completed for all active journeys.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 111));
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 12, 222));

    EXPECT_EQ(producer.mActiveCujs.size(), 2u);

    // Send an intermediary event (index kInterIndex) that lacks a join key mapping.
    // This matches all active journeys, registering into every active CUJ's history.
    producer.onMatchedLogEvent(kInterIndex,
                               makeSimpleLogEvent(kInterAtomId, startTimeNs + 20, 999));

    for (const auto& [_, cuj] : producer.mActiveCujs) {
        EXPECT_EQ(cuj.intermediaryEvents.size(), 1u);
    }

    // Send end event (kEndIndex) with NO join key.
    // This should complete and erase ALL active CUJs.
    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 999));

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 2u);
    for (const auto& completed : producer.mCompletedCujs) {
        EXPECT_EQ(completed.intermediaryEvents.size(), 1u);
    }
}

TEST(JourneyMetricProducerTest, TestTimeout) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);
    metric.set_time_out_ms(5);  // 5ms

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    const std::unordered_map<int, Metric2Condition> noEventLinkMappings = {};
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{}, startJoinKeyFields,
                                   noEventLinkMappings, wizard, protoHash, startTimeNs, provider);

    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 111));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 15, 222));
    EXPECT_EQ(producer.mActiveCujs.size(), 2u);

    // This event arrives at T = +10,000,000 ns (10ms).
    // Since 10ms exceeds the 5ms (5,000,000 ns) timeoutNs timeout relative to the start events
    // at 10ns and 15ns, the previously active journeys (111 and 222) are flushed.
    // Only the newly created journey (333) will remain active.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10000000, 333));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    // TODO(b/512543770): Add e2e test once dump report is implemented, avoid using FRIEND_TEST
    EXPECT_EQ(producer.mCompletedCujs.size(), 2u);
}

TEST(JourneyMetricProducerTest, TestAttributionJoinKey) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    // Maps start event and end event to their respective attribution FIRST uid matchers.
    std::vector<Matcher> startJoinKeyFields = {getFirstUidMatcher(kStartAtomId)};
    std::unordered_map<int, Metric2Condition> eventLinkMappings;
    eventLinkMappings[kEndIndex] = {.conditionId = 0,
                                    .metricFields = {getFirstUidMatcher(kEndAtomId)},
                                    .conditionFields = {getFirstUidMatcher(kStartAtomId)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{}, startJoinKeyFields,
                                   eventLinkMappings, wizard, protoHash, startTimeNs, provider);

    // Trigger start event using a log event with an attribution chain.
    // The first node in the attribution chain has UID = 555.
    std::shared_ptr<LogEvent> startEvent = makeAttributionLogEvent(
            kStartAtomId, startTimeNs + 10, {555, 666}, {"app1", "app2"}, 0, 0);
    producer.onMatchedLogEvent(kStartIndex, *startEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 0u);

    // Trigger end event with a matching attribution chain (first node UID = 555).
    std::shared_ptr<LogEvent> endEvent = makeAttributionLogEvent(
            kEndAtomId, startTimeNs + 30, {555, 777}, {"app1", "app3"}, 0, 0);
    producer.onMatchedLogEvent(kEndIndex, *endEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 1u);
}

TEST(JourneyMetricProducerTest, TestPartialJoinKey) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    // Helper matcher that extracts the tag of the first AttributionNode in an attribution chain.
    // pos[] = {1, 1, 2} maps directly to:
    // Atom {
    //   repeated AttributionNode attribution_node = 1;  // pos[0] = 1
    // }
    // AttributionNode {
    //   optional int32 uid = 1;
    //   optional string tag = 2;                        // pos[2] = 2
    //                                                   // (inside first element pos[1] = 1)
    // }
    auto getFirstTagMatcher = [](int32_t atomId) {
        int32_t pos[] = {1, 1, 2};
        return Matcher(Field(atomId, pos, 2), 0xff7f7f7f);
    };

    // Start event has both UID and tag from the first attribution node as join key.
    // End event has only the tag from the first attribution node as join key.
    std::vector<Matcher> startJoinKeyFields = {getFirstUidMatcher(kStartAtomId),
                                               getFirstTagMatcher(kStartAtomId)};
    std::unordered_map<int, Metric2Condition> eventLinkMappings;
    eventLinkMappings[kEndIndex] = {.conditionId = 0,
                                    .metricFields = {getFirstTagMatcher(kEndAtomId)},
                                    .conditionFields = {getFirstTagMatcher(kStartAtomId)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{}, startJoinKeyFields,
                                   eventLinkMappings, wizard, protoHash, startTimeNs, provider);

    // Start CUJ: first attribution node has UID=555, tag="app1"
    std::shared_ptr<LogEvent> startEvent = makeAttributionLogEvent(
            kStartAtomId, startTimeNs + 10, {555, 666}, {"app1", "app2"}, 0, 0);
    producer.onMatchedLogEvent(kStartIndex, *startEvent);
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    // Send end event: first attribution node has UID=999 (ignored), tag="app1" (matched)
    std::shared_ptr<LogEvent> endEvent = makeAttributionLogEvent(
            kEndAtomId, startTimeNs + 20, {999, 777}, {"app1", "app3"}, 0, 0);
    producer.onMatchedLogEvent(kEndIndex, *endEvent);

    // Verify that they MATCHED successfully.
    // Active CUJs should be 0, and completed should be 1.
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 1u);
}

TEST(JourneyMetricProducerTest, TestGuardrailEnforcement) {
    StatsdStats::getInstance().reset();
    StatsdStats::getInstance().noteConfigReceived(kConfigKey, 1, 0, 0, 0, {}, {});
    int64_t startTimeNs = 10000000000;

    JourneyMetric metric;
    metric.set_id(999);
    metric.set_max_active_journeys(800);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    const std::unordered_map<int, Metric2Condition> noEventLinkMappings = {};
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{}, startJoinKeyFields,
                                   noEventLinkMappings, wizard, protoHash, startTimeNs, provider);

    // Fire 800 distinct Start events (values 1 to 800). All should be successfully registered.
    for (int i = 1; i <= 800; i++) {
        LogEvent startEvent = makeSimpleLogEvent(kStartAtomId, startTimeNs + i, i);
        producer.onMatchedLogEvent(kStartIndex, startEvent);
    }

    EXPECT_EQ(producer.mActiveCujs.size(), 800u);
    EXPECT_FALSE(producer.mHasHitGuardrail);
    EXPECT_FALSE(StatsdStats::getInstance().hasHitDimensionGuardrail(999));

    // Fire the 801-st Start event. This should hit the guardrail limit and get skipped/dropped!
    LogEvent limitEvent = makeSimpleLogEvent(kStartAtomId, startTimeNs + 801, 801);
    producer.onMatchedLogEvent(kStartIndex, limitEvent);

    // Verify it was dropped and guardrail flags/telemetry counters are flagged true!
    EXPECT_EQ(producer.mActiveCujs.size(), 800u);
    EXPECT_TRUE(producer.mHasHitGuardrail);
    EXPECT_TRUE(StatsdStats::getInstance().hasHitDimensionGuardrail(999));

    // Verify soft limit (kDimensionKeySizeSoftLimit) telemetry is updated as well!
    StatsdStatsReport report = getStatsdStatsReport(false);
    bool foundMetricStats = false;
    for (const auto& configReport : report.config_stats()) {
        if (configReport.id() == kConfigKey.GetId()) {
            for (const auto& metricStats : configReport.metric_stats()) {
                if (metricStats.id() == 999) {
                    EXPECT_EQ(metricStats.max_tuple_counts(), 801);
                    foundMetricStats = true;
                    break;
                }
            }
        }
    }
    EXPECT_TRUE(foundMetricStats);
}

TEST(JourneyMetricProducerTest, TestConfigUpdate) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    int64_t startMatcherId = 10;
    int64_t endMatcherId = 11;
    metric.mutable_start()->set_matcher_id(startMatcherId);
    metric.mutable_end()->set_matcher_id(endMatcherId);

    // Maps each matcher index to the matcher fields that extract the Join Key.
    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};
    std::unordered_map<int, Metric2Condition> eventLinkMappings;
    eventLinkMappings[kEndIndex] = {.conditionId = 0,
                                    .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                    .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    // Initialize with mStartIndex = 0, mEndIndex = 1
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{}, startJoinKeyFields,
                                   eventLinkMappings, wizard, protoHash, startTimeNs, provider);

    LogEvent startEvent = makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555);
    // Matching index 0 initiates active CUJ
    producer.onMatchedLogEvent(0, startEvent);
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 0u);

    // Simulate config update where Start shifts to index 2 and End shifts to index 3
    StatsdConfig newConfig;
    *newConfig.add_journey_metric() = metric;

    std::unordered_map<int64_t, int> newAtomMatchingTrackerMap = {{startMatcherId, 2},
                                                                  {endMatcherId, 3}};
    std::unordered_map<int, std::vector<int>> trackerToMetricMap;

    // Call onConfigUpdatedLocked directly
    std::vector<sp<AtomMatchingTracker>> allAtomMatchingTrackers;
    std::unordered_map<int64_t, int> oldAtomMatchingTrackerMap;
    sp<EventMatcherWizard> matcherWizard;
    std::vector<sp<ConditionTracker>> allConditionTrackers;
    std::unordered_map<int64_t, int> conditionTrackerMap;
    sp<ConditionWizard> condWizard;
    std::unordered_map<int64_t, int> metricToActivationMap;
    std::unordered_map<int64_t, ConditionProtoAndTracker> allConditionsMap;
    std::unordered_map<int, std::vector<int>> conditionToMetricMap;
    std::unordered_map<int, std::vector<int>> activationAtomTrackerToMetricMap;
    std::unordered_map<int, std::vector<int>> deactivationAtomTrackerToMetricMap;
    std::vector<int> metricsWithActivation;

    producer.onConfigUpdatedLocked(newConfig, /*configIndex=*/0, /*metricIndex=*/0,
                                   allAtomMatchingTrackers, oldAtomMatchingTrackerMap,
                                   newAtomMatchingTrackerMap, matcherWizard, allConditionTrackers,
                                   conditionTrackerMap, condWizard, metricToActivationMap,
                                   allConditionsMap, trackerToMetricMap, conditionToMetricMap,
                                   activationAtomTrackerToMetricMap,
                                   deactivationAtomTrackerToMetricMap, metricsWithActivation);

    // Verify indices are updated inside producer
    EXPECT_EQ(producer.mStartIndex, 2);
    EXPECT_EQ(producer.mEndIndex, 3);

    // Verify active CUJ was PRESERVED
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    // Matching the old index 0 should now do NOTHING (since indices updated to 2 and 3)
    LogEvent stopEventOldIndex = makeTwoValueLogEvent(kEndAtomId, startTimeNs + 20, 999, 555);
    producer.onMatchedLogEvent(1, stopEventOldIndex);
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 0u);

    // Matching the NEW index 3 should successfully complete the preserved CUJ!
    LogEvent stopEventNewIndex = makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555);
    producer.onMatchedLogEvent(3, stopEventNewIndex);
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 1u);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
