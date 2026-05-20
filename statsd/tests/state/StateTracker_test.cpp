/*
 * Copyright (C) 2019, The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "state/StateTracker.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <private/android_filesystem_config.h>

#include "src/async/AsyncTaskQueue.h"
#include "state/StateListener.h"
#include "state/StateManager.h"
#include "state/StateTracker.h"
#include "stats_event.h"
#include "tests/statsd_test_util.h"

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

using namespace testing;
using std::unordered_map;
using std::vector;

namespace {
const int32_t timestampNs = 1000;

// START: build event functions.
// Incorrect event - missing fields
std::unique_ptr<LogEvent> buildIncorrectOverlayEvent(int uid, const std::string& packageName,
                                                     int state) {
    AStatsEvent* statsEvent = AStatsEvent_obtain();
    AStatsEvent_setAtomId(statsEvent, util::OVERLAY_STATE_CHANGED);
    AStatsEvent_overwriteTimestamp(statsEvent, 1000);

    AStatsEvent_writeInt32(statsEvent, uid);
    AStatsEvent_writeString(statsEvent, packageName.c_str());
    // Missing field 3 - using_alert_window.
    AStatsEvent_writeInt32(statsEvent, state);

    std::unique_ptr<LogEvent> logEvent = std::make_unique<LogEvent>(/*uid=*/0, /*pid=*/0);
    parseStatsEventToLogEvent(statsEvent, logEvent.get());
    return logEvent;
}

// Incorrect event - exclusive state has wrong type
std::unique_ptr<LogEvent> buildOverlayEventBadStateType(int uid, const std::string& packageName) {
    AStatsEvent* statsEvent = AStatsEvent_obtain();
    AStatsEvent_setAtomId(statsEvent, util::OVERLAY_STATE_CHANGED);
    AStatsEvent_overwriteTimestamp(statsEvent, 1000);

    AStatsEvent_writeInt32(statsEvent, uid);
    AStatsEvent_writeString(statsEvent, packageName.c_str());
    AStatsEvent_writeInt32(statsEvent, true);       // using_alert_window
    AStatsEvent_writeString(statsEvent, "string");  // exclusive state: string instead of int

    std::unique_ptr<LogEvent> logEvent = std::make_unique<LogEvent>(/*uid=*/0, /*pid=*/0);
    parseStatsEventToLogEvent(statsEvent, logEvent.get());
    return logEvent;
}
// END: build event functions.

StateMetadata buildMetadata(int32_t atomId, const vector<int>& stateFields,
                            const vector<int>& primaryFields) {
    std::vector<Matcher> tempMatchers;
    translateFieldMatcher(CreateDimensions(atomId, stateFields), &tempMatchers);
    StateMetadata metadata{.stateField = tempMatchers[0]};
    translateFieldMatcher(CreateDimensions(atomId, primaryFields), &metadata.primaryFields);
    return metadata;
}

}  // namespace

TEST(StateListenerTest, TestStateListenerWeakPointer) {
    sp<TestStateListener> listener = new TestStateListener();
    wp<TestStateListener> wListener = listener;
    listener = nullptr;  // let go of listener
    EXPECT_TRUE(wListener.promote() == nullptr);
}

/**
 * Test registering listeners to StateTrackers
 *
 * - StateManager will create a new StateTracker if it doesn't already exist
 * and then register the listener to the StateTracker.
 * - If a listener is already registered to a StateTracker, it is not added again.
 * - StateTrackers are only created for atoms that are state atoms.
 */
TEST(StateTrackerTest, TestRegisterListener) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<TestStateListener> listener2 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);

    // Register listener to non-existing StateTracker
    EXPECT_EQ(0, mgr.getStateTrackersCount());
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Register listener to existing StateTracker
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener2);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(2, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Register already registered listener to existing StateTracker
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener2);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(2, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Register listener to non-state atom
    mgr.addStateTracker(util::BATTERY_LEVEL_CHANGED)->registerListener(listener2);
    EXPECT_EQ(2, mgr.getStateTrackersCount());
}

