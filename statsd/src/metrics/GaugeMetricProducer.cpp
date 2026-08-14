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

#define STATSD_DEBUG false  // STOPSHIP if true
#include "Log.h"

#include "GaugeMetricProducer.h"

#include <com_android_os_statsd_flags.h>

#include <optional>

#include "guardrail/StatsdStats.h"
#include "metrics/parsing_utils/metrics_manager_util.h"
#include "stats_log_util.h"

namespace flags = com::android::os::statsd::flags;

namespace android {
namespace os {
namespace statsd {

using android::util::FIELD_COUNT_REPEATED;
using android::util::FIELD_TYPE_BOOL;
using android::util::FIELD_TYPE_FLOAT;
using android::util::FIELD_TYPE_INT32;
using android::util::FIELD_TYPE_INT64;
using android::util::FIELD_TYPE_MESSAGE;
using android::util::FIELD_TYPE_STRING;
using android::util::ProtoOutputStream;
using std::make_shared;
using std::map;
using std::optional;
using std::shared_ptr;
using std::string;
using std::unordered_map;
using std::vector;

// for StatsLogReport
const int FIELD_ID_ID = 1;
const int FIELD_ID_GAUGE_METRICS = 8;
const int FIELD_ID_TIME_BASE = 9;
const int FIELD_ID_BUCKET_SIZE = 10;
const int FIELD_ID_DIMENSION_PATH_IN_WHAT = 11;
const int FIELD_ID_IS_ACTIVE = 14;
const int FIELD_ID_DIMENSION_GUARDRAIL_HIT = 17;
const int FIELD_ID_ESTIMATED_MEMORY_BYTES = 18;
const int FIELD_ID_DATA_CORRUPTED_REASON = 19;
// for GaugeMetricDataWrapper
const int FIELD_ID_DATA = 1;
const int FIELD_ID_SKIPPED = 2;
// for SkippedBuckets
const int FIELD_ID_SKIPPED_START_MILLIS = 3;
const int FIELD_ID_SKIPPED_END_MILLIS = 4;
const int FIELD_ID_SKIPPED_DROP_EVENT = 5;
// for DumpEvent Proto
const int FIELD_ID_BUCKET_DROP_REASON = 1;
const int FIELD_ID_DROP_TIME = 2;
// for GaugeMetricData
const int FIELD_ID_DIMENSION_IN_WHAT = 1;
const int FIELD_ID_BUCKET_INFO = 3;
const int FIELD_ID_DIMENSION_LEAF_IN_WHAT = 4;
const int FIELD_ID_SLICE_BY_STATE = 6;
// for GaugeBucketInfo
const int FIELD_ID_BUCKET_NUM = 6;
const int FIELD_ID_START_BUCKET_ELAPSED_MILLIS = 7;
const int FIELD_ID_END_BUCKET_ELAPSED_MILLIS = 8;
const int FIELD_ID_AGGREGATED_ATOM = 9;
// for AggregatedAtomInfo
const int FIELD_ID_ATOM_VALUE = 1;
const int FIELD_ID_ATOM_TIMESTAMPS = 2;

// Converts the Value to a double.
// Returns an std::optional<double> which will be empty if the Value is not numeric.
// Note for int64_t values that exceed 2^53, there may be a loss of precision.
static std::optional<double> toDouble(const Value& value) {
    if (value.getType() == INT) {
        return static_cast<double>(value.get<int32_t>());
    } else if (value.getType() == LONG) {
        return static_cast<double>(value.get<int64_t>());
    } else if (value.getType() == FLOAT) {
        return static_cast<double>(value.get<float>());
    }
    return std::nullopt;
}

GaugeMetricProducer::GaugeMetricProducer(
        const ConfigKey& key, const GaugeMetric& metric, const int conditionIndex,
        const vector<ConditionState>& initialConditionCache, const sp<ConditionWizard>& wizard,
        const uint64_t protoHash, const int whatMatcherIndex,
        const sp<EventMatcherWizard>& matcherWizard, const int pullTagId, const int triggerAtomId,
        const int atomId, const int64_t timeBaseNs, const int64_t startTimeNs,
        const sp<StatsPullerManager>& pullerManager,
        const wp<ConfigMetadataProvider> configMetadataProvider, const StateInfoMap& stateInfoMap,
        const unordered_map<int, shared_ptr<Activation>>& eventActivationMap,
        const unordered_map<int, vector<shared_ptr<Activation>>>& eventDeactivationMap,
        const size_t dimensionSoftLimit, const size_t dimensionHardLimit)
    : MetricProducer(metric.id(), key, timeBaseNs, conditionIndex, initialConditionCache, wizard,
                     protoHash, eventActivationMap, eventDeactivationMap,
                     getAppUpgradeBucketSplit(metric), configMetadataProvider, stateInfoMap,
                     /*isPulled=*/pullTagId != -1),
      mWhatMatcherIndex(whatMatcherIndex),
      mEventMatcherWizard(matcherWizard),
      mPullerManager(pullerManager),
      mPullTagId(pullTagId),
      mTriggerAtomId(triggerAtomId),
      mAtomId(atomId),
      mMinBucketSizeNs(metric.min_bucket_size_nanos()),
      mFieldMatchers(translateFieldsFilter(metric.gauge_fields_filter())),
      mOmitFields(metric.gauge_fields_filter().has_omit_fields()),
      mSamplingType(metric.sampling_type()),
      mMaxPullDelayNs(metric.max_pull_delay_sec() > 0 ? metric.max_pull_delay_sec() * NS_PER_SEC
                                                      : StatsdStats::kPullMaxDelayNs),
      mDimensionSoftLimit(dimensionSoftLimit),
      mDimensionHardLimit(dimensionHardLimit),
      mGaugeAtomsPerDimensionLimit(metric.max_num_gauge_atoms_per_bucket()),
      mDimensionGuardrailHit(false),
      mSamplingPercentage(metric.sampling_percentage()),
      mPullProbability(metric.pull_probability()) {
    mCurrentSlicedBucket = std::make_shared<DimToGaugeAtomsMap>();
    mCurrentSlicedBucketForAnomaly = std::make_shared<DimToValMap>();
    int64_t bucketSizeMills = 0;
    if (metric.has_bucket()) {
        bucketSizeMills = TimeUnitToBucketSizeInMillisGuardrailed(key.GetUid(), metric.bucket());
    } else {
        bucketSizeMills = TimeUnitToBucketSizeInMillis(ONE_HOUR);
    }
    mBucketSizeNs = bucketSizeMills * 1000000;
    if (metric.has_dimensions_in_what()) {
        translateFieldMatcher(metric.dimensions_in_what(), &mDimensionsInWhat);
        mContainANYPositionInDimensionsInWhat = HasPositionANY(metric.dimensions_in_what());
    }

    if (metric.links().size() > 0) {
        for (const auto& link : metric.links()) {
            Metric2Condition mc;
            mc.conditionId = link.condition();
            translateFieldMatcher(link.fields_in_what(), &mc.metricFields);
            translateFieldMatcher(link.fields_in_condition(), &mc.conditionFields);
            mMetric2ConditionLinks.push_back(mc);
        }
        mConditionSliced = true;
    }

    mShouldUseNestedDimensions = ShouldUseNestedDimensions(metric.dimensions_in_what());

    flushIfNeededLocked(startTimeNs);
    // Kicks off the puller immediately.
    if (mIsPulled && isRandomNSamples()) {
        mPullerManager->RegisterReceiver(mPullTagId, mConfigKey, this, getCurrentBucketEndTimeNs(),
                                         mBucketSizeNs);
    }

    // Adjust start for partial first bucket and then pull if needed
    mCurrentBucketStartTimeNs = startTimeNs;

    VLOG("Gauge metric %lld created. bucket size %lld start_time: %lld sliced %d",
         (long long)mMetricId, (long long)mBucketSizeNs, (long long)mTimeBaseNs, mConditionSliced);
}

GaugeMetricProducer::~GaugeMetricProducer() {
    VLOG("~GaugeMetricProducer() called");
    if (mIsPulled && isRandomNSamples()) {
        mPullerManager->UnRegisterReceiver(mPullTagId, mConfigKey, this);
    }
}

void GaugeMetricProducer::onConfigUpdatedLocked(
        const StatsdConfig& config, const int configIndex, const int metricIndex,
        const vector<sp<AtomMatchingTracker>>& allAtomMatchingTrackers,
        const unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
        const unordered_map<int64_t, int>& newAtomMatchingTrackerMap,
        const sp<EventMatcherWizard>& matcherWizard,
        const vector<sp<ConditionTracker>>& allConditionTrackers,
        const unordered_map<int64_t, int>& conditionTrackerMap, const sp<ConditionWizard>& wizard,
        const unordered_map<int64_t, int>& metricToActivationMap,
        const unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
        unordered_map<int, vector<int>>& trackerToMetricMap,
        unordered_map<int, vector<int>>& conditionToMetricMap,
        unordered_map<int, vector<int>>& activationAtomTrackerToMetricMap,
        unordered_map<int, vector<int>>& deactivationAtomTrackerToMetricMap,
        vector<int>& metricsWithActivation) {
    MetricProducer::onConfigUpdatedLocked(
            config, configIndex, metricIndex, allAtomMatchingTrackers, oldAtomMatchingTrackerMap,
            newAtomMatchingTrackerMap, matcherWizard, allConditionTrackers, conditionTrackerMap,
            wizard, metricToActivationMap, allConditionsMap, trackerToMetricMap,
            conditionToMetricMap, activationAtomTrackerToMetricMap,
            deactivationAtomTrackerToMetricMap, metricsWithActivation);

    const GaugeMetric& metric = config.gauge_metric(configIndex);
    // Update appropriate indices: mWhatMatcherIndex, mConditionIndex and MetricsManager maps.
    handleMetricWithAtomMatchingTrackers(metric.what(), metricIndex, newAtomMatchingTrackerMap,
                                         trackerToMetricMap, mWhatMatcherIndex);

    // Need to update maps since the index changed, but mTriggerAtomId will not change.
    int triggerTrackerIndex;
    if (metric.has_trigger_event()) {
        handleMetricWithAtomMatchingTrackers(metric.trigger_event(), metricIndex,
                                             newAtomMatchingTrackerMap, trackerToMetricMap,
                                             triggerTrackerIndex);
    }

    if (metric.has_condition()) {
        handleMetricWithConditions(metric.condition(), metricIndex, conditionTrackerMap,
                                   mConditionTrackerIndex, conditionToMetricMap);
    }
    sp<EventMatcherWizard> tmpEventWizard = mEventMatcherWizard;
    mEventMatcherWizard = matcherWizard;

    // If this is a config update, we must have just forced a partial bucket. Pull if needed to get
    // data for the new bucket.
    if (mCondition == ConditionState::kTrue && mInternalActivationState.isActive && mIsPulled &&
        isRandomNSamples()) {
        pullAndMatchEventsLocked(mCurrentBucketStartTimeNs);
    }
}

void GaugeMetricProducer::onStateChanged(const int64_t eventTimeNs, const int32_t atomId,
                                         const HashableDimensionKey& primaryKey,
                                         const FieldValue& oldState, const FieldValue& newState) {
    VLOG("GaugeMetric %lld onStateChanged time %lld, State%d, key %s, %d -> %d",
         (long long)mMetricId, (long long)eventTimeNs, atomId, primaryKey.toString().c_str(),
         oldState.mValue.get<int32_t>(), newState.mValue.get<int32_t>());
}

std::shared_ptr<AsyncToken> GaugeMetricProducer::prepareForAsyncEvent(
        const PrepareAsyncParams& params) {
    std::lock_guard lock(mMutex);
    if (!flags::async_pulls()) {
        return nullptr;
    }
    bool activeStateChanged = updateExternalStateLocked(params);
    bool shouldSaveMetricState = std::visit(
            overloaded{
                    [&](const ConditionChangedParams& conditionParams) {
                        return shouldPullOnConditionChangedLocked(conditionParams.isConditionMet);
                    },
                    [&](const PullAlarmFiredParams& alarmParams) {
                        return mInternalActivationState.isActive &&
                               (mCondition == ConditionState::kTrue);
                    },
                    [&](const OnStateChangedParams& stateParams) { return false; },
                    [&](const OnLogEventParams& logEventParams) {
                        return logEventParams.atomId == mTriggerAtomId;
                    },
                    [&](const SlicedConditionChangedParams& slicedConditionParams) {
                        return shouldPullOnSlicedConditionChangedLocked(
                                slicedConditionParams.overallCondition);
                    },
                    [&](const PrepareFirstBucketParams& firstBucketParams) {
                        return shouldPullOnFirstBucketLocked();
                    },
                    [&](const SplitBucketParams& splitBucketParams) {
                        return mSplitBucketForAppUpgrade ? mSplitBucketForAppUpgrade.value()
                                                         : false;
                    },
                    [&](const LoadActiveMetricParams& params) { return false; },
                    [&](const ActivateParams& params) { return activeStateChanged && mIsPulled; },
                    [&](const CancelEventActivationParams& params) { return false; },
                    [&](const FlushIfExpireParams& params) { return false; }},
            params.params);

    if (mAsyncCount > 0) {
        shouldSaveMetricState = true;
    }

    if (shouldSaveMetricState) {
        if (mConditionSliced) {
            mWizard->createTimestampedCondition(mConditionTrackerIndex, params.elapsedTimestampNs);
        }
        for (const auto& [_, stateInfo] : mStateInfoMap) {
            stateInfo.tracker->createTimestampedState(params.elapsedTimestampNs);
        }
    }
    return std::make_shared<AsyncToken>(sp<AsyncReceiver>::fromExisting(this),
                                        params.elapsedTimestampNs, shouldSaveMetricState);
}

void GaugeMetricProducer::dumpStatesLocked(int out, bool verbose) const {
    if (mCurrentSlicedBucket == nullptr ||
        mCurrentSlicedBucket->size() == 0) {
        return;
    }

    dprintf(out, "GaugeMetric %lld dimension size %lu\n", (long long)mMetricId,
            (unsigned long)mCurrentSlicedBucket->size());
    if (verbose) {
        for (const auto& it : *mCurrentSlicedBucket) {
            dprintf(out, "\t(what)%s\t(states)%s  %d atoms\n",
                    it.first.getDimensionKeyInWhat().toString().c_str(),
                    it.first.getStateValuesKey().toString().c_str(), (int)it.second.size());
        }
    }
}

void GaugeMetricProducer::clearPastBucketsLocked(const int64_t dumpTimeNs) {
    flushIfNeededLocked(dumpTimeNs);
    mPastBuckets.clear();
    mSkippedBuckets.clear();
    resetDataCorruptionFlagsLocked();
    mTotalDataSize = 0;
}

void GaugeMetricProducer::onDumpReportLocked(const int64_t dumpTimeNs, const int64_t wallClockNs,
                                             const bool include_current_partial_bucket,
                                             const bool erase_data, const DumpLatency dumpLatency,
                                             std::set<string>* str_set, std::set<int32_t>& usedUids,
                                             ProtoOutputStream* protoOutput) {
    VLOG("Gauge metric %lld report now...", (long long)mMetricId);
    if (include_current_partial_bucket) {
        flushLocked(dumpTimeNs);
    } else {
        flushIfNeededLocked(dumpTimeNs);
    }

    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_ID, (long long)mMetricId);
    protoOutput->write(FIELD_TYPE_BOOL | FIELD_ID_IS_ACTIVE, mInternalActivationState.isActive);

    // Data corrupted reason
    writeDataCorruptedReasons(*protoOutput, FIELD_ID_DATA_CORRUPTED_REASON,
                              mDataCorruptedDueToQueueOverflow != DataCorruptionSeverity::kNone,
                              mDataCorruptedDueToSocketLoss != DataCorruptionSeverity::kNone);

    if (mPastBuckets.empty() && mSkippedBuckets.empty()) {
        if (erase_data) {
            resetDataCorruptionFlagsLocked();
        }
        return;
    }

    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_ESTIMATED_MEMORY_BYTES,
                       (long long)byteSizeLocked());

    if (mDimensionGuardrailHit) {
        protoOutput->write(FIELD_TYPE_BOOL | FIELD_ID_DIMENSION_GUARDRAIL_HIT,
                           mDimensionGuardrailHit);
    }

    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_TIME_BASE, (long long)mTimeBaseNs);
    protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_BUCKET_SIZE, (long long)mBucketSizeNs);

    // Fills the dimension path if not slicing by a primitive repeated field or position ALL.
    if (!mShouldUseNestedDimensions) {
        if (!mDimensionsInWhat.empty()) {
            uint64_t dimenPathToken = protoOutput->start(
                    FIELD_TYPE_MESSAGE | FIELD_ID_DIMENSION_PATH_IN_WHAT);
            writeDimensionPathToProto(mDimensionsInWhat, protoOutput);
            protoOutput->end(dimenPathToken);
        }
    }

    uint64_t protoToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_GAUGE_METRICS);

    for (const auto& skippedBucket : mSkippedBuckets) {
        uint64_t wrapperToken =
                protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED | FIELD_ID_SKIPPED);
        protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_SKIPPED_START_MILLIS,
                           (long long)(NanoToMillis(skippedBucket.bucketStartTimeNs)));
        protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_SKIPPED_END_MILLIS,
                           (long long)(NanoToMillis(skippedBucket.bucketEndTimeNs)));

        for (const auto& dropEvent : skippedBucket.dropEvents) {
            uint64_t dropEventToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                         FIELD_ID_SKIPPED_DROP_EVENT);
            protoOutput->write(FIELD_TYPE_INT32 | FIELD_ID_BUCKET_DROP_REASON, dropEvent.reason);
            protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_DROP_TIME, (long long) (NanoToMillis(dropEvent.dropTimeNs)));
            protoOutput->end(dropEventToken);
        }
        protoOutput->end(wrapperToken);
    }

    for (const auto& pair : mPastBuckets) {
        const MetricDimensionKey& dimensionKey = pair.first;

        VLOG("Gauge dimension key %s", dimensionKey.toString().c_str());
        uint64_t wrapperToken =
                protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED | FIELD_ID_DATA);

        // First fill dimension.
        if (mShouldUseNestedDimensions) {
            uint64_t dimensionToken = protoOutput->start(
                    FIELD_TYPE_MESSAGE | FIELD_ID_DIMENSION_IN_WHAT);
            writeDimensionToProto(dimensionKey.getDimensionKeyInWhat(), mUidFields, str_set,
                                  usedUids, protoOutput);
            protoOutput->end(dimensionToken);
        } else {
            writeDimensionLeafNodesToProto(dimensionKey.getDimensionKeyInWhat(),
                                           FIELD_ID_DIMENSION_LEAF_IN_WHAT, mUidFields, str_set,
                                           usedUids, protoOutput);
        }

        // Then fill slice_by_state.
        for (auto state : dimensionKey.getStateValuesKey().getValues()) {
            uint64_t stateToken = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                     FIELD_ID_SLICE_BY_STATE);
            writeStateToProto(state, protoOutput);
            protoOutput->end(stateToken);
        }

        // Then fill bucket_info (GaugeBucketInfo).
        for (const auto& bucket : pair.second) {
            uint64_t bucketInfoToken = protoOutput->start(
                    FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED | FIELD_ID_BUCKET_INFO);

            if (bucket.mBucketEndNs - bucket.mBucketStartNs != mBucketSizeNs) {
                protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_START_BUCKET_ELAPSED_MILLIS,
                                   (long long)NanoToMillis(bucket.mBucketStartNs));
                protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_END_BUCKET_ELAPSED_MILLIS,
                                   (long long)NanoToMillis(bucket.mBucketEndNs));
            } else {
                protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_BUCKET_NUM,
                                   (long long)(getBucketNumFromEndTimeNs(bucket.mBucketEndNs)));
            }

            if (!bucket.mAggregatedAtoms.empty()) {
                for (const auto& [atomDimensionKey, elapsedTimestampsNs] :
                     bucket.mAggregatedAtoms) {
                    uint64_t aggregatedAtomToken = protoOutput->start(
                            FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED | FIELD_ID_AGGREGATED_ATOM);
                    uint64_t atomToken =
                            protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_ID_ATOM_VALUE);
                    writeFieldValueTreeToStream(mAtomId,
                                                atomDimensionKey.getAtomFieldValues().getValues(),
                                                mUidFields, usedUids, protoOutput);
                    protoOutput->end(atomToken);
                    for (int64_t timestampNs : elapsedTimestampsNs) {
                        protoOutput->write(
                                FIELD_TYPE_INT64 | FIELD_COUNT_REPEATED | FIELD_ID_ATOM_TIMESTAMPS,
                                (long long)timestampNs);
                    }
                    protoOutput->end(aggregatedAtomToken);
                }
            }

            protoOutput->end(bucketInfoToken);
            VLOG("Gauge \t bucket [%lld - %lld] includes %d atoms.",
                 (long long)bucket.mBucketStartNs, (long long)bucket.mBucketEndNs,
                 (int)bucket.mAggregatedAtoms.size());
        }
        protoOutput->end(wrapperToken);
    }
    protoOutput->end(protoToken);


    if (erase_data) {
        mPastBuckets.clear();
        mSkippedBuckets.clear();
        mDimensionGuardrailHit = false;
        resetDataCorruptionFlagsLocked();
        mTotalDataSize = 0;
    }
}

void GaugeMetricProducer::prepareFirstBucketLocked() {
    if (shouldPullOnFirstBucketLocked()) {
        pullAndMatchEventsLocked(mCurrentBucketStartTimeNs);
    }
}

bool GaugeMetricProducer::shouldPullOnFirstBucketLocked() const {
    return mCondition == ConditionState::kTrue && mInternalActivationState.isActive && mIsPulled &&
           isRandomNSamples();
}

void GaugeMetricProducer::onDecrementAsyncCountLocked(const int64_t timestampNs, bool snapshotted) {
    if (!snapshotted) {
        return;
    }
    if (mConditionSliced) {
        mWizard->releaseTimestampedCondition(mConditionTrackerIndex, timestampNs);
    }
    for (const auto& [_, stateInfo] : mStateInfoMap) {
        stateInfo.tracker->releaseTimestampedState(timestampNs);
    }
}

// Only call if mCondition == ConditionState::kTrue && metric is active.
void GaugeMetricProducer::pullAndMatchEventsLocked(const int64_t timestampNs) {
    bool triggerPuller = false;
    switch(mSamplingType) {
        // When the metric wants to do random sampling and there is already one gauge atom for the
        // current bucket, do not do it again.
        case GaugeMetric::RANDOM_ONE_SAMPLE: {
            triggerPuller = mCurrentSlicedBucket->empty();
            break;
        }
        case GaugeMetric::CONDITION_CHANGE_TO_TRUE:
        case GaugeMetric::FIRST_N_SAMPLES: {
            triggerPuller = true;
            break;
        }
        default:
            break;
    }
    if (!triggerPuller || !shouldKeepRandomSample(mPullProbability)) {
        return;
    }
    vector<std::shared_ptr<LogEvent>> allData;
    if (!mPullerManager->Pull(mPullTagId, mConfigKey, timestampNs, &allData)) {
        ALOGE("Gauge Stats puller failed for tag: %d at %lld", mPullTagId, (long long)timestampNs);
        return;
    }
    const int64_t pullDelayNs = getElapsedRealtimeNs() - timestampNs;
    StatsdStats::getInstance().notePullDelay(mPullTagId, pullDelayNs);
    if (pullDelayNs > mMaxPullDelayNs) {
        ALOGE("Pull finish too late for atom %d", mPullTagId);
        StatsdStats::getInstance().notePullExceedMaxDelay(mPullTagId);
        return;
    }
    for (const auto& data : allData) {
        const auto [matchResult, transformedEvent] =
                mEventMatcherWizard->matchLogEvent(*data, mWhatMatcherIndex);
        if (matchResult == MatchingState::kMatched) {
            LogEvent localCopy = transformedEvent == nullptr ? *data : *transformedEvent;
            localCopy.setElapsedTimestampNs(timestampNs);
            if (flags::async_pulls()) {
                onMatchedLogEventLocked(mWhatMatcherIndex, localCopy, timestampNs);
            } else {
                onMatchedLogEventLocked(mWhatMatcherIndex, localCopy, -1);
            }
        }
    }
}

