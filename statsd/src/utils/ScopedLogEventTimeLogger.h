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
#ifndef MAIN_SCOPEDLOGEVENTTIMELOGGER_H
#define MAIN_SCOPEDLOGEVENTTIMELOGGER_H

#include <stdlib.h>

namespace android {
namespace os {
namespace statsd {

class ScopedLogEventTimeLogger {
public:
    ScopedLogEventTimeLogger(int64_t eventUptimeNs);
    ~ScopedLogEventTimeLogger();

private:
    int64_t mEventUptimeNs;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
#endif  // MAIN_SCOPEDLOGEVENTTIMELOGGER_H
