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

using android::util::FIELD_COUNT_REPEATED;
using android::util::FIELD_TYPE_BOOL;
using android::util::FIELD_TYPE_INT32;
using android::util::FIELD_TYPE_INT64;
using android::util::FIELD_TYPE_MESSAGE;
using android::util::ProtoOutputStream;

namespace android {
namespace os {
namespace statsd {

// for StatsLogReport
const int FIELD_ID_ID = 1;
const int FIELD_ID_DIMENSION_PATH_IN_WHAT = 11;
const int FIELD_ID_JOURNEY_METRICS = 22;
const int FIELD_ID_IS_ACTIVE = 14;
const int FIELD_ID_DIMENSION_GUARDRAIL_HIT = 17;
const int FIELD_ID_ESTIMATED_MEMORY_BYTES = 18;
const int FIELD_ID_DATA_CORRUPTED_REASON = 19;

// for JourneyMetricDataWrapper
const int FIELD_ID_DATA = 1;

// for JourneyMetricData
const int FIELD_ID_JOIN_KEY = 1;
const int FIELD_ID_JOURNEYS = 2;
const int FIELD_ID_JOIN_KEY_LEAF = 3;

// for Journey
const int FIELD_ID_STATE = 1;
const int FIELD_ID_DURATION_MILLIS = 2;
const int FIELD_ID_JOURNEY_EVENTS = 3;
const int FIELD_ID_EVENTS_TRUNCATED = 4;

// for JourneyEvent
const int FIELD_ID_ROLE = 2;
const int FIELD_ID_AGGREGATED_ATOM = 3;

// for AggregatedAtomInfo
const int FIELD_ID_ATOM = 1;
const int FIELD_ID_ATOM_TIMESTAMPS = 2;

void JourneyMetricProducer::addOrMergeJourneyEvent(ActiveCuj& cuj,
                                                   const JourneyEventInternal& newEvent) {
    for (auto& event : cuj.events) {
        if (event.hasSamePayload(newEvent)) {
            event.timestampsNs.push_back(newEvent.timestampsNs.front());
            return;
        }
    }
    cuj.events.push_back(newEvent);
}

JourneyMetricProducer::JourneyMetricProducer(
        const ConfigKey& key, const JourneyMetric& journeyMetric, const int startIndex,
        const int endIndex, const std::unordered_set<int>& intermediaryIndices,
        const std::vector<std::unordered_set<int>>& requiredGroups,
        const std::unordered_set<int>& excludedIndices,
        const std::vector<Matcher>& startJoinKeyFields, const sp<ConditionWizard>& wizard,
        const uint64_t protoHash, const int64_t startTimeNs,
        const wp<ConfigMetadataProvider> configMetadataProvider,
        const std::map<int, JourneyEventInfo>& journeyEventInfoMap)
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
      mJourneyEventInfoMap(journeyEventInfoMap),
      mTimeoutNs(journeyMetric.has_time_out_ms() && journeyMetric.time_out_ms() > 0
                         ? MillisToNano(journeyMetric.time_out_ms())
                         : kDefaultTimeoutNs),
      mMaxActiveJourneysLimit(
              StatsdStats::clampDimensionKeySizeLimit(journeyMetric.max_active_journeys())),
      mMaxEventsPerJourney(journeyMetric.has_max_events_per_journey()
                                   ? StatsdStats::clampMaxEventsPerJourney(
                                             journeyMetric.max_events_per_journey())
                                   : StatsdStats::kDefaultMaxEventsPerJourney),
      mEventBounds(journeyMetric.has_event_bounds() ? journeyMetric.event_bounds()
                                                    : JourneyMetric::LAST_START_TO_FIRST_END) {
    mShouldUseNestedDimensions = ShouldUseNestedDimensions(journeyMetric.start().join_key());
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
            StatsdStats::getInstance().noteBadValueType(mMetricId);
            return;
        }

