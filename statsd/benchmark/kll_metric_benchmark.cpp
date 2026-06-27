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

#include <memory>

#include "benchmark/benchmark.h"
#include "src/statsd_config.pb.h"
#include "tests/statsd_test_util.h"

using namespace std;

namespace android {
namespace os {
namespace statsd {
namespace {

const ConfigKey cfgKey(0, 12345);
const int kAtomId = 100;

StatsdConfig createKllConfig() {
    StatsdConfig config;
    *config.add_atom_matcher() = CreateSimpleAtomMatcher("matcher", kAtomId);

    *config.add_kll_metric() =
            createKllMetric("Kll", config.atom_matcher(0), /* kllField */ 2, nullopt);

    auto kllMetric = config.mutable_kll_metric(0);
    kllMetric->set_bucket(FIVE_MINUTES);
    kllMetric->mutable_dimensions_in_what()->set_field(kAtomId);
    kllMetric->mutable_dimensions_in_what()->add_child()->set_field(1);

    return config;
}

void BM_KllMetricDumpReport(benchmark::State& state) {
    const int numDimensions = state.range(0);
    const int numSamples = state.range(1);

    StatsdConfig config = createKllConfig();
    sp<StatsLogProcessor> processor = CreateStatsLogProcessor(1, 1, config, cfgKey);

    int64_t eventTimeNs = 1000000;  // 1ms
    const int64_t bucketSizeNs = TimeUnitToBucketSizeInMillis(FIVE_MINUTES) * 1000000LL;

    // Populate sketches
    for (int d = 0; d < numDimensions; ++d) {
        for (int s = 0; s < numSamples; ++s) {
            auto event = CreateTwoValueLogEvent(kAtomId, eventTimeNs, d, s);
            processor->OnLogEvent(event.get());
            eventTimeNs += 10;
        }
    }

    // Force flush to past buckets by sending an event in the next bucket
    int64_t dumpTimeNs = bucketSizeNs + 2000000;
    auto flushEvent = CreateTwoValueLogEvent(kAtomId, dumpTimeNs, 0, 0);
    processor->OnLogEvent(flushEvent.get());

    // Benchmark onDumpReport
    vector<uint8_t> buffer;
    for (auto _ : state) {
        buffer.clear();
        processor->onDumpReport(cfgKey, dumpTimeNs + 10, true /* include_current */,
                                false /* erase_data */, ADB_DUMP, NO_TIME_CONSTRAINTS, &buffer);
    }
    state.counters["buffer_size"] = buffer.size();
}

// Register the benchmark with different ranges for dimensions and samples
BENCHMARK(BM_KllMetricDumpReport)
        ->Args({1, 10})
        ->Args({1, 100})
        ->Args({1, 1000})
        ->Args({10, 10})
        ->Args({10, 100})
        ->Args({10, 1000})
        ->Args({100, 10})
        ->Args({100, 100})
        ->Args({100, 1000});

}  // anonymous namespace
}  // namespace statsd
}  // namespace os
}  // namespace android
