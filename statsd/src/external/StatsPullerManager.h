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

#pragma once

#include <aidl/android/os/IPullAtomCallback.h>
#include <aidl/android/os/IStatsCompanionService.h>
#include <utils/RefBase.h>

#include <functional>
#include <list>
#include <vector>

#include "PullDataReceiver.h"
#include "PullUidProvider.h"
#include "StatsPuller.h"
#include "ThreadSafeQueue.h"
#include "async/AsyncTaskQueue.h"
#include "guardrail/StatsdStats.h"
#include "logd/LogEvent.h"
#include "packages/UidMap.h"

using aidl::android::os::IPullAtomCallback;
using aidl::android::os::IStatsCompanionService;

namespace android {
namespace os {
namespace statsd {

typedef struct PullerKey {
    // The uid of the process that registers this puller.
    int uid = -1;
    // The atom that this puller is for.
    int atomTag;

    bool operator<(const PullerKey& that) const {
        if (uid < that.uid) {
            return true;
        }
        if (uid > that.uid) {
            return false;
        }
        return atomTag < that.atomTag;
    };

    bool operator==(const PullerKey& that) const {
        return uid == that.uid && atomTag == that.atomTag;
    };

} PullerKey;

class StatsPullerManager : public virtual RefBase {
public:
    StatsPullerManager(const sp<AsyncTaskQueue>& queue);

    virtual ~StatsPullerManager() {
    }

    // A struct containing an atom id and a Config Key
    typedef struct ReceiverKey {
        const int atomTag;
        const ConfigKey configKey;

        inline bool operator<(const ReceiverKey& that) const {
            return atomTag == that.atomTag ? configKey < that.configKey : atomTag < that.atomTag;
        }
    } ReceiverKey;

    typedef struct {
        int64_t nextPullTimeNs;
        int64_t intervalNs;
        wp<PullDataReceiver> receiver;
    } ReceiverInfo;

    typedef struct {
        PullerKey key;
        sp<StatsPuller> puller;
        std::vector<ReceiverInfo*> receivers;
    } PullerParams;

    typedef struct {
        PullErrorCode pullErrorCode;
        PullerKey pullerKey;
        std::vector<ReceiverInfo*> receiverInfo;
        std::vector<std::shared_ptr<LogEvent>> data;
    } PulledInfo;

    struct ReceiverNotification {
        sp<PullDataReceiver> receiver;
        std::vector<std::shared_ptr<LogEvent>> data;
        PullResult result;
        int64_t timestampNs;
    };

    // Values smaller than this may require to update the alarm.
    static constexpr int64_t NO_ALARM_UPDATE = INT64_MAX;

    // Registers a receiver for tagId. It will be pulled on the nextPullTimeNs
    // and then every intervalNs thereafter.
    virtual void RegisterReceiver(int tagId, const ConfigKey& configKey,
                                  const wp<PullDataReceiver>& receiver, int64_t nextPullTimeNs,
                                  int64_t intervalNs);

    // Stop listening on a tagId.
    virtual void UnRegisterReceiver(int tagId, const ConfigKey& configKey,
                                    const wp<PullDataReceiver>& receiver);

    // Registers a pull uid provider for the config key. When pulling atoms, it will be used to
    // determine which uids to pull from.
    virtual void RegisterPullUidProvider(const ConfigKey& configKey,
                                         const wp<PullUidProvider>& provider);

    // Unregister a pull uid provider.
    virtual void UnregisterPullUidProvider(const ConfigKey& configKey,
                                           const wp<PullUidProvider>& provider);

    using Clock = std::function<int64_t()>;

    void setClock(Clock clock);

    // Verify if we know how to pull for this matcher
    bool PullerForMatcherExists(int tagId) const;

    void triggerPullAlarm(int64_t elapsedTimeNs = 0);

    int64_t SetPullTimeCallback(std::function<void(int64_t)> callback);

    // Pulls the most recent data.
    // The data may be served from cache if consecutive pulls come within
    // mCoolDownNs.
    // Returns true if the pull was successful.
    // Returns false when
    //   1) the pull fails
    //   2) pull takes longer than mPullTimeoutNs (intrinsic to puller)
    //   3) Either a PullUidProvider was not registered for the config, or the there was no puller
    //      registered for any of the uids for this atom.
    // If the metric wants to make any change to the data, like timestamps, they
    // should make a copy as this data may be shared with multiple metrics.
    virtual bool Pull(int tagId, const ConfigKey& configKey, int64_t eventTimeNs,
                      std::vector<std::shared_ptr<LogEvent>>* data);

    // Same as above, but directly specify the allowed uids to pull from.
    virtual bool Pull(int tagId, const std::vector<int32_t>& uids, int64_t eventTimeNs,
                      std::vector<std::shared_ptr<LogEvent>>* data);

    // Clear pull data cache immediately.
    int ForceClearPullerCache();

    // Clear pull data cache if it is beyond respective cool down time.
    int ClearPullerCacheIfNecessary(int64_t timestampNs);

