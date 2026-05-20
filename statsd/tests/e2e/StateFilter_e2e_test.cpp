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
#include "src/metrics/MetricsManager.h"
#include "src/state/StateManager.h"
#include "src/state/StateTracker.h"
#include "tests/statsd_test_util.h"

namespace android {
namespace os {
namespace statsd {

using namespace testing;
using aidl::android::util::StatsEventParcel;
using ndk::ScopedAStatus;
using ndk::SharedRefBase;
using std::nullopt;
using std::shared_ptr;
using std::string;
using std::vector;
using Status = ScopedAStatus;

#ifdef __ANDROID__

namespace {
const int64_t kMetricId = 789;
const int32_t appUid = 10001;
const uint64_t bucketStartTimeNs = 10000000000;
const int64_t cfgId = 98765;
const ConfigKey cfgKey(appUid, cfgId);

StatsdConfig createBaseConfig() {
    StatsdConfig config;
    config.set_id(cfgId);

    auto appCrashMatcher = CreateSimpleAtomMatcher("APP_CRASH", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = appCrashMatcher;

    return config;
}

ConfigMetricsReportList getReport(const sp<StatsLogProcessor>& processor,
                                  uint64_t dumpTimeNs = bucketStartTimeNs + 1000000) {
    return getReports(*processor, dumpTimeNs, cfgKey, true).value_or(ConfigMetricsReportList());
}

CountMetric* addCountMetric(StatsdConfig& config, int64_t metricId, int64_t whatMatcherId,
                            int32_t whatAtomId, const vector<int64_t>& stateIds,
                            const vector<int>& dimensions = {}) {
    CountMetric* metric = config.add_count_metric();
    metric->set_id(metricId);
    metric->set_what(whatMatcherId);
    metric->set_bucket(TimeUnit::FIVE_MINUTES);
    for (int64_t stateId : stateIds) {
        metric->add_slice_by_state(stateId);
    }
    if (!dimensions.empty()) {
        *metric->mutable_dimensions_in_what() = CreateDimensions(whatAtomId, dimensions);
    }
    return metric;
}

void addStateLink(CountMetric* metric, int32_t stateAtomId, int32_t whatAtomId,
                  const vector<int>& stateFields, const vector<int>& whatFields) {
    auto link = metric->add_state_link();
    link->set_state_atom_id(stateAtomId);
    *link->mutable_fields_in_state() = CreateDimensions(stateAtomId, stateFields);
    *link->mutable_fields_in_what() = CreateDimensions(whatAtomId, whatFields);
}

void addIntMatcher(State* state, int field, int val) {
    auto fvm = state->mutable_atom_matcher()->add_field_value_matcher();
    fvm->set_field(field);
    fvm->set_eq_int(val);
}

void addStringMatcher(State* state, int field, const string& val) {
    auto fvm = state->mutable_atom_matcher()->add_field_value_matcher();
    fvm->set_field(field);
    fvm->set_eq_string(val);
}

void addBoolMatcher(State* state, int field, bool val) {
    auto fvm = state->mutable_atom_matcher()->add_field_value_matcher();
    fvm->set_field(field);
    fvm->set_eq_bool(val);
}

void addScopedStateAtom(StatsdConfig& config, int32_t atomId) {
    config.add_scoped_state_atom()->set_atom_id(atomId);
}
}  // namespace

/**
 * State atom: OVERLAY_STATE_CHANGED (Primary fields: 1, 2).
 * Matcher for state: eq_int(field 1, 1000) AND eq_string(field 2, "pkg1").
 * Both primary fields are fixed by singular matchers, so they should both be removed.
 */
TEST(StateFilterE2eTest, TestAllPrimaryFieldsRemoved) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::OVERLAY_STATE_CHANGED);
    *config.add_state() = CreateOverlayState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    state->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state, 1, 1000);
    addStringMatcher(state, 2, "pkg1");

