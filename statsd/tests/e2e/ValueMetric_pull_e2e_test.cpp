// Copyright (C) 2017 The Android Open Source Project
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

#include <android/binder_interface_utils.h>
#include <com_android_os_statsd_flags.h>
#include <flag_macros.h>
#include <gtest/gtest.h>
#include <gtest_matchers.h>

#include <atomic>
#include <thread>
#include <vector>

#include "src/StatsLogProcessor.h"
#include "src/async/AsyncTaskQueue.h"
#include "src/state/StateManager.h"
#include "src/stats_log_util.h"
#include "tests/statsd_test_util.h"

using ::ndk::SharedRefBase;

namespace flags = com::android::os::statsd::flags;

namespace android {
namespace os {
namespace statsd {

#ifdef __ANDROID__

using aidl::android::util::StatsEventParcel;
using namespace std;
using namespace testing;

namespace {

const int64_t metricId = 123456;

StatsdConfig CreateStatsdConfig(int whatAtomId, int valueField, int dimField,
                                bool useCondition = true) {
    StatsdConfig config;
    config.add_default_pull_packages("AID_ROOT");  // Fake puller is registered with root.
    auto pulledAtomMatcher = CreateSimpleAtomMatcher("TestMatcher", whatAtomId);
    *config.add_atom_matcher() = pulledAtomMatcher;
    *config.add_atom_matcher() = CreateScreenTurnedOnAtomMatcher();
    *config.add_atom_matcher() = CreateScreenTurnedOffAtomMatcher();

    auto screenIsOffPredicate = CreateScreenIsOffPredicate();
    *config.add_predicate() = screenIsOffPredicate;

    auto valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_what(pulledAtomMatcher.id());
    if (useCondition) {
        valueMetric->set_condition(screenIsOffPredicate.id());
    }
    *valueMetric->mutable_value_field() = CreateDimensions(whatAtomId, {valueField});
    *valueMetric->mutable_dimensions_in_what() = CreateDimensions(whatAtomId, {dimField});
    valueMetric->set_bucket(FIVE_MINUTES);
    valueMetric->set_use_absolute_value_on_reset(true);
    valueMetric->set_skip_zero_diff_output(false);
    valueMetric->set_max_pull_delay_sec(INT_MAX);
    valueMetric->set_split_bucket_for_app_upgrade(true);
    valueMetric->set_min_bucket_size_nanos(1000);
    return config;
}

StatsdConfig CreateStatsdConfigWithStates() {
    StatsdConfig config;
    config.add_default_pull_packages("AID_ROOT");  // Fake puller is registered with root.

    auto pulledAtomMatcher = CreateSimpleAtomMatcher("TestMatcher", util::SUBSYSTEM_SLEEP_STATE);
    *config.add_atom_matcher() = pulledAtomMatcher;
    *config.add_atom_matcher() = CreateScreenTurnedOnAtomMatcher();
    *config.add_atom_matcher() = CreateScreenTurnedOffAtomMatcher();
    *config.add_atom_matcher() = CreateBatteryStateNoneMatcher();
    *config.add_atom_matcher() = CreateBatteryStateUsbMatcher();

    auto screenOnPredicate = CreateScreenIsOnPredicate();
    *config.add_predicate() = screenOnPredicate;

    auto screenOffPredicate = CreateScreenIsOffPredicate();
    *config.add_predicate() = screenOffPredicate;

    auto deviceUnpluggedPredicate = CreateDeviceUnpluggedPredicate();
    *config.add_predicate() = deviceUnpluggedPredicate;

    auto screenOnOnBatteryPredicate = config.add_predicate();
    screenOnOnBatteryPredicate->set_id(StringToId("screenOnOnBatteryPredicate"));
    screenOnOnBatteryPredicate->mutable_combination()->set_operation(LogicalOperation::AND);
    addPredicateToPredicateCombination(screenOnPredicate, screenOnOnBatteryPredicate);
    addPredicateToPredicateCombination(deviceUnpluggedPredicate, screenOnOnBatteryPredicate);

    auto screenOffOnBatteryPredicate = config.add_predicate();
    screenOffOnBatteryPredicate->set_id(StringToId("ScreenOffOnBattery"));
    screenOffOnBatteryPredicate->mutable_combination()->set_operation(LogicalOperation::AND);
    addPredicateToPredicateCombination(screenOffPredicate, screenOffOnBatteryPredicate);
    addPredicateToPredicateCombination(deviceUnpluggedPredicate, screenOffOnBatteryPredicate);

    const State screenState =
            CreateScreenStateWithSimpleOnOffMap(/*screen on id=*/321, /*screen off id=*/123);
    *config.add_state() = screenState;

    // ValueMetricSubsystemSleepWhileScreenOnOnBattery
    auto valueMetric1 = config.add_value_metric();
    valueMetric1->set_id(metricId);
    valueMetric1->set_what(pulledAtomMatcher.id());
    valueMetric1->set_condition(screenOnOnBatteryPredicate->id());
    *valueMetric1->mutable_value_field() =
            CreateDimensions(util::SUBSYSTEM_SLEEP_STATE, {4 /* time sleeping field */});
    valueMetric1->set_bucket(FIVE_MINUTES);
    valueMetric1->set_use_absolute_value_on_reset(true);
    valueMetric1->set_skip_zero_diff_output(false);
    valueMetric1->set_max_pull_delay_sec(INT_MAX);

    // ValueMetricSubsystemSleepWhileScreenOffOnBattery
    ValueMetric* valueMetric2 = config.add_value_metric();
    valueMetric2->set_id(StringToId("ValueMetricSubsystemSleepWhileScreenOffOnBattery"));
    valueMetric2->set_what(pulledAtomMatcher.id());
    valueMetric2->set_condition(screenOffOnBatteryPredicate->id());
    *valueMetric2->mutable_value_field() =
            CreateDimensions(util::SUBSYSTEM_SLEEP_STATE, {4 /* time sleeping field */});
    valueMetric2->set_bucket(FIVE_MINUTES);
    valueMetric2->set_use_absolute_value_on_reset(true);
    valueMetric2->set_skip_zero_diff_output(false);
    valueMetric2->set_max_pull_delay_sec(INT_MAX);

    // ValueMetricSubsystemSleepWhileOnBatterySliceScreen
    ValueMetric* valueMetric3 = config.add_value_metric();
    valueMetric3->set_id(StringToId("ValueMetricSubsystemSleepWhileOnBatterySliceScreen"));
    valueMetric3->set_what(pulledAtomMatcher.id());
    valueMetric3->set_condition(deviceUnpluggedPredicate.id());
    *valueMetric3->mutable_value_field() =
            CreateDimensions(util::SUBSYSTEM_SLEEP_STATE, {4 /* time sleeping field */});
    valueMetric3->add_slice_by_state(screenState.id());
    valueMetric3->set_bucket(FIVE_MINUTES);
    valueMetric3->set_use_absolute_value_on_reset(true);
    valueMetric3->set_skip_zero_diff_output(false);
    valueMetric3->set_max_pull_delay_sec(INT_MAX);
    return config;
}

StatsdConfig CreateStatsdConfigWithStatesNoDiff(int atomId, bool useCondition = false) {
    StatsdConfig config;
    config.add_default_pull_packages("AID_ROOT");  // Fake puller is registered with root.

    auto pulledAtomMatcher = CreateSimpleAtomMatcher("TestMatcher", atomId);
    *config.add_atom_matcher() = pulledAtomMatcher;

    optional<int64_t> conditionId = nullopt;
    if (useCondition) {
        *config.add_atom_matcher() = CreateBatteryStateNoneMatcher();
        *config.add_atom_matcher() = CreateBatteryStateUsbMatcher();
        auto deviceUnpluggedPredicate = CreateDeviceUnpluggedPredicate();
        conditionId = deviceUnpluggedPredicate.id();
        *config.add_predicate() = deviceUnpluggedPredicate;
    }

    const State screenState =
            CreateScreenStateWithSimpleOnOffMap(/*screen on id=*/321, /*screen off id=*/123);
    *config.add_state() = screenState;

    ValueMetric valueMetric = createValueMetric(
            "ValueMetric", pulledAtomMatcher, 2 /* value field */, conditionId, {screenState.id()});
    valueMetric.set_id(metricId);
    valueMetric.set_bucket(FIVE_MINUTES);
    valueMetric.set_use_diff(false);
    *valueMetric.mutable_dimensions_in_what() = CreateDimensions(atomId, {1 /* dim field (uid) */});

    *config.add_value_metric() = valueMetric;
    return config;
}

}  // namespace

/**
 * Tests the initial condition and condition after the first log events for
 * value metrics with either a combination condition or simple condition.
 *
 * Metrics should be initialized with condition kUnknown (given that the
 * predicate is using the default InitialValue of UNKNOWN). The condition should
 * be updated to either kFalse or kTrue if a condition event is logged for all
 * children conditions.
 */
TEST(ValueMetricE2eTest, TestInitialConditionChanges) {
    StatsdConfig config = CreateStatsdConfigWithStates();
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    ConfigKey cfgKey;
    int32_t tagId = util::SUBSYSTEM_SLEEP_STATE;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.asyncTaskQueue = queue,
                                     .puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = tagId});

    EXPECT_EQ(processor->mMetricsManagers.size(), 1u);
    sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
    EXPECT_TRUE(metricsManager->isConfigValid());
    EXPECT_EQ(3, metricsManager->mAllMetricProducers.size());

    // Combination condition metric - screen on and device unplugged
    sp<MetricProducer> metricProducer1 = metricsManager->mAllMetricProducers[0];
    // Simple condition metric - device unplugged
    sp<MetricProducer> metricProducer2 = metricsManager->mAllMetricProducers[2];

    EXPECT_EQ(ConditionState::kUnknown, metricProducer1->mCondition);
    EXPECT_EQ(ConditionState::kUnknown, metricProducer2->mCondition);

    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 30, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());
    EXPECT_EQ(ConditionState::kUnknown, metricProducer1->mCondition);
    EXPECT_EQ(ConditionState::kUnknown, metricProducer2->mCondition);

    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 40, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());
    waitForAsyncThread(*queue);
    EXPECT_EQ(ConditionState::kUnknown, metricProducer1->mCondition);
    EXPECT_EQ(ConditionState::kUnknown, metricProducer2->mCondition);

    auto pluggedUsbEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + 50, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(pluggedUsbEvent.get());
    waitForAsyncThread(*queue);
    EXPECT_EQ(ConditionState::kFalse, metricProducer1->mCondition);
    EXPECT_EQ(ConditionState::kFalse, metricProducer2->mCondition);

    auto pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + 70, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());
    waitForAsyncThread(*queue);
    EXPECT_EQ(ConditionState::kFalse, metricProducer1->mCondition);
    EXPECT_EQ(ConditionState::kTrue, metricProducer2->mCondition);
}

TEST_WITH_FLAGS(ValueMetricE2eTest, TestAsyncPullWithPendingTasks,
                REQUIRES_FLAGS_ENABLED(ACONFIG_FLAG(com::android::os::statsd::flags,
                                                    async_pulls))) {
    StatsdConfig config = CreateStatsdConfigWithStates();
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    ConfigKey cfgKey;
    int32_t tagId = util::SUBSYSTEM_SLEEP_STATE;
    auto processor = CreateStatsLogProcessor(
            baseTimeNs, configAddedTimeNs, config, cfgKey,
            {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(), .pullAtomId = tagId});

    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    int startBucketNum = processor->mMetricsManagers.begin()
                                 ->second->mAllMetricProducers[0]
                                 ->getCurrentBucketNum();
    EXPECT_GT(startBucketNum, (int64_t)0);

    // Set initial condition to FALSE (Plugged in USB)
    auto pluggedUsbEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + 10, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    // Set initial screen state to OFF
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 30, android::view::DISPLAY_STATE_OFF);

    processor->OnLogEvent(pluggedUsbEvent.get());
    processor->OnLogEvent(screenOffEvent.get());

    // Close the first CONDITION_UNKNOWN bucket
    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs + 1);

    // Block queue with dummy task
    std::atomic<bool> exitTask = false;
    processor->getAsyncTaskQueue()->push(std::make_unique<AsyncTask>(
            [&exitTask]() {
                while (!exitTask) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            },
            TaskParams{}));

    // Unplug device (Condition -> TRUE)
    // This triggers prepareForAsyncEvent and pushes Task A to queue.
    auto pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + bucketSizeNs + 20, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());

    // Screen state change (while Task A is pending) pushes Task B to queue
    auto screenOnEvent = CreateScreenStateChangedEvent(configAddedTimeNs + bucketSizeNs + 30,
                                                       android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // Unblock queue
    exitTask = true;

    // Close second bucket
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // Dump report and verify
    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, configAddedTimeNs + 2 * bucketSizeNs + 10, false, true,
                            ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);

    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(3, reports.reports(0).metrics_size());

    bool foundMetric = false;
    for (const auto& metricReport : reports.reports(0).metrics()) {
        if (metricReport.metric_id() ==
            StringToId("ValueMetricSubsystemSleepWhileOnBatterySliceScreen")) {
            foundMetric = true;
            StatsLogReport::ValueMetricDataWrapper valueMetrics = metricReport.value_metrics();
            bool foundData = false;
            for (const auto& data : valueMetrics.data()) {
                foundData = true;
                ASSERT_EQ(1, data.bucket_info_size());
                for (const auto& stateValue : data.slice_by_state()) {
                    if (stateValue.group_id() == 321) {
                        // screen on
                        ValidateValueBucket(data.bucket_info(0),
                                            configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs,
                                            configAddedTimeNs + (startBucketNum)*bucketSizeNs,
                                            {1000}, bucketSizeNs - 30, -1);
                    } else if (stateValue.group_id() == 123) {
                        // screen off
                        ValidateValueBucket(data.bucket_info(0),
                                            configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs,
                                            configAddedTimeNs + (startBucketNum)*bucketSizeNs,
                                            {600}, 10, -1);
                    } else {
                        FAIL();
                    }
                }
            }
            EXPECT_TRUE(foundData);
        }
    }
    EXPECT_TRUE(foundMetric);
}

