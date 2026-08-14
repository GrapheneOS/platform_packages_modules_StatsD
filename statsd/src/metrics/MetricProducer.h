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

#ifndef METRIC_PRODUCER_H
#define METRIC_PRODUCER_H

#include <com_android_os_statsd_flags.h>
#include <src/active_config_list.pb.h>
#include <src/guardrail/stats_log_enums.pb.h>
#include <utils/RefBase.h>

#include <atomic>
#include <unordered_map>

#include "HashableDimensionKey.h"
#include "MetricProducerVisitor.h"
#include "anomaly/AnomalyTracker.h"
#include "async/AsyncTask.h"
#include "async/AsyncToken.h"
#include "condition/ConditionTimer.h"
#include "condition/ConditionWizard.h"
#include "config/ConfigKey.h"
#include "config/ConfigMetadataProvider.h"
#include "guardrail/StatsdStats.h"
#include "matchers/EventMatcherWizard.h"
#include "matchers/matcher_util.h"
#include "packages/PackageInfoListener.h"
#include "src/statsd_metadata.pb.h"  // MetricMetadata
#include "state/StateListener.h"
#include "state/StateTracker.h"
#include "stats_util.h"
#include "utils/ShardOffsetProvider.h"
#include "utils/api_tracing.h"

namespace flags = com::android::os::statsd::flags;

namespace android {
namespace os {
namespace statsd {

// If the metric has no activation requirement, it will be active once the metric producer is
// created.
// If the metric needs to be activated by atoms, the metric producer will start
// with kNotActive state, turn to kActive or kActiveOnBoot when the activation event arrives, become
// kNotActive when it reaches the duration limit (timebomb). If the activation event arrives again
// before or after it expires, the event producer will be re-activated and ttl will be reset.
enum ActivationStatus {
    kNotActive = 0,
    kActive = 1,
    kActiveOnBoot = 2,
};

enum DumpLatency {
    // In some cases, we only have a short time range to do the dump, e.g. statsd is being killed.
    // We might be able to return all the data in this mode. For instance, pull metrics might need
    // to be pulled when the current bucket is requested.
    FAST = 1,
    // In other cases, it is fine for a dump to take more than a few milliseconds, e.g. config
    // updates.
    NO_TIME_CONSTRAINTS = 2
};

enum MetricType {
    METRIC_TYPE_EVENT = 1,
    METRIC_TYPE_COUNT = 2,
    METRIC_TYPE_DURATION = 3,
    METRIC_TYPE_GAUGE = 4,
    METRIC_TYPE_VALUE = 5,
    METRIC_TYPE_KLL = 6,
    METRIC_TYPE_JOURNEY = 7,
};

struct Activation {
    Activation(const ActivationType& activationType, int64_t ttlNs)
        : ttl_ns(ttlNs),
          start_ns(0),
          state(ActivationStatus::kNotActive),
          activationType(activationType) {
    }

    const int64_t ttl_ns;
    int64_t start_ns;
    ActivationStatus state;
    const ActivationType activationType;
};

// Used to track the internal and external activation state for metrics that
// contain metric activations. These methods are not thread safe and should be
// called with the metric producer lock held.
struct ActivationState {
    std::unordered_map<int, std::shared_ptr<Activation>> eventActivationMap;
    std::unordered_map<int, std::vector<std::shared_ptr<Activation>>> eventDeactivationMap;
    bool isActive = false;

    ActivationState() = default;

    ActivationState(const std::unordered_map<int, std::shared_ptr<Activation>>& activationMap,
                    const std::unordered_map<int, std::vector<std::shared_ptr<Activation>>>&
                            deactivationMap);

    void updateActiveState();

    ActivationState clone() const;

    bool activate(int activationTrackerIndex, int64_t elapsedTimestampNs);

    void cancelEventActivation(int deactivationTrackerIndex, int64_t elapsedTimestampNs,
                               bool& activationChanged);

