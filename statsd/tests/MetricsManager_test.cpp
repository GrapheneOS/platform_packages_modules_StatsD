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

#include <com_android_os_statsd_flags.h>
#include <flag_macros.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <private/android_filesystem_config.h>
#include <stdio.h>

#include <set>
#include <unordered_map>
#include <vector>

#include "metrics/metrics_test_helper.h"
#include "src/condition/ConditionTracker.h"
#include "src/matchers/AtomMatchingTracker.h"
#include "src/metrics/CountMetricProducer.h"
#include "src/metrics/GaugeMetricProducer.h"
#include "src/metrics/MetricProducer.h"
#include "src/metrics/NumericValueMetricProducer.h"
#include "src/metrics/parsing_utils/metrics_manager_util.h"
#include "src/state/StateManager.h"
#include "src/statsd_config.pb.h"
#include "statsd_test_util.h"
#include "statslog_statsdtest.h"

using namespace testing;
using android::sp;
using android::os::statsd::Predicate;
using std::map;
using std::set;
using std::unordered_map;
using std::vector;

namespace flags = com::android::os::statsd::flags;

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

namespace {
const int kConfigId = 12345;
const ConfigKey kConfigKey(0, kConfigId);
const int kMetricId = 3;

const long timeBaseSec = 1000;

StatsdConfig buildEventConfig(bool isRestricted) {
    StatsdConfig config;
    config.set_id(kConfigId);
    if (isRestricted) {
        config.set_restricted_metrics_delegate_package_name("delegate");
    }

    AtomMatcher* eventMatcher = config.add_atom_matcher();
    eventMatcher->set_id(StringToId("SCREEN_IS_ON"));
    SimpleAtomMatcher* simpleAtomMatcher = eventMatcher->mutable_simple_atom_matcher();
    simpleAtomMatcher->set_atom_id(util::SCREEN_STATE_CHANGED);

    EventMetric* metric = config.add_event_metric();
    metric->set_id(kMetricId);
    metric->set_what(StringToId("SCREEN_IS_ON"));
    return config;
}

StatsdConfig buildGoodRestrictedConfig() {
    return buildEventConfig(/*isRestricted*/ true);
}

StatsdConfig buildGoodEventConfig() {
    return buildEventConfig(/*isRestricted*/ false);
}

StatsdConfig buildInvalidEventConfig() {
    StatsdConfig config = buildGoodEventConfig();
    config.clear_atom_matcher();
    return config;
}

set<int32_t> unionSet(const vector<set<int32_t>> sets) {
    set<int32_t> toRet;
    for (const set<int32_t>& s : sets) {
        toRet.insert(s.begin(), s.end());
    }
    return toRet;
}

}  // anonymous namespace

TEST(MetricsManagerTest, TestLogSources) {
    string app1 = "app1";
    set<int32_t> app1Uids = {1111, 11111};
    string app2 = "app2";
    set<int32_t> app2Uids = {2222};
    string app3 = "app3";
    set<int32_t> app3Uids = {3333, 1111};

    map<string, set<int32_t>> pkgToUids;
    pkgToUids[app1] = app1Uids;
    pkgToUids[app2] = app2Uids;
    pkgToUids[app3] = app3Uids;

    int32_t atom1 = 10, atom2 = 20, atom3 = 30;
    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(_))
            .Times(4)
            .WillRepeatedly(Invoke([&pkgToUids](const string& pkg) {
                const auto& it = pkgToUids.find(pkg);
                if (it != pkgToUids.end()) {
                    return it->second;
                }
                return set<int32_t>();
            }));
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config;
    config.add_allowed_log_source("AID_SYSTEM");
    config.add_allowed_log_source(app1);
    config.add_default_pull_packages("AID_SYSTEM");
    config.add_default_pull_packages("AID_ROOT");

    const set<int32_t> defaultPullUids = {AID_SYSTEM, AID_ROOT};

    PullAtomPackages* pullAtomPackages = config.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom1);
    pullAtomPackages->add_packages(app1);
    pullAtomPackages->add_packages(app3);

    pullAtomPackages = config.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom2);
    pullAtomPackages->add_packages(app2);
    pullAtomPackages->add_packages("AID_STATSD");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);
    EXPECT_TRUE(metricsManager.isConfigValid());

    EXPECT_TRUE(metricsManager.mLogSourceHandler->checkLogCredentials(AID_SYSTEM, 100));
    EXPECT_THAT(app1Uids, Each(ResultOf(
                                  [&metricsManager](int32_t uid) {
                                      return metricsManager.mLogSourceHandler->checkLogCredentials(
                                              uid, 100);
                                  },
                                  IsTrue())));
    EXPECT_FALSE(metricsManager.mLogSourceHandler->checkLogCredentials(AID_NOBODY, 100));
    EXPECT_THAT(metricsManager.mDefaultPullUids, ContainerEq(defaultPullUids));

    vector<int32_t> atom1Uids = metricsManager.getPullAtomUids(atom1);
    EXPECT_THAT(atom1Uids,
                UnorderedElementsAreArray(unionSet({defaultPullUids, app1Uids, app3Uids})));

    vector<int32_t> atom2Uids = metricsManager.getPullAtomUids(atom2);
    EXPECT_THAT(atom2Uids,
                UnorderedElementsAreArray(unionSet({defaultPullUids, app2Uids, {AID_STATSD}})));

    vector<int32_t> atom3Uids = metricsManager.getPullAtomUids(atom3);
    EXPECT_THAT(atom3Uids, UnorderedElementsAreArray(defaultPullUids));
}

