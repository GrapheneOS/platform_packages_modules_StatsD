// Copyright (C) 2020 The Android Open Source Project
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

#include "src/external/StatsPullerManager.h"

#include <aidl/android/os/BnStatsCompanionService.h>
#include <aidl/android/os/IPullAtomResultReceiver.h>
#include <aidl/android/util/StatsEventParcel.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <thread>

#include "src/async/AsyncTaskQueue.h"
#include "stats_event.h"
#include "tests/statsd_test_util.h"

using aidl::android::os::BnStatsCompanionService;
using aidl::android::util::StatsEventParcel;
using ::ndk::ScopedAStatus;
using ::ndk::SharedRefBase;
using std::make_shared;
using std::shared_ptr;
using std::vector;
using ::testing::InSequence;
using ::testing::Invoke;
using ::testing::Sequence;

namespace android {
namespace os {
namespace statsd {

class MockStatsCompanionService : public BnStatsCompanionService {
public:
    MockStatsCompanionService() {
        ON_CALL(*this, statsdReady).WillByDefault(Invoke([]() { return ScopedAStatus::ok(); }));
        ON_CALL(*this, setAnomalyAlarm).WillByDefault(Invoke([](int64_t) {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, cancelAnomalyAlarm).WillByDefault(Invoke([]() {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, setPullingAlarm).WillByDefault(Invoke([](int64_t) {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, cancelPullingAlarm).WillByDefault(Invoke([]() {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, setAlarmForSubscriberTriggering).WillByDefault(Invoke([](int64_t) {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, cancelAlarmForSubscriberTriggering).WillByDefault(Invoke([]() {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, acquirePullWakeLock).WillByDefault(Invoke([]() {
            return ScopedAStatus::ok();
        }));
        ON_CALL(*this, releasePullWakeLock).WillByDefault(Invoke([]() {
            return ScopedAStatus::ok();
        }));
    }

    MOCK_METHOD(ScopedAStatus, statsdReady, (), (override));
    MOCK_METHOD(ScopedAStatus, setAnomalyAlarm, (int64_t timestampMs), (override));
    MOCK_METHOD(ScopedAStatus, cancelAnomalyAlarm, (), (override));
    MOCK_METHOD(ScopedAStatus, setPullingAlarm, (int64_t nextPullTimeMs), (override));
    MOCK_METHOD(ScopedAStatus, cancelPullingAlarm, (), (override));
    MOCK_METHOD(ScopedAStatus, setAlarmForSubscriberTriggering, (int64_t timestampMs), (override));
    MOCK_METHOD(ScopedAStatus, cancelAlarmForSubscriberTriggering, (), (override));
    MOCK_METHOD(ScopedAStatus, checkPermission,
                (const std::string& permission, int32_t pid, int32_t uid, bool* _aidl_return),
                (override));
    MOCK_METHOD(ScopedAStatus, acquirePullWakeLock, (), (override));
    MOCK_METHOD(ScopedAStatus, releasePullWakeLock, (), (override));
};

namespace {

int pullTagId1 = 10101;
int pullTagId2 = 10102;
int pullTagIdWithoutUid = 99999;
int uid1 = 9999;
int uid2 = 8888;
int unRegisteredUid1 = 7777;
int unRegisteredUid2 = 7778;
ConfigKey configKey(50, 12345);
ConfigKey badConfigKey(60, 54321);
int unregisteredUid = 98765;
int64_t coolDownNs = NS_PER_SEC;
int64_t timeoutNs = NS_PER_SEC / 2;
std::atomic_int pullReceiverCounter;

AStatsEvent* createSimpleEvent(int32_t atomId, int32_t value) {
    AStatsEvent* event = AStatsEvent_obtain();
    AStatsEvent_setAtomId(event, atomId);
    AStatsEvent_writeInt32(event, value);
    AStatsEvent_build(event);
    return event;
}

class FakePullAtomCallback : public BnPullAtomCallback {
public:
    FakePullAtomCallback(int32_t uid, int32_t pullDurationNs = 0)
        : mUid(uid), mDurationNs(pullDurationNs) {};
    Status onPullAtom(int atomTag,
                      const shared_ptr<IPullAtomResultReceiver>& resultReceiver) override {
        onPullAtomCalled(atomTag);

        vector<StatsEventParcel> parcels;
        AStatsEvent* event = createSimpleEvent(atomTag, mUid);
        size_t size;
        uint8_t* buffer = AStatsEvent_getBuffer(event, &size);

        StatsEventParcel p;
        // vector.assign() creates a copy, but this is inevitable unless
        // stats_event.h/c uses a vector as opposed to a buffer.
        p.buffer.assign(buffer, buffer + size);
        parcels.push_back(std::move(p));
        AStatsEvent_release(event);

        if (mDurationNs > 0) {
            std::this_thread::sleep_for(std::chrono::nanoseconds(mDurationNs));
        }

        resultReceiver->pullFinished(atomTag, /*success*/ true, parcels);
        return Status::ok();
    }
    int32_t mUid;
    int32_t mDurationNs;

    virtual void onPullAtomCalled(int atomTag) const {};
};

class FakePullUidProvider : public PullUidProvider {
public:
    vector<int32_t> getPullAtomUids(int atomId) override {
        if (atomId == pullTagId1) {
            return {uid2, uid1};
        } else if (atomId == pullTagId2) {
            return {uid2};
        }
        return {};
    }
};

class FakeAllowAllAtomsUidProvider : public PullUidProvider {
public:
    vector<int32_t> getPullAtomUids(int atomId) override {
        return {uid1, uid2};
    }
};
class MockPullAtomCallback : public FakePullAtomCallback {
public:
    MockPullAtomCallback(int32_t uid, int32_t pullDurationNs = 0)
        : FakePullAtomCallback(uid, pullDurationNs) {
    }

    MOCK_METHOD(void, onPullAtomCalled, (int), (const override));
};

class MockPullDataReceiver : public PullDataReceiver {
public:
    virtual ~MockPullDataReceiver() = default;

    MOCK_METHOD(void, onDataPulled,
                (const std::vector<std::shared_ptr<LogEvent>>&, PullResult, int64_t), (override));

    MOCK_METHOD(std::shared_ptr<AsyncToken>, prepareForAsyncEvent, (const PrepareAsyncParams&),
                (override));

    MOCK_METHOD(void, onPrepareForAsyncEventFailed, (const PrepareAsyncParams&), (const, override));

    bool shouldRunAsync() const override {
        return true;
    }

    bool isPullNeeded() const override {
        return true;
    };

    void incrementAsyncCount() override {
    }
    void decrementAsyncCount(int64_t timestampNs, bool snapshotted) override {
    }
};

sp<StatsPullerManager> createPullerManagerAndRegister(int32_t pullDurationMs = 0) {
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);
    shared_ptr<FakePullAtomCallback> cb1 =
            SharedRefBase::make<FakePullAtomCallback>(uid1, pullDurationMs);
    pullerManager->RegisterPullAtomCallback(uid1, pullTagId1, coolDownNs, timeoutNs, {}, cb1);
    shared_ptr<FakePullAtomCallback> cb2 =
            SharedRefBase::make<FakePullAtomCallback>(uid2, pullDurationMs);
    shared_ptr<FakePullAtomCallback> cb3 =
            SharedRefBase::make<FakePullAtomCallback>(uid2, pullDurationMs);
    pullerManager->RegisterPullAtomCallback(uid2, pullTagId1, coolDownNs, timeoutNs, {}, cb2);
    pullerManager->RegisterPullAtomCallback(uid1, pullTagId2, coolDownNs, timeoutNs, {}, cb1);
    pullerManager->RegisterPullAtomCallback(unRegisteredUid1, pullTagIdWithoutUid, coolDownNs,
                                            timeoutNs, {}, cb3);
    pullerManager->RegisterPullAtomCallback(unRegisteredUid2, pullTagIdWithoutUid, coolDownNs,
                                            timeoutNs, {}, cb3);
    return pullerManager;
}
}  // anonymous namespace

TEST(StatsPullerManagerTest, TestPullInvalidUid) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();

    vector<shared_ptr<LogEvent>> data;
    EXPECT_FALSE(pullerManager->Pull(pullTagId1, {unregisteredUid}, /*timestamp =*/1, &data));
}

TEST(StatsPullerManagerTest, TestPullChoosesCorrectUid) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();

    vector<shared_ptr<LogEvent>> data;
    EXPECT_TRUE(pullerManager->Pull(pullTagId1, {uid1}, /*timestamp =*/1, &data));
    ASSERT_EQ(data.size(), 1);
    EXPECT_EQ(data[0]->GetTagId(), pullTagId1);
    ASSERT_EQ(data[0]->getValues().size(), 1);
    EXPECT_EQ(data[0]->getValues()[0].mValue.get<int32_t>(), uid1);
}

TEST(StatsPullerManagerTest, TestPullInvalidConfigKey) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);

    vector<shared_ptr<LogEvent>> data;
    EXPECT_FALSE(pullerManager->Pull(pullTagId1, badConfigKey, /*timestamp =*/1, &data));
}

TEST(StatsPullerManagerTest, TestPullConfigKeyGood) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);

    vector<shared_ptr<LogEvent>> data;
    EXPECT_TRUE(pullerManager->Pull(pullTagId1, configKey, /*timestamp =*/1, &data));
    EXPECT_EQ(data[0]->GetTagId(), pullTagId1);
    ASSERT_EQ(data[0]->getValues().size(), 1);
    EXPECT_EQ(data[0]->getValues()[0].mValue.get<int32_t>(), uid2);
}

TEST(StatsPullerManagerTest, TestPullConfigKeyNoPullerWithUid) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);

    vector<shared_ptr<LogEvent>> data;
    EXPECT_FALSE(pullerManager->Pull(pullTagId2, configKey, /*timestamp =*/1, &data));
}

TEST(StatsPullerManagerTest, TestSameAtomIsPulledInABatch) {
    // define 2 puller callbacks with small duration each to guaranty that
    // call sequence callback A + callback B will invalidate pull cache
    // for callback A if PullerManager does not group receivers by tagId

    const int64_t pullDurationNs = (int)(timeoutNs * 0.9);
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);
    auto cb1 = SharedRefBase::make<StrictMock<MockPullAtomCallback>>(uid1, pullDurationNs);
    pullerManager->RegisterPullAtomCallback(uid1, pullTagId1, coolDownNs, timeoutNs, {}, cb1);
    auto cb2 = SharedRefBase::make<StrictMock<MockPullAtomCallback>>(uid2, pullDurationNs);
    pullerManager->RegisterPullAtomCallback(uid2, pullTagId2, coolDownNs, timeoutNs, {}, cb2);

    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);

    const int64_t bucketBoundary = NS_PER_SEC * 60 * 60 * 1;  // 1 hour

    // create 10 receivers to simulate 10 distinct metrics for pulled atoms
    // add 10 metric where 5 depends on atom A and 5 on atom B
    vector<sp<MockPullDataReceiver>> receivers;
    receivers.reserve(10);
    for (int i = 0; i < 10; i++) {
        auto receiver = new StrictMock<MockPullDataReceiver>();
        EXPECT_CALL(*receiver, onDataPulled(_, _, _)).Times(1);
        receivers.push_back(receiver);

        const int32_t atomTag = i % 2 == 0 ? pullTagId1 : pullTagId2;
        pullerManager->RegisterReceiver(atomTag, configKey, receiver, bucketBoundary,
                                        bucketBoundary);
    }

    // check that only 2 pulls will be done and remaining 8 pulls from cache
    EXPECT_CALL(*cb1, onPullAtomCalled(pullTagId1)).Times(1);
    EXPECT_CALL(*cb2, onPullAtomCalled(pullTagId2)).Times(1);

    // validate that created 2 receivers groups just for 2 atoms with 5 receivers in each
    ASSERT_EQ(pullerManager->mReceivers.size(), 2);
    ASSERT_EQ(pullerManager->mReceivers.begin()->second.size(), 5);
    ASSERT_EQ(pullerManager->mReceivers.rbegin()->second.size(), 5);

    // simulate pulls
    pullerManager->OnAlarmFired(bucketBoundary + 1);

    // to allow async pullers to complete + some extra time
    std::this_thread::sleep_for(std::chrono::nanoseconds(pullDurationNs * 3));
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredMultipleReceivers) {
    pullReceiverCounter.store(0);
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_SUCCESS, _))
            .WillRepeatedly(Invoke([]() { pullReceiverCounter++; }));
    for (int i = 0; i < 250; i++) {
        ConfigKey newConfigKey(uid1, i);
        pullerManager->RegisterReceiver(pullTagId1, newConfigKey, receiver,
                                        /*nextPullTimeNs =*/0,
                                        /*intervalNs =*/(250 - i) * 60 * NS_PER_SEC);
        pullerManager->RegisterPullUidProvider(newConfigKey, uidProvider);
    }

    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(pullReceiverCounter.load(), 250);

