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

#include "MetricProducer.h"

#include "MetricProducerVisitor.h"
#include "guardrail/StatsdStats.h"
#include "metrics/parsing_utils/metrics_manager_util.h"
#include "state/StateTracker.h"

using android::util::FIELD_COUNT_REPEATED;
using android::util::FIELD_TYPE_ENUM;
using android::util::FIELD_TYPE_INT32;
using android::util::FIELD_TYPE_INT64;
using android::util::FIELD_TYPE_MESSAGE;
using android::util::ProtoOutputStream;

namespace android {
namespace os {
namespace statsd {

using std::map;
using std::nullopt;
using std::optional;
using std::set;
using std::shared_ptr;
using std::unordered_map;
using std::vector;

// for ActiveMetric
const int FIELD_ID_ACTIVE_METRIC_ID = 1;
const int FIELD_ID_ACTIVE_METRIC_ACTIVATION = 2;

// for ActiveEventActivation
const int FIELD_ID_ACTIVE_EVENT_ACTIVATION_ATOM_MATCHER_INDEX = 1;
const int FIELD_ID_ACTIVE_EVENT_ACTIVATION_REMAINING_TTL_NANOS = 2;
const int FIELD_ID_ACTIVE_EVENT_ACTIVATION_STATE = 3;

MetricProducer::MetricProducer(
        int64_t metricId, const ConfigKey& key, const int64_t timeBaseNs, const int conditionIndex,
        const vector<ConditionState>& initialConditionCache, const sp<ConditionWizard>& wizard,
        const uint64_t protoHash,
        const std::unordered_map<int, shared_ptr<Activation>>& eventActivationMap,
        const std::unordered_map<int, vector<shared_ptr<Activation>>>& eventDeactivationMap,
        const optional<bool> splitBucketForAppUpgrade,
        const wp<ConfigMetadataProvider> configMetadataProvider, const StateInfoMap& stateInfoMap,
        const bool isPulled)
    : mMetricId(metricId),
      mProtoHash(protoHash),
      mConfigKey(key),
      mTimeBaseNs(timeBaseNs),
      mCurrentBucketStartTimeNs(timeBaseNs),
      mCurrentBucketNum(0),
      mCondition(initialCondition(conditionIndex, initialConditionCache)),
      // For metrics with pull events, condition timer will be set later within the constructor
      mConditionTimer(false, timeBaseNs),
      mConditionTrackerIndex(conditionIndex),
      mConditionSliced(false),
      mWizard(wizard),
      mContainANYPositionInDimensionsInWhat(false),
      mShouldUseNestedDimensions(false),
      mHasLinksToAllConditionDimensionsInTracker(false),
      mEventActivationMap(eventActivationMap),
      mEventDeactivationMap(eventDeactivationMap),
      mIsActive(mEventActivationMap.empty()),
      mSplitBucketForAppUpgrade(splitBucketForAppUpgrade),
      mHasHitGuardrail(false),
      mSampledWhatFields({}),
      mShardCount(0),
      mConfigMetadataProvider(configMetadataProvider),
      mStateInfoMap(stateInfoMap),
      mIsPulled(isPulled) {
}

void MetricProducer::onConfigUpdatedLocked(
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
    sp<ConditionWizard> tmpWizard = mWizard;
    mWizard = wizard;

    unordered_map<int, shared_ptr<Activation>> newEventActivationMap;
    unordered_map<int, vector<shared_ptr<Activation>>> newEventDeactivationMap;
    handleMetricActivationOnConfigUpdate(config, mMetricId, metricIndex, metricToActivationMap,
                                         oldAtomMatchingTrackerMap, newAtomMatchingTrackerMap,
                                         mEventActivationMap, activationAtomTrackerToMetricMap,
                                         deactivationAtomTrackerToMetricMap, metricsWithActivation,
                                         newEventActivationMap, newEventDeactivationMap);
    mEventActivationMap = newEventActivationMap;
    mEventDeactivationMap = newEventDeactivationMap;
    mAnomalyTrackers.clear();
}

void MetricProducer::onMatchedLogEventLocked(const size_t matcherIndex, const LogEvent& event) {
    onMatchedLogEventLocked(matcherIndex, event, /*queryTimestamp=*/-1);
}

void MetricProducer::onMatchedLogEventLocked(const size_t matcherIndex, const LogEvent& event,
                                             const int64_t queryTimestamp) {
    if (!mIsActive) {
        return;
    }
    int64_t eventTimeNs = event.GetElapsedTimestampNs();
    // this is old event, maybe statsd restarted?
    if (eventTimeNs < mTimeBaseNs) {
        return;
    }

    if (!passesSampleCheckLocked(event.getValues())) {
        return;
    }

    bool isAsyncEvent = queryTimestamp >= 0;

    bool condition;
    ConditionKey conditionKey;
    if (mConditionSliced) {
        for (const auto& link : mMetric2ConditionLinks) {
            getDimensionForCondition(event.getValues(), link, &conditionKey[link.conditionId]);
        }
        auto conditionState = isAsyncEvent
                                      ? mWizard->query(mConditionTrackerIndex, conditionKey,
                                                       !mHasLinksToAllConditionDimensionsInTracker,
                                                       queryTimestamp)
                                      : mWizard->query(mConditionTrackerIndex, conditionKey,
                                                       !mHasLinksToAllConditionDimensionsInTracker);
        condition = (conditionState == ConditionState::kTrue);
    } else {
        // TODO: The unknown condition state is not handled here, we should fix it.
        condition = mCondition == ConditionState::kTrue;
    }

    // Stores atom id to primary key pairs for each state atom that the metric is
    // sliced by.
    std::map<int, HashableDimensionKey> statePrimaryKeys;

    // For each sliced state, query StateTracker for the state value using
    // either the primary key or the DEFAULT_DIMENSION_KEY.
    //
    // Expected functionality: for any case where the MetricStateLinks are
    // initialized incorrectly (ex. # of state links != # of primary fields, no
    // links are provided for a state with primary fields, links are provided
    // in the wrong order, etc.), StateTracker will simply return kStateUnknown
    // when queried using an incorrect key.
    HashableDimensionKey stateValuesKey;
    for (auto const& [atomId, stateInfo] : mStateInfoMap) {
        FieldValue value;
        if (!stateInfo.metricFields.empty()) {
            HashableDimensionKey& primaryKey = statePrimaryKeys[atomId];
            getDimensionForState(event.getValues(), stateInfo.metricFields, stateInfo.stateFields,
                                 &primaryKey);
            value = isAsyncEvent ? stateInfo.tracker->getStateValue(primaryKey, queryTimestamp)
                                 : stateInfo.tracker->getStateValue(primaryKey);
        } else {
            // if no MetricStateLinks exist for this state atom,
            // query using the default dimension key (empty HashableDimensionKey)
            value = isAsyncEvent ? stateInfo.tracker->getStateValue(DEFAULT_DIMENSION_KEY,
                                                                    queryTimestamp)
                                 : stateInfo.tracker->getStateValue(DEFAULT_DIMENSION_KEY);
        }
        mapStateValue(stateInfo, &value);
        stateValuesKey.addValue(value);
    }

    HashableDimensionKey dimensionInWhat;
    filterValues(mDimensionsInWhat, event.getValues(), &dimensionInWhat);
    MetricDimensionKey metricKey(dimensionInWhat, stateValuesKey);
    onMatchedLogEventInternalLocked(matcherIndex, metricKey, conditionKey, condition, event,
                                    statePrimaryKeys);
}

/**
 * @brief Updates data corruption state overriding lower severity state with a higher
 *        Inherited classes are responsible for proper severity determination according
 *        to loss parameters (see @determineCorruptionSeverity)
 */
void MetricProducer::onMatchedLogEventLostLocked(int32_t atomId, DataCorruptedReason reason,
                                                 LostAtomType atomType) {
    const DataCorruptionSeverity newSeverity =
            determineCorruptionSeverity(atomId, reason, atomType);
    switch (reason) {
        case DATA_CORRUPTED_SOCKET_LOSS:
            mDataCorruptedDueToSocketLoss = std::max(mDataCorruptedDueToSocketLoss, newSeverity);
            break;
        case DATA_CORRUPTED_EVENT_QUEUE_OVERFLOW:
            mDataCorruptedDueToQueueOverflow =
                    std::max(mDataCorruptedDueToQueueOverflow, newSeverity);
            break;
        default:
            ALOGW("Unsupported data corruption reason reported %d", reason);
            break;
    }
}

void MetricProducer::resetDataCorruptionFlagsLocked() {
    if (mDataCorruptedDueToSocketLoss != DataCorruptionSeverity::kUnrecoverable) {
        mDataCorruptedDueToSocketLoss = DataCorruptionSeverity::kNone;
    }
    if (mDataCorruptedDueToQueueOverflow != DataCorruptionSeverity::kUnrecoverable) {
        mDataCorruptedDueToQueueOverflow = DataCorruptionSeverity::kNone;
    }
}

bool MetricProducer::evaluateActiveStateLocked(int64_t elapsedTimestampNs) {
    bool isActive = mEventActivationMap.empty();
    for (auto& it : mEventActivationMap) {
        if (it.second->state == ActivationState::kActive &&
            elapsedTimestampNs > it.second->ttl_ns + it.second->start_ns) {
            it.second->state = ActivationState::kNotActive;
        }
        if (it.second->state == ActivationState::kActive) {
            isActive = true;
        }
    }
    return isActive;
}

void MetricProducer::flushIfExpire(int64_t elapsedTimestampNs) {
    std::lock_guard lock(mMutex);
    flushIfExpireLocked(elapsedTimestampNs);
}

void MetricProducer::flushIfExpireLocked(int64_t elapsedTimestampNs) {
    if (!mIsActive) {
        return;
    }
    const bool isActive = evaluateActiveStateLocked(elapsedTimestampNs);
    if (!isActive) {  // Metric went from active to not active.
        onActiveStateChangedLocked(elapsedTimestampNs, false);

        // Set mIsActive to false after onActiveStateChangedLocked to ensure any pulls that occur
        // through onActiveStateChangedLocked are processed.
        mIsActive = false;
    }
}

void MetricProducer::activateLocked(int activationTrackerIndex, int64_t elapsedTimestampNs) {
    auto it = mEventActivationMap.find(activationTrackerIndex);
    if (it == mEventActivationMap.end()) {
        return;
    }
    auto& activation = it->second;
    if (ACTIVATE_ON_BOOT == activation->activationType) {
        if (ActivationState::kNotActive == activation->state) {
            activation->state = ActivationState::kActiveOnBoot;
        }
        // If the Activation is already active or set to kActiveOnBoot, do nothing.
        return;
    }
    activation->start_ns = elapsedTimestampNs;
    activation->state = ActivationState::kActive;
    if (!mIsActive) {  // Metric was previously inactive and now is active.
        // Set mIsActive to true before onActiveStateChangedLocked to ensure any pulls that occur
        // through onActiveStateChangedLocked are processed.
        mIsActive = true;

        onActiveStateChangedLocked(elapsedTimestampNs, true);
    }
}

void MetricProducer::cancelEventActivation(int deactivationTrackerIndex,
                                           int64_t elapsedTimestampNs) {
    std::lock_guard lock(mMutex);
    auto it = mEventDeactivationMap.find(deactivationTrackerIndex);
    if (it == mEventDeactivationMap.end()) {
        return;
    }
    bool changed = false;
    for (auto& activationToCancelIt : it->second) {
        if (activationToCancelIt->state != ActivationState::kNotActive) {
            activationToCancelIt->state = ActivationState::kNotActive;
            changed = true;
        }
    }
    if (changed) {
        flushIfExpireLocked(elapsedTimestampNs);
    }
}

void MetricProducer::loadActiveMetricLocked(const ActiveMetric& activeMetric,
                                            int64_t currentTimeNs) {
    if (mEventActivationMap.size() == 0) {
        return;
    }
    for (int i = 0; i < activeMetric.activation_size(); i++) {
        const auto& activeEventActivation = activeMetric.activation(i);
        auto it = mEventActivationMap.find(activeEventActivation.atom_matcher_index());
        if (it == mEventActivationMap.end()) {
            ALOGE("Saved event activation not found");
            continue;
        }
        auto& activation = it->second;
        // If the event activation does not have a state, assume it is active.
        if (!activeEventActivation.has_state() ||
                activeEventActivation.state() == ActiveEventActivation::ACTIVE) {
            // We don't want to change the ttl for future activations, so we set the start_ns
            // such that start_ns + ttl_ns == currentTimeNs + remaining_ttl_nanos
            activation->start_ns =
                currentTimeNs + activeEventActivation.remaining_ttl_nanos() - activation->ttl_ns;
            activation->state = ActivationState::kActive;
            mIsActive = true;
        } else if (activeEventActivation.state() == ActiveEventActivation::ACTIVATE_ON_BOOT) {
            activation->state = ActivationState::kActiveOnBoot;
        }
    }
}

void MetricProducer::writeActiveMetricToProtoOutputStream(
        int64_t currentTimeNs, const DumpReportReason reason, ProtoOutputStream* proto) {
    proto->write(FIELD_TYPE_INT64 | FIELD_ID_ACTIVE_METRIC_ID, (long long)mMetricId);
    for (auto& it : mEventActivationMap) {
        const int atom_matcher_index = it.first;
        const shared_ptr<Activation>& activation = it.second;

        if (ActivationState::kNotActive == activation->state ||
                (ActivationState::kActive == activation->state &&
                 activation->start_ns + activation->ttl_ns < currentTimeNs)) {
            continue;
        }

        const uint64_t activationToken = proto->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                FIELD_ID_ACTIVE_METRIC_ACTIVATION);
        proto->write(FIELD_TYPE_INT32 | FIELD_ID_ACTIVE_EVENT_ACTIVATION_ATOM_MATCHER_INDEX,
                atom_matcher_index);
        if (ActivationState::kActive == activation->state) {
            const int64_t remainingTtlNs =
                    activation->start_ns + activation->ttl_ns - currentTimeNs;
            proto->write(FIELD_TYPE_INT64 | FIELD_ID_ACTIVE_EVENT_ACTIVATION_REMAINING_TTL_NANOS,
                    (long long)remainingTtlNs);
            proto->write(FIELD_TYPE_ENUM | FIELD_ID_ACTIVE_EVENT_ACTIVATION_STATE,
                    ActiveEventActivation::ACTIVE);

        } else if (ActivationState::kActiveOnBoot == activation->state) {
            if (reason == DEVICE_SHUTDOWN || reason == TERMINATION_SIGNAL_RECEIVED) {
                proto->write(
                        FIELD_TYPE_INT64 | FIELD_ID_ACTIVE_EVENT_ACTIVATION_REMAINING_TTL_NANOS,
                        (long long)activation->ttl_ns);
                proto->write(FIELD_TYPE_ENUM | FIELD_ID_ACTIVE_EVENT_ACTIVATION_STATE,
                                    ActiveEventActivation::ACTIVE);
            } else if (reason == STATSCOMPANION_DIED) {
                // We are saving because of system server death, not due to a device shutdown.
                // Next time we load, we do not want to activate metrics that activate on boot.
                proto->write(FIELD_TYPE_ENUM | FIELD_ID_ACTIVE_EVENT_ACTIVATION_STATE,
                                                    ActiveEventActivation::ACTIVATE_ON_BOOT);
            }
        }
        proto->end(activationToken);
    }
}

void MetricProducer::mapStateValue(const StateInfo& stateInfo, FieldValue* value) const {
    // check if there is a state map for this atom
    if (stateInfo.groupMap.empty()) {
        return;
    }
    auto valueIt = stateInfo.groupMap.find(value->mValue.get<int32_t>());
    if (valueIt == stateInfo.groupMap.end()) {
        // state map exists, but value was not put in a state group
        // so set mValue to kStateUnknown
        // TODO(tsaichristine): handle incomplete state maps
        value->mValue.set(kStateUnknown);
    } else {
        // set mValue to group_id
        value->mValue.set(valueIt->second);
    }
}

HashableDimensionKey MetricProducer::getUnknownStateKey() {
    HashableDimensionKey stateKey;
    for (auto const& [atomId, _] : mStateInfoMap) {
        FieldValue fieldValue;
        fieldValue.mField.setTag(atomId);
        fieldValue.mValue.set(kStateUnknown);
        stateKey.addValue(fieldValue);
    }
    return stateKey;
}

DropEvent MetricProducer::buildDropEvent(const int64_t dropTimeNs,
                                         const BucketDropReason reason) const {
    DropEvent event;
    event.reason = reason;
    event.dropTimeNs = dropTimeNs;
    return event;
}

bool MetricProducer::maxDropEventsReached() const {
    return mCurrentSkippedBucket.dropEvents.size() >= StatsdStats::kMaxLoggedBucketDropEvents;
}

bool MetricProducer::passesSampleCheckLocked(const vector<FieldValue>& values) const {
    // Only perform sampling if shard count is correct and there is a sampled what field.
    if (mShardCount <= 1 || mSampledWhatFields.size() == 0) {
        return true;
    }
    // If filtering fails, don't perform sampling. Event could be a gauge trigger event or stop all
    // event.
    FieldValue sampleFieldValue;
    if (!filterValues(mSampledWhatFields[0], values, &sampleFieldValue)) {
        return true;
    }
    return shouldKeepSample(sampleFieldValue, ShardOffsetProvider::getInstance().getShardOffset(),
                            mShardCount);
}

sp<ConfigMetadataProvider> MetricProducer::getConfigMetadataProvider() const {
    sp<ConfigMetadataProvider> provider = mConfigMetadataProvider.promote();
    if (provider == nullptr) {
        ALOGE("Could not promote ConfigMetadataProvider");
        StatsdStats::getInstance().noteConfigMetadataProviderPromotionFailed(mConfigKey);
    }
    return provider;
}

size_t MetricProducer::computeBucketSizeLocked(const bool isFullBucket,
                                               const MetricDimensionKey& dimKey,
                                               const bool isFirstBucket) const {
    size_t bucketSize = 0;

    // Bucket timestamps or bucket number
    bucketSize += isFullBucket ? sizeof(int32_t) : 2 * sizeof(int64_t);

    // Each dimension / state key can have multiple buckets. Add the size only for the first bucket.
    if (isFirstBucket) {
        bucketSize += dimKey.getSize(mShouldUseNestedDimensions);
    }

    return bucketSize;
}

size_t MetricProducer::computeOverheadSizeLocked(const bool hasPastBuckets,
                                                 const bool dimensionGuardrailHit) const {
    size_t overheadSize = 0;

    // MetricId + isActive
    overheadSize += sizeof(int64_t) + sizeof(bool);

    if (hasPastBuckets) {
        if (dimensionGuardrailHit) {
            overheadSize += sizeof(int32_t);
        }

        // estimated_memory_bytes
        overheadSize += sizeof(int32_t);
        // mTimeBase and mBucketSizeNs
        overheadSize += 2 * sizeof(int64_t);

        if (!mShouldUseNestedDimensions) {
            // Assume dimensions data adds an additional atomTag + # of dimension fields
            overheadSize += sizeof(int32_t);
            overheadSize += sizeof(int32_t) * mDimensionsInWhat.size();
        }
    }

    const int32_t dataCorruptedReasonsCount =
            (mDataCorruptedDueToQueueOverflow != DataCorruptionSeverity::kNone) +
            (mDataCorruptedDueToSocketLoss != DataCorruptionSeverity::kNone);
    if (dataCorruptedReasonsCount > 0) {
        // adding extra int32 to account for the array length
        overheadSize += (dataCorruptedReasonsCount + 1) * sizeof(int32_t);
    }

    return overheadSize;
}

size_t MetricProducer::computeSkippedBucketSizeLocked(const SkippedBucket& skippedBucket) const {
    size_t skippedBucketSize = 0;

    // Bucket Start, Bucket End
    skippedBucketSize += 2 * sizeof(int64_t);

    // DropType, Drop Time
    skippedBucketSize += (sizeof(int32_t) + sizeof(int64_t)) * skippedBucket.dropEvents.size();

    return skippedBucketSize;
}

void MetricProducer::onFirstRef() {
    std::lock_guard lock(mMutex);
    prepareStatesLocked();
}

void MetricProducer::prepareStatesLocked() {
    for (auto& [atomId, stateInfo] : mStateInfoMap) {
        stateInfo.tracker->registerListener(wp<StateListener>::fromExisting(this));
    }
}

void MetricProducer::accept(MetricProducerVisitor& visitor) {
    visitor.visit(*this);
}

void MetricProducer::onPrepareForAsyncEventFailed(const PrepareAsyncParams& params) const {
    std::lock_guard lock(mMutex);
    onPrepareForAsyncEventFailedLocked(params);
}

void MetricProducer::incrementAsyncCount() {
    mAsyncCount++;
}

void MetricProducer::decrementAsyncCount(const int64_t timestampNs) {
    std::lock_guard lock(mMutex);
    mAsyncCount--;
    onDecrementAsyncCountLocked(timestampNs);
}

void MetricProducer::onDecrementAsyncCountLocked(const int64_t timestampNs) {
    mWizard->releaseTimestampedCondition(mConditionTrackerIndex, timestampNs);
    for (const auto& [_, stateInfo] : mStateInfoMap) {
        stateInfo.tracker->releaseTimestampedState(timestampNs);
    }
}

MetricProducer::~MetricProducer() {
    for (const auto& [atomId, stateInfo] : mStateInfoMap) {
        stateInfo.tracker->unregisterListener(wp<StateListener>::fromExisting(this));
    }
}

}  // namespace statsd
}  // namespace os
}  // namespace android
