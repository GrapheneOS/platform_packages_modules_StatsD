/*
 * Copyright (C) 2026, The Android Open Source Project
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

#include "state/StateManager.h"

#include <gtest/gtest.h>
#include <private/android_filesystem_config.h>

#include "src/async/AsyncTaskQueue.h"
#include "state/StateListener.h"
#include "stats_event.h"
#include "tests/statsd_test_util.h"

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

namespace {

using namespace testing;
using std::set;
using std::string;

}  // namespace

TEST(StateManagerTest, TestAddStateTracker) {
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    int32_t atomId = 100;

    // 1. Create a new tracker.
    sp<StateTracker> tracker1 = mgr.addStateTracker(atomId);
    ASSERT_NE(tracker1, nullptr);
    EXPECT_EQ(mgr.getStateTrackersCount(), 1);

    // 2. Add same atom again: should return same instance.
    sp<StateTracker> tracker2 = mgr.addStateTracker(atomId);
    EXPECT_EQ(tracker1, tracker2);
    EXPECT_EQ(mgr.getStateTrackersCount(), 1);

    // 3. Add different atom.
    sp<StateTracker> tracker3 = mgr.addStateTracker(200);
    EXPECT_NE(tracker1, tracker3);
    EXPECT_EQ(mgr.getStateTrackersCount(), 2);
}

TEST(StateManagerTest, TestStateManagerRegisterListener) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);

    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);
    EXPECT_EQ(1, mgr.getStateTrackersCount());
}

TEST(StateManagerTest, TestOnLogEvent) {
    sp<TestStateListener> listener1 = new TestStateListener();
    sp<AsyncTaskQueue> asyncTaskQueue = sp<AsyncTaskQueue>::make();
    StateManager mgr(asyncTaskQueue);
    // Add StateTracker by registering a listener.
    mgr.addStateTracker(util::SCREEN_STATE_CHANGED)->registerListener(listener1);

    // log event
    std::unique_ptr<LogEvent> event =
            CreateScreenStateChangedEvent(1000, android::view::DisplayStateEnum::DISPLAY_STATE_ON);
    mgr.onLogEvent(*event);

    // check StateTracker was updated by querying for state
    HashableDimensionKey queryKey = DEFAULT_DIMENSION_KEY;
    EXPECT_EQ(android::view::DisplayStateEnum::DISPLAY_STATE_ON,
              getStateInt(mgr, util::SCREEN_STATE_CHANGED, queryKey));

    // log event
    event = CreateScreenStateChangedEvent(1000, android::view::DisplayStateEnum::DISPLAY_STATE_OFF);
    mgr.onLogEvent(*event);

    // check StateTracker was updated by querying for state
    queryKey = DEFAULT_DIMENSION_KEY;
    EXPECT_EQ(android::view::DisplayStateEnum::DISPLAY_STATE_OFF,
              getStateInt(mgr, util::SCREEN_STATE_CHANGED, queryKey));
}

}  // namespace statsd
}  // namespace os
}  // namespace android

#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