    bool evaluateActiveState(int64_t elapsedTimestampNs);

    void loadActiveMetric(const ActiveMetric& activeMetric, int64_t currentTimeNs);
};

struct DropEvent {
    // Reason for dropping the bucket and/or marking the bucket invalid.
    BucketDropReason reason;
    // The timestamp of the drop event.
    int64_t dropTimeNs;
};

struct SkippedBucket {
    // Start time of the dropped bucket.
    int64_t bucketStartTimeNs;
    // End time of the dropped bucket.
    int64_t bucketEndTimeNs;
    // List of events that invalidated this bucket.
    std::vector<DropEvent> dropEvents;

    void reset() {
        bucketStartTimeNs = 0;
        bucketEndTimeNs = 0;
        dropEvents.clear();
    }
};

struct SamplingInfo {
    // Matchers for sampled fields. Currently only one sampled dimension is supported.
    std::vector<Matcher> sampledWhatFields;

    int shardCount = 0;
};

template <class T>
std::optional<bool> getAppUpgradeBucketSplit(const T& metric) {
    return metric.has_split_bucket_for_app_upgrade()
                   ? std::make_optional<bool>(metric.split_bucket_for_app_upgrade())
                   : std::nullopt;
}

// A MetricProducer is responsible for compute one single metric, creating stats log report, and
// writing the report to dropbox. MetricProducers should respond to package changes as required in
// PackageInfoListener, but if none of the metrics are slicing by package name, then the update can
// be a no-op.
class MetricProducer : public virtual RefBase, public virtual StateListener {
public:
    MetricProducer(int64_t metricId, const ConfigKey& key, int64_t timeBaseNs,
                   const int conditionIndex,
                   const std::vector<ConditionState>& initialConditionCache,
                   const sp<ConditionWizard>& wizard, const uint64_t protoHash,
                   const std::unordered_map<int, std::shared_ptr<Activation>>& eventActivationMap,
                   const std::unordered_map<int, std::vector<std::shared_ptr<Activation>>>&
                           eventDeactivationMap,
                   const std::optional<bool> splitBucketForAppUpgrade,
                   const wp<ConfigMetadataProvider> configMetadataProvider,
                   const StateInfoMap& stateInfoMap, const bool isPulled);

    virtual ~MetricProducer();

    void onFirstRef() override;

    ConditionState initialCondition(
            const int conditionIndex,
            const std::vector<ConditionState>& initialConditionCache) const {
        return conditionIndex >= 0 ? initialConditionCache[conditionIndex] : ConditionState::kTrue;
    }

    // Update appropriate state on config updates. Primarily, all indices need to be updated.
    // This metric and all of its dependencies are guaranteed to be preserved across the update.
    // This function also updates several maps used by metricsManager.
    // This function clears all anomaly trackers. All anomaly trackers need to be added again.
    void onConfigUpdated(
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
            std::vector<int>& metricsWithActivation) {
        std::lock_guard lock(mMutex);
        onConfigUpdatedLocked(config, configIndex, metricIndex, allAtomMatchingTrackers,
                              oldAtomMatchingTrackerMap, newAtomMatchingTrackerMap, matcherWizard,
                              allConditionTrackers, conditionTrackerMap, wizard,
                              metricToActivationMap, allConditionsMap, trackerToMetricMap,
                              conditionToMetricMap, activationAtomTrackerToMetricMap,
                              deactivationAtomTrackerToMetricMap, metricsWithActivation);
    }

    /**
     * Force a partial bucket split on app upgrade
     */
    void notifyAppUpgrade(int64_t eventTimeNs) {
        std::lock_guard lock(mMutex);
        const bool splitBucket =
                mSplitBucketForAppUpgrade ? mSplitBucketForAppUpgrade.value() : false;
        if (!splitBucket) {
            return;
        }
        notifyAppUpgradeInternalLocked(eventTimeNs);
    }

