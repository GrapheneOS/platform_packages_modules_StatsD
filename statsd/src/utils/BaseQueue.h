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

#include <com_android_os_statsd_flags.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>

namespace android {
namespace os {
namespace statsd {

namespace flags = com::android::os::statsd::flags;

template <class T>
class BaseQueue {
public:
    struct Result {
        bool success = false;
        int64_t oldestTimestampNs = 0;
        int32_t size = 0;
    };
    explicit BaseQueue(size_t maxSize) : mQueueLimit(maxSize) {
    }
    virtual ~BaseQueue() = default;

    /**
     * Puts a item of type T to the end of the queue.
     * Returns false on failure when the queue is full.
     * Returns true on success and new queue size.
     */
    Result push(std::unique_ptr<T> item, bool bypassLimit = false) {
        Result result;
        {
            std::lock_guard lock(mMutex);
            if (mQueue.size() < mQueueLimit || bypassLimit) {
                mQueue.push(std::move(item));
                result.success = true;
            } else {
                // safe operation as queue must not be empty.
                result.success = false;
                onOverflowLocked(result);
            }
            result.size = mQueue.size();
            onPushLocked(result);
        }
        mCondition.notify_one();
        return result;
    }

    std::unique_ptr<T> waitPop() {
        std::unique_lock<std::mutex> lock(mMutex);

        while (mQueue.empty()) {
            if (flags::use_wait_for()) {
                mCondition.wait_for(lock, std::chrono::seconds(2),
                                    [this] { return !this->mQueue.empty(); });
            } else {
                mCondition.wait(lock, [this] { return !this->mQueue.empty(); });
            }
        }

        std::unique_ptr<T> item = std::move(mQueue.front());
        mQueue.pop();

        onPopLocked();

        return item;
    }

protected:
    virtual void onPopLocked() {
    }
    virtual void onPushLocked(Result& result) {
    }
    virtual void onOverflowLocked(Result& result) {
    }

    std::condition_variable mCondition;
    std::mutex mMutex;
    std::queue<std::unique_ptr<T>> mQueue;
    const size_t mQueueLimit;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