/**
 * Test unregistering listeners from StateTrackers
 *
 * - StateManager will unregister listeners from a StateTracker only if the
 * StateTracker exists and the listener is registered to the StateTracker.
 * - Once all listeners are removed from a StateTracker, the StateTracker
 * is also removed.
 */
TEST(StateTrackerTest, TestUnregisterListener) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<TestStateListener> listener2 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);

    // Unregister listener from non-existing StateTracker
    EXPECT_EQ(0, mgr.getStateTrackersCount());
    EXPECT_EQ(nullptr, mgr.getStateTrackerOrNull(util::SCREEN_STATE_CHANGED));
    EXPECT_EQ(-1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Unregister non-registered listener from existing StateTracker
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));
    mgr.getStateTrackerOrNull(util::SCREEN_STATE_CHANGED)->unregisterListener(listener2);
    mgr.trimStateTrackers();
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Unregister second-to-last listener from StateTracker
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener2);
    mgr.getStateTrackerOrNull(util::SCREEN_STATE_CHANGED)->unregisterListener(listener1);
    mgr.trimStateTrackers();
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));

    // Unregister last listener from StateTracker
    mgr.getStateTrackerOrNull(util::SCREEN_STATE_CHANGED)->unregisterListener(listener2);
    mgr.trimStateTrackers();
    EXPECT_EQ(0, mgr.getStateTrackersCount());
    EXPECT_EQ(-1, mgr.getListenersCount(util::SCREEN_STATE_CHANGED));
}

/**
 * Test a binary state atom with nested counting.
 *
 * To go from an "ON" state to an "OFF" state with nested counting, we must see
 * an equal number of "OFF" events as "ON" events.
 * For example, ACQUIRE, ACQUIRE, RELEASE will still be in the ACQUIRE state.
 * ACQUIRE, ACQUIRE, RELEASE, RELEASE will be in the RELEASE state.
 */
