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

#include "condition/CombinationConditionTracker.h"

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

TEST(ConditionTrackerTest, TestUnknownCondition) {
    LogicalOperation operation = LogicalOperation::AND;

    vector<int> children;
    children.push_back(0);
    children.push_back(1);
    children.push_back(2);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kUnknown);
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kTrue);

    EXPECT_EQ(evaluateCombinationCondition(children, operation, conditionResults),
              ConditionState::kUnknown);
}

TEST(ConditionTrackerTest, TestAndCondition) {
    // Set up the matcher
    LogicalOperation operation = LogicalOperation::AND;

    vector<int> children;
    children.push_back(0);
    children.push_back(1);
    children.push_back(2);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kTrue);

    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kTrue);

    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));
}

TEST(ConditionTrackerTest, TestOrCondition) {
    // Set up the matcher
    LogicalOperation operation = LogicalOperation::OR;

    vector<int> children;
    children.push_back(0);
    children.push_back(1);
    children.push_back(2);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kTrue);

    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kFalse);

    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));
}

TEST(ConditionTrackerTest, TestNotCondition) {
    // Set up the matcher
    LogicalOperation operation = LogicalOperation::NOT;

    vector<int> children;
    children.push_back(0);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kTrue);

    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kFalse);
    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));

    children.clear();
    conditionResults.clear();
    EXPECT_EQ(evaluateCombinationCondition(children, operation, conditionResults),
              ConditionState::kUnknown);
}

TEST(ConditionTrackerTest, TestNandCondition) {
    // Set up the matcher
    LogicalOperation operation = LogicalOperation::NAND;

    vector<int> children;
    children.push_back(0);
    children.push_back(1);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kFalse);

    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kFalse);
    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kTrue);
    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));
}

TEST(ConditionTrackerTest, TestNorCondition) {
    // Set up the matcher
    LogicalOperation operation = LogicalOperation::NOR;

    vector<int> children;
    children.push_back(0);
    children.push_back(1);

    vector<ConditionState> conditionResults;
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kFalse);

    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kFalse);
    conditionResults.push_back(ConditionState::kFalse);
    EXPECT_TRUE(evaluateCombinationCondition(children, operation, conditionResults));

    conditionResults.clear();
    conditionResults.push_back(ConditionState::kTrue);
    conditionResults.push_back(ConditionState::kTrue);
    EXPECT_FALSE(evaluateCombinationCondition(children, operation, conditionResults));
}

