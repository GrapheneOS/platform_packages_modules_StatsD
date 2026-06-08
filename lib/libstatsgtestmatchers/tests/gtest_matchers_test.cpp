/*
 * Copyright (C) 2026, The Android Open Source Project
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

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <gtest_matchers.h>

#include "packages/modules/StatsD/statsd/src/stats_log.pb.h"

namespace android {
namespace os {
namespace statsd {

using namespace testing;

TEST(LibstatsGtestMatchersTest, IsCount) {
    CountMetricData data;
    auto bucket = data.add_bucket_info();
    bucket->set_count(10);

    EXPECT_THAT(data, IsCount(10));
    EXPECT_THAT(data, Not(IsCount(11)));

    bucket = data.add_bucket_info();
    bucket->set_count(20);
    EXPECT_THAT(data, IsCount(20, 1));
    EXPECT_THAT(data, Not(IsCount(10, 1)));
}

TEST(LibstatsGtestMatchersTest, DimensionsValueIsInt) {
    DimensionsValue val;
    val.set_value_int(42);

    EXPECT_THAT(val, DimensionsValueIsInt(42));
    EXPECT_THAT(val, Not(DimensionsValueIsInt(43)));

    val.set_value_long(42);
    EXPECT_THAT(val, Not(DimensionsValueIsInt(42)));
}

TEST(LibstatsGtestMatchersTest, WithDimensionInWhatIntValue) {
    CountMetricData data;
    DimensionsValue* dim = data.mutable_dimensions_in_what();
    dim->set_value_int(100);

    EXPECT_THAT(data, WithDimensionInWhatIntValue(0, 100));
    EXPECT_THAT(data, Not(WithDimensionInWhatIntValue(0, 101)));
    EXPECT_THAT(data, Not(WithDimensionInWhatIntValue(1, 100)));

    dim->clear_value_int();
    auto tuple = dim->mutable_value_tuple();
    tuple->add_dimensions_value()->set_value_int(10);
    tuple->add_dimensions_value()->set_value_int(20);

    EXPECT_THAT(data, WithDimensionInWhatIntValue(0, 10));
    EXPECT_THAT(data, WithDimensionInWhatIntValue(1, 20));
    EXPECT_THAT(data, Not(WithDimensionInWhatIntValue(0, 20)));
    EXPECT_THAT(data, Not(WithDimensionInWhatIntValue(1, 10)));
    EXPECT_THAT(data, Not(WithDimensionInWhatIntValue(2, 10)));
}

TEST(LibstatsGtestMatchersTest, WithSliceByState) {
    CountMetricData data;
    data.add_slice_by_state()->set_value(1);
    data.add_slice_by_state()->set_value(2);

    EXPECT_THAT(data, WithSliceByState(0, 1));
    EXPECT_THAT(data, WithSliceByState(1, 2));
    EXPECT_THAT(data, Not(WithSliceByState(0, 2)));
    EXPECT_THAT(data, Not(WithSliceByState(2, 1)));
}

TEST(LibstatsGtestMatchersTest, IsBucketStartEndNs) {
    ValueMetricData data;
    auto bucket = data.add_bucket_info();
    bucket->set_start_bucket_elapsed_nanos(1000);
    bucket->set_end_bucket_elapsed_nanos(2000);

    EXPECT_THAT(data, IsBucketStartEndNs(1000, 2000));
    EXPECT_THAT(data, Not(IsBucketStartEndNs(1001, 2000)));
    EXPECT_THAT(data, Not(IsBucketStartEndNs(1000, 2001)));

    bucket = data.add_bucket_info();
    bucket->set_start_bucket_elapsed_nanos(3000);
    bucket->set_end_bucket_elapsed_nanos(4000);
    EXPECT_THAT(data, IsBucketStartEndNs(3000, 4000, 1));
    EXPECT_THAT(data, Not(IsBucketStartEndNs(3000, 4000, 0)));
}

TEST(LibstatsGtestMatchersTest, IsSkippedBucket) {
    StatsLogReport::SkippedBuckets bucket;
    bucket.set_start_bucket_elapsed_nanos(1000);
    bucket.set_end_bucket_elapsed_nanos(2000);
    bucket.add_drop_event()->set_drop_reason(BucketDropReason::CONDITION_UNKNOWN);

    EXPECT_THAT(bucket, IsSkippedBucket(1000, 2000, BucketDropReason::CONDITION_UNKNOWN));
    EXPECT_THAT(bucket, Not(IsSkippedBucket(1001, 2000, BucketDropReason::CONDITION_UNKNOWN)));
    EXPECT_THAT(bucket, Not(IsSkippedBucket(1000, 2001, BucketDropReason::CONDITION_UNKNOWN)));
    EXPECT_THAT(bucket, Not(IsSkippedBucket(1000, 2000, BucketDropReason::PULL_FAILED)));

    // Test with no drop events
    StatsLogReport::SkippedBuckets bucketNoDrop;
    bucketNoDrop.set_start_bucket_elapsed_nanos(1000);
    bucketNoDrop.set_end_bucket_elapsed_nanos(2000);
    EXPECT_THAT(bucketNoDrop,
                Not(IsSkippedBucket(1000, 2000, BucketDropReason::CONDITION_UNKNOWN)));
}

TEST(LibstatsGtestMatchersTest, IsValueDouble) {
    ValueMetricData data;
    auto bucket = data.add_bucket_info();
    auto value = bucket->add_values();
    value->set_value_double(1.5);

    EXPECT_THAT(data, IsValueDouble(1.5));
    EXPECT_THAT(data, Not(IsValueDouble(1.6)));

    bucket = data.add_bucket_info();
    value = bucket->add_values();
    value->set_value_double(2.5);
    EXPECT_THAT(data, IsValueDouble(2.5, 1));
    EXPECT_THAT(data, Not(IsValueDouble(1.5, 1)));
}

TEST(LibstatsGtestMatchersTest, IsConditionTrueNs) {
    ValueMetricData data;
    auto bucket = data.add_bucket_info();
    bucket->set_condition_true_nanos(1000);

    EXPECT_THAT(data, IsConditionTrueNs(1000));
    EXPECT_THAT(data, Not(IsConditionTrueNs(1001)));

    bucket = data.add_bucket_info();
    bucket->set_condition_true_nanos(2000);
    EXPECT_THAT(data, IsConditionTrueNs(2000, 1));
    EXPECT_THAT(data, Not(IsConditionTrueNs(1000, 1)));
}

}  // namespace statsd
}  // namespace os
}  // namespace android