TEST(StateTrackerTest, TestStateChangeNested) {
    sp<TestStateListener> listener = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::WAKELOCK_STATE_CHANGED)->registerListener(listener);

    std::vector<int> attributionUids1 = {1000};
    std::vector<string> attributionTags1 = {"tag"};

    std::unique_ptr<LogEvent> event1 = CreateAcquireWakelockEvent(timestampNs, attributionUids1,
                                                                  attributionTags1, "wakelockName");
    mgr.onLogEvent(*event1);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(1000, listener->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(1, listener->updates[0].mState);
    listener->updates.clear();

    std::unique_ptr<LogEvent> event2 = CreateAcquireWakelockEvent(
            timestampNs + 1000, attributionUids1, attributionTags1, "wakelockName");
    mgr.onLogEvent(*event2);
    ASSERT_EQ(0, listener->updates.size());

    std::unique_ptr<LogEvent> event3 = CreateReleaseWakelockEvent(
            timestampNs + 2000, attributionUids1, attributionTags1, "wakelockName");
    mgr.onLogEvent(*event3);
    ASSERT_EQ(0, listener->updates.size());

    std::unique_ptr<LogEvent> event4 = CreateReleaseWakelockEvent(
            timestampNs + 3000, attributionUids1, attributionTags1, "wakelockName");
    mgr.onLogEvent(*event4);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(1000, listener->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(0, listener->updates[0].mState);
}

/**
 * Test a state atom with a reset state.
 *
 * If the reset state value is seen, every state in the map is set to the default
 * state and every listener is notified.
 */
TEST(StateTrackerTest, TestStateChangeReset) {
    sp<TestStateListener> listener = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::BLE_SCAN_STATE_CHANGED)->registerListener(listener);

    std::vector<int> attributionUids1 = {1000};
    std::vector<string> attributionTags1 = {"tag1"};
    std::vector<int> attributionUids2 = {2000};

    std::unique_ptr<LogEvent> event1 =
            CreateBleScanStateChangedEvent(timestampNs, attributionUids1, attributionTags1,
                                           BleScanStateChanged::ON, false, false, false);
    mgr.onLogEvent(*event1);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(1000, listener->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(BleScanStateChanged::ON, listener->updates[0].mState);
    FieldValue stateFieldValue =
            mgr.getStateValue(util::BLE_SCAN_STATE_CHANGED, listener->updates[0].mKey);
    EXPECT_EQ(BleScanStateChanged::ON, stateFieldValue.mValue.get<int32_t>());
    listener->updates.clear();

    std::unique_ptr<LogEvent> event2 =
            CreateBleScanStateChangedEvent(timestampNs + 1000, attributionUids2, attributionTags1,
                                           BleScanStateChanged::ON, false, false, false);
    mgr.onLogEvent(*event2);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(2000, listener->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(BleScanStateChanged::ON, listener->updates[0].mState);
    stateFieldValue = mgr.getStateValue(util::BLE_SCAN_STATE_CHANGED, listener->updates[0].mKey);
    EXPECT_EQ(BleScanStateChanged::ON, stateFieldValue.mValue.get<int32_t>());
    listener->updates.clear();

    std::unique_ptr<LogEvent> event3 =
            CreateBleScanStateChangedEvent(timestampNs + 2000, attributionUids2, attributionTags1,
                                           BleScanStateChanged::RESET, false, false, false);
    mgr.onLogEvent(*event3);
    ASSERT_EQ(2, listener->updates.size());
    for (const TestStateListener::Update& update : listener->updates) {
        EXPECT_EQ(BleScanStateChanged::OFF, update.mState);

        stateFieldValue = mgr.getStateValue(util::BLE_SCAN_STATE_CHANGED, update.mKey);
        EXPECT_EQ(BleScanStateChanged::OFF, stateFieldValue.mValue.get<int32_t>());
    }
}

/**
 * Test StateManager's onLogEvent and StateListener's onStateChanged correctly
 * updates listener for states without primary keys.
 */
TEST(StateTrackerTest, TestStateChangeNoPrimaryFields) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);

    // log event
    std::unique_ptr<LogEvent> event = CreateScreenStateChangedEvent(
            timestampNs, android::view::DisplayStateEnum::DISPLAY_STATE_ON);
    mgr.onLogEvent(*event);

    // check listener was updated
    ASSERT_EQ(1, listener1->updates.size());
    EXPECT_EQ(DEFAULT_DIMENSION_KEY, listener1->updates[0].mKey);
    EXPECT_EQ(2, listener1->updates[0].mState);

    // check StateTracker was updated by querying for state
    HashableDimensionKey queryKey = DEFAULT_DIMENSION_KEY;
    EXPECT_EQ(android::view::DisplayStateEnum::DISPLAY_STATE_ON,
              getStateInt(mgr, util::SCREEN_STATE_CHANGED, queryKey));
}

/**
 * Test StateManager's onLogEvent and StateListener's onStateChanged correctly
 * updates listener for states with one primary key.
 */
TEST(StateTrackerTest, TestStateChangeOnePrimaryField) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::UID_PROCESS_STATE_CHANGED)->registerListener(listener1);
    // log event
    std::unique_ptr<LogEvent> event = CreateUidProcessStateChangedEvent(
            timestampNs, 1000 /*uid*/, android::app::ProcessStateEnum::PROCESS_STATE_TOP);
    mgr.onLogEvent(*event);

    // check listener was updated
    ASSERT_EQ(1, listener1->updates.size());
    EXPECT_EQ(1000, listener1->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(1002, listener1->updates[0].mState);

    // check StateTracker was updated by querying for state
    HashableDimensionKey queryKey;
    getUidProcessKey(1000 /* uid */, &queryKey);
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_TOP,
              getStateInt(mgr, util::UID_PROCESS_STATE_CHANGED, queryKey));
}

