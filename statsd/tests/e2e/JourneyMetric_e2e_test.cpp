// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "src/StatsLogProcessor.h"
#include "src/stats_log_util.h"
#include "tests/statsd_test_util.h"

namespace android {
namespace os {
namespace statsd {

#ifdef __ANDROID__

class JourneyMetricE2eTest : public ::testing::Test {
protected:
    void SetUp() override {
        StatsdStats::getInstance().reset();
    }
    void TearDown() override {
        StatsdStats::getInstance().reset();
    }

    StatsdConfig createMultipleEventBoundsConfig(
            int64_t metricId,
            std::optional<JourneyMetric::MultipleEventBounds> eventBounds = std::nullopt) {
        StatsdConfig config;
        config.set_id(11111);

        AtomMatcher startMatcher =
                CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
        *config.add_atom_matcher() = startMatcher;

        AtomMatcher interMatcher = CreateBatteryStateUsbMatcher();
        *config.add_atom_matcher() = interMatcher;

        AtomMatcher endMatcher = CreateSimpleAtomMatcher("BleScanResultReceivedMatcher",
                                                         util::BLE_SCAN_RESULT_RECEIVED);
        *config.add_atom_matcher() = endMatcher;

        JourneyMetric* journeyMetric = config.add_journey_metric();
        journeyMetric->set_id(metricId);
        if (eventBounds.has_value()) {
            journeyMetric->set_event_bounds(*eventBounds);
        }

        // Start
        JourneyStartEvent* start = journeyMetric->mutable_start();
        start->set_matcher_id(startMatcher.id());
        *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});  // uid

        // Intermediary
        JourneyLinkedEvent* inter = journeyMetric->add_intermediary();
        inter->set_matcher_id(interMatcher.id());

        // End
        JourneyLinkedEvent* end = journeyMetric->mutable_end();
        end->set_matcher_id(endMatcher.id());
        JourneyEventLink* link = end->mutable_link();
        *link->mutable_fields_in_event() =
                CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});
        *link->mutable_fields_in_start() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

        return config;
    }

    void assertBadValueTypeAndNoJourneyReports(StatsLogProcessor& processor, const ConfigKey& key,
                                               int64_t metricId, uint64_t dumpTimeNs) {
        StatsdStatsReport statsReport = getStatsdStatsReport();
        ASSERT_EQ(statsReport.atom_metric_stats_size(), 1);
        const auto& atomStats = statsReport.atom_metric_stats(0);
        EXPECT_EQ(atomStats.metric_id(), metricId);
        EXPECT_EQ(atomStats.bad_value_type(), 1);

        ConfigMetricsReportList reports;
        std::vector<uint8_t> buffer;
        processor.onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
        ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
        ASSERT_EQ(reports.reports_size(), 1);
        EXPECT_FALSE(reports.reports(0).metrics(0).has_journey_metrics());
    }

    StatsdConfig createEventLimitConfig(int64_t metricId, int maxEvents,
                                        bool hasRequiredEvent = false) {
        StatsdConfig config;
        config.set_id(11111);

        AtomMatcher startMatcher =
                CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
        *config.add_atom_matcher() = startMatcher;

        AtomMatcher interMatcher =
                hasRequiredEvent ? CreateBatteryStateUsbMatcher()
                                 : CreateSimpleAtomMatcher("BleScanResultReceivedMatcher",
                                                           util::BLE_SCAN_RESULT_RECEIVED);
        *config.add_atom_matcher() = interMatcher;

        AtomMatcher endMatcher =
                CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
        *config.add_atom_matcher() = endMatcher;

        JourneyMetric* journeyMetric = config.add_journey_metric();
        journeyMetric->set_id(metricId);
        journeyMetric->set_max_events_per_journey(maxEvents);

        journeyMetric->mutable_start()->set_matcher_id(startMatcher.id());
        journeyMetric->mutable_start()->mutable_output_filter();

        JourneyLinkedEvent* inter = journeyMetric->add_intermediary();
        inter->set_matcher_id(interMatcher.id());
        inter->mutable_output_filter()->set_include_all(true);

        if (hasRequiredEvent) {
            AtomMatcher reqMatcher = CreateSimpleAtomMatcher("BleScanResultReceivedMatcher",
                                                             util::BLE_SCAN_RESULT_RECEIVED);
            *config.add_atom_matcher() = reqMatcher;

            OrJourneyEventGroup* reqGroup = journeyMetric->add_and_required_groups();
            JourneyLinkedEvent* reqEvent = reqGroup->add_events();
            reqEvent->set_matcher_id(reqMatcher.id());
            reqEvent->mutable_output_filter()->set_include_all(true);
        }

        journeyMetric->mutable_end()->set_matcher_id(endMatcher.id());
        journeyMetric->mutable_end()->mutable_output_filter();

        return config;
    }

    std::optional<Journey> dumpSingleJourney(StatsLogProcessor& processor, const ConfigKey& key,
                                             uint64_t dumpTimeNs, int64_t metricId) {
        ConfigMetricsReportList reports;
        std::vector<uint8_t> buffer;
        processor.onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
        if (!reports.ParseFromArray(&buffer[0], buffer.size())) {
            ADD_FAILURE() << "Failed to parse ConfigMetricsReportList";
            return std::nullopt;
        }
        if (reports.reports_size() != 1 || reports.reports(0).metrics_size() != 1) {
            ADD_FAILURE() << "Unexpected reports or metrics size";
            return std::nullopt;
        }
        const auto& metricReport = reports.reports(0).metrics(0);
        if (metricReport.metric_id() != metricId || !metricReport.has_journey_metrics()) {
            ADD_FAILURE() << "Missing journey metrics report for metric " << metricId;
            return std::nullopt;
        }
        if (metricReport.journey_metrics().data_size() != 1 ||
            metricReport.journey_metrics().data(0).journeys_size() != 1) {
            ADD_FAILURE() << "Unexpected journey data size";
            return std::nullopt;
        }
        return metricReport.journey_metrics().data(0).journeys(0);
    }
};

