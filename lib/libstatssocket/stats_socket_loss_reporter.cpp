/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "stats_socket_loss_reporter.h"

#include <unistd.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

#include "stats_annotations.h"
#include "stats_buffer_writer_impl.h"
#include "stats_event.h"
#include "stats_event_type.h"
#include "stats_statsdsocketlog.h"

namespace {

int stats_write(int32_t uid, int64_t firstTsNanos, int64_t lastTsNanos, int32_t overflowCounter,
                const std::vector<int32_t>& errors, const std::vector<int32_t>& tags,
                const std::vector<int32_t>& counts) {
    AStatsEvent* event = AStatsEvent_obtain();
    AStatsEvent_setAtomId(event, android::os::statsdsocket::STATS_SOCKET_LOSS_REPORTED);
    AStatsEvent_writeInt32(event, uid);
    AStatsEvent_addBoolAnnotation(event, ASTATSLOG_ANNOTATION_ID_IS_UID, true);
    AStatsEvent_writeInt64(event, firstTsNanos);
    AStatsEvent_writeInt64(event, lastTsNanos);
    AStatsEvent_writeInt32(event, overflowCounter);
    AStatsEvent_writeInt32Array(event, errors.data(), errors.size());
    AStatsEvent_writeInt32Array(event, tags.data(), tags.size());
    AStatsEvent_writeInt32Array(event, counts.data(), counts.size());

    // writing explicitly to specify doNoteDrop = false to exclude re-entrance possibility
    AStatsEvent_build(event);
    const int ret = write_buffer_to_statsd_impl(event->buf, event->numBytesWritten, event->atomId,
                                                /*doNoteDrop=*/false);

    AStatsEvent_release(event);
    return ret;
}
}  // namespace

StatsSocketLossReporter::StatsSocketLossReporter()
    : mUid(getuid()), mCooldownTimer(kCoolDownTimerDurationNanos) {
}

StatsSocketLossReporter::~StatsSocketLossReporter() {
    // try to dump loss stats since there might be pending data which have been not sent earlier
    // due to:
    // - cool down timer was active
    // - no input atoms to trigger loss info dump after cooldown timer expired
    dumpAtomsLossStats(true);
}

StatsSocketLossReporter& StatsSocketLossReporter::getInstance() {
    static StatsSocketLossReporter* instance = new StatsSocketLossReporter();
    return *instance;
}

void StatsSocketLossReporter::noteDrop(int32_t error, AStatsEventAtomId atomId) {
    using namespace android::os::statsdsocket;

    const int64_t currentRealtimeTsNanos = get_elapsed_realtime_ns();

    // The intention is to skip self counting, however the timestamps still need to be updated
    // to know when was last failed attempt to log atom.
    // This is required for more accurate cool down timer work
    if (mFirstTsNanos == 0) {
        mFirstTsNanos.store(currentRealtimeTsNanos, std::memory_order_relaxed);
    }
    mLastTsNanos.store(currentRealtimeTsNanos, std::memory_order_relaxed);

    if (atomId == STATS_SOCKET_LOSS_REPORTED) {
        // avoid self counting due to write to socket might fail during dumpAtomsLossStats()
        // also due to mutex is not re-entrant and is already locked by dumpAtomsLossStats() API,
        // return to avoid deadlock
        return;
    }

    std::lock_guard lock(mMutex);

    // using unordered_map is more CPU efficient vs vectors, however will require some
    // postprocessing before writing into the socket
    const LossInfoKey key = std::make_pair(error, atomId);
    auto counterIt = mLossInfo.find(key);
    if (counterIt != mLossInfo.end()) {
        ++counterIt->second;
    } else if (mLossInfo.size() < kMaxAtomTagsCount) {
        mLossInfo[key] = 1;
    } else {
        mOverflowCounter++;
    }
}

void StatsSocketLossReporter::dumpAtomsLossStats(bool forceDump) {
    const int64_t currentRealtimeTsNanos = get_elapsed_realtime_ns();

    if (!forceDump && !mCooldownTimer.isExpired(currentRealtimeTsNanos)) {
        // Early termination to avoid socket flooding with more STATS_SOCKET_LOSS_REPORTED atoms,
        // which have high probability of write failures, the cooldown timer approach is applied:
        // - start cooldown timer for kCoolDownTimerDurationNanos for every dump request
        // - before writing STATS_SOCKET_LOSS_REPORTED do check the timestamp to keep some delay
        return;
    }
    // since the delay before next attempt is significantly larger than this API call
    // duration it is ok to have correctness of timestamp in a range of 10us
    mCooldownTimer.start(currentRealtimeTsNanos);

    std::lock_guard lock(mMutex);
    if (mLossInfo.size() == 0) {
        return;
    }

    // populate temp vectors to be written into the socket
    std::vector<int32_t> errors(mLossInfo.size());
    std::vector<int32_t> tags(mLossInfo.size());
    std::vector<int32_t> counts(mLossInfo.size());

    auto lossInfoIt = mLossInfo.begin();
    for (size_t i = 0; i < mLossInfo.size(); i++, lossInfoIt++) {
        const LossInfoKey& key = lossInfoIt->first;
        errors[i] = key.first;
        tags[i] = key.second;
        counts[i] = lossInfoIt->second;
    }

    if (__builtin_available(android __ANDROID_API_T__, *)) {
        // below call might lead to socket loss event - intention is to avoid self counting
        const int ret = stats_write(mUid, mFirstTsNanos, mLastTsNanos, mOverflowCounter, errors,
                                    tags, counts);
        if (ret > 0) {
            // Clear internal accumulated data. Otherwise, in case of failure we preserve all socket
            // loss information between dumps. When above write failed - the socket loss stats are
            // not discarded and would be re-send during next attempt.
            mOverflowCounter = 0;
            mLossInfo.clear();

            mFirstTsNanos.store(0, std::memory_order_relaxed);
            mLastTsNanos.store(0, std::memory_order_relaxed);
        }
    }
}