    pullerManager->OnAlarmFired(60 * NS_PER_SEC + 100);
    EXPECT_EQ(pullReceiverCounter.load(), 251);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredMultiplePulls) {
    pullReceiverCounter.store(0);
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakeAllowAllAtomsUidProvider> uidProvider = new FakeAllowAllAtomsUidProvider();
    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_SUCCESS, _))
            .WillRepeatedly(Invoke([]() { pullReceiverCounter++; }));
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);
    for (int i = 0; i < 250; i++) {
        pullerManager->RegisterReceiver(pullTagId1 + i, configKey, receiver,
                                        /*nextPullTimeNs =*/0,
                                        /*intervalNs =*/1000);
        shared_ptr<FakePullAtomCallback> fakeCallback =
                SharedRefBase::make<FakePullAtomCallback>(uid1, /*pullDurationMs= */ 0);
        pullerManager->RegisterPullAtomCallback(uid1, pullTagId1 + i, coolDownNs, timeoutNs, {},
                                                fakeCallback);
    }

    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(pullReceiverCounter.load(), 250);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredNoPullerForUidNotesPullerNotFound) {
    StatsdStats::getInstance().reset();

    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_FAIL, _)).Times(1);
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);
    pullerManager->RegisterReceiver(pullTagIdWithoutUid, configKey, receiver, /*nextPullTimeNs =*/0,
                                    /*intervalNs =*/60 * NS_PER_SEC);

    pullerManager->OnAlarmFired(100);
    // Assert that mNextPullTime is correctly set. The #onDataPulled mock is only invoked once.
    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagIdWithoutUid].pullerNotFound, 1);
    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagIdWithoutUid].pullFailed, 0);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredNoUidProviderUpdatesNextPullTime) {
    StatsdStats::getInstance().reset();

    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_FAIL, _)).Times(1);
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    pullerManager->RegisterReceiver(pullTagId1, configKey, receiver, /*nextPullTimeNs =*/0,
                                    /*intervalNs =*/60 * NS_PER_SEC);

    pullerManager->OnAlarmFired(100);
    // Assert that mNextPullTime is correctly set. The #onDataPulled mock is only invoked once.
    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagId1].pullUidProviderNotFound, 1);
    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagId1].pullerNotFound, 0);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredMultipleUidsSelectsFirstUid) {
    pullReceiverCounter.store(0);
    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_SUCCESS, _))
            .WillRepeatedly(Invoke([]() { pullReceiverCounter++; }));
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);
    shared_ptr<MockPullAtomCallback> cb1 =
            SharedRefBase::make<MockPullAtomCallback>(uid1, /*=pullDurationMs=*/0);
    shared_ptr<MockPullAtomCallback> cb2 =
            SharedRefBase::make<MockPullAtomCallback>(uid2, /*=pullDurationMs=*/0);
    EXPECT_CALL(*cb1, onPullAtomCalled(pullTagId1)).Times(0);
    // We expect cb2 to be invoked because uid2 is provided before uid1 in the PullUidProvider.
    EXPECT_CALL(*cb2, onPullAtomCalled(pullTagId1)).Times(1);
    pullerManager->RegisterPullAtomCallback(uid1, pullTagId1, coolDownNs, timeoutNs, {}, cb1);
    pullerManager->RegisterPullAtomCallback(uid2, pullTagId1, coolDownNs, timeoutNs, {}, cb2);
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);
    pullerManager->RegisterReceiver(pullTagId1, configKey, receiver, /*nextPullTimeNs =*/0,
                                    /*intervalNs =*/1000);

    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(pullReceiverCounter.load(), 1);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredUidsNotRegisteredInPullAtomCallback) {
    StatsdStats::getInstance().reset();
    sp<MockPullDataReceiver> receiver = new StrictMock<MockPullDataReceiver>();
    EXPECT_CALL(*receiver, onDataPulled(_, PullResult::PULL_RESULT_FAIL, _)).Times(1);
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);
    shared_ptr<MockPullAtomCallback> cb1 =
            SharedRefBase::make<MockPullAtomCallback>(unRegisteredUid1, /*=pullDurationMs=*/0);
    EXPECT_CALL(*cb1, onPullAtomCalled(pullTagId1)).Times(0);
    pullerManager->RegisterPullAtomCallback(unRegisteredUid1, pullTagId1, coolDownNs, timeoutNs, {},
                                            cb1);
    sp<FakePullUidProvider> uidProvider = new FakePullUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);
    pullerManager->RegisterReceiver(pullTagId1, configKey, receiver, /*nextPullTimeNs =*/0,
                                    /*intervalNs =*/1000);

    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagId1].pullerNotFound, 1);
    EXPECT_EQ(StatsdStats::getInstance().mPulledAtomStats[pullTagId1].pullFailed, 0);
}