void GaugeMetricProducer::onActiveStateChangedLocked(const int64_t eventTimeNs,
                                                     const bool isActive) {
    MetricProducer::onActiveStateChangedLocked(eventTimeNs, isActive);

    if (ConditionState::kTrue != mCondition) {
        return;
    }

    if (isActive && mIsPulled && isRandomNSamples()) {
        pullAndMatchEventsLocked(eventTimeNs);
    }
}

void GaugeMetricProducer::onConditionChangedLocked(const bool conditionMet,
                                                   const int64_t eventTimeNs) {
    VLOG("GaugeMetric %lld onConditionChanged", (long long)mMetricId);

    mCondition = toConditionState(conditionMet);
    if (!mInternalActivationState.isActive) {
        return;
    }

    flushIfNeededLocked(eventTimeNs);
    if (shouldPullOnConditionChangedLocked(conditionMet)) {
        pullAndMatchEventsLocked(eventTimeNs);
    }  // else: Push mode. No need to proactively pull the gauge data.
}

bool GaugeMetricProducer::shouldPullOnConditionChangedLocked(const bool conditionMet) const {
    return mInternalActivationState.isActive && conditionMet && mIsPulled &&
           (isRandomNSamples() || mSamplingType == GaugeMetric::CONDITION_CHANGE_TO_TRUE);
}

