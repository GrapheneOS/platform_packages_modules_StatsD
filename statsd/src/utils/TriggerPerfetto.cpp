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

#define STATSD_DEBUG false  // STOPSHIP if true
#include "Log.h"

#include "utils/TriggerPerfetto.h"

#include <sys/wait.h>
#include <unistd.h>

#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "stats_log_util.h"
#include "utils/RateLimitedAsyncTrigger.h"
#include "utils/api_tracing.h"

namespace android {
namespace os {
namespace statsd {

namespace {

void runTriggerPerfettoImpl(const std::string& triggerName) {
    ATRACE_CALL();
    ALOGI("Triggering Perfetto for %s", triggerName.c_str());

    pid_t pid = fork();

    if (pid < 0) {
        ALOGE("Fork failed: %m");
        return;
    }

    if (pid == 0) {
        // --- CHILD ---
        const char* args[] = {"/system/bin/trigger_perfetto", triggerName.c_str(), NULL};
        execv(args[0], const_cast<char**>(args));
        // execv only returns on error
        ALOGE("execv trigger_perfetto failed: %m");
        _exit(127);
    }

    // --- PARENT ---
    int status;
    if (TEMP_FAILURE_RETRY(waitpid(pid, &status, 0)) < 0) {
        ALOGE("Failed to waitpid for trigger perfetto %m");
    } else {
        if (WIFEXITED(status)) {
            if (WEXITSTATUS(status) != 0) {
                ALOGE("trigger_perfetto exited with code %d", WEXITSTATUS(status));
            } else {
                ALOGI("trigger_perfetto completed successfully");
            }
        } else if (WIFSIGNALED(status)) {
            ALOGW("trigger_perfetto terminated by signal %d", WTERMSIG(status));
        }
    }
}

void executePerfettoTriggerAsync(const std::string& triggerName) {
    std::thread([triggerName]() { runTriggerPerfettoImpl(triggerName); }).detach();
}

struct TriggerInfo {
    int64_t cooldownNs;
    std::unique_ptr<RateLimitedAsyncTrigger> trigger;
};

class TriggerPerfettoManager {
public:
    static TriggerPerfettoManager& getInstance() {
        static TriggerPerfettoManager instance;
        return instance;
    }

    RateLimitedAsyncTrigger* getTrigger(const std::string& triggerName) {
        std::lock_guard<std::mutex> lock(mMutex);

        auto it = mTriggers.find(triggerName);
        if (it == mTriggers.end()) {
            // Create new entry with default cooldown
            it = mTriggers.emplace(triggerName, TriggerInfo{K_DEFAULT_COOLDOWN_NS, nullptr}).first;
        }

        if (it->second.trigger == nullptr) {
            it->second.trigger = std::make_unique<RateLimitedAsyncTrigger>(
                    it->second.cooldownNs, []() { return getElapsedRealtimeNs(); },
                    [triggerName]() { executePerfettoTriggerAsync(triggerName); });
        }

        return it->second.trigger.get();
    }

private:
    TriggerPerfettoManager() {
        mTriggers["android.os.statsd.queue-overflow"] = {K_DEFAULT_COOLDOWN_NS, nullptr};
    }

    // Deleted copy constructor and assignment operator for singleton
    TriggerPerfettoManager(const TriggerPerfettoManager&) = delete;
    TriggerPerfettoManager& operator=(const TriggerPerfettoManager&) = delete;

    std::mutex mMutex;
    std::map<std::string, TriggerInfo> mTriggers;
    // 24 hrs default cooldown
    static constexpr int64_t K_DEFAULT_COOLDOWN_NS = 24LL * 60 * 60 * 1000000000;
};

}  // namespace

// --- TriggerPerfetto (Handle) ---

TriggerPerfetto::TriggerPerfetto(const std::string& triggerName) {
    mTrigger = TriggerPerfettoManager::getInstance().getTrigger(triggerName);
}

void TriggerPerfetto::trigger() {
    if (mTrigger) {
        mTrigger->trigger();
    }
}

}  // namespace statsd
}  // namespace os
}  // namespace android