    addCountMetric(config, kMetricId, StringToId("APP_CRASH"), util::APP_CRASH_OCCURRED, {stateId});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ENTERED for (1000, "pkg1")
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 10, 1000, "pkg1",
                                                         false, OverlayStateChanged::ENTERED)
                                  .get());

    // 1b. Set state to EXITED for (1001, "pkg1") -> Should be rejected (wrong UID).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 12, 1001, "pkg1",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 1c. Set state to EXITED for (1000, "pkg2") -> Should be rejected (wrong package).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 14, 1000, "pkg2",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 2. Log APP_CRASH for (1000, "pkg1") -> Should match state ENTERED.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1000, "eventType", "pkg1").get());

    // 3. Log APP_CRASH for (1000, "pkg1") again -> Matches ENTERED because all state fields are
    // removed (no links).
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 30, 1000, "eventType", "pkg1").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(metricReport.data(),
                UnorderedElementsAre(AllOf(Not(HasDimensionInWhat()),
                                           WithSliceByState(0, OverlayStateChanged::ENTERED),
                                           IsCount(2))));
}

/**
 * State atom: OVERLAY_STATE_CHANGED (Primary fields: 1, 2).
 * Matcher for state: eq_int(field 1, 1000).
 * Link: field 2 -> field 2.
 * Only field 1 is fixed by a singular matcher, so only it should be removed.
 */
TEST(StateFilterE2eTest, TestSubsetPrimaryFieldsRemoved) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::OVERLAY_STATE_CHANGED);
    *config.add_state() = CreateOverlayState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    state->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state, 1, 1000);

    auto metric = addCountMetric(config, kMetricId, StringToId("APP_CRASH"),
                                 util::APP_CRASH_OCCURRED, {stateId}, {3});

    addStateLink(metric, util::OVERLAY_STATE_CHANGED, util::APP_CRASH_OCCURRED, {2}, {3});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ENTERED for (1000, "pkg1")
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 10, 1000, "pkg1",
                                                         false, OverlayStateChanged::ENTERED)
                                  .get());

    // 1b. Set state to EXITED for (1001, "pkg1") -> Should be rejected (wrong UID).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 12, 1001, "pkg1",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 2. Set state to EXITED for (1000, "pkg2")
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 15, 1000, "pkg2",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 3. Log APP_CRASH for (1000, "pkg1") -> Should match ENTERED.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1000, "eventType", "pkg1").get());

    // 4. Log APP_CRASH for (1000, "pkg2") -> Should match EXITED.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 25, 1000, "eventType", "pkg2").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(metricReport.data(),
                UnorderedElementsAre(
                        AllOf(WithDimensionInWhatStringValue(0, "pkg1"),
                              WithSliceByState(0, OverlayStateChanged::ENTERED), IsCount(1)),
                        AllOf(WithDimensionInWhatStringValue(0, "pkg2"),
                              WithSliceByState(0, OverlayStateChanged::EXITED), IsCount(1))));
}

/**
 * Matcher for state: gt_int(field 1, 1000).
 * gt_int is NOT singular, so field 1 should NOT be removed.
 */
TEST(StateFilterE2eTest, TestNonSingularMatcherNoFieldRemoval) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::OVERLAY_STATE_CHANGED);
    *config.add_state() = CreateOverlayState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    auto stateMatcher = state->mutable_atom_matcher();
    stateMatcher->set_atom_id(util::OVERLAY_STATE_CHANGED);
    auto fvm1 = stateMatcher->add_field_value_matcher();
    fvm1->set_field(1);  // uid
    fvm1->set_gt_int(1000);

    auto metric = addCountMetric(config, kMetricId, StringToId("APP_CRASH"),
                                 util::APP_CRASH_OCCURRED, {stateId}, {1, 3});

    addStateLink(metric, util::OVERLAY_STATE_CHANGED, util::APP_CRASH_OCCURRED, {1, 2}, {1, 3});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ENTERED for (1001, "pkg1") -> Matches gt_int(1000).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 10, 1001, "pkg1",
                                                         false, OverlayStateChanged::ENTERED)
                                  .get());

    // 1b. Set state to EXITED for (1000, "pkg1") -> Should be rejected (not gt 1000).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 12, 1000, "pkg1",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 2. Log APP_CRASH for (1001, "pkg1") -> Should match ENTERED.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1001, "eventType", "pkg1").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(
            metricReport.data(),
            UnorderedElementsAre(AllOf(
                    WithDimensionInWhatIntValue(0, 1001), WithDimensionInWhatStringValue(1, "pkg1"),
                    WithSliceByState(0, OverlayStateChanged::ENTERED), IsCount(1))));
}

