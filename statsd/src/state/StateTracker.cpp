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

    // Parse State information using mMetadata if present or from LogEvent annotations.
    // If mMetadata is present, all information is parsed using it and LogEvent annotations are not
    // used as a fallback.
    HashableDimensionKey primaryKey;
    FieldValue newState;

    if (mMetadata.has_value()) {
        if (mMatcherInfo.has_value()) {
            filterValuesReduced(mMetadata->primaryFields, event.getValues(),
                                mMatcherInfo->atomMatcher, &primaryKey);
        } else {
            filterValues(mMetadata->primaryFields, event.getValues(), &primaryKey);
        }

        if (!filterValues(mMetadata->stateField, event.getValues(), &newState) ||
            newState.mValue.getType() != INT) {
            ALOGE("StateTracker error extracting state using matcher from config for atom ID %d.",
                  event.GetTagId());
            clearStateForPrimaryKey(eventTimeNs, primaryKey);
            return;
        }
    } else {
        if (mMatcherInfo.has_value()) {
            filterPrimaryKeyReduced(event.getValues(), mMatcherInfo->atomMatcher, &primaryKey);
        } else {
            filterPrimaryKey(event.getValues(), &primaryKey);
        }

        if (!getStateFieldValueFromLogEvent(event, &newState) || newState.mValue.getType() != INT) {
            ALOGE("StateTracker error extracting state from log event %d. "
                  "Missing exclusive state field.",
                  event.GetTagId());
            clearStateForPrimaryKey(eventTimeNs, primaryKey);
            return;
        }
    }

    mField.setField(newState.mField.getField());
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
        handleReset(eventTimeNs, FieldValue(mField, Value(resetToState)));
        return;
    }

    const bool nested =
            mMetadata.has_value() ? mMetadata->nested : newState.mAnnotations.isNested();
    updateStateForPrimaryKey(eventTimeNs, primaryKey, newState, nested, mStateMap[primaryKey]);
}

void StateTracker::onLogEventLost(DataCorruptedReason reason) {
    // notify listeners about lost state event

    for (const auto& l : mListeners) {
        auto sl = l.promote();
        if (sl != nullptr) {
            sl->onStateEventLost(mField.getTag(), reason);
        }
    }
}

void StateTracker::registerListener(const wp<StateListener>& listener) {
    mListeners.insert(listener);
}

void StateTracker::unregisterListener(const wp<StateListener>& listener) {
    mListeners.erase(listener);
}

FieldValue StateTracker::getStateValue(const HashableDimensionKey& queryKey) const {
    return getStateValue(queryKey, mStateMap);
}

FieldValue StateTracker::getStateValue(const HashableDimensionKey& queryKey,
                                       int64_t timestampNs) const {
    const auto& it = mTimestampedStateMap.find(timestampNs);
    if (it == mTimestampedStateMap.end()) {
        return FieldValue(mField, kStateUnknown);
    }
    return getStateValue(queryKey, it->second.stateMap);
}

FieldValue StateTracker::getStateValue(
        const HashableDimensionKey& queryKey,
        const std::unordered_map<HashableDimensionKey, StateValueInfo>& stateMap) const {
    if (const auto it = stateMap.find(queryKey); it != stateMap.end()) {
        return FieldValue(mField, it->second.state);
    }
    VLOG("StateTracker did not find state value for query key %s", queryKey.toString().c_str());

    return FieldValue(mField, kStateUnknown);
}

void StateTracker::handleReset(const int64_t eventTimeNs, const FieldValue& newState) {
    VLOG("StateTracker handle reset");
    for (auto& [primaryKey, stateValueInfo] : mStateMap) {
        updateStateForPrimaryKey(eventTimeNs, primaryKey, newState,
                                 false /* nested; treat this state change as not nested */,
                                 stateValueInfo);
    }
}

void StateTracker::clearStateForPrimaryKey(const int64_t eventTimeNs,
                                           const HashableDimensionKey& primaryKey) {
    VLOG("StateTracker clear state for primary key");
    const std::unordered_map<HashableDimensionKey, StateValueInfo>::iterator it =
            mStateMap.find(primaryKey);

    // If there is no entry for the primaryKey in mStateMap, then the state is already
    // kStateUnknown.
    const FieldValue state(mField, Value(kStateUnknown));
    if (it != mStateMap.end()) {
        updateStateForPrimaryKey(eventTimeNs, primaryKey, state,
                                 false /* nested; treat this state change as not nested */,
                                 it->second);
    }
}

