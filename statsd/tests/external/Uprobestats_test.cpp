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

#include "src/external/Uprobestats.h"

#include <gtest/gtest.h>

#include "src/statsd_config.pb.h"

namespace android {
namespace os {
namespace statsd {

TEST(UprobestatsTest, TestStatsdUprobeMetadataSerialization) {
    UprobestatsDetails details;
    UprobestatsConfigLite* configLite = details.mutable_config();
    configLite->mutable_statsd_metadata()->set_subscription_id(12345LL);

    std::string serialized;
    ASSERT_TRUE(details.SerializeToString(&serialized));

    UprobestatsDetails deserializedDetails;
    ASSERT_TRUE(deserializedDetails.ParseFromString(serialized));

    ASSERT_TRUE(deserializedDetails.has_config());
    ASSERT_TRUE(deserializedDetails.config().has_statsd_metadata());
    EXPECT_EQ(deserializedDetails.config().statsd_metadata().subscription_id(), 12345LL);
}

TEST(UprobestatsTest, TestStartUprobeStatsWithEmptyConfigFails) {
    Subscription subscription;
    subscription.set_id(12345LL);
    EXPECT_FALSE(StartUprobeStats(subscription));
}

}  // namespace statsd
}  // namespace os
}  // namespace android