/**
 * Multiple StateTrackers for the same atom differing by SimpleAtomMatcher.
 */
TEST(StateFilterE2eTest, TestMultipleTrackersPerAtom) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::OVERLAY_STATE_CHANGED);

    // State 1: UID 1000, pkg1
    *config.add_state() = CreateOverlayState();
    const int64_t stateId1 = config.state(0).id();
    auto state1 = config.mutable_state(0);
    state1->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state1, 1, 1000);
    addStringMatcher(state1, 2, "pkg1");

    // State 2: UID 2000, pkg2
    *config.add_state() = CreateOverlayState();
    auto state2 = config.mutable_state(1);
    state2->set_id(stateId1 + 1);
    const int64_t stateId2 = state2->id();
    state2->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state2, 1, 2000);
    addStringMatcher(state2, 2, "pkg2");

    addCountMetric(config, 11, StringToId("APP_CRASH"), util::APP_CRASH_OCCURRED, {stateId1});
    addCountMetric(config, 12, StringToId("APP_CRASH"), util::APP_CRASH_OCCURRED, {stateId2});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Log OVERLAY_STATE_CHANGED for UID 1000 -> ENTERED
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 10, 1000, "pkg1",
                                                         false, OverlayStateChanged::ENTERED)
                                  .get());

    // 2. Log OVERLAY_STATE_CHANGED for UID 2000 -> EXITED
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 15, 2000, "pkg2",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 2b. Log OVERLAY_STATE_CHANGED for UID 3000 -> EXITED (rejected by both matchers).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 17, 3000, "pkg3",
                                                         false, OverlayStateChanged::EXITED)
                                  .get());

    // 3. Log APP_CRASH.
    // Metric 1 (slices by State 1/UID 1000) -> Should see ENTERED.
    // Metric 2 (slices by State 2/UID 2000) -> Should see EXITED.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1000, "eventType", "pkg1").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);

    // Metric 1:
    auto metricReport1 = reports.reports(0).metrics(0).count_metrics();
    EXPECT_THAT(metricReport1.data(),
                UnorderedElementsAre(AllOf(Not(HasDimensionInWhat()),
                                           WithSliceByState(0, OverlayStateChanged::ENTERED))));

    // Metric 2:
    auto metricReport2 = reports.reports(0).metrics(1).count_metrics();
    EXPECT_THAT(metricReport2.data(),
                UnorderedElementsAre(AllOf(Not(HasDimensionInWhat()),
                                           WithSliceByState(0, OverlayStateChanged::EXITED))));
}

/**
 * State atom has an AttributionNode primary field.
 * State atom: WAKELOCK_STATE_CHANGED.
 * Primary fields: 1.1.1 (first node UID), 2 (type), 3 (tag).
 * Matcher fixes 1.1.1 to UID 1001, and 2 to PARTIAL_WAKE_LOCK.
 * Fields 1.1.1 and 2 should both be removed.
 */