TEST_F(JourneyMetricE2eTest, TestOutputSettingsAndIntermediaries) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher interMatcher1 =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = interMatcher1;

    AtomMatcher interMatcher2 = CreateBatteryStateUsbMatcher();
    *config.add_atom_matcher() = interMatcher2;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(1);

    // Start: DETAILED with omit_fields filter (omit field 3: process_name, keeping
    // field 1: uid and field 2: event_type string)
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    FieldFilter* startFilter = start->mutable_output_filter();
    *startFilter->mutable_omit_fields() = CreateDimensions(util::APP_CRASH_OCCURRED, {3});

    // Intermediary 1: DETAILED full atom (include_all = true)
    JourneyLinkedEvent* inter1 = journeyMetric->add_intermediary();
    inter1->set_matcher_id(interMatcher1.id());
    inter1->mutable_output_filter()->set_include_all(true);

    // Intermediary 2: SILENT (no output_filter)
    JourneyLinkedEvent* inter2 = journeyMetric->add_intermediary();
    inter2->set_matcher_id(interMatcher2.id());

    // End: LIGHTWEIGHT (empty output_filter)
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Start event at T+10s
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());
    // Intermediary 1 event at T+14s
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 14 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());
    // Intermediary 2 event at T+17s
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 17 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());
    // End event at T+20s
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    EXPECT_EQ(metricReport.metric_id(), journeyMetric->id());
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(journey.duration_millis(), 10000LL);  // 20s - 10s = 10,000ms

    // Start, Intermediary 1, and End are outputted. Intermediary 2 was SILENT.
    ASSERT_EQ(journey.journey_events_size(), 3);

    // 1. Start event (Detailed with omit_fields filter)
    const auto& event1 = journey.journey_events(0);
    EXPECT_EQ(event1.role(), JourneyEvent_EventRole_START);
    ASSERT_TRUE(event1.has_aggregated_atom_info());
    const auto& aggInfo1 = event1.aggregated_atom_info();
    ASSERT_EQ(aggInfo1.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(aggInfo1.elapsed_timestamp_nanos(0), bucketStartTimeNs + 10 * NS_PER_SEC);
    EXPECT_TRUE(aggInfo1.has_atom());
    EXPECT_TRUE(aggInfo1.atom().has_app_crash_occurred());
    const auto& crashAtom = aggInfo1.atom().app_crash_occurred();
    EXPECT_EQ(crashAtom.uid(), 10001);
    EXPECT_EQ(crashAtom.event_type(), "crash");
    EXPECT_FALSE(crashAtom.has_process_name());  // omitted via omit_fields filter

    // 2. Intermediary 1 event (Detailed full atom)
    const auto& event2 = journey.journey_events(1);
    EXPECT_EQ(event2.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event2.has_aggregated_atom_info());
    const auto& aggInfo2 = event2.aggregated_atom_info();
    ASSERT_EQ(aggInfo2.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(aggInfo2.elapsed_timestamp_nanos(0), bucketStartTimeNs + 14 * NS_PER_SEC);
    EXPECT_TRUE(aggInfo2.has_atom());
    EXPECT_TRUE(aggInfo2.atom().has_ble_scan_result_received());
    const auto& bleScanAtom = aggInfo2.atom().ble_scan_result_received();
    ASSERT_EQ(bleScanAtom.attribution_node_size(), 1);
    EXPECT_EQ(bleScanAtom.attribution_node(0).uid(), 10001);
    EXPECT_EQ(bleScanAtom.attribution_node(0).tag(), "tag1");

    // 3. End event (Lightweight)
    const auto& event3 = journey.journey_events(2);
    EXPECT_EQ(event3.role(), JourneyEvent_EventRole_END);
    ASSERT_TRUE(event3.has_aggregated_atom_info());
    const auto& aggInfo3 = event3.aggregated_atom_info();
    ASSERT_EQ(aggInfo3.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(aggInfo3.elapsed_timestamp_nanos(0), bucketStartTimeNs + 20 * NS_PER_SEC);
    EXPECT_FALSE(aggInfo3.has_atom());  // Lightweight has no atom
}

TEST_F(JourneyMetricE2eTest, TestRequiredAndExcludedEvents) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher reqMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = reqMatcher;

    AtomMatcher exclMatcher = CreateBatteryStateUsbMatcher();
    *config.add_atom_matcher() = exclMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(3);
    journeyMetric->set_time_out_ms(20000);  // 20s

    // Start
    journeyMetric->mutable_start()->set_matcher_id(startMatcher.id());

    // Required Group
    OrJourneyEventGroup* reqGroup = journeyMetric->add_and_required_groups();
    JourneyLinkedEvent* reqEvent = reqGroup->add_events();
    reqEvent->set_matcher_id(reqMatcher.id());

    // Excluded Event
    JourneyLinkedEvent* exclEvent = journeyMetric->add_excluded_events();
    exclEvent->set_matcher_id(exclMatcher.id());

    // End
    journeyMetric->mutable_end()->set_matcher_id(endMatcher.id());

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Journey 1: Excluded event occurs -> INVALID_CONTAINING_EXCLUDED
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 15 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());

    // Journey 2: Required event missing -> INVALID_MISSING_REQUIRED
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 30 * NS_PER_SEC, 10002, "crash", "p2")
                    .get());
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 40 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    // Journey 3: Successful journey -> SUCCESS
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 50 * NS_PER_SEC, 10003, "crash", "p3")
                    .get());
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 55 * NS_PER_SEC,
                                                           {10003}, {"tag1"}, 1)
                                  .get());
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 60 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    // Journey 4: Timeout -> TIME_OUT (starts at 70s, dump time is at 100s > 70s + 20s)
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 70 * NS_PER_SEC, 10004, "crash", "p4")
                    .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    ASSERT_EQ(metricReport.journey_metrics().data(0).journeys_size(), 4);
    EXPECT_EQ(metricReport.journey_metrics().data(0).journeys(0).state(),
              Journey_JourneyState_INVALID_CONTAINING_EXCLUDED);
    EXPECT_EQ(metricReport.journey_metrics().data(0).journeys(1).state(),
              Journey_JourneyState_INVALID_MISSING_REQUIRED);
    EXPECT_EQ(metricReport.journey_metrics().data(0).journeys(2).state(),
              Journey_JourneyState_SUCCESS);
    EXPECT_EQ(metricReport.journey_metrics().data(0).journeys(3).state(),
              Journey_JourneyState_TIME_OUT);
}