TEST(ValueMetricE2eTest, TestPulledEvents) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1);
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    ConfigKey cfgKey;
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});
    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    int startBucketNum = processor->mMetricsManagers.begin()
                                 ->second->mAllMetricProducers[0]
                                 ->getCurrentBucketNum();
    EXPECT_GT(startBucketNum, (int64_t)0);

    // When creating the config, the value metric producer should register the alarm at the
    // end of the current bucket.
    ASSERT_EQ((size_t)1, processor->mPullerManager->mReceivers.size());
    EXPECT_EQ(bucketSizeNs,
              processor->mPullerManager->mReceivers.begin()->second.front().intervalNs);
    int64_t& expectedPullTimeNs =
            processor->mPullerManager->mReceivers.begin()->second.front().nextPullTimeNs;
    EXPECT_EQ(baseTimeNs + startBucketNum * bucketSizeNs + bucketSizeNs, expectedPullTimeNs);

    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 55, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 65, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 75, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Pulling alarm arrives on time and reset the sequential pulling alarm.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    screenOnEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 2 * bucketSizeNs + 15,
                                                  android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + 4 * bucketSizeNs + 1);

    screenOffEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 4 * bucketSizeNs + 11,
                                                   android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    processor->informPullAlarmFired(configAddedTimeNs + 5 * bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + 6 * bucketSizeNs + 1);

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, configAddedTimeNs + 7 * bucketSizeNs + 10, false, true,
                            ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    EXPECT_TRUE(reports.reports(0).metrics(0).has_estimated_data_bytes());
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).value_metrics(), &valueMetrics);
    ASSERT_GT((int)valueMetrics.data_size(), 1);

    auto data = valueMetrics.data(0);
    EXPECT_EQ(util::SUBSYSTEM_SLEEP_STATE, data.dimensions_in_what().field());
    ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
    EXPECT_EQ(1 /* subsystem name field */,
              data.dimensions_in_what().value_tuple().dimensions_value(0).field());
    EXPECT_FALSE(data.dimensions_in_what().value_tuple().dimensions_value(0).value_str().empty());
    // We have 4 buckets, the first one was incomplete since the condition was unknown.
    ASSERT_EQ(4, data.bucket_info_size());

    EXPECT_EQ(baseTimeNs + 3 * bucketSizeNs, data.bucket_info(0).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 4 * bucketSizeNs, data.bucket_info(0).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(0).values_size());

    EXPECT_EQ(baseTimeNs + 4 * bucketSizeNs, data.bucket_info(1).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 5 * bucketSizeNs, data.bucket_info(1).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(1).values_size());

    EXPECT_EQ(baseTimeNs + 6 * bucketSizeNs, data.bucket_info(2).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 7 * bucketSizeNs, data.bucket_info(2).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(2).values_size());

    EXPECT_EQ(baseTimeNs + 7 * bucketSizeNs, data.bucket_info(3).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 8 * bucketSizeNs, data.bucket_info(3).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(3).values_size());

    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    ASSERT_EQ(2, valueMetrics.skipped_size());

    StatsLogReport::SkippedBuckets skipped = valueMetrics.skipped(0);
    EXPECT_EQ(BucketDropReason::CONDITION_UNKNOWN, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 2 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 3 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());

    skipped = valueMetrics.skipped(1);
    EXPECT_EQ(BucketDropReason::NO_DATA, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 5 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 6 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());
}

TEST(ValueMetricE2eTest, TestPulledEvents_LateAlarm) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1);
    int64_t baseTimeNs = getElapsedRealtimeNs();
    // 10 mins == 2 bucket durations.
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    ConfigKey cfgKey;
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});
    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    int startBucketNum = processor->mMetricsManagers.begin()
                                 ->second->mAllMetricProducers[0]
                                 ->getCurrentBucketNum();
    EXPECT_GT(startBucketNum, (int64_t)0);

    // When creating the config, the value metric producer should register the alarm at the
    // end of the current bucket.
    ASSERT_EQ((size_t)1, processor->mPullerManager->mReceivers.size());
    EXPECT_EQ(bucketSizeNs,
              processor->mPullerManager->mReceivers.begin()->second.front().intervalNs);
    int64_t& expectedPullTimeNs =
            processor->mPullerManager->mReceivers.begin()->second.front().nextPullTimeNs;
    EXPECT_EQ(baseTimeNs + startBucketNum * bucketSizeNs + bucketSizeNs, expectedPullTimeNs);

    // Screen off/on/off events.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 55, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 65, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 75, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Pulling alarm arrives late by 2 buckets and 1 ns. 2 buckets late is too far away in the
    // future, data will be skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    // This screen state change will start a new bucket.
    screenOnEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 4 * bucketSizeNs + 65,
                                                  android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // The alarm is delayed but we already created a bucket thanks to the screen state condition.
    // This bucket does not have to be skipped since the alarm arrives in time for the next bucket.
    processor->informPullAlarmFired(configAddedTimeNs + 5 * bucketSizeNs + 21);

    screenOffEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 6 * bucketSizeNs + 31,
                                                   android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    processor->informPullAlarmFired(configAddedTimeNs + 7 * bucketSizeNs + 21);

    processor->informPullAlarmFired(configAddedTimeNs + 8 * bucketSizeNs + 1);

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, configAddedTimeNs + 9 * bucketSizeNs + 10, false, true,
                            ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).value_metrics(), &valueMetrics);
    ASSERT_GT((int)valueMetrics.data_size(), 1);

    auto data = valueMetrics.data(0);
    EXPECT_EQ(util::SUBSYSTEM_SLEEP_STATE, data.dimensions_in_what().field());
    ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
    EXPECT_EQ(1 /* subsystem name field */,
              data.dimensions_in_what().value_tuple().dimensions_value(0).field());
    EXPECT_FALSE(data.dimensions_in_what().value_tuple().dimensions_value(0).value_str().empty());
    ASSERT_EQ(3, data.bucket_info_size());

    EXPECT_EQ(baseTimeNs + 5 * bucketSizeNs, data.bucket_info(0).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 6 * bucketSizeNs, data.bucket_info(0).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(0).values_size());

    EXPECT_EQ(baseTimeNs + 8 * bucketSizeNs, data.bucket_info(1).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 9 * bucketSizeNs, data.bucket_info(1).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(1).values_size());

    EXPECT_EQ(baseTimeNs + 9 * bucketSizeNs, data.bucket_info(2).start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 10 * bucketSizeNs, data.bucket_info(2).end_bucket_elapsed_nanos());
    ASSERT_EQ(1, data.bucket_info(2).values_size());

    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    ASSERT_EQ(3, valueMetrics.skipped_size());

    StatsLogReport::SkippedBuckets skipped = valueMetrics.skipped(0);
    EXPECT_EQ(BucketDropReason::CONDITION_UNKNOWN, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 2 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 5 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());

    skipped = valueMetrics.skipped(1);
    EXPECT_EQ(BucketDropReason::NO_DATA, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 6 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 7 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());

    skipped = valueMetrics.skipped(2);
    EXPECT_EQ(BucketDropReason::NO_DATA, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 7 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 8 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());
}

TEST(ValueMetricE2eTest, TestPulledEvents_WithActivation) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1, /* useCondition = */ false);
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    auto batterySaverStartMatcher = CreateBatterySaverModeStartAtomMatcher();
    *config.add_atom_matcher() = batterySaverStartMatcher;
    const int64_t ttlNs = 2 * bucketSizeNs;  // Two buckets.
    auto metric_activation = config.add_metric_activation();
    metric_activation->set_metric_id(metricId);
    metric_activation->set_activation_type(ACTIVATE_IMMEDIATELY);
    auto event_activation = metric_activation->add_event_activation();
    event_activation->set_atom_matcher_id(batterySaverStartMatcher.id());
    event_activation->set_ttl_seconds(ttlNs / 1000000000);

    StatsdStats::getInstance().reset();
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();

    ConfigKey cfgKey;
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.asyncTaskQueue = queue,
                                     .puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});
    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    const int startBucketNum = processor->mMetricsManagers.begin()
                                       ->second->mAllMetricProducers[0]
                                       ->getCurrentBucketNum();
    EXPECT_EQ(startBucketNum, 2);
    EXPECT_FALSE(processor->mMetricsManagers.begin()->second->mAllMetricProducers[0]->isActive());

    // When creating the config, the value metric producer should register the alarm at the
    // end of the current bucket.
    ASSERT_EQ((size_t)1, processor->mPullerManager->mReceivers.size());
    EXPECT_EQ(bucketSizeNs,
              processor->mPullerManager->mReceivers.begin()->second.front().intervalNs);
    int64_t& expectedPullTimeNs =
            processor->mPullerManager->mReceivers.begin()->second.front().nextPullTimeNs;
    EXPECT_EQ(baseTimeNs + startBucketNum * bucketSizeNs + bucketSizeNs, expectedPullTimeNs);

    // Initialize metric.
    const int64_t metricInitTimeNs = configAddedTimeNs + 1;  // 10 mins + 1 ns.
    processor->onStatsdInitCompleted(metricInitTimeNs);

    // Check no pull occurred since metric not active.
    StatsdStatsReport_PulledAtomStats pulledAtomStats =
            getPulledAtomStats(util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.atom_id(), util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.total_pull(), 0);

    // Check skip bucket is not added when metric is not active.
    int64_t dumpReportTimeNs = metricInitTimeNs + 1;  // 10 mins + 2 ns.
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, dumpReportTimeNs, true /* include_current_partial_bucket */,
                            true /* erase_data */, ADB_DUMP, FAST, &buffer);
    ConfigMetricsReportList reports;
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports.reports(0).metrics(0).value_metrics();
    EXPECT_EQ(valueMetrics.skipped_size(), 0);

    // App upgrade.
    const int64_t appUpgradeTimeNs = dumpReportTimeNs + 1;  // 10 mins + 3 ns.
    processor->notifyAppUpgrade(appUpgradeTimeNs, "appName", 1000 /* uid */, 2 /* version */);

    // Check no pull occurred since metric not active.
    pulledAtomStats = getPulledAtomStats(util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.atom_id(), util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.total_pull(), 0);

    // Check skip bucket is not added when metric is not active.
    dumpReportTimeNs = appUpgradeTimeNs + 1;  // 10 mins + 4 ns.
    buffer.clear();
    processor->onDumpReport(cfgKey, dumpReportTimeNs, true /* include_current_partial_bucket */,
                            true /* erase_data */, ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    EXPECT_EQ(valueMetrics.skipped_size(), 0);

    // Dump report with a pull. The pull should not happen because metric is inactive.
    dumpReportTimeNs = dumpReportTimeNs + 1;  // 10 mins + 6 ns.
    buffer.clear();
    processor->onDumpReport(cfgKey, dumpReportTimeNs, true /* include_current_partial_bucket */,
                            true /* erase_data */, ADB_DUMP, NO_TIME_CONSTRAINTS, &buffer);
    pulledAtomStats = getPulledAtomStats(util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.atom_id(), util::SUBSYSTEM_SLEEP_STATE);
    EXPECT_EQ(pulledAtomStats.total_pull(), 0);

    // Check skipped bucket is not added from the dump operation when metric is not active.
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    EXPECT_EQ(valueMetrics.skipped_size(), 0);

    // Pulling alarm arrives on time and reset the sequential pulling alarm. This bucket is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);  // 15 mins + 1 ns.
    EXPECT_FALSE(processor->mMetricsManagers.begin()->second->mAllMetricProducers[0]->isActive());

    // Activate the metric. A pull occurs here that sets the base.
    // 15 mins + 2 ms
    const int64_t activationNs = configAddedTimeNs + bucketSizeNs + (2 * 1000 * 1000);  // 2 millis.
    auto batterySaverOnEvent = CreateBatterySaverOnEvent(activationNs);
    processor->OnLogEvent(batterySaverOnEvent.get());  // 15 mins + 2 ms.
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->mAllMetricProducers[0]->isActive());

    // This bucket should be kept. 1 total
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs * 2 + 1);  // 20 mins + 1 ns.

    // 25 mins + 2 ns.
    // This bucket should be kept. 2 total
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs * 3 + 2);  // 25 mins + 2 ns.

    // Create random event to deactivate metric.
    // A pull occurs here and a partial bucket is created. The bucket ending here is kept. 3 total.
    // 25 mins + 2 ms + 1 ns.
    const int64_t deactivationNs = activationNs + ttlNs + 1;
    auto deactivationEvent = CreateScreenBrightnessChangedEvent(deactivationNs, 50);
    processor->OnLogEvent(deactivationEvent.get());
    EXPECT_FALSE(processor->mMetricsManagers.begin()->second->mAllMetricProducers[0]->isActive());

    // 30 mins + 3 ns. This bucket is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs * 4 + 3);

    // 35 mins + 4 ns. This bucket is skipped
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs * 5 + 4);

    dumpReportTimeNs = configAddedTimeNs + 6 * bucketSizeNs + 10;
    buffer.clear();
    // 40 mins + 10 ns.
    processor->onDumpReport(cfgKey, dumpReportTimeNs, false /* include_current_partial_bucket */,
                            true /* erase_data */, ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    valueMetrics = StatsLogReport::ValueMetricDataWrapper();
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).value_metrics(), &valueMetrics);
    ASSERT_GT((int)valueMetrics.data_size(), 0);

    auto data = valueMetrics.data(0);
    EXPECT_EQ(util::SUBSYSTEM_SLEEP_STATE, data.dimensions_in_what().field());
    ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
    EXPECT_EQ(1 /* subsystem name field */,
              data.dimensions_in_what().value_tuple().dimensions_value(0).field());
    EXPECT_FALSE(data.dimensions_in_what().value_tuple().dimensions_value(0).value_str().empty());
    // We have 3 full buckets, the two surrounding the activation are dropped.
    ASSERT_EQ(3, data.bucket_info_size());

    auto bucketInfo = data.bucket_info(0);
    EXPECT_EQ(baseTimeNs + 3 * bucketSizeNs, bucketInfo.start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 4 * bucketSizeNs, bucketInfo.end_bucket_elapsed_nanos());
    ASSERT_EQ(1, bucketInfo.values_size());

    bucketInfo = data.bucket_info(1);
    EXPECT_EQ(baseTimeNs + 4 * bucketSizeNs, bucketInfo.start_bucket_elapsed_nanos());
    EXPECT_EQ(baseTimeNs + 5 * bucketSizeNs, bucketInfo.end_bucket_elapsed_nanos());
    ASSERT_EQ(1, bucketInfo.values_size());

    bucketInfo = data.bucket_info(2);
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 5 * bucketSizeNs)),
              bucketInfo.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(deactivationNs)), bucketInfo.end_bucket_elapsed_nanos());
    ASSERT_EQ(1, bucketInfo.values_size());

    // Check skipped bucket is not added after deactivation.
    dumpReportTimeNs = configAddedTimeNs + 7 * bucketSizeNs + 10;
    buffer.clear();
    // 45 mins + 10 ns.
    processor->onDumpReport(cfgKey, dumpReportTimeNs, true /* include_current_partial_bucket */,
                            true /* erase_data */, ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    EXPECT_EQ(valueMetrics.skipped_size(), 0);
}

/**
 * Test initialization of a simple value metric that is sliced by a state.
 *
 * ValueCpuUserTimePerScreenState
 */
TEST(ValueMetricE2eTest, TestInitWithSlicedState) {
    // Create config.
    StatsdConfig config;

    auto pulledAtomMatcher = CreateSimpleAtomMatcher("TestMatcher", util::SUBSYSTEM_SLEEP_STATE);
    *config.add_atom_matcher() = pulledAtomMatcher;

    auto screenState = CreateScreenState();
    *config.add_state() = screenState;

    // Create value metric that slices by screen state without a map.
    int64_t metricId = 123456;
    auto valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(pulledAtomMatcher.id());
    *valueMetric->mutable_value_field() =
            CreateDimensions(util::CPU_TIME_PER_UID, {2 /* user_time_micros */});
    valueMetric->add_slice_by_state(screenState.id());
    valueMetric->set_max_pull_delay_sec(INT_MAX);

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    const uint64_t bucketSizeNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000LL;
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(asyncTaskQueue);

    auto processor = CreateStatsLogProcessor(
            bucketStartTimeNs, bucketStartTimeNs, config, cfgKey,
            {.asyncTaskQueue = asyncTaskQueue, .globalStateManager = globalStateManager});

    // Check that StateTrackers were initialized correctly.
    EXPECT_EQ(1, globalStateManager->getStateTrackersCount());
    EXPECT_EQ(1, globalStateManager->getListenersCount(SCREEN_STATE_ATOM_ID));

    // Check that NumericValueMetricProducer was initialized correctly.
    ASSERT_EQ(1U, processor->mMetricsManagers.size());
    sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
    EXPECT_TRUE(metricsManager->isConfigValid());
    ASSERT_EQ(1, metricsManager->mAllMetricProducers.size());
    sp<MetricProducer> metricProducer = metricsManager->mAllMetricProducers[0];
}

/**
 * Test initialization of a value metric that is sliced by state and has
 * dimensions_in_what.
 *
 * ValueCpuUserTimePerUidPerUidProcessState
 */
TEST(ValueMetricE2eTest, TestInitWithSlicedState_WithDimensions) {
    // Create config.
    StatsdConfig config;

    auto cpuTimePerUidMatcher =
            CreateSimpleAtomMatcher("CpuTimePerUidMatcher", util::CPU_TIME_PER_UID);
    *config.add_atom_matcher() = cpuTimePerUidMatcher;

    auto uidProcessState = CreateUidProcessState();
    *config.add_state() = uidProcessState;

    // Create value metric that slices by screen state with a complete map.
    int64_t metricId = 123456;
    auto valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(cpuTimePerUidMatcher.id());
    *valueMetric->mutable_value_field() =
            CreateDimensions(util::CPU_TIME_PER_UID, {2 /* user_time_micros */});
    *valueMetric->mutable_dimensions_in_what() =
            CreateDimensions(util::CPU_TIME_PER_UID, {1 /* uid */});
    valueMetric->add_slice_by_state(uidProcessState.id());
    MetricStateLink* stateLink = valueMetric->add_state_link();
    stateLink->set_state_atom_id(UID_PROCESS_STATE_ATOM_ID);
    auto fieldsInWhat = stateLink->mutable_fields_in_what();
    *fieldsInWhat = CreateDimensions(util::CPU_TIME_PER_UID, {1 /* uid */});
    auto fieldsInState = stateLink->mutable_fields_in_state();
    *fieldsInState = CreateDimensions(UID_PROCESS_STATE_ATOM_ID, {1 /* uid */});
    valueMetric->set_max_pull_delay_sec(INT_MAX);

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(asyncTaskQueue);

    auto processor = CreateStatsLogProcessor(
            bucketStartTimeNs, bucketStartTimeNs, config, cfgKey,
            {.asyncTaskQueue = asyncTaskQueue, .globalStateManager = globalStateManager});

    // Check that StateTrackers were initialized correctly.
    EXPECT_EQ(1, globalStateManager->getStateTrackersCount());
    EXPECT_EQ(1, globalStateManager->getListenersCount(UID_PROCESS_STATE_ATOM_ID));

    // Check that NumericValueMetricProducer was initialized correctly.
    ASSERT_EQ(1U, processor->mMetricsManagers.size());
    sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
    EXPECT_TRUE(metricsManager->isConfigValid());
    ASSERT_EQ(1, metricsManager->mAllMetricProducers.size());
    sp<MetricProducer> metricProducer = metricsManager->mAllMetricProducers[0];
}

/**
 * Test initialization of a value metric that is sliced by state and has
 * dimensions_in_what.
 *
 * ValueCpuUserTimePerUidPerUidProcessState
 */
TEST(ValueMetricE2eTest, TestInitWithSlicedState_WithIncorrectDimensions) {
    // Create config.
    StatsdConfig config;

    auto cpuTimePerUidMatcher =
            CreateSimpleAtomMatcher("CpuTimePerUidMatcher", util::CPU_TIME_PER_UID);
    *config.add_atom_matcher() = cpuTimePerUidMatcher;

    auto uidProcessState = CreateUidProcessState();
    *config.add_state() = uidProcessState;

    // Create value metric that slices by screen state with a complete map.
    int64_t metricId = 123456;
    auto valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(cpuTimePerUidMatcher.id());
    *valueMetric->mutable_value_field() =
            CreateDimensions(util::CPU_TIME_PER_UID, {2 /* user_time_micros */});
    valueMetric->add_slice_by_state(uidProcessState.id());
    MetricStateLink* stateLink = valueMetric->add_state_link();
    stateLink->set_state_atom_id(UID_PROCESS_STATE_ATOM_ID);
    auto fieldsInWhat = stateLink->mutable_fields_in_what();
    *fieldsInWhat = CreateDimensions(util::CPU_TIME_PER_UID, {1 /* uid */});
    auto fieldsInState = stateLink->mutable_fields_in_state();
    *fieldsInState = CreateDimensions(UID_PROCESS_STATE_ATOM_ID, {1 /* uid */});
    valueMetric->set_max_pull_delay_sec(INT_MAX);

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    if (flags::partial_invalid_configs()) {
        // No Metrics are initializezd.
        ASSERT_EQ(processor->mMetricsManagers.size(), 1);
        const sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
        EXPECT_EQ(metricsManager->getNumMetrics(), 0);
        auto& invalidEntities = metricsManager->mInvalidEntities;
        InvalidConfigReason reason =
                invalidEntities[InvalidEntityKey{valueMetric->id(), INVALID_ENTITY_TYPE_METRIC}];
        EXPECT_EQ(reason.reason, INVALID_CONFIG_REASON_METRIC_STATELINKS_NOT_SUBSET_DIM_IN_WHAT);
        ASSERT_TRUE(reason.metricId.has_value());
        EXPECT_EQ(reason.metricId.value(), valueMetric->id());
    } else {
        ASSERT_EQ(0, processor->mMetricsManagers.size());
    }
}

TEST(ValueMetricE2eTest, TestInitWithValueFieldPositionALL) {
    // Create config.
    StatsdConfig config;

    AtomMatcher testAtomReportedMatcher =
            CreateSimpleAtomMatcher("TestAtomReportedMatcher", util::TEST_ATOM_REPORTED);
    *config.add_atom_matcher() = testAtomReportedMatcher;

    // Create value metric.
    int64_t metricId = 123456;
    ValueMetric* valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(testAtomReportedMatcher.id());
    *valueMetric->mutable_value_field() = CreateRepeatedDimensions(
            util::TEST_ATOM_REPORTED, {9 /*repeated_int_field*/}, {Position::ALL});

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    if (flags::partial_invalid_configs()) {
        // No Metrics are initializezd.
        ASSERT_EQ(processor->mMetricsManagers.size(), 1);
        const sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
        EXPECT_EQ(metricsManager->getNumMetrics(), 0);
        auto& invalidEntities = metricsManager->mInvalidEntities;
        InvalidConfigReason reason =
                invalidEntities[InvalidEntityKey{valueMetric->id(), INVALID_ENTITY_TYPE_METRIC}];
        EXPECT_EQ(reason.reason, INVALID_CONFIG_REASON_VALUE_METRIC_VALUE_FIELD_HAS_POSITION_ALL);
        ASSERT_TRUE(reason.metricId.has_value());
        EXPECT_EQ(reason.metricId.value(), valueMetric->id());
    } else {
        ASSERT_EQ(0, processor->mMetricsManagers.size());
    }
}

TEST(ValueMetricE2eTest, TestInitWithMultipleAggTypes) {
    // Create config.
    StatsdConfig config;

    AtomMatcher testAtomReportedMatcher =
            CreateSimpleAtomMatcher("TestAtomReportedMatcher", util::TEST_ATOM_REPORTED);
    *config.add_atom_matcher() = testAtomReportedMatcher;

    // Create value metric.
    int64_t metricId = 123456;
    ValueMetric* valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(testAtomReportedMatcher.id());
    *valueMetric->mutable_value_field() = CreateDimensions(
            util::TEST_ATOM_REPORTED, {2 /*int_field*/, 2 /*int_field*/, 3 /*long_field*/,
                                       3 /*long_field*/, 3 /*long_field*/});
    valueMetric->add_aggregation_types(ValueMetric::SUM);
    valueMetric->add_aggregation_types(ValueMetric::MIN);
    valueMetric->add_aggregation_types(ValueMetric::MAX);
    valueMetric->add_aggregation_types(ValueMetric::AVG);
    valueMetric->add_aggregation_types(ValueMetric::MIN);

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    ASSERT_EQ(1, processor->mMetricsManagers.size());
    sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
    EXPECT_TRUE(metricsManager->isConfigValid());
    ASSERT_EQ(1, metricsManager->mAllMetricProducers.size());
    sp<MetricProducer> metricProducer = metricsManager->mAllMetricProducers[0];
    NumericValueMetricProducer* valueProducer =
            static_cast<NumericValueMetricProducer*>(metricProducer.get());
    ASSERT_EQ(5u, valueProducer->mAggregationTypes.size());
    EXPECT_EQ(ValueMetric::SUM, valueProducer->mAggregationTypes[0]);
    EXPECT_EQ(ValueMetric::MIN, valueProducer->mAggregationTypes[1]);
    EXPECT_EQ(ValueMetric::MAX, valueProducer->mAggregationTypes[2]);
    EXPECT_EQ(ValueMetric::AVG, valueProducer->mAggregationTypes[3]);
    EXPECT_EQ(ValueMetric::MIN, valueProducer->mAggregationTypes[4]);
    EXPECT_TRUE(valueProducer->mIncludeSampleSize);
}

