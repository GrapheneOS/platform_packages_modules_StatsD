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

#include "utils/TriggerPerfetto.h"

#include <gtest/gtest.h>

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

TEST(TriggerPerfettoTest, CreateHandleWorks) {
    TriggerPerfetto trigger("test-trigger-1");
    SUCCEED();
}

TEST(TriggerPerfettoTest, HandlesShareSameInstance) {
    TriggerPerfetto handle1("test-trigger-1");
    TriggerPerfetto handle2("test-trigger-1");

    EXPECT_EQ(handle1.mTrigger, handle2.mTrigger);
}

TEST(TriggerPerfettoTest, DifferentNamesHaveDifferentInstances) {
    TriggerPerfetto handle1("test-trigger-1");
    TriggerPerfetto handle2("test-trigger-2");

    EXPECT_NE(handle1.mTrigger, handle2.mTrigger);
}

}  // namespace statsd
}  // namespace os
}  // namespace android

#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
