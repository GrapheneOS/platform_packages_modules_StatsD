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

#include "JourneyMetricProducer.h"

#include "FieldValue.h"
#include "guardrail/StatsdStats.h"
#include "metrics/parsing_utils/metrics_manager_util.h"
#include "stats_log_util.h"

namespace android {
namespace os {
namespace statsd {

JourneyMetricProducer::JourneyMetricProducer(
        const ConfigKey& key, const JourneyMetric& journeyMetric, const int startIndex,
        const int endIndex, const std::unordered_set<int>& intermediaryIndices,
        const std::vector<std::unordered_set<int>>& requiredGroups,
        const std::unordered_set<int>& excludedIndices,
        const std::vector<Matcher>& startJoinKeyFields,
        const std::unordered_map<int, Metric2Condition>& eventLinkMappings,
        const sp<ConditionWizard>& wizard, const uint64_t protoHash, const int64_t startTimeNs,
        const wp<ConfigMetadataProvider> configMetadataProvider)
    : MetricProducer(journeyMetric.id(), key, startTimeNs, /*conditionIndex=*/-1,
                     /*initialConditionCache=*/{}, wizard, protoHash,
                     /*eventActivationMap=*/{}, /*eventDeactivationMap=*/{},
                     /*splitBucketForAppUpgrade=*/std::nullopt, configMetadataProvider,
                     /*stateInfoMap=*/{}, /*isPulled=*/false),
      mStartIndex(startIndex),
      mEndIndex(endIndex),
      mIntermediaryIndices(intermediaryIndices),
      mRequiredGroups(requiredGroups),
      mExcludedIndices(excludedIndices),
      mStartJoinKeyFields(startJoinKeyFields),
      mEventLinkMappings(eventLinkMappings),
      mTimeoutNs(journeyMetric.has_time_out_ms() && journeyMetric.time_out_ms() > 0
                         ? MillisToNano(journeyMetric.time_out_ms())
                         : kDefaultTimeoutNs),
      mMaxActiveJourneysLimit(
              StatsdStats::clampDimensionKeySizeLimit(journeyMetric.max_active_journeys())) {
}

void JourneyMetricProducer::onStateChanged(const int64_t eventTimeNs, const int32_t atomId,
                                           const HashableDimensionKey& primaryKey,
                                           const FieldValue& oldState, const FieldValue& newState) {
}

void JourneyMetricProducer::onMatchedLogEventInternalLocked(
        const size_t matcherIndex, const MetricDimensionKey& eventKey,
        const ConditionKey& conditionKey, bool condition, const LogEvent& event,
        const std::map<int, HashableDimensionKey>& statePrimaryKeys) {
    const int64_t eventTimeNs = truncateTimestampIfNecessary(event);
    flushExpiredCujsLocked(eventTimeNs);

    const int matcherIdx = static_cast<int>(matcherIndex);
    bool hasJoinKeyConfigured = false;
    HashableDimensionKey joinKey;

    if (matcherIdx == mStartIndex) {
        hasJoinKeyConfigured = !mStartJoinKeyFields.empty();
        bool joinKeyExtracted = false;
        if (hasJoinKeyConfigured) {
            filterValues(mStartJoinKeyFields, event.getValues(), &joinKey);
            joinKeyExtracted = !joinKey.getValues().empty();
        }

        if (hasJoinKeyConfigured && !joinKeyExtracted) {
            // TODO: report to statsd stats
            return;
        }
        // ===========GuardRail==============
        if (hitGuardRailLocked(joinKey)) {
            return;
        }
        ActiveCuj cuj;
        cuj.startTimestampNs = eventTimeNs;
        // TODO(b/512543770): Handle the case where an active CUJ with the same join key
        // already exists. Currently it overwrites the existing active CUJ.
        mActiveCujs[joinKey] = cuj;
        return;
    }

    bool isEnd = (matcherIdx == mEndIndex);
    bool isExcluded = mExcludedIndices.contains(matcherIdx);
    uint64_t satisfiedGroupsForEvent = 0;
    for (size_t i = 0; i < mRequiredGroups.size(); ++i) {
        if (mRequiredGroups[i].contains(matcherIdx)) {
            satisfiedGroupsForEvent |= (1ULL << i);
        }
    }
    bool isRequired = (satisfiedGroupsForEvent != 0);
    bool isIntermediary = mIntermediaryIndices.contains(matcherIdx);

    if (!extractLinkedJoinKey(matcherIdx, event, &joinKey, &hasJoinKeyConfigured)) {
        return;
    }

    for (auto activeIt = mActiveCujs.begin(); activeIt != mActiveCujs.end();) {
        if (!hasJoinKeyConfigured || activeIt->first.contains(joinKey)) {
            auto& activeCuj = activeIt->second;

            if (isExcluded) {
                completeCujLocked(activeIt->first, activeCuj, eventTimeNs,
                                  JourneyState::INVALID_CONTAINING_EXCLUDED);
                activeIt = mActiveCujs.erase(activeIt);
                // Continue to avoid incrementing the iterator after it has been updated by erase().
                continue;
            }

            if (isEnd) {
                JourneyState state = JourneyState::SUCCESS;
                const int numGroups = mRequiredGroups.size();
                const uint64_t expectedMask = (numGroups == 64) ? ~0ULL : ((1ULL << numGroups) - 1);
                if ((activeCuj.satisfiedGroupIndices & expectedMask) != expectedMask) {
                    state = JourneyState::INVALID_MISSING_REQUIRED;
                }
                completeCujLocked(activeIt->first, activeCuj, eventTimeNs, state);
                activeIt = mActiveCujs.erase(activeIt);
                // Continue to avoid incrementing the iterator after it has been updated by erase().
                continue;
            }

            if (isRequired) {
                activeCuj.satisfiedGroupIndices |= satisfiedGroupsForEvent;
            }

            if (isIntermediary) {
                activeCuj.intermediaryEvents.push_back({matcherIdx, eventTimeNs});
            }
        }
        ++activeIt;
    }
}

void JourneyMetricProducer::completeCujLocked(const HashableDimensionKey& key, ActiveCuj& cuj,
                                              int64_t endTimestampNs, JourneyState state) {
    CompletedCuj completed;
    completed.startTimestampNs = cuj.startTimestampNs;
    completed.endTimestampNs = endTimestampNs;
    completed.joinKey = key;
    completed.intermediaryEvents = std::move(cuj.intermediaryEvents);
    completed.state = state;
    mCompletedCujs.push_back(completed);
}

void JourneyMetricProducer::flushExpiredCujsLocked(int64_t currentTimeNs) {
    for (auto it = mActiveCujs.begin(); it != mActiveCujs.end();) {
        if (currentTimeNs - it->second.startTimestampNs > mTimeoutNs) {
            completeCujLocked(it->first, it->second, it->second.startTimestampNs + mTimeoutNs,
                              JourneyState::TIME_OUT);
            it = mActiveCujs.erase(it);
        } else {
            ++it;
        }
    }
}

bool JourneyMetricProducer::hitGuardRailLocked(const HashableDimensionKey& newKey) {
    if (mActiveCujs.find(newKey) != mActiveCujs.end()) {
        return false;
    }
    // ===========GuardRail==============
    // 1. Report the tuple count if the tuple count > soft limit
    if (mActiveCujs.size() >= StatsdStats::kDimensionKeySizeSoftLimit) {
        size_t newTupleCount = mActiveCujs.size() + 1;
        StatsdStats::getInstance().noteMetricDimensionSize(mConfigKey, mMetricId, newTupleCount);
        // 2. Don't add more tuples, we are above the allowed threshold. Drop the data.
        if (newTupleCount > static_cast<size_t>(mMaxActiveJourneysLimit)) {
            if (!mHasHitGuardrail) {
                ALOGE("JourneyMetric %lld dropping data for dimension key %s", (long long)mMetricId,
                      newKey.toString().c_str());
                // TODO: Reset mHasHitGuardrail on dump report.
                mHasHitGuardrail = true;
            }
            StatsdStats::getInstance().noteHardDimensionLimitReached(mMetricId);
            return true;
        }
    }

    return false;
}

void JourneyMetricProducer::onDumpReportLocked(const int64_t dumpTimeNs,
                                               const bool include_current_partial_bucket,
                                               const bool erase_data, const DumpLatency dumpLatency,
                                               std::set<std::string>* str_set,
                                               std::set<int32_t>& usedUids,
                                               android::util::ProtoOutputStream* protoOutput) {
    // TODO(b/512543770): Implement onDumpReportLocked for JourneyMetrics.
}

void JourneyMetricProducer::clearPastBucketsLocked(const int64_t dumpTimeNs) {
    mCompletedCujs.clear();
}

void JourneyMetricProducer::onConditionChangedLocked(const bool conditionMet,
                                                     const int64_t eventTime) {
}

void JourneyMetricProducer::onSlicedConditionMayChangeLocked(bool overallCondition,
                                                             const int64_t eventTime) {
}

void JourneyMetricProducer::dropDataLocked(const int64_t dropTimeNs) {
    mCompletedCujs.clear();
}

bool JourneyMetricProducer::extractLinkedJoinKey(const int matcherIndex, const LogEvent& event,
                                                 HashableDimensionKey* joinKey,
                                                 bool* hasJoinKeyConfigured) {
    auto it = mEventLinkMappings.find(matcherIndex);
    *hasJoinKeyConfigured = (it != mEventLinkMappings.end());
    if (*hasJoinKeyConfigured) {
        getDimensionForCondition(event.getValues(), it->second, joinKey);
        bool joinKeyExtracted = (joinKey->getValues().size() == it->second.conditionFields.size());
        if (!joinKeyExtracted) {
            return false;
        }
    }
    return true;
}

size_t JourneyMetricProducer::byteSizeLocked() const {
    // TODO(b/512543770): Implement correct byteSizeLocked for JourneyMetrics.
    return 0;
}

void JourneyMetricProducer::onConfigUpdatedLocked(
        const StatsdConfig& config, const int configIndex, const int metricIndex,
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
        std::vector<int>& metricsWithActivation) {
    MetricProducer::onConfigUpdatedLocked(
            config, configIndex, metricIndex, allAtomMatchingTrackers, oldAtomMatchingTrackerMap,
            newAtomMatchingTrackerMap, matcherWizard, allConditionTrackers, conditionTrackerMap,
            wizard, metricToActivationMap, allConditionsMap, trackerToMetricMap,
            conditionToMetricMap, activationAtomTrackerToMetricMap,
            deactivationAtomTrackerToMetricMap, metricsWithActivation);

    const JourneyMetric& metric = config.journey_metric(configIndex);

    // Update start index
    handleMetricWithAtomMatchingTrackers(metric.start().matcher_id(), metricIndex,
                                         newAtomMatchingTrackerMap, trackerToMetricMap,
                                         mStartIndex);

    // Update end index and intermediary indices
    mIntermediaryIndices.clear();
    mRequiredGroups.clear();
    mExcludedIndices.clear();
    mEventLinkMappings.clear();

    auto handleLinkedEvent = [&](const JourneyLinkedEvent& event, int& trackerIndex) {
        handleMetricWithAtomMatchingTrackers(event.matcher_id(), metricIndex,
                                             newAtomMatchingTrackerMap, trackerToMetricMap,
                                             trackerIndex);
        if (event.has_link()) {
            Metric2Condition mapping = {};
            translateFieldMatcher(event.link().fields_in_event(), &mapping.metricFields);
            translateFieldMatcher(event.link().fields_in_start(), &mapping.conditionFields);
            mEventLinkMappings.emplace(trackerIndex, std::move(mapping));
        }
    };

    if (metric.has_end()) {
        handleLinkedEvent(metric.end(), mEndIndex);
    } else {
        mEndIndex = -1;
    }

    for (int i = 0; i < metric.intermediary_size(); ++i) {
        int trackerIndex = -1;
        handleLinkedEvent(metric.intermediary(i), trackerIndex);
        mIntermediaryIndices.insert(trackerIndex);
    }

    for (int i = 0; i < metric.and_required_groups_size(); ++i) {
        const OrJourneyEventGroup& group = metric.and_required_groups(i);
        std::unordered_set<int> groupIndices;
        for (int j = 0; j < group.events_size(); ++j) {
            int trackerIndex = -1;
            handleLinkedEvent(group.events(j), trackerIndex);
            groupIndices.insert(trackerIndex);
        }
        mRequiredGroups.push_back(groupIndices);
    }

    for (int i = 0; i < metric.excluded_events_size(); ++i) {
        int trackerIndex = -1;
        handleLinkedEvent(metric.excluded_events(i), trackerIndex);
        mExcludedIndices.insert(trackerIndex);
    }
}

}  // namespace statsd
}  // namespace os
}  // namespace android