TEST_F(JourneyMetricE2eTest, TestNoJoinKeyEvents) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher interMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = interMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(4);

    journeyMetric->mutable_start()->set_matcher_id(startMatcher.id());
    journeyMetric->mutable_start()->mutable_output_filter();
    *journeyMetric->mutable_start()->mutable_join_key() =
            CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    JourneyLinkedEvent* inter = journeyMetric->add_intermediary();
    inter->set_matcher_id(interMatcher.id());
    inter->mutable_output_filter();

    journeyMetric->mutable_end()->set_matcher_id(endMatcher.id());
    journeyMetric->mutable_end()->mutable_output_filter();

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Initiate two concurrent active journey sessions with different join keys (111 and 222).
    // This sets up the scenario to verify that subsequent events without join keys
    // are correctly distributed or completed for all active journeys.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 111, "crash", "p1")
                    .get());
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 12 * NS_PER_SEC, 222, "crash", "p2")
                    .get());

    // Intermediary event without join key at T+20s matches all active journeys (both 111 and 222).
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {999}, {"tag1"}, 1)
                                  .get());

    // End event without join key at T+30s matches and completes all active journeys
    // (both 111 and 222).
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 30 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 2);

    // Verify data(0) for join key 111 (111 < 222 in map order).
    const auto& data0 = metricReport.journey_metrics().data(0);
    EXPECT_TRUE(data0.has_join_key());
    EXPECT_EQ(data0.join_key().field(), util::APP_CRASH_OCCURRED);
    ASSERT_EQ(data0.join_key().value_tuple().dimensions_value_size(), 1);
    EXPECT_EQ(data0.join_key().value_tuple().dimensions_value(0).field(), 1);
    EXPECT_EQ(data0.join_key().value_tuple().dimensions_value(0).value_int(), 111);
    ASSERT_EQ(data0.journeys_size(), 1);
    const auto& journey0 = data0.journeys(0);
    EXPECT_EQ(journey0.state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(journey0.duration_millis(), 20000LL);  // 30s - 10s = 20000ms
    ASSERT_EQ(journey0.journey_events_size(), 3);
    EXPECT_EQ(journey0.journey_events(0).role(), JourneyEvent_EventRole_START);
    ASSERT_EQ(journey0.journey_events(0).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey0.journey_events(0).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 10 * NS_PER_SEC);
    EXPECT_EQ(journey0.journey_events(1).role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_EQ(journey0.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey0.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 20 * NS_PER_SEC);
    EXPECT_EQ(journey0.journey_events(2).role(), JourneyEvent_EventRole_END);
    ASSERT_EQ(journey0.journey_events(2).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey0.journey_events(2).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 30 * NS_PER_SEC);

    // Verify data(1) for join key 222.
    const auto& data1 = metricReport.journey_metrics().data(1);
    EXPECT_TRUE(data1.has_join_key());
    EXPECT_EQ(data1.join_key().field(), util::APP_CRASH_OCCURRED);
    ASSERT_EQ(data1.join_key().value_tuple().dimensions_value_size(), 1);
    EXPECT_EQ(data1.join_key().value_tuple().dimensions_value(0).field(), 1);
    EXPECT_EQ(data1.join_key().value_tuple().dimensions_value(0).value_int(), 222);
    ASSERT_EQ(data1.journeys_size(), 1);
    const auto& journey1 = data1.journeys(0);
    EXPECT_EQ(journey1.state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(journey1.duration_millis(), 18000LL);  // 30s - 12s = 18000ms
    ASSERT_EQ(journey1.journey_events_size(), 3);
    EXPECT_EQ(journey1.journey_events(0).role(), JourneyEvent_EventRole_START);
    ASSERT_EQ(journey1.journey_events(0).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey1.journey_events(0).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 12 * NS_PER_SEC);
    EXPECT_EQ(journey1.journey_events(1).role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_EQ(journey1.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey1.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 20 * NS_PER_SEC);
    EXPECT_EQ(journey1.journey_events(2).role(), JourneyEvent_EventRole_END);
    ASSERT_EQ(journey1.journey_events(2).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey1.journey_events(2).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 30 * NS_PER_SEC);
}

TEST_F(JourneyMetricE2eTest, TestTimeout) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(5);
    journeyMetric->set_time_out_ms(5000);  // 5s timeout

    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    start->mutable_output_filter();
    *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();
    JourneyEventLink* link = end->mutable_link();
    *link->mutable_fields_in_event() =
            CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});
    *link->mutable_fields_in_start() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});  // uid

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Start 1 (uid=10001) at T+10s
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());
    // Start 2 (uid=10002) at T+12s
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 12 * NS_PER_SEC, 10002, "crash", "p2")
                    .get());

    // Start 3 (uid=10003) at T+20s (> 10s + 5s and 12s + 5s). Triggers timeout for Journeys 1 & 2.
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20 * NS_PER_SEC, 10003, "crash", "p3")
                    .get());

    // End event at T+22s completes Journey 3
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 22 * NS_PER_SEC,
                                                           {10003}, {"tag3"}, 1)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 3);
    EXPECT_EQ(metricReport.journey_metrics().data(0).journeys(0).state(),
              Journey_JourneyState_TIME_OUT);
    EXPECT_EQ(metricReport.journey_metrics().data(1).journeys(0).state(),
              Journey_JourneyState_TIME_OUT);
    EXPECT_EQ(metricReport.journey_metrics().data(2).journeys(0).state(),
              Journey_JourneyState_SUCCESS);
}

