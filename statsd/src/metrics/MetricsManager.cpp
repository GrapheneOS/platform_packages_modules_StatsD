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
#if !defined(NDEBUG) && !defined(DEBUG)
#define NDEBUG  // comment to enable assert
#endif          /* !defined(NDEBUG) && !defined(DEBUG) */
#include "Log.h"

#include "MetricsManager.h"

#include <assert.h>
#include <com_android_os_statsd_flags.h>
#include <private/android_filesystem_config.h>

#include "CountMetricProducer.h"
#include "async/AsyncReceiver.h"
#include "async/AsyncTask.h"
#include "async/AsyncTaskQueue.h"
#include "async/AsyncToken.h"
#include "condition/CombinationConditionTracker.h"
#include "condition/SimpleConditionTracker.h"
#include "flags/FlagProvider.h"
#include "guardrail/StatsdStats.h"
#include "matchers/CombinationAtomMatchingTracker.h"
#include "matchers/SimpleAtomMatchingTracker.h"
#include "metrics/RestrictedEventMetricProducer.h"
#include "parsing_utils/config_update_utils.h"
#include "parsing_utils/metrics_manager_util.h"
#include "state/StateManager.h"
#include "state/StateTracker.h"
#include "stats_log_util.h"
#include "stats_util.h"
#include "statslog_statsd.h"
#include "utils/api_tracing.h"

using android::util::FIELD_COUNT_REPEATED;
using android::util::FIELD_TYPE_INT32;
using android::util::FIELD_TYPE_INT64;
using android::util::FIELD_TYPE_MESSAGE;
using android::util::FIELD_TYPE_STRING;
using android::util::ProtoOutputStream;

using std::function;
using std::map;
using std::nullopt;
using std::optional;
using std::set;
using std::shared_ptr;
using std::string;
using std::unique_ptr;
using std::unordered_map;
using std::unordered_set;
using std::vector;

namespace flags = com::android::os::statsd::flags;