TEST(MetricsManagerTest, TestLogSourcesOnConfigUpdate) {
    string app1 = "app1";
    set<int32_t> app1Uids = {11110, 11111};
    string app2 = "app2";
    set<int32_t> app2Uids = {22220};
    string app3 = "app3";
    set<int32_t> app3Uids = {33330, 11110};

    map<string, set<int32_t>> pkgToUids;
    pkgToUids[app1] = app1Uids;
    pkgToUids[app2] = app2Uids;
    pkgToUids[app3] = app3Uids;

    int32_t atom1 = 10, atom2 = 20, atom3 = 30;
    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(_))
            .Times(8)
            .WillRepeatedly(Invoke([&pkgToUids](const string& pkg) {
                const auto& it = pkgToUids.find(pkg);
                if (it != pkgToUids.end()) {
                    return it->second;
                }
                return set<int32_t>();
            }));
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config;
    config.add_allowed_log_source(app1);
    config.add_default_pull_packages("AID_SYSTEM");
    config.add_default_pull_packages("AID_ROOT");

    PullAtomPackages* pullAtomPackages = config.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom1);
    pullAtomPackages->add_packages(app1);
    pullAtomPackages->add_packages(app3);

    pullAtomPackages = config.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom2);
    pullAtomPackages->add_packages(app2);
    pullAtomPackages->add_packages("AID_STATSD");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);
    EXPECT_TRUE(metricsManager.isConfigValid());

    // Update with new allowed log sources.
    StatsdConfig newConfig;
    newConfig.add_allowed_log_source(app2);
    newConfig.add_default_pull_packages("AID_SYSTEM");
    newConfig.add_default_pull_packages("AID_STATSD");

    pullAtomPackages = newConfig.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom2);
    pullAtomPackages->add_packages(app1);
    pullAtomPackages->add_packages(app3);

    pullAtomPackages = newConfig.add_pull_atom_packages();
    pullAtomPackages->set_atom_id(atom3);
    pullAtomPackages->add_packages(app2);
    pullAtomPackages->add_packages("AID_ADB");

    metricsManager.updateConfig(newConfig, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));
    EXPECT_TRUE(metricsManager.isConfigValid());

    EXPECT_THAT(app2Uids, Each(ResultOf(
                                  [&metricsManager](int32_t uid) {
                                      return metricsManager.mLogSourceHandler->checkLogCredentials(
                                              uid, 100);
                                  },
                                  IsTrue())));
    EXPECT_THAT(app1Uids, Each(ResultOf(
                                  [&metricsManager](int32_t uid) {
                                      return metricsManager.mLogSourceHandler->checkLogCredentials(
                                              uid, 100);
                                  },
                                  IsFalse())));
    const set<int32_t> defaultPullUids = {AID_SYSTEM, AID_STATSD};
    EXPECT_THAT(metricsManager.mDefaultPullUids, ContainerEq(defaultPullUids));

    vector<int32_t> atom1Uids = metricsManager.getPullAtomUids(atom1);
    EXPECT_THAT(atom1Uids, UnorderedElementsAreArray(defaultPullUids));

    vector<int32_t> atom2Uids = metricsManager.getPullAtomUids(atom2);
    EXPECT_THAT(atom2Uids,
                UnorderedElementsAreArray(unionSet({defaultPullUids, app1Uids, app3Uids})));

    vector<int32_t> atom3Uids = metricsManager.getPullAtomUids(atom3);
    EXPECT_THAT(atom3Uids,
                UnorderedElementsAreArray(unionSet({defaultPullUids, app2Uids, {AID_ADB}})));
}

struct MetricsManagerServerFlagParam {
    string flagValue;
    string label;
};