        auto activeIt = mActiveCujs.find(joinKey);
        if (activeIt != mActiveCujs.end() &&
            mEventBounds == JourneyMetric::FIRST_START_TO_FIRST_END) {
            return;
        }

        // ===========GuardRail==============
        if (hitGuardRailLocked(joinKey)) {
            return;
        }
        ActiveCuj cuj;
        cuj.startTimestampNs = eventTimeNs;

        std::optional<JourneyEventInternal> journeyEvent =
                createJourneyEvent(matcherIdx, eventTimeNs, event);
        if (journeyEvent.has_value()) {
            cuj.events.push_back(*journeyEvent);
            cuj.totalRecordedEvents = 1;
        }

        mActiveCujs[joinKey] = cuj;
        return;
    }

    if (mActiveCujs.empty()) {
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
    if (!extractLinkedJoinKey(matcherIdx, event, &joinKey, &hasJoinKeyConfigured)) {
        StatsdStats::getInstance().noteBadValueType(mMetricId);
        return;
    }

    std::optional<JourneyEventInternal> journeyEvent =
            createJourneyEvent(matcherIdx, eventTimeNs, event);

    for (auto activeIt = mActiveCujs.begin(); activeIt != mActiveCujs.end();) {
        if (!hasJoinKeyConfigured || activeIt->first.contains(joinKey)) {
            auto& activeCuj = activeIt->second;
            if (journeyEvent.has_value()) {
                if (isEnd || isExcluded) {
                    addOrMergeJourneyEvent(activeCuj, *journeyEvent);
                    activeCuj.totalRecordedEvents++;
                } else {
                    if (activeCuj.totalRecordedEvents < mMaxEventsPerJourney - 1) {
                        addOrMergeJourneyEvent(activeCuj, *journeyEvent);
                        activeCuj.totalRecordedEvents++;
                    } else {
                        if (!activeCuj.eventsTruncated) {
                            activeCuj.eventsTruncated = true;
                            ALOGW("JourneyMetric %lld hit max_events_per_journey guardrail (%d). "
                                  "Dropping intermediate events.",
                                  (long long)mMetricId, mMaxEventsPerJourney);
                        }
                    }
                }
            }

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
        }
        ++activeIt;
    }
}

void JourneyMetricProducer::completeCujLocked(const HashableDimensionKey& key, ActiveCuj& cuj,
                                              int64_t endTimestampNs, JourneyState state) {
    CompletedCuj completed;
    completed.startTimestampNs = cuj.startTimestampNs;
    completed.endTimestampNs = endTimestampNs;
    completed.events = std::move(cuj.events);
    completed.state = state;
    completed.eventsTruncated = cuj.eventsTruncated;
    mCompletedCujs[key].push_back(std::move(completed));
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
                mHasHitGuardrail = true;
            }
            StatsdStats::getInstance().noteHardDimensionLimitReached(mMetricId);
            return true;
        }
    }

    return false;
}