    void notifyAppRemoved(int64_t eventTimeNs) {
        // Force buckets to split on removal also.
        notifyAppUpgrade(eventTimeNs);
    }

    /**
     * Force a partial bucket split on boot complete.
     */
    virtual void onStatsdInitCompleted(int64_t eventTimeNs) {
        ATRACE_CALL();
        std::lock_guard lock(mMutex);
        flushLocked(eventTimeNs);
    }

    // Consume the parsed stats log entry that already matched the "what" of the metric.
    void onMatchedLogEvent(const size_t matcherIndex, const LogEvent& event) {
        std::lock_guard lock(mMutex);
        onMatchedLogEventLocked(matcherIndex, event);
    }

    void onMatchedLogEvent(const size_t matcherIndex, const LogEvent& event,
                           const int64_t queryTimestamp) {
        std::lock_guard lock(mMutex);
        onMatchedLogEventLocked(matcherIndex, event, queryTimestamp);
    }

    virtual std::shared_ptr<AsyncToken> prepareForAsyncEvent(
            const PrepareAsyncParams& params) override;

    void onPrepareForAsyncEventFailed(const PrepareAsyncParams& params) const;

    virtual void onPrepareForAsyncEventFailedLocked(const PrepareAsyncParams& params) const {
        // TODO(b/503437748): Implement failure handling for pulled gauge/value metrics.
    }

    void incrementAsyncCount() override;

    void decrementAsyncCount(const int64_t timestampNs, bool snapshotted) override;

    virtual void onDecrementAsyncCountLocked(const int64_t timestampNs, bool snapshotted);

    enum class LostAtomType {
        kWhat = 0,
        kCondition,
        kState,
    };

    void onMatchedLogEventLost(int32_t atomId, DataCorruptedReason reason, LostAtomType atomType) {
        std::lock_guard lock(mMutex);
        onMatchedLogEventLostLocked(atomId, reason, atomType);
    }

    void onConditionChanged(const bool condition, int64_t eventTime) {
        std::lock_guard lock(mMutex);
        onConditionChangedLocked(condition, eventTime);
    }

    void onSlicedConditionMayChange(bool overallCondition, int64_t eventTime) {
        std::lock_guard lock(mMutex);
        onSlicedConditionMayChangeLocked(overallCondition, eventTime);
    }

    inline bool isConditionSliced() const {
        std::lock_guard lock(mMutex);
        return mConditionSliced;
    };

    void onStateEventLost(int32_t atomId, DataCorruptedReason reason) override {
        std::lock_guard lock(mMutex);
        onMatchedLogEventLostLocked(atomId, reason, LostAtomType::kState);
    }

    // Output the metrics data to [protoOutput]. All metrics reports end with the same timestamp.
    // This method clears all the past buckets.
    void onDumpReport(const int64_t dumpTimeNs, const int64_t wallClockNs,
                      const bool include_current_partial_bucket, const bool erase_data,
                      const DumpLatency dumpLatency, std::set<std::string>* str_set,
                      std::set<int32_t>& usedUids, android::util::ProtoOutputStream* protoOutput) {
        std::lock_guard lock(mMutex);
        onDumpReportLocked(dumpTimeNs, wallClockNs, include_current_partial_bucket, erase_data,
                           dumpLatency, str_set, usedUids, protoOutput);
    }

    virtual void onConfigUpdatedLocked(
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
            std::vector<int>& metricsWithActivation);

    void clearPastBuckets(const int64_t dumpTimeNs) {
        std::lock_guard lock(mMutex);
        clearPastBucketsLocked(dumpTimeNs);
    }

    void prepareFirstBucket() {
        std::lock_guard lock(mMutex);
        prepareFirstBucketLocked();
    }

    // Returns the memory in bytes currently used to store this metric's data. Does not change
    // state.
    size_t byteSize() const {
        std::lock_guard lock(mMutex);
        return byteSizeLocked();
    }

    void dumpStates(int out, bool verbose) const {
        std::lock_guard lock(mMutex);
        dumpStatesLocked(out, verbose);
    }