void GaugeMetricProducer::onSlicedConditionMayChangeLocked(bool overallCondition,
                                                           const int64_t eventTimeNs) {
    VLOG("GaugeMetric %lld onSlicedConditionMayChange overall condition %d", (long long)mMetricId,
         overallCondition);
    mCondition = toConditionState(overallCondition);
    if (!mInternalActivationState.isActive) {
        return;
    }

    flushIfNeededLocked(eventTimeNs);
    // If the condition is sliced, mCondition is true if any of the dimensions is true. And we will
    // pull for every dimension.
    if (shouldPullOnSlicedConditionChangedLocked(overallCondition)) {
        pullAndMatchEventsLocked(eventTimeNs);
    }  // else: Push mode. No need to proactively pull the gauge data.
}

bool GaugeMetricProducer::shouldPullOnSlicedConditionChangedLocked(
        const bool overallCondition) const {
    return mInternalActivationState.isActive && overallCondition && mIsPulled &&
           mTriggerAtomId == -1;
}

vector<FieldValue> GaugeMetricProducer::getGaugeFields(const LogEvent& event) {
    vector<FieldValue> gaugeFields =
            mFieldMatchers.empty() ? event.getValues()
                                   : filterValues(mFieldMatchers, event.getValues(), mOmitFields);

    // Trim all dimension fields from output. Dimensions will appear in output report and will
    // benefit from dictionary encoding. For large pulled atoms, this can give the benefit of
    // optional repeated field.
    for (const auto& field : mDimensionsInWhat) {
        for (auto it = gaugeFields.begin(); it != gaugeFields.end();) {
            if (it->mField.matches(field)) {
                it = gaugeFields.erase(it);
            } else {
                it++;
            }
        }
    }
    return gaugeFields;
}