TEST(StateTrackerTest, TestStateChangePrimaryFieldAttrChain) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::WAKELOCK_STATE_CHANGED)->registerListener(listener1);

    // Log event.
    std::vector<int> attributionUids = {1001};
    std::vector<string> attributionTags = {"tag1"};

    std::unique_ptr<LogEvent> event = CreateAcquireWakelockEvent(timestampNs, attributionUids,
                                                                 attributionTags, "wakelockName");
    mgr.onLogEvent(*event);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
    EXPECT_EQ(1, mgr.getListenersCount(util::WAKELOCK_STATE_CHANGED));

    // Check listener was updated.
    ASSERT_EQ(1, listener1->updates.size());
    ASSERT_EQ(3, listener1->updates[0].mKey.getValues().size());
    EXPECT_EQ(1001, listener1->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(1, listener1->updates[0].mKey.getValues()[1].mValue.get<int32_t>());
    EXPECT_EQ("wakelockName", listener1->updates[0].mKey.getValues()[2].mValue.get<string>());
    EXPECT_EQ(WakelockStateChanged::ACQUIRE, listener1->updates[0].mState);

    // Check StateTracker was updated by querying for state.
    HashableDimensionKey queryKey;
    getPartialWakelockKey(1001 /* uid */, "wakelockName", &queryKey);
    EXPECT_EQ(WakelockStateChanged::ACQUIRE,
              getStateInt(mgr, util::WAKELOCK_STATE_CHANGED, queryKey));

    // No state stored for this query key.
    HashableDimensionKey queryKey2;
    getPartialWakelockKey(1002 /* uid */, "tag1", &queryKey2);
    EXPECT_EQ(kStateUnknown, getStateInt(mgr, util::WAKELOCK_STATE_CHANGED, queryKey2));

    // Partial query fails.
    HashableDimensionKey queryKey3;
    getPartialWakelockKey(1001 /* uid */, &queryKey3);
    EXPECT_EQ(kStateUnknown, getStateInt(mgr, util::WAKELOCK_STATE_CHANGED, queryKey3));
}

/**
 * Test StateManager's onLogEvent and StateListener's onStateChanged correctly
 * updates listener for states with multiple primary keys.
 */
TEST(StateTrackerTest, TestStateChangeMultiplePrimaryFields) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::OVERLAY_STATE_CHANGED)->registerListener(listener1);

    // log event
    std::unique_ptr<LogEvent> event = CreateOverlayStateChangedEvent(
            timestampNs, 1000 /* uid */, "package1", true /*using_alert_window*/,
            OverlayStateChanged::ENTERED);
    mgr.onLogEvent(*event);

    // check listener was updated
    ASSERT_EQ(1, listener1->updates.size());
    EXPECT_EQ(1000, listener1->updates[0].mKey.getValues()[0].mValue.get<int32_t>());
    EXPECT_EQ(OverlayStateChanged::ENTERED, listener1->updates[0].mState);

    // check StateTracker was updated by querying for state
    HashableDimensionKey queryKey;
    getOverlayKey(1000 /* uid */, "package1", &queryKey);
    EXPECT_EQ(OverlayStateChanged::ENTERED,
              getStateInt(mgr, util::OVERLAY_STATE_CHANGED, queryKey));
}

