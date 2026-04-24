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

#define STATSD_DEBUG false  // STOPSHIP if true
#include "Log.h"

#include "LogEventQueue.h"

#include <com_android_os_statsd_flags.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include "utils/api_tracing.h"

namespace android {
namespace os {
namespace statsd {

using std::unique_ptr;
using namespace std::chrono_literals;

namespace flags = com::android::os::statsd::flags;

namespace {

// Bucket size for the queue size histogram
constexpr size_t kQueueSizeBucketSize = 5000;
constexpr char kQueueSizeCounterName[] = "Statsd::EventQueueSizeBucket";
constexpr int32_t kTriggerPerfettoQueueSize = 40000;
constexpr char kQueueOverflowTriggerName[] = "android.os.statsd.queue-overflow";

}  // namespace

void LogEventQueue::onPopLocked() {
    int bucket = mQueue.size() / kQueueSizeBucketSize;
    if (bucket != mLastReportedBucket) {
        ATRACE_INT(kQueueSizeCounterName, bucket);
        mLastReportedBucket = bucket;
    }
}

void LogEventQueue::onPushLocked(Result& result) {
    if (result.success && mIsOverflowing) {
        //  Overflow just ended
        ATRACE_END();
        ATRACE_INT("Statsd::EventQueueOverflowEnded", mOverflowLostCount);
        mIsOverflowing = false;
        mOverflowLostCount = 0;
    }

    int bucket = result.size / kQueueSizeBucketSize;
    if (bucket != mLastReportedBucket) {
        ATRACE_INT(kQueueSizeCounterName, bucket);
        mLastReportedBucket = bucket;
    }

    if (flags::trigger_perfetto()) {
        if (result.size > kTriggerPerfettoQueueSize) {
            static TriggerPerfetto sQueueOverflowTrigger(kQueueOverflowTriggerName);
            sQueueOverflowTrigger.trigger();
        }
    }
}

void LogEventQueue::onOverflowLocked(Result& result) {
    result.oldestTimestampNs = mQueue.front()->GetElapsedTimestampNs();
    if (!mIsOverflowing) {
        //  Overflow just started
        ATRACE_BEGIN("Statsd::QueueOverflow");
        mIsOverflowing = true;
        mOverflowLostCount = 0;
    }
    mOverflowLostCount++;
}

}  // namespace statsd
}  // namespace os
}  // namespace android