TEST(StatsPullerManagerTest, TestOnAlarmFiredNoPulls) {
    StatsdStats::getInstance().reset();

    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);

    pullerManager->OnAlarmFired(100);

    EXPECT_EQ(StatsdStats::getInstance().mPullerAlarmStats.alarm_without_pulls_count, 1);
}

TEST(StatsPullerManagerTest, TestPlatformPullAtomExists) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(10000));
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(99999));
}

TEST(StatsPullerManagerTest, TestVendorPullAtomExists) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(150000));
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(159999));
}

TEST(StatsPullerManagerTest, TestGenericVendorPullAtomExists) {
    sp<StatsPullerManager> pullerManager = createPullerManagerAndRegister();
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(350000));
    EXPECT_TRUE(pullerManager->PullerForMatcherExists(399999));
}

TEST(StatsPullerManagerTest, TestTriggerPullAlarmAcquiresAndReleasesWakelock) {
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    std::atomic_bool stopThread(false);
    std::thread queueThread = startAsyncQueueThread(*asyncTaskQueue, stopThread);

    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);

    shared_ptr<MockStatsCompanionService> scs = SharedRefBase::make<MockStatsCompanionService>();

    Sequence s;
    EXPECT_CALL(*scs, acquirePullWakeLock()).InSequence(s).WillOnce(Invoke([]() {
        return ScopedAStatus::ok();
    }));
    EXPECT_CALL(*scs, releasePullWakeLock()).InSequence(s).WillOnce(Invoke([]() {
        return ScopedAStatus::ok();
    }));

    pullerManager->SetStatsCompanionService(scs);
    pullerManager->triggerPullAlarm(100);
    waitAndStopAsyncQueueThread(*asyncTaskQueue, stopThread, queueThread);
}

