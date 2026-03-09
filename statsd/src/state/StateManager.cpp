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

#define STATSD_DEBUG false  // STOPSHIP if true
#include "Log.h"

#include "StateManager.h"

#include <private/android_filesystem_config.h>
#include <statslog_statsd.h>

namespace android {
namespace os {
namespace statsd {

using std::set;
using std::unordered_set;

StateManager::StateManager() {
}

void StateManager::onLogEvent(const LogEvent& event) {
    auto stateTrackersForEvent = mStateTrackers.find(event.GetTagId());
    if (stateTrackersForEvent != mStateTrackers.end()) {
        stateTrackersForEvent->second->onLogEvent(event);
    }
}

void StateManager::onLogEventLost(const SocketLossInfo& socketLossInfo) {
    // socketLossInfo stores atomId per UID - to eliminate duplicates using set
    set<int32_t> uniqueLostAtomIds(socketLossInfo.atomIds.begin(), socketLossInfo.atomIds.end());

    // pass lost atom id to all relevant metrics
    for (const auto lostAtomId : uniqueLostAtomIds) {
        notifyStateTrackersAboutLostAtom(lostAtomId, DATA_CORRUPTED_SOCKET_LOSS);
    }
}

bool StateManager::notifyStateTrackersAboutLostAtom(int32_t lostAtomId,
                                                    DataCorruptedReason reason) {
    auto stateTrackersIt = mStateTrackers.find(lostAtomId);
    if (stateTrackersIt != mStateTrackers.end()) {
        stateTrackersIt->second->onLogEventLost(reason);
        return true;
    }
    return false;
}

sp<StateTracker> StateManager::getStateTrackerOrNull(const int32_t atomId) const {
    auto it = mStateTrackers.find(atomId);
    if (it != mStateTrackers.end()) {
        return it->second;
    }
    return nullptr;
}

void StateManager::trimStateTrackers() {
    std::lock_guard<std::mutex> lock(mMutex);
    for (auto it = mStateTrackers.begin(); it != mStateTrackers.end();) {
        // Remove the StateTracker if it has no listeners
        if (it->second->getListenersCount() == 0) {
            it = mStateTrackers.erase(it);
        } else {
            ++it;
        }
    }
}

FieldValue StateManager::getStateValue(const int32_t atomId,
                                       const HashableDimensionKey& key) const {
    auto it = mStateTrackers.find(atomId);
    if (it != mStateTrackers.end()) {
        return it->second->getStateValue(key);
    }
    ALOGE("StateManager cannot get state value, no StateTracker for atom %d", atomId);
    return FieldValue(Field(atomId, 0), kStateUnknown);
}

void StateManager::addAllAtomIds(AtomsInUseChangeListener::AtomIdSet& allIds) const {
    allIds.merge(getTrackedAtomIds());
}

sp<StateTracker> StateManager::addStateTracker(const int32_t atomId,
                                               const std::optional<StateMetadata>& metadata) {
    auto [it, inserted] = mStateTrackers.try_emplace(atomId);
    if (inserted) {
        it->second = sp<StateTracker>::make(atomId, metadata);
    }
    return it->second;
}

unordered_set<int32_t> StateManager::getTrackedAtomIds() const {
    unordered_set<int32_t> atomIds;
    for (const auto& [atomId, _] : mStateTrackers) {
        atomIds.insert(atomId);
    }
    return atomIds;
}
}  // namespace statsd
}  // namespace os
}  // namespace android