TEST(StateTrackerTest, TestStateQuery) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<TestStateListener> listener2 = new TestStateListener();
    sp<TestStateListener> listener3 = new TestStateListener();
    sp<TestStateListener> listener4 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);
    mgr.addStateTracker(util::UID_PROCESS_STATE_CHANGED)->registerListener(listener2);
    mgr.addStateTracker(util::OVERLAY_STATE_CHANGED)->registerListener(listener3);
    mgr.addStateTracker(util::WAKELOCK_STATE_CHANGED)->registerListener(listener4);

    std::unique_ptr<LogEvent> event1 = CreateUidProcessStateChangedEvent(
            timestampNs, 1000 /*uid*/,
            android::app::ProcessStateEnum::PROCESS_STATE_TOP);  //  state value: 1002
    std::unique_ptr<LogEvent> event2 = CreateUidProcessStateChangedEvent(
            timestampNs + 1000, 1001 /*uid*/,
            android::app::ProcessStateEnum::PROCESS_STATE_FOREGROUND_SERVICE);  //  state value:
                                                                                //  1003
    std::unique_ptr<LogEvent> event3 = CreateUidProcessStateChangedEvent(
            timestampNs + 2000, 1002 /*uid*/,
            android::app::ProcessStateEnum::PROCESS_STATE_PERSISTENT);  //  state value: 1000
    std::unique_ptr<LogEvent> event4 = CreateUidProcessStateChangedEvent(
            timestampNs + 3000, 1001 /*uid*/,
            android::app::ProcessStateEnum::PROCESS_STATE_TOP);  //  state value: 1002
    std::unique_ptr<LogEvent> event5 = CreateScreenStateChangedEvent(
            timestampNs + 4000, android::view::DisplayStateEnum::DISPLAY_STATE_ON);
    std::unique_ptr<LogEvent> event6 = CreateOverlayStateChangedEvent(
            timestampNs + 5000, 1000 /*uid*/, "package1", true /*using_alert_window*/,
            OverlayStateChanged::ENTERED);
    std::unique_ptr<LogEvent> event7 = CreateOverlayStateChangedEvent(
            timestampNs + 6000, 1000 /*uid*/, "package2", true /*using_alert_window*/,
            OverlayStateChanged::EXITED);

    std::vector<int> attributionUids = {1005};
    std::vector<string> attributionTags = {"tag"};

    std::unique_ptr<LogEvent> event8 = CreateAcquireWakelockEvent(
            timestampNs + 7000, attributionUids, attributionTags, "wakelock1");
    std::unique_ptr<LogEvent> event9 = CreateReleaseWakelockEvent(
            timestampNs + 8000, attributionUids, attributionTags, "wakelock2");

    mgr.onLogEvent(*event1);
    mgr.onLogEvent(*event2);
    mgr.onLogEvent(*event3);
    mgr.onLogEvent(*event5);
    mgr.onLogEvent(*event5);
    mgr.onLogEvent(*event6);
    mgr.onLogEvent(*event7);
    mgr.onLogEvent(*event8);
    mgr.onLogEvent(*event9);

    // Query for UidProcessState of uid 1001
    HashableDimensionKey queryKey1;
    getUidProcessKey(1001, &queryKey1);
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_FOREGROUND_SERVICE,
              getStateInt(mgr, util::UID_PROCESS_STATE_CHANGED, queryKey1));

    // Query for UidProcessState of uid 1004 - not in state map
    HashableDimensionKey queryKey2;
    getUidProcessKey(1004, &queryKey2);
    EXPECT_EQ(kStateUnknown, getStateInt(mgr, util::UID_PROCESS_STATE_CHANGED,
                                         queryKey2));  // default state

    // Query for UidProcessState of uid 1001 - after change in state
    mgr.onLogEvent(*event4);
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_TOP,
              getStateInt(mgr, util::UID_PROCESS_STATE_CHANGED, queryKey1));

    // Query for ScreenState
    EXPECT_EQ(android::view::DisplayStateEnum::DISPLAY_STATE_ON,
              getStateInt(mgr, util::SCREEN_STATE_CHANGED, DEFAULT_DIMENSION_KEY));

    // Query for OverlayState of uid 1000, package name "package2"
    HashableDimensionKey queryKey3;
    getOverlayKey(1000, "package2", &queryKey3);
    EXPECT_EQ(OverlayStateChanged::EXITED,
              getStateInt(mgr, util::OVERLAY_STATE_CHANGED, queryKey3));

    // Query for WakelockState of uid 1005, tag 2
    HashableDimensionKey queryKey4;
    getPartialWakelockKey(1005, "wakelock2", &queryKey4);
    EXPECT_EQ(WakelockStateChanged::RELEASE,
              getStateInt(mgr, util::WAKELOCK_STATE_CHANGED, queryKey4));

    // Query for WakelockState of uid 1005, tag 1
    HashableDimensionKey queryKey5;
    getPartialWakelockKey(1005, "wakelock1", &queryKey5);
    EXPECT_EQ(WakelockStateChanged::ACQUIRE,
              getStateInt(mgr, util::WAKELOCK_STATE_CHANGED, queryKey5));
}

/**
 * Test StateManager's onLogEvent and StateListener's onStateChanged
 * when there is an error extracting state from log event. Listener is not
 * updated of state change.
 */