TEST_F(JourneyMetricE2eTest, TestAttributionJoinKey) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(6);

    // Start with join_key on attribution node first UID
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    start->mutable_output_filter();
    *start->mutable_join_key() =
            CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});

    // End linked to start join key via uid field
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();
    JourneyEventLink* link = end->mutable_link();
    *link->mutable_fields_in_event() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});
    *link->mutable_fields_in_start() =
            CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Start CUJ for UID 10001
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 10 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // End event with UID 10002 -> does not match active CUJ
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 15 * NS_PER_SEC, 10002, "crash", "p2")
                    .get());

    // End event with UID 10001 -> matches and completes CUJ!
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 20 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(journey.duration_millis(), 10000LL);  // 20s - 10s = 10,000ms
    ASSERT_EQ(journey.journey_events_size(), 2);
    EXPECT_EQ(journey.journey_events(1).role(), JourneyEvent_EventRole_END);
    ASSERT_EQ(journey.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(journey.journey_events(1).aggregated_atom_info().elapsed_timestamp_nanos(0),
              bucketStartTimeNs + 20 * NS_PER_SEC);
}

TEST_F(JourneyMetricE2eTest, TestGuardrailEnforcement) {
    StatsdStats::getInstance().reset();
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(7);
    journeyMetric->set_time_out_ms(2000 * 1000LL);

    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    start->mutable_output_filter();
    *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Fire 800 distinct Start events (uids 1 to 800)
    for (int i = 1; i <= 800; i++) {
        processor->OnLogEvent(
                CreateAppCrashOccurredEvent(bucketStartTimeNs + i, i, "crash", "p").get());
    }

    EXPECT_FALSE(StatsdStats::getInstance().hasHitDimensionGuardrail(7));

    // Fire 801st Start event (uid 801). Should hit guardrail!
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 801, 801, "crash", "p").get());

    EXPECT_TRUE(StatsdStats::getInstance().hasHitDimensionGuardrail(7));

    // Verify onDumpReport contains dimension_guardrail_hit even without completed CUJs.
    uint64_t dumpTimeNs = bucketStartTimeNs + 1000 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    EXPECT_EQ(metricReport.metric_id(), 7);
    EXPECT_TRUE(metricReport.dimension_guardrail_hit());
    EXPECT_FALSE(metricReport.has_journey_metrics());
}