TEST(ValueMetricE2eTest, TestInitWithDefaultAggType) {
    // Create config.
    StatsdConfig config;

    AtomMatcher testAtomReportedMatcher =
            CreateSimpleAtomMatcher("TestAtomReportedMatcher", util::TEST_ATOM_REPORTED);
    *config.add_atom_matcher() = testAtomReportedMatcher;

    // Create value metric.
    int64_t metricId = 123456;
    ValueMetric* valueMetric = config.add_value_metric();
    valueMetric->set_id(metricId);
    valueMetric->set_bucket(TimeUnit::FIVE_MINUTES);
    valueMetric->set_what(testAtomReportedMatcher.id());
    *valueMetric->mutable_value_field() =
            CreateDimensions(util::TEST_ATOM_REPORTED, {3 /*long_field*/, 2 /*int_field*/});

    // Initialize StatsLogProcessor.
    const uint64_t bucketStartTimeNs = 10000000000;  // 0:10
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    ASSERT_EQ(1, processor->mMetricsManagers.size());
    sp<MetricsManager> metricsManager = processor->mMetricsManagers.begin()->second;
    EXPECT_TRUE(metricsManager->isConfigValid());
    ASSERT_EQ(1, metricsManager->mAllMetricProducers.size());
    sp<MetricProducer> metricProducer = metricsManager->mAllMetricProducers[0];
    NumericValueMetricProducer* valueProducer =
            static_cast<NumericValueMetricProducer*>(metricProducer.get());
    ASSERT_EQ(1u, valueProducer->mAggregationTypes.size());
    EXPECT_EQ(ValueMetric::SUM, valueProducer->mAggregationTypes[0]);
    EXPECT_FALSE(valueProducer->mIncludeSampleSize);
}

namespace {

class Puller : public BnPullAtomCallback {
public:
    int curPullNum = 0;

    struct AtomData {
        int uid;
        int value;
    };

    // Mapping of uid to values for each pull
    const vector<vector<AtomData>> data;

    Puller(const vector<vector<AtomData>>& data) : data(data) {
    }

    Status onPullAtom(int atomId,
                      const shared_ptr<IPullAtomResultReceiver>& resultReceiver) override {
        EXPECT_LT(curPullNum, data.size()) << "Unexpected pull number: " << curPullNum;
        vector<StatsEventParcel> parcels;
        for (const auto [uid, value] : data[curPullNum]) {
            AStatsEvent* statsEvent = AStatsEvent_obtain();
            AStatsEvent_setAtomId(statsEvent, atomId);
            AStatsEvent_writeInt32(statsEvent, uid);
            AStatsEvent_writeInt32(statsEvent, value);
            AStatsEvent_build(statsEvent);
            size_t size;
            uint8_t* buffer = AStatsEvent_getBuffer(statsEvent, &size);

            StatsEventParcel p;
            // vector.assign() creates a copy, but this is inevitable unless
            // stats_event.h/c uses a vector as opposed to a buffer.
            p.buffer.assign(buffer, buffer + size);
            parcels.push_back(std::move(p));
            AStatsEvent_release(statsEvent);
        }
        curPullNum++;
        resultReceiver->pullFinished(atomId, /*success=*/true, parcels);
        return Status::ok();
    }
};

}  // anonymous namespace

TEST(ValueMetricE2eTest, TestDimensionGuardrailHitWithZeroDefaultBase) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfig(atomId, /* valueField = */ 2, /* dimField = */ 1,
                                             /* useCondition = */ false);
    config.mutable_value_metric(0)->set_use_zero_default_base(true);

    // Initialize StatsLogProcessor.
    const uint64_t baseTimeNs = getElapsedRealtimeNs();
    const uint64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    const uint64_t bucketStartTimeNs = baseTimeNs + bucketSizeNs;
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    vector<vector<Puller::AtomData>> atomData;
    atomData.push_back({});
    const int maxDims = 800;

    // Initial pull to set the base.
    for (int dim = 1; dim <= maxDims + 2; dim++) {
        atomData[0].push_back({dim, 1});
    }

    // End of first bucket.
    atomData.push_back({});
    for (int dim = maxDims - 1; dim <= maxDims + 2; dim++) {
        atomData[1].push_back({dim, 3});
    }

    // End of second bucket.
    atomData.push_back({});
    for (int dim = 1; dim <= maxDims + 2; dim++) {
        atomData[2].push_back({dim, 6});
    }

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(atomData);
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(baseTimeNs, bucketStartTimeNs, config, cfgKey,
                                    {.puller = puller, .pullAtomId = atomId});

    processor->informPullAlarmFired(baseTimeNs + bucketSizeNs * 2 + 1);

    processor->informPullAlarmFired(baseTimeNs + bucketSizeNs * 3 + 1);

    optional<ConfigMetricsReportList> reports =
            getReports(*processor, baseTimeNs + bucketSizeNs * 3 + 2, cfgKey,
                       /* includeCurrentBucket */ false);

    ASSERT_NE(reports, nullopt);
    ASSERT_EQ(reports->reports_size(), 1);
    ConfigMetricsReport report = reports->reports(0);
    ASSERT_EQ(report.metrics_size(), 1);

    StatsLogReport metricReport = report.metrics(0);
    EXPECT_TRUE(metricReport.dimension_guardrail_hit());
    ASSERT_TRUE(metricReport.has_value_metrics());
    EXPECT_EQ(metricReport.value_metrics().skipped_size(), 0);
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    sortMetricDataByDimensionsValue(metricReport.value_metrics(), &valueMetrics);

    ASSERT_EQ(valueMetrics.data_size(), 2);
    {  // uid = 799
        ValueMetricData data = valueMetrics.data(0);
        EXPECT_EQ(atomId, data.dimensions_in_what().field());
        ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
        EXPECT_EQ(1 /* uid field tag */,
                  data.dimensions_in_what().value_tuple().dimensions_value(0).field());
        EXPECT_EQ(maxDims - 1 /* uid field value */,
                  data.dimensions_in_what().value_tuple().dimensions_value(0).value_int());

        ASSERT_EQ(data.bucket_info_size(), 2);
        {
            ValueBucketInfo bucket = data.bucket_info(0);
            ASSERT_EQ(bucket.values_size(), 1);
            EXPECT_THAT(bucket.values(0),
                        Property(&ValueBucketInfo::Value::has_value_long, IsTrue()));
            EXPECT_EQ(bucket.values(0).value_long(), 2);
        }

        {
            ValueBucketInfo bucket = data.bucket_info(1);
            ASSERT_EQ(bucket.values_size(), 1);
            EXPECT_THAT(bucket.values(0),
                        Property(&ValueBucketInfo::Value::has_value_long, IsTrue()));
            EXPECT_EQ(bucket.values(0).value_long(), 3);
        }
    }

    {  // uid = 800
        ValueMetricData data = valueMetrics.data(1);
        EXPECT_EQ(atomId, data.dimensions_in_what().field());
        ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
        EXPECT_EQ(1 /* uid field tag */,
                  data.dimensions_in_what().value_tuple().dimensions_value(0).field());
        EXPECT_EQ(maxDims /* uid field value */,
                  data.dimensions_in_what().value_tuple().dimensions_value(0).value_int());

        ASSERT_EQ(data.bucket_info_size(), 2);
        {
            ValueBucketInfo bucket = data.bucket_info(0);
            ASSERT_EQ(bucket.values_size(), 1);
            EXPECT_THAT(bucket.values(0),
                        Property(&ValueBucketInfo::Value::has_value_long, IsTrue()));
            EXPECT_EQ(bucket.values(0).value_long(), 2);
        }

        {
            ValueBucketInfo bucket = data.bucket_info(1);
            ASSERT_EQ(bucket.values_size(), 1);
            EXPECT_THAT(bucket.values(0),
                        Property(&ValueBucketInfo::Value::has_value_long, IsTrue()));
            EXPECT_EQ(bucket.values(0).value_long(), 3);
        }
    }
}

