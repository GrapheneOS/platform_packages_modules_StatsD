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

#include <utils/LightRefBase.h>
#include <utils/StrongPointer.h>

#include <cstdint>
#include <flat_map>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>

#include "FieldValue.h"
#include "HashableDimensionKey.h"
#include "async/AsyncTaskQueue.h"
#include "logd/LogEvent.h"
#include "packages/UidMap.h"
#include "src/statsd_config.pb.h"
#include "state/StateListener.h"

namespace android {
namespace os {
namespace statsd {

const int32_t kStateUnknown = -1;

struct StateMetadata {
    Matcher stateField;
    std::vector<Matcher> primaryFields;
    int32_t defaultState = kStateUnknown;
    int32_t resetTriggerState = kStateUnknown;
    bool nested = false;
};

class StateTracker : public LightRefBase<StateTracker> {
public:
    StateTracker(int32_t atomId, const std::optional<StateMetadata>& metadata,
                 const std::optional<StateMatcherInfo>& matcherInfo, const sp<UidMap>& uidMap,
                 const sp<AsyncTaskQueue>& asyncTaskQueue);

    virtual ~StateTracker() = default;

    // Updates state map and notifies all listeners if a state change occurs.
    // Checks if a state change has occurred by getting the state value from
    // the log event and comparing the old and new states.
    void onLogEvent(const LogEvent& event);

    void onLogEventLost(DataCorruptedReason reason);

    // Adds new listeners to set of StateListeners. If a listener is already
    // registered, it is ignored.
    void registerListener(const wp<StateListener>& listener);

    void unregisterListener(const wp<StateListener>& listener);

    // The output is a FieldValue object that has mStateField as the field and
    // the original state value (found using the given query key) as the value.
    //
    // If the key isn't mapped to a state or the key size doesn't match the
    // number of primary fields, the output value is set to kStateUnknown.
    FieldValue getStateValue(const HashableDimensionKey& queryKey) const;

    // Same as above, but queries from an older timestamp.
    // Note: The timestamp must have been previous stored via a call to #createTimestampedState().
    FieldValue getStateValue(const HashableDimensionKey& queryKey, int64_t timestampNs) const;

    inline const std::optional<StateMatcherInfo>& getMatcherInfo() const {
        return mMatcherInfo;
    }

    int getListenersCount() const;

    void createTimestampedState(const int64_t timestampNs);

    void releaseTimestampedState(const int64_t timestampNs);

private:
    const std::optional<StateMatcherInfo> mMatcherInfo;

    const sp<UidMap> mUidMap;
    sp<AsyncTaskQueue> mAsyncTaskQueue;

    struct StateValueInfo {
        int32_t state = kStateUnknown;  // state value
        int count = 0;                  // nested count (only used for binary states)
    };

    struct StateChangeNotification {
        HashableDimensionKey primaryKey;
        FieldValue oldState;
        FieldValue newState;
    };

    using InternalStateMap = std::unordered_map<HashableDimensionKey, StateValueInfo>;

    struct TimestampedStateData {
        InternalStateMap stateMap;
        int32_t refCount = 0;
    };

    Field mField;

    const std::optional<StateMetadata> mMetadata;

    // Maps primary key to state value info
    InternalStateMap mStateMap;

    // Map of historical state value info. Used for asynchronous pullers
    std::flat_map<int64_t, TimestampedStateData> mTimestampedStateMap;

    // Set of all StateListeners (objects listening for state changes)
    std::set<wp<StateListener>> mListeners;

    // Clears the state value mapped to the given primary key by setting it to kStateUnknown.
    bool clearStateForPrimaryKeyLocked(const HashableDimensionKey& primaryKey,
                                       StateChangeNotification* notification);

    // Notify registered state listeners of state change. Does not acquire lock.
    void notifyListeners(const std::set<wp<StateListener>>& listeners, const int32_t atomTag,
                         const int64_t eventTimeNs, const HashableDimensionKey& primaryKey,
                         const FieldValue& oldState, const FieldValue& newState);

    // Update the StateMap based on the received state value.
    bool updateStateForPrimaryKeyLocked(const HashableDimensionKey& primaryKey,
                                        const FieldValue& newState, const bool nested,
                                        FieldValue* oldState);

    std::vector<StateChangeNotification> handleResetLocked(int32_t resetToState);

    FieldValue getStateValueLocked(
            const HashableDimensionKey& queryKey,
            const std::unordered_map<HashableDimensionKey, StateValueInfo>& stateMap) const;

    mutable std::mutex mMutex;
};

bool getStateFieldValueFromLogEvent(const LogEvent& event, FieldValue* output);

}  // namespace statsd
}  // namespace os
}  // namespace android