TEST(StateTrackerTest, TestMalformedStateEvent_NoExistingStateValue) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::OVERLAY_STATE_CHANGED)->registerListener(listener1);

    // log event
    std::shared_ptr<LogEvent> event1 = buildIncorrectOverlayEvent(
            1000 /* uid */, "package1", OverlayStateChanged::ENTERED /* state */);
    std::shared_ptr<LogEvent> event2 = buildOverlayEventBadStateType(1001 /* uid */, "package2");

    // check listener was not updated
    mgr.onLogEvent(*event1);
    ASSERT_EQ(0, listener1->updates.size());
    mgr.onLogEvent(*event2);
    ASSERT_EQ(0, listener1->updates.size());
}

TEST(StateTrackerTest, TestMalformedStateEvent_ExistingStateValue) {
    sp<TestStateListener> listener = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::PLUGGED_STATE_CHANGED)->registerListener(listener);

    std::unique_ptr<LogEvent> event1 = CreateBatteryStateChangedEvent(
            timestampNs, BatteryPluggedStateEnum::BATTERY_PLUGGED_USB);
    mgr.onLogEvent(*event1);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(BatteryPluggedStateEnum::BATTERY_PLUGGED_USB, listener->updates[0].mState);
    FieldValue stateFieldValue =
            mgr.getStateValue(util::PLUGGED_STATE_CHANGED, listener->updates[0].mKey);
    EXPECT_EQ(BatteryPluggedStateEnum::BATTERY_PLUGGED_USB, stateFieldValue.mValue.get<int32_t>());
    listener->updates.clear();

    // Malformed event.
    std::unique_ptr<LogEvent> event2 = CreateMalformedBatteryStateChangedEvent(timestampNs + 1000);
    mgr.onLogEvent(*event2);
    ASSERT_EQ(1, listener->updates.size());
    EXPECT_EQ(kStateUnknown, listener->updates[0].mState);
    stateFieldValue = mgr.getStateValue(util::PLUGGED_STATE_CHANGED, listener->updates[0].mKey);
    EXPECT_EQ(kStateUnknown, stateFieldValue.mValue.get<int32_t>());
    listener->updates.clear();
}

TEST(StateTrackerTest, TestDynamicStateMetadata) {
    const int32_t atomId = 999;
    const int32_t stateOff = 0;
    const int32_t stateOn = 1;
    const int32_t primaryKey1 = 1001;

    StateMetadata metadata = buildMetadata(atomId, /*stateFields=*/{2}, /*primaryFields=*/{1});
    metadata.defaultState = stateOff;
    metadata.nested = true;

    sp<TestStateListener> listener = sp<TestStateListener>::make();
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateTracker> tracker =
            sp<StateTracker>::make(atomId, metadata, std::nullopt, nullptr, queue);
    tracker->registerListener(listener);

    // Create an event for atom 999: field1=primaryKey1 (UID), field2=stateOn (State)
    LogEvent event(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event, atomId, timestampNs, primaryKey1, stateOn);

    tracker->onLogEvent(event);

    EXPECT_THAT(listener->updates,
                ElementsAre(AllOf(TestStateListener::WithKeyFieldValue(primaryKey1),
                                  TestStateListener::WithState(stateOn))));
    listener->updates.clear();

    // Test nested: another stateOn state for same UID
    LogEvent event2(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event2, atomId, timestampNs + 10, primaryKey1, stateOn);

    tracker->onLogEvent(event2);
    EXPECT_THAT(listener->updates, IsEmpty());  // Nested count should be 2, no change notification

    // Test nested: one stateOff state
    LogEvent event3(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event3, atomId, timestampNs + 20, primaryKey1, stateOff);

    tracker->onLogEvent(event3);
    EXPECT_THAT(listener->updates, IsEmpty());  // Nested count should be 1, still ON

    // Test nested: another stateOff state -> should change to OFF
    LogEvent event4(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event4, atomId, timestampNs + 30, primaryKey1, stateOff);

    tracker->onLogEvent(event4);
    EXPECT_THAT(listener->updates,
                ElementsAre(AllOf(TestStateListener::WithKeyFieldValue(primaryKey1),
                                  TestStateListener::WithState(stateOff))));
}