TEST(StatsPullerManagerTest, TestTriggerPullAlarmNullStatsCompanionService) {
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    std::atomic_bool stopThread(false);
    std::thread queueThread = startAsyncQueueThread(*asyncTaskQueue, stopThread);

    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);

    pullerManager->SetStatsCompanionService(nullptr);
    pullerManager->triggerPullAlarm(100);
    waitAndStopAsyncQueueThread(*asyncTaskQueue, stopThread, queueThread);
}

TEST(StatsPullerManagerTest, TestClearPullerCacheIfNecessaryAsync) {
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    sp<StatsPullerManager> pullerManager = sp<StatsPullerManager>::make(asyncTaskQueue);
    auto cb1 = SharedRefBase::make<StrictMock<MockPullAtomCallback>>(uid1, /*pullDurationNs=*/0);
    pullerManager->RegisterPullAtomCallback(uid1, pullTagId1, coolDownNs, timeoutNs, {}, cb1);

    sp<FakeAllowAllAtomsUidProvider> uidProvider = new FakeAllowAllAtomsUidProvider();
    pullerManager->RegisterPullUidProvider(configKey, uidProvider);

    vector<shared_ptr<LogEvent>> data;
    EXPECT_CALL(*cb1, onPullAtomCalled(pullTagId1)).Times(1);
    EXPECT_TRUE(pullerManager->Pull(pullTagId1, configKey, /*timestamp=*/1000, &data));

    // Clear cache asynchronously with a timestamp beyond coolDownNs
    pullerManager->clearPullerCacheIfNecessaryAsync(getElapsedRealtimeNs() + coolDownNs + 1);

    // Retrieve task from queue and execute it
    std::unique_ptr<AsyncTask> task = asyncTaskQueue->waitPop();
    ASSERT_NE(task, nullptr);
    task->runTask();

    // Pull again at a different timestamp: should trigger onPullAtomCalled again
    // since cache was cleared.
    EXPECT_CALL(*cb1, onPullAtomCalled(pullTagId1)).Times(1);
    data.clear();
    EXPECT_TRUE(pullerManager->Pull(pullTagId1, configKey, /*timestamp=*/2000, &data));
}

}  // namespace statsd
}  // namespace os
}  // namespace android
