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

StatsLogReport onDumpReport(JourneyMetricProducer& producer, int64_t dumpTimeNs) {
    ProtoOutputStream output;
    std::set<int32_t> usedUids;
    std::set<std::string> str_set;
    producer.onDumpReport(dumpTimeNs, 0 /*wallClockNs*/, true /*include current partial bucket*/,
                          true /*erase data*/, FAST, &str_set, usedUids, &output);
    return outputStreamToProto(&output);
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

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {.role = JourneyMetricProducer::EventRole::START};
    journeyEventInfoMap[kEndIndex] = {
            .role = JourneyMetricProducer::EventRole::END,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}}};
    journeyEventInfoMap[kInterIndex] = {
            .role = JourneyMetricProducer::EventRole::INTERMEDIARY,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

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
    EXPECT_EQ(activeIt->second.events.size(), 1u);

    LogEvent endEvent = makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555);
    // Matching the configured kEndIndex completes the active CUJ workflow.
    producer.onMatchedLogEvent(kEndIndex, endEvent);

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    EXPECT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.front().events.size(), 1u);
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
    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kEndIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                             .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    // Initialize with mStartIndex = 0, mEndIndex = 1
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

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

TEST(JourneyMetricProducerTest, TestRequiredEvents) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kRequiredIndex = 3;
    const int kRequiredAtomId = 103;

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};
    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kEndIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                             .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};
    journeyEventInfoMap[kRequiredIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getSimpleMatcher(kRequiredAtomId, 1)},
                             .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{{kRequiredIndex}},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // Case A: Required event does NOT appear.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kEndIndex,
                               makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_MISSING_REQUIRED);
    producer.mCompletedCujs.clear();

    // Case B: Required event appears.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kRequiredIndex,
                               makeSimpleLogEvent(kRequiredAtomId, startTimeNs + 20, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kEndIndex,
                               makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
    producer.mCompletedCujs.clear();

    // Case C: Required event appears but link doesn't match.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kRequiredIndex,
                               makeSimpleLogEvent(kRequiredAtomId, startTimeNs + 20, 666));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 0ULL);

    producer.onMatchedLogEvent(kEndIndex,
                               makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_MISSING_REQUIRED);
}

TEST(JourneyMetricProducerTest, TestExcludedEvents) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kExcludedIndex = 4;
    const int kExcludedAtomId = 104;

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};
    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kEndIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                             .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};
    journeyEventInfoMap[kExcludedIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getSimpleMatcher(kExcludedAtomId, 1)},
                             .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{kExcludedIndex}, startJoinKeyFields, wizard,
                                   protoHash, startTimeNs, provider, journeyEventInfoMap);

    // Case A: Excluded event does NOT appear.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kEndIndex,
                               makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
    producer.mCompletedCujs.clear();

    // Case B: Excluded event appears with matching link -> completed immediately as INVALID.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kExcludedIndex,
                               makeSimpleLogEvent(kExcludedAtomId, startTimeNs + 20, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_CONTAINING_EXCLUDED);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().endTimestampNs, startTimeNs + 20);
    producer.mCompletedCujs.clear();

    // Case C: Excluded event appears but link doesn't match -> remains active and
    // completes successfully.
    producer.onMatchedLogEvent(kStartIndex,
                               makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kExcludedIndex,
                               makeSimpleLogEvent(kExcludedAtomId, startTimeNs + 20, 666));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kEndIndex,
                               makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 999, 555));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
}