TEST_F(JourneyMetricE2eTest, TestMultiFieldJoinKeyWithPartialLink) {
    StatsdConfig config;
    config.set_id(11111);

    // Start matcher: AppCrashOccurred
    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    // End matcher: BleScanResultReceived
    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(8);

    // Start Event with compound multi-field join key: field 1 (uid) and field 2 (event_type)
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    start->mutable_output_filter();
    *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1, 2});

    // End Event with partial link: linking BleScanResult attribution UID (field 1)
    // to Start event UID (field 1)
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();
    JourneyEventLink* link = end->mutable_link();
    *link->mutable_fields_in_event() =
            CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});
    *link->mutable_fields_in_start() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Start event 1 (uid=10001, event_type="crash") at T+10s -> creates active CUJ 1
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Start event 2 (uid=10001, event_type="anr") at T+11s -> creates active CUJ 2
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 11 * NS_PER_SEC, 10001, "anr", "p1")
                    .get());

    // 3. Start event 3 (uid=10002, event_type="anr") at T+12s -> creates active CUJ 3
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 12 * NS_PER_SEC, 10002, "anr", "p2")
                    .get());

    // 4. End event for non-matching UID (uid=99999) at T+15s -> no match
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 15 * NS_PER_SEC,
                                                           {99999}, {"tag9"}, 1)
                                  .get());

    // 5. End event for matching UID (uid=10001) at T+20s -> matches CUJ 1 & 2 via partial key
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));
    backfillDimensionPath(&reports);
    backfillStringInReport(&reports);

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    EXPECT_FALSE(metricReport.has_dimensions_path_in_what());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 2);

    // Verify data(0) for (10001, "anr") ("anr" < "crash")
    const auto& data0 = metricReport.journey_metrics().data(0);
    EXPECT_TRUE(data0.has_join_key());
    ASSERT_EQ(data0.join_key().value_tuple().dimensions_value_size(), 2);
    EXPECT_EQ(data0.join_key().value_tuple().dimensions_value(0).value_int(), 10001);
    EXPECT_EQ(data0.join_key().value_tuple().dimensions_value(1).value_str(), "anr");
    ASSERT_EQ(data0.journeys_size(), 1);
    EXPECT_EQ(data0.journeys(0).state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(data0.journeys(0).duration_millis(), 9000LL);  // 20s - 11s = 9000ms

    // Verify data(1) for (10001, "crash")
    const auto& data1 = metricReport.journey_metrics().data(1);
    EXPECT_TRUE(data1.has_join_key());
    ASSERT_EQ(data1.join_key().value_tuple().dimensions_value_size(), 2);
    EXPECT_EQ(data1.join_key().value_tuple().dimensions_value(0).value_int(), 10001);
    EXPECT_EQ(data1.join_key().value_tuple().dimensions_value(1).value_str(), "crash");
    ASSERT_EQ(data1.journeys_size(), 1);
    EXPECT_EQ(data1.journeys(0).state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(data1.journeys(0).duration_millis(), 10000LL);  // 20s - 10s = 10000ms
}

TEST_F(JourneyMetricE2eTest, TestLeafDimensionJoinKeyReport) {
    StatsdConfig config;
    config.set_id(11111);

    // Start matcher: AppCrashOccurred
    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    // End matcher: AppStartOccurred
    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("AppStartOccurredMatcher", util::APP_START_OCCURRED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(9);

    // Start Event with single leaf field join key: field 1 (uid)
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    start->mutable_output_filter();
    *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    // End Event linking to start join key via uid field 1
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    end->mutable_output_filter();
    JourneyEventLink* link = end->mutable_link();
    *link->mutable_fields_in_event() = CreateDimensions(util::APP_START_OCCURRED, {1});
    *link->mutable_fields_in_start() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Start event (uid=10001) at T+10s -> creates active CUJ
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. End event (uid=10001) at T+20s -> matches and completes CUJ
    processor->OnLogEvent(CreateAppStartOccurredEvent(bucketStartTimeNs + 20 * NS_PER_SEC, 10001,
                                                      "p1", AppStartOccurred::WARM, "", "", true,
                                                      101)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    // Verify leaf dimension output before backfill
    EXPECT_TRUE(metricReport.has_dimensions_path_in_what());
    EXPECT_EQ(metricReport.dimensions_path_in_what().field(), util::APP_CRASH_OCCURRED);

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    EXPECT_FALSE(data.has_join_key());
    ASSERT_EQ(data.join_key_leaf_values_size(), 1);
    EXPECT_EQ(data.join_key_leaf_values(0).field(), 0);
    EXPECT_EQ(data.join_key_leaf_values(0).value_int(), 10001);

    ASSERT_EQ(data.journeys_size(), 1);
    EXPECT_EQ(data.journeys(0).state(), Journey_JourneyState_SUCCESS);

    // Verify backfilled dimension path reconstruction
    backfillDimensionPath(&reports);
    metricReport = reports.reports(0).metrics(0);
    EXPECT_FALSE(metricReport.has_dimensions_path_in_what());
    const auto& dataBackfilled = metricReport.journey_metrics().data(0);
    EXPECT_TRUE(dataBackfilled.has_join_key());
    EXPECT_EQ(dataBackfilled.join_key_leaf_values_size(), 0);
    EXPECT_EQ(dataBackfilled.join_key().field(), util::APP_CRASH_OCCURRED);
    ASSERT_EQ(dataBackfilled.join_key().value_tuple().dimensions_value_size(), 1);
    EXPECT_EQ(dataBackfilled.join_key().value_tuple().dimensions_value(0).field(), 1);
    EXPECT_EQ(dataBackfilled.join_key().value_tuple().dimensions_value(0).value_int(), 10001);
}

TEST_F(JourneyMetricE2eTest, TestJourneyMetricUidFieldsOutput) {
    StatsdConfig config;
    config.set_id(11111);
    config.mutable_statsd_config_options()->set_omit_unused_uids_in_uidmap(true);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("AppStartOccurredMatcher", util::APP_START_OCCURRED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(1);

    const int32_t kStartUid = 10001;
    const int32_t kUnusedUid = 10002;

    // Start event: field 1 is uid
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    *start->mutable_uid_fields() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});
    start->mutable_output_filter()->set_include_all(true);

    // End event: field 1 is uid
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    *end->mutable_uid_fields() = CreateDimensions(util::APP_START_OCCURRED, {1});
    end->mutable_output_filter()->set_include_all(true);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    UidData uidData;
    *uidData.add_app_info() = createApplicationInfo(kStartUid, 1, "v1", "app.start");
    *uidData.add_app_info() = createApplicationInfo(kUnusedUid, 1, "v1", "app.unused");
    processor->getUidMap()->updateMap(bucketStartTimeNs, uidData);

    // 1. Start event at T+10s
    processor->OnLogEvent(CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC,
                                                      kStartUid, "crash", "p1")
                                  .get());

    // 2. End event at T+20s
    processor->OnLogEvent(CreateAppStartOccurredEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                      kStartUid, "p1", AppStartOccurred::WARM, "",
                                                      "", true, 101)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_TRUE(report.has_uid_map());
    const UidMapping& uidMappingProto = report.uid_map();
    ASSERT_EQ(uidMappingProto.snapshots_size(), 1);
    const auto& pkgs = uidMappingProto.snapshots(0).package_info();
    std::set<int32_t> actualUsedUids;
    std::for_each(pkgs.begin(), pkgs.end(),
                  [&actualUsedUids](const PackageInfo& p) { actualUsedUids.insert(p.uid()); });

    EXPECT_THAT(actualUsedUids, Contains(kStartUid));
    EXPECT_THAT(actualUsedUids, Not(Contains(kUnusedUid)));
}

TEST_F(JourneyMetricE2eTest, TestMultipleEventBounds_LastStartToFirstEnd) {
    StatsdConfig config = createMultipleEventBoundsConfig(/*metricId=*/10);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Initial Start event at T+10s (uid=10001)
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Intermediary event at T+12s
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 12 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());

    // 3. Second (duplicate) Start event at T+15s (uid=10001) -> restarts journey
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 15 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 4. End event at T+20s (uid=10001)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    // Duration: 20s - 15s = 5000ms (measured from last start)
    EXPECT_EQ(journey.duration_millis(), 5000LL);
    EXPECT_EQ(journey.journey_events_size(), 0);
}