TEST(ConditionTrackerTest, TestTimestampedCombinationCondition) {
    Predicate predicate1 = CreateHoldingWakelockPredicate();
    Predicate predicate2 = CreateScreenIsOnPredicate();

    Predicate combinationPredicate;
    combinationPredicate.set_id(333);
    combinationPredicate.mutable_combination()->set_operation(LogicalOperation::AND);
    combinationPredicate.mutable_combination()->add_predicate(predicate1.id());
    combinationPredicate.mutable_combination()->add_predicate(predicate2.id());

    sp<SimpleConditionTracker> tracker1 =
            new SimpleConditionTracker(ConfigKey(0, 12345), predicate1.id(), 0);
    sp<SimpleConditionTracker> tracker2 =
            new SimpleConditionTracker(ConfigKey(0, 12345), predicate2.id(), 0);
    sp<CombinationConditionTracker> comboTracker = new CombinationConditionTracker(333, 0);

    unordered_map<int64_t, ConditionProtoAndTracker> allConditionsMap;
    allConditionsMap[predicate1.id()] = {predicate1, tracker1};
    allConditionsMap[predicate2.id()] = {predicate2, tracker2};
    allConditionsMap[combinationPredicate.id()] = {combinationPredicate, comboTracker};

    vector<sp<ConditionTracker>> allConditionTrackers = {tracker1, tracker2, comboTracker};

    unordered_map<int64_t, int> conditionIdIndexMap;
    conditionIdIndexMap[predicate1.id()] = 0;
    conditionIdIndexMap[predicate2.id()] = 1;
    conditionIdIndexMap[combinationPredicate.id()] = 2;

    unordered_map<int64_t, int> trackerNameIndexMap;
    trackerNameIndexMap[predicate1.simple_predicate().start()] = 0;
    trackerNameIndexMap[predicate1.simple_predicate().stop()] = 1;
    trackerNameIndexMap[predicate2.simple_predicate().start()] = 2;
    trackerNameIndexMap[predicate2.simple_predicate().stop()] = 3;

    unordered_set<int64_t> initializedTrackers;
    vector<ConditionState> conditionCache = {ConditionState::kNotEvaluated,
                                             ConditionState::kNotEvaluated,
                                             ConditionState::kNotEvaluated};

    tracker1->init(0, allConditionsMap, allConditionTrackers, conditionIdIndexMap,
                   trackerNameIndexMap, initializedTrackers, conditionCache);
    tracker2->init(1, allConditionsMap, allConditionTrackers, conditionIdIndexMap,
                   trackerNameIndexMap, initializedTrackers, conditionCache);
    comboTracker->init(2, allConditionsMap, allConditionTrackers, conditionIdIndexMap,
                       trackerNameIndexMap, initializedTrackers, conditionCache);

    ConditionKey conditionParameters;

    // Initially should be kUnknown.
    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->isConditionMet(conditionParameters, allConditionTrackers, false, conditionCache);
    EXPECT_EQ(ConditionState::kUnknown, conditionCache[2]);

    // Match start for both
    vector<int> uids = {111};
    vector<string> attributionTags = {"App1"};
    unique_ptr<LogEvent> event1 =
            CreateAcquireWakelockEvent(2 /*timestamp*/, uids, attributionTags, "wl1");
    vector<MatchingState> matcherState1 = {MatchingState::kNotMatched, MatchingState::kNotMatched,
                                           MatchingState::kMatched, MatchingState::kNotMatched};
    unique_ptr<LogEvent> event2 =
            CreateScreenStateChangedEvent(3 /*timestamp*/, android::view::DISPLAY_STATE_ON);
    vector<MatchingState> matcherState2 = {MatchingState::kMatched, MatchingState::kNotMatched,
                                           MatchingState::kNotMatched, MatchingState::kNotMatched};
    vector<uint8_t> changedCache(3, false);
    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->evaluateCondition(*event1, matcherState1, allConditionTrackers, conditionCache,
                                    changedCache);

    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    changedCache = {false, false, false};
    comboTracker->evaluateCondition(*event2, matcherState2, allConditionTrackers, conditionCache,
                                    changedCache);
    EXPECT_TRUE(changedCache[2]);
    EXPECT_EQ(ConditionState::kTrue, conditionCache[2]);

    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->isConditionMet(conditionParameters, allConditionTrackers, false, conditionCache);
    EXPECT_EQ(ConditionState::kTrue, conditionCache[2]);

    int64_t pullTimestampNs = 12345;
    comboTracker->createTimestampedCondition(allConditionTrackers, pullTimestampNs);

    // Stop 1
    std::unique_ptr<LogEvent> event3 = CreateReleaseWakelockEvent(pullTimestampNs + 1 /*timestamp*/,
                                                                  uids, attributionTags, "wl1");
    vector<MatchingState> matcherState3 = {MatchingState::kNotMatched, MatchingState::kNotMatched,
                                           MatchingState::kNotMatched, MatchingState::kMatched};
    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    changedCache = {false, false, false};
    comboTracker->evaluateCondition(*event3, matcherState3, allConditionTrackers, conditionCache,
                                    changedCache);
    EXPECT_TRUE(changedCache[2]);
    EXPECT_EQ(ConditionState::kFalse, conditionCache[2]);

    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->isConditionMet(conditionParameters, allConditionTrackers, false, conditionCache);
    EXPECT_EQ(ConditionState::kFalse, conditionCache[2]);

    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->isConditionMet(conditionParameters, allConditionTrackers, false, conditionCache,
                                 pullTimestampNs);
    EXPECT_EQ(ConditionState::kTrue, conditionCache[2]);

    comboTracker->releaseTimestampedCondition(allConditionTrackers, pullTimestampNs);
    conditionCache = {ConditionState::kNotEvaluated, ConditionState::kNotEvaluated,
                      ConditionState::kNotEvaluated};
    comboTracker->isConditionMet(conditionParameters, allConditionTrackers, false, conditionCache,
                                 pullTimestampNs);
    EXPECT_EQ(ConditionState::kUnknown, conditionCache[2]);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