TEST(ValueMetricE2eTest,
                TestDimensionGuardrailHitWithZeroDefaultBaseAndConditionAndState) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfig(atomId, /* valueField = */ 2, /* dimField = */ 1,
                                             /* useCondition = */ true);
    *config.add_atom_matcher() = CreateBatteryStateNoneMatcher();
    *config.add_atom_matcher() = CreateBatteryStateUsbMatcher();
    State state;
    state.set_id(StringToId("PluggedState"));
    state.set_atom_id(util::PLUGGED_STATE_CHANGED);
    *config.add_state() = state;
    config.mutable_value_metric(0)->add_slice_by_state(state.id());
    config.mutable_value_metric(0)->set_use_zero_default_base(true);

    // Initialize StatsLogProcessor.
    const uint64_t baseTimeNs = getElapsedRealtimeNs();
    const uint64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    const uint64_t bucketStartTimeNs = baseTimeNs + bucketSizeNs;
    int uid = 12345;
    int64_t cfgId = 98765;
    ConfigKey cfgKey(uid, cfgId);
    vector<vector<Puller::AtomData>> atomData;
    atomData.push_back({});
    const int numDims = 400;

    // There is no initial pull to set the base because condition is false.
    // This pull is for condition change to true. Bucket is skipped because initial condition is
    // unknown.
    for (int dim = 1; dim <= numDims; dim++) {
        atomData[0].push_back({dim, 1});
    }

    // End of first bucket.
    atomData.push_back({});
    for (int dim = 1; dim <= numDims; dim++) {
        atomData[1].push_back({dim, 3});
    }

    // State change. For each dim, values are calculated for old state and condition timer is
    // started for new state. This doubles the number of keys in mCurrentSlicedBucket. Hence, there
    // are 804 keys total, of which the first 800 are kept.
    atomData.push_back({});
    for (int dim = 1; dim <= numDims + 2; dim++) {
        atomData[2].push_back({dim, 6});
    }

    // End of 2nd bucket.
    atomData.push_back({});
    for (int dim = 1; dim <= numDims; dim++) {
        atomData[3].push_back({dim, 10});
    }

    // Condition change to false.
    atomData.push_back({});
    for (int dim = 1; dim <= numDims * 2 + 1; dim++) {
        atomData[4].push_back({dim, 15});
    }

    // This would be end of third bucket but this pull doesn't happen since condition is false.
    atomData.push_back({});
    for (int dim = 1; dim <= numDims; dim++) {
        atomData[5].push_back({dim, 21});
    }

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(atomData);
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(baseTimeNs, bucketStartTimeNs, config, cfgKey,
                                    {.puller = puller, .pullAtomId = atomId});

    unique_ptr<LogEvent> screenOffEvent = CreateScreenStateChangedEvent(
            baseTimeNs + bucketSizeNs + 40, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    processor->informPullAlarmFired(baseTimeNs + bucketSizeNs * 2 + 1);

    unique_ptr<LogEvent> pluggedUsbEvent = CreateBatteryStateChangedEvent(
            baseTimeNs + bucketSizeNs * 2 + 10, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(pluggedUsbEvent.get());

    processor->informPullAlarmFired(baseTimeNs + bucketSizeNs * 3 + 1);

    unique_ptr<LogEvent> screenOnEvent = CreateScreenStateChangedEvent(
            baseTimeNs + bucketSizeNs * 3 + 10, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    processor->informPullAlarmFired(baseTimeNs + bucketSizeNs * 4 + 1);

    optional<ConfigMetricsReportList> reports =
            getReports(*processor, baseTimeNs + bucketSizeNs * 5 + 2, cfgKey,
                       /* includeCurrentBucket */ false);

    ASSERT_NE(reports, nullopt);
    ASSERT_EQ(reports->reports_size(), 1);
    ConfigMetricsReport report = reports->reports(0);
    ASSERT_EQ(report.metrics_size(), 1);

    StatsLogReport metricReport = report.metrics(0);
    EXPECT_TRUE(metricReport.dimension_guardrail_hit());
    ASSERT_TRUE(metricReport.has_value_metrics());
    EXPECT_EQ(metricReport.value_metrics().skipped_size(), 1);
    EXPECT_EQ(metricReport.value_metrics().skipped(0).drop_event(0).drop_reason(),
              BucketDropReason::CONDITION_UNKNOWN);
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    sortMetricDataByDimensionsValue(metricReport.value_metrics(), &valueMetrics);

    // 800 dimension + state combinations
    EXPECT_EQ(valueMetrics.data_size(), 800);

    // Verify slice_by_state atom ID
    EXPECT_THAT(valueMetrics.data(),
                Each(Property(
                        &ValueMetricData::slice_by_state,
                        ElementsAre(Property(&StateValue::atom_id, util::PLUGGED_STATE_CHANGED)))));

    // Verify dimension_in_what atom ID
    EXPECT_THAT(valueMetrics.data(), Each(Property(&ValueMetricData::dimensions_in_what,
                                                   Property(&DimensionsValue::field, atomId))));

    // Data where state = unknown
    vector<ValueMetricData> stateUnknownData;
    std::copy_if(valueMetrics.data().begin(), valueMetrics.data().end(),
                 std::back_inserter(stateUnknownData), [](const ValueMetricData& data) {
                     return data.slice_by_state_size() == 1 &&
                            data.slice_by_state(0).value() == -1 /* kStateUnknown */;
                 });
    EXPECT_EQ(stateUnknownData.size(), 400);

    vector<DimensionsValueTuple> valueTuples(stateUnknownData.size());
    std::transform(
            stateUnknownData.cbegin(), stateUnknownData.cend(), valueTuples.begin(),
            [](const ValueMetricData& data) { return data.dimensions_in_what().value_tuple(); });
    EXPECT_THAT(valueTuples, Each(Property(&DimensionsValueTuple::dimensions_value_size, 1)));

    vector<DimensionsValue> dimensionsValues(valueTuples.size());
    std::transform(valueTuples.cbegin(), valueTuples.cend(), dimensionsValues.begin(),
                   [](const DimensionsValueTuple& tuple) { return tuple.dimensions_value(0); });
    EXPECT_THAT(dimensionsValues, Each(Property(&DimensionsValue::field, 1)));

    // Verify uids 1 - 400 are present in the dimensions
    vector<testing::Matcher<DimensionsValue>> dimensionsValueMatchers(dimensionsValues.size());
    std::generate(dimensionsValueMatchers.begin(), dimensionsValueMatchers.end(), []() {
        static int uid = 1;
        return Property(&DimensionsValue::value_int, uid++);
    });
    EXPECT_THAT(dimensionsValues, ElementsAreArray(dimensionsValueMatchers));

    EXPECT_THAT(stateUnknownData, Each(Property(&ValueMetricData::bucket_info_size, 1)));
    EXPECT_THAT(stateUnknownData, Each(Property(&ValueMetricData::bucket_info,
                                                Each(Property(&ValueBucketInfo::values_size, 1)))));
    vector<ValueBucketInfo::Value> values(stateUnknownData.size());
    std::transform(stateUnknownData.cbegin(), stateUnknownData.cend(), values.begin(),
                   [](const ValueMetricData& data) { return data.bucket_info(0).values(0); });
    EXPECT_THAT(values, Each(Property(&ValueBucketInfo::Value::has_value_long, IsTrue())));

    // Value for each dimension is 6 - 3 = 3
    EXPECT_THAT(values, Each(Property(&ValueBucketInfo::Value::value_long, 3)));

    // Data where state = plugged
    vector<ValueMetricData> statePluggedData;
    std::copy_if(valueMetrics.data().begin(), valueMetrics.data().end(),
                 std::back_inserter(statePluggedData), [](const ValueMetricData& data) {
                     return data.slice_by_state_size() == 1 &&
                            data.slice_by_state(0).value() ==
                                    BatteryPluggedStateEnum::BATTERY_PLUGGED_USB;
                 });
    EXPECT_EQ(statePluggedData.size(), 400);

    valueTuples.resize(statePluggedData.size());
    std::transform(
            statePluggedData.cbegin(), statePluggedData.cend(), valueTuples.begin(),
            [](const ValueMetricData& data) { return data.dimensions_in_what().value_tuple(); });
    EXPECT_THAT(valueTuples, Each(Property(&DimensionsValueTuple::dimensions_value_size, 1)));

    dimensionsValues.resize(valueTuples.size());
    std::transform(valueTuples.cbegin(), valueTuples.cend(), dimensionsValues.begin(),
                   [](const DimensionsValueTuple& tuple) { return tuple.dimensions_value(0); });
    EXPECT_THAT(dimensionsValues, Each(Property(&DimensionsValue::field, 1)));

    // Verify uids 1 - 400 are present in the dimensions for plugged state
    dimensionsValueMatchers.resize(dimensionsValues.size());
    std::generate(dimensionsValueMatchers.begin(), dimensionsValueMatchers.end(), []() {
        static int uid = 1;
        return Property(&DimensionsValue::value_int, uid++);
    });
    EXPECT_THAT(dimensionsValues, ElementsAreArray(dimensionsValueMatchers));

    // Two buckets per dimension for state == plugged
    EXPECT_THAT(statePluggedData, Each(Property(&ValueMetricData::bucket_info_size, 2)));
    EXPECT_THAT(statePluggedData, Each(Property(&ValueMetricData::bucket_info,
                                                Each(Property(&ValueBucketInfo::values_size, 1)))));
    EXPECT_THAT(statePluggedData,
                Each(Property(&ValueMetricData::bucket_info,
                              Each(Property(&ValueBucketInfo::values,
                                            Each(Property(&ValueBucketInfo::Value::has_value_long,
                                                          IsTrue())))))));

    // 2nd bucket values
    // Value for each dimension is 10 - 6 = 4
    values.resize(statePluggedData.size());
    std::transform(statePluggedData.cbegin(), statePluggedData.cend(), values.begin(),
                   [](const ValueMetricData& data) { return data.bucket_info(0).values(0); });
    EXPECT_THAT(values, Each(Property(&ValueBucketInfo::Value::value_long, 4)));

    // 3rd bucket values
    // Value for each dimension is 15 - 10 = 5
    std::transform(statePluggedData.cbegin(), statePluggedData.cend(), values.begin(),
                   [](const ValueMetricData& data) { return data.bucket_info(1).values(0); });
    EXPECT_THAT(values, Each(Property(&ValueBucketInfo::Value::value_long, 5)));
}

TEST_WITH_FLAGS(ValueMetricE2eTest, TestPulledEvents_Async,
                REQUIRES_FLAGS_ENABLED(ACONFIG_FLAG(com::android::os::statsd::flags,
                                                    async_pulls))) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1);
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;

    ConfigKey cfgKey;
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});
    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    int startBucketNum = processor->mMetricsManagers.begin()
                                 ->second->mAllMetricProducers[0]
                                 ->getCurrentBucketNum();
    EXPECT_GT(startBucketNum, (int64_t)0);

    // When creating the config, the value metric producer should register the alarm at the
    // end of the current bucket.
    ASSERT_EQ((size_t)1, processor->mPullerManager->mReceivers.size());
    EXPECT_EQ(bucketSizeNs,
              processor->mPullerManager->mReceivers.begin()->second.front().intervalNs);
    int64_t expectedPullTimeNs =
            processor->mPullerManager->mReceivers.begin()->second.front().nextPullTimeNs;
    EXPECT_EQ(configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs, expectedPullTimeNs);

    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 55, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 65, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 75, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Pulling alarm arrives on time and reset the sequential pulling alarm.
    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum)*bucketSizeNs + 1);

    screenOnEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 2 * bucketSizeNs + 15,
                                                  android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum + 1) * bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum + 2) * bucketSizeNs + 1);

    screenOffEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 4 * bucketSizeNs + 11,
                                                   android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum + 3) * bucketSizeNs + 1);

    processor->informPullAlarmFired(configAddedTimeNs + (startBucketNum + 4) * bucketSizeNs + 1 +
                                    1);

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;

    processor->onDumpReport(cfgKey, configAddedTimeNs + 7 * bucketSizeNs + 10, getWallClockNs(),
                            false, true, ADB_DUMP, FAST, &buffer);
    EXPECT_TRUE(buffer.size() > 0);
    EXPECT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);
    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    EXPECT_TRUE(reports.reports(0).metrics(0).has_estimated_data_bytes());
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).value_metrics(), &valueMetrics);
    ASSERT_GT((int)valueMetrics.data_size(), 1);

    auto data = valueMetrics.data(0);
    EXPECT_EQ(util::SUBSYSTEM_SLEEP_STATE, data.dimensions_in_what().field());
    ASSERT_EQ(1, data.dimensions_in_what().value_tuple().dimensions_value_size());
    EXPECT_EQ(1 /* subsystem name field */,
              data.dimensions_in_what().value_tuple().dimensions_value(0).field());
    EXPECT_FALSE(data.dimensions_in_what().value_tuple().dimensions_value(0).value_str().empty());
    // We have 4 buckets, the first one was incomplete since the condition was unknown.
    ASSERT_EQ(4, data.bucket_info_size());

    ValidateValueBucket(data.bucket_info(0),
                        configAddedTimeNs + (startBucketNum - 1) * bucketSizeNs,
                        configAddedTimeNs + (startBucketNum)*bucketSizeNs, {900}, bucketSizeNs, -1);
    ValidateValueBucket(data.bucket_info(1), configAddedTimeNs + (startBucketNum)*bucketSizeNs,
                        configAddedTimeNs + (startBucketNum + 1) * bucketSizeNs, {1100}, 15, -1);

    ValidateValueBucket(
            data.bucket_info(2), configAddedTimeNs + (startBucketNum + 2) * bucketSizeNs,
            configAddedTimeNs + (startBucketNum + 3) * bucketSizeNs, {1500}, bucketSizeNs - 11, -1);

    ValidateValueBucket(
            data.bucket_info(3), configAddedTimeNs + (startBucketNum + 3) * bucketSizeNs,
            configAddedTimeNs + (startBucketNum + 4) * bucketSizeNs, {1700}, bucketSizeNs, -1);

    valueMetrics = reports.reports(0).metrics(0).value_metrics();
    ASSERT_EQ(2, valueMetrics.skipped_size());

    StatsLogReport::SkippedBuckets skipped = valueMetrics.skipped(0);
    EXPECT_EQ(BucketDropReason::CONDITION_UNKNOWN, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 2 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 3 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());

    skipped = valueMetrics.skipped(1);
    EXPECT_EQ(BucketDropReason::NO_DATA, skipped.drop_event(0).drop_reason());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 5 * bucketSizeNs)),
              skipped.start_bucket_elapsed_nanos());
    EXPECT_EQ(MillisToNano(NanoToMillis(baseTimeNs + 6 * bucketSizeNs)),
              skipped.end_bucket_elapsed_nanos());
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/false);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base
    int64_t bucketStartTimeNs = configAddedTimeNs;                  // first bucket starts here

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull at boot (configAddedTimeNs)
    pullData.push_back({{1, 100}});  // uid=1, value=100

    // Pull at end of Bucket 1 (configAddedTimeNs + bucketSizeNs)
    pullData.push_back({{1, 250}});  // uid=1, value=250

    // Pull at end of Bucket 2 (configAddedTimeNs + 2 * bucketSizeNs)
    pullData.push_back({{1, 400}});  // uid=1, value=400

    // Pull at end of Bucket 3 (configAddedTimeNs + 3 * bucketSizeNs)
    pullData.push_back({{1, 550}});  // uid=1, value=550

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial state to SCREEN_OFF at configAddedTimeNs.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Pull alarm fires at end of Bucket 1.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // Pull alarm fires at end of Bucket 2.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // State changes to SCREEN_ON at configAddedTimeNs + 2 * bucketSizeNs + 2 * 60 * NS_PER_SEC (2
    // mins into Bucket 3) This should NOT trigger a pull.
    auto screenOnEvent = CreateScreenStateChangedEvent(
            configAddedTimeNs + 2 * bucketSizeNs + 2 * 60 * NS_PER_SEC,
            android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // Pull alarm fires at end of Bucket 3.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    // Dump report.
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, configAddedTimeNs + 3 * bucketSizeNs + 10, false, true,
                            ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(buffer.size() > 0);

    ConfigMetricsReportList reports;
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);
    backfillStartEndTimestamp(&reports);

    ASSERT_EQ(1, reports.reports_size());
    ASSERT_EQ(1, reports.reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports.reports(0).metrics(0).value_metrics();

    // We expect 2 slices (SCREEN_OFF and SCREEN_ON).

    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 2);

    EXPECT_THAT(valueMetrics.skipped(), IsEmpty());

    // Slice 0: SCREEN_OFF (123)
    EXPECT_THAT(sortedMetrics.data(0),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123), IsValueLong(250),
                      IsConditionTrueNs(bucketSizeNs),  // Bucket 1 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs, configAddedTimeNs + bucketSizeNs),
                      IsValueLong(400, 1),
                      IsConditionTrueNs(bucketSizeNs, 1),  // Bucket 2 (index 1 in report)
                      IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                         configAddedTimeNs + 2 * bucketSizeNs, 1)));

    // Slice 1: SCREEN_ON (321)
    EXPECT_THAT(sortedMetrics.data(1),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321), IsValueLong(550),
                      IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 3 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs + 2 * bucketSizeNs,
                                         configAddedTimeNs + 3 * bucketSizeNs)));
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState_WithCondition) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/true);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base
    int64_t bucketStartTimeNs = configAddedTimeNs;

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull 0 (at T=10m, startup condition change): value=100
    pullData.push_back({{1, 100}});

    // Pull 1 (at T=15m, alarm): value=150
    pullData.push_back({{1, 150}});

    // Pull 2 (at T=17m, condition change to false): value=200
    pullData.push_back({{1, 200}});

    // Pull 3 (at T=19m, condition change to true): value=250
    pullData.push_back({{1, 250}});

    // Pull 4 (at T=20m, alarm): value=300
    pullData.push_back({{1, 300}});

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial state to SCREEN_OFF at configAddedTimeNs.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Initial condition is True (unplugged) by posting BatterySaverOff event
    // (meaning plugged=none).
    auto pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());

    // Pull alarm fires at end of Bucket 1 (T=15m).
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // Condition changes to False (Plugged in) at T=17m. Triggers Pull 2. State is SCREEN_OFF.
    auto pluggedUsbEvent =
            CreateBatteryStateChangedEvent(configAddedTimeNs + bucketSizeNs + 2 * 60 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(pluggedUsbEvent.get());

    // State changes to SCREEN_ON at T=18m. (No pull).
    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + bucketSizeNs + 3 * 60 * NS_PER_SEC,
                                          android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // Condition changes to True (Unplugged) at T=19m. Pull 3 (ignored for aggregation). State is
    // SCREEN_ON.
    pluggedNoneEvent =
            CreateBatteryStateChangedEvent(configAddedTimeNs + bucketSizeNs + 4 * 60 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());

    // Pull alarm fires at end of Bucket 2 (T=20m).
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // Dump report.
    auto reports = getReports(*processor, configAddedTimeNs + 2 * bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    // We expect 2 slices (SCREEN_OFF and SCREEN_ON).
    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 2);

    EXPECT_THAT(valueMetrics.skipped(),
                ElementsAre(IsSkippedBucket(
                        MillisToNano(NanoToMillis(configAddedTimeNs)),
                        MillisToNano(NanoToMillis(configAddedTimeNs + bucketSizeNs)),
                        BucketDropReason::CONDITION_UNKNOWN)));

    // Slice 0: SCREEN_OFF (123)
    // Bucket 1: skipped (condition changed kUnknown -> kTrue at T=10m)
    // Bucket 2: value 200 (from Pull 2 at T=17m), condition_true 2m (15m-17m)
    EXPECT_THAT(sortedMetrics.data(0),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123), IsValueLong(200),
                      IsConditionTrueNs(2 * 60 * NS_PER_SEC),  // Bucket 2 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                         configAddedTimeNs + 2 * bucketSizeNs)));

    // Slice 1: SCREEN_ON (321)
    // Bucket 1: no data
    // Bucket 2: value 300 (from Pull 4 at T=20m, Pull 3 at T=19m is ignored), condition_true 1m
    // (19m-20m)
    EXPECT_THAT(sortedMetrics.data(1),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321), IsValueLong(300),
                      IsConditionTrueNs(1 * 60 * NS_PER_SEC),  // Bucket 2 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                         configAddedTimeNs + 2 * bucketSizeNs)));
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState_WithActivation) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/false);

    // Add activation to config.
    auto batterySaverStartMatcher = CreateBatterySaverModeStartAtomMatcher();
    *config.add_atom_matcher() = batterySaverStartMatcher;

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base
    int64_t bucketStartTimeNs = configAddedTimeNs;

    const int64_t ttlNs = 2 * bucketSizeNs;  // 10 mins TTL
    auto metric_activation = config.add_metric_activation();
    metric_activation->set_metric_id(metricId);
    metric_activation->set_activation_type(ACTIVATE_IMMEDIATELY);
    auto event_activation = metric_activation->add_event_activation();
    event_activation->set_atom_matcher_id(batterySaverStartMatcher.id());
    event_activation->set_ttl_seconds(ttlNs / 1000000000);

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull 0 (at T=17m, startup activation): value=100 (ignored for aggregation)
    pullData.push_back({{1, 100}});

    // Pull 1 (at T=20m, alarm): value=150
    pullData.push_back({{1, 150}});

    // Pull 2 (at T=25m, alarm): value=200
    pullData.push_back({{1, 200}});

    // Pull 3 (at T=27m, deactivation): value=250 (aggregated)
    pullData.push_back({{1, 250}});

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial state to SCREEN_OFF at configAddedTimeNs.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Pull alarm fires at end of Bucket 1 (T=15m). No pull because inactive.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // Activate the metric at T=17m. Pull 0 (ignored for aggregation). State is SCREEN_OFF.
    auto batterySaverOnEvent =
            CreateBatterySaverOnEvent(configAddedTimeNs + bucketSizeNs + 2 * 60 * NS_PER_SEC);
    processor->OnLogEvent(batterySaverOnEvent.get());

    // Pull alarm fires at end of Bucket 2 (T=20m). Pull 1. State is SCREEN_OFF.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // State changes to SCREEN_ON at T=22m. (No pull).
    auto screenOnEvent = CreateScreenStateChangedEvent(
            configAddedTimeNs + 2 * bucketSizeNs + 2 * 60 * NS_PER_SEC,
            android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // Pull alarm fires at end of Bucket 3 (T=25m). Pull 2. State is SCREEN_ON.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    // Activation expires at T=27m (17m + 10m TTL). Triggers Pull 3. State is SCREEN_ON.
    auto deactivationEvent = CreateScreenBrightnessChangedEvent(
            configAddedTimeNs + 3 * bucketSizeNs + 2 * 60 * NS_PER_SEC + 1, 50);
    processor->OnLogEvent(deactivationEvent.get());

    // Dump report.
    auto reports = getReports(*processor, configAddedTimeNs + 4 * bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    // We expect 2 slices (SCREEN_OFF and SCREEN_ON).
    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 2);

    EXPECT_THAT(valueMetrics.skipped(), IsEmpty());

    // Slice 0: SCREEN_OFF (123)
    // Bucket 2: value 150 (from Pull 1 at T=20m, Pull 0 at T=17m is ignored), condition_true 3m
    // (17m-20m)
    EXPECT_THAT(sortedMetrics.data(0),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123), IsValueLong(150),
                      IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 2 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                         configAddedTimeNs + 2 * bucketSizeNs)));

    // Slice 1: SCREEN_ON (321)
    // Bucket 3: value 200 (from Pull 2 at 25m), condition_true 3m (22m-25m)
    // Bucket 4: value 250 (from Pull 3 at 27m), condition_true 2m (25m-27m)
    EXPECT_THAT(
            sortedMetrics.data(1),
            AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321), IsValueLong(200),
                  IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 3 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs + 2 * bucketSizeNs,
                                     configAddedTimeNs + 3 * bucketSizeNs),
                  IsValueLong(250, 1),
                  IsConditionTrueNs(2 * 60 * NS_PER_SEC + 1, 1),  // Bucket 4 (index 1 in report)
                  IsBucketStartEndNs(
                          MillisToNano(NanoToMillis(configAddedTimeNs + 3 * bucketSizeNs)),
                          MillisToNano(NanoToMillis(configAddedTimeNs + 3 * bucketSizeNs +
                                                    2 * 60 * NS_PER_SEC)),
                          1)));
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState_WithConditionAndActivation) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/true);

    // Add activation to config.
    auto batterySaverStartMatcher = CreateBatterySaverModeStartAtomMatcher();
    *config.add_atom_matcher() = batterySaverStartMatcher;

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base
    int64_t bucketStartTimeNs = configAddedTimeNs;

    const int64_t ttlNs = 2 * bucketSizeNs;  // 10 mins TTL
    auto metric_activation = config.add_metric_activation();
    metric_activation->set_metric_id(metricId);
    metric_activation->set_activation_type(ACTIVATE_IMMEDIATELY);
    auto event_activation = metric_activation->add_event_activation();
    event_activation->set_atom_matcher_id(batterySaverStartMatcher.id());
    event_activation->set_ttl_seconds(ttlNs / 1000000000);

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull 0 (at T=17m, startup activation): value=100 (ignored for aggregation)
    pullData.push_back({{1, 100}});

    // Pull 1 (at T=18m, condition change to False): value=120 (aggregated)
    pullData.push_back({{1, 120}});

    // Pull 2 (at T=22m, condition change to True): value=150 (ignored for aggregation)
    pullData.push_back({{1, 150}});

    // Pull 3 (at T=25m, alarm): value=200 (aggregated)
    pullData.push_back({{1, 200}});

    // Pull 4 (at T=27m, deactivation): value=250 (aggregated)
    pullData.push_back({{1, 250}});

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial state to SCREEN_OFF at configAddedTimeNs.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // Initial condition is True (unplugged)
    auto pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());

    // Pull alarm fires at end of Bucket 1 (T=15m). No pull because inactive.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // Activate the metric at T=17m. Pull 0 (ignored for aggregation). State is SCREEN_OFF.
    auto batterySaverOnEvent =
            CreateBatterySaverOnEvent(configAddedTimeNs + bucketSizeNs + 2 * 60 * NS_PER_SEC);
    processor->OnLogEvent(batterySaverOnEvent.get());

    // Condition changes to False at T=18m. Triggers Pull 1. State is SCREEN_OFF.
    auto pluggedUsbEvent =
            CreateBatteryStateChangedEvent(configAddedTimeNs + bucketSizeNs + 3 * 60 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(pluggedUsbEvent.get());

    // Pull alarm fires at end of Bucket 2 (T=20m). No pull because condition is false.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // State changes to SCREEN_ON at T=21m. (No pull).
    auto screenOnEvent = CreateScreenStateChangedEvent(
            configAddedTimeNs + 2 * bucketSizeNs + 1 * 60 * NS_PER_SEC,
            android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // Condition changes to True at T=22m. Triggers Pull 2 (ignored for aggregation). State is
    // SCREEN_ON.
    pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + 2 * bucketSizeNs + 2 * 60 * NS_PER_SEC,
            BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(pluggedNoneEvent.get());

    // Pull alarm fires at end of Bucket 3 (T=25m). Pull 3. State is SCREEN_ON.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    // Activation expires at T=27m (17m + 10m TTL). Triggers Pull 4. State is SCREEN_ON.
    auto deactivationEvent = CreateScreenBrightnessChangedEvent(
            configAddedTimeNs + 3 * bucketSizeNs + 2 * 60 * NS_PER_SEC + 1, 50);
    processor->OnLogEvent(deactivationEvent.get());

    // Dump report.
    auto reports = getReports(*processor, configAddedTimeNs + 4 * bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    // We expect 2 slices (SCREEN_OFF and SCREEN_ON).
    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 2);

    EXPECT_THAT(valueMetrics.skipped(), IsEmpty());

    // Slice 0: SCREEN_OFF (123)
    // Bucket 2: value 120 (from Pull 1 at 18m), condition_true 1m (17m-18m)
    EXPECT_THAT(sortedMetrics.data(0),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123), IsValueLong(120),
                      IsConditionTrueNs(1 * 60 * NS_PER_SEC),  // Bucket 2 (index 0 in report)
                      IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                         configAddedTimeNs + 2 * bucketSizeNs)));

    // Slice 1: SCREEN_ON (321)
    // Bucket 3: value 200 (from Pull 3 at 25m), condition_true 3m (22m-25m)
    // Bucket 4: value 250 (from Pull 4 at 27m), condition_true 2m (25m-27m)
    EXPECT_THAT(
            sortedMetrics.data(1),
            AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321), IsValueLong(200),
                  IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 3 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs + 2 * bucketSizeNs,
                                     configAddedTimeNs + 3 * bucketSizeNs),
                  IsValueLong(250, 1),
                  IsConditionTrueNs(2 * 60 * NS_PER_SEC + 1, 1),  // Bucket 4 (index 1 in report)
                  IsBucketStartEndNs(
                          MillisToNano(NanoToMillis(configAddedTimeNs + 3 * bucketSizeNs)),
                          MillisToNano(NanoToMillis(configAddedTimeNs + 3 * bucketSizeNs +
                                                    2 * 60 * NS_PER_SEC)),
                          1)));
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState_WithStateLinks) {
    const int atomId = 10'000;
    int64_t metricId = 123456;

    StatsdConfig config;
    config.add_default_pull_packages("AID_ROOT");

    auto pulledAtomMatcher = CreateSimpleAtomMatcher("TestMatcher", atomId);
    *config.add_atom_matcher() = pulledAtomMatcher;

    auto uidProcessState = CreateUidProcessState();
    *config.add_state() = uidProcessState;

    ValueMetric valueMetric = createValueMetric(
            "ValueMetric", pulledAtomMatcher, 2 /* value field */, nullopt, {uidProcessState.id()});
    valueMetric.set_id(metricId);
    valueMetric.set_bucket(FIVE_MINUTES);
    valueMetric.set_use_diff(false);
    *valueMetric.mutable_dimensions_in_what() = CreateDimensions(atomId, {1 /* uid */});

    MetricStateLink* stateLink = valueMetric.add_state_link();
    stateLink->set_state_atom_id(UID_PROCESS_STATE_ATOM_ID);
    auto fieldsInWhat = stateLink->mutable_fields_in_what();
    *fieldsInWhat = CreateDimensions(atomId, {1 /* uid */});
    auto fieldsInState = stateLink->mutable_fields_in_state();
    *fieldsInState = CreateDimensions(UID_PROCESS_STATE_ATOM_ID, {1 /* uid */});

    *config.add_value_metric() = valueMetric;

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull 0 (at T=10m, boot): uid 1001 -> 100, uid 1002 -> 200
    pullData.push_back({{1001, 100}, {1002, 200}});

    // Pull 1 (at T=15m, alarm): uid 1001 -> 250, uid 1002 -> 450
    pullData.push_back({{1001, 250}, {1002, 450}});

    // Pull 2 (at T=20m, alarm): uid 1001 -> 400, uid 1002 -> 700
    pullData.push_back({{1001, 400}, {1002, 700}});

    // Pull 3 (at T=25m, alarm): uid 1001 -> 550, uid 1002 -> 950
    pullData.push_back({{1001, 550}, {1002, 950}});

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial states at configAddedTimeNs (T=10m)
    auto stateEvent1 = CreateUidProcessStateChangedEvent(
            configAddedTimeNs, 1001,
            android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_FOREGROUND);
    auto stateEvent2 = CreateUidProcessStateChangedEvent(
            configAddedTimeNs, 1002,
            android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_BACKGROUND);
    processor->OnLogEvent(stateEvent1.get());
    processor->OnLogEvent(stateEvent2.get());

    // Pull alarm fires at end of Bucket 1 (T=15m). Pull 0.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // State changes for 1001 at T=17m (2m into Bucket 2)
    auto stateEvent3 = CreateUidProcessStateChangedEvent(
            configAddedTimeNs + bucketSizeNs + 2 * 60 * NS_PER_SEC, 1001,
            android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_BACKGROUND);
    processor->OnLogEvent(stateEvent3.get());

    // Pull alarm fires at end of Bucket 2 (T=20m). Pull 1.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * bucketSizeNs + 1);

    // State changes for 1002 at T=22m (2m into Bucket 3)
    auto stateEvent4 = CreateUidProcessStateChangedEvent(
            configAddedTimeNs + 2 * bucketSizeNs + 2 * 60 * NS_PER_SEC, 1002,
            android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_FOREGROUND);
    processor->OnLogEvent(stateEvent4.get());

    // Pull alarm fires at end of Bucket 3 (T=25m). Pull 2.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * bucketSizeNs + 1);

    // Dump report.
    auto reports = getReports(*processor, configAddedTimeNs + 3 * bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    // We expect 4 slices.
    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 4);

    EXPECT_THAT(valueMetrics.skipped(), IsEmpty());

    // Slice 0: uid=1001, state=FG (1005)
    // Bucket 1: value 250, timer 5m
    ASSERT_EQ(sortedMetrics.data(0).bucket_info_size(), 1);
    EXPECT_THAT(
            sortedMetrics.data(0),
            AllOf(WithDimensionInWhatIntValue(0, 1001), WithSliceByState(0, 1005), IsValueLong(250),
                  IsConditionTrueNs(bucketSizeNs),  // Bucket 1 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs, configAddedTimeNs + bucketSizeNs)));

    // Slice 1: uid=1001, state=BG (1006)
    // Bucket 2: value 400, timer 3m (17m-20m)
    // Bucket 3: value 550, timer 5m (20m-25m)
    ASSERT_EQ(sortedMetrics.data(1).bucket_info_size(), 2);
    EXPECT_THAT(
            sortedMetrics.data(1),
            AllOf(WithDimensionInWhatIntValue(0, 1001), WithSliceByState(0, 1006), IsValueLong(400),
                  IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 2 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                     configAddedTimeNs + 2 * bucketSizeNs),
                  IsValueLong(550, 1),
                  IsConditionTrueNs(bucketSizeNs, 1),  // Bucket 3 (index 1 in report)
                  IsBucketStartEndNs(configAddedTimeNs + 2 * bucketSizeNs,
                                     configAddedTimeNs + 3 * bucketSizeNs, 1)));

    // Slice 2: uid=1002, state=FG (1005)
    // Bucket 3: value 950, timer 3m (22m-25m)
    ASSERT_EQ(sortedMetrics.data(2).bucket_info_size(), 1);
    EXPECT_THAT(
            sortedMetrics.data(2),
            AllOf(WithDimensionInWhatIntValue(0, 1002), WithSliceByState(0, 1005), IsValueLong(950),
                  IsConditionTrueNs(3 * 60 * NS_PER_SEC),  // Bucket 3 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs + 2 * bucketSizeNs,
                                     configAddedTimeNs + 3 * bucketSizeNs)));

    // Slice 3: uid=1002, state=BG (1006)
    // Bucket 1: value 450, timer 5m
    // Bucket 2: value 700, timer 5m
    ASSERT_EQ(sortedMetrics.data(3).bucket_info_size(), 2);
    EXPECT_THAT(
            sortedMetrics.data(3),
            AllOf(WithDimensionInWhatIntValue(0, 1002), WithSliceByState(0, 1006), IsValueLong(450),
                  IsConditionTrueNs(bucketSizeNs),  // Bucket 1 (index 0 in report)
                  IsBucketStartEndNs(configAddedTimeNs, configAddedTimeNs + bucketSizeNs),
                  IsValueLong(700, 1),
                  IsConditionTrueNs(bucketSizeNs, 1),  // Bucket 2 (index 1 in report)
                  IsBucketStartEndNs(configAddedTimeNs + bucketSizeNs,
                                     configAddedTimeNs + 2 * bucketSizeNs, 1)));
}

