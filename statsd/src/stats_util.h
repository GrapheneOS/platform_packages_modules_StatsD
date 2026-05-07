/*
 * Copyright (C) 2017 The Android Open Source Project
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

#pragma once

#include <android-modules-utils/sdk_level.h>
#include <async/AsyncTask.h>
#include <async/AsyncTaskQueue.h>
#include <com_android_os_statsd_flags.h>
#include <utils/RefBase.h>

#include <map>
#include <unordered_map>

#include "HashableDimensionKey.h"

namespace android {
namespace os {
namespace statsd {

class StateTracker;

// Possible update states for a component. PRESERVE means we should keep the existing one.
// REPLACE means we should create a new one because the existing one changed
// NEW means we should create a new one because one does not currently exist.
enum UpdateStatus {
    UPDATE_UNKNOWN = 0,
    UPDATE_PRESERVE = 1,
    UPDATE_REPLACE = 2,
    UPDATE_NEW = 3,
};

enum InvalidEntityType {
    INVALID_ENTITY_TYPE_UNKNOWN = 0,
    INVALID_ENTITY_TYPE_MATCHER = 1,
    INVALID_ENTITY_TYPE_PREDICATE = 2,
    INVALID_ENTITY_TYPE_STATE = 3,
    INVALID_ENTITY_TYPE_CONFIG = 4,
    INVALID_ENTITY_TYPE_METRIC = 5,
    INVALID_ENTITY_TYPE_ALERT = 7,
    INVALID_ENTITY_TYPE_SUBSCRIPTION = 8,
    INVALID_ENTITY_TYPE_ALARM = 9,
    INVALID_ENTITY_TYPE_STATE_METADATA = 10,
};

struct InvalidEntityKey {
    int64_t id;
    InvalidEntityType entityType;

    bool operator==(const InvalidEntityKey& other) const {
        return id == other.id && entityType == other.entityType;
    }
};

const HashableDimensionKey DEFAULT_DIMENSION_KEY = HashableDimensionKey();
const MetricDimensionKey DEFAULT_METRIC_DIMENSION_KEY = MetricDimensionKey();

typedef std::map<int64_t, HashableDimensionKey> ConditionKey;

struct StateMatcherInfo {
    uint64_t matcherHash;
    SimpleAtomMatcher atomMatcher;

    inline bool operator==(const StateMatcherInfo& other) const {
        return matcherHash == other.matcherHash;
    }
};

struct StateInfo {
    // The StateTracker that tracks the state atom.
    sp<StateTracker> tracker;

    // The matcher info for this state.
    std::optional<StateMatcherInfo> matcherInfo;

    // Maps state values to group_ids (<value, group_id>).
    std::unordered_map<int, int64_t> groupMap;

    // Matchers for "what" fields in MetricStateLinks.
    std::vector<Matcher> metricFields;

    // Matchers for "state" fields in MetricStateLinks.
    std::vector<Matcher> stateFields;
};

using StateInfoMap = std::map<int32_t, StateInfo>;

typedef std::unordered_map<MetricDimensionKey, double> DimToValMap;

using ConditionLinks = google::protobuf::RepeatedPtrField<MetricConditionLink>;

using StateLinks = google::protobuf::RepeatedPtrField<MetricStateLink>;

using BinStarts = std::vector<float>;

struct Empty {};

inline bool isAtLeastS() {
    const static bool isAtLeastS = android::modules::sdklevel::IsAtLeastS();
    return isAtLeastS;
}

inline bool isAtLeastU() {
    const static bool isAtLeastU = android::modules::sdklevel::IsAtLeastU();
    return isAtLeastU;
}

inline bool isAtLeastB() {
    const static bool isAtLeastB = android::modules::sdklevel::IsAtLeastB();
    return isAtLeastB;
}

inline bool isAtLeastC() {
    const static bool isAtLeastC = android::modules::sdklevel::IsAtLeastC();
    return isAtLeastC;
}

inline bool shouldKeepRandomSample(int samplingPercentage) {
    return (rand() % (100) + 1) <= samplingPercentage;
}

// Generic lambda visitor to be used for std::variant
template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;

}  // namespace statsd
}  // namespace os
}  // namespace android

template <>
struct std::hash<android::os::statsd::InvalidEntityKey> {
    std::size_t operator()(const android::os::statsd::InvalidEntityKey& invalidEntityKey) const {
        android::hash_t hash = 0;
        hash = android::JenkinsHashMix(hash, android::hash_type((int64_t)invalidEntityKey.id));
        hash = android::JenkinsHashMix(hash, android::hash_type((int)invalidEntityKey.entityType));
        return android::JenkinsHashWhiten(hash);
    }
};