TEST(StateFilterE2eTest, TestAttributionNodePrimaryFieldRemoved) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::WAKELOCK_STATE_CHANGED);
    *config.add_state() = CreateWakelockState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    auto stateMatcher = state->mutable_atom_matcher();
    stateMatcher->set_atom_id(util::WAKELOCK_STATE_CHANGED);

    auto fvm1 = stateMatcher->add_field_value_matcher();
    fvm1->set_field(1);  // attribution chain
    fvm1->set_position(Position::FIRST);
    auto sub = fvm1->mutable_matches_tuple()->add_field_value_matcher();
    sub->set_field(1);  // uid
    sub->set_eq_int(1001);

    auto fvm2 = stateMatcher->add_field_value_matcher();
    fvm2->set_field(2);  // type
    fvm2->set_eq_int(android::os::WakeLockLevelEnum::PARTIAL_WAKE_LOCK);

    auto metric = addCountMetric(config, kMetricId, StringToId("APP_CRASH"),
                                 util::APP_CRASH_OCCURRED, {stateId}, {1, 3});

    // Link crash process name (field 3) to Wakelock tag (field 3).
    // fields 1.1.1 and 2 are removed, so they are omitted from links.
    addStateLink(metric, util::WAKELOCK_STATE_CHANGED, util::APP_CRASH_OCCURRED, {3}, {3});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ACQUIRE for (UID 1001, tag="pkg1")
    // 1001 is the removed primary field in attribution chain.
    // PARTIAL_WAKE_LOCK (2) is the other removed primary field.
    processor->OnLogEvent(
            CreateAcquireWakelockEvent(bucketStartTimeNs + 10, {1001}, {"tag1"}, "pkg1").get());

    // 2. Log APP_CRASH for (UID 1, "pkg1") -> Should match ACQUIRE because processName matches tag.
    // Removed fields 1001 and PARTIAL_WAKE_LOCK are matched globally for this tracker.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1, "eventType", "pkg1").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(
            metricReport.data(),
            UnorderedElementsAre(AllOf(
                    WithDimensionInWhatIntValue(0, 1), WithDimensionInWhatStringValue(1, "pkg1"),
                    WithSliceByState(0, WakelockStateChanged::ACQUIRE), IsCount(1))));
}

/**
 * State atom matcher matches on the exclusive state field.
 * This allows tracking only a subset of state values.
 */