void StateTracker::updateStateForPrimaryKey(const int64_t eventTimeNs,
                                            const HashableDimensionKey& primaryKey,
                                            const FieldValue& newState, const bool nested,
                                            StateValueInfo& stateValueInfo) {
    FieldValue oldState;
    oldState.mField = mField;
    oldState.mValue.set(stateValueInfo.state);
    const int32_t oldStateValue = stateValueInfo.state;
    const int32_t newStateValue = newState.mValue.get<int32_t>();

    // Update state map and notify listeners if state has changed.
    // Every state event triggers a state overwrite.
    if (!nested) {
        if (newStateValue != oldStateValue) {
            stateValueInfo.state = newStateValue;
            stateValueInfo.count = 1;
            notifyListeners(eventTimeNs, primaryKey, oldState, newState);
        }

    // Update state map for nested counting case.
    //
    // Nested counting is only allowed for binary state events such as ON/OFF or
    // ACQUIRE/RELEASE. For example, WakelockStateChanged might have the state
    // events: ON, ON, OFF. The state will still be ON until we see the same
    // number of OFF events as ON events.
    //
    // In atoms.proto, a state atom with nested counting enabled
    // must only have 2 states. There is no enforcemnt here of this requirement.
    // The atom must be logged correctly.
    } else if (newStateValue == kStateUnknown) {
        if (oldStateValue != kStateUnknown) {
            notifyListeners(eventTimeNs, primaryKey, oldState, newState);
        }
    } else if (oldStateValue == kStateUnknown) {
        stateValueInfo.state = newStateValue;
        stateValueInfo.count = 1;
        notifyListeners(eventTimeNs, primaryKey, oldState, newState);
    } else if (oldStateValue == newStateValue) {
        stateValueInfo.count++;
    } else if (--stateValueInfo.count == 0) {
        stateValueInfo.state = newStateValue;
        stateValueInfo.count = 1;
        notifyListeners(eventTimeNs, primaryKey, oldState, newState);
    }

    // Clear primary key entry from state map if state is now unknown.
    // stateValueInfo points to a value in mStateMap and should not be accessed after erasing the
    // entry
    if (newStateValue == kStateUnknown) {
        mStateMap.erase(primaryKey);
    }
}

void StateTracker::notifyListeners(const int64_t eventTimeNs,
                                   const HashableDimensionKey& primaryKey,
                                   const FieldValue& oldState, const FieldValue& newState) {
    if (flags::async_pulls()) {
        int32_t atomTag = mField.getTag();
        for (auto& listener : mListeners) {
            auto sl = listener.promote();
            if (sl == nullptr) {
                continue;
            }
            PrepareAsyncParams asyncParams;
            asyncParams.elapsedTimestampNs = eventTimeNs;
            asyncParams.params = OnStateChangedParams{
                    .atomId = atomTag, .oldState = oldState, .newState = newState};
            bool snapshotted = sl->prepareForAsyncEvent(asyncParams);
            std::shared_ptr<AsyncToken> token = nullptr;
            if (snapshotted) {
                token = std::make_shared<AsyncToken>(sl, eventTimeNs);
            }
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

    for (auto& listener : mListeners) {
        auto sl = listener.promote();
        if (sl != nullptr) {
            sl->onStateChanged(eventTimeNs, mField.getTag(), primaryKey, oldState, newState);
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

void StateTracker::createTimestampedState(const int64_t timestampNs) {
    TimestampedStateData& stateData = mTimestampedStateMap[timestampNs];
    if (stateData.refCount == 0) {
        // Copy all the dimensioned state values
        stateData.stateMap = mStateMap;
    }
    ++stateData.refCount;
}

void StateTracker::releaseTimestampedState(const int64_t timestampNs) {
    const auto& it = mTimestampedStateMap.find(timestampNs);
    if (it != mTimestampedStateMap.end()) {
        if (--it->second.refCount == 0) {
            mTimestampedStateMap.erase(it);
        }
    }
}

}  // namespace statsd
}  // namespace os
}  // namespace android
