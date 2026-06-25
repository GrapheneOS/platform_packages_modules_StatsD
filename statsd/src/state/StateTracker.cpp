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

#include "StateTracker.h"

#include <com_android_os_statsd_flags.h>

#include "async/AsyncReceiver.h"
#include "async/AsyncTask.h"
#include "async/AsyncTaskQueue.h"
#include "async/AsyncToken.h"
#include "matchers/matcher_util.h"
#include "stats_util.h"

namespace flags = com::android::os::statsd::flags;

namespace android {
namespace os {
namespace statsd {

StateTracker::StateTracker(int32_t atomId, const std::optional<StateMetadata>& metadata,
                           const std::optional<StateMatcherInfo>& matcherInfo,
                           const sp<UidMap>& uidMap, const sp<AsyncTaskQueue>& asyncTaskQueue)
    : mMatcherInfo(matcherInfo),
      mUidMap(uidMap),
      mAsyncTaskQueue(asyncTaskQueue),
      mField(atomId, 0),
      mMetadata(metadata) {
}

void StateTracker::onLogEvent(const LogEvent& event) {
    if (mMatcherInfo.has_value() &&
        !matchesSimple(mUidMap, mMatcherInfo->atomMatcher, event).matched) {
        return;
    }

    const int64_t eventTimeNs = event.GetElapsedTimestampNs();

    std::vector<StateChangeNotification> notifications;
    std::set<wp<StateListener>> listenersCopy;
    int32_t atomTag;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        // Parse State information using mMetadata if present or from LogEvent annotations.
        // If mMetadata is present, all information is parsed using it and LogEvent annotations are
        // not used as a fallback.
        HashableDimensionKey primaryKey;
        FieldValue newState;
        bool isValidState;

        if (mMetadata.has_value()) {
            if (mMatcherInfo.has_value()) {
                filterValuesReduced(mMetadata->primaryFields, event.getValues(),
                                    mMatcherInfo->atomMatcher, &primaryKey);
            } else {
                filterValues(mMetadata->primaryFields, event.getValues(), &primaryKey);
            }

            isValidState = filterValues(mMetadata->stateField, event.getValues(), &newState) &&
                           newState.mValue.getType() == INT;
            if (!isValidState) {
                ALOGE("StateTracker error extracting state using matcher from config for atom ID "
                      "%d.",
                      event.GetTagId());
            }
        } else {
            if (mMatcherInfo.has_value()) {
                filterPrimaryKeyReduced(event.getValues(), mMatcherInfo->atomMatcher, &primaryKey);
            } else {
                filterPrimaryKey(event.getValues(), &primaryKey);
            }

            isValidState = getStateFieldValueFromLogEvent(event, &newState) &&
                           newState.mValue.getType() == INT;
            if (!isValidState) {
                ALOGE("StateTracker error extracting state from log event %d. "
                      "Missing exclusive state field.",
                      event.GetTagId());
            }
        }

        if (!isValidState) {
            StateChangeNotification n;
            if (clearStateForPrimaryKeyLocked(primaryKey, &n)) {
                notifications.push_back(n);
            }
        } else {
            mField.setField(
                    newState.mField.getField());  // Keep mField update atomic with map update

            const int32_t newStateValue = newState.mValue.get<int32_t>();
            int32_t resetToState = kStateUnknown;
            if (mMetadata.has_value()) {
                if (newStateValue == mMetadata->resetTriggerState) {
                    resetToState = mMetadata->defaultState;
                }
            } else {
                resetToState = event.getResetState();
            }

            if (resetToState != kStateUnknown) {
                VLOG("StateTracker reset triggered. Resetting to %d", resetToState);
                notifications = handleResetLocked(resetToState);
            } else {
                const bool nested = mMetadata.has_value() ? mMetadata->nested
                                                          : newState.mAnnotations.isNested();
                StateChangeNotification notification;
                notification.primaryKey = primaryKey;
                notification.newState = newState;
                if (updateStateForPrimaryKeyLocked(primaryKey, newState, nested,
                                                   &notification.oldState)) {
                    notifications.push_back(notification);
                }
            }
        }

        if (!notifications.empty()) {
            listenersCopy = mListeners;
            atomTag = mField.getTag();
        }
    }  // Lock released here

    if (!notifications.empty()) {
        for (const auto& n : notifications) {
            notifyListeners(listenersCopy, atomTag, eventTimeNs, n.primaryKey, n.oldState,
                            n.newState);
        }
    }
}

void StateTracker::onLogEventLost(DataCorruptedReason reason) {
    std::set<wp<StateListener>> listenersCopy;
    int32_t atomTag;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        listenersCopy = mListeners;
        atomTag = mField.getTag();
    }

    // notify listeners about lost state event
    for (const auto& l : listenersCopy) {
        auto sl = l.promote();
        if (sl != nullptr) {
            sl->onStateEventLost(atomTag, reason);
        }
    }
}

void StateTracker::registerListener(const wp<StateListener>& listener) {
    std::lock_guard<std::mutex> lock(mMutex);
    mListeners.insert(listener);
}

void StateTracker::unregisterListener(const wp<StateListener>& listener) {
    std::lock_guard<std::mutex> lock(mMutex);
    mListeners.erase(listener);
}

FieldValue StateTracker::getStateValue(const HashableDimensionKey& queryKey) const {
    std::lock_guard<std::mutex> lock(mMutex);
    return getStateValueLocked(queryKey, mStateMap);
}

FieldValue StateTracker::getStateValue(const HashableDimensionKey& queryKey,
                                       int64_t timestampNs) const {
    std::lock_guard<std::mutex> lock(mMutex);
    const auto it = mTimestampedStateMap.find(timestampNs);
    if (it == mTimestampedStateMap.end()) {
        return FieldValue(mField, kStateUnknown);
    }
    return getStateValueLocked(queryKey, it->second.stateMap);
}

FieldValue StateTracker::getStateValueLocked(
        const HashableDimensionKey& queryKey,
        const std::unordered_map<HashableDimensionKey, StateValueInfo>& stateMap) const {
    if (const auto it = stateMap.find(queryKey); it != stateMap.end()) {
        return FieldValue(mField, it->second.state);
    }
    VLOG("StateTracker did not find state value for query key %s", queryKey.toString().c_str());

    return FieldValue(mField, kStateUnknown);
}

bool StateTracker::clearStateForPrimaryKeyLocked(const HashableDimensionKey& primaryKey,
                                                 StateChangeNotification* notification) {
    if (mStateMap.find(primaryKey) == mStateMap.end()) {
        return false;
    }
    notification->primaryKey = primaryKey;
    notification->newState = FieldValue(mField, Value(kStateUnknown));
    return updateStateForPrimaryKeyLocked(primaryKey, notification->newState,
                                          /*nested=*/false, &notification->oldState);
}

void StateTracker::notifyListeners(const std::set<wp<StateListener>>& listeners,
                                   const int32_t atomTag, const int64_t eventTimeNs,
                                   const HashableDimensionKey& primaryKey,
                                   const FieldValue& oldState, const FieldValue& newState) {
    if (flags::async_pulls()) {
        for (auto& listener : listeners) {
            auto sl = listener.promote();
            if (sl == nullptr) {
                continue;
            }
            PrepareAsyncParams asyncParams;
            asyncParams.elapsedTimestampNs = eventTimeNs;
            asyncParams.params = OnStateChangedParams{
                    .atomId = atomTag, .oldState = oldState, .newState = newState};
            std::shared_ptr<AsyncToken> token = nullptr;
            token = sl->prepareForAsyncEvent(asyncParams);
            maybeExecuteAsync(
                    *mAsyncTaskQueue, sl->shouldRunAsync(),
                    [listener, primaryKey, asyncParams, token = std::move(token)]() {
                        if (auto sl = listener.promote()) {
                            const auto& params = std::get<OnStateChangedParams>(asyncParams.params);
                            sl->onStateChanged(asyncParams.elapsedTimestampNs, params.atomId,
                                               primaryKey, params.oldState, params.newState);
                        }
                    },
                    [listener, asyncParams]() {
                        if (auto sl = listener.promote()) {
                            sl->onPrepareForAsyncEventFailed(asyncParams);
                        }
                    });
        }
        return;
    }

    for (auto& listener : listeners) {
        auto sl = listener.promote();
        if (sl != nullptr) {
            sl->onStateChanged(eventTimeNs, atomTag, primaryKey, oldState, newState);
        }
    }
}

bool getStateFieldValueFromLogEvent(const LogEvent& event, FieldValue* output) {
    const std::optional<size_t>& exclusiveStateFieldIndex = event.getExclusiveStateFieldIndex();
    if (!exclusiveStateFieldIndex) {
        return false;
    }

    *output = event.getValues()[exclusiveStateFieldIndex.value()];
    return true;
}

int StateTracker::getListenersCount() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mListeners.size();
}

void StateTracker::createTimestampedState(const int64_t timestampNs) {
    std::lock_guard<std::mutex> lock(mMutex);
    TimestampedStateData& stateData = mTimestampedStateMap[timestampNs];
    if (stateData.refCount == 0) {
        // Copy all the dimensioned state values
        stateData.stateMap = mStateMap;
    }
    ++stateData.refCount;
}

void StateTracker::releaseTimestampedState(const int64_t timestampNs) {
    std::lock_guard<std::mutex> lock(mMutex);
    const auto it = mTimestampedStateMap.find(timestampNs);
    if (it != mTimestampedStateMap.end()) {
        if (--it->second.refCount == 0) {
            mTimestampedStateMap.erase(it);
        }
    }
}

bool StateTracker::updateStateForPrimaryKeyLocked(const HashableDimensionKey& primaryKey,
                                                  const FieldValue& newState, const bool nested,
                                                  FieldValue* oldState) {
    StateValueInfo& stateValueInfo = mStateMap[primaryKey];
    oldState->mField = mField;
    oldState->mValue.set(stateValueInfo.state);
    const int32_t oldStateValue = stateValueInfo.state;
    const int32_t newStateValue = newState.mValue.get<int32_t>();
    bool notify = false;

    if (!nested) {
        if (newStateValue != oldStateValue) {
            stateValueInfo.state = newStateValue;
            stateValueInfo.count = 1;
            notify = true;
        }
    } else {
        // Update state map for nested counting case.
        //
        // Nested counting is only allowed for binary state events such as ON/OFF or
        // ACQUIRE/RELEASE. For example, WakelockStateChanged might have the state
        // events: ON, ON, OFF. The state will still be ON until we see the same
        // number of OFF events as ON events.
        //
        // In atoms.proto, a state atom with nested counting enabled
        // must only have 2 states. There is no enforcement here of this requirement.
        // The atom must be logged correctly.
        if (newStateValue == kStateUnknown) {
            if (oldStateValue != kStateUnknown) {
                notify = true;
            }
        } else if (oldStateValue == kStateUnknown) {
            stateValueInfo.state = newStateValue;
            stateValueInfo.count = 1;
            notify = true;
        } else if (oldStateValue == newStateValue) {
            stateValueInfo.count++;
        } else if (--stateValueInfo.count == 0) {
            stateValueInfo.state = newStateValue;
            stateValueInfo.count = 1;
            notify = true;
        }
    }
    // Clear primary key entry from state map if state is now unknown.
    // stateValueInfo points to a value in mStateMap and should not be accessed after erasing
    // the entry
    if (newStateValue == kStateUnknown) {
        mStateMap.erase(primaryKey);
    }
    return notify;
}

std::vector<StateTracker::StateChangeNotification> StateTracker::handleResetLocked(
        int32_t resetToState) {
    std::vector<StateChangeNotification> notifications;
    FieldValue newState = FieldValue(mField, Value(resetToState));

    for (auto it = mStateMap.begin(); it != mStateMap.end();) {
        // 1. Save the current key and advance 'it' NOW, before any potential erasure.
        const HashableDimensionKey currentKey = it->first;
        ++it;

        // 2. Now we can safely call updateStateForPrimaryKeyLocked, which might erase the key
        StateChangeNotification n;
        n.primaryKey = currentKey;
        n.newState = newState;
        if (updateStateForPrimaryKeyLocked(currentKey, newState, /*nested=*/false, &n.oldState)) {
            notifications.push_back(n);
        }
    }
    return notifications;
}

}  // namespace statsd
}  // namespace os
}  // namespace android