class MetricsManagerTest_SPlus
    : public ::testing::Test,
      public ::testing::WithParamInterface<MetricsManagerServerFlagParam> {
protected:
    void SetUp() override {
        if (shouldSkipTest()) {
            GTEST_SKIP() << skipReason();
        }
    }

    bool shouldSkipTest() const {
        return !isAtLeastS();
    }

    string skipReason() const {
        return "Skipping MetricsManagerTest_SPlus because device is not S+";
    }

    std::optional<string> originalFlagValue;
};

INSTANTIATE_TEST_SUITE_P(
        MetricsManagerTest_SPlus, MetricsManagerTest_SPlus,
        testing::ValuesIn<MetricsManagerServerFlagParam>({
                // Server flag values
                {FLAG_TRUE, "ServerFlagTrue"},
                {FLAG_FALSE, "ServerFlagFalse"},
        }),
        [](const testing::TestParamInfo<MetricsManagerTest_SPlus::ParamType>& info) {
            return info.param.label;
        });

TEST(MetricsManagerTest, TestCheckLogCredentialsAllowlistedAtom) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config;
    config.add_whitelisted_atom_ids(3);
    config.add_whitelisted_atom_ids(4);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    const int32_t customAppUid = AID_APP_START + 1;
    LogEvent event(customAppUid /* uid */, 0 /* pid */);
    CreateNoValuesLogEvent(&event, 10 /* atom id */, 0 /* timestamp */);
    EXPECT_FALSE(metricsManager.checkLogCredentials(event));

    CreateNoValuesLogEvent(&event, 3 /* atom id */, 0 /* timestamp */);
    EXPECT_TRUE(metricsManager.checkLogCredentials(event));

    CreateNoValuesLogEvent(&event, 4 /* atom id */, 0 /* timestamp */);
    EXPECT_TRUE(metricsManager.checkLogCredentials(event));
}

TEST(MetricsManagerTest, TestStateGlobalAtomAllowedFromAnyUid) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.add_whitelisted_atom_ids(util::SCREEN_STATE_CHANGED);

    State state;
    state.set_id(1);
    state.set_atom_id(util::SCREEN_STATE_CHANGED);

    *config.add_state() = state;

    config.mutable_count_metric(0)->add_slice_by_state(state.id());

    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);
    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  globalStateManager, queue);

    EXPECT_EQ(0, globalStateManager->getStateTrackersCount());

    if (flags::partial_invalid_configs()) {
        EXPECT_TRUE(metricsManager.isConfigValid());
        auto& invalidEntities = metricsManager.mInvalidEntities;
        EXPECT_THAT(invalidEntities.size(), 2);
        InvalidEntityKey key1 = {util::SCREEN_STATE_CHANGED, INVALID_ENTITY_TYPE_STATE};
        EXPECT_EQ(invalidEntities[key1],
                  createInvalidConfigReasonWithState(
                          INVALID_CONFIG_REASON_STATE_GLOBAL_ATOM_ALLOWED_FROM_ANY_UID, 1,
                          util::SCREEN_STATE_CHANGED));
        InvalidEntityKey key2 = {StringToId("Count"), INVALID_ENTITY_TYPE_METRIC};
        EXPECT_EQ(invalidEntities[key2],
                  createInvalidConfigReasonWithState(INVALID_CONFIG_REASON_METRIC_STATE_NOT_FOUND,
                                                     StringToId("Count"), 1));
    } else {
        EXPECT_FALSE(metricsManager.isConfigValid());
    }
}

TEST_P(MetricsManagerTest_SPlus, TestRestrictedMetricsConfig) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildGoodRestrictedConfig();
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_restricted_metrics_delegate_package_name("rm");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    if (isAtLeastU()) {
        EXPECT_TRUE(metricsManager.isConfigValid());
    } else {
        const auto& reason = metricsManager.mInvalidEntities[InvalidEntityKey{
                kConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}];
        EXPECT_EQ(reason.reason, INVALID_CONFIG_REASON_RESTRICTED_METRIC_NOT_ENABLED);
        ASSERT_FALSE(metricsManager.isConfigValid());
    }
}

TEST_P(MetricsManagerTest_SPlus, TestRestrictedMetricsConfigUpdate) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildGoodRestrictedConfig();
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_restricted_metrics_delegate_package_name("rm");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    StatsdConfig config2 = buildGoodRestrictedConfig();
    metricsManager.updateConfig(config, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));

    if (isAtLeastU()) {
        EXPECT_TRUE(metricsManager.isConfigValid());
    } else {
        const auto& reason = metricsManager.mInvalidEntities[InvalidEntityKey{
                kConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}];
        EXPECT_EQ(reason.reason, INVALID_CONFIG_REASON_RESTRICTED_METRIC_NOT_ENABLED);
        ASSERT_FALSE(metricsManager.isConfigValid());
    }
}

