/*
 * Copyright (C) 2019 The Android Open Source Project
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

#include <gtest/gtest_prod.h>

#include "LogEvent.h"
#include "utils/BaseQueue.h"
#include "utils/RateLimitedAsyncTrigger.h"

namespace android {
namespace os {
namespace statsd {

/**
 * A zero copy thread safe queue buffer for producing and consuming LogEvent.
 */
class LogEventQueue : public BaseQueue<LogEvent> {
public:
    explicit LogEventQueue(size_t maxSize) : BaseQueue(maxSize) {};

protected:
    void onPopLocked() override;
    void onPushLocked(Result& result) override;
    void onOverflowLocked(Result& result) override;

private:
    static RateLimitedAsyncTrigger sRateLimitedPerfettoTrigger;
    bool mIsOverflowing = false;
    int mOverflowLostCount = 0;
    int mLastReportedBucket = -1;

    friend class SocketParseMessageTest;

    FRIEND_TEST(SocketParseMessageTest, TestProcessMessage);
    FRIEND_TEST(SocketParseMessageTest, TestProcessMessageEmptySetExplicitSet);
    FRIEND_TEST(SocketParseMessageTest, TestProcessMessageFilterCompleteSet);
    FRIEND_TEST(SocketParseMessageTest, TestProcessMessageFilterPartialSet);
    FRIEND_TEST(SocketParseMessageTest, TestProcessMessageFilterToggle);
};

}  // namespace statsd
}  // namespace os
}  // namespace android
