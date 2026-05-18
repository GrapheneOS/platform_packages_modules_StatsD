/*
 * Copyright (C) 2026, The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <gtest_matchers.h>

#include "src/StatsLogProcessor.h"
#include "src/external/StatsPuller.h"
#include "src/state/StateManager.h"
#include "src/state/StateTracker.h"
#include "tests/statsd_test_util.h"

namespace android {
namespace os {
namespace statsd {

using namespace testing;
using std::set;
using std::string;
using std::vector;
using namespace android::view;

#ifdef __ANDROID__

namespace {
const int64_t kWhitelistedStateId = 111;
const int64_t kUidRestrictedStateId = 222;
const int64_t kMetricId = 789;
const int32_t appUid = 10001;
const int32_t unauthorizedUid = 10002;
const int32_t appUid2 = 10003;
const int32_t whitelistedScopedAtomId = util::SCREEN_STATE_CHANGED;
const int32_t uidRestrictedScopedAtomId = util::BATTERY_SAVER_MODE_STATE_CHANGED;
const int32_t whatAtomId = util::SUBSYSTEM_SLEEP_STATE;
const uint64_t bucketStartTimeNs = 10000000000;
const int64_t cfgId = 98765;
const ConfigKey cfgKey(appUid, cfgId);
}  // namespace

class ScopedStateE2eTest : public testing::Test {
protected:
    ScopedStateE2eTest() : uidMap(new NiceMock<MockUidMap>()) {
    }

    void SetUp() override {
        ON_CALL(*uidMap, getHostUidOrSelf(_)).WillByDefault(ReturnArg<0>());
        ON_CALL(*uidMap, getAppUid(_)).WillByDefault(Return(set<int32_t>{}));
        ON_CALL(*uidMap, getAppUid("app1")).WillByDefault(Return(set<int32_t>{appUid}));
        ON_CALL(*uidMap, getAppUid("app2")).WillByDefault(Return(set<int32_t>{appUid2}));
    }

    void TearDown() override {
        // Clear static reference to sp<UidMap> set by CreateStatsLogProcessor so it can be
        // destroyed and trigger EXPECT_ checks.
        StatsPuller::SetUidMap(nullptr);
    }

    StatsdConfig CreateBaseConfig() {
        StatsdConfig config;
        config.set_id(cfgId);
        config.add_allowed_log_source("app1");

        auto whatMatcher = config.add_atom_matcher();
        whatMatcher->set_id(StringToId("WhatMatcher"));
        whatMatcher->mutable_simple_atom_matcher()->set_atom_id(whatAtomId);

        return config;
    }

    sp<MockUidMap> uidMap;
};

TEST_F(ScopedStateE2eTest, TestWhitelistedScopedState) {
    StatsdConfig config = CreateBaseConfig();
    config.add_whitelisted_atom_ids(whitelistedScopedAtomId);

    auto scopedState = config.add_scoped_state_atom();
    scopedState->set_atom_id(whitelistedScopedAtomId);

    auto state = config.add_state();
    state->set_id(kWhitelistedStateId);
    state->set_atom_id(whitelistedScopedAtomId);

    auto countMetric = config.add_count_metric();
    countMetric->set_id(kMetricId);
    countMetric->set_what(StringToId("WhatMatcher"));
    countMetric->add_slice_by_state(kWhitelistedStateId);
    countMetric->set_bucket(FIVE_MINUTES);

    StatsLogProcessorOptions options;
    options.uidMap = uidMap;
    auto processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey, options);

    // 1. Initialize state: ON (from system). This is the state atom.
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 1,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    // 2. What event -> Slice: ON, Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 10, 1, 2, appUid).get());

    // 3. Log state change: OFF from UNAUTHORIZED UID (Whitelisted -> Processed)
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 20,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_OFF,
                                          unauthorizedUid)
                    .get());

    // 4. What event -> Slice: OFF, Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 30, 1, 2, appUid).get());

    // 5. Log state change: ON from ALLOWED UID
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 40,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON, appUid)
                    .get());

    // 6. What event -> Slice: ON, Count: 2
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 50, 1, 2, appUid).get());

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, bucketStartTimeNs + 100, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(buffer.data(), buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);

    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    StatsLogReport::CountMetricDataWrapper countMetrics;
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).count_metrics(), &countMetrics);
    ASSERT_EQ(countMetrics.data_size(), 2);

    // Slice OFF (Count 1)
    EXPECT_EQ(countMetrics.data(0).slice_by_state(0).value(),
              android::view::DisplayStateEnum::DISPLAY_STATE_OFF);
    EXPECT_EQ(countMetrics.data(0).bucket_info(0).count(), 1);

    // Slice ON (Count 2)
    EXPECT_EQ(countMetrics.data(1).slice_by_state(0).value(),
              android::view::DisplayStateEnum::DISPLAY_STATE_ON);
    EXPECT_EQ(countMetrics.data(1).bucket_info(0).count(), 2);
}

TEST_F(ScopedStateE2eTest, TestUidRestrictedScopedState) {
    StatsdConfig config = CreateBaseConfig();
    // NOT whitelisted.

    auto scopedState = config.add_scoped_state_atom();
    scopedState->set_atom_id(uidRestrictedScopedAtomId);

    auto state = config.add_state();
    state->set_id(kUidRestrictedStateId);
    state->set_atom_id(uidRestrictedScopedAtomId);

    auto countMetric = config.add_count_metric();
    countMetric->set_id(kMetricId);
    countMetric->set_what(StringToId("WhatMatcher"));
    countMetric->add_slice_by_state(kUidRestrictedStateId);
    countMetric->set_bucket(TimeUnit::FIVE_MINUTES);

    StatsLogProcessorOptions options;
    options.uidMap = uidMap;
    auto processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey, options);

    // 1. Initialize state: OFF (from system)
    processor->OnLogEvent(CreateBatterySaverOffEvent(bucketStartTimeNs + 1).get());

    // 2. What event -> Slice: OFF, Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 10, 1, 2, appUid).get());

    // 3. Log state change: ON from UNAUTHORIZED UID (Restricted -> Ignored)
    processor->OnLogEvent(CreateBatterySaverOnEvent(bucketStartTimeNs + 20, unauthorizedUid).get());

    // 4. What event -> Slice: OFF, Count: 2 (State remains OFF)
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 30, 1, 2, appUid).get());

    // 5. Log state change: ON from ALLOWED UID (Processed)
    processor->OnLogEvent(CreateBatterySaverOnEvent(bucketStartTimeNs + 40, appUid).get());

    // 6. What event -> Slice: ON, Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 50, 1, 2, appUid).get());

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, bucketStartTimeNs + 100, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(buffer.data(), buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);

    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    StatsLogReport::CountMetricDataWrapper countMetrics;
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).count_metrics(), &countMetrics);
    ASSERT_EQ(countMetrics.data_size(), 2);

    // Slice OFF (Count 2)
    EXPECT_EQ(countMetrics.data(0).slice_by_state(0).value(), BatterySaverModeStateChanged::OFF);
    EXPECT_EQ(countMetrics.data(0).bucket_info(0).count(), 2);

    // Slice ON (Count 1)
    EXPECT_EQ(countMetrics.data(1).slice_by_state(0).value(), BatterySaverModeStateChanged::ON);
    EXPECT_EQ(countMetrics.data(1).bucket_info(0).count(), 1);
}

TEST_F(ScopedStateE2eTest, TestMultipleConfigsScopedState) {
    int64_t cfgId1 = 123;
    int64_t cfgId2 = 456;
    int64_t cfgId3 = 789;
    ConfigKey cfgKey1(appUid, cfgId1);
    ConfigKey cfgKey2(appUid, cfgId2);
    ConfigKey cfgKey3(appUid, cfgId3);

    auto setupConfig = [&](int64_t cfgId, string allowedApp, bool isScoped) {
        StatsdConfig config;
        config.set_id(cfgId);
        if (!allowedApp.empty()) {
            config.add_allowed_log_source(allowedApp);
        }
        if (isScoped) {
            config.add_scoped_state_atom()->set_atom_id(uidRestrictedScopedAtomId);
        }

        auto state = config.add_state();
        state->set_id(kUidRestrictedStateId);
        state->set_atom_id(uidRestrictedScopedAtomId);

        auto countMetric = config.add_count_metric();
        countMetric->set_id(kMetricId);
        countMetric->set_what(StringToId("WhatMatcher"));
        countMetric->add_slice_by_state(kUidRestrictedStateId);
        countMetric->set_bucket(TimeUnit::FIVE_MINUTES);

        auto whatMatcher = config.add_atom_matcher();
        whatMatcher->set_id(StringToId("WhatMatcher"));
        whatMatcher->mutable_simple_atom_matcher()->set_atom_id(whatAtomId);
        return config;
    };

    // Config 1 uses app2 (appUid2) for state events. app1 (appUid) is needed for the what event.
    StatsdConfig config1 = setupConfig(cfgId1, "app1", true);
    // Config 2 uses app3 (appUid3) for state events. app1 (appUid) is needed for the what event.
    StatsdConfig config2 = setupConfig(cfgId2, "app2", true);
    // Config 3 is global. AID_SYSTEM logs state events, which is implicitly allowed. app1 is needed
    // for the what event.
    StatsdConfig config3 = setupConfig(cfgId3, "", false);

    StatsLogProcessorOptions options;
    options.uidMap = uidMap;
    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config1, cfgKey1,
                                             options);
    processor->OnConfigUpdated(bucketStartTimeNs, bucketStartTimeNs, cfgKey2, config2);
    processor->OnConfigUpdated(bucketStartTimeNs, bucketStartTimeNs, cfgKey3, config3);

    // Initial state for all configs is OFF (default).

    // 1. Log state change: ON from AID_SYSTEM
    // This affects the global state tracker (Config 3 -> ON).
    // Because AID_SYSTEM is implicitly allowed, it also updates the scoped trackers
    // (Config 1 -> ON, Config 2 -> ON).
    processor->OnLogEvent(CreateBatterySaverOnEvent(bucketStartTimeNs + 10, AID_SYSTEM).get());

    // 2. Log what event.
    // All configs process this what event.
    // Config 1: Records Slice ON
    // Config 2: Records Slice ON
    // Config 3: Records Slice ON
    processor->OnLogEvent(CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 20, 1, 2).get());

    // 3. Log state change: OFF from AID_SYSTEM
    // Config 1 -> OFF, Config 2 -> OFF, Config 3 -> OFF.
    processor->OnLogEvent(CreateBatterySaverOffEvent(bucketStartTimeNs + 30, AID_SYSTEM).get());

    // 4. Log what event
    // Config 1: Records Slice OFF
    // Config 2: Records Slice OFF
    // Config 3: Records Slice OFF
    processor->OnLogEvent(CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 40, 1, 2).get());

    // 5. Log state change: ON from appUid
    // Config 1 allows app1 -> Config 1 Scoped State -> ON
    // Config 2 ignores app1 -> Config 2 Scoped State -> Remains OFF
    // Global State ignores appUid (not AID_SYSTEM/ROOT) -> Config 3 Global State -> Remains OFF
    processor->OnLogEvent(CreateBatterySaverOnEvent(bucketStartTimeNs + 50, appUid).get());

    // 6. Log what event
    // Config 1: Records Slice ON
    // Config 2: Records Slice OFF
    // Config 3: Records Slice OFF
    processor->OnLogEvent(CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 60, 1, 2).get());

    // 7. Log state change: ON from appUid2
    // Config 1 ignores app2 -> Config 1 Scoped State -> Remains ON
    // Config 2 allows app2 -> Config 2 Scoped State -> ON
    // Global State ignores appUid2 -> Config 3 Global State -> Remains OFF
    processor->OnLogEvent(CreateBatterySaverOnEvent(bucketStartTimeNs + 70, appUid2).get());

    // 8. Log what event
    // Config 1: Records Slice ON
    // Config 2: Records Slice ON
    // Config 3: Records Slice OFF
    processor->OnLogEvent(CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 80, 1, 2).get());

    auto getReport = [&](ConfigKey key) {
        ConfigMetricsReportList reports;
        vector<uint8_t> buffer;
        processor->onDumpReport(key, bucketStartTimeNs + 150, true, true, ADB_DUMP, FAST, &buffer);
        reports.ParseFromArray(buffer.data(), buffer.size());
        backfillDimensionPath(&reports);
        backfillStringInReport(&reports);
        return reports;
    };

    // Verify Config 1
    auto reports1 = getReport(cfgKey1);
    StatsLogReport::CountMetricDataWrapper countMetrics1;
    sortMetricDataByDimensionsValue(reports1.reports(0).metrics(0).count_metrics(), &countMetrics1);
    // Config 1 recorded:
    // Step 2: ON (1)
    // Step 4: OFF (1)
    // Step 6: ON (2)
    // Step 8: ON (3)
    // Total: 3 ON, 1 OFF.
    ASSERT_EQ(countMetrics1.data_size(), 2);
    EXPECT_EQ(countMetrics1.data(0).slice_by_state(0).value(), BatterySaverModeStateChanged::OFF);
    EXPECT_EQ(countMetrics1.data(0).bucket_info(0).count(), 1);
    EXPECT_EQ(countMetrics1.data(1).slice_by_state(0).value(), BatterySaverModeStateChanged::ON);
    EXPECT_EQ(countMetrics1.data(1).bucket_info(0).count(), 3);

    // Verify Config 2
    auto reports2 = getReport(cfgKey2);
    StatsLogReport::CountMetricDataWrapper countMetrics2;
    sortMetricDataByDimensionsValue(reports2.reports(0).metrics(0).count_metrics(), &countMetrics2);
    // Config 2 recorded:
    // Step 2: ON (1)
    // Step 4: OFF (1)
    // Step 6: OFF (2)
    // Step 8: ON (2)
    // Total: 2 ON, 2 OFF.
    ASSERT_EQ(countMetrics2.data_size(), 2);
    EXPECT_EQ(countMetrics2.data(0).slice_by_state(0).value(), BatterySaverModeStateChanged::OFF);
    EXPECT_EQ(countMetrics2.data(0).bucket_info(0).count(), 2);
    EXPECT_EQ(countMetrics2.data(1).slice_by_state(0).value(), BatterySaverModeStateChanged::ON);
    EXPECT_EQ(countMetrics2.data(1).bucket_info(0).count(), 2);

    // Verify Config 3
    auto reports3 = getReport(cfgKey3);
    StatsLogReport::CountMetricDataWrapper countMetrics3;
    sortMetricDataByDimensionsValue(reports3.reports(0).metrics(0).count_metrics(), &countMetrics3);
    // Config 3 recorded:
    // Step 2: ON (1)
    // Step 4: OFF (1)
    // Step 6: OFF (2)
    // Step 8: OFF (3)
    // Total: 1 ON, 3 OFF.
    ASSERT_EQ(countMetrics3.data_size(), 2);
    EXPECT_EQ(countMetrics3.data(0).slice_by_state(0).value(), BatterySaverModeStateChanged::OFF);
    EXPECT_EQ(countMetrics3.data(0).bucket_info(0).count(), 3);
    EXPECT_EQ(countMetrics3.data(1).slice_by_state(0).value(), BatterySaverModeStateChanged::ON);
    EXPECT_EQ(countMetrics3.data(1).bucket_info(0).count(), 1);
}

TEST_F(ScopedStateE2eTest, TestAnnotationlessStateAtom) {
    const int32_t stateAtomId = 1234;
    const int32_t simpleWhatAtomId = 5678;
    const int64_t stateId = 3333;
    const int32_t stateOff = 0;
    const int32_t stateOn = 1;
    const int32_t stateReset = 2;
    const int32_t primaryKey1 = 10001;
    const int32_t primaryKey2 = 10002;
    const int32_t primaryKey3 = 10003;

    StatsdConfig config;
    config.set_id(cfgId);

    auto scopedState = config.add_scoped_state_atom();
    scopedState->set_atom_id(stateAtomId);
    *scopedState->mutable_state_field() = CreateDimensions(/*atomId=*/stateAtomId, /*fields=*/{2});
    *scopedState->mutable_primary_field() =
            CreateDimensions(/*atomId=*/stateAtomId, /*fields=*/{1});
    scopedState->set_default_state(stateOff);
    scopedState->set_reset_trigger_state(stateReset);

    auto whatMatcher = config.add_atom_matcher();
    whatMatcher->set_id(StringToId("WhatMatcher"));
    whatMatcher->mutable_simple_atom_matcher()->set_atom_id(simpleWhatAtomId);

    auto state = config.add_state();
    state->set_id(stateId);
    state->set_atom_id(stateAtomId);

    *config.add_count_metric() = createCountMetric("Metric", StringToId("WhatMatcher"),
                                                   std::nullopt /* condition */, {stateId});
    auto countMetric = config.mutable_count_metric(0);
    *countMetric->mutable_dimensions_in_what() =
            CreateDimensions(/*atomId=*/simpleWhatAtomId, /*fields=*/{1});

    auto stateLink = countMetric->add_state_link();
    stateLink->set_state_atom_id(stateAtomId);
    *stateLink->mutable_fields_in_what() =
            CreateDimensions(/*atomId=*/simpleWhatAtomId, /*fields=*/{1});
    *stateLink->mutable_fields_in_state() =
            CreateDimensions(/*atomId=*/stateAtomId, /*fields=*/{1});

    StatsLogProcessorOptions options;
    options.uidMap = uidMap;
    auto processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey, options);

    // 1. Log state change: stateOn (1) for key primaryKey1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(stateAtomId, bucketStartTimeNs + 10, primaryKey1, stateOn)
                    .get());

    // 2. What event for key primaryKey1 -> Slice: stateOn (1), Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(simpleWhatAtomId, bucketStartTimeNs + 20, primaryKey1, 1).get());

    // 3. Log state change: stateOn (1) for key primaryKey2
    processor->OnLogEvent(
            CreateTwoValueLogEvent(stateAtomId, bucketStartTimeNs + 30, primaryKey2, stateOn)
                    .get());

    // 4. What event for key primaryKey2 -> Slice: stateOn (1), Count: 1 (Total ON: 2)
    processor->OnLogEvent(
            CreateTwoValueLogEvent(simpleWhatAtomId, bucketStartTimeNs + 40, primaryKey2, 1).get());

    // 5. Send reset event: state = stateReset (2)
    processor->OnLogEvent(
            CreateTwoValueLogEvent(stateAtomId, bucketStartTimeNs + 50, primaryKey3, stateReset)
                    .get());

    // 6. What event for key primaryKey1 -> Slice: stateOff (0), Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(simpleWhatAtomId, bucketStartTimeNs + 60, primaryKey1, 1).get());

    // 7. What event for key primaryKey2 -> Slice: stateOff (0), Count: 1 (Total OFF: 2)
    processor->OnLogEvent(
            CreateTwoValueLogEvent(simpleWhatAtomId, bucketStartTimeNs + 70, primaryKey2, 1).get());

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, bucketStartTimeNs + 100, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(buffer.data(), buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);

    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    StatsLogReport::CountMetricDataWrapper countMetrics;
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).count_metrics(), &countMetrics);

    EXPECT_THAT(countMetrics.data(), ElementsAre(AllOf(WithDimensionInWhatIntValue(0, primaryKey1),
                                                       WithSliceByState(0, stateOff), IsCount(1)),
                                                 AllOf(WithDimensionInWhatIntValue(0, primaryKey1),
                                                       WithSliceByState(0, stateOn), IsCount(1)),
                                                 AllOf(WithDimensionInWhatIntValue(0, primaryKey2),
                                                       WithSliceByState(0, stateOff), IsCount(1)),
                                                 AllOf(WithDimensionInWhatIntValue(0, primaryKey2),
                                                       WithSliceByState(0, stateOn), IsCount(1))));
}