TEST(ValueMetricE2eTest, TestPulledValueMetric_NoDiff_SliceByState_WithAppUpgrade) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/false);
    config.mutable_value_metric(0)->set_split_bucket_for_app_upgrade(true);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // 10 mins after base

    // Puller data setup
    vector<vector<Puller::AtomData>> pullData;

    // Pull 0 (at T=10m, startup boot): value=100 (ignored)
    pullData.push_back({{1, 100}});

    // Pull 1 (at T=12m, app upgrade): value=150 (aggregated in Bucket 1)
    pullData.push_back({{1, 150}});

    // Pull 2 (at T=15m, alarm): value=200 (aggregated in Bucket 2)
    pullData.push_back({{1, 200}});

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    ConfigKey cfgKey(123, 456);
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.asyncTaskQueue = queue,
                                              .pullerManager = pullerManager,
                                              .puller = puller,
                                              .pullAtomId = atomId,
                                              .globalStateManager = globalStateManager});

    // Set initial state to SCREEN_OFF at configAddedTimeNs.
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // App upgrade at T=12m. Triggers Pull 1.
    const int64_t appUpgradeTimeNs = configAddedTimeNs + 2 * 60 * NS_PER_SEC;
    processor->notifyAppUpgrade(appUpgradeTimeNs, "appName", 1000 /* uid */, 2 /* version */);

    // Pull alarm fires at end of Bucket 1 (which was split, so now it is end of Bucket 2) at T=15m.
    // Triggers Pull 2.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    // Dump report.
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    // We expect 1 slice (SCREEN_OFF).
    StatsLogReport::ValueMetricDataWrapper sortedMetrics;
    sortMetricDataByDimensionsValue(valueMetrics, &sortedMetrics);

    ASSERT_EQ(sortedMetrics.data_size(), 1);

    // Slice 0: SCREEN_OFF (123)
    // Bucket 1 (10m-12m): value 150 (Pull 0 ignored, Pull 1 aggregated), condition_true 2m
    // Bucket 2 (12m-15m): value 200 (Pull 2 aggregated), condition_true 3m
    ASSERT_EQ(sortedMetrics.data(0).bucket_info_size(), 2);
    EXPECT_THAT(valueMetrics.skipped(), IsEmpty());

    EXPECT_THAT(sortedMetrics.data(0),
                AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123), IsValueLong(150),
                      IsConditionTrueNs(2 * 60 * NS_PER_SEC),  // Bucket 1 (index 0 in report)
                      IsBucketStartEndNs(MillisToNano(NanoToMillis(configAddedTimeNs)),
                                         MillisToNano(NanoToMillis(appUpgradeTimeNs))),
                      IsValueLong(200, 1),
                      IsConditionTrueNs(3 * 60 * NS_PER_SEC, 1),  // Bucket 2 (index 1 in report)
                      IsBucketStartEndNs(
                              MillisToNano(NanoToMillis(appUpgradeTimeNs)),
                              MillisToNano(NanoToMillis(configAddedTimeNs + bucketSizeNs)), 1)));
}