void GaugeMetricProducer::onDataPulled(const std::vector<std::shared_ptr<LogEvent>>& allData,
                                       PullResult pullResult, int64_t originalPullTimeNs) {
    std::lock_guard lock(mMutex);
    if (pullResult != PullResult::PULL_RESULT_SUCCESS || allData.size() == 0) {
        return;
    }
    const int64_t pullDelayNs = getElapsedRealtimeNs() - originalPullTimeNs;
    StatsdStats::getInstance().notePullDelay(mPullTagId, pullDelayNs);
    if (pullDelayNs > mMaxPullDelayNs) {
        ALOGE("Pull finish too late for atom %d", mPullTagId);
        StatsdStats::getInstance().notePullExceedMaxDelay(mPullTagId);
        return;
    }
    for (const auto& data : allData) {
        const auto [matchResult, transformedEvent] =
                mEventMatcherWizard->matchLogEvent(*data, mWhatMatcherIndex);
        if (matchResult == MatchingState::kMatched) {
            if (flags::async_pulls()) {
                onMatchedLogEventLocked(mWhatMatcherIndex,
                                        transformedEvent == nullptr ? *data : *transformedEvent,
                                        originalPullTimeNs);
            } else {
                onMatchedLogEventLocked(mWhatMatcherIndex,
                                        transformedEvent == nullptr ? *data : *transformedEvent,
                                        -1);
            }
        }
    }
}

bool GaugeMetricProducer::hitGuardRailLocked(const MetricDimensionKey& newKey) {
    if (mCurrentSlicedBucket->find(newKey) != mCurrentSlicedBucket->end()) {
        return false;
    }
    // 1. Report the tuple count if the tuple count > soft limit
    if (mCurrentSlicedBucket->size() >= mDimensionSoftLimit) {
        size_t newTupleCount = mCurrentSlicedBucket->size() + 1;
        StatsdStats::getInstance().noteMetricDimensionSize(mConfigKey, mMetricId, newTupleCount);
        // 2. Don't add more tuples, we are above the allowed threshold. Drop the data.
        if (newTupleCount > mDimensionHardLimit) {
            if (!mHasHitGuardrail) {
                ALOGE("GaugeMetric %lld dropping data for dimension key %s", (long long)mMetricId,
                      newKey.toString().c_str());
                mHasHitGuardrail = true;
            }
            mDimensionGuardrailHit = true;
            StatsdStats::getInstance().noteHardDimensionLimitReached(mMetricId);
            return true;
        }
    }

    return false;
}