namespace android {
namespace os {
namespace statsd {

const int FIELD_ID_METRICS = 1;
const int FIELD_ID_ANNOTATIONS = 7;
const int FIELD_ID_ANNOTATIONS_INT64 = 1;
const int FIELD_ID_ANNOTATIONS_INT32 = 2;

// for ActiveConfig
const int FIELD_ID_ACTIVE_CONFIG_ID = 1;
const int FIELD_ID_ACTIVE_CONFIG_UID = 2;
const int FIELD_ID_ACTIVE_CONFIG_METRIC = 3;

MetricsManager::MetricsManager(const ConfigKey& key, const StatsdConfig& config,
                               const int64_t timeBaseNs, const int64_t currentTimeNs,
                               const sp<UidMap>& uidMap,
                               const sp<StatsPullerManager>& pullerManager,
                               const sp<AlarmMonitor>& anomalyAlarmMonitor,
                               const sp<AlarmMonitor>& periodicAlarmMonitor,
                               const sp<StateManager>& globalStateManager,
                               const sp<AsyncTaskQueue>& asyncTaskQueue)
    : mConfigKey(key),
      mUidMap(uidMap),
      mAsyncTaskQueue(asyncTaskQueue),
      mPackageCertificateHashSizeBytes(
              static_cast<uint8_t>(config.package_certificate_hash_size_bytes())),
      mTtlNs(config.has_ttl_in_seconds() ? config.ttl_in_seconds() * NS_PER_SEC : -1),
      mTtlEndNs(-1),
      mLastReportTimeNs(currentTimeNs),
      mLastReportWallClockNs(getWallClockNs()),
      mPullerManager(pullerManager),
      mShouldPersistHistory(config.persist_locally()),
      mUseV2SoftMemoryCalculation(config.statsd_config_options().use_v2_soft_memory_limit()),
      mOmitSystemUidsInUidMap(config.statsd_config_options().omit_system_uids_in_uidmap()),
      mOmitUnusedUidsInUidMap(config.statsd_config_options().omit_unused_uids_in_uidmap()),
      mAllowlistedUidMapPackages(
              set<string>(config.statsd_config_options().uidmap_package_allowlist().begin(),
                          config.statsd_config_options().uidmap_package_allowlist().end())) {
    if (!isAtLeastU() && config.has_restricted_metrics_delegate_package_name()) {
        mInvalidEntities[{key.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_RESTRICTED_METRIC_NOT_ENABLED);
        return;
    }
    if (config.has_restricted_metrics_delegate_package_name()) {
        mRestrictedMetricsDelegatePackageName = config.restricted_metrics_delegate_package_name();
    }
    // Init the ttl end timestamp.
    refreshTtl(timeBaseNs);

    if (!config.scoped_state_atom().empty()) {
        mScopedStateManager = sp<StateManager>::make(mAsyncTaskQueue);
    }

    mInvalidEntities = initStatsdConfig(
            key, config, uidMap, pullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
            globalStateManager, mScopedStateManager, timeBaseNs, currentTimeNs, this,
            mTagIdsToMatchersMap, mAllAtomMatchingTrackers, mAtomMatchingTrackerMap,
            mAllConditionTrackers, mConditionTrackerMap, mAllMetricProducers, mMetricProducerMap,
            mAllAnomalyTrackers, mAllPeriodicAlarmTrackers, mConditionToMetricMap,
            mTrackerToMetricMap, mTrackerToConditionMap, mActivationAtomTrackerToMetricMap,
            mDeactivationAtomTrackerToMetricMap, mAlertTrackerMap, mMetricIndexesWithActivation,
            mStateProtoHashes, mNoReportMetricIds);

    mHashStringsInReport = config.hash_strings_in_metric_report();
    mVersionStringsInReport = config.version_strings_in_metric_report();
    mInstallerInReport = config.installer_in_metric_report();

    createAllLogSourcesFromConfig(config);
    setMaxMetricsBytesFromConfig(config);
    setTriggerGetDataBytesFromConfig(config);
    mPullerManager->RegisterPullUidProvider(mConfigKey, this);

    // Store the sub-configs used.
    for (const auto& annotation : config.annotation()) {
        mAnnotations.emplace_back(annotation.field_int64(), annotation.field_int32());
    }
    verifyGuardrailsAndUpdateStatsdStats();
    initializeConfigActiveStatus();

    mLogEventCache.init(mAllAtomMatchingTrackers.size(), mAllConditionTrackers.size());
}

MetricsManager::~MetricsManager() {
    mPullerManager->UnregisterPullUidProvider(mConfigKey, this);

    VLOG("~MetricsManager()");
}

bool MetricsManager::updateConfig(const StatsdConfig& config, const int64_t timeBaseNs,
                                  const int64_t currentTimeNs,
                                  const sp<AlarmMonitor>& anomalyAlarmMonitor,
                                  const sp<AlarmMonitor>& periodicAlarmMonitor,
                                  const sp<StateManager>& globalStateManager) {
    mInvalidEntities.clear();
    if (!isAtLeastU() && config.has_restricted_metrics_delegate_package_name()) {
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_RESTRICTED_METRIC_NOT_ENABLED);
        return false;
    }
    if (config.has_restricted_metrics_delegate_package_name()) {
        mRestrictedMetricsDelegatePackageName = config.restricted_metrics_delegate_package_name();
    } else {
        mRestrictedMetricsDelegatePackageName = nullopt;
    }
    vector<sp<AtomMatchingTracker>> newAtomMatchingTrackers;
    unordered_map<int64_t, int> newAtomMatchingTrackerMap;
    vector<sp<ConditionTracker>> newConditionTrackers;
    unordered_map<int64_t, int> newConditionTrackerMap;
    map<int64_t, uint64_t> newStateProtoHashes;
    vector<sp<MetricProducer>> newMetricProducers;
    unordered_map<int64_t, int> newMetricProducerMap;
    vector<sp<AnomalyTracker>> newAnomalyTrackers;
    unordered_map<int64_t, int> newAlertTrackerMap;
    vector<sp<AlarmTracker>> newPeriodicAlarmTrackers;
    mTagIdsToMatchersMap.clear();
    mConditionToMetricMap.clear();
    mTrackerToMetricMap.clear();
    mTrackerToConditionMap.clear();
    mActivationAtomTrackerToMetricMap.clear();
    mDeactivationAtomTrackerToMetricMap.clear();
    mMetricIndexesWithActivation.clear();
    mNoReportMetricIds.clear();

    if (config.scoped_state_atom().empty()) {
        mScopedStateManager = nullptr;
    } else if (mScopedStateManager == nullptr) {
        mScopedStateManager = sp<StateManager>::make(mAsyncTaskQueue);
    }

    mInvalidEntities = updateStatsdConfig(
            mConfigKey, config, mUidMap, mPullerManager, anomalyAlarmMonitor, periodicAlarmMonitor,
            globalStateManager, mScopedStateManager, timeBaseNs, currentTimeNs,
            mAllAtomMatchingTrackers, mAtomMatchingTrackerMap, mAllConditionTrackers,
            mConditionTrackerMap, mAllMetricProducers, mMetricProducerMap, mAllAnomalyTrackers,
            mAlertTrackerMap, mStateProtoHashes, this, mTagIdsToMatchersMap,
            newAtomMatchingTrackers, newAtomMatchingTrackerMap, newConditionTrackers,
            newConditionTrackerMap, newMetricProducers, newMetricProducerMap, newAnomalyTrackers,
            newAlertTrackerMap, newPeriodicAlarmTrackers, mConditionToMetricMap,
            mTrackerToMetricMap, mTrackerToConditionMap, mActivationAtomTrackerToMetricMap,
            mDeactivationAtomTrackerToMetricMap, mMetricIndexesWithActivation, newStateProtoHashes,
            mNoReportMetricIds, *mAsyncTaskQueue);

    mAllAtomMatchingTrackers = newAtomMatchingTrackers;
    mAtomMatchingTrackerMap = newAtomMatchingTrackerMap;
    mAllConditionTrackers = newConditionTrackers;
    mConditionTrackerMap = newConditionTrackerMap;
    mAllMetricProducers = newMetricProducers;
    mMetricProducerMap = newMetricProducerMap;
    mStateProtoHashes = newStateProtoHashes;
    mAllAnomalyTrackers = newAnomalyTrackers;
    mAlertTrackerMap = newAlertTrackerMap;
    mAllPeriodicAlarmTrackers = newPeriodicAlarmTrackers;

    mTtlNs = config.has_ttl_in_seconds() ? config.ttl_in_seconds() * NS_PER_SEC : -1;
    refreshTtl(currentTimeNs);

    mHashStringsInReport = config.hash_strings_in_metric_report();
    mVersionStringsInReport = config.version_strings_in_metric_report();
    mInstallerInReport = config.installer_in_metric_report();
    mShouldPersistHistory = config.persist_locally();
    mPackageCertificateHashSizeBytes = config.package_certificate_hash_size_bytes();
    mUseV2SoftMemoryCalculation = config.statsd_config_options().use_v2_soft_memory_limit();
    mOmitSystemUidsInUidMap = config.statsd_config_options().omit_system_uids_in_uidmap();
    mOmitUnusedUidsInUidMap = config.statsd_config_options().omit_unused_uids_in_uidmap();
    mAllowlistedUidMapPackages =
            set<string>(config.statsd_config_options().uidmap_package_allowlist().begin(),
                        config.statsd_config_options().uidmap_package_allowlist().end());

    // Store the sub-configs used.
    mAnnotations.clear();
    for (const auto& annotation : config.annotation()) {
        mAnnotations.emplace_back(annotation.field_int64(), annotation.field_int32());
    }

    mDefaultPullUids.clear();
    mPullAtomUids.clear();
    mPullAtomPackages.clear();
    createAllLogSourcesFromConfig(config);
    setMaxMetricsBytesFromConfig(config);
    setTriggerGetDataBytesFromConfig(config);

    verifyGuardrailsAndUpdateStatsdStats();
    initializeConfigActiveStatus();

    mLogEventCache.init(mAllAtomMatchingTrackers.size(), mAllConditionTrackers.size());

    return isConfigValid();
}

void MetricsManager::createAllLogSourcesFromConfig(const StatsdConfig& config) {
    if (config.allowed_log_source_size() > StatsdStats::kMaxLogSourceCount) {
        ALOGE("Too many log sources. This is likely to be an error in the config.");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_LOG_SOURCES);
    } else {
        mLogSourceHandler =
                sp<LogSourceHandler>::make(vector<string>(config.allowed_log_source().begin(),
                                                          config.allowed_log_source().end()),
                                           set<int32_t>(config.whitelisted_atom_ids().begin(),
                                                        config.whitelisted_atom_ids().end()),
                                           mUidMap);
    }