TEST(StateFilterE2eTest, TestExclusiveStateFieldMatched) {
    StatsdConfig config = createBaseConfig();

    addScopedStateAtom(config, util::SCREEN_STATE_CHANGED);

    AtomMatcher* whatMatcher = config.add_atom_matcher();
    whatMatcher->set_id(StringToId("UID_PROCESS_STATE"));
    whatMatcher->mutable_simple_atom_matcher()->set_atom_id(util::UID_PROCESS_STATE_CHANGED);

    *config.add_state() = CreateScreenState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    state->mutable_atom_matcher()->set_atom_id(util::SCREEN_STATE_CHANGED);
    auto fvm = state->mutable_atom_matcher()->add_field_value_matcher();
    fvm->set_field(1);  // state field is 1
    fvm->mutable_eq_any_int()->add_int_value(android::view::DISPLAY_STATE_ON);
    fvm->mutable_eq_any_int()->add_int_value(android::view::DISPLAY_STATE_DOZE);

    addCountMetric(config, kMetricId, StringToId("UID_PROCESS_STATE"),
                   util::UID_PROCESS_STATE_CHANGED, {stateId}, {1, 2});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ON (matched)
    processor->OnLogEvent(CreateScreenStateChangedEvent(bucketStartTimeNs + 10,
                                                        android::view::DISPLAY_STATE_ON, 1000)
                                  .get());

    // 2. Log UID_PROCESS_STATE for UID 1000 -> Should match state ON.
    processor->OnLogEvent(
            CreateUidProcessStateChangedEvent(
                    bucketStartTimeNs + 20, 1000,
                    android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_FOREGROUND)
                    .get());

    // 3. Set state to OFF (NOT matched)
    processor->OnLogEvent(CreateScreenStateChangedEvent(bucketStartTimeNs + 30,
                                                        android::view::DISPLAY_STATE_OFF, 1000)
                                  .get());

    // 4. Log UID_PROCESS_STATE for UID 1000 -> Should STILL match state ON because OFF was ignored.
    processor->OnLogEvent(
            CreateUidProcessStateChangedEvent(
                    bucketStartTimeNs + 40, 1000,
                    android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_FOREGROUND)
                    .get());

    // 5. Set state to DOZE (matched)
    processor->OnLogEvent(CreateScreenStateChangedEvent(bucketStartTimeNs + 50,
                                                        android::view::DISPLAY_STATE_DOZE, 1000)
                                  .get());

    // 6. Log UID_PROCESS_STATE for UID 1000 -> Should match state DOZE.
    processor->OnLogEvent(
            CreateUidProcessStateChangedEvent(
                    bucketStartTimeNs + 60, 1000,
                    android::app::ProcessStateEnum::PROCESS_STATE_IMPORTANT_FOREGROUND)
                    .get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(metricReport.data(),
                UnorderedElementsAre(
                        AllOf(WithDimensionInWhatIntValue(0, 1000),
                              WithDimensionInWhatIntValue(
                                      1, android::app::ProcessStateEnum::
                                                 PROCESS_STATE_IMPORTANT_FOREGROUND),
                              WithSliceByState(0, android::view::DISPLAY_STATE_ON), IsCount(2)),
                        AllOf(WithDimensionInWhatIntValue(0, 1000),
                              WithDimensionInWhatIntValue(
                                      1, android::app::ProcessStateEnum::
                                                 PROCESS_STATE_IMPORTANT_FOREGROUND),
                              WithSliceByState(0, android::view::DISPLAY_STATE_DOZE), IsCount(1))));
}

/**
 * State atom: OVERLAY_STATE_CHANGED (Primary fields: 1, 2).
 * Defined via StateAtomMetadata in config with primary fields 1 and 3.
 * This overrides the default primary fields (1, 2) from annotations.
 * Matcher for state: eq_int(field 1, 1000) AND eq_bool(field 3, false).
 * Both field 1 and 3 should be removed, resulting in an empty primary key.
 * packageName (field 2) is NO LONGER a primary field.
 */
TEST(StateFilterE2eTest, TestStateFieldsFromConfigAllPrimaryFieldsRemoved) {
    StatsdConfig config = createBaseConfig();

    // Define metadata for OVERLAY_STATE_CHANGED explicitly.
    auto metadata = config.add_scoped_state_atom();
    metadata->set_atom_id(util::OVERLAY_STATE_CHANGED);
    metadata->mutable_state_field()->set_field(util::OVERLAY_STATE_CHANGED);
    metadata->mutable_state_field()->add_child()->set_field(4);  // state
    metadata->mutable_primary_field()->set_field(util::OVERLAY_STATE_CHANGED);
    metadata->mutable_primary_field()->add_child()->set_field(1);  // uid
    metadata->mutable_primary_field()->add_child()->set_field(3);  // usingAlertWindow (bool)

    *config.add_state() = CreateOverlayState();
    const int64_t stateId = config.state(0).id();
    auto state = config.mutable_state(0);
    state->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state, 1, 1000);
    addBoolMatcher(state, 3, false);

    // Metric tracks APP_CRASH, sliced by state 1.
    // Dimensions in what: field 3 (packageName).
    // All primary fields (1, 3) are removed, so NO links are needed.
    // Field 2 (packageName) is NOT a primary field in our metadata, so it cannot be linked.
    addCountMetric(config, kMetricId, StringToId("APP_CRASH"), util::APP_CRASH_OCCURRED, {stateId},
                   {3});

    auto processor = CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, cfgKey);

    // 1. Set state to ENTERED for (UID=1000, pkg="pkg1", alert=false).
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 10, 1000, "pkg1",
                                                         false, OverlayStateChanged::ENTERED)
                                  .get());

    // 2. Log APP_CRASH for "pkg2".
    // Since packageName (field 2) is not a primary field, the tracker doesn't care about it.
    // The tracker has no primary key (empty), so it has a single global state.
    // Crash for "pkg2" should match ENTERED set by "pkg1" earlier.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20, 1000, "type1", "pkg2").get());

    auto reports = getReport(processor);
    ASSERT_EQ(reports.reports_size(), 1);
    ASSERT_EQ(reports.reports(0).metrics_size(), 1);
    ASSERT_TRUE(reports.reports(0).metrics(0).has_count_metrics());
    auto metricReport = reports.reports(0).metrics(0).count_metrics();

    EXPECT_THAT(metricReport.data(),
                UnorderedElementsAre(AllOf(WithDimensionInWhatStringValue(0, "pkg2"),
                                           WithSliceByState(0, OverlayStateChanged::ENTERED),
                                           IsCount(1))));
}