TEST(StateTrackerTest, TestDynamicStateMetadataWithReset) {
    const int32_t atomId = 999;
    const int32_t stateOff = 0;
    const int32_t stateOn = 1;
    const int32_t stateReset = 2;
    const int32_t primaryKey1 = 1001;
    const int32_t primaryKey2 = 1002;
    const int32_t primaryKey3 = 1003;

    StateMetadata metadata = buildMetadata(atomId, /*stateFields=*/{2}, /*primaryFields=*/{1});
    metadata.defaultState = stateOff;
    metadata.resetTriggerState = stateReset;

    sp<TestStateListener> listener = sp<TestStateListener>::make();
    sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
    sp<StateTracker> tracker =
            sp<StateTracker>::make(atomId, metadata, std::nullopt, nullptr, queue);
    tracker->registerListener(listener);

    // 1. Populate tracker with some states
    LogEvent event1(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event1, atomId, timestampNs, primaryKey1, stateOn);
    tracker->onLogEvent(event1);

    LogEvent event2(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&event2, atomId, timestampNs + 10, primaryKey2, stateOn);
    tracker->onLogEvent(event2);
    listener->updates.clear();

    // 2. Send reset event: state = stateReset
    LogEvent resetEvent(/*uid=*/0, /*pid=*/0);
    CreateTwoValueLogEvent(&resetEvent, atomId, timestampNs + 20, primaryKey3, stateReset);

    tracker->onLogEvent(resetEvent);

    // Both primaryKey1 and primaryKey2 should reset to stateOff
    EXPECT_THAT(listener->updates,
                UnorderedElementsAre(AllOf(TestStateListener::WithKeyFieldValue(primaryKey1),
                                           TestStateListener::WithState(stateOff)),
                                     AllOf(TestStateListener::WithKeyFieldValue(primaryKey2),
                                           TestStateListener::WithState(stateOff))));
}

TEST(StateTrackerTest, TestMalformedDynamicStateEvent) {
    const int32_t atomId = 999;
    const int32_t stateOn = 1;
    const int32_t primaryKey1 = 1001;

    // 1. Test missing state field
    {
        // stateField is field 3, primaryKey is field 1.
        StateMetadata metadata = buildMetadata(atomId, /*stateFields=*/{3}, /*primaryFields=*/{1});

        sp<TestStateListener> listener = sp<TestStateListener>::make();
        sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
        sp<StateTracker> tracker =
                sp<StateTracker>::make(atomId, metadata, std::nullopt, nullptr, queue);
        tracker->registerListener(listener);

        // Pre-populate with a valid state (Field 1 = PK, Field 3 = State)
        std::shared_ptr<LogEvent> event1 =
                CreateThreeValueLogEvent(atomId, timestampNs, primaryKey1, 0, stateOn);
        tracker->onLogEvent(*event1);

        EXPECT_THAT(listener->updates, testing::ElementsAre(testing::AllOf(
                                               TestStateListener::WithKeyFieldValue(primaryKey1),
                                               TestStateListener::WithState(stateOn))));
        listener->updates.clear();

        // Log a malformed event (missing field 3)
        // CreateTwoValueLogEvent only provides fields 1 and 2.
        std::shared_ptr<LogEvent> event2 =
                CreateTwoValueLogEvent(atomId, timestampNs + 10, primaryKey1, 0);
        tracker->onLogEvent(*event2);

        // Extraction fails (field 3 missing), so it clears state for primaryKey1.
        EXPECT_THAT(listener->updates, testing::ElementsAre(testing::AllOf(
                                               TestStateListener::WithKeyFieldValue(primaryKey1),
                                               TestStateListener::WithState(kStateUnknown))));
    }

    // 2. Test incorrect state field type
    {
        // PK = field 1, State = field 2.
        StateMetadata metadata = buildMetadata(atomId, /*stateFields=*/{2}, /*primaryFields=*/{1});
        sp<TestStateListener> listener = sp<TestStateListener>::make();
        sp<AsyncTaskQueue> queue = sp<AsyncTaskQueue>::make();
        sp<StateTracker> tracker =
                sp<StateTracker>::make(atomId, metadata, std::nullopt, nullptr, queue);
        tracker->registerListener(listener);

        // Pre-populate with a valid INT state for an INT primary key (primaryKey1 = 1001).
        // CreateTwoValueLogEvent(atom, time, PK, State) writes field 1=PK, field 2=State.
        std::shared_ptr<LogEvent> event3 =
                CreateTwoValueLogEvent(atomId, timestampNs, primaryKey1, stateOn);
        tracker->onLogEvent(*event3);
        EXPECT_THAT(listener->updates, testing::ElementsAre(testing::AllOf(
                                               TestStateListener::WithKeyFieldValue(primaryKey1),
                                               TestStateListener::WithState(stateOn))));
        listener->updates.clear();

        // Extractions succeeds but TYPE is not INT.
        // CreateRepeatedValueLogEvent(atom, time, float_val) writes field 1=float, field 2=float.
        // We use a different value to avoid any accidental PK match.
        const float floatVal = 2002.5f;
        std::shared_ptr<LogEvent> event4 =
                CreateRepeatedValueLogEvent(atomId, timestampNs + 10, floatVal);
        tracker->onLogEvent(*event4);

        // Extraction of PK (field 1) returns 2002.5f.
        // Extraction of State (field 2) returns 2002.5f.
        // Type is float, not int. clearStateForPrimaryKey(PK=2002.5f).
        // primaryKey1 (int 1001) should be unaffected.
        EXPECT_EQ(stateOn, tracker
                                   ->getStateValue(HashableDimensionKey({FieldValue(
                                           Field(atomId, getSimpleField(1)), Value(primaryKey1))}))
                                   .mValue.get<int32_t>());
    }
}