    // Init default allowed pull atom uids.
    int numPullPackages = 0;
    for (const string& pullSource : config.default_pull_packages()) {
        auto it = UidMap::sAidToUidMapping.find(pullSource);
        if (it != UidMap::sAidToUidMapping.end()) {
            numPullPackages++;
            mDefaultPullUids.insert(it->second);
        } else {
            ALOGE("Default pull atom packages must be in sAidToUidMapping");
            mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                    InvalidConfigReason(INVALID_CONFIG_REASON_DEFAULT_PULL_PACKAGES_NOT_IN_MAP);
        }
    }
    // Init per-atom pull atom packages.
    for (const PullAtomPackages& pullAtomPackages : config.pull_atom_packages()) {
        int32_t atomId = pullAtomPackages.atom_id();
        for (const string& pullPackage : pullAtomPackages.packages()) {
            numPullPackages++;
            auto it = UidMap::sAidToUidMapping.find(pullPackage);
            if (it != UidMap::sAidToUidMapping.end()) {
                mPullAtomUids[atomId].insert(it->second);
            } else {
                mPullAtomPackages[atomId].insert(pullPackage);
            }
        }
    }
    if (numPullPackages > StatsdStats::kMaxPullAtomPackages) {
        ALOGE("Too many sources in default_pull_packages and pull_atom_packages. This is likely to "
              "be an error in the config");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_SOURCES_IN_PULL_PACKAGES);
    } else {
        initPullAtomSources();
    }
}

void MetricsManager::setMaxMetricsBytesFromConfig(const StatsdConfig& config) {
    if (!config.has_max_metrics_memory_kb()) {
        mMaxMetricsBytes = StatsdStats::kDefaultMaxMetricsBytesPerConfig;
        return;
    }
    if (config.max_metrics_memory_kb() <= 0 ||
        static_cast<size_t>(config.max_metrics_memory_kb() * 1024) >
                StatsdStats::kHardMaxMetricsBytesPerConfig) {
        ALOGW("Memory limit must be between 0KB and 20MB. Setting to default value (2MB).");
        mMaxMetricsBytes = StatsdStats::kDefaultMaxMetricsBytesPerConfig;
    } else {
        mMaxMetricsBytes = config.max_metrics_memory_kb() * 1024;
    }
}

void MetricsManager::setTriggerGetDataBytesFromConfig(const StatsdConfig& config) {
    if (!config.has_soft_metrics_memory_kb()) {
        mTriggerGetDataBytes = StatsdStats::kDefaultBytesPerConfigTriggerGetData;
        return;
    }
    if (config.soft_metrics_memory_kb() <= 0 ||
        static_cast<size_t>(config.soft_metrics_memory_kb() * 1024) >
                StatsdStats::kHardMaxTriggerGetDataBytes) {
        ALOGW("Memory limit ust be between 0KB and 10MB. Setting to default value (192KB).");
        mTriggerGetDataBytes = StatsdStats::kDefaultBytesPerConfigTriggerGetData;
    } else {
        mTriggerGetDataBytes = config.soft_metrics_memory_kb() * 1024;
    }
}

void MetricsManager::verifyGuardrailsAndUpdateStatsdStats() {
    // Guardrail. Reject the config if it's too big.
    if (mAllMetricProducers.size() > StatsdStats::kMaxMetricCountPerConfig) {
        ALOGE("This config has too many metrics! Reject!");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_METRICS);
    }
    if (mAllConditionTrackers.size() > StatsdStats::kMaxConditionCountPerConfig) {
        ALOGE("This config has too many predicates! Reject!");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_CONDITIONS);
    }
    if (mAllAtomMatchingTrackers.size() > StatsdStats::kMaxMatcherCountPerConfig) {
        ALOGE("This config has too many matchers! Reject!");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_MATCHERS);
    }
    if (mAllAnomalyTrackers.size() > StatsdStats::kMaxAlertCountPerConfig) {
        ALOGE("This config has too many alerts! Reject!");
        mInvalidEntities[{mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG}] =
                InvalidConfigReason(INVALID_CONFIG_REASON_TOO_MANY_ALERTS);
    }
    // no matter whether this config is valid, log it in the stats.
    StatsdStats::getInstance().noteConfigReceived(
            mConfigKey, mAllMetricProducers.size(), mAllConditionTrackers.size(),
            mAllAtomMatchingTrackers.size(), mAllAnomalyTrackers.size(), mAnnotations,
            mInvalidEntities);
}

void MetricsManager::initializeConfigActiveStatus() {
    mIsAlwaysActive = (mMetricIndexesWithActivation.size() != mAllMetricProducers.size()) ||
                      (mAllMetricProducers.size() == 0);
    mIsActive = mIsAlwaysActive;
    for (int metric : mMetricIndexesWithActivation) {
        mIsActive |= mAllMetricProducers[metric]->isActive();
    }
    VLOG("mIsActive is initialized to %d", mIsActive);
}

void MetricsManager::initPullAtomSources() {
    std::lock_guard lock(mCombinedPullAtomUidsMutex);
    mCombinedPullAtomUids.clear();
    for (const auto& [atomId, uids] : mPullAtomUids) {
        mCombinedPullAtomUids[atomId].insert(uids.begin(), uids.end());
    }
    for (const auto& [atomId, packages] : mPullAtomPackages) {
        for (const string& pkg : packages) {
            set<int32_t> uids = mUidMap->getAppUid(pkg);
            mCombinedPullAtomUids[atomId].insert(uids.begin(), uids.end());
        }
    }
}

bool MetricsManager::isConfigValid() const {
    if (flags::partial_invalid_configs()) {
        if (mInvalidEntities.contains({mConfigKey.GetId(), INVALID_ENTITY_TYPE_CONFIG})) {
            return false;
        }
        return true;
    } else {
        return mInvalidEntities.empty();
    }
}