    // Let MetricProducer drop in-memory data to save memory.
    // We still need to keep future data valid and anomaly tracking work, which means we will
    // have to flush old data, informing anomaly trackers then safely drop old data.
    // We still keep current bucket data for future metrics' validity.
    void dropData(const int64_t dropTimeNs) {
        std::lock_guard lock(mMutex);
        dropDataLocked(dropTimeNs);
    }

    void loadActiveMetric(const ActiveMetric& activeMetric, int64_t currentTimeNs) {
        std::lock_guard lock(mMutex);
        loadActiveMetricLocked(activeMetric, currentTimeNs);
    }

    void activate(int activationTrackerIndex, int64_t elapsedTimestampNs) {
        std::lock_guard lock(mMutex);
        activateLocked(activationTrackerIndex, elapsedTimestampNs);
    }

    void cancelEventActivation(int deactivationTrackerIndex, int64_t elapsedTimestampNs);

    // Returns the external active state. Internal state should be accessed
    // directly using mInternalActivationState.
    bool isActive() const {
        std::lock_guard lock(mMutex);
        return isActiveLocked();
    }

    bool shouldRunAsync() const override {
        std::lock_guard lock(mMutex);
        return mIsPulled;
    }

    void flushIfExpire(int64_t elapsedTimestampNs);

    void writeActiveMetricToProtoOutputStream(int64_t currentTimeNs, const DumpReportReason reason,
                                              ProtoOutputStream* proto);

    virtual bool writeMetricMetadataToProto(metadata::MetricMetadata* metricMetadata) {
        return false;
    }

    virtual void loadMetricMetadataFromProto(const metadata::MetricMetadata& metricMetadata) {};

    /* Called when the metric is to about to be removed from config. */
    virtual void onMetricRemove() {
    }

    // Start: getters/setters
    inline int64_t getMetricId() const {
        return mMetricId;
    }

    inline uint64_t getProtoHash() const {
        return mProtoHash;
    }

    const inline std::unordered_map<int, std::shared_ptr<Activation>>& getEventActivationMap() {
        return mInternalActivationState.eventActivationMap;
    }

    const inline std::unordered_map<int, std::shared_ptr<Activation>>&
    getEventActivationMapExternal() {
        return mExternalActivationState.eventActivationMap;
    }

    virtual MetricType getMetricType() const = 0;

    // For test only.
    inline int64_t getCurrentBucketNum() const {
        return mCurrentBucketNum;
    }

    /* Adds an AnomalyTracker and returns it. */
    virtual sp<AnomalyTracker> addAnomalyTracker(const Alert& alert,
                                                 const sp<AlarmMonitor>& anomalyAlarmMonitor,
                                                 const UpdateStatus& updateStatus,
                                                 const int64_t updateTimeNs) {
        std::lock_guard lock(mMutex);
        sp<AnomalyTracker> anomalyTracker = new AnomalyTracker(alert, mConfigKey);
        mAnomalyTrackers.push_back(anomalyTracker);
        return anomalyTracker;
    }

    /* Adds an AnomalyTracker that has already been created */
    virtual void addAnomalyTracker(sp<AnomalyTracker>& anomalyTracker, int64_t updateTimeNs) {
        std::lock_guard lock(mMutex);
        mAnomalyTrackers.push_back(anomalyTracker);
    }

    void setSamplingInfo(SamplingInfo samplingInfo) {
        std::lock_guard lock(mMutex);
        mSampledWhatFields.swap(samplingInfo.sampledWhatFields);
        mShardCount = samplingInfo.shardCount;
    }

    void setUidFields(std::vector<Matcher> uidFields) {
        std::lock_guard lock(mMutex);
        mUidFields.swap(uidFields);
    }

    int64_t getCurrentBucketStartNs() const {
        std::lock_guard lock(mMutex);
        return mCurrentBucketStartTimeNs;
    }

