/*
 * Copyright (C) 2026 The Android Open Source Project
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

#ifndef JOURNEY_METRIC_PRODUCER_H
#define JOURNEY_METRIC_PRODUCER_H

#include <gtest/gtest_prod.h>

#include <map>
#include <unordered_set>
#include <vector>

#include "MetricProducer.h"
#include "src/statsd_config.pb.h"

namespace android {
namespace os {
namespace statsd {

class JourneyMetricProducer : public MetricProducer {
public:
    enum class JourneyState {
        UNKNOWN = 0,
        SUCCESS = 1,
        TIME_OUT = 2,
        INVALID_MISSING_REQUIRED = 3,
        INVALID_CONTAINING_EXCLUDED = 4,
    };

    enum class EventRole {
        UNKNOWN = 0,
        START = 1,
        END = 2,
        INTERMEDIARY = 3,
        REQUIRED = 4,
        EXCLUDED = 5,
    };

    struct OutputFilterInfo {
        bool includeAtom = false;  // true if full atom or filtered atom should be written
        bool omitFields = false;   // true if fieldMatchers came from an omit_fields filter
        std::vector<Matcher> fieldMatchers;
    };

    struct JourneyEventInfo {
        EventRole role = EventRole::UNKNOWN;
        std::optional<Metric2Condition> link;          // fields link to start event of the journey
        std::optional<OutputFilterInfo> outputFilter;  // present if event has output_filter
    };

    static constexpr int64_t kDefaultTimeoutNs =
            10LL * 60LL * 1000LL * 1000LL * 1000LL;  // 10 minutes in ns

    JourneyMetricProducer(const ConfigKey& key, const JourneyMetric& journeyMetric,
                          const int startIndex, const int endIndex,
                          const std::unordered_set<int>& intermediaryIndices,
                          const std::vector<std::unordered_set<int>>& requiredGroups,
                          const std::unordered_set<int>& excludedIndices,
                          const std::vector<Matcher>& startJoinKeyFields,
                          const sp<ConditionWizard>& wizard, const uint64_t protoHash,
                          const int64_t startTimeNs,
                          const wp<ConfigMetadataProvider> configMetadataProvider,
                          const std::map<int, JourneyEventInfo>& journeyEventInfoMap);

    virtual ~JourneyMetricProducer() = default;

    MetricType getMetricType() const override {
        return METRIC_TYPE_JOURNEY;
    }

    void onStateChanged(const int64_t eventTimeNs, const int32_t atomId,
                        const HashableDimensionKey& primaryKey, const FieldValue& oldState,
                        const FieldValue& newState) override;

    static void parseJourneyMetricEventMatchers(
            const JourneyMetric& metric, const int metricIndex,
            const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
            std::unordered_map<int, std::vector<int>>& trackerToMetricMap, int& startIndex,
            int& endIndex, std::unordered_set<int>& intermediaryIndices,
            std::vector<std::unordered_set<int>>& requiredGroups,
            std::unordered_set<int>& excludedIndices,
            std::map<int, JourneyEventInfo>& journeyEventInfoMap);

    static void parseJourneyMetricUidFields(const JourneyMetric& metric,
                                            std::vector<Matcher>& uidFields);

private:
    void onMatchedLogEventInternalLocked(
            const size_t matcherIndex, const MetricDimensionKey& eventKey,
            const ConditionKey& conditionKey, bool condition, const LogEvent& event,
            const std::map<int, HashableDimensionKey>& statePrimaryKeys) override;

    void onDumpReportLocked(const int64_t dumpTimeNs, const int64_t wallClockNs,
                            const bool include_current_partial_bucket, const bool erase_data,
                            const DumpLatency dumpLatency, std::set<std::string>* str_set,
                            std::set<int32_t>& usedUids,
                            android::util::ProtoOutputStream* protoOutput) override;
    void clearPastBucketsLocked(const int64_t dumpTimeNs) override;

    void onConditionChangedLocked(const bool conditionMet, const int64_t eventTime) override;

    void onSlicedConditionMayChangeLocked(bool overallCondition, const int64_t eventTime) override;

    void dropDataLocked(const int64_t dropTimeNs) override;

    void onConfigUpdatedLocked(
            const StatsdConfig& config, int configIndex, const int metricIndex,
            const std::vector<sp<AtomMatchingTracker>>& allAtomMatchingTrackers,
            const std::unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
            const std::unordered_map<int64_t, int>& newAtomMatchingTrackerMap,
            const sp<EventMatcherWizard>& matcherWizard,
            const std::vector<sp<ConditionTracker>>& allConditionTrackers,
            const std::unordered_map<int64_t, int>& conditionTrackerMap,
            const sp<ConditionWizard>& wizard,
            const std::unordered_map<int64_t, int>& metricToActivationMap,
            const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
            std::unordered_map<int, std::vector<int>>& trackerToMetricMap,
            std::unordered_map<int, std::vector<int>>& conditionToMetricMap,
            std::unordered_map<int, std::vector<int>>& activationAtomTrackerToMetricMap,
            std::unordered_map<int, std::vector<int>>& deactivationAtomTrackerToMetricMap,
            std::vector<int>& metricsWithActivation) override;

    size_t byteSizeLocked() const override;

    void dumpStatesLocked(int out, bool verbose) const override {};

    void flushExpiredCujsLocked(int64_t currentTimeNs);

    bool extractLinkedJoinKey(const int matcherIndex, const LogEvent& event,
                              HashableDimensionKey* joinKey, bool* hasJoinKeyConfigured);

    struct JourneyEventInternal {
        EventRole role = EventRole::UNKNOWN;
        int atomTag = 0;
        std::vector<FieldValue> filteredValues;
        bool includeAtom = false;
        std::vector<int64_t> timestampsNs;

        bool hasSamePayload(const JourneyEventInternal& other) const {
            return role == other.role && atomTag == other.atomTag &&
                   includeAtom == other.includeAtom && filteredValues == other.filteredValues;
        }
    };

    struct ActiveCuj {
        int64_t startTimestampNs;
        std::vector<JourneyEventInternal> events;
        // Bitmask tracking which required group indices are met.
        // Support up to 64 groups.
        uint64_t satisfiedGroupIndices = 0;
        int totalRecordedEvents = 0;
        bool eventsTruncated = false;
    };

    struct CompletedCuj {
        int64_t startTimestampNs;
        int64_t endTimestampNs;
        std::vector<JourneyEventInternal> events;
        JourneyState state = JourneyState::UNKNOWN;
        bool eventsTruncated = false;
    };

    void completeCujLocked(const HashableDimensionKey& key, ActiveCuj& cuj, int64_t endTimestampNs,
                           JourneyState state);

    std::optional<JourneyEventInternal> createJourneyEvent(int matcherIdx, int64_t eventTimeNs,
                                                           const LogEvent& event) const;

    static void addOrMergeJourneyEvent(ActiveCuj& cuj, const JourneyEventInternal& newEvent);

    size_t getJoinKeySizeLocked(const HashableDimensionKey& joinKey) const;
    size_t getEventSizeLocked(const JourneyEventInternal& event) const;

    bool hitGuardRailLocked(const HashableDimensionKey& newKey);

    // The index of the Start event matcher in the global mAllAtomMatchingTrackers vector.
    // This index is used to identify when a log event matches the Start criteria.
    // It is updated during config updates if the global vector changes.
    int mStartIndex;

    // The index of the End event matcher in the global mAllAtomMatchingTrackers vector.
    // This index is used to identify when a log event matches the End criteria.
    // It is updated during config updates if the global vector changes.
    int mEndIndex;

    // The indices of the Intermediary event matchers in the global mAllAtomMatchingTrackers vector.
    // These are updated during config updates if the global vector changes.
    std::unordered_set<int> mIntermediaryIndices;

    // The required groups of event matchers.
    std::vector<std::unordered_set<int>> mRequiredGroups;

    // The indices of the Excluded event matchers in the global mAllAtomMatchingTrackers vector.
    std::unordered_set<int> mExcludedIndices;

    // Compound join key fields specified in the Start event that make up the session key.
    const std::vector<Matcher> mStartJoinKeyFields;

    // Maps event matcher tracker indices (start, end, intermediary, required, excluded) to
    // their event info including role, output field matchers, and link mappings.
    std::map<int, JourneyEventInfo> mJourneyEventInfoMap;

    const int64_t mTimeoutNs;

    const int mMaxActiveJourneysLimit;

    const int mMaxEventsPerJourney;

    const JourneyMetric::MultipleEventBounds mEventBounds;

    std::unordered_map<HashableDimensionKey, ActiveCuj> mActiveCujs;
    std::map<HashableDimensionKey, std::vector<CompletedCuj>> mCompletedCujs;

    FRIEND_TEST(JourneyMetricProducerTest, TestBasicLifecycle);
    FRIEND_TEST(JourneyMetricProducerTest, TestByteSize);
    FRIEND_TEST(JourneyMetricProducerTest, TestNestedDimensionsJoinKeyReport);
    FRIEND_TEST(JourneyMetricProducerTest, TestLeafDimensionsJoinKeyReport);
    FRIEND_TEST(ConfigUpdateTest, TestJourneyMetricPreserve);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateJourneyMetrics);
    FRIEND_TEST(JourneyMetricProducerTest, TestConfigUpdate);
    FRIEND_TEST(ConfigUpdateE2eTest, TestJourneyMetric);
    FRIEND_TEST(ConfigUpdateE2eTest, TestJourneyMetricWithEventLink);
    FRIEND_TEST(ConfigUpdateE2eTest, TestJourneyMetricPreserveRequiredAndExcluded);
    FRIEND_TEST(ConfigUpdateE2eTest, TestJourneyMetricReplaceRequiredAndExcluded);
    FRIEND_TEST(ConfigUpdateE2eTest, TestJourneyMetricPreserveOutputFilter);
    FRIEND_TEST(JourneyMetricProducerTest, TestRequiredEvents);
    FRIEND_TEST(JourneyMetricProducerTest, TestExcludedEvents);
    FRIEND_TEST(JourneyMetricProducerTest, TestPartialJoinKeyRequiredAndExcluded);
    FRIEND_TEST(JourneyMetricProducerTest, TestMultipleExcludedEvents);
    FRIEND_TEST(JourneyMetricProducerTest, TestRequiredGroupsAndLogic);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricDefaultTimeout);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricWithSingleFieldJoinKey);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricWithMultiFieldJoinKey);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricNoEndLinkAndMixIntermediaries);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricMaxActiveJourneysConfig);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricMaxEventsPerJourneyConfig);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricWithRequiredAndExcludedEvents);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricUidFieldsParsed);
};

}  // namespace statsd
}  // namespace os
}  // namespace android
#endif  // JOURNEY_METRIC_PRODUCER_H