TEST(JourneyMetricProducerTest, TestPartialJoinKeyRequiredAndExcluded) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kRequiredIndex = 3;
    const int kRequiredAtomId = 103;
    const int kExcludedIndex = 4;
    const int kExcludedAtomId = 104;

    auto getFirstTagMatcher = [](int32_t atomId) {
        int32_t pos[] = {1, 1, 2};
        return Matcher(Field(atomId, pos, 2), 0xff7f7f7f);
    };

    std::vector<Matcher> startJoinKeyFields = {getFirstUidMatcher(kStartAtomId),
                                               getFirstTagMatcher(kStartAtomId)};
    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kEndIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getFirstTagMatcher(kEndAtomId)},
                             .conditionFields = {getFirstTagMatcher(kStartAtomId)}};
    journeyEventInfoMap[kRequiredIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getFirstTagMatcher(kRequiredAtomId)},
                             .conditionFields = {getFirstTagMatcher(kStartAtomId)}};
    journeyEventInfoMap[kExcludedIndex].link =
            Metric2Condition{.conditionId = 0,
                             .metricFields = {getFirstTagMatcher(kExcludedAtomId)},
                             .conditionFields = {getFirstTagMatcher(kStartAtomId)}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{{kRequiredIndex}},
                                   /*excludedIndices=*/{kExcludedIndex}, startJoinKeyFields, wizard,
                                   protoHash, startTimeNs, provider, journeyEventInfoMap);

    // Case A: Required event matches via partial join key.
    producer.onMatchedLogEvent(kStartIndex, *makeAttributionLogEvent(kStartAtomId, startTimeNs + 10,
                                                                     {555}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(
            kRequiredIndex,
            *makeAttributionLogEvent(kRequiredAtomId, startTimeNs + 20, {999}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 1ULL << 0);

    producer.onMatchedLogEvent(kEndIndex, *makeAttributionLogEvent(kEndAtomId, startTimeNs + 30,
                                                                   {888}, {"app1"}, 0, 0));

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
    producer.mCompletedCujs.clear();

    // Case B: Excluded event matches via partial join key.
    producer.onMatchedLogEvent(kStartIndex, *makeAttributionLogEvent(kStartAtomId, startTimeNs + 10,
                                                                     {555}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(
            kExcludedIndex,
            *makeAttributionLogEvent(kExcludedAtomId, startTimeNs + 20, {999}, {"app1"}, 0, 0));

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_CONTAINING_EXCLUDED);
    producer.mCompletedCujs.clear();

    // Case C: Required event does NOT match via partial join key (different tag).
    producer.onMatchedLogEvent(kStartIndex, *makeAttributionLogEvent(kStartAtomId, startTimeNs + 10,
                                                                     {555}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(
            kRequiredIndex,
            *makeAttributionLogEvent(kRequiredAtomId, startTimeNs + 20, {555}, {"app2"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 0ULL);

    producer.onMatchedLogEvent(kEndIndex, *makeAttributionLogEvent(kEndAtomId, startTimeNs + 30,
                                                                   {888}, {"app1"}, 0, 0));

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_MISSING_REQUIRED);
    producer.mCompletedCujs.clear();

    // Case D: Excluded event does NOT match via partial join key (different tag).
    producer.onMatchedLogEvent(kStartIndex, *makeAttributionLogEvent(kStartAtomId, startTimeNs + 10,
                                                                     {555}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(
            kExcludedIndex,
            *makeAttributionLogEvent(kExcludedAtomId, startTimeNs + 20, {555}, {"app2"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(
            kRequiredIndex,
            *makeAttributionLogEvent(kRequiredAtomId, startTimeNs + 25, {999}, {"app1"}, 0, 0));
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 1ULL << 0);

    producer.onMatchedLogEvent(kEndIndex, *makeAttributionLogEvent(kEndAtomId, startTimeNs + 30,
                                                                   {888}, {"app1"}, 0, 0));

    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
}

TEST(JourneyMetricProducerTest, TestMultipleExcludedEvents) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kExcludedIndex1 = 3;
    const int kExcludedAtomId1 = 105;
    const int kExcludedIndex2 = 4;
    const int kExcludedAtomId2 = 106;

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    // Configure multiple excluded events, no join keys or event links
    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{kExcludedIndex1, kExcludedIndex2},
                                   /*startJoinKeyFields=*/{}, wizard, protoHash, startTimeNs,
                                   provider, /*journeyEventInfoMap=*/{});

    // Case A: No excluded events occur -> SUCCESS
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
    producer.mCompletedCujs.clear();

    // Case B: First excluded event occurs -> INVALID_CONTAINING_EXCLUDED
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kExcludedIndex1,
                               makeSimpleLogEvent(kExcludedAtomId1, startTimeNs + 20, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_CONTAINING_EXCLUDED);
    producer.mCompletedCujs.clear();

    // Case C: Second excluded event occurs -> INVALID_CONTAINING_EXCLUDED
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 1u);

    producer.onMatchedLogEvent(kExcludedIndex2,
                               makeSimpleLogEvent(kExcludedAtomId2, startTimeNs + 20, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_CONTAINING_EXCLUDED);
}

TEST(JourneyMetricProducerTest, TestRequiredGroupsAndLogic) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kRequiredGroup1Index1 = 3;
    const int kRequiredGroup1AtomId1 = 103;
    const int kRequiredGroup1Index2 = 4;
    const int kRequiredGroup1AtomId2 = 104;
    const int kRequiredGroup2Index1 = 5;
    const int kRequiredGroup2AtomId1 = 105;

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    // Configure Group 1: {Event 1 OR Event 2}, Group 2: {Event 3} ->
    // BOTH groups are required (AND)
    // Journey is valid if: (Group 1 satisfied) && (Group 2 satisfied)
    // We map to 0-based group indices in the producer: Group 1 maps to index 0,
    // Group 2 to index 1.
    JourneyMetricProducer producer(
            kConfigKey, metric, kStartIndex, kEndIndex,
            /*intermediaryIndices=*/{},
            /*requiredGroups=*/
            {{kRequiredGroup1Index1, kRequiredGroup1Index2}, {kRequiredGroup2Index1}},
            /*excludedIndices=*/{}, /*startJoinKeyFields=*/{}, wizard, protoHash, startTimeNs,
            provider, /*journeyEventInfoMap=*/{});

    // Case A: Only Group 1 Event 1 occurs -> Group 1 satisfied, Group 2 not ->
    // INVALID_MISSING_REQUIRED
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    producer.onMatchedLogEvent(kRequiredGroup1Index1,
                               makeSimpleLogEvent(kRequiredGroup1AtomId1, startTimeNs + 20, 0));
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 1ULL << 0);

    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_MISSING_REQUIRED);
    producer.mCompletedCujs.clear();

    // Case B: Only Group 2 Event 1 occurs -> Group 1 not satisfied, Group 2 satisfied ->
    // INVALID_MISSING_REQUIRED
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    producer.onMatchedLogEvent(kRequiredGroup2Index1,
                               makeSimpleLogEvent(kRequiredGroup2AtomId1, startTimeNs + 20, 0));
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices, 1ULL << 1);

    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::INVALID_MISSING_REQUIRED);
    producer.mCompletedCujs.clear();

    // Case C: Group 1 Event 1 and Group 2 Event 1 occur -> BOTH groups satisfied -> SUCCESS
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    producer.onMatchedLogEvent(kRequiredGroup1Index1,
                               makeSimpleLogEvent(kRequiredGroup1AtomId1, startTimeNs + 20, 0));
    producer.onMatchedLogEvent(kRequiredGroup2Index1,
                               makeSimpleLogEvent(kRequiredGroup2AtomId1, startTimeNs + 25, 0));
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices,
              (1ULL << 0) | (1ULL << 1));

    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
    producer.mCompletedCujs.clear();

    // Case D: Group 1 Event 2 and Group 2 Event 1 occur -> BOTH groups satisfied -> SUCCESS
    producer.onMatchedLogEvent(kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 0));
    producer.onMatchedLogEvent(kRequiredGroup1Index2,
                               makeSimpleLogEvent(kRequiredGroup1AtomId2, startTimeNs + 20, 0));
    producer.onMatchedLogEvent(kRequiredGroup2Index1,
                               makeSimpleLogEvent(kRequiredGroup2AtomId1, startTimeNs + 25, 0));
    EXPECT_EQ(producer.mActiveCujs.begin()->second.satisfiedGroupIndices,
              (1ULL << 0) | (1ULL << 1));

    producer.onMatchedLogEvent(kEndIndex, makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 0));
    EXPECT_EQ(producer.mActiveCujs.size(), 0u);
    ASSERT_EQ(producer.mCompletedCujs.size(), 1u);
    EXPECT_EQ(producer.mCompletedCujs.begin()->second.back().state,
              JourneyMetricProducer::JourneyState::SUCCESS);
}