void MetricsManager::notifyAppUpgrade(const int64_t eventTimeNs, const string& apk, const int uid,
                                      const int64_t version) {
    // Inform all metric producers.
    wp<MetricsManager> weakSelf = this;
    for (size_t i = 0; i < mAllMetricProducers.size(); ++i) {
        PrepareAsyncParams params;
        params.params = SplitBucketParams{};
        params.elapsedTimestampNs = eventTimeNs;
        std::shared_ptr<AsyncToken> token = nullptr;
        if (flags::async_pulls()) {
            token = mAllMetricProducers[i]->prepareForAsyncEvent(params);
        }
        maybeExecuteAsync(
                *mAsyncTaskQueue, mAllMetricProducers[i]->shouldRunAsync(),
                [weakSelf, i, eventTimeNs, token = std::move(token)]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[i]->notifyAppUpgrade(eventTimeNs);
                    }
                },
                [params, weakSelf, i]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[i]->onPrepareForAsyncEventFailed(params);
                    }
                });
    }
    mLogSourceHandler->onAppChanged(apk);

    for (const auto& it : mPullAtomPackages) {
        if (it.second.find(apk) != it.second.end()) {
            initPullAtomSources();
            return;
        }
    }
}

void MetricsManager::notifyAppRemoved(const int64_t eventTimeNs, const string& apk, const int uid) {
    // Inform all metric producers.
    wp<MetricsManager> weakSelf = this;
    for (size_t i = 0; i < mAllMetricProducers.size(); ++i) {
        PrepareAsyncParams params;
        params.params = SplitBucketParams{};
        params.elapsedTimestampNs = eventTimeNs;
        std::shared_ptr<AsyncToken> token = nullptr;
        if (flags::async_pulls()) {
            token = mAllMetricProducers[i]->prepareForAsyncEvent(params);
        }
        maybeExecuteAsync(
                *mAsyncTaskQueue, mAllMetricProducers[i]->shouldRunAsync(),
                [weakSelf, i, eventTimeNs, token = std::move(token)]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[i]->notifyAppRemoved(eventTimeNs);
                    }
                },
                [params, weakSelf, i]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[i]->onPrepareForAsyncEventFailed(params);
                    }
                });
    }
    mLogSourceHandler->onAppChanged(apk);

    for (const auto& it : mPullAtomPackages) {
        if (it.second.find(apk) != it.second.end()) {
            initPullAtomSources();
            return;
        }
    }
}

void MetricsManager::onUidMapReceived(const int64_t eventTimeNs) {
    // Purposefully don't inform metric producers on a new snapshot
    // because we don't need to flush partial buckets.
    // This occurs if a new user is added/removed or statsd crashes.
    initPullAtomSources();

    mLogSourceHandler->onUidMapUpdated();
}

void MetricsManager::onStatsdInitCompleted(const int64_t eventTimeNs) {
    ATRACE_CALL();
    // Inform all metric producers.
    for (const auto& it : mAllMetricProducers) {
        it->onStatsdInitCompleted(eventTimeNs);
    }
}

void MetricsManager::init() {
    for (const auto& producer : mAllMetricProducers) {
        if (flags::async_pulls()) {
            prepareFirstBucketAsync(*mAsyncTaskQueue, producer);
        } else {
            producer->prepareFirstBucket();
        }
    }
}

vector<int32_t> MetricsManager::getPullAtomUids(int32_t atomId) {
    std::lock_guard lock(mCombinedPullAtomUidsMutex);
    vector<int32_t> uids;
    const auto& it = mCombinedPullAtomUids.find(atomId);
    if (it != mCombinedPullAtomUids.end()) {
        uids.insert(uids.end(), it->second.begin(), it->second.end());
    }
    uids.insert(uids.end(), mDefaultPullUids.begin(), mDefaultPullUids.end());
    return uids;
}

bool MetricsManager::useV2SoftMemoryCalculation() const {
    return mUseV2SoftMemoryCalculation;
}

void MetricsManager::dumpStates(int out, bool verbose) {
    dprintf(out, "ConfigKey %s, allowed source:", mConfigKey.ToString().c_str());
    mLogSourceHandler->dumpStates(out);
    dprintf(out, "\n");
    for (const auto& producer : mAllMetricProducers) {
        producer->dumpStates(out, verbose);
    }
}

void MetricsManager::dropData(const int64_t dropTimeNs) {
    for (const auto& producer : mAllMetricProducers) {
        producer->dropData(dropTimeNs);
    }
}

void MetricsManager::onDumpReport(const int64_t dumpTimeStampNs, const int64_t wallClockNs,
                                  const bool include_current_partial_bucket, const bool erase_data,
                                  const DumpLatency dumpLatency, std::set<string>* str_set,
                                  std::set<int32_t>& usedUids, ProtoOutputStream* protoOutput) {
    if (hasRestrictedMetricsDelegate()) {
        // TODO(b/268150038): report error to statsdstats
        VLOG("Unexpected call to onDumpReport in restricted metricsmanager.");
        return;
    }

    processQueueOverflowStats();

    VLOG("=========================Metric Reports Start==========================");
    // one StatsLogReport per MetricProduer
    for (const auto& producer : mAllMetricProducers) {
        if (mNoReportMetricIds.find(producer->getMetricId()) == mNoReportMetricIds.end()) {
            uint64_t token = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                FIELD_ID_METRICS);
            if (mHashStringsInReport) {
                producer->onDumpReport(dumpTimeStampNs, wallClockNs, include_current_partial_bucket,
                                       erase_data, dumpLatency, str_set, usedUids, protoOutput);
            } else {
                producer->onDumpReport(dumpTimeStampNs, wallClockNs, include_current_partial_bucket,
                                       erase_data, dumpLatency, nullptr, usedUids, protoOutput);
            }
            protoOutput->end(token);
        } else {
            producer->clearPastBuckets(dumpTimeStampNs);
        }
    }
    for (const auto& annotation : mAnnotations) {
        uint64_t token = protoOutput->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                            FIELD_ID_ANNOTATIONS);
        protoOutput->write(FIELD_TYPE_INT64 | FIELD_ID_ANNOTATIONS_INT64,
                           (long long)annotation.first);
        protoOutput->write(FIELD_TYPE_INT32 | FIELD_ID_ANNOTATIONS_INT32, annotation.second);
        protoOutput->end(token);
    }

    // Do not update the timestamps when data is not cleared to avoid timestamps from being
    // misaligned.
    if (erase_data) {
        mLastReportTimeNs = dumpTimeStampNs;
        mLastReportWallClockNs = wallClockNs;
    }
    VLOG("=========================Metric Reports End==========================");
}