TEST_F(JourneyMetricE2eTest, TestMultipleEventBounds_FirstStartToFirstEnd) {
    StatsdConfig config = createMultipleEventBoundsConfig(
            /*metricId=*/11, JourneyMetric::FIRST_START_TO_FIRST_END);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Initial Start event at T+10s (uid=10001)
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Intermediary event at T+12s
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 12 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());

    // 3. Second (duplicate) Start event at T+15s (uid=10001) -> ignored
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 15 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 4. End event at T+20s (uid=10001)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    // Duration: 20s - 10s = 10000ms (measured from first start)
    EXPECT_EQ(journey.duration_millis(), 10000LL);
    EXPECT_EQ(journey.journey_events_size(), 0);
}

TEST_F(JourneyMetricE2eTest, TestMultipleEventBounds_DifferentJoinKeyDoesNotReset) {
    StatsdConfig config = createMultipleEventBoundsConfig(/*metricId=*/12);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Start event for uid=10001 at T+10s
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Start event for different uid=10002 at T+15s
    // -> should NOT reset active session for uid=10001
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 15 * NS_PER_SEC, 10002, "crash", "p2")
                    .get());

    // 3. End event for uid=10001 at T+20s
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // 4. End event for uid=10002 at T+30s
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 30 * NS_PER_SEC,
                                                           {10002}, {"tag2"}, 1)
                                  .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 2);

    for (const auto& data : metricReport.journey_metrics().data()) {
        ASSERT_EQ(data.journeys_size(), 1);
        const auto& journey = data.journeys(0);
        EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
        EXPECT_EQ(journey.journey_events_size(), 0);

        int32_t uid = data.join_key_leaf_values(0).value_int();
        if (uid == 10001) {
            // Duration: 20s - 10s = 10000ms (not reset by 10002's start at T+15s)
            EXPECT_EQ(journey.duration_millis(), 10000LL);
        } else if (uid == 10002) {
            // Duration: 30s - 15s = 15000ms
            EXPECT_EQ(journey.duration_millis(), 15000LL);
        } else {
            FAIL() << "Unexpected join key uid: " << uid;
        }
    }
}