TEST(JourneyMetricProducerTest, TestNestedDimensionsJoinKeyReport) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);
    *metric.mutable_start()->mutable_join_key() =
            CreateAttributionUidAndTagDimensions(kStartAtomId, {Position::ALL});

    // Using Position::ALL makes ShouldUseNestedDimensions return true.
    int32_t pos[] = {1, 0, 1};
    Matcher matcher(Field(kStartAtomId, pos, 2), 0xff7f7f7f);
    std::vector<Matcher> startJoinKeyFields = {matcher};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, /*journeyEventInfoMap=*/{});

    EXPECT_TRUE(producer.mShouldUseNestedDimensions);

    std::shared_ptr<LogEvent> startEvent =
            makeAttributionLogEvent(kStartAtomId, startTimeNs + 10, {111}, {"app1"}, 0, 0);
    producer.onMatchedLogEvent(kStartIndex, *startEvent);

    LogEvent endEvent = makeSimpleLogEvent(kEndAtomId, startTimeNs + 30, 222);
    producer.onMatchedLogEvent(kEndIndex, endEvent);

    StatsLogReport report = onDumpReport(producer, startTimeNs + 40);

    ASSERT_EQ(report.journey_metrics().data_size(), 1);
    const auto& data = report.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    EXPECT_EQ(data.journeys(0).state(), Journey_JourneyState_SUCCESS);

    EXPECT_FALSE(report.has_dimensions_path_in_what());
    EXPECT_TRUE(data.has_join_key());
    EXPECT_EQ(data.join_key_leaf_values_size(), 0);
    EXPECT_EQ(data.join_key().field(), kStartAtomId);
}