TEST(MetricsManagerTest, TestMaxMetricsMemoryKb) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = 8 * 1024;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_max_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    EXPECT_EQ(memoryLimitKb, metricsManager.getMaxMetricsBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestMaxMetricsMemoryKbOnConfigUpdate) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = 8 * 1024;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_max_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    EXPECT_EQ(memoryLimitKb, metricsManager.getMaxMetricsBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());

    // Update with new memory limit
    size_t newMemoryLimitKb = 10 * 1024;
    StatsdConfig newConfig;
    newConfig.add_allowed_log_source("AID_SYSTEM");
    newConfig.set_max_metrics_memory_kb(newMemoryLimitKb);

    metricsManager.updateConfig(newConfig, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));
    EXPECT_EQ(newMemoryLimitKb, metricsManager.getMaxMetricsBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestMaxMetricsMemoryKbInvalid) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = (StatsdStats::kHardMaxMetricsBytesPerConfig / 1024) + 1;
    size_t defaultMemoryLimit = StatsdStats::kDefaultMaxMetricsBytesPerConfig;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_max_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    // Since 20MB + 1B is invalid for the memory limit, we default back to 2MB
    EXPECT_EQ(defaultMemoryLimit, metricsManager.getMaxMetricsBytes());
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestGetTriggerMemoryKb) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = 8 * 1024;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_soft_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    EXPECT_EQ(memoryLimitKb, metricsManager.getTriggerGetDataBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestGetTriggerMemoryKbOnConfigUpdate) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = 8 * 1024;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_soft_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    EXPECT_EQ(memoryLimitKb, metricsManager.getTriggerGetDataBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());

    // Update with new memory limit
    size_t newMemoryLimitKb = 9 * 1024;
    StatsdConfig newConfig;
    newConfig.add_allowed_log_source("AID_SYSTEM");
    newConfig.set_soft_metrics_memory_kb(newMemoryLimitKb);

    metricsManager.updateConfig(newConfig, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));
    EXPECT_EQ(newMemoryLimitKb, metricsManager.getTriggerGetDataBytes() / 1024);
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestGetTriggerMemoryKbInvalid) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t memoryLimitKb = (StatsdStats::kHardMaxTriggerGetDataBytes / 1024) + 1;
    size_t defaultMemoryLimit = StatsdStats::kDefaultBytesPerConfigTriggerGetData;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");
    config.set_soft_metrics_memory_kb(memoryLimitKb);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    // Since 10MB + 1B is invalid for the memory limit, we default back to 192KB
    EXPECT_EQ(defaultMemoryLimit, metricsManager.getTriggerGetDataBytes());
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestGetTriggerMemoryKbUnset) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    size_t defaultMemoryLimit = StatsdStats::kDefaultBytesPerConfigTriggerGetData;

    StatsdConfig config = buildGoodConfig(kConfigId);
    config.add_allowed_log_source("AID_SYSTEM");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    // Since the memory limit is unset, we default back to 192KB
    EXPECT_EQ(defaultMemoryLimit, metricsManager.getTriggerGetDataBytes());
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestInvalidEntitiesClearedOnConfigUpdate) {
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildInvalidEventConfig();
    config.add_allowed_log_source("AID_SYSTEM");

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  sp<StateManager>::make(queue), queue);

    InvalidConfigReason invalidConfigReason =
            metricsManager.mInvalidEntities[{kMetricId, INVALID_ENTITY_TYPE_METRIC}];
    EXPECT_EQ(invalidConfigReason.reason, INVALID_CONFIG_REASON_METRIC_MATCHER_NOT_FOUND);
    EXPECT_TRUE(metricsManager.isConfigValid());

    StatsdConfig newConfig = buildGoodEventConfig();
    metricsManager.updateConfig(newConfig, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));

    EXPECT_EQ(metricsManager.mInvalidEntities.size(), 0);
    EXPECT_TRUE(metricsManager.isConfigValid());
}

TEST(MetricsManagerTest, TestInvalidConfigByteSize) {
    StatsdStats::getInstance().reset();
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildInvalidEventConfig();

    auto metricsManager = sp<MetricsManager>::make(
            kConfigKey, config, timeBaseSec, timeBaseSec, uidMap, pullerManager,
            anomalyAlarmMonitor, periodicAlarmMonitor, sp<StateManager>::make(queue), queue);
    EXPECT_TRUE(metricsManager->isConfigValid());
    EXPECT_EQ(metricsManager->getByteSizeInfo().totalBytes, 0L);
}