TEST_F(JourneyMetricE2eTest, TestAggregatedAtomsMultipleOccurrences) {
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher interMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = interMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("ScreenStateChangedMatcher", util::SCREEN_STATE_CHANGED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(100);

    journeyMetric->mutable_start()->set_matcher_id(startMatcher.id());
    journeyMetric->mutable_start()->mutable_output_filter();

    JourneyLinkedEvent* inter = journeyMetric->add_intermediary();
    inter->set_matcher_id(interMatcher.id());
    inter->mutable_output_filter()->set_include_all(true);

    journeyMetric->mutable_end()->set_matcher_id(endMatcher.id());
    journeyMetric->mutable_end()->mutable_output_filter();

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Start event at T+10s
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // Intermediary event with payload A at T+12s and T+14s
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 12 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 14 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // Intermediary event with different payload B at T+16s (should not group with payload A)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 16 * NS_PER_SEC,
                                                           {10002}, {"tag2"}, 2)
                                  .get());

    // End event at T+20s
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    uint64_t dumpTimeNs = bucketStartTimeNs + 100 * NS_PER_SEC;
    ConfigMetricsReportList reports;
    std::vector<uint8_t> buffer;
    processor->onDumpReport(key, dumpTimeNs, true, true, ADB_DUMP, FAST, &buffer);
    ASSERT_TRUE(reports.ParseFromArray(&buffer[0], buffer.size()));

    ASSERT_EQ(reports.reports_size(), 1);
    ConfigMetricsReport report = reports.reports(0);
    ASSERT_EQ(report.metrics_size(), 1);
    StatsLogReport metricReport = report.metrics(0);
    EXPECT_EQ(metricReport.metric_id(), journeyMetric->id());
    ASSERT_TRUE(metricReport.has_journey_metrics());

    ASSERT_EQ(metricReport.journey_metrics().data_size(), 1);
    const auto& data = metricReport.journey_metrics().data(0);
    ASSERT_EQ(data.journeys_size(), 1);
    const auto& journey = data.journeys(0);
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    EXPECT_EQ(journey.duration_millis(), 10000LL);  // 20s - 10s = 10000ms

    // 4 distinct JourneyEvents:
    // 1. Start event
    // 2. Intermediary with payload A (aggregated x2 at T+12s, T+14s)
    // 3. Intermediary with payload B (not grouped with A, at T+16s)
    // 4. End event
    ASSERT_EQ(journey.journey_events_size(), 4);

    // 1. Start event (lightweight)
    const auto& event0 = journey.journey_events(0);
    EXPECT_EQ(event0.role(), JourneyEvent_EventRole_START);
    ASSERT_TRUE(event0.has_aggregated_atom_info());
    const auto& startAgg = event0.aggregated_atom_info();
    ASSERT_EQ(startAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(startAgg.elapsed_timestamp_nanos(0), bucketStartTimeNs + 10 * NS_PER_SEC);
    EXPECT_FALSE(startAgg.has_atom());

    // 2. Intermediary event with payload A (aggregated 2 times)
    const auto& event1 = journey.journey_events(1);
    EXPECT_EQ(event1.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event1.has_aggregated_atom_info());
    const auto& interAggA = event1.aggregated_atom_info();
    ASSERT_EQ(interAggA.elapsed_timestamp_nanos_size(), 2);
    EXPECT_EQ(interAggA.elapsed_timestamp_nanos(0), bucketStartTimeNs + 12 * NS_PER_SEC);
    EXPECT_EQ(interAggA.elapsed_timestamp_nanos(1), bucketStartTimeNs + 14 * NS_PER_SEC);
    EXPECT_TRUE(interAggA.has_atom());
    EXPECT_EQ(interAggA.atom().ble_scan_result_received().attribution_node(0).uid(), 10001);

    // 3. Intermediary event with payload B (distinct payload, 1 occurrence)
    const auto& event2 = journey.journey_events(2);
    EXPECT_EQ(event2.role(), JourneyEvent_EventRole_INTERMEDIARY);
    ASSERT_TRUE(event2.has_aggregated_atom_info());
    const auto& interAggB = event2.aggregated_atom_info();
    ASSERT_EQ(interAggB.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(interAggB.elapsed_timestamp_nanos(0), bucketStartTimeNs + 16 * NS_PER_SEC);
    EXPECT_TRUE(interAggB.has_atom());
    EXPECT_EQ(interAggB.atom().ble_scan_result_received().attribution_node(0).uid(), 10002);

    // 4. End event (lightweight)
    const auto& event3 = journey.journey_events(3);
    EXPECT_EQ(event3.role(), JourneyEvent_EventRole_END);
    ASSERT_TRUE(event3.has_aggregated_atom_info());
    const auto& endAgg = event3.aggregated_atom_info();
    ASSERT_EQ(endAgg.elapsed_timestamp_nanos_size(), 1);
    EXPECT_EQ(endAgg.elapsed_timestamp_nanos(0), bucketStartTimeNs + 20 * NS_PER_SEC);
    EXPECT_FALSE(endAgg.has_atom());
}

TEST_F(JourneyMetricE2eTest, TestStatsdStatsBadValueTypeOnStartJoinKeyExtractionFailure) {
    const int64_t metricId = 88;
    StatsdConfig config = createMultipleEventBoundsConfig(metricId);
    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Fire Start event without fields (join key extraction fails).
    processor->OnLogEvent(
            CreateNoValuesLogEvent(util::APP_CRASH_OCCURRED, bucketStartTimeNs + 10 * NS_PER_SEC)
                    .get());

    assertBadValueTypeAndNoJourneyReports(*processor, key, metricId,
                                          bucketStartTimeNs + 100 * NS_PER_SEC);
}

TEST_F(JourneyMetricE2eTest, TestStatsdStatsBadValueTypeOnLinkedEventExtractionFailure) {
    const int64_t metricId = 89;
    StatsdConfig config = createMultipleEventBoundsConfig(metricId);
    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Fire valid Start event (uid = 100).
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 100, "crash", "p")
                    .get());

    // Fire End event without fields (link extraction fails).
    processor->OnLogEvent(CreateNoValuesLogEvent(util::BLE_SCAN_RESULT_RECEIVED,
                                                 bucketStartTimeNs + 20 * NS_PER_SEC)
                                  .get());

    assertBadValueTypeAndNoJourneyReports(*processor, key, metricId,
                                          bucketStartTimeNs + 50 * NS_PER_SEC);
}

TEST_F(JourneyMetricE2eTest, TestStatsdStatsBadValueTypeOnIncompleteCompositeStartJoinKey) {
    const int64_t metricId = 90;
    StatsdConfig config;
    config.set_id(11111);

    AtomMatcher startMatcher =
            CreateSimpleAtomMatcher("AppCrashOccurredMatcher", util::APP_CRASH_OCCURRED);
    *config.add_atom_matcher() = startMatcher;

    AtomMatcher endMatcher =
            CreateSimpleAtomMatcher("BleScanResultReceivedMatcher", util::BLE_SCAN_RESULT_RECEIVED);
    *config.add_atom_matcher() = endMatcher;

    JourneyMetric* journeyMetric = config.add_journey_metric();
    journeyMetric->set_id(metricId);

    // Start event defines a composite join key with two fields:
    // field 1 (uid) and field 2 (eventType).
    JourneyStartEvent* start = journeyMetric->mutable_start();
    start->set_matcher_id(startMatcher.id());
    *start->mutable_join_key() = CreateDimensions(util::APP_CRASH_OCCURRED, {1, 2});

    // End event with link to Start event UID (field 1).
    JourneyLinkedEvent* end = journeyMetric->mutable_end();
    end->set_matcher_id(endMatcher.id());
    JourneyEventLink* link = end->mutable_link();
    *link->mutable_fields_in_event() =
            CreateAttributionUidDimensions(util::BLE_SCAN_RESULT_RECEIVED, {Position::FIRST});
    *link->mutable_fields_in_start() = CreateDimensions(util::APP_CRASH_OCCURRED, {1});

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // Fire Start event with only 1 of the 2 composite join key fields present (uid only).
    // An atom missing field 2 fails join key extraction: joinKey.getValues().size() != 2.
    AStatsEvent* statsEvent = AStatsEvent_obtain();
    AStatsEvent_setAtomId(statsEvent, util::APP_CRASH_OCCURRED);
    AStatsEvent_overwriteTimestamp(statsEvent, bucketStartTimeNs + 10 * NS_PER_SEC);
    AStatsEvent_writeInt32(statsEvent, 10001);
    std::unique_ptr<LogEvent> partialStartEvent = std::make_unique<LogEvent>(/*uid=*/0, /*pid=*/0);
    parseStatsEventToLogEvent(statsEvent, partialStartEvent.get());

    processor->OnLogEvent(partialStartEvent.get());

    // Fire End event with attribution node uid = 10001.
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                                           {10001}, {"app1"}, 0 /*numResults*/)
                                  .get());

    // Verify bad_value_type is recorded and no journey report was produced.
    assertBadValueTypeAndNoJourneyReports(*processor, key, metricId,
                                          bucketStartTimeNs + 100 * NS_PER_SEC);
}