    virtual void accept(MetricProducerVisitor& visitor);

protected:
    /**
     * Flushes the current bucket if the eventTime is after the current bucket's end time.
     */
    virtual void flushIfNeededLocked(int64_t eventTime) {};

    /**
     * For metrics that aggregate (ie, every metric producer except for EventMetricProducer),
     * we need to be able to flush the current buckets on demand (ie, end the current bucket and
     * start new bucket). If this function is called when eventTimeNs is greater than the current
     * bucket's end timestamp, than we flush up to the end of the latest full bucket; otherwise,
     * we assume that we want to flush a partial bucket. The bucket start timestamp and bucket
     * number are not changed by this function. This method should only be called by
     * flushIfNeededLocked or flushLocked or the app upgrade handler; the caller MUST update the
     * bucket timestamp and bucket number as needed.
     */
    virtual void flushCurrentBucketLocked(int64_t eventTimeNs, int64_t nextBucketStartTimeNs) {};

    /**
     * Flushes all the data including the current partial bucket.
     */
    void flushLocked(int64_t eventTimeNs) {
        flushIfNeededLocked(eventTimeNs);
        flushCurrentBucketLocked(eventTimeNs, eventTimeNs);
    };

    virtual void notifyAppUpgradeInternalLocked(const int64_t eventTimeNs) {
        flushLocked(eventTimeNs);
    }

    /*
     * Individual metrics can implement their own business logic here. All pre-processing is done.
     *
     * [matcherIndex]: the index of the matcher which matched this event. This is interesting to
     *                 DurationMetric, because it has start/stop/stop_all 3 matchers.
     * [eventKey]: the extracted dimension key for the final output. if the metric doesn't have
     *             dimensions, it will be DEFAULT_DIMENSION_KEY
     * [conditionKey]: the keys of conditions which should be used to query the condition for this
     *                 target event (from MetricConditionLink). This is passed to individual metrics
     *                 because DurationMetric needs it to be cached.
     * [condition]: whether condition is met. If condition is sliced, this is the result coming from
     *              query with ConditionWizard; If condition is not sliced, this is the
     *              nonSlicedCondition.
     * [event]: the log event, just in case the metric needs its data, e.g., EventMetric.
     */
    virtual void onMatchedLogEventInternalLocked(
            const size_t matcherIndex, const MetricDimensionKey& eventKey,
            const ConditionKey& conditionKey, bool condition, const LogEvent& event,
            const std::map<int, HashableDimensionKey>& statePrimaryKeys) = 0;

    // Consume the parsed stats log entry that already matched the "what" of the metric.
    virtual void onMatchedLogEventLocked(const size_t matcherIndex, const LogEvent& event);
    virtual void onMatchedLogEventLocked(const size_t matcherIndex, const LogEvent& event,
                                         const int64_t queryTimestamp);
    virtual void onMatchedLogEventLostLocked(int32_t atomId, DataCorruptedReason reason,
                                             LostAtomType atomType);
    virtual void onConditionChangedLocked(const bool condition, int64_t eventTime) = 0;
    virtual void onSlicedConditionMayChangeLocked(bool overallCondition,
                                                  const int64_t eventTime) = 0;
    virtual void onDumpReportLocked(const int64_t dumpTimeNs, const int64_t wallClockNs,
                                    const bool include_current_partial_bucket,
                                    const bool erase_data, const DumpLatency dumpLatency,
                                    std::set<std::string>* str_set, std::set<int32_t>& usedUids,
                                    android::util::ProtoOutputStream* protoOutput) = 0;
    virtual void clearPastBucketsLocked(const int64_t dumpTimeNs) = 0;
    virtual void prepareFirstBucketLocked() {};
    virtual size_t byteSizeLocked() const = 0;
    virtual void dumpStatesLocked(int out, bool verbose) const = 0;
    virtual void dropDataLocked(const int64_t dropTimeNs) = 0;
    void loadActiveMetricLocked(const ActiveMetric& activeMetric, int64_t currentTimeNs);
    void activateLocked(int activationTrackerIndex, int64_t elapsedTimestampNs);
    void flushIfExpireLocked(int64_t elapsedTimestampNs);
    void cancelEventActivationLocked(int deactivationTrackerIndex);
    void loadActiveMetricExternalLocked(const ActiveMetric& activeMetric, int64_t currentTimeNs);
    void activateExternalLocked(int activationTrackerIndex, int64_t elapsedTimestampNs);
    void cancelEventActivationExternalLocked(int deactivationTrackerIndex,
                                             int64_t elapsedTimestampNs);
    bool updateExternalStateLocked(const PrepareAsyncParams& params);

