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

#include <gtest/gtest.h>

#include "src/guardrail/StatsdStats.h"
#include "tests/statsd_test_util.h"

#ifdef __ANDROID__

using namespace std;

namespace android {
namespace os {
namespace statsd {

TEST(ScopedLogEventTimeLoggerTest, notesStatsdStats) {
    // reset any old stats
    StatsdStatsReport report = getStatsdStatsReport(/*resetStats=*/true);
    {
        // Logging to statsdstats happens in the destructor.
        ScopedLogEventTimeLogger testLogger(/*eventUptimeNs=*/0);
    }
    bool hasData = false;
    report = getStatsdStatsReport(/*resetStats=*/true);
    for (const size_t binValue : report.event_queue_stats().event_processing_time_histogram()) {
        if (binValue > 0) {
            hasData = true;
        }
    }
    EXPECT_TRUE(hasData);
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