TEST_F(ScopedStateE2eTest, TestGlobalAndScopedStateAtoms) {
    const int32_t scopedAtomId = 1234;
    const int32_t globalAtomId = util::SCREEN_STATE_CHANGED;
    const int32_t whatAtomId = 5678;
    const int64_t scopedStateId = 3333;
    const int64_t globalStateId = 4444;
    const int32_t scopedStateOn = 1;
    const int32_t primaryKey = 10001;

    StatsdConfig config;
    config.set_id(cfgId);

    auto scopedStateMeta = config.add_scoped_state_atom();
    scopedStateMeta->set_atom_id(scopedAtomId);
    *scopedStateMeta->mutable_state_field() = CreateDimensions(scopedAtomId, {2});
    *scopedStateMeta->mutable_primary_field() = CreateDimensions(scopedAtomId, {1});

    auto whatMatcher = config.add_atom_matcher();
    whatMatcher->set_id(StringToId("WhatMatcher"));
    whatMatcher->mutable_simple_atom_matcher()->set_atom_id(whatAtomId);

    auto scopedState = config.add_state();
    scopedState->set_id(scopedStateId);
    scopedState->set_atom_id(scopedAtomId);

    auto globalState = config.add_state();
    globalState->set_id(globalStateId);
    globalState->set_atom_id(globalAtomId);

    *config.add_count_metric() =
            createCountMetric("Metric", StringToId("WhatMatcher"), std::nullopt /* condition */,
                              {scopedStateId, globalStateId});
    auto countMetric = config.mutable_count_metric(0);
    countMetric->set_id(kMetricId);
    countMetric->set_bucket(FIVE_MINUTES);
    *countMetric->mutable_dimensions_in_what() = CreateDimensions(whatAtomId, {1});

    auto stateLink = countMetric->add_state_link();
    stateLink->set_state_atom_id(scopedAtomId);
    *stateLink->mutable_fields_in_what() = CreateDimensions(whatAtomId, {1});
    *stateLink->mutable_fields_in_state() = CreateDimensions(scopedAtomId, {1});

    StatsLogProcessorOptions options;
    options.uidMap = uidMap;
    auto processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey, options);

    // 1. Global state: SCREEN_ON (1)
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 1, DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    // 2. Scoped state: scopedStateOn (1) for key primaryKey
    processor->OnLogEvent(
            CreateTwoValueLogEvent(scopedAtomId, bucketStartTimeNs + 10, primaryKey, scopedStateOn)
                    .get());

    // 3. What event for key primaryKey -> Slice: (Scoped=scopedStateOn, Global=ON), Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 20, primaryKey, 1).get());

    // 4. Global state: SCREEN_OFF (2)
    processor->OnLogEvent(CreateScreenStateChangedEvent(bucketStartTimeNs + 30,
                                                        DisplayStateEnum::DISPLAY_STATE_OFF)
                                  .get());

    // 5. What event for key primaryKey -> Slice: (Scoped=scopedStateOn, Global=OFF), Count: 1
    processor->OnLogEvent(
            CreateTwoValueLogEvent(whatAtomId, bucketStartTimeNs + 40, primaryKey, 1).get());

    ConfigMetricsReportList reports;
    vector<uint8_t> buffer;
    processor->onDumpReport(cfgKey, bucketStartTimeNs + 100, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(buffer.data(), buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);

    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    StatsLogReport::CountMetricDataWrapper countMetrics;
    sortMetricDataByDimensionsValue(reports.reports(0).metrics(0).count_metrics(), &countMetrics);

    EXPECT_THAT(countMetrics.data(),
                UnorderedElementsAre(AllOf(WithDimensionInWhatIntValue(0, primaryKey),
                                           WithSliceByState(0, DisplayStateEnum::DISPLAY_STATE_OFF),
                                           WithSliceByState(1, scopedStateOn), IsCount(1)),
                                     AllOf(WithDimensionInWhatIntValue(0, primaryKey),
                                           WithSliceByState(0, DisplayStateEnum::DISPLAY_STATE_ON),
                                           WithSliceByState(1, scopedStateOn), IsCount(1))));
}
#endif

}  // namespace statsd
}  // namespace os
}  // namespace android