TEST(MetricsManagerTest, TestGoodConfigByteSize) {
    StatsdStats::getInstance().reset();
    sp<UidMap> uidMap;
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildGoodEventConfig();

    auto metricsManager = sp<MetricsManager>::make(
            kConfigKey, config, timeBaseSec, timeBaseSec, uidMap, pullerManager,
            anomalyAlarmMonitor, periodicAlarmMonitor, sp<StateManager>::make(queue), queue);

    EXPECT_TRUE(metricsManager->isConfigValid());
    EXPECT_EQ(metricsManager->getByteSizeInfo().totalBytes, 0L);
}

TEST(MetricsManagerTest, TestScopedStateManagerInitialization) {
    sp<UidMap> uidMap = new UidMap();
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);

    // Config without scoped_state_atom
    StatsdConfig config1 = buildGoodEventConfig();
    config1.add_allowed_log_source("AID_SYSTEM");

    MetricsManager metricsManager1(kConfigKey, config1, timeBaseSec, timeBaseSec, uidMap,
                                   pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                   globalStateManager, queue);
    EXPECT_EQ(metricsManager1.mScopedStateManager, nullptr);

    // Config with scoped_state_atom
    StatsdConfig config2 = buildGoodEventConfig();
    config2.add_allowed_log_source("AID_SYSTEM");
    config2.add_scoped_state_atom()->set_atom_id(100);

    MetricsManager metricsManager2(kConfigKey, config2, timeBaseSec, timeBaseSec, uidMap,
                                   pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                   globalStateManager, queue);
    EXPECT_NE(metricsManager2.mScopedStateManager, nullptr);
}

TEST_WITH_FLAGS(MetricsManagerTest, TestScopedStateManagerFiltering,
                REQUIRES_FLAGS_ENABLED(ACONFIG_FLAG(com::android::os::statsd::flags,
                                                    async_pulls))) {
    string app1 = "app1";
    int32_t app1Uid = 10001;
    int32_t unauthorizedUid = 10002;
    int32_t scopedAtomId = util::SCREEN_STATE_CHANGED;
    int32_t whitelistedScopedAtomId = util::PLUGGED_STATE_CHANGED;

    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(app1)).WillRepeatedly(Return(set<int32_t>{app1Uid}));

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    std::atomic_bool stopThread = false;
    std::thread queueThread = startAsyncQueueThread(*queue, stopThread);
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);

    StatsdConfig config;
    config.set_id(kConfigId);
    config.add_allowed_log_source(app1);
    config.add_scoped_state_atom()->set_atom_id(scopedAtomId);
    config.add_scoped_state_atom()->set_atom_id(whitelistedScopedAtomId);
    config.add_whitelisted_atom_ids(whitelistedScopedAtomId);

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  globalStateManager, queue);
    ASSERT_NE(metricsManager.mScopedStateManager, nullptr);

    sp<StrictMock<MockStateListener>> listener = new StrictMock<MockStateListener>();
    metricsManager.mScopedStateManager->addStateTracker(scopedAtomId)->registerListener(listener);
    metricsManager.mScopedStateManager->addStateTracker(whitelistedScopedAtomId)
            ->registerListener(listener);

    // 1. Regular Scoped Atom: Allowed UID -> Processed
    std::unique_ptr<LogEvent> event1 = CreateScreenStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 100, android::view::DisplayStateEnum::DISPLAY_STATE_ON,
            app1Uid);
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(1);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(1).WillRepeatedly(Return(true));
    EXPECT_CALL(*listener, onStateChanged(_, scopedAtomId, _, _, _)).Times(1);
    metricsManager.onLogEvent(*event1);
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());

    // 2. Regular Scoped Atom: Unauthorized UID -> Ignored
    std::unique_ptr<LogEvent> event2 = CreateScreenStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 200, android::view::DisplayStateEnum::DISPLAY_STATE_OFF,
            unauthorizedUid);
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(0);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(0);
    EXPECT_CALL(*listener, onStateChanged(_, scopedAtomId, _, _, _)).Times(0);
    metricsManager.onLogEvent(*event2);
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());

    // 3. Whitelisted Scoped Atom: Unauthorized UID -> Processed
    std::unique_ptr<LogEvent> event3 = CreateBatteryStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 300, BatteryPluggedStateEnum::BATTERY_PLUGGED_AC,
            unauthorizedUid);
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(1);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(1).WillRepeatedly(Return(true));
    EXPECT_CALL(*listener, onStateChanged(_, whitelistedScopedAtomId, _, _, _)).Times(1);
    metricsManager.onLogEvent(*event3);
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());
    waitAndStopAsyncQueueThread(*queue, stopThread, queueThread);
}