void GaugeMetricProducer::onMatchedLogEventInternalLocked(
        const size_t matcherIndex, const MetricDimensionKey& eventKey,
        const ConditionKey& conditionKey, bool condition, const LogEvent& event,
        const map<int, HashableDimensionKey>& statePrimaryKeys) {
    if (condition == false) {
        return;
    }

    if (mPullTagId == -1 && mSamplingPercentage < 100 &&
        !shouldKeepRandomSample(mSamplingPercentage)) {
        return;
    }

    int64_t eventTimeNs = event.GetElapsedTimestampNs();
    if (eventTimeNs < mCurrentBucketStartTimeNs) {
        VLOG("Gauge Skip event due to late arrival: %lld vs %lld", (long long)eventTimeNs,
             (long long)mCurrentBucketStartTimeNs);
        return;
    }
    flushIfNeededLocked(eventTimeNs);

    if (mTriggerAtomId == event.GetTagId()) {
        // Both Active state and Condition are true here.
        // Active state being true is checked in onMatchedLogEventLocked.
        // Condition being true is checked at the start of this method.
        pullAndMatchEventsLocked(eventTimeNs);
        return;
    }

    // When gauge metric wants to randomly sample the output atom, we just simply use the first
    // gauge in the given bucket.
    if (mCurrentSlicedBucket->find(eventKey) != mCurrentSlicedBucket->end() &&
        mSamplingType == GaugeMetric::RANDOM_ONE_SAMPLE) {
        return;
    }
    if (hitGuardRailLocked(eventKey)) {
        return;
    }
    if ((*mCurrentSlicedBucket)[eventKey].size() >= mGaugeAtomsPerDimensionLimit) {
        return;
    }

    const int64_t truncatedElapsedTimestampNs = truncateTimestampIfNecessary(event);
    GaugeAtom gaugeAtom(mFieldMatchers.empty() && mDimensionsInWhat.empty() ? event.getValues()
                                                                            : getGaugeFields(event),
                        truncatedElapsedTimestampNs);
    (*mCurrentSlicedBucket)[eventKey].push_back(gaugeAtom);
    // Anomaly detection on gauge metric only works when there is one numeric
    // field specified.
    if (mAnomalyTrackers.size() > 0) {
        if (gaugeAtom.mFields.size() == 1) {
            const Value& value = gaugeAtom.mFields.begin()->mValue;
            auto gaugeVal = toDouble(value);
            if (gaugeVal.has_value()) {
                for (auto& tracker : mAnomalyTrackers) {
                    tracker->detectAndDeclareAnomaly(eventTimeNs, mCurrentBucketNum, mMetricId,
                                                     eventKey, gaugeVal.value());
                }
            } else {
                VLOG("Gauge metric %lld has non-numeric field for anomaly detection",
                     (long long)mMetricId);
            }
        }
    }
}

void GaugeMetricProducer::updateCurrentSlicedBucketForAnomaly() {
    for (const auto& slice : *mCurrentSlicedBucket) {
        if (slice.second.empty()) {
            continue;
        }
        // TODO(b/431880913): here it assumes anomaly detection works for
        // the first atom's first field, but the code in onMatchedLogEvent()
        // checks if there is only one value. It only sends the first atom
        // per dimension to anomaly detection.
        const Value& value = slice.second.front().mFields.front().mValue;
        auto doubleVal = toDouble(value);
        if (!doubleVal.has_value()) {
            VLOG("Gauge metric %lld has non-numeric field for anomaly detection",
                 (long long)mMetricId);
        }
        (*mCurrentSlicedBucketForAnomaly)[slice.first] =
                doubleVal.has_value() ? doubleVal.value() : 0;
    }
}

void GaugeMetricProducer::dropDataLocked(const int64_t dropTimeNs) {
    flushIfNeededLocked(dropTimeNs);
    StatsdStats::getInstance().noteBucketDropped(mMetricId);
    mPastBuckets.clear();
    resetDataCorruptionFlagsLocked();
    mTotalDataSize = 0;
}

// When a new matched event comes in, we check if event falls into the current
// bucket. If not, flush the old counter to past buckets and initialize the new
// bucket.
// if data is pushed, onMatchedLogEvent will only be called through onConditionChanged() inside
// the GaugeMetricProducer while holding the lock.
void GaugeMetricProducer::flushIfNeededLocked(const int64_t eventTimeNs) {
    int64_t currentBucketEndTimeNs = getCurrentBucketEndTimeNs();

    if (eventTimeNs < currentBucketEndTimeNs) {
        VLOG("Gauge eventTime is %lld, less than next bucket start time %lld",
             (long long)eventTimeNs, (long long)(mCurrentBucketStartTimeNs + mBucketSizeNs));
        return;
    }

    // Adjusts the bucket start and end times.
    int64_t numBucketsForward = 1 + (eventTimeNs - currentBucketEndTimeNs) / mBucketSizeNs;
    int64_t nextBucketNs = currentBucketEndTimeNs + (numBucketsForward - 1) * mBucketSizeNs;
    flushCurrentBucketLocked(eventTimeNs, nextBucketNs);

    mCurrentBucketNum += numBucketsForward;
    VLOG("Gauge metric %lld: new bucket start time: %lld", (long long)mMetricId,
         (long long)mCurrentBucketStartTimeNs);
}

void GaugeMetricProducer::flushCurrentBucketLocked(const int64_t eventTimeNs,
                                                   const int64_t nextBucketStartTimeNs) {
    int64_t fullBucketEndTimeNs = getCurrentBucketEndTimeNs();
    int64_t bucketEndTime = eventTimeNs < fullBucketEndTimeNs ? eventTimeNs : fullBucketEndTimeNs;

    GaugeBucket info;
    info.mBucketStartNs = mCurrentBucketStartTimeNs;
    info.mBucketEndNs = bucketEndTime;

    // Add bucket to mPastBuckets if bucket is large enough.
    // Otherwise, drop the bucket data and add bucket metadata to mSkippedBuckets.
    bool isBucketLargeEnough = info.mBucketEndNs - mCurrentBucketStartTimeNs >= mMinBucketSizeNs;
    if (isBucketLargeEnough) {
        for (const auto& slice : *mCurrentSlicedBucket) {
            info.mAggregatedAtoms.clear();
            for (const GaugeAtom& atom : slice.second) {
                AtomDimensionKey key(mAtomId, HashableDimensionKey(atom.mFields));
                vector<int64_t>& elapsedTimestampsNs = info.mAggregatedAtoms[key];
                elapsedTimestampsNs.push_back(atom.mElapsedTimestampNs);
            }
            auto& bucketList = mPastBuckets[slice.first];
            const bool isFirstBucket = bucketList.empty();
            bucketList.push_back(info);
            mTotalDataSize += computeGaugeBucketSizeLocked(eventTimeNs >= fullBucketEndTimeNs,
                                                           /*dimKey=*/slice.first, isFirstBucket,
                                                           info.mAggregatedAtoms);
            VLOG("Gauge gauge metric %lld, dump key value: %s", (long long)mMetricId,
                 slice.first.toString().c_str());
        }
    } else if (mInternalActivationState.isActive) {
        mCurrentSkippedBucket.bucketStartTimeNs = mCurrentBucketStartTimeNs;
        mCurrentSkippedBucket.bucketEndTimeNs = bucketEndTime;
        if (!maxDropEventsReached()) {
            mCurrentSkippedBucket.dropEvents.emplace_back(
                    buildDropEvent(eventTimeNs, BucketDropReason::BUCKET_TOO_SMALL));
        }
        mSkippedBuckets.emplace_back(mCurrentSkippedBucket);
        mTotalDataSize += computeSkippedBucketSizeLocked(mCurrentSkippedBucket);
    }

    // If we have anomaly trackers, we need to update the partial bucket values.
    if (mAnomalyTrackers.size() > 0) {
        updateCurrentSlicedBucketForAnomaly();

        if (eventTimeNs > fullBucketEndTimeNs) {
            // This is known to be a full bucket, so send this data to the anomaly tracker.
            for (auto& tracker : mAnomalyTrackers) {
                tracker->addPastBucket(mCurrentSlicedBucketForAnomaly, mCurrentBucketNum);
            }
            mCurrentSlicedBucketForAnomaly = std::make_shared<DimToValMap>();
        }
    }

    mCurrentSlicedBucket = std::make_shared<DimToGaugeAtomsMap>();
    mCurrentBucketStartTimeNs = nextBucketStartTimeNs;
    mCurrentSkippedBucket.reset();
    // Reset mHasHitGuardrail boolean since bucket was reset
    mHasHitGuardrail = false;
}

// Estimate for the size of a GaugeBucket.
size_t GaugeMetricProducer::computeGaugeBucketSizeLocked(
        const bool isFullBucket, const MetricDimensionKey& dimKey, const bool isFirstBucket,
        const std::unordered_map<AtomDimensionKey, std::vector<int64_t>>& aggregatedAtoms) const {
    size_t bucketSize =
            MetricProducer::computeBucketSizeLocked(isFullBucket, dimKey, isFirstBucket);

    // Gauge Atoms and timestamps
    for (const auto& pair : aggregatedAtoms) {
        bucketSize += getFieldValuesSizeV2(pair.first.getAtomFieldValues().getValues());
        bucketSize += sizeof(int64_t) * pair.second.size();
    }

    return bucketSize;
}

size_t GaugeMetricProducer::byteSizeLocked() const {
    sp<ConfigMetadataProvider> configMetadataProvider = getConfigMetadataProvider();
    if (configMetadataProvider != nullptr && configMetadataProvider->useV2SoftMemoryCalculation()) {
        return computeOverheadSizeLocked(!mPastBuckets.empty() || !mSkippedBuckets.empty(),
                                         mDimensionGuardrailHit) +
               mTotalDataSize;
    }
    size_t totalSize = 0;
    for (const auto& pair : mPastBuckets) {
        for (const auto& bucket : pair.second) {
            for (const auto& [atomDimensionKey, elapsedTimestampsNs] : bucket.mAggregatedAtoms) {
                totalSize += sizeof(FieldValue) *
                             atomDimensionKey.getAtomFieldValues().getValues().size();
                totalSize += sizeof(int64_t) * elapsedTimestampsNs.size();
            }
        }
    }
    return totalSize;
}

MetricProducer::DataCorruptionSeverity GaugeMetricProducer::determineCorruptionSeverity(
        int32_t atomId, DataCorruptedReason reason, LostAtomType atomType) const {
    switch (atomType) {
        case LostAtomType::kWhat:
            return DataCorruptionSeverity::kResetOnDump;
        case LostAtomType::kCondition:
            return DataCorruptionSeverity::kUnrecoverable;
        case LostAtomType::kState:
            break;
    };
    return DataCorruptionSeverity::kNone;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
