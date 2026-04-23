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

#include <gtest/gtest.h>
#include <stdio.h>

#include <vector>

#include "condition/SimpleConditionTracker.h"
#include "condition/condition_util.h"
#include "src/statsd_config.pb.h"
#include "tests/statsd_test_util.h"

using namespace android::os::statsd;
using std::unique_ptr;
using std::unordered_map;
using std::unordered_set;
using std::vector;

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

TEST(ConditionWizardTest, TestConditionWizardTimestampedQuery) {
    Predicate predicate1 = CreateIsInBackgroundPredicate();
    *predicate1.mutable_simple_predicate()->mutable_dimensions() =
            CreateDimensions(util::ACTIVITY_FOREGROUND_STATE_CHANGED, {/*uid field=*/1});

    sp<SimpleConditionTracker> tracker1 =
            new SimpleConditionTracker(ConfigKey(0, 12345), predicate1.id(), 0);

    unordered_map<int64_t, ConditionProtoAndTracker> allConditionsMap;
    allConditionsMap[predicate1.id()] = {predicate1, tracker1};

    vector<sp<ConditionTracker>> allConditionTrackers = {tracker1};

    unordered_map<int64_t, int> conditionIdIndexMap;
    conditionIdIndexMap[predicate1.id()] = 0;

    unordered_map<int64_t, int> trackerNameIndexMap;
    trackerNameIndexMap[predicate1.simple_predicate().start()] = 0;
    trackerNameIndexMap[predicate1.simple_predicate().stop()] = 1;

    unordered_set<int64_t> initializedTrackers;
    vector<ConditionState> conditionCache = {ConditionState::kNotEvaluated};

    tracker1->init(0, allConditionsMap, allConditionTrackers, conditionIdIndexMap,
                   trackerNameIndexMap, initializedTrackers, conditionCache);

    ConditionKey conditionParameters;

    ConditionWizard wizard(allConditionTrackers);

    wizard.query(/*conditionIndex=*/0, conditionParameters, true);

    // start event
    int uid = 111;
    string pkgName = "App1";
    string className = "Activity1";
    unique_ptr<LogEvent> event1 = CreateActivityForegroundStateChangedEvent(
            2 /*timestamp*/, uid, pkgName, className, ActivityForegroundStateChanged::BACKGROUND);
    vector<MatchingState> matcherState = {MatchingState::kMatched, MatchingState::kNotMatched};
    vector<uint8_t> changedCache(1, false);
    conditionCache = {ConditionState::kNotEvaluated};

    tracker1->evaluateCondition(*event1, matcherState, allConditionTrackers, conditionCache,
                                changedCache);

    EXPECT_TRUE(changedCache[0]);
    EXPECT_EQ(conditionCache[0], ConditionState::kTrue);
    std::map<int64_t, HashableDimensionKey> queryKey;
    Field field;
    field.setTag(util::ACTIVITY_FOREGROUND_STATE_CHANGED);
    field.setField(0x00010000);  // uid field
    HashableDimensionKey dimKey;
    dimKey.addValue(FieldValue(field, uid));
    queryKey[predicate1.id()] = dimKey;

    ConditionState state = wizard.query(/*conditionIndex=*/0, queryKey, /*isPartialLink=*/false);
    EXPECT_EQ(state, ConditionState::kTrue);

    int64_t pullTimestamp = 100;
    wizard.createTimestampedCondition(/*conditionIndex=*/0, pullTimestamp);

    // stop event
    unique_ptr<LogEvent> event2 = CreateActivityForegroundStateChangedEvent(
            2 /*timestamp*/, uid, pkgName, className, ActivityForegroundStateChanged::FOREGROUND);
    matcherState = {MatchingState::kNotMatched, MatchingState::kMatched};
    changedCache[0] = false;
    conditionCache = {ConditionState::kNotEvaluated};

    tracker1->evaluateCondition(*event2, matcherState, allConditionTrackers, conditionCache,
                                changedCache);
    EXPECT_TRUE(changedCache[0]);
    EXPECT_EQ(conditionCache[0], ConditionState::kFalse);
    state = wizard.query(/*conditionIndex=*/0, queryKey, /*isPartialLink=*/false);
    EXPECT_EQ(state, ConditionState::kFalse);

    // query on the saved timestamp remains true until it is released.
    state = wizard.query(/*conditionIndex=*/0, queryKey, /*isPartialLink=*/false, pullTimestamp);
    EXPECT_EQ(state, ConditionState::kTrue);

    wizard.releaseTimestampedCondition(/*conditionIndex=*/0, pullTimestamp);
    state = wizard.query(/*conditionIndex=*/0, queryKey, /*isPartialLink=*/false, pullTimestamp);
    EXPECT_EQ(state, ConditionState::kUnknown);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