TEST_F(JourneyMetricE2eTest, TestEventLimitGuardrailE2e) {
    const int64_t metricId = 101;
    StatsdConfig config =
            createEventLimitConfig(metricId, /*maxEvents=*/3, /*hasRequiredEvent=*/true);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Start event at T+10s (recorded, count = 1)
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Intermediary event at T+12s (recorded, count = 2 == max - 1)
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 12 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());

    // 3. Another Intermediary event at T+14s (dropped from payload buffer, events_truncated = true)
    processor->OnLogEvent(
            CreateBatteryStateChangedEvent(bucketStartTimeNs + 14 * NS_PER_SEC,
                                           BatteryPluggedStateEnum::BATTERY_PLUGGED_USB)
                    .get());

    // 4. Required event arrives at T+16s (dropped from payload buffer, but satisfiedGroupIndices is
    // marked!)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 16 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // 5. End event at T+20s (guaranteed recorded, count = 3)
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    auto journeyOpt =
            dumpSingleJourney(*processor, key, bucketStartTimeNs + 100 * NS_PER_SEC, metricId);
    ASSERT_TRUE(journeyOpt.has_value());
    const auto& journey = *journeyOpt;

    // Required group was satisfied despite payload truncation -> SUCCESS!
    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    EXPECT_TRUE(journey.events_truncated());
    ASSERT_EQ(journey.journey_events_size(), 3);
    EXPECT_EQ(journey.journey_events(0).role(), JourneyEvent_EventRole_START);
    EXPECT_EQ(journey.journey_events(1).role(), JourneyEvent_EventRole_INTERMEDIARY);
    EXPECT_EQ(journey.journey_events(2).role(), JourneyEvent_EventRole_END);
}

TEST_F(JourneyMetricE2eTest, TestEventLimitAggregatedAtomsE2e) {
    const int64_t metricId = 103;
    StatsdConfig config = createEventLimitConfig(metricId, /*maxEvents=*/4);

    ConfigKey key(123, 987);
    uint64_t bucketStartTimeNs = 10000000000;
    sp<StatsLogProcessor> processor =
            CreateStatsLogProcessor(bucketStartTimeNs, bucketStartTimeNs, config, key);

    // 1. Start event at T+10s (recorded, count = 1)
    processor->OnLogEvent(
            CreateAppCrashOccurredEvent(bucketStartTimeNs + 10 * NS_PER_SEC, 10001, "crash", "p1")
                    .get());

    // 2. Intermediary with payload A at T+12s (recorded, count = 2)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 12 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // 3. Same Intermediary payload A at T+14s (merged into payload A, count = 3 == max - 1)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 14 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // 4. Same Intermediary payload A at T+16s (dropped because count reached max - 1)
    processor->OnLogEvent(CreateBleScanResultReceivedEvent(bucketStartTimeNs + 16 * NS_PER_SEC,
                                                           {10001}, {"tag1"}, 1)
                                  .get());

    // 5. End event at T+20s (guaranteed recorded, count = 4)
    processor->OnLogEvent(
            CreateScreenStateChangedEvent(bucketStartTimeNs + 20 * NS_PER_SEC,
                                          android::view::DisplayStateEnum::DISPLAY_STATE_ON)
                    .get());

    auto journeyOpt =
            dumpSingleJourney(*processor, key, bucketStartTimeNs + 100 * NS_PER_SEC, metricId);
    ASSERT_TRUE(journeyOpt.has_value());
    const auto& journey = *journeyOpt;

    EXPECT_EQ(journey.state(), Journey_JourneyState_SUCCESS);
    EXPECT_TRUE(journey.events_truncated());

    // 3 distinct events: Start, Inter A, End
    ASSERT_EQ(journey.journey_events_size(), 3);
    const auto& interAgg = journey.journey_events(1).aggregated_atom_info();
    // Payload A only has 2 timestamps (T+12s and T+14s). T+16s was dropped.
    ASSERT_EQ(interAgg.elapsed_timestamp_nanos_size(), 2);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(0), bucketStartTimeNs + 12 * NS_PER_SEC);
    EXPECT_EQ(interAgg.elapsed_timestamp_nanos(1), bucketStartTimeNs + 14 * NS_PER_SEC);
}

#endif

}  // namespace statsd
}  // namespace os
}  // namespace android