TEST(JourneyMetricProducerTest, TestByteSize) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {.role = JourneyMetricProducer::EventRole::START,
                                        .outputFilter = JourneyMetricProducer::OutputFilterInfo{}};
    journeyEventInfoMap[kEndIndex] = {
            .role = JourneyMetricProducer::EventRole::END,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = new StrictMock<MockConfigMetadataProvider>();

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // Base metadata overhead from computeOverheadSizeLocked:
    // sizeof(int64_t) for metric_id + sizeof(bool) for is_active.
    size_t overhead = sizeof(int64_t) + sizeof(bool);
    EXPECT_EQ(producer.byteSize(), overhead);

    LogEvent startEvent = makeSimpleLogEvent(kStartAtomId, startTimeNs + 10, 555);
    producer.onMatchedLogEvent(kStartIndex, startEvent);

    // Active in-flight CUJs are not counted in byteSize() (aligned with DurationMetricProducer)
    EXPECT_EQ(producer.byteSize(), overhead);

    LogEvent endEvent = makeTwoValueLogEvent(kEndAtomId, startTimeNs + 30, 0, 555);
    producer.onMatchedLogEvent(kEndIndex, endEvent);

    const auto& [joinKeyComp, cujList] = *producer.mCompletedCujs.begin();
    // Accounts for:
    // 1) V2 metadata overhead (metric_id + is_active = 9 bytes)
    // 2) V2 Join key size (getFieldValuesSizeV2)
    // 3) CompletedCuj struct header (startTimestampNs, endTimestampNs, and state enum = 20 bytes)
    // 4) Two JourneyEventInternal structs (start event + end event, 17 bytes each)
    size_t expectedCompletedSize = overhead + getFieldValuesSizeV2(joinKeyComp.getValues()) +
                                   2 * sizeof(int64_t) + sizeof(int32_t) +
                                   2 * (sizeof(int64_t) + 2 * sizeof(int32_t) + sizeof(bool));
    EXPECT_EQ(producer.byteSize(), expectedCompletedSize);
}

