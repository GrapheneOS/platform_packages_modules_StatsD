// Copyright (C) 2026 The Android Open Source Project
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

#include "async/AsyncTaskQueue.h"

#include <gtest/gtest.h>
#include <stdio.h>

#include <chrono>
#include <thread>
#include <vector>

#include "stats_util.h"

namespace android {
namespace os {
namespace statsd {

using std::this_thread::sleep_for;

using namespace android;

#ifdef __ANDROID__
TEST(AsyncTaskQueueTest, TestPushAndWaitForCompletion) {
    AsyncTaskQueue& queue = AsyncTaskQueue::getInstance();
    std::thread reader([&queue] {
        for (int i = 0; i < 5; i++) {
            auto task = queue.waitPop();
            EXPECT_TRUE(task != nullptr);
            task->runTask();
        }
    });

    std::thread writer([&queue] {
        for (int i = 0; i < 5; i++) {
            bool taskRun = false;
            TaskParams params;
            std::function lambda = [&taskRun] {
                // Sleep for a while to test that the pushAndWaitForCompletion blocks until
                // the task is complete.
                sleep_for(std::chrono::milliseconds(50));
                taskRun = true;
            };

            pushSynchronous(queue, lambda, [&]() {});
            EXPECT_TRUE(taskRun);
        }
    });

    writer.join();
    reader.join();
}

#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif

}  // namespace statsd
}  // namespace os
}  // namespace android