    void clearPullerCacheIfNecessaryAsync(int64_t timestampNs);

    void SetStatsCompanionService(
            const std::shared_ptr<IStatsCompanionService>& statsCompanionService);

    void RegisterPullAtomCallback(const int uid, const int32_t atomTag, int64_t coolDownNs,
                                  const int64_t timeoutNs,
                                  const std::vector<int32_t>& additiveFields,
                                  const std::shared_ptr<IPullAtomCallback>& callback);

    // For testing only. Ignores kMinCooldownNs and kMaxTimeoutNs for tests.
    void RegisterPullAtomCallbackForTest(const int uid, const int32_t atomTag, int64_t coolDownNs,
                                         const int64_t timeoutNs,
                                         const std::vector<int32_t>& additiveFields,
                                         const std::shared_ptr<IPullAtomCallback>& callback);

    void UnregisterPullAtomCallback(const int uid, const int32_t atomTag);

    std::map<const PullerKey, sp<StatsPuller>> mAllPullAtomInfo;

private:
    const static int64_t kMinCoolDownNs = NS_PER_SEC;
    const static int64_t kMaxTimeoutNs = 10 * NS_PER_SEC;
    std::shared_ptr<IStatsCompanionService> mStatsCompanionService = nullptr;

    // mapping from Receiver Key to receivers
    std::map<ReceiverKey, std::list<ReceiverInfo>> mReceivers;

    // mapping from Config Key to the PullUidProvider for that config
    std::map<ConfigKey, wp<PullUidProvider>> mPullUidProviders;

    bool PullLocked(int tagId, const ConfigKey& configKey, int64_t eventTimeNs,
                    std::vector<std::shared_ptr<LogEvent>>* data);

    bool PullLocked(int tagId, const std::vector<int32_t>& uids, int64_t eventTimeNs,
                    std::vector<std::shared_ptr<LogEvent>>* data);

    bool getPullerUidsLocked(const int tagId, const ConfigKey& configKey,
                             std::vector<int32_t>& uids);

    void initPullerQueue(ThreadSafeQueue<PullerParams>& pullerQueue,
                         std::queue<PulledInfo>& pulledData, int64_t elapsedTimeNs,
                         int64_t& minNextPullTimeNs,
                         std::vector<ReceiverNotification>& notifications);

    void RegisterPullAtomCallbackLocked(const int uid, const int32_t atomTag, int64_t coolDownNs,
                                        const int64_t timeoutNs,
                                        const std::vector<int32_t>& additiveFields,
                                        const std::shared_ptr<IPullAtomCallback>& callback);

    // locks for data receiver and StatsCompanionService changes
    std::mutex mLock;

    void OnAlarmFired(int64_t elapsedTimeNs);

    void updateAlarmLocked();

    void triggerPullAlarmAsync(
            int64_t elapsedTimeNs,
            std::shared_ptr<aidl::android::os::IStatsCompanionService> statsCompanionService);

    int64_t mNextPullTimeNs;

    sp<AsyncTaskQueue> mAsyncTaskQueue;

    std::function<void(int64_t)> mPullTimeCallback;

    Clock mClock;

    FRIEND_TEST(GaugeMetricE2ePulledTest, TestFirstNSamplesPulledNoTrigger);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestFirstNSamplesPulledNoTriggerWithActivation);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestRandomSamplePulledEvents);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestRandomSamplePulledEvent_LateAlarm);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestRandomSamplePulledEventsWithActivation);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestRandomSamplePulledEventsNoCondition);
    FRIEND_TEST(GaugeMetricE2ePulledTest, TestSliceByStates);
    FRIEND_TEST(ValueMetricE2eTest, TestPulledEvents);
    FRIEND_TEST(ValueMetricE2eTest, TestPulledEvents_Async);
    FRIEND_TEST(ValueMetricE2eTest, TestPulledEvents_LateAlarm);
    FRIEND_TEST(ValueMetricE2eTest, TestPulledEvents_WithActivation);

    FRIEND_TEST(StatsLogProcessorTest, TestPullUidProviderSetOnConfigUpdate);
    FRIEND_TEST(StatsLogProcessorTest, TestLogEventTriggeredPulledAlarm);

    FRIEND_TEST(ConfigUpdateE2eTest, TestGaugeMetric);
    FRIEND_TEST(ConfigUpdateE2eTest, TestValueMetric);

    FRIEND_TEST(StatsPullerManagerTest, TestSameAtomIsPulledInABatch);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredMultipleReceivers);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredMultiplePulls);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredNoPullerForUidNotesPullerNotFound);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredNoUidProviderUpdatesNextPullTime);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredMultipleUidsSelectsFirstUid);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredUidsNotRegisteredInPullAtomCallback);
    FRIEND_TEST(StatsPullerManagerTest, TestOnAlarmFiredNoPulls);
};

}  // namespace statsd
}  // namespace os
}  // namespace android
