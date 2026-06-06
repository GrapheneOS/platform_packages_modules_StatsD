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

#include "utils/ScopedLogEventTimeLogger.h"

#include "guardrail/StatsdStats.h"
#include "stats_log_util.h"

namespace android {
namespace os {
namespace statsd {

ScopedLogEventTimeLogger::ScopedLogEventTimeLogger(int64_t eventUptimeNs)
    : mEventUptimeNs(eventUptimeNs) {
}

ScopedLogEventTimeLogger::~ScopedLogEventTimeLogger() {
    int64_t processingTimeNs = getSystemUptimeNanos() - mEventUptimeNs;
    StatsdStats::getInstance().noteEventProcessingTime(processingTimeNs);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
