/*
 * Copyright (C) 2017 The Android Open Source Project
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

#ifndef COMBINATION_CONDITION_TRACKER_H
#define COMBINATION_CONDITION_TRACKER_H

#include "ConditionTracker.h"
#include "src/statsd_config.pb.h"

namespace android {
namespace os {
namespace statsd {

class CombinationConditionTracker : public ConditionTracker {
public:
    CombinationConditionTracker(int64_t id, const uint64_t protoHash);

    ~CombinationConditionTracker();

    const std::optional<InvalidConfigReason> isTrackerValid(
            const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
            std::unordered_set<int64_t>& stack) const override;

    void init(const int index,
              const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
              const std::vector<sp<ConditionTracker>>& allConditionTrackers,
              const std::unordered_map<int64_t, int>& conditionIdIndexMap,
              const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
              std::unordered_set<int64_t>& initializedTrackers,
              std::vector<ConditionState>& conditionCache) override;

    void onConfigUpdated(
            const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
            int index, const std::vector<sp<ConditionTracker>>& allConditionTrackers,
            const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
            const std::unordered_map<int64_t, int>& conditionTrackerMap) override;

    void evaluateCondition(const LogEvent& event,
                           const std::vector<MatchingState>& eventMatcherValues,
                           const std::vector<sp<ConditionTracker>>& mAllConditions,
                           std::vector<ConditionState>& conditionCache,
                           std::vector<uint8_t>& changedCache) override;

    void isConditionMet(const ConditionKey& conditionParameters,
                        const std::vector<sp<ConditionTracker>>& allConditions,
                        const bool isPartialLink,
                        std::vector<ConditionState>& conditionCache) const override;

    void isConditionMet(const ConditionKey& conditionParameters,
                        const std::vector<sp<ConditionTracker>>& allConditions,
                        const bool isPartialLink, std::vector<ConditionState>& conditionCache,
                        const int64_t timestampNs) const override;

    void createTimestampedCondition(const std::vector<sp<ConditionTracker>>& allConditions,
                                    const int64_t timestampNs) override;

    void releaseTimestampedCondition(const std::vector<sp<ConditionTracker>>& allConditions,
                                     const int64_t timestampNs) override;

    std::optional<std::set<HashableDimensionKey>> getChangedToTrueDimensions(
            const std::vector<sp<ConditionTracker>>& allConditions) const override;

    std::optional<std::set<HashableDimensionKey>> getChangedToFalseDimensions(
            const std::vector<sp<ConditionTracker>>& allConditions) const override;

    bool IsSimpleCondition() const override {
        return false;
    }

    bool IsChangedDimensionTrackable() const override;

    bool equalOutputDimensions(const std::vector<sp<ConditionTracker>>& allConditions,
                               const std::vector<Matcher>& dimensions) const override;

    std::optional<std::map<HashableDimensionKey, int>> getSlicedDimensionMap(
            const std::vector<sp<ConditionTracker>>& allConditions) const override;

private:
    LogicalOperation mLogicalOperation;

    // Store index of the children Predicates.
    // We don't store string name of the Children, because we want to get rid of the hash map to
    // map the name to object. We don't want to store smart pointers to children, because it
    // increases the risk of circular dependency and memory leak.
    std::vector<int> mChildren;

    std::vector<int> mSlicedChildren;
    std::vector<int> mUnSlicedChildren;

    FRIEND_TEST(ConfigUpdateTest, TestUpdateConditions);
};

}  // namespace statsd
}  // namespace os
}  // namespace android

#endif  // COMBINATION_CONDITION_TRACKER_H