TEST(JourneyMetricProducerTest, TestAggregatedAtomsMultipleOccurrences) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {
            .role = JourneyMetricProducer::EventRole::START,
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kInterIndex] = {
            .role = JourneyMetricProducer::EventRole::INTERMEDIARY,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kEndIndex] = {
            .role = JourneyMetricProducer::EventRole::END,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // Start event at T+10s
    producer.onMatchedLogEvent(
            kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10 * NS_PER_SEC, 555));

    // Intermediary event matching 3 times with the exact same payload at T+12s, T+14s, T+16s
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 12 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 14 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 16 * NS_PER_SEC, 555));

    // End event at T+20s
    producer.onMatchedLogEvent(
            kEndIndex, makeTwoValueLogEvent(kEndAtomId, startTimeNs + 20 * NS_PER_SEC, 999, 555));

    StatsLogReport report = onDumpReport(producer, startTimeNs + 100 * NS_PER_SEC);

    ASSERT_EQ(report.journey_metrics().data_size(), 1);
    const auto& data = report.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);

    // Exactly 3 distinct JourneyEvents: Start, Intermediary (aggregated x3), End
    ASSERT_EQ(journey.journey_events_size(), 3);

    // 1. Start event
    const auto& event0 = journey.journey_events(0);
    EXPECT_EQ(event0.role(), JourneyEvent_EventRole_START);
    ASSERT_TRUE(event0.has_aggregated_atom_info());
    const auto& startAgg = event0.aggregated_atom_info();
    ASSERT_EQ(startAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(startAgg.elapsed_timestamp_nanos(0), startTimeNs + 10 * NS_PER_SEC);
    EXPECT_TRUE(startAgg.has_atom());

    // 2. Intermediary event (aggregated 3 times)
    const auto& event1 = journey.journey_events(1);
    EXPECT_EQ(event1.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event1.has_aggregated_atom_info());
    const auto& interAgg = event1.aggregated_atom_info();
    ASSERT_EQ(interAgg.elapsed_timestamp_nanos_size(), 3);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(0), startTimeNs + 12 * NS_PER_SEC);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(1), startTimeNs + 14 * NS_PER_SEC);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(2), startTimeNs + 16 * NS_PER_SEC);
    EXPECT_TRUE(interAgg.has_atom());

    // 3. End event
    const auto& event2 = journey.journey_events(2);
    EXPECT_EQ(event2.role(), JourneyEvent_EventRole_END);
    ASSERT_TRUE(event2.has_aggregated_atom_info());
    const auto& endAgg = event2.aggregated_atom_info();
    ASSERT_EQ(endAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(endAgg.elapsed_timestamp_nanos(0), startTimeNs + 20 * NS_PER_SEC);
    EXPECT_TRUE(endAgg.has_atom());
}

TEST(JourneyMetricProducerTest, TestAggregatedAtomsLightweightAndDetailed) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {
            .role = JourneyMetricProducer::EventRole::START,
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    // Intermediary: lightweight (includeAtom = false)
    journeyEventInfoMap[kInterIndex] = {
            .role = JourneyMetricProducer::EventRole::INTERMEDIARY,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = false}};
    journeyEventInfoMap[kEndIndex] = {
            .role = JourneyMetricProducer::EventRole::END,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // Start event
    producer.onMatchedLogEvent(
            kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10 * NS_PER_SEC, 555));

    // Lightweight intermediary occurring 2 times
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 15 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 17 * NS_PER_SEC, 555));

    // End event
    producer.onMatchedLogEvent(
            kEndIndex, makeTwoValueLogEvent(kEndAtomId, startTimeNs + 20 * NS_PER_SEC, 999, 555));

    StatsLogReport report = onDumpReport(producer, startTimeNs + 100 * NS_PER_SEC);

    ASSERT_EQ(report.journey_metrics().data_size(), 1);
    const auto& data = report.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);

    ASSERT_EQ(journey.journey_events_size(), 3);

    // Intermediary event: lightweight -> has timestamps but NO atom
    const auto& event1 = journey.journey_events(1);
    EXPECT_EQ(event1.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event1.has_aggregated_atom_info());
    const auto& interAgg = event1.aggregated_atom_info();
    ASSERT_EQ(interAgg.elapsed_timestamp_nanos_size(), 2);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(0), startTimeNs + 15 * NS_PER_SEC);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(1), startTimeNs + 17 * NS_PER_SEC);
    EXPECT_FALSE(interAgg.has_atom());
}