    // Computes the size of a newly added bucket to this metric, taking into account any new
    // dimensions that are introduced if necessary.
    virtual size_t computeBucketSizeLocked(const bool isFullBucket,
                                           const MetricDimensionKey& dimKey,
                                           const bool isFirstBucket) const;
    size_t computeOverheadSizeLocked(const bool hasPastBuckets,
                                     const bool dimensionGuardrailHit) const;
    size_t computeSkippedBucketSizeLocked(const SkippedBucket& skippedBucket) const;

    bool evaluateActiveStateLocked(int64_t elapsedTimestampNs);

    virtual void onActiveStateChangedLocked(const int64_t eventTimeNs, const bool isActive) {
        if (!isActive) {
            flushLocked(eventTimeNs);
        }
    }

    inline bool isActiveLocked() const {
        if (flags::async_pulls()) {
            return mExternalActivationState.isActive;
        }
        return mInternalActivationState.isActive;
    }

    // Convenience to compute the current bucket's end time, which is always aligned with the
    // start time of the metric.
    int64_t getCurrentBucketEndTimeNs() const {
        return mTimeBaseNs + (mCurrentBucketNum + 1) * mBucketSizeNs;
    }

    int64_t getBucketNumFromEndTimeNs(const int64_t endNs) {
        return (endNs - mTimeBaseNs) / mBucketSizeNs - 1;
    }

    // If a state map exists for the given atom, replace the original state
    // value with the group id mapped to the value.
    // If no state map exists, keep the original state value.
    void mapStateValue(const StateInfo& stateInfo, FieldValue* value) const;

    // Returns a HashableDimensionKey with unknown state value for each state
    // atom.
    HashableDimensionKey getUnknownStateKey();

    DropEvent buildDropEvent(const int64_t dropTimeNs, const BucketDropReason reason) const;

    // Returns true if the number of drop events in the current bucket has
    // exceeded the maximum number allowed, which is currently capped at 10.
    bool maxDropEventsReached() const;

    bool passesSampleCheckLocked(const std::vector<FieldValue>& values) const;

    const int64_t mMetricId;

    // Hash of the Metric's proto bytes from StatsdConfig, including any activations.
    // Used to determine if the definition of this metric has changed across a config update.
    const uint64_t mProtoHash;

    const ConfigKey mConfigKey;

    // The time when this metric producer was first created. The end time for the current bucket
    // can be computed from this based on mCurrentBucketNum.
    const int64_t mTimeBaseNs;

    // Start time may not be aligned with the start of statsd if there is an app upgrade in the
    // middle of a bucket.
    int64_t mCurrentBucketStartTimeNs;

    // Used by anomaly detector to track which bucket we are in. This is not sent with the produced
    // report.
    int64_t mCurrentBucketNum;

    int64_t mBucketSizeNs;

    ConditionState mCondition;

    ConditionTimer mConditionTimer;

    int mConditionTrackerIndex;

    // TODO(b/185770739): use !mMetric2ConditionLinks.empty()
    bool mConditionSliced;

    sp<ConditionWizard> mWizard;

    bool mContainANYPositionInDimensionsInWhat;

    // Metrics slicing by primitive repeated field and/or position ALL need to use nested
    // dimensions.
    bool mShouldUseNestedDimensions;