bool MetricsManager::checkLogCredentials(const LogEvent& event) const {
    if (mLogSourceHandler->checkLogCredentials(event.GetUid(), event.GetTagId())) {
        return true;
    }
    if (event.isParsedHeaderOnly()) {
        return false;
    }
    // ONLY record rejection stats if the atom is ACTUALLY interesting to this config!!!
    const bool isMatcherAtom =
            mTagIdsToMatchersMap.find(event.GetTagId()) != mTagIdsToMatchersMap.end();
    const bool isStateAtom =
            mScopedStateManager != nullptr &&
            mScopedStateManager->getStateTrackerOrNull(event.GetTagId()) != nullptr;
    if (isMatcherAtom || isStateAtom) {
        StatsdStats::getInstance().noteAtomRejected(mConfigKey, event.GetTagId());
    }
    return false;
}

// Consume the stats log if it's interesting to this metric.
void MetricsManager::onLogEvent(const LogEvent& event) {
    const int tagId = event.GetTagId();

    optional<SocketLossInfo> lossInfo;
    if (tagId == util::STATS_SOCKET_LOSS_REPORTED) {
        // Hard coded logic to handle socket loss info to highlight metric corruption reason
        // STATS_SOCKET_LOSS_REPORTED might not be part of atoms allow list - but some of lost
        // atoms can be always allowed - that is the reason to evaluate SocketLossInfo content prior
        // the checkLogCredentials below
        lossInfo = toSocketLossInfo(event);
        if (lossInfo) {
            onLogEventLost(*lossInfo);
        }
        // next, atom is going to be propagated to be consumed by metrics if any
    }

    if (!checkLogCredentials(event)) {
        return;
    }

    if (mScopedStateManager != nullptr) {
        if (lossInfo) {
            mScopedStateManager->onLogEventLost(*lossInfo);
        } else {
            // ScopedStateManager must be updated before metric processing to ensure that metrics
            // have access to the most up-to-date state information.
            mScopedStateManager->onLogEvent(event);
        }
    }

    const int64_t eventTimeNs = event.GetElapsedTimestampNs();

    bool isActive = mIsAlwaysActive;

    // Set of metrics that are still active after flushing.
    unordered_set<int> activeMetricsIndices;

    // Update state of all metrics w/ activation conditions as of eventTimeNs.
    for (int metricIndex : mMetricIndexesWithActivation) {
        const sp<MetricProducer>& metric = mAllMetricProducers[metricIndex];
        PrepareAsyncParams params;
        params.params = FlushIfExpireParams{};
        params.elapsedTimestampNs = eventTimeNs;
        std::shared_ptr<AsyncToken> token = nullptr;
        if (flags::async_pulls()) {
            token = metric->prepareForAsyncEvent(params);
        }
        wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
        maybeExecuteAsync(
                *mAsyncTaskQueue, metric->shouldRunAsync(),
                [weakSelf, metricIndex, eventTimeNs, token = std::move(token)]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[metricIndex]->flushIfExpire(eventTimeNs);
                    }
                },
                [params, weakSelf, metricIndex]() {
                    if (auto self = weakSelf.promote()) {
                        self->mAllMetricProducers[metricIndex]->onPrepareForAsyncEventFailed(
                                params);
                    }
                });
        if (metric->isActive()) {
            // If this metric w/ activation condition is still active after
            // flushing, remember it.
            activeMetricsIndices.insert(metricIndex);
        }
    }

    mIsActive = isActive || !activeMetricsIndices.empty();

    const auto matchersIt = mTagIdsToMatchersMap.find(tagId);

    if (matchersIt == mTagIdsToMatchersMap.end()) {
        // Not interesting...
        return;
    }

    if (event.isParsedHeaderOnly()) {
        // This should not happen if metric config is defined for certain atom id
        const int64_t firstMatcherId =
                mAllAtomMatchingTrackers[*matchersIt->second.begin()]->getId();
        ALOGW("Atom %d is mistakenly skipped - there is a matcher %lld for it (ts %lld)", tagId,
              (long long)firstMatcherId, (long long)event.GetElapsedTimestampNs());
        StatsdStats::getInstance().noteIllegalState(COUNTER_TYPE_ERROR_ATOM_FILTER_SKIPPED);
        return;
    }

    mLogEventCache.reset();

    for (const auto& matcherIndex : matchersIt->second) {
        mAllAtomMatchingTrackers[matcherIndex]->onLogEvent(
                event, matcherIndex, mAllAtomMatchingTrackers, mLogEventCache.matcherCache,
                mLogEventCache.matcherTransformations);
    }

    // Determine which metric activations received a cancellation and cancel them.
    for (const auto& it : mDeactivationAtomTrackerToMetricMap) {
        if (mLogEventCache.matcherCache[it.first] == MatchingState::kMatched) {
            for (int metricIndex : it.second) {
                const sp<MetricProducer>& metric = mAllMetricProducers[metricIndex];
                PrepareAsyncParams params;
                params.params = CancelEventActivationParams{.deactivationTrackerIndex = it.first};
                params.elapsedTimestampNs = eventTimeNs;
                std::shared_ptr<AsyncToken> token = nullptr;
                if (flags::async_pulls()) {
                    token = metric->prepareForAsyncEvent(params);
                }
                wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
                maybeExecuteAsync(
                        *mAsyncTaskQueue, metric->shouldRunAsync(),
                        [weakSelf, metricIndex, eventTimeNs,
                         deactivationTrackerIndex = it.first]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]->cancelEventActivation(
                                        deactivationTrackerIndex, eventTimeNs);
                            }
                        },
                        [params, weakSelf, metricIndex]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]
                                        ->onPrepareForAsyncEventFailed(params);
                            }
                        });
                if (!mAllMetricProducers[metricIndex]->isActive()) {
                    activeMetricsIndices.erase(metricIndex);
                }
            }
        }
    }

    isActive |= !activeMetricsIndices.empty();

    // Determine which metric activations should be turned on and turn them on
    for (const auto& it : mActivationAtomTrackerToMetricMap) {
        if (mLogEventCache.matcherCache[it.first] == MatchingState::kMatched) {
            for (int metricIndex : it.second) {
                const sp<MetricProducer>& metric = mAllMetricProducers[metricIndex];
                PrepareAsyncParams params;
                params.params = ActivateParams{.isActive = !metric->isActive(),
                                               .activationTrackerIndex = it.first};
                params.elapsedTimestampNs = eventTimeNs;
                std::shared_ptr<AsyncToken> token = nullptr;
                if (flags::async_pulls()) {
                    token = metric->prepareForAsyncEvent(params);
                }
                wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
                maybeExecuteAsync(
                        *mAsyncTaskQueue, metric->shouldRunAsync(),
                        [weakSelf, metricIndex, activationTrackerIndex = it.first, eventTimeNs,
                         token = std::move(token)]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]->activate(
                                        activationTrackerIndex, eventTimeNs);
                            }
                        },
                        [params, weakSelf, metricIndex]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]
                                        ->onPrepareForAsyncEventFailed(params);
                            }
                        });
                isActive |= metric->isActive();
            }
        }
    }

    mIsActive = isActive;

    for (const auto& [matcherIndex, conditionList] : mTrackerToConditionMap) {
        if (mLogEventCache.matcherCache[matcherIndex] == MatchingState::kMatched) {
            for (const int conditionIndex : conditionList) {
                mLogEventCache.conditionToBeEvaluated[conditionIndex] = true;
                mLogEventCache.conditionToTransformedLogEvents[conditionIndex] =
                        mLogEventCache.matcherTransformations[matcherIndex];
            }
        }
    }

    for (size_t i = 0; i < mAllConditionTrackers.size(); i++) {
        if (!mLogEventCache.conditionToBeEvaluated[i]) {
            continue;
        }
        sp<ConditionTracker>& condition = mAllConditionTrackers[i];
        const LogEvent& conditionEvent =
                mLogEventCache.conditionToTransformedLogEvents[i] == nullptr
                        ? event
                        : *mLogEventCache.conditionToTransformedLogEvents[i];
        condition->evaluateCondition(conditionEvent, mLogEventCache.matcherCache,
                                     mAllConditionTrackers, mLogEventCache.conditionCache,
                                     mLogEventCache.changedCache);
    }

    for (size_t i = 0; i < mAllConditionTrackers.size(); i++) {
        if (!mLogEventCache.changedCache[i]) {
            continue;
        }
        auto it = mConditionToMetricMap.find(i);
        if (it == mConditionToMetricMap.end()) {
            continue;
        }
        auto& metricList = it->second;
        for (auto metricIndex : metricList) {
            // Metric cares about non sliced condition, and it's changed.
            // Push the new condition to it directly.
            wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
            auto condition = mLogEventCache.conditionCache[i];
            if (!mAllMetricProducers[metricIndex]->isConditionSliced()) {
                PrepareAsyncParams params;
                params.params =
                        ConditionChangedParams{.isConditionMet = static_cast<bool>(condition)};
                params.elapsedTimestampNs = eventTimeNs;
                std::shared_ptr<AsyncToken> token = nullptr;
                if (flags::async_pulls()) {
                    token = mAllMetricProducers[metricIndex]->prepareForAsyncEvent(params);
                }
                maybeExecuteAsync(
                        *mAsyncTaskQueue, mAllMetricProducers[metricIndex]->shouldRunAsync(),
                        [weakSelf, metricIndex, condition, eventTimeNs,
                         token = std::move(token)]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]->onConditionChanged(
                                        condition, eventTimeNs);
                            }
                        },
                        [params, weakSelf, metricIndex]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]
                                        ->onPrepareForAsyncEventFailed(params);
                            }
                        });
            } else {
                // Metric cares about sliced conditions, and it may have changed. Send
                // notification, and the metric can query the sliced conditions that are
                // interesting to it.
                if (flags::async_pulls()) {
                    PrepareAsyncParams params;
                    params.params = SlicedConditionChangedParams{
                            .overallCondition = static_cast<bool>(condition)};
                    params.elapsedTimestampNs = eventTimeNs;
                    std::shared_ptr<AsyncToken> token = nullptr;
                    if (flags::async_pulls()) {
                        token = mAllMetricProducers[metricIndex]->prepareForAsyncEvent(params);
                    }
                    maybeExecuteAsync(
                            *mAsyncTaskQueue, mAllMetricProducers[metricIndex]->shouldRunAsync(),
                            [weakSelf, metricIndex, condition, eventTimeNs,
                             token = std::move(token)]() {
                                if (auto self = weakSelf.promote()) {
                                    self->mAllMetricProducers[metricIndex]
                                            ->onSlicedConditionMayChange(condition, eventTimeNs);
                                }
                            },
                            [params, weakSelf, metricIndex]() {
                                if (auto self = weakSelf.promote()) {
                                    self->mAllMetricProducers[metricIndex]
                                            ->onPrepareForAsyncEventFailed(params);
                                }
                            });
                } else {
                    mAllMetricProducers[metricIndex]->onSlicedConditionMayChange(
                            mLogEventCache.conditionCache[i], eventTimeNs);
                }
            }
        }
    }
    // For matched AtomMatchers, tell relevant metrics that a matched event has come.
    for (size_t i = 0; i < mAllAtomMatchingTrackers.size(); i++) {
        if (mLogEventCache.matcherCache[i] == MatchingState::kMatched) {
            StatsdStats::getInstance().noteMatcherMatched(mConfigKey,
                                                          mAllAtomMatchingTrackers[i]->getId());
            auto it = mTrackerToMetricMap.find(i);
            if (it == mTrackerToMetricMap.end()) {
                continue;
            }
            auto& metricList = it->second;
            const LogEvent& metricEvent = mLogEventCache.matcherTransformations[i] == nullptr
                                                  ? event
                                                  : *mLogEventCache.matcherTransformations[i];
            wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
            for (const int metricIndex : metricList) {
                if (flags::async_pulls() && mAllMetricProducers[metricIndex]->shouldRunAsync()) {
                    PrepareAsyncParams params;
                    params.params = OnLogEventParams{.atomId = event.GetTagId()};
                    params.elapsedTimestampNs = eventTimeNs;
                    std::shared_ptr<AsyncToken> token = nullptr;
                    if (flags::async_pulls()) {
                        token = mAllMetricProducers[metricIndex]->prepareForAsyncEvent(params);
                    }
                    maybeExecuteAsync(
                            *mAsyncTaskQueue, mAllMetricProducers[metricIndex]->shouldRunAsync(),
                            [weakSelf, metricIndex, i, metricEvent, token = std::move(token)]() {
                                if (auto self = weakSelf.promote()) {
                                    self->mAllMetricProducers[metricIndex]->onMatchedLogEvent(
                                            i, metricEvent);
                                }
                            },
                            [params, weakSelf, metricIndex]() {
                                if (auto self = weakSelf.promote()) {
                                    self->mAllMetricProducers[metricIndex]
                                            ->onPrepareForAsyncEventFailed(params);
                                }
                            });
                } else {
                    // pushed metrics are never scheduled pulls
                    mAllMetricProducers[metricIndex]->onMatchedLogEvent(i, metricEvent);
                }
            }
        }
    }
}

void MetricsManager::onLogEventLost(const SocketLossInfo& socketLossInfo) {
    // socketLossInfo stores atomId per UID - to eliminate duplicates using set
    set<int32_t> uniqueLostAtomIds(socketLossInfo.atomIds.begin(), socketLossInfo.atomIds.end());

    // pass lost atom id to all relevant metrics
    for (const auto lostAtomId : uniqueLostAtomIds) {
        /**
         * Socket loss atom:
         *  - comes from a specific uid (originUid)
         *  - specifies the uid in the atom payload (socketLossInfo.uid)
         *  - provides a list of atom ids that are lost
         *
         * For atom id that is lost (lostAtomId below):
         * - if that atom id is allowed from any uid, then always count this atom as lost
         * - else, if the originUid (from ucred) (socketLossInfo.uid below and is the same for all
         *   uniqueLostAtomIds) is in the allowed log sources - count this atom as lost
         */

        if (!mLogSourceHandler->checkLogCredentials(socketLossInfo.uid, lostAtomId)) {
            continue;
        }

        notifyMetricsAboutLostAtom(lostAtomId, DATA_CORRUPTED_SOCKET_LOSS);
    }
}

int MetricsManager::notifyMetricsAboutLostAtom(int32_t lostAtomId, DataCorruptedReason reason) {
    const auto matchersIt = mTagIdsToMatchersMap.find(lostAtomId);
    if (matchersIt == mTagIdsToMatchersMap.end()) {
        // atom is lost - but no metrics in config reference it
        return 0;
    }
    int numberOfNotifiedMetrics = 0;

    const auto& matchersIndexesListForLostAtom = matchersIt->second;
    for (const auto matcherIndex : matchersIndexesListForLostAtom) {
        // look through any metric which depends on matcher
        auto metricMapIt = mTrackerToMetricMap.find(matcherIndex);
        if (metricMapIt != mTrackerToMetricMap.end()) {
            const auto& metricsList = metricMapIt->second;
            for (const int metricIndex : metricsList) {
                mAllMetricProducers[metricIndex]->onMatchedLogEventLost(
                        lostAtomId, reason, MetricProducer::LostAtomType::kWhat);
                numberOfNotifiedMetrics++;
            }
        }

        // look through any condition tracker which depends on matcher
        const auto conditionMapIt = mTrackerToConditionMap.find(matcherIndex);
        if (conditionMapIt != mTrackerToConditionMap.end()) {
            const auto& conditionTrackersList = conditionMapIt->second;
            for (const int conditionTrackerIndex : conditionTrackersList) {
                metricMapIt = mConditionToMetricMap.find(conditionTrackerIndex);
                if (metricMapIt != mConditionToMetricMap.end()) {
                    const auto& metricsList = metricMapIt->second;
                    for (const int metricIndex : metricsList) {
                        mAllMetricProducers[metricIndex]->onMatchedLogEventLost(
                                lostAtomId, reason, MetricProducer::LostAtomType::kCondition);
                        numberOfNotifiedMetrics++;
                    }
                }
            }
        }
    }
    return numberOfNotifiedMetrics;
}

