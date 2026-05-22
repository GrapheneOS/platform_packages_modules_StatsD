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

#include <utils/RefBase.h>

#include <memory>

#include "async/AsyncTask.h"

namespace android {
namespace os {
namespace statsd {

class AsyncToken;

class AsyncReceiver : virtual public RefBase {
public:
    virtual ~AsyncReceiver() {
    }

    // Returns the token for the async event.
    virtual std::shared_ptr<AsyncToken> prepareForAsyncEvent(
            const PrepareAsyncParams& params) const = 0;

    virtual void onPrepareForAsyncEventFailed(const PrepareAsyncParams& params) const = 0;

    virtual bool shouldRunAsync() const = 0;

    // Used as a reference counter to track the number of async events currently
    // being processed in the AsyncTaskQueue for this AsyncReceiver. Used to
    // decide if a snapshot is needed in prepareForAsyncEvent.
    virtual void incrementAsyncCount() = 0;

    virtual void decrementAsyncCount(int64_t timestampNs, bool snapshotted) = 0;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