    std::vector<Matcher> mDimensionsInWhat;  // The dimensions_in_what defined in statsd_config

    // True iff the metric to condition links cover all dimension fields in the condition tracker.
    // This field is always false for combinational condition trackers.
    bool mHasLinksToAllConditionDimensionsInTracker;

    std::vector<Metric2Condition> mMetric2ConditionLinks;

    std::vector<sp<AnomalyTracker>> mAnomalyTrackers;

    mutable std::mutex mMutex;

    // Used to reference count the number of async tasks currently pending for
    // this metric. Metrics cannot accurately determine whether snapshots are
    // needed in #prepareForAsyncEvent() if there are async tasks pending for
    // this metric. Instead snapshots are always taken if mAsyncCount > 0.
    std::atomic_int mAsyncCount{0};

    // Tracks the internal activation state for this metric. Used for internally
    // within the metric producer for updating the metric state and to compute
    // metric data. This value is updated asynchronously.
    ActivationState mInternalActivationState;

    // Tracks the external activation state for this metric. This value is
    // precomputed synchronously. Used by the metrics manager to determine the
    // eventual activation state of this metric.
    ActivationState mExternalActivationState;

    std::optional<UploadThreshold> mUploadThreshold;

    const std::optional<bool> mSplitBucketForAppUpgrade;

    SkippedBucket mCurrentSkippedBucket;
    // Buckets that were invalidated and had their data dropped.
    std::vector<SkippedBucket> mSkippedBuckets;

    // If hard dimension guardrail is hit, do not spam logcat. This is a per bucket tracker.
    mutable bool mHasHitGuardrail;

    // Matchers for sampled fields. Currently only one sampled dimension is supported.
    std::vector<Matcher> mSampledWhatFields;

    int mShardCount;

    // For tracking uid fields in a metric. Only needed if the field is not annotated in the atom
    // and omit_unused_uids_in_uidmap = true.
    std::vector<Matcher> mUidFields;

    sp<ConfigMetadataProvider> getConfigMetadataProvider() const;

    wp<ConfigMetadataProvider> mConfigMetadataProvider;

    enum DataCorruptionSeverity { kNone = 0, kResetOnDump, kUnrecoverable };

    DataCorruptionSeverity mDataCorruptedDueToSocketLoss = DataCorruptionSeverity::kNone;
    DataCorruptionSeverity mDataCorruptedDueToQueueOverflow = DataCorruptionSeverity::kNone;

    /**
     * @brief Determines DataCorruptionSeverity based on source and atom type being lost
     *
     * @return DataCorruptionSeverity
     */
    virtual DataCorruptionSeverity determineCorruptionSeverity(int32_t /*atomId*/,
                                                               DataCorruptedReason /*reason*/,
                                                               LostAtomType /*atomType*/) const {
        return DataCorruptionSeverity::kNone;
    };

    /**
     * @brief Resets data corruption reason info if no unrecoverable errors observed
     */
    void resetDataCorruptionFlagsLocked();

    size_t mTotalDataSize = 0;

    // Maps atom ids to StateInfo structs, which contain StateTrackers, group maps, and what and
    // state fields from MetricStateLinks.
    const StateInfoMap mStateInfoMap;

    // if this is pulled metric
    const bool mIsPulled = false;

    void prepareStatesLocked();

    friend class SocketLossInfoTest;
    FRIEND_TEST(CountMetricE2eTest, TestSlicedState);
    FRIEND_TEST(CountMetricE2eTest, TestSlicedStateWithMap);
    FRIEND_TEST(CountMetricE2eTest, TestMultipleSlicedStates);
    FRIEND_TEST(CountMetricE2eTest, TestSlicedStateWithPrimaryFields);
    FRIEND_TEST(CountMetricE2eTest, TestInitialConditionChanges);