TEST_WITH_FLAGS(MetricsManagerTest, TestScopedStateManagerConfigUpdate_Modify,
                REQUIRES_FLAGS_ENABLED(ACONFIG_FLAG(com::android::os::statsd::flags,
                                                    async_pulls))) {
    string app1 = "app1";
    int32_t app1Uid = 10001;
    string app2 = "app2";
    int32_t app2Uid = 10002;
    int32_t atom1 = util::SCREEN_STATE_CHANGED;
    int32_t atom2 = util::PLUGGED_STATE_CHANGED;

    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(app1)).WillRepeatedly(Return(set<int32_t>{app1Uid}));
    EXPECT_CALL(*uidMap, getAppUid(app2)).WillRepeatedly(Return(set<int32_t>{app2Uid}));

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    std::atomic_bool stopThread = false;
    std::thread queueThread = startAsyncQueueThread(*queue, stopThread);
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);

    // Start with scoped atom1 and app1 allowed.
    StatsdConfig config1;
    config1.set_id(kConfigId);
    config1.add_allowed_log_source(app1);
    config1.add_scoped_state_atom()->set_atom_id(atom1);

    MetricsManager metricsManager(kConfigKey, config1, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  globalStateManager, queue);
    ASSERT_NE(metricsManager.mScopedStateManager, nullptr);
    sp<StrictMock<MockStateListener>> listener = new StrictMock<MockStateListener>();
    metricsManager.mScopedStateManager->addStateTracker(atom1)->registerListener(listener);

    // app1 is allowed for atom1.
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(1);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(1).WillRepeatedly(Return(true));
    EXPECT_CALL(*listener, onStateChanged(_, atom1, _, _, _)).Times(1);
    metricsManager.onLogEvent(*CreateScreenStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 100, android::view::DisplayStateEnum::DISPLAY_STATE_ON,
            app1Uid));
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());

    // Update with DIFFERENT allowed source (app2) and DIFFERENT scoped atom (atom2).
    StatsdConfig config2;
    config2.set_id(kConfigId);
    config2.add_allowed_log_source(app2);
    config2.add_scoped_state_atom()->set_atom_id(atom2);

    metricsManager.updateConfig(config2, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));
    ASSERT_NE(metricsManager.mScopedStateManager, nullptr);
    metricsManager.mScopedStateManager->addStateTracker(atom2)->registerListener(listener);

    // app1 is NO LONGER allowed for atom2.
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(0);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(0);
    EXPECT_CALL(*listener, onStateChanged(_, _, _, _, _)).Times(0);
    metricsManager.onLogEvent(*CreateBatteryStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 200, BatteryPluggedStateEnum::BATTERY_PLUGGED_AC, app1Uid));
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());

    // app2 IS NOW allowed for atom2.
    EXPECT_CALL(*listener, prepareForAsyncEvent(_)).Times(1);
    EXPECT_CALL(*listener, shouldRunAsync()).Times(1).WillRepeatedly(Return(true));
    EXPECT_CALL(*listener, onStateChanged(_, atom2, _, _, _)).Times(1);
    metricsManager.onLogEvent(*CreateBatteryStateChangedEvent(
            timeBaseSec * NS_PER_SEC + 300, BatteryPluggedStateEnum::BATTERY_PLUGGED_NONE,
            app2Uid));
    waitForAsyncThread(*queue);
    Mock::VerifyAndClearExpectations(listener.get());
    waitAndStopAsyncQueueThread(*queue, stopThread, queueThread);
}

TEST(MetricsManagerTest, TestScopedStateManagerConfigUpdate_Remove) {
    string app1 = "app1";
    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(app1)).WillRepeatedly(Return(set<int32_t>{10001}));

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);

    // Config with a scoped atom.
    StatsdConfig configWithScoped;
    configWithScoped.set_id(kConfigId);
    configWithScoped.add_allowed_log_source(app1);
    configWithScoped.add_scoped_state_atom()->set_atom_id(100);

    MetricsManager metricsManager(kConfigKey, configWithScoped, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  globalStateManager, queue);
    ASSERT_NE(metricsManager.mScopedStateManager, nullptr);

    // Update to config WITHOUT scoped atoms.
    StatsdConfig configWithoutScoped;
    configWithoutScoped.set_id(kConfigId);

    metricsManager.updateConfig(configWithoutScoped, timeBaseSec, timeBaseSec, anomalyAlarmMonitor,
                                periodicAlarmMonitor, sp<StateManager>::make(queue));
    EXPECT_EQ(metricsManager.mScopedStateManager, nullptr);
}

TEST(MetricsManagerTest, TestScopedAndGlobalStateManagerCoexistence) {
    string app1 = "app1";
    int32_t app1Uid = 10001;
    int32_t scopedAtomId = util::PLUGGED_STATE_CHANGED;
    int32_t globalAtomId = util::SCREEN_STATE_CHANGED;

    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(app1)).WillRepeatedly(Return(set<int32_t>{app1Uid}));

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(kConfigKey, _)).Times(1);
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(kConfigKey, _)).Times(1);

    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;
    sp<StateManager> globalStateManager = sp<StateManager>::make(queue);

    StatsdConfig config;
    config.set_id(kConfigId);
    config.add_allowed_log_source(app1);
    config.add_scoped_state_atom()->set_atom_id(scopedAtomId);

    auto matcher1 = config.add_atom_matcher();
    matcher1->set_id(123);
    matcher1->mutable_simple_atom_matcher()->set_atom_id(globalAtomId);

    auto matcher2 = config.add_atom_matcher();
    matcher2->set_id(456);
    matcher2->mutable_simple_atom_matcher()->set_atom_id(scopedAtomId);

    auto state1 = config.add_state();
    state1->set_id(789);
    state1->set_atom_id(globalAtomId);

    auto metric = config.add_count_metric();
    metric->set_id(111);
    metric->set_what(123);            // matcher1
    metric->add_slice_by_state(789);  // global state

    auto state2 = config.add_state();
    state2->set_id(456);
    state2->set_atom_id(scopedAtomId);

    auto metric2 = config.add_count_metric();
    metric2->set_id(222);
    metric2->set_what(456);            // matcher2
    metric2->add_slice_by_state(456);  // scoped state

    MetricsManager metricsManager(kConfigKey, config, timeBaseSec, timeBaseSec, uidMap,
                                  pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
                                  globalStateManager, queue);
    EXPECT_TRUE(metricsManager.isConfigValid());
    ASSERT_NE(metricsManager.mScopedStateManager, nullptr);

    // Verify that scopedAtomId is tracked in SCOPED state manager.
    EXPECT_NE(metricsManager.mScopedStateManager->getStateTrackerOrNull(scopedAtomId), nullptr);

    // Verify that globalAtomId is not tracked in SCOPED state manager.
    EXPECT_EQ(metricsManager.mScopedStateManager->getStateTrackerOrNull(globalAtomId), nullptr);
}

TEST(MetricsManagerTest, TestRejectedAtomsStatsdStats) {
    StatsdConfig config;
    config.set_id(12345);
    config.add_allowed_log_source("AID_SYSTEM");

    // Add an atom matcher for atom 200 so it is interesting to this config.
    auto atomMatcher = config.add_atom_matcher();
    atomMatcher->set_id(111);
    auto simpleAtomMatcher = atomMatcher->mutable_simple_atom_matcher();
    simpleAtomMatcher->set_atom_id(200);

    sp<MockUidMap> uidMap = new StrictMock<MockUidMap>();
    EXPECT_CALL(*uidMap, getHostUidOrSelf(_)).WillRepeatedly(ReturnArg<0>());
    EXPECT_CALL(*uidMap, getAppUid(_)).WillRepeatedly(Return(set<int32_t>()));

    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<MockStatsPullerManager> pullerManager = new StrictMock<MockStatsPullerManager>(queue);
    EXPECT_CALL(*pullerManager, RegisterPullUidProvider(ConfigKey(0, 12345), _)).Times(AnyNumber());
    EXPECT_CALL(*pullerManager, UnregisterPullUidProvider(ConfigKey(0, 12345), _))
            .Times(AnyNumber());

    MetricsManager metricsManager(ConfigKey(0, 12345), config, 1000, 1000, uidMap, pullerManager,
                                  nullptr, nullptr, sp<StateManager>::make(queue), queue);

    StatsdStats::getInstance().reset();
    StatsdStats::getInstance().noteConfigReceived(ConfigKey(0, 12345), 2, 3, 4, 5, {}, {});

    // 1. Check allowed event (AID_SYSTEM) -> returns true, no drop recorded
    LogEvent allowedEvent(AID_SYSTEM, 0);
    CreateNoValuesLogEvent(&allowedEvent, 100, 0);
    EXPECT_TRUE(metricsManager.checkLogCredentials(allowedEvent));

    // 2. Check unauthorized event (AID_NOBODY) -> returns false, records drop for atom 200 in
    // StatsdStats!
    LogEvent rejectedEvent1(AID_NOBODY, 0);
    CreateNoValuesLogEvent(&rejectedEvent1, 200, 0);
    EXPECT_FALSE(metricsManager.checkLogCredentials(rejectedEvent1));

    auto statsIt = StatsdStats::getInstance().mConfigStats.find(ConfigKey(0, 12345));
    ASSERT_NE(statsIt, StatsdStats::getInstance().mConfigStats.end());
    const auto& rejectedStats = statsIt->second->rejected_atom_stats;

    ASSERT_EQ(1, rejectedStats.size());
    EXPECT_EQ(1, rejectedStats.at(200));
}

StatsdConfig buildConfigWithTwoDifferentMetrics() {
    StatsdConfig config;
    config.set_id(kConfigId);

    AtomMatcher* eventMatcher1 = config.add_atom_matcher();
    eventMatcher1->set_id(StringToId("SCREEN_IS_ON"));
    SimpleAtomMatcher* simpleAtomMatcher1 = eventMatcher1->mutable_simple_atom_matcher();
    simpleAtomMatcher1->set_atom_id(util::SCREEN_STATE_CHANGED);

    AtomMatcher* eventMatcher2 = config.add_atom_matcher();
    eventMatcher2->set_id(StringToId("PLUGGED_IS_AC"));
    SimpleAtomMatcher* simpleAtomMatcher2 = eventMatcher2->mutable_simple_atom_matcher();
    simpleAtomMatcher2->set_atom_id(util::PLUGGED_STATE_CHANGED);

    EventMetric* metric1 = config.add_event_metric();
    metric1->set_id(1111);
    metric1->set_what(StringToId("SCREEN_IS_ON"));

    EventMetric* metric2 = config.add_event_metric();
    metric2->set_id(2222);
    metric2->set_what(StringToId("PLUGGED_IS_AC"));

    return config;
}

TEST(MetricsManagerTest, TestGetByteSizeInfo) {
    sp<UidMap> uidMap = new UidMap();
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = new StatsPullerManager(queue);
    sp<AlarmMonitor> anomalyAlarmMonitor;
    sp<AlarmMonitor> periodicAlarmMonitor;

    StatsdConfig config = buildConfigWithTwoDifferentMetrics();
    config.add_allowed_log_source("AID_SYSTEM");

    auto metricsManager = sp<MetricsManager>::make(
            kConfigKey, config, timeBaseSec, timeBaseSec, uidMap, pullerManager,
            anomalyAlarmMonitor, periodicAlarmMonitor, sp<StateManager>::make(queue), queue);

    EXPECT_TRUE(metricsManager->isConfigValid());

    // Initially both should be 0
    MetricsManager::ByteSizeInfo byteSizeInfo = metricsManager->getByteSizeInfo();
    EXPECT_EQ(byteSizeInfo.totalBytes, 0);
    EXPECT_EQ(byteSizeInfo.maxMetricId, 0);
    EXPECT_EQ(byteSizeInfo.maxMetricBytes, 0);

    // Log event for metric 1 (SCREEN_STATE_CHANGED)
    LogEvent event1(AID_SYSTEM, 0);
    CreateNoValuesLogEvent(&event1, util::SCREEN_STATE_CHANGED, 1000);
    metricsManager->onLogEvent(event1);

    // Now metric 1 should have some size, metric 2 should be 0.
    byteSizeInfo = metricsManager->getByteSizeInfo();
    EXPECT_GT(byteSizeInfo.totalBytes, 0);
    EXPECT_EQ(byteSizeInfo.maxMetricId, 1111);
    EXPECT_EQ(byteSizeInfo.maxMetricBytes, byteSizeInfo.totalBytes);

    size_t metric1Size = byteSizeInfo.totalBytes;

    // Log event for metric 2 (PLUGGED_STATE_CHANGED)
    LogEvent event2(AID_SYSTEM, 0);
    CreateNoValuesLogEvent(&event2, util::PLUGGED_STATE_CHANGED, 2000);
    metricsManager->onLogEvent(event2);

    // Log another event for metric 2 to make it definitely larger.
    LogEvent event3(AID_SYSTEM, 0);
    CreateNoValuesLogEvent(&event3, util::PLUGGED_STATE_CHANGED, 3000);
    metricsManager->onLogEvent(event3);

    byteSizeInfo = metricsManager->getByteSizeInfo();
    EXPECT_GT(byteSizeInfo.totalBytes, metric1Size);
    EXPECT_EQ(byteSizeInfo.maxMetricId, 2222);
    // metric 2 should be larger than metric 1
    EXPECT_GT(byteSizeInfo.maxMetricBytes, metric1Size);
    // totalBytes should be sum of both
    EXPECT_EQ(byteSizeInfo.totalBytes, metric1Size + byteSizeInfo.maxMetricBytes);
}

}  // namespace statsd
}  // namespace os
}  // namespace android

#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