void JourneyMetricProducer::onDumpReportLocked(const int64_t dumpTimeNs, const int64_t wallClockNs,
                                               const bool include_current_partial_bucket,
                                               const bool erase_data, const DumpLatency dumpLatency,
                                               std::set<std::string>* str_set,
                                               std::set<int32_t>& usedUids,
                                               android::util::ProtoOutputStream* protoOutput) {
    flushExpiredCujsLocked(dumpTimeNs);
    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_ID, (long long)mMetricId);
    // JourneyMetric does not support activation yet; kept for schema compliance.
    protoOutput->write(FIELD_TYPE_BOOL | FIELD_ID_IS_ACTIVE, isActiveLocked());

    writeDataCorruptedReasons(*protoOutput, FIELD_ID_DATA_CORRUPTED_REASON,
                              mDataCorruptedDueToQueueOverflow != DataCorruptionSeverity::kNone,
                              mDataCorruptedDueToSocketLoss != DataCorruptionSeverity::kNone);

    if (mHasHitGuardrail) {
        protoOutput->write(FIELD_TYPE_BOOL | FIELD_ID_DIMENSION_GUARDRAIL_HIT, mHasHitGuardrail);
    }

    if (mCompletedCujs.empty()) {
        if (erase_data) {
            mHasHitGuardrail = false;
            resetDataCorruptionFlagsLocked();
        }
        return;
    }

    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_ESTIMATED_MEMORY_BYTES,
                       (long long)byteSizeLocked());

    // Fills the dimension path if not slicing by a primitive repeated field or position ALL.
    if (!mShouldUseNestedDimensions) {
        if (!mStartJoinKeyFields.empty()) {
            uint64_t dimenPathToken =
                    protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_DIMENSION_PATH_IN_WHAT);
            writeDimensionPathToProto(mStartJoinKeyFields, protoOutput);
            protoOutput->end(dimenPathToken);
        }
    }

    uint64_t protoToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_JOURNEY_METRICS);

    for (const auto& [joinKey, cujList] : mCompletedCujs) {
        uint64_t wrapperToken =
                protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED | FIELD_ID_DATA);

        if (joinKey.getValues().size() > 0) {
            if (mShouldUseNestedDimensions) {
                uint64_t joinKeyToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_JOIN_KEY);
                writeDimensionToProto(joinKey, mUidFields, str_set, usedUids, protoOutput);
                protoOutput->end(joinKeyToken);
            } else {
                writeDimensionLeafNodesToProto(joinKey, FIELD_ID_JOIN_KEY_LEAF, mUidFields, str_set,
                                               usedUids, protoOutput);
            }
        }

        for (const CompletedCuj& completedCuj : cujList) {
            uint64_t journeyToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                       FIELD_ID_JOURNEYS);

            protoOutput->write(FIELD_TYPE_INT32 | FIELD_ID_STATE,
                               static_cast<int>(completedCuj.state));

            int64_t durationNs = completedCuj.endTimestampNs - completedCuj.startTimestampNs;
            protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_DURATION_MILLIS,
                               (long long)NanoToMillis(durationNs));

            if (completedCuj.eventsTruncated) {
                protoOutput->write(FIELD_TYPE_BOOL | FIELD_ID_EVENTS_TRUNCATED, true);
            }

            for (const auto& event : completedCuj.events) {
                uint64_t eventToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                         FIELD_ID_JOURNEY_EVENTS);

                protoOutput->write(FIELD_TYPE_INT32 | FIELD_ID_ROLE, static_cast<int>(event.role));

                uint64_t aggregatedToken =
                        protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_AGGREGATED_ATOM);

                if (event.includeAtom) {
                    uint64_t atomToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_ATOM);
                    writeFieldValueTreeToStream(event.atomTag, event.filteredValues, mUidFields,
                                                usedUids, protoOutput);
                    protoOutput->end(atomToken);
                }

                for (int64_t timestampNs : event.timestampsNs) {
                    protoOutput->write(
                            FIELD_TYPE_INT64 | FIELD_COUNT_REPEATED | FIELD_ID_ATOM_TIMESTAMPS,
                            (long long)timestampNs);
                }

                protoOutput->end(aggregatedToken);

                protoOutput->end(eventToken);
            }

            protoOutput->end(journeyToken);
        }

        protoOutput->end(wrapperToken);
    }

    protoOutput->end(protoToken);

    if (erase_data) {
        mCompletedCujs.clear();
        mHasHitGuardrail = false;
        resetDataCorruptionFlagsLocked();
    }
}

void JourneyMetricProducer::clearPastBucketsLocked(const int64_t dumpTimeNs) {
    mCompletedCujs.clear();
    mHasHitGuardrail = false;
    resetDataCorruptionFlagsLocked();
}

void JourneyMetricProducer::onConditionChangedLocked(const bool conditionMet,
                                                     const int64_t eventTime) {
}

void JourneyMetricProducer::onSlicedConditionMayChangeLocked(bool overallCondition,
                                                             const int64_t eventTime) {
}

void JourneyMetricProducer::dropDataLocked(const int64_t dropTimeNs) {
    StatsdStats::getInstance().noteBucketDropped(mMetricId);
    mCompletedCujs.clear();
    mHasHitGuardrail = false;
    resetDataCorruptionFlagsLocked();
}

bool JourneyMetricProducer::extractLinkedJoinKey(const int matcherIndex, const LogEvent& event,
                                                 HashableDimensionKey* joinKey,
                                                 bool* hasJoinKeyConfigured) {
    auto it = mJourneyEventInfoMap.find(matcherIndex);
    *hasJoinKeyConfigured = (it != mJourneyEventInfoMap.end() && it->second.link.has_value());
    if (*hasJoinKeyConfigured) {
        getDimensionForCondition(event.getValues(), *it->second.link, joinKey);
        bool joinKeyExtracted =
                (joinKey->getValues().size() == it->second.link->conditionFields.size());
        if (!joinKeyExtracted) {
            return false;
        }
    }
    return true;
}

std::optional<JourneyMetricProducer::JourneyEventInternal>
JourneyMetricProducer::createJourneyEvent(int matcherIdx, int64_t eventTimeNs,
                                          const LogEvent& event) const {
    auto outputIt = mJourneyEventInfoMap.find(matcherIdx);
    if (outputIt == mJourneyEventInfoMap.end() || !outputIt->second.outputFilter.has_value()) {
        return std::nullopt;
    }
    const auto& filterInfo = *outputIt->second.outputFilter;
    JourneyEventInternal protoEvent;
    protoEvent.timestampsNs.push_back(eventTimeNs);
    protoEvent.role = outputIt->second.role;
    protoEvent.atomTag = event.GetTagId();
    protoEvent.includeAtom = filterInfo.includeAtom;
    if (protoEvent.includeAtom) {
        if (!filterInfo.fieldMatchers.empty()) {
            protoEvent.filteredValues = filterValues(filterInfo.fieldMatchers, event.getValues(),
                                                     filterInfo.omitFields);
        } else {
            protoEvent.filteredValues = event.getValues();
        }
    }
    return protoEvent;
}

size_t JourneyMetricProducer::getJoinKeySizeLocked(const HashableDimensionKey& joinKey) const {
    if (joinKey.getValues().empty()) {
        return 0;
    }
    // Size of JourneyMetricData.join_key (field id 1) or
    // JourneyMetricData.join_key_leaf_values (field id 3).
    size_t size = getFieldValuesSizeV2(joinKey.getValues());
    if (mShouldUseNestedDimensions) {
        // Additional atom tag and dimension field count overhead for
        // JourneyMetricData.join_key_leaf_values (field id 3).
        size += sizeof(int32_t) + sizeof(int32_t) * joinKey.getValues().size();
    }
    return size;
}

size_t JourneyMetricProducer::getEventSizeLocked(const JourneyEventInternal& event) const {
    size_t eventSize = sizeof(event.role) + sizeof(event.atomTag) + sizeof(event.includeAtom) +
                       event.timestampsNs.size() * sizeof(event.timestampsNs[0]);
    if (event.includeAtom && !event.filteredValues.empty()) {
        // AggregatedAtomInfo.atom (field id 1) values size
        eventSize += getFieldValuesSizeV2(event.filteredValues);
    }
    return eventSize;
}

size_t JourneyMetricProducer::byteSizeLocked() const {
    size_t totalSize = 0;

    for (const auto& [joinKey, cujList] : mCompletedCujs) {
        totalSize += getJoinKeySizeLocked(joinKey);
        for (const CompletedCuj& completedCuj : cujList) {
            // 2 * sizeof(int64_t): startTimestampNs & endTimestampNs
            // for Journey.duration_millis (field id 2)
            // sizeof(int32_t): Journey.state (field id 1)
            totalSize += 2 * sizeof(int64_t) + sizeof(int32_t);
            if (completedCuj.eventsTruncated) {
                totalSize += sizeof(bool);
            }
            for (const JourneyEventInternal& event : completedCuj.events) {
                // Journey.journey_events (field id 3)
                totalSize += getEventSizeLocked(event);
            }
        }
    }

    for (const auto& [joinKey, activeCuj] : mActiveCujs) {
        totalSize += getJoinKeySizeLocked(joinKey);
        // sizeof(int64_t): startTimestampNs for future Journey.duration_millis (field id 2)
        // sizeof(uint64_t): in-memory satisfiedGroupIndices bitmask tracking required groups
        totalSize += sizeof(int64_t) + sizeof(uint64_t);
        if (activeCuj.eventsTruncated) {
            totalSize += sizeof(bool);
        }
        for (const JourneyEventInternal& event : activeCuj.events) {
            // Journey.journey_events (field id 3)
            totalSize += getEventSizeLocked(event);
        }
    }

    // Always include V2 metadata overhead for new metric types.
    size_t overhead = computeOverheadSizeLocked(false, mHasHitGuardrail);
    if (mHasHitGuardrail) {
        overhead += sizeof(int32_t);
    }
    totalSize += overhead;

    return totalSize;
}

namespace {

std::optional<JourneyMetricProducer::OutputFilterInfo> parseOutputFilter(
        const FieldFilter& filter) {
    bool includeAtom = filter.include_all() || filter.has_fields() || filter.has_omit_fields();
    bool omitFields = filter.has_omit_fields();
    return JourneyMetricProducer::OutputFilterInfo{
            .includeAtom = includeAtom,
            .omitFields = omitFields,
            .fieldMatchers = translateFieldsFilter(filter),
    };
}

void handleLinkedEvent(
        const JourneyLinkedEvent& event, const JourneyMetricProducer::EventRole role,
        const int metricIndex, const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
        std::unordered_map<int, std::vector<int>>& trackerToMetricMap, int& trackerIndex,
        std::map<int, JourneyMetricProducer::JourneyEventInfo>& journeyEventInfoMap) {
    handleMetricWithAtomMatchingTrackers(event.matcher_id(), metricIndex, atomMatchingTrackerMap,
                                         trackerToMetricMap, trackerIndex);
    auto& info = journeyEventInfoMap[trackerIndex];
    info.role = role;

    if (event.has_link()) {
        // Reuse the standard Metric2Condition structure to represent the field-to-field
        // link mapping between the linked event (metricFields) and the Start event
        // (conditionFields). This allows us to natively query the core C++
        // getDimensionForCondition() field-translation engine to rewrite field paths and
        // tags from this event's schema space into the target Start schema space
        // without duplicate C++ traversal code, ensuring perfect rollout safety.
        // The conditionId property is left as a safe default since no actual condition
        // is associated with these journey link mappings.
        Metric2Condition mapping = {};
        translateFieldMatcher(event.link().fields_in_event(), &mapping.metricFields);
        translateFieldMatcher(event.link().fields_in_start(), &mapping.conditionFields);
        info.link = std::move(mapping);
    }

    if (event.has_output_filter()) {
        info.outputFilter = parseOutputFilter(event.output_filter());
    }
}

}  // namespace