namespace {
const ConfigKey cfgKeyValueMetric(0, cfgId);

StatsdConfig createValueMetricPullConfig() {
    StatsdConfig config;
    config.set_id(cfgId);
    config.add_default_pull_packages("AID_ROOT");

    auto pulledAtomMatcher =
            CreateSimpleAtomMatcher("SUBSYSTEM_SLEEP", util::SUBSYSTEM_SLEEP_STATE);
    *config.add_atom_matcher() = pulledAtomMatcher;

    return config;
}
}  // namespace

/**
 * ValueMetric for SUBSYSTEM_SLEEP_STATE.
 * Sliced by OVERLAY_STATE_CHANGED.
 * Primary field 1 (uid) is fixed to 1000 -> removed.
 */
TEST(ValueMetricPullStateFilterE2eTest, TestSubsetPrimaryFieldsRemoved) {
    StatsdConfig config = createValueMetricPullConfig();

    config.add_scoped_state_atom()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    *config.add_state() = CreateOverlayState();
    auto state = config.mutable_state(0);
    const int64_t stateId = state->id();
    state->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state, 1, 1000);  // uid == 1000

    *config.add_value_metric() =
            createValueMetric("ValueMetric", config.atom_matcher(0), /*valueField=*/4,
                              /*condition=*/std::nullopt, /*states=*/{stateId});
    auto metric = config.mutable_value_metric(0);
    metric->set_max_pull_delay_sec(INT_MAX);
    *metric->mutable_dimensions_in_what() = CreateDimensions(util::SUBSYSTEM_SLEEP_STATE, {1});

    auto link = metric->add_state_link();
    link->set_state_atom_id(util::OVERLAY_STATE_CHANGED);
    *link->mutable_fields_in_what() = CreateDimensions(util::SUBSYSTEM_SLEEP_STATE, {1});
    *link->mutable_fields_in_state() = CreateDimensions(util::OVERLAY_STATE_CHANGED, {2});

    int64_t baseTimeNs = getElapsedRealtimeNs();
    int64_t configAddedTimeNs = baseTimeNs + 1 * NS_PER_SEC;
    int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(TimeUnit::TEN_MINUTES) * 1000000;

    auto processor =
            CreateStatsLogProcessor(baseTimeNs, configAddedTimeNs, config, cfgKeyValueMetric,
                                    {.puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});

    // Set state to ENTERED for (1000, "subsystem_name_1") at T+60s. triggers pull.
    processor->OnLogEvent(CreateOverlayStateChangedEvent(configAddedTimeNs + 60 * NS_PER_SEC, 1000,
                                                         "subsystem_name_1", false,
                                                         OverlayStateChanged::ENTERED)
                                  .get());

    // Trigger pull past bucket boundary.
    processor->informPullAlarmFired(configAddedTimeNs + bucketSizeNs + 1);

    auto reports =
            getReports(*processor, configAddedTimeNs + bucketSizeNs + 10, cfgKeyValueMetric, true);
    ASSERT_NE(reports, nullopt);
    const auto& metricReport = reports->reports(0).metrics(0).value_metrics();

    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    sortMetricDataByDimensionsValue(metricReport, &valueMetrics);

    EXPECT_THAT(valueMetrics.data(),
                UnorderedElementsAre(
                        AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_1"),
                              WithSliceByState(0, kStateUnknown), IsValueLong(300)),
                        AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_1"),
                              WithSliceByState(0, OverlayStateChanged::ENTERED), IsValueLong(500)),
                        AllOf(WithDimensionInWhatStringValue(0, "subsystem_name_2"),
                              WithSliceByState(0, kStateUnknown), IsValueLong(800))));
}