void MetricsManager::onAnomalyAlarmFired(
        const int64_t timestampNs,
        unordered_set<sp<const InternalAlarm>, SpHash<InternalAlarm>>& alarmSet) {
    for (const auto& itr : mAllAnomalyTrackers) {
        itr->informAlarmsFired(timestampNs, alarmSet);
    }
}

void MetricsManager::onPeriodicAlarmFired(
        const int64_t timestampNs,
        unordered_set<sp<const InternalAlarm>, SpHash<InternalAlarm>>& alarmSet) {
    for (const auto& itr : mAllPeriodicAlarmTrackers) {
        itr->informAlarmsFired(timestampNs, alarmSet);
    }
}

MetricsManager::ByteSizeInfo MetricsManager::getByteSizeInfo() {
    ByteSizeInfo info;

    for (const auto& metricProducer : mAllMetricProducers) {
        size_t metricSize = metricProducer->byteSize();
        info.totalBytes += metricSize;
        if (metricSize > info.maxMetricBytes) {
            info.maxMetricBytes = metricSize;
            info.maxMetricId = metricProducer->getMetricId();
        }
    }
    return info;
}

void MetricsManager::loadActiveConfig(const ActiveConfig& config, int64_t currentTimeNs) {
    if (config.metric_size() == 0) {
        ALOGW("No active metric for config %s", mConfigKey.ToString().c_str());
        return;
    }

    for (int i = 0; i < config.metric_size(); i++) {
        const auto& activeMetric = config.metric(i);
        for (int metricIndex : mMetricIndexesWithActivation) {
            const auto& metric = mAllMetricProducers[metricIndex];
            if (metric->getMetricId() == activeMetric.id()) {
                VLOG("Setting active metric: %lld", (long long)metric->getMetricId());
                PrepareAsyncParams params;
                params.params = LoadActiveMetricParams{.activeMetric = activeMetric};
                params.elapsedTimestampNs = currentTimeNs;
                std::shared_ptr<AsyncToken> token = nullptr;
                if (flags::async_pulls()) {
                    token = metric->prepareForAsyncEvent(params);
                }
                wp<MetricsManager> weakSelf = wp<MetricsManager>::fromExisting(this);
                maybeExecuteAsync(
                        *mAsyncTaskQueue, metric->shouldRunAsync(),
                        [weakSelf, metricIndex, activeMetric, currentTimeNs,
                         token = std::move(token)]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]->loadActiveMetric(
                                        activeMetric, currentTimeNs);
                            }
                        },
                        [params, weakSelf, metricIndex]() {
                            if (auto self = weakSelf.promote()) {
                                self->mAllMetricProducers[metricIndex]
                                        ->onPrepareForAsyncEventFailed(params);
                            }
                        });
                if (!mIsActive && metric->isActive()) {
                    StatsdStats::getInstance().noteActiveStatusChanged(mConfigKey,
                                                                       /*activate=*/true);
                }
                mIsActive |= metric->isActive();
            }
        }
    }
}