void JourneyMetricProducer::parseJourneyMetricEventMatchers(
        const JourneyMetric& metric, const int metricIndex,
        const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
        std::unordered_map<int, std::vector<int>>& trackerToMetricMap, int& startIndex,
        int& endIndex, std::unordered_set<int>& intermediaryIndices,
        std::vector<std::unordered_set<int>>& requiredGroups,
        std::unordered_set<int>& excludedIndices,
        std::map<int, JourneyEventInfo>& journeyEventInfoMap) {
    journeyEventInfoMap.clear();
    intermediaryIndices.clear();
    requiredGroups.clear();
    excludedIndices.clear();

    // Update start index
    handleMetricWithAtomMatchingTrackers(metric.start().matcher_id(), metricIndex,
                                         atomMatchingTrackerMap, trackerToMetricMap, startIndex);
    auto& startInfo = journeyEventInfoMap[startIndex];
    startInfo.role = EventRole::START;
    if (metric.start().has_output_filter()) {
        startInfo.outputFilter = parseOutputFilter(metric.start().output_filter());
    }

    // Update end index and intermediary indices

    if (metric.has_end()) {
        handleLinkedEvent(metric.end(), EventRole::END, metricIndex, atomMatchingTrackerMap,
                          trackerToMetricMap, endIndex, journeyEventInfoMap);
    } else {
        endIndex = -1;
    }

    for (int i = 0; i < metric.intermediary_size(); ++i) {
        const auto& event = metric.intermediary(i);
        int trackerIndex = -1;
        handleLinkedEvent(event, EventRole::INTERMEDIARY, metricIndex, atomMatchingTrackerMap,
                          trackerToMetricMap, trackerIndex, journeyEventInfoMap);
        intermediaryIndices.insert(trackerIndex);
    }

    for (int i = 0; i < metric.and_required_groups_size(); ++i) {
        const OrJourneyEventGroup& group = metric.and_required_groups(i);
        std::unordered_set<int> groupIndices;
        for (int j = 0; j < group.events_size(); ++j) {
            const JourneyLinkedEvent& event = group.events(j);
            int trackerIndex = -1;
            handleLinkedEvent(event, EventRole::REQUIRED, metricIndex, atomMatchingTrackerMap,
                              trackerToMetricMap, trackerIndex, journeyEventInfoMap);
            groupIndices.insert(trackerIndex);
        }
        requiredGroups.push_back(groupIndices);
    }

    for (int i = 0; i < metric.excluded_events_size(); ++i) {
        const JourneyLinkedEvent& event = metric.excluded_events(i);
        int trackerIndex = -1;
        handleLinkedEvent(event, EventRole::EXCLUDED, metricIndex, atomMatchingTrackerMap,
                          trackerToMetricMap, trackerIndex, journeyEventInfoMap);
        excludedIndices.insert(trackerIndex);
    }
}

void JourneyMetricProducer::parseJourneyMetricUidFields(const JourneyMetric& metric,
                                                        std::vector<Matcher>& uidFields) {
    uidFields.clear();
    if (metric.start().has_uid_fields()) {
        translateFieldMatcher(metric.start().uid_fields(), &uidFields);
    }
    if (metric.has_end() && metric.end().has_uid_fields()) {
        translateFieldMatcher(metric.end().uid_fields(), &uidFields);
    }
    for (int i = 0; i < metric.intermediary_size(); ++i) {
        if (metric.intermediary(i).has_uid_fields()) {
            translateFieldMatcher(metric.intermediary(i).uid_fields(), &uidFields);
        }
    }
    for (int i = 0; i < metric.and_required_groups_size(); ++i) {
        const OrJourneyEventGroup& group = metric.and_required_groups(i);
        for (int j = 0; j < group.events_size(); ++j) {
            if (group.events(j).has_uid_fields()) {
                translateFieldMatcher(group.events(j).uid_fields(), &uidFields);
            }
        }
    }
    for (int i = 0; i < metric.excluded_events_size(); ++i) {
        if (metric.excluded_events(i).has_uid_fields()) {
            translateFieldMatcher(metric.excluded_events(i).uid_fields(), &uidFields);
        }
    }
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

    parseJourneyMetricEventMatchers(metric, metricIndex, newAtomMatchingTrackerMap,
                                    trackerToMetricMap, mStartIndex, mEndIndex,
                                    mIntermediaryIndices, mRequiredGroups, mExcludedIndices,
                                    mJourneyEventInfoMap);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