/**
 * Test StateManager's onLogEvent and StateListener's onStateChanged correctly
 * updates listener for states with one primary key.
 */
TEST(StateTrackerTest, TestTimestampedStateMap) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    mgr.addStateTracker(util::UID_PROCESS_STATE_CHANGED)->registerListener(listener1);
    // log event
    std::unique_ptr<LogEvent> event = CreateUidProcessStateChangedEvent(
            timestampNs, 1000 /*uid*/, android::app::ProcessStateEnum::PROCESS_STATE_TOP);
    mgr.onLogEvent(*event);

    // check StateTracker was updated by querying for state
    HashableDimensionKey queryKey;
    sp<StateTracker> tracker = mgr.getStateTrackerOrNull(util::UID_PROCESS_STATE_CHANGED);
    getUidProcessKey(1000 /* uid */, &queryKey);
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_TOP,
              tracker->getStateValue(queryKey).mValue.get<int32_t>());

    // Create a version
    int pullTimeNs = 1000;
    ASSERT_NE(tracker, nullptr);
    tracker->createTimestampedState(pullTimeNs);

    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_TOP,
              tracker->getStateValue(queryKey, pullTimeNs).mValue.get<int32_t>());

    // update the current state
    event = CreateUidProcessStateChangedEvent(
            timestampNs + 100, 1000 /*uid*/,
            android::app::ProcessStateEnum::PROCESS_STATE_FOREGROUND_SERVICE);
    mgr.onLogEvent(*event);

    // Increase and decrease reference count keeps history
    tracker->createTimestampedState(pullTimeNs);
    tracker->releaseTimestampedState(pullTimeNs);

    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_TOP,
              tracker->getStateValue(queryKey, pullTimeNs).mValue.get<int32_t>());
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_FOREGROUND_SERVICE,
              tracker->getStateValue(queryKey).mValue.get<int32_t>());

    // decrease reference count to 0 deletes versioned history
    tracker->releaseTimestampedState(pullTimeNs);
    EXPECT_EQ(kStateUnknown, tracker->getStateValue(queryKey, pullTimeNs).mValue.get<int32_t>());
    EXPECT_EQ(android::app::ProcessStateEnum::PROCESS_STATE_FOREGROUND_SERVICE,
              tracker->getStateValue(queryKey).mValue.get<int32_t>());
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
