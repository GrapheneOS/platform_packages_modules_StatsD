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

#include <src/active_config_list.pb.h>
#include <utils/RefBase.h>

#include <future>
#include <variant>

#include "FieldValue.h"

namespace android {
namespace os {
namespace statsd {

struct ConditionChangedParams {
    bool isConditionMet;
};
struct PullAlarmFiredParams {};
struct OnStateChangedParams {
    int32_t atomId;
    FieldValue oldState;
    FieldValue newState;
};
struct OnLogEventParams {
    int32_t atomId;
};
struct SlicedConditionChangedParams {
    bool overallCondition;
};
struct PrepareFirstBucketParams {};
struct SplitBucketParams {};
struct LoadActiveMetricParams {
    ActiveMetric activeMetric;
};
struct ActivateParams {
    bool isActive;
    int activationTrackerIndex;
};
struct CancelEventActivationParams {
    int deactivationTrackerIndex;
};
struct FlushIfExpireParams {};
struct PrepareAsyncParams {
    int64_t elapsedTimestampNs;
    std::variant<ConditionChangedParams, PullAlarmFiredParams, OnStateChangedParams,
                 OnLogEventParams, SlicedConditionChangedParams, PrepareFirstBucketParams,
                 SplitBucketParams, LoadActiveMetricParams, ActivateParams,
                 CancelEventActivationParams, FlushIfExpireParams>
            params;
};

struct TaskParams {
    std::shared_ptr<std::promise<void>> completionPromise;
};

/**
 * Interface to execute asynchronous statsd tasks.
 */
class AsyncTask : public virtual RefBase {
public:
    virtual ~AsyncTask() {
    }
    AsyncTask(std::function<void()> task, TaskParams params);
    /**
     * Called when the asynchronous task is ready to be executed. The task will be executed on
     * a separate thread.
     */
    void runTask();

private:
    std::function<void()> mTask;
    TaskParams mParams;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