#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif

TEST(ValueMetricE2eTest, TestPeriodicPulling) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1, /*useCondition=*/false);
    config.mutable_value_metric(0)->set_bucket(ONE_HOUR);
    config.mutable_value_metric(0)->set_pull_interval(TEN_MINUTES);
    config.mutable_value_metric(0)->set_use_diff(false);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;  // T+10m
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;
    int64_t pullIntervalNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).pull_interval()) * 1000000;

    ConfigKey cfgKey;
    auto puller = SharedRefBase::make<FakeSubsystemSleepCallback>();
    // Create processor. For non-diff non-sliced metrics, no startup pull is triggered.
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = puller, .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});

    // T+20m (Pull 1: values [101, 102])
    processor->informPullAlarmFired(configAddedTimeNs + pullIntervalNs + 1);
    // T+30m (Pull 2: values [401, 402])
    processor->informPullAlarmFired(configAddedTimeNs + 2 * pullIntervalNs + 1);
    // T+40m (Pull 3: values [901, 902])
    processor->informPullAlarmFired(configAddedTimeNs + 3 * pullIntervalNs + 1);
    // T+50m (Pull 4: values [1601, 1602])
    processor->informPullAlarmFired(configAddedTimeNs + 4 * pullIntervalNs + 1);
    // T+60m (Pull 5: values [2501, 2502])
    processor->informPullAlarmFired(configAddedTimeNs + 5 * pullIntervalNs + 1);

    // Dump report at T+70m + 1. Since includeCurrentBucket is false, it will only
    // return the first completed bucket (which ended at T+60m).
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 1, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport metricReport = reports->reports(0).metrics(0);
    EXPECT_EQ(metricId, metricReport.metric_id());
    EXPECT_TRUE(metricReport.has_value_metrics());

    auto valueMetrics = metricReport.value_metrics();
    // The first bucket starts when config is added (T+10m) and ends at T+60m (aligned to time
    // base). So the expected duration is 50 minutes.
    int64_t expectedStartNs = MillisToNano(NanoToMillis(configAddedTimeNs));
    int64_t expectedEndNs = expectedStartNs + 50 * 60 * NS_PER_SEC;

    // Subsystem 1: Sum(Pull 1..5) = 101 + 401 + 901 + 1601 + 2501 = 5505
    // Subsystem 2: Sum(Pull 1..5) = 102 + 402 + 902 + 1602 + 2502 = 5510
    EXPECT_THAT(
            valueMetrics.data(),
            UnorderedElementsAre(
                    AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_1"), IsValueLong(5505),
                          IsBucketStartEndNs(expectedStartNs, expectedEndNs)),
                    AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_2"), IsValueLong(5510),
                          IsBucketStartEndNs(expectedStartNs, expectedEndNs))));
}

TEST(ValueMetricE2eTest, TestPeriodicPullingWithCondition) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1, /*useCondition=*/true);
    config.mutable_value_metric(0)->set_bucket(ONE_HOUR);
    config.mutable_value_metric(0)->set_pull_interval(TEN_MINUTES);
    config.mutable_value_metric(0)->set_use_diff(false);
    ASSERT_EQ(config.predicate_size(), 1);
    ASSERT_EQ(config.predicate(0).id(), StringToId("ScreenIsOff"));
    config.mutable_predicate(0)->mutable_simple_predicate()->set_initial_value(
            SimplePredicate_InitialValue_FALSE);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;  // T+10m
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;
    int64_t pullIntervalNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).pull_interval()) * 1000000;

    ConfigKey cfgKey;
    auto puller = SharedRefBase::make<FakeSubsystemSleepCallback>();
    // Startup pull at T+10m is skipped because condition is initially FALSE (ScreenIsOff
    // initial=FALSE).
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = puller, .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});

    // Set screen to ON at T+10m + 10ns (Condition is FALSE).
    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs + 10, android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // T+20m: Alarm fires. Condition is FALSE. Pull is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + pullIntervalNs + 1);

    // T+25m: Screen changes to OFF (Condition -> TRUE).
    // For non-diff non-sliced metrics, we do NOT pull on FALSE -> TRUE transition.
    auto screenOffEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 15 * 60 * NS_PER_SEC,
                                                        android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenOffEvent.get());

    // T+30m: Alarm fires. Condition is TRUE. Pull happens (Pull 1: values [101, 102]) and is
    // aggregated.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * pullIntervalNs + 1);

    // T+35m: Screen changes to ON (Condition -> FALSE).
    // Triggers transition pull (Pull 2: values [401, 402]) which is aggregated to close the active
    // period.
    screenOnEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 25 * 60 * NS_PER_SEC,
                                                  android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenOnEvent.get());

    // T+40m: Alarm fires. Condition is FALSE. Pull is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * pullIntervalNs + 1);
    // T+50m: Alarm fires. Condition is FALSE. Pull is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 4 * pullIntervalNs + 1);
    // T+60m: Alarm fires. Condition is FALSE. Pull is skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 5 * pullIntervalNs + 1);

    // Dump report at T+70m + 1. First bucket ends at T+60m (duration 50m from T+10m).
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 1, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport metricReport = reports->reports(0).metrics(0);

    auto valueMetrics = metricReport.value_metrics();
    int64_t expectedStartNs = MillisToNano(NanoToMillis(configAddedTimeNs));
    int64_t expectedEndNs = expectedStartNs + 50 * 60 * NS_PER_SEC;

    // Condition was TRUE from T+25m to T+35m (10 minutes).
    // Aggregated pulls: Pull 1 (T+30m: 101) + Pull 2 (T+35m: 401) = 502 (Subsystem 1).
    //                   Pull 1 (T+30m: 102) + Pull 2 (T+35m: 402) = 504 (Subsystem 2).
    EXPECT_THAT(
            valueMetrics.data(),
            UnorderedElementsAre(AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_1"),
                                       IsValueLong(502), IsConditionTrueNs(10 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs)),
                                 AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_2"),
                                       IsValueLong(504), IsConditionTrueNs(10 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs))));
}

TEST(ValueMetricE2eTest, TestPeriodicPullingWithStateSlicing) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/false);
    config.mutable_value_metric(0)->set_bucket(ONE_HOUR);
    config.mutable_value_metric(0)->set_pull_interval(TEN_MINUTES);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000LL;
    int64_t pullIntervalNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).pull_interval()) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // T+10m

    vector<vector<Puller::AtomData>> pullData;
    pullData.push_back(
            {{1, 50}});  // Startup pull at T+10m (Pull 0). Ignored for aggregation (init slice).
    pullData.push_back({{1, 100}});  // T+20m (Pull 1)
    pullData.push_back({{1, 150}});  // T+30m (Pull 2)
    pullData.push_back({{1, 200}});  // T+40m (Pull 3)
    pullData.push_back({{1, 250}});  // T+50m (Pull 4)
    pullData.push_back({{1, 300}});  // T+60m (Pull 5)

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    ConfigKey cfgKey(123, 456);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.puller = puller, .pullAtomId = atomId});

    // Set initial screen state to OFF (123) at T+10m.
    auto screenEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenEvent.get());

    // T+20m: Alarm fires. Pull 1 (value 100) happens under State OFF (123).
    processor->informPullAlarmFired(configAddedTimeNs + pullIntervalNs + 1);

    // T+30m: Alarm fires. Pull 2 (value 150) happens under State OFF (123).
    processor->informPullAlarmFired(configAddedTimeNs + 2 * pullIntervalNs + 1);

    // T+35m (configAddedTimeNs + 25m): Screen changes to ON (321).
    // Since use_diff is false, it does NOT pull on state change.
    screenEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 25 * 60 * NS_PER_SEC,
                                                android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenEvent.get());

    // T+40m: Alarm fires. Pull 3 (value 200) happens under State ON (321).
    processor->informPullAlarmFired(configAddedTimeNs + 3 * pullIntervalNs + 1);

    // T+50m: Alarm fires. Pull 4 (value 250) happens under State ON (321).
    processor->informPullAlarmFired(configAddedTimeNs + 4 * pullIntervalNs + 1);

    // T+55m (configAddedTimeNs + 45m): Screen changes to OFF (123). No pull.
    screenEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 45 * 60 * NS_PER_SEC,
                                                android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenEvent.get());

    // T+60m: Alarm fires. Pull 5 (value 300) happens under State OFF (123).
    processor->informPullAlarmFired(configAddedTimeNs + 5 * pullIntervalNs + 1);

    // Dump report at T+70m + 10. First bucket ends at T+60m (duration 50m).
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    int64_t expectedStartNs = MillisToNano(NanoToMillis(configAddedTimeNs));
    int64_t expectedEndNs = expectedStartNs + 50 * 60 * NS_PER_SEC;

    // State OFF (123): Pull 1 (100) + Pull 2 (150) + Pull 5 (300) = 550.
    // State ON (321): Pull 3 (200) + Pull 4 (250) = 450.
    EXPECT_THAT(
            valueMetrics.data(),
            UnorderedElementsAre(AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123),
                                       IsValueLong(550), IsConditionTrueNs(30 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs)),
                                 AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321),
                                       IsValueLong(450), IsConditionTrueNs(20 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs))));
}

TEST(ValueMetricE2eTest, TestPeriodicPullingWithConditionAndStateSlicing) {
    const int atomId = 10'000;
    StatsdConfig config = CreateStatsdConfigWithStatesNoDiff(atomId, /*useCondition=*/true);
    config.mutable_value_metric(0)->set_bucket(ONE_HOUR);
    config.mutable_value_metric(0)->set_pull_interval(TEN_MINUTES);
    config.mutable_predicate(0)->mutable_simple_predicate()->set_initial_value(
            SimplePredicate_InitialValue_FALSE);

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t bucketSizeNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000LL;
    int64_t pullIntervalNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).pull_interval()) * 1000000LL;
    int64_t configAddedTimeNs = baseTimeNs + 10 * 60 * NS_PER_SEC;  // T+10m

    // Puller values. Only actual pulls consume these.
    vector<vector<Puller::AtomData>> pullData;
    pullData.push_back({{1, 100}});  // T+25m (Pull 0). State 123 (init).
    pullData.push_back({{1, 150}});  // T+30m (Pull 1). State 123. Aggregated.
    pullData.push_back({{1, 200}});  // T+35m (Pull 2). State 123. Aggregated.
    pullData.push_back({{1, 250}});  // T+55m (Pull 3). State 321 (init).
    pullData.push_back({{1, 300}});  // T+60m (Pull 4). State 321. Aggregated.

    shared_ptr<Puller> puller = SharedRefBase::make<Puller>(pullData);

    ConfigKey cfgKey(123, 456);
    auto processor = CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                             {.puller = puller, .pullAtomId = atomId});

    // Set initial screen state to OFF (123) at T+10m.
    auto screenEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenEvent.get());

    // Set battery plugged in USB (Condition -> FALSE) at T+10m + 10ns.
    auto batteryEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs + 10, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(batteryEvent.get());

    // T+20m (configAddedTimeNs + 10m): Alarm fires. Condition is FALSE. Skipped.
    processor->informPullAlarmFired(configAddedTimeNs + pullIntervalNs + 1);

    // T+25m (configAddedTimeNs + 15m): Battery unplugged (Condition -> TRUE).
    // Triggers transition pull (Pull 0: value 100) under State OFF (123). Ignored (init slice).
    batteryEvent = CreateBatteryStateChangedEvent(configAddedTimeNs + 15 * 60 * NS_PER_SEC,
                                                  BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(batteryEvent.get());

    // T+30m: Alarm fires. Condition is TRUE. Pull 1 (value 150) under State OFF (123). Aggregated.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * pullIntervalNs + 1);

    // T+35m (configAddedTimeNs + 25m): Battery plugged in USB (Condition -> FALSE).
    // Triggers transition pull (Pull 2: value 200) under State OFF (123). Aggregated.
    batteryEvent = CreateBatteryStateChangedEvent(configAddedTimeNs + 25 * 60 * NS_PER_SEC,
                                                  BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    processor->OnLogEvent(batteryEvent.get());

    // T+40m: Alarm fires. Condition is FALSE. Skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * pullIntervalNs + 1);

    // T+45m (configAddedTimeNs + 35m): Screen changes to ON (321). No pull (use_diff is false).
    // State updated to 321.
    screenEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 35 * 60 * NS_PER_SEC,
                                                android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(screenEvent.get());

    // T+50m: Alarm fires. Condition is FALSE. Skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 4 * pullIntervalNs + 1);

    // T+55m (configAddedTimeNs + 45m): Battery unplugged (Condition -> TRUE).
    // Triggers transition pull (Pull 3: value 250) under State ON (321). Ignored (init slice).
    batteryEvent = CreateBatteryStateChangedEvent(configAddedTimeNs + 45 * 60 * NS_PER_SEC,
                                                  BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    processor->OnLogEvent(batteryEvent.get());

    // T+60m: Alarm fires. Condition is TRUE. Pull 4 (value 300) under State ON (321). Aggregated.
    processor->informPullAlarmFired(configAddedTimeNs + 5 * pullIntervalNs + 1);

    // T+65m (configAddedTimeNs + 55m): Screen changes to OFF (123). No pull. State updated to 123.
    screenEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 55 * 60 * NS_PER_SEC,
                                                android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(screenEvent.get());

    // Dump report at T+70m + 10. First bucket ends at T+60m (aligned to baseTimeNs,
    // so it ends at baseTimeNs + 60m, which is configAddedTimeNs + 50m).
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 10, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport::ValueMetricDataWrapper valueMetrics =
            reports->reports(0).metrics(0).value_metrics();

    int64_t expectedStartNs = MillisToNano(NanoToMillis(configAddedTimeNs));
    int64_t expectedEndNs = expectedStartNs + 50 * 60 * NS_PER_SEC;

    // State OFF (123): Condition TRUE from T+25m to T+35m (10m).
    //                  Pulls: Pull 1 (150) + Pull 2 (200) = 350.
    // State ON (321):  Condition TRUE from T+55m to T+60m (5m) (within bucket).
    //                  Pulls: Pull 4 (300).
    EXPECT_THAT(
            valueMetrics.data(),
            UnorderedElementsAre(AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 123),
                                       IsValueLong(350), IsConditionTrueNs(10 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs)),
                                 AllOf(WithDimensionInWhatIntValue(0, 1), WithSliceByState(0, 321),
                                       IsValueLong(300), IsConditionTrueNs(5 * 60 * NS_PER_SEC),
                                       IsBucketStartEndNs(expectedStartNs, expectedEndNs))));
}

TEST(ValueMetricE2eTest, TestPeriodicPullingWithActivation) {
    auto config = CreateStatsdConfig(util::SUBSYSTEM_SLEEP_STATE, /* valueField = */ 4,
                                     /* dimField = */ 1, /*useCondition=*/false);
    config.mutable_value_metric(0)->set_bucket(ONE_HOUR);
    config.mutable_value_metric(0)->set_pull_interval(TEN_MINUTES);
    config.mutable_value_metric(0)->set_use_diff(false);

    // Add activation to the metric
    auto metricActivation = config.add_metric_activation();
    metricActivation->set_metric_id(config.value_metric(0).id());
    auto eventActivation = metricActivation->add_event_activation();
    eventActivation->set_atom_matcher_id(StringToId("ScreenTurnedOn"));
    eventActivation->set_ttl_seconds(25 * 60);  // 25 minutes

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;  // T+10m
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000;
    int64_t pullIntervalNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).pull_interval()) * 1000000;

    ConfigKey cfgKey;
    auto puller = SharedRefBase::make<FakeSubsystemSleepCallback>();
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKey,
                                    {.puller = puller, .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});

    // T+20m: Alarm fires. Inactive. Pull skipped.
    processor->informPullAlarmFired(configAddedTimeNs + pullIntervalNs + 1);

    // T+25m: Activation event (ScreenTurnedOn)
    auto activationEvent = CreateScreenStateChangedEvent(configAddedTimeNs + 15 * 60 * NS_PER_SEC,
                                                         android::view::DISPLAY_STATE_ON);
    processor->OnLogEvent(activationEvent.get());

    // T+30m: Alarm fires. Metric is active. Pull happens (Pull 0: [101, 102]). Aggregated.
    processor->informPullAlarmFired(configAddedTimeNs + 2 * pullIntervalNs + 1);

    // T+40m: Alarm fires. Metric is active. Pull happens (Pull 1: [401, 402]). Aggregated.
    processor->informPullAlarmFired(configAddedTimeNs + 3 * pullIntervalNs + 1);

    // T+50m (T+25m + 25m): Metric should expire.
    // Send a screen event (OFF) to trigger deactivation.
    // This triggers a deactivation pull (Pull 2: [901, 902]) which is aggregated.
    auto triggerExpiryEvent = CreateScreenStateChangedEvent(
            configAddedTimeNs + 40 * 60 * NS_PER_SEC + 1, android::view::DISPLAY_STATE_OFF);
    processor->OnLogEvent(triggerExpiryEvent.get());

    // T+50m + 1: Alarm fires. Metric is inactive. Pull happens but skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 4 * pullIntervalNs + 1);

    // T+60m: Alarm fires. Inactive. Skipped.
    processor->informPullAlarmFired(configAddedTimeNs + 5 * pullIntervalNs + 1);

    // Dump report at T+70m + 1. First bucket ends at T+50m (duration 40m) due to deactivation.
    auto reports = getReports(*processor, configAddedTimeNs + bucketSizeNs + 1, cfgKey,
                              /*includeCurrentBucket=*/false);
    ASSERT_TRUE(reports.has_value());
    ASSERT_EQ(1, reports->reports_size());
    ASSERT_EQ(1, reports->reports(0).metrics_size());
    StatsLogReport metricReport = reports->reports(0).metrics(0);

    auto valueMetrics = metricReport.value_metrics();
    int64_t expectedStartNs = MillisToNano(NanoToMillis(configAddedTimeNs));
    int64_t expectedEndNs = expectedStartNs + 40 * 60 * NS_PER_SEC;

    // Active time: T+25m to T+50m (25 minutes).
    // Aggregated pulls:
    //   Subsystem 1: Pull 0 (T+30m: 101) + Pull 1 (T+40m: 401) + Pull 2 (T+50m: 901) = 1403.
    //   Subsystem 2: Pull 0 (T+30m: 102) + Pull 1 (T+40m: 402) + Pull 2 (T+50m: 902) = 1406.
    EXPECT_THAT(valueMetrics.data(),
                UnorderedElementsAre(
                        AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_1"),
                              IsValueLong(1403), IsConditionTrueNs(25 * 60 * NS_PER_SEC + 1),
                              IsBucketStartEndNs(expectedStartNs, expectedEndNs)),
                        AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_2"),
                              IsValueLong(1406), IsConditionTrueNs(25 * 60 * NS_PER_SEC + 1),
                              IsBucketStartEndNs(expectedStartNs, expectedEndNs))));
}

TEST_WITH_FLAGS(ValueMetricE2eTest, TestConcurrentStateUpdateAndPull,
                REQUIRES_FLAGS_ENABLED(ACONFIG_FLAG(com::android::os::statsd::flags,
                                                    async_pulls))) {
    StatsdConfig config = CreateStatsdConfigWithStates();
    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = 10 * 60 * NS_PER_SEC + baseTimeNs;

    ConfigKey cfgKey;
    int32_t tagId = util::SUBSYSTEM_SLEEP_STATE;
    auto processor = CreateStatsLogProcessor(
            baseTimeNs, configAddedTimeNs, config, cfgKey,
            {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(), .pullAtomId = tagId});

    ASSERT_EQ(processor->mMetricsManagers.size(), 1u);
    EXPECT_TRUE(processor->mMetricsManagers.begin()->second->isConfigValid());

    std::atomic<bool> stopThreads = false;

    // Thread 1: Constantly update screen state (triggers StateTracker::onLogEvent)
    auto screenOnEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_ON);
    auto screenOffEvent =
            CreateScreenStateChangedEvent(configAddedTimeNs, android::view::DISPLAY_STATE_OFF);
    std::thread stateUpdateThread([processor, &screenOnEvent, &screenOffEvent, &stopThreads]() {
        while (!stopThreads) {
            processor->OnLogEvent(screenOnEvent.get());
            processor->OnLogEvent(screenOffEvent.get());
            std::this_thread::yield();
        }
    });

    // Thread 2: Constantly toggle battery state (triggers pulls on async thread)
    auto pluggedUsbEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    auto pluggedNoneEvent = CreateBatteryStateChangedEvent(
            configAddedTimeNs, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE);
    std::thread pullTriggerThread([processor, &pluggedUsbEvent, &pluggedNoneEvent, &stopThreads]() {
        while (!stopThreads) {
            processor->OnLogEvent(pluggedUsbEvent.get());
            processor->OnLogEvent(pluggedNoneEvent.get());
            std::this_thread::yield();
        }
    });

    // Let them run concurrently for a bit
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    stopThreads = true;
    stateUpdateThread.join();
    pullTriggerThread.join();

    // Does not crash due to heap corruption
}

}  // namespace statsd
}  // namespace os
}  // namespace android
