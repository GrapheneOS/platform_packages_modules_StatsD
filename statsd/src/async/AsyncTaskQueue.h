/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include "AsyncTask.h"
#include "utils/BaseQueue.h"

namespace android {
namespace os {
namespace statsd {

/**
 * Queue for scheduling asynchronous statsd events. The queue has a single reader thread. This
 * means all scheduled tasks are guaranteed to be processed first in first out.
 *
 * Single instance shared across the process.
 */
class AsyncTaskQueue : public BaseQueue<AsyncTask> {
public:
    static AsyncTaskQueue& getInstance();
    ~AsyncTaskQueue() = default;

private:
    AsyncTaskQueue();
};

}  // namespace statsd
}  // namespace os
}  // namespace android

template <typename F, typename G>
void maybeExecuteAsync(bool isPulledMetric, F&& func, G&& failureFunc) {
    if (com::android::os::statsd::flags::async_pulls() && isPulledMetric) {
        android::os::statsd::AsyncTaskQueue::Result pushResult =
                android::os::statsd::AsyncTaskQueue::getInstance().push(
                        std::make_unique<android::os::statsd::AsyncTask>(
                                std::forward<F>(func), android::os::statsd::TaskParams{}));
        if (!pushResult.success) {
            // TODO: Write to statsdstats
            failureFunc();
        }
    } else {
        func();
    }
}

template <typename F, typename G>
android::os::statsd::AsyncTaskQueue::Result pushSynchronous(
        android::os::statsd::AsyncTaskQueue& queue, F&& func, G&& failureFunc) {
    auto promise = std::make_shared<std::promise<void>>();
    android::os::statsd::TaskParams params;
    params.completionPromise = promise;
    android::os::statsd::AsyncTaskQueue::Result pushResult =
            android::os::statsd::AsyncTaskQueue::getInstance().push(
                    std::make_unique<android::os::statsd::AsyncTask>(std::forward<F>(func),
                                                                     params));
    std::future<void> completionFuture = promise->get_future();
    if (!pushResult.success) {
        promise->set_value();
    }
    completionFuture.wait();
    return pushResult;
}