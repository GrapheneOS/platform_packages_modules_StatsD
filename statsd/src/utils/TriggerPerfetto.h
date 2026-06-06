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

#ifndef STATSD_UTILS_TRIGGER_PERFETTO_H
#define STATSD_UTILS_TRIGGER_PERFETTO_H

#include <gtest/gtest_prod.h>

#include <string>

#include "utils/RateLimitedAsyncTrigger.h"

namespace android {
namespace os {
namespace statsd {

// Lightweight handle for a Perfetto trigger.
// Safe to use in hot paths if stored as a static variable.
class TriggerPerfetto {
public:
    TriggerPerfetto(const std::string& triggerName);
    void trigger();

private:
    RateLimitedAsyncTrigger* mTrigger;

    FRIEND_TEST(TriggerPerfettoTest, HandlesShareSameInstance);
    FRIEND_TEST(TriggerPerfettoTest, DifferentNamesHaveDifferentInstances);
};

}  // namespace statsd
}  // namespace os
}  // namespace android

#endif  // STATSD_UTILS_TRIGGER_PERFETTO_H