    FRIEND_TEST(DurationMetricE2eTest, TestWithActivation);
    FRIEND_TEST(DurationMetricE2eTest, TestWithCondition);
    FRIEND_TEST(DurationMetricE2eTest, TestWithSlicedCondition);
    FRIEND_TEST(DurationMetricE2eTest, TestWithActivationAndSlicedCondition);
    FRIEND_TEST(DurationMetricE2eTest, TestWithSlicedState);
    FRIEND_TEST(DurationMetricE2eTest, TestWithConditionAndSlicedState);
    FRIEND_TEST(DurationMetricE2eTest, TestWithSlicedStateMapped);
    FRIEND_TEST(DurationMetricE2eTest, TestWithSlicedStatePrimaryFieldsSubset);

    FRIEND_TEST(EventMetricE2eTest, TestSlicedState);

    FRIEND_TEST(MetricActivationE2eTest, TestCountMetric);
    FRIEND_TEST(MetricActivationE2eTest, TestCountMetricWithOneDeactivation);
    FRIEND_TEST(MetricActivationE2eTest, TestCountMetricWithTwoDeactivations);
    FRIEND_TEST(MetricActivationE2eTest, TestCountMetricWithSameDeactivation);
    FRIEND_TEST(MetricActivationE2eTest, TestCountMetricWithTwoMetricsTwoDeactivations);

    FRIEND_TEST(StatsLogProcessorTest, TestActiveConfigMetricDiskWriteRead);
    FRIEND_TEST(StatsLogProcessorTest, TestActivationOnBoot);
    FRIEND_TEST(StatsLogProcessorTest, TestActivationOnBootMultipleActivations);
    FRIEND_TEST(StatsLogProcessorTest,
                TestActivationOnBootMultipleActivationsDifferentActivationTypes);
    FRIEND_TEST(StatsLogProcessorTest, TestActivationsPersistAcrossSystemServerRestart);

    FRIEND_TEST(ValueMetricE2eTest, TestInitWithSlicedState);
    FRIEND_TEST(ValueMetricE2eTest, TestInitWithSlicedState_WithDimensions);
    FRIEND_TEST(ValueMetricE2eTest, TestInitWithSlicedState_WithIncorrectDimensions);
    FRIEND_TEST(ValueMetricE2eTest, TestInitialConditionChanges);

    FRIEND_TEST(MetricsManagerUtilTest, TestInitialConditions);
    FRIEND_TEST(MetricsManagerUtilTest, TestSampledMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestUidFields);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitCountMetricsHasInvalidMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitGaugeMetricsHasInvalidMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitDurationMetricsHasInvalidMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitEventMetricsHasInvalidMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitValueMetricsHasInvalidMetrics);
    FRIEND_TEST(MetricsManagerUtilTest, TestInitKllMetricsHasInvalidMetrics);
    FRIEND_TEST(JourneyMetricsManagerUtilTest, TestJourneyMetricUidFieldsParsed);

    FRIEND_TEST(ConfigUpdateTest, TestUpdateMetricActivations);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateCountMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateEventMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateGaugeMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateDurationMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateMetricsMultipleTypes);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateMetricsMultipleTypesWithJourney);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateAlerts);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateEventMetricHasInvalidMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateCountMetricsHasInvalidMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateGaugeMetricsHasInvalidMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateDurationMetricsHasInvalidMetrics);
    FRIEND_TEST(ConfigUpdateTest, TestUpdateAlertsHasInvalidAlert);

    FRIEND_TEST(EventMetricProducerTest, TestCorruptedDataReason_OnDumpReport);
    FRIEND_TEST(EventMetricProducerTest, TestCorruptedDataReason_OnDropData);
    FRIEND_TEST(EventMetricProducerTest, TestCorruptedDataReason_OnClearPastBuckets);
    FRIEND_TEST(EventMetricProducerTest, TestCorruptedDataReason_UnrecoverableLossOfCondition);
};

}  // namespace statsd
}  // namespace os
}  // namespace android
#endif  // METRIC_PRODUCER_H