void MetricsManager::writeActiveConfigToProtoOutputStream(int64_t currentTimeNs,
                                                          const DumpReportReason reason,
                                                          ProtoOutputStream* proto) {
    proto->write(FIELD_TYPE_INT64 | FIELD_ID_ACTIVE_CONFIG_ID, (long long)mConfigKey.GetId());
    proto->write(FIELD_TYPE_INT32 | FIELD_ID_ACTIVE_CONFIG_UID, mConfigKey.GetUid());
    for (int metricIndex : mMetricIndexesWithActivation) {
        const auto& metric = mAllMetricProducers[metricIndex];
        const uint64_t metricToken = proto->start(FIELD_TYPE_MESSAGE | FIELD_COUNT_REPEATED |
                                                  FIELD_ID_ACTIVE_CONFIG_METRIC);
        metric->writeActiveMetricToProtoOutputStream(currentTimeNs, reason, proto);
        proto->end(metricToken);
    }
}

bool MetricsManager::writeMetadataToProto(int64_t currentWallClockTimeNs,
                                          int64_t systemElapsedTimeNs,
                                          metadata::StatsMetadata* statsMetadata) {
    bool metadataWritten = false;
    metadata::ConfigKey* configKey = statsMetadata->mutable_config_key();
    configKey->set_config_id(mConfigKey.GetId());
    configKey->set_uid(mConfigKey.GetUid());
    for (const auto& anomalyTracker : mAllAnomalyTrackers) {
        metadata::AlertMetadata* alertMetadata = statsMetadata->add_alert_metadata();
        bool alertWritten = anomalyTracker->writeAlertMetadataToProto(
                currentWallClockTimeNs, systemElapsedTimeNs, alertMetadata);
        if (!alertWritten) {
            statsMetadata->mutable_alert_metadata()->RemoveLast();
        }
        metadataWritten |= alertWritten;
    }

    for (const auto& metricProducer : mAllMetricProducers) {
        metadata::MetricMetadata* metricMetadata = statsMetadata->add_metric_metadata();
        bool metricWritten = metricProducer->writeMetricMetadataToProto(metricMetadata);
        if (!metricWritten) {
            statsMetadata->mutable_metric_metadata()->RemoveLast();
        }
        metadataWritten |= metricWritten;
    }
    return metadataWritten;
}

void MetricsManager::loadMetadata(const metadata::StatsMetadata& metadata,
                                  int64_t currentWallClockTimeNs, int64_t systemElapsedTimeNs) {
    for (const metadata::AlertMetadata& alertMetadata : metadata.alert_metadata()) {
        int64_t alertId = alertMetadata.alert_id();
        const auto& it = mAlertTrackerMap.find(alertId);
        if (it == mAlertTrackerMap.end()) {
            ALOGE("No anomalyTracker found for alertId %lld", (long long)alertId);
            continue;
        }
        mAllAnomalyTrackers[it->second]->loadAlertMetadata(alertMetadata, currentWallClockTimeNs,
                                                           systemElapsedTimeNs);
    }
    for (const metadata::MetricMetadata& metricMetadata : metadata.metric_metadata()) {
        int64_t metricId = metricMetadata.metric_id();
        const auto& it = mMetricProducerMap.find(metricId);
        if (it == mMetricProducerMap.end()) {
            ALOGE("No metricProducer found for metricId %lld", (long long)metricId);
            continue;
        }
        mAllMetricProducers[it->second]->loadMetricMetadataFromProto(metricMetadata);
    }
}

void MetricsManager::enforceRestrictedDataTtls(const int64_t wallClockNs) {
    if (!hasRestrictedMetricsDelegate()) {
        return;
    }
    auto op = EnforceRestrictedDataTtlOperation::create(mConfigKey, wallClockNs);
    if (op == nullptr) {
        ALOGE("Failed to open sqlite db");
        return;
    }
    for (const auto& producer : mAllMetricProducers) {
        producer->accept(*op.get());
    }
}

bool MetricsManager::validateRestrictedMetricsDelegate(const int32_t callingUid) {
    if (!hasRestrictedMetricsDelegate()) {
        return false;
    }

    set<int32_t> possibleUids = mUidMap->getAppUid(mRestrictedMetricsDelegatePackageName.value());

    return possibleUids.find(callingUid) != possibleUids.end();
}

void MetricsManager::flushRestrictedData() {
    if (!hasRestrictedMetricsDelegate()) {
        return;
    }
    int64_t flushStartNs = getElapsedRealtimeNs();
    FlushRestrictedDataOperation op;
    for (const auto& producer : mAllMetricProducers) {
        producer->accept(op);
    }
    StatsdStats::getInstance().noteRestrictedConfigFlushLatency(
            mConfigKey, getElapsedRealtimeNs() - flushStartNs);
}

vector<int64_t> MetricsManager::getAllMetricIds() const {
    vector<int64_t> metricIds;
    metricIds.reserve(mMetricProducerMap.size());
    for (const auto& [metricId, _] : mMetricProducerMap) {
        metricIds.push_back(metricId);
    }
    return metricIds;
}

void MetricsManager::addAllAtomIds(AtomsInUseChangeListener::AtomIdSet& allIds) const {
    for (const auto& [atomId, _] : mTagIdsToMatchersMap) {
        allIds.insert(atomId);
    }
    if (mScopedStateManager != nullptr) {
        mScopedStateManager->addAllAtomIds(allIds);
    }
}

void MetricsManager::processQueueOverflowStats() {
    auto queueOverflowStats = StatsdStats::getInstance().getQueueOverflowAtomsStats();
    assert((queueOverflowStats.size() < mQueueOverflowAtomsStats.size()) &&
           "StatsdStats reset unexpected");

    for (const auto [atomId, count] : queueOverflowStats) {
        // are there new atoms dropped due to queue overflow since previous request
        auto droppedAtomStatsIt = mQueueOverflowAtomsStats.find(atomId);
        if (droppedAtomStatsIt != mQueueOverflowAtomsStats.end() &&
            droppedAtomStatsIt->second == count) {
            // no new dropped atoms detected for the atomId
            continue;
        }

        notifyMetricsAboutLostAtom(atomId, DATA_CORRUPTED_EVENT_QUEUE_OVERFLOW);
    }
    mQueueOverflowAtomsStats = std::move(queueOverflowStats);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