/**
 * ValueMetric for SUBSYSTEM_SLEEP_STATE.
 * Sliced by OVERLAY_STATE_CHANGED.
 * Both primary fields fixed -> all removed
 */
TEST(ValueMetricPullStateFilterE2eTest, TestAllPrimaryFieldsRemoved) {
    StatsdConfig config = createValueMetricPullConfig();

    config.add_scoped_state_atom()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    *config.add_state() = CreateOverlayState();
    auto state = config.mutable_state(0);
    const int64_t stateId = state->id();
    state->mutable_atom_matcher()->set_atom_id(util::OVERLAY_STATE_CHANGED);
    addIntMatcher(state, 1, 1000);  // uid == 1000

    // package_name == "subsystem_name_1"
    auto fvm = state->mutable_atom_matcher()->add_field_value_matcher();
    fvm->set_field(2);
    fvm->set_eq_string("subsystem_name_1");

    *config.add_value_metric() =
            createValueMetric("ValueMetric", config.atom_matcher(0), /*valueField=*/4,
                              /*condition=*/std::nullopt, /*states=*/{stateId});
    config.mutable_value_metric(0)->set_max_pull_delay_sec(INT_MAX);

    const uint64_t bucketSizeNs =
            TimeUnitToBucketSizeInMillis(config.value_metric(0).bucket()) * 1000000LL;
    const int64_t baseTimeNs = getElapsedRealtimeNs();
    const uint64_t bucketStartTimeNs = baseTimeNs + bucketSizeNs;  // 0:10

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(queue);
    auto processor =
            CreateStatsLogProcessor(baseTimeNs, bucketStartTimeNs, config, cfgKeyValueMetric,
                                    {.asyncTaskQueue = queue,
                                     .pullerManager = pullerManager,
                                     .puller = SharedRefBase::make<FakeSubsystemSleepCallback>(),
                                     .pullAtomId = util::SUBSYSTEM_SLEEP_STATE});

    // Set state to ENTERED for (1000, "subsystem_name_1") at T+60s. triggers pull.
    processor->OnLogEvent(CreateOverlayStateChangedEvent(bucketStartTimeNs + 60 * NS_PER_SEC, 1000,
                                                         "subsystem_name_1", false,
                                                         OverlayStateChanged::ENTERED)
                                  .get());

    pullerManager->ForceClearPullerCache();
    processor->informPullAlarmFired(bucketStartTimeNs + bucketSizeNs + 1);

    pullerManager->ForceClearPullerCache();
    processor->informPullAlarmFired(bucketStartTimeNs + bucketSizeNs * 2 + 2);

    pullerManager->ForceClearPullerCache();
    processor->informPullAlarmFired(bucketStartTimeNs + bucketSizeNs * 3 + 3);

    auto reports = getReports(*processor, bucketStartTimeNs + bucketSizeNs * 3 + 100,
                              cfgKeyValueMetric, false);
    ASSERT_NE(reports, nullopt);
    ASSERT_EQ(reports->reports_size(), 1);
    ConfigMetricsReport report = reports->reports(0);
    ASSERT_EQ(report.metrics_size(), 1);

    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_value_metrics());
    EXPECT_EQ(metricReport.value_metrics().skipped_size(), 0);
    ASSERT_EQ(metricReport.value_metrics().data_size(), 2);
    StatsLogReport::ValueMetricDataWrapper valueMetrics;
    sortMetricDataByDimensionsValue(metricReport.value_metrics(), &valueMetrics);

    EXPECT_THAT(
            valueMetrics.data(),
            UnorderedElementsAre(
                    AllOf(Not(HasDimensionInWhat()), WithSliceByState(0, -1), IsValueLong(600, 0)),
                    AllOf(Not(HasDimensionInWhat()),
                          WithSliceByState(0, OverlayStateChanged::ENTERED), IsValueLong(1000, 0),
                          IsValueLong(1400, 1), IsValueLong(1800, 2))));
}

#endif
}  // namespace statsd
}  // namespace os
}  // namespace android
