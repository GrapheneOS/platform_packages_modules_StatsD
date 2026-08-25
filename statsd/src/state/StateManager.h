/*
 * Copyright (C) 2019, The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

#include <inttypes.h>
#include <utils/LightRefBase.h>
#include <utils/StrongPointer.h>

#include <set>
#include <unordered_map>
#include <unordered_set>

#include "HashableDimensionKey.h"
#include "async/AsyncTaskQueue.h"
#include "logd/logevent_util.h"
#include "packages/UidMap.h"
#include "socket/AtomsInUseChangeListener.h"
#include "src/statsd_config.pb.h"
#include "state/StateListener.h"
#include "state/StateTracker.h"

namespace android {
namespace os {
namespace statsd {

/**
 * This class is NOT thread safe.
 * It should only be used while StatsLogProcessor's lock is held.
 */
class StateManager : public LightRefBase<StateManager> {
public:
    StateManager(const sp<AsyncTaskQueue>& queue);

    virtual ~StateManager() = default;

    // Notifies the correct StateTracker of an event.
    void onLogEvent(const LogEvent& event);

    // Notifies the correct StateTracker of lost event.
    void onLogEventLost(const SocketLossInfo& socketLossInfo);

    sp<StateTracker> getStateTrackerOrNull(
            const int32_t atomId,
            const std::optional<StateMatcherInfo>& matcherInfo = std::nullopt) const;

    // Remove StateTrackers without listeners from mStateTrackers.
    // This happens whenever MetricProducers are destroyed such as during config removal, and
    // config updates.
    void trimStateTrackers();

    // Returns FieldValue with state value mapped to the given query key if queryKey is found.
    // Otherwise if queryKey is not found or StateTracker doesn't exist, FieldValue with
    // kStateUnknonwn is returned.
    FieldValue getStateValue(
            const int32_t atomId, const HashableDimensionKey& key,
            const std::optional<StateMatcherInfo>& matcherInfo = std::nullopt) const;

    /**
     * @brief Update State Tracker depending on #lostAtomId that it was lost due to #reason
     * @return true if State Tracker was notified
     */
    bool notifyStateTrackersAboutLostAtom(int32_t lostAtomId, DataCorruptedReason reason);

    inline int getStateTrackersCount() const {
        int count = 0;
        for (const auto& [atomId, trackers] : mStateTrackers) {
            count += trackers.size();
        }
        return count;
    }

    inline int getListenersCount(
            int32_t atomId,
            const std::optional<StateMatcherInfo>& matcherInfo = std::nullopt) const {
        auto it = mStateTrackers.find(atomId);
        if (it != mStateTrackers.end()) {
            for (auto& tracker : it->second) {
                if (tracker->getMatcherInfo() == matcherInfo) {
                    return tracker->getListenersCount();
                }
            }
        }
        return -1;
    }

    void addAllAtomIds(AtomsInUseChangeListener::AtomIdSet& allIds) const;

    sp<StateTracker> addStateTracker(
            const int32_t atomId, const std::optional<StateMetadata>& metadata = std::nullopt,
            const std::optional<StateMatcherInfo>& matcherInfo = std::nullopt,
            const sp<UidMap>& uidMap = nullptr);

    std::unordered_set<int32_t> getTrackedAtomIds() const;

private:
    mutable std::mutex mMutex;

    // Maps state atom ids to StateTrackers
    std::unordered_map<int32_t, std::vector<sp<StateTracker>>> mStateTrackers;

    sp<AsyncTaskQueue> mAsyncTaskQueue;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
