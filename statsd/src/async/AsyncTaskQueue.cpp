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

#include "AsyncTaskQueue.h"

#include "guardrail/StatsdStats.h"

namespace android {
namespace os {
namespace statsd {

using std::unique_ptr;
using namespace std::chrono_literals;

static const int MAX_QUEUE_SIZE = 5000;

AsyncTaskQueue::AsyncTaskQueue() : BaseQueue(MAX_QUEUE_SIZE) {
}

void AsyncTaskQueue::onPushLocked(Result& result) {
    StatsdStats::getInstance().noteAsyncTaskQueueSize(result.size);
}

void noteAsyncTaskOverflowHelper() {
    StatsdStats::getInstance().noteAsyncTaskOverflow();
}

}  // namespace statsd
}  // namespace os
}  // namespace android