TEST(JourneyMetricProducerTest, TestAggregatedAtomsMemoryFootprint) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {
            .role = JourneyMetricProducer::EventRole::START,
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kInterIndex] = {
            .role = JourneyMetricProducer::EventRole::INTERMEDIARY,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = new StrictMock<MockConfigMetadataProvider>();

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex},
                                   /*requiredGroups=*/{},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // 1. Run and complete a journey with 1 occurrence of the intermediary event.
    producer.onMatchedLogEvent(
            kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 12 * NS_PER_SEC, 555));
    // End event completes the journey into mCompletedCujs so it is counted in byteSize().
    producer.onMatchedLogEvent(kEndIndex,
                               makeSimpleLogEvent(kEndAtomId, startTimeNs + 20 * NS_PER_SEC, 555));
    size_t completedSizeWithOneOccurrence = producer.byteSize();

    producer.clearPastBuckets(startTimeNs + 100 * NS_PER_SEC);

    // 2. Run and complete an identical journey with 2 occurrences of the same intermediary event.
    // Aggregation deduplicates the atom payload and only adds 1 timestamp (sizeof(int64_t)).
    producer.onMatchedLogEvent(
            kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 100 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 112 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(
            kInterIndex, makeSimpleLogEvent(kInterAtomId, startTimeNs + 114 * NS_PER_SEC, 555));
    producer.onMatchedLogEvent(kEndIndex,
                               makeSimpleLogEvent(kEndAtomId, startTimeNs + 120 * NS_PER_SEC, 555));
    size_t completedSizeWithTwoOccurrences = producer.byteSize();

    EXPECT_EQ(completedSizeWithTwoOccurrences - completedSizeWithOneOccurrence, sizeof(int64_t));
}

TEST(JourneyMetricProducerTest, TestAggregatedAtomsForDifferentRoles) {
    int64_t startTimeNs = 10000000000;
    JourneyMetric metric;
    metric.set_id(1);

    const int kRequiredIndex = 3;
    const int kRequiredAtomId = 103;

    std::vector<Matcher> startJoinKeyFields = {getSimpleMatcher(kStartAtomId, 1)};

    std::map<int, JourneyMetricProducer::JourneyEventInfo> journeyEventInfoMap;
    journeyEventInfoMap[kStartIndex] = {
            .role = JourneyMetricProducer::EventRole::START,
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kInterIndex] = {
            .role = JourneyMetricProducer::EventRole::INTERMEDIARY,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kInterAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kRequiredIndex] = {
            .role = JourneyMetricProducer::EventRole::REQUIRED,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kRequiredAtomId, 1)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};
    journeyEventInfoMap[kEndIndex] = {
            .role = JourneyMetricProducer::EventRole::END,
            .link = Metric2Condition{.conditionId = 0,
                                     .metricFields = {getSimpleMatcher(kEndAtomId, 2)},
                                     .conditionFields = {getSimpleMatcher(kStartAtomId, 1)}},
            .outputFilter = JourneyMetricProducer::OutputFilterInfo{.includeAtom = true}};

    sp<MockConditionWizard> wizard = new NaggyMock<MockConditionWizard>();
    sp<MockConfigMetadataProvider> provider = makeMockConfigMetadataProvider(/*enabled=*/false);

    JourneyMetricProducer producer(kConfigKey, metric, kStartIndex, kEndIndex,
                                   /*intermediaryIndices=*/{kInterIndex},
                                   /*requiredGroups=*/{{kRequiredIndex}},
                                   /*excludedIndices=*/{}, startJoinKeyFields, wizard, protoHash,
                                   startTimeNs, provider, journeyEventInfoMap);

    // 1. Start event at T+10s
    producer.onMatchedLogEvent(
            kStartIndex, makeSimpleLogEvent(kStartAtomId, startTimeNs + 10 * NS_PER_SEC, 555));

    // 2. Intermediary event with payload A at T+12s and T+14s (aggregated x2)
    producer.onMatchedLogEvent(
            kInterIndex,
            makeTwoValueLogEvent(kInterAtomId, startTimeNs + 12 * NS_PER_SEC, 555, 10));
    producer.onMatchedLogEvent(
            kInterIndex,
            makeTwoValueLogEvent(kInterAtomId, startTimeNs + 14 * NS_PER_SEC, 555, 10));

    // 3. Intermediary event with payload B at T+15s (not aggregated with payload A)
    producer.onMatchedLogEvent(
            kInterIndex,
            makeTwoValueLogEvent(kInterAtomId, startTimeNs + 15 * NS_PER_SEC, 555, 20));

    // 4. Required event with payload X at T+16s and T+18s (aggregated x2)
    producer.onMatchedLogEvent(
            kRequiredIndex,
            makeTwoValueLogEvent(kRequiredAtomId, startTimeNs + 16 * NS_PER_SEC, 555, 100));
    producer.onMatchedLogEvent(
            kRequiredIndex,
            makeTwoValueLogEvent(kRequiredAtomId, startTimeNs + 18 * NS_PER_SEC, 555, 100));

    // 5. Required event with payload Y at T+19s (not aggregated with payload X)
    producer.onMatchedLogEvent(
            kRequiredIndex,
            makeTwoValueLogEvent(kRequiredAtomId, startTimeNs + 19 * NS_PER_SEC, 555, 200));

    // 6. End event at T+20s
    producer.onMatchedLogEvent(
            kEndIndex, makeTwoValueLogEvent(kEndAtomId, startTimeNs + 20 * NS_PER_SEC, 999, 555));

    StatsLogReport report = onDumpReport(producer, startTimeNs + 100 * NS_PER_SEC);

    ASSERT_EQ(report.journey_metrics().data_size(), 1);
    const auto& data = report.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);

    // 6 distinct events: Start, Inter A (x2), Inter B (x1), Req X (x2), Req Y (x1), End
    ASSERT_EQ(journey.journey_events_size(), 6);

    // 1. Start event
    const auto& event0 = journey.journey_events(0);
    EXPECT_EQ(event0.role(), JourneyEvent_EventRole_START);
    ASSERT_TRUE(event0.has_aggregated_atom_info());
    const auto& startAgg = event0.aggregated_atom_info();
    ASSERT_EQ(startAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(startAgg.elapsed_timestamp_nanos(0), startTimeNs + 10 * NS_PER_SEC);

    // 2. Intermediary with payload A (aggregated 2 times)
    const auto& event1 = journey.journey_events(1);
    EXPECT_EQ(event1.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event1.has_aggregated_atom_info());
    const auto& interAggA = event1.aggregated_atom_info();
    ASSERT_EQ(interAggA.elapsed_timestamp_nanos_size(), 2);
    EXPECT_EQ(interAggA.elapsed_timestamp_nanos(0), startTimeNs + 12 * NS_PER_SEC);
    EXPECT_EQ(interAggA.elapsed_timestamp_nanos(1), startTimeNs + 14 * NS_PER_SEC);

    // 3. Intermediary with payload B (1 timestamp, not grouped with A)
    const auto& event2 = journey.journey_events(2);
    EXPECT_EQ(event2.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event2.has_aggregated_atom_info());
    const auto& interAggB = event2.aggregated_atom_info();
    ASSERT_EQ(interAggB.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(interAggB.elapsed_timestamp_nanos(0), startTimeNs + 15 * NS_PER_SEC);

    // 4. Required with payload X (aggregated 2 times)
    const auto& event3 = journey.journey_events(3);
    EXPECT_EQ(event3.role(), JourneyEvent_EventRole_REQUIRED);
    ASSERT_TRUE(event3.has_aggregated_atom_info());
    const auto& reqAggX = event3.aggregated_atom_info();
    ASSERT_EQ(reqAggX.elapsed_timestamp_nanos_size(), 2);
    EXPECT_EQ(reqAggX.elapsed_timestamp_nanos(0), startTimeNs + 16 * NS_PER_SEC);
    EXPECT_EQ(reqAggX.elapsed_timestamp_nanos(1), startTimeNs + 18 * NS_PER_SEC);

    // 5. Required with payload Y (1 timestamp, not grouped with X)
    const auto& event4 = journey.journey_events(4);
    EXPECT_EQ(event4.role(), JourneyEvent_EventRole_REQUIRED);
    ASSERT_TRUE(event4.has_aggregated_atom_info());
    const auto& reqAggY = event4.aggregated_atom_info();
    ASSERT_EQ(reqAggY.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(reqAggY.elapsed_timestamp_nanos(0), startTimeNs + 19 * NS_PER_SEC);

    // 6. End event
    const auto& event5 = journey.journey_events(5);
    EXPECT_EQ(event5.role(), JourneyEvent_EventRole_END);
    ASSERT_TRUE(event5.has_aggregated_atom_info());
    const auto& endAgg = event5.aggregated_atom_info();
    ASSERT_EQ(endAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(endAgg.elapsed_timestamp_nanos(0), startTimeNs + 20 * NS_PER_SEC);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
