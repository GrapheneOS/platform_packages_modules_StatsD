/*
 * Copyright (C) 2020 The Android Open Source Project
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

#include <vector>

#include "anomaly/AlarmMonitor.h"
#include "anomaly/AlarmTracker.h"
#include "condition/ConditionTracker.h"
#include "config/ConfigMetadataProvider.h"
#include "external/StatsPullerManager.h"
#include "matchers/AtomMatchingTracker.h"
#include "metrics/MetricProducer.h"
#include "metrics_manager_util.h"
#include "state/StateManager.h"

namespace android {
namespace os {
namespace statsd {

// Helper functions for MetricsManager to update itself from a new StatsdConfig.
// *Note*: only updateStatsdConfig() should be called from outside this file.
// All other functions are intermediate steps, created to make unit testing easier.

// Recursive function to determine if a matcher needs to be updated.
// Invalid matchers may not have an update status set.
// input:
// [config]: the input StatsdConfig
// [matcher]: the current matcher to be updated
// [oldAtomMatchingTrackerMap]: matcher id to index mapping in the existing MetricsManager
// [oldAtomMatchingTrackers]: stores the existing AtomMatchingTrackers
// [allAtomMatcherMap]: matcher id to atom matcher mapping in the input StatsdConfig
// output:
// [matchersToUpdate]: map of the matcherId to update status of each matcher. The matcher status
// will
//                     be updated from UPDATE_UNKNOWN after this call.
// [cycleTracker]: intermediate param used during recursion.
// Returns nullopt if successful and InvalidConfigReason if not.
std::optional<InvalidConfigReason> determineMatcherUpdateStatus(
        const StatsdConfig& config, const AtomMatcher& matcher,
        const std::unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
        const std::vector<sp<AtomMatchingTracker>>& oldAtomMatchingTrackers,
        const std::unordered_map<int64_t, AtomMatcherValue>& allAtomMatcherMap,
        std::unordered_map<int64_t, UpdateStatus>& matchersToUpdate,
        std::unordered_set<int64_t>& cycleTracker);

// Updates the AtomMatchingTrackers.
// input:
// [config]: the input StatsdConfig
// [oldAtomMatchingTrackerMap]: existing matcher id to index mapping
// [oldAtomMatchingTrackers]: stores the existing AtomMatchingTrackers
// output:
// [allTagIdsToMatchersMap]: maps of tag ids to atom matchers
// [newAtomMatchingTrackerMap]: new matcher id to index mapping
// [newAtomMatchingTrackers]: stores the new AtomMatchingTrackers
// [replacedMatchers]: set of matcher ids that changed and have been replaced
// [invalidEntities]: a map of entity id to the reason why the entity is invalid
// Returns true is all atom matchers are valid.
bool updateAtomMatchingTrackers(
        const StatsdConfig& config, const sp<UidMap>& uidMap,
        const std::unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
        const std::vector<sp<AtomMatchingTracker>>& oldAtomMatchingTrackers,
        std::unordered_map<int, std::vector<int>>& allTagIdsToMatchersMap,
        std::unordered_map<int64_t, int>& newAtomMatchingTrackerMap,
        std::vector<sp<AtomMatchingTracker>>& newAtomMatchingTrackers,
        std::set<int64_t>& replacedMatchers,
        std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities);

// Recursive function to determine if a condition needs to be updated.
// Invalid conditions may not have an update status set.
// input:
// [config]: the input StatsdConfig
// [predicate]: the predicate to be updated
// [oldConditionTrackerMap]: condition id to index mapping in the existing MetricsManager
// [oldConditionTrackers]: stores the existing ConditionTrackers
// [allConditionsMap]: condition id to predicate mapping in the input StatsdConfig
// [replacedMatchers]: set of replaced matcher ids. conditions using these matchers must be replaced
// output:
// [conditionsToUpdate]: vector of the update status of each condition. The conditionIdx index will
//                       be updated from UPDATE_UNKNOWN after this call.
// [cycleTracker]: intermediate param used during recursion.
// Returns nullopt if successful and InvalidConfigReason if not.
std::optional<InvalidConfigReason> determineConditionUpdateStatus(
        const StatsdConfig& config, const Predicate& predicate,
        const std::unordered_map<int64_t, int>& oldConditionTrackerMap,
        const std::vector<sp<ConditionTracker>>& oldConditionTrackers,
        const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
        const std::set<int64_t>& replacedMatchers,
        std::unordered_map<int64_t, UpdateStatus>& conditionsToUpdate,
        std::unordered_set<int64_t>& cycleTracker);

// Updates ConditionTrackers
// input:
// [config]: the input config
// [atomMatchingTrackerMap]: AtomMatchingTracker name to index mapping from previous step.
// [replacedMatchers]: ids of replaced matchers. conditions depending on these must also be replaced
// [oldConditionTrackerMap]: existing matcher id to index mapping
// [oldConditionTrackers]: stores the existing ConditionTrackers
// output:
// [newConditionTrackerMap]: new condition id to index mapping
// [newConditionTrackers]: stores the sp to all the ConditionTrackers
// [trackerToConditionMap]: contains the mapping from the index of an atom matcher
//                          to indices of condition trackers that use the matcher
// [conditionCache]: stores the current conditions for each ConditionTracker
// [replacedConditions]: set of condition ids that have changed and have been replaced
// [allConditionsMap]: map of condition id to the condition proto and tracker. used for downstream
// processing.
// [invalidEntities]: a map of entity id to the reason why the entity is invalid Returns
// whether all conditions were valid.
bool updateConditions(const ConfigKey& key, const StatsdConfig& config,
                      const std::unordered_map<int64_t, int>& atomMatchingTrackerMap,
                      const std::set<int64_t>& replacedMatchers,
                      const std::unordered_map<int64_t, int>& oldConditionTrackerMap,
                      const std::vector<sp<ConditionTracker>>& oldConditionTrackers,
                      std::unordered_map<int64_t, int>& newConditionTrackerMap,
                      std::vector<sp<ConditionTracker>>& newConditionTrackers,
                      std::unordered_map<int, std::vector<int>>& trackerToConditionMap,
                      std::vector<ConditionState>& conditionCache,
                      std::set<int64_t>& replacedConditions,
                      std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
                      std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities);

// Updates StateTrackers using the State protos in the new config.
// Identifies which states were preserved, replaced, or added.
// input:
// [key]: the config key that this config belongs to
// [config]: the input config
// [uidMap]: the uid map
// [oldStateProtoHashes]: map of state id to the hash of the State proto from the old config
// [globalStateManager]: the global state manager
// [scopedStateManager]: the scoped state manager
// output:
// [newStateIdToInfoMap]: consolidated map containing all state information for each state id
// [newStateProtoHashes]: contains a map of state id to the hash of the State proto from the config
// [replacedStates]: set of state ids that have changed and have been replaced
// [invalidEntities]: map of entity id to the reason why it is invalid.
// Returns true if all states are valid.
bool updateStates(const ConfigKey& key, const StatsdConfig& config, const sp<UidMap>& uidMap,
                  const std::map<int64_t, uint64_t>& oldStateProtoHashes,
                  const sp<StateManager>& globalStateManager,
                  const sp<StateManager>& scopedStateManager,
                  std::unordered_map<int64_t, SlicedStateInfo>& newStateIdToInfoMap,
                  std::map<int64_t, uint64_t>& newStateProtoHashes,
                  std::set<int64_t>& replacedStates,
                  std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities);

// Function to determine the update status (preserve/replace/new) of all metrics in the config.
// Invalid metrics may not have an update status set.
// [config]: the input StatsdConfig
// [oldMetricProducerMap]: metric id to index mapping in the existing MetricsManager
// [oldMetricProducers]: stores the existing MetricProducers
// [allMetricActivations]: map of metric id to its metric activation from the config.
// [replacedMatchers]: set of replaced matcher ids. metrics using these matchers must be replaced
// [replacedConditions]: set of replaced conditions. metrics using these conditions must be replaced
// [replacedStates]: set of replaced state ids. metrics using these states must be replaced
// output:
// [metricsToUpdate]: update status of each metric. Will be changed from UPDATE_UNKNOWN
// Returns whether all metrics have successfully retrieved its update status
bool determineAllMetricUpdateStatuses(
        const StatsdConfig& config, const std::unordered_map<int64_t, int>& oldMetricProducerMap,
        const std::vector<sp<MetricProducer>>& oldMetricProducers,
        const std::unordered_map<int64_t, int>& metricToActivationMap,
        const std::set<int64_t>& replacedMatchers, const std::set<int64_t>& replacedConditions,
        const std::set<int64_t>& replacedStates,
        std::unordered_map<int64_t, UpdateStatus>& metricsToUpdate,
        std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities);

// Update MetricProducers.
// input:
// [key]: the config key that this config belongs to
// [config]: the input config
// [timeBaseNs]: start time base for all metrics
// [currentTimeNs]: time of the config update
// [atomMatchingTrackerMap]: AtomMatchingTracker name to index mapping from previous step.
// [replacedMatchers]: ids of replaced matchers. Metrics depending on these must also be replaced
// [allAtomMatchingTrackers]: stores the sp of the atom matchers.
// [conditionTrackerMap]: condition name to index mapping
// [replacedConditions]: set of condition ids that have changed and have been replaced
// [newStateIdToInfoMap]: consolidated map containing all state information for each state id
// [allConditionsMap]: map of condition id to the condition proto and tracker. Used to update
// duration metrics.
// output:
// [allMetricProducers]: contains the list of sp to the MetricProducers
// created.
// [conditionToMetricMap]: contains the mapping from condition tracker index to
//                          the list of MetricProducer index
// [trackerToMetricMap]: contains the mapping from log tracker to MetricProducer index.
// [invalidEntities]: map of entity id to the reason why it is invalid.
// Returns whether all metrics are valid
bool updateMetrics(const ConfigKey& key, const StatsdConfig& config, int64_t timeBaseNs,
                   const int64_t currentTimeNs, const sp<StatsPullerManager>& pullerManager,
                   const sp<StateManager>& globalStateManager,
                   const sp<StateManager>& scopedStateManager,
                   const std::unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
                   const std::unordered_map<int64_t, int>& newAtomMatchingTrackerMap,
                   const std::set<int64_t>& replacedMatchers,
                   const std::vector<sp<AtomMatchingTracker>>& allAtomMatchingTrackers,
                   const std::unordered_map<int64_t, int>& conditionTrackerMap,
                   const std::set<int64_t>& replacedConditions,
                   std::vector<sp<ConditionTracker>>& allConditionTrackers,
                   const std::vector<ConditionState>& initialConditionCache,
                   const std::unordered_map<int64_t, SlicedStateInfo>& newStateIdToInfoMap,
                   const std::set<int64_t>& replacedStates,
                   const std::unordered_map<int64_t, int>& oldMetricProducerMap,

                   const std::vector<sp<MetricProducer>>& oldMetricProducers,
                   const wp<ConfigMetadataProvider> configMetadataProvider,
                   const std::unordered_map<int64_t, ConditionProtoAndTracker>& allConditionsMap,
                   std::unordered_map<int64_t, int>& newMetricProducerMap,
                   std::vector<sp<MetricProducer>>& newMetricProducers,
                   std::unordered_map<int, std::vector<int>>& conditionToMetricMap,
                   std::unordered_map<int, std::vector<int>>& trackerToMetricMap,
                   std::set<int64_t>& noReportMetricIds,
                   std::unordered_map<int, std::vector<int>>& activationAtomTrackerToMetricMap,
                   std::unordered_map<int, std::vector<int>>& deactivationAtomTrackerToMetricMap,
                   std::vector<int>& metricsWithActivation, std::set<int64_t>& replacedMetrics,
                   std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities,
                   AsyncTaskQueue& asyncTaskQueue);

// Function to determine the update status (preserve/replace/new) of an alert.
// [alert]: the input Alert
// [oldAlertTrackerMap]: alert id to index mapping in the existing MetricsManager
// [oldAnomalyTrackers]: stores the existing AnomalyTrackers
// [replacedMetrics]: set of replaced metric ids. alerts using these metrics must be replaced
// output:
// [updateStatus]: update status of the alert. Will be changed from UPDATE_UNKNOWN
// Returns nullopt if successful and InvalidConfigReason if not.
std::optional<InvalidConfigReason> determineAlertUpdateStatus(
        const Alert& alert, const std::unordered_map<int64_t, int>& oldAlertTrackerMap,
        const std::vector<sp<AnomalyTracker>>& oldAnomalyTrackers,
        const std::set<int64_t>& replacedMetrics, UpdateStatus& updateStatus);

// Update MetricProducers.
// input:
// [config]: the input config
// [currentTimeNs]: time of the config update
// [metricProducerMap]: metric id to index mapping in the new config
// [replacedMetrics]: set of metric ids that have changed and were replaced
// [oldAlertTrackerMap]: alert id to index mapping in the existing MetricsManager.
// [oldAnomalyTrackers]: stores the existing AnomalyTrackers
// [anomalyAlarmMonitor]: AlarmMonitor used for duration metric anomaly detection
// [allMetricProducers]: stores the sp of the metric producers, AnomalyTrackers need to be added.
// output:
// [newAlertTrackerMap]: mapping of alert id to index in the new config
// [newAnomalyTrackers]: contains the list of sp to the AnomalyTrackers created.
// [invalidEntities]: map of entity id to the reason why it is invalid.
// Returns whether all alerts are valid.
bool updateAlerts(const StatsdConfig& config, int64_t currentTimeNs,
                  const std::unordered_map<int64_t, int>& metricProducerMap,
                  const std::set<int64_t>& replacedMetrics,
                  const std::unordered_map<int64_t, int>& oldAlertTrackerMap,
                  const std::vector<sp<AnomalyTracker>>& oldAnomalyTrackers,
                  const sp<AlarmMonitor>& anomalyAlarmMonitor,
                  std::vector<sp<MetricProducer>>& allMetricProducers,
                  std::unordered_map<int64_t, int>& newAlertTrackerMap,
                  std::vector<sp<AnomalyTracker>>& newAnomalyTrackers,
                  std::unordered_map<InvalidEntityKey, InvalidConfigReason>& invalidEntities);

// Updates the existing MetricsManager from a new StatsdConfig.
// Parameters are the members of MetricsManager. See MetricsManager for declaration.
std::unordered_map<InvalidEntityKey, InvalidConfigReason> updateStatsdConfig(
        const ConfigKey& key, const StatsdConfig& config, const sp<UidMap>& uidMap,
        const sp<StatsPullerManager>& pullerManager, const sp<AlarmMonitor>& anomalyAlarmMonitor,
        const sp<AlarmMonitor>& periodicAlarmMonitor, const sp<StateManager>& globalStateManager,
        const sp<StateManager>& scopedStateManager, int64_t timeBaseNs, const int64_t currentTimeNs,
        const std::vector<sp<AtomMatchingTracker>>& oldAtomMatchingTrackers,
        const std::unordered_map<int64_t, int>& oldAtomMatchingTrackerMap,
        const std::vector<sp<ConditionTracker>>& oldConditionTrackers,
        const std::unordered_map<int64_t, int>& oldConditionTrackerMap,
        const std::vector<sp<MetricProducer>>& oldMetricProducers,
        const std::unordered_map<int64_t, int>& oldMetricProducerMap,
        const std::vector<sp<AnomalyTracker>>& oldAnomalyTrackers,
        const std::unordered_map<int64_t, int>& oldAlertTrackerMap,
        const std::map<int64_t, uint64_t>& oldStateProtoHashes,
        const wp<ConfigMetadataProvider> configMetadataProvider,
        std::unordered_map<int, std::vector<int>>& allTagIdsToMatchersMap,
        std::vector<sp<AtomMatchingTracker>>& newAtomMatchingTrackers,
        std::unordered_map<int64_t, int>& newAtomMatchingTrackerMap,
        std::vector<sp<ConditionTracker>>& newConditionTrackers,
        std::unordered_map<int64_t, int>& newConditionTrackerMap,
        std::vector<sp<MetricProducer>>& newMetricProducers,
        std::unordered_map<int64_t, int>& newMetricProducerMap,
        std::vector<sp<AnomalyTracker>>& newAlertTrackers,
        std::unordered_map<int64_t, int>& newAlertTrackerMap,
        std::vector<sp<AlarmTracker>>& newPeriodicAlarmTrackers,
        std::unordered_map<int, std::vector<int>>& conditionToMetricMap,
        std::unordered_map<int, std::vector<int>>& trackerToMetricMap,
        std::unordered_map<int, std::vector<int>>& trackerToConditionMap,
        std::unordered_map<int, std::vector<int>>& activationTrackerToMetricMap,
        std::unordered_map<int, std::vector<int>>& deactivationTrackerToMetricMap,
        std::vector<int>& metricsWithActivation, std::map<int64_t, uint64_t>& newStateProtoHashes,
        std::set<int64_t>& noReportMetricIds, AsyncTaskQueue& asyncTaskQueue);

}  // namespace statsd
}  // namespace os
}  // namespace android
