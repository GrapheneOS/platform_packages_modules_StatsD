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
#include "src/HashableDimensionKey.h"

#include <gtest/gtest.h>

#include "src/statsd_config.pb.h"
#include "statsd_test_util.h"

#ifdef __ANDROID__

namespace android {
namespace os {
namespace statsd {

using std::vector;

/**
 * Test that #containsLinkedStateValues returns false when the whatKey is
 * smaller than the primaryKey.
 */
TEST(HashableDimensionKeyTest, TestContainsLinkedStateValues_WhatKeyTooSmall) {
    int32_t uid1 = 1000;
    HashableDimensionKey whatKey = DEFAULT_DIMENSION_KEY;
    HashableDimensionKey primaryKey;
    getUidProcessKey(uid1, &primaryKey);

    EXPECT_FALSE(containsLinkedStateValues(whatKey, primaryKey, {}, {}));
}

/**
 * Test that #containsLinkedStateValues returns false when the linked values
 * are not equal.
 */
TEST(HashableDimensionKeyTest, TestContainsLinkedStateValues_UnequalLinkedValues) {
    int stateAtomId = UID_PROCESS_STATE_ATOM_ID;

    FieldMatcher whatMatcher;
    whatMatcher.set_field(util::OVERLAY_STATE_CHANGED);
    FieldMatcher* child11 = whatMatcher.add_child();
    child11->set_field(1);

    FieldMatcher stateMatcher;
    stateMatcher.set_field(stateAtomId);
    FieldMatcher* child21 = stateMatcher.add_child();
    child21->set_field(1);

    std::vector<Matcher> metricFields;
    std::vector<Matcher> stateFields;
    translateFieldMatcher(whatMatcher, &metricFields);
    translateFieldMatcher(stateMatcher, &stateFields);

    int32_t uid1 = 1000;
    int32_t uid2 = 1001;
    HashableDimensionKey whatKey;
    getOverlayKey(uid2, "package", &whatKey);
    HashableDimensionKey primaryKey;
    getUidProcessKey(uid1, &primaryKey);

    EXPECT_FALSE(containsLinkedStateValues(whatKey, primaryKey, metricFields, stateFields));
}

/**
 * Test that #containsLinkedStateValues returns false when there is no link
 * between the key values.
 */
TEST(HashableDimensionKeyTest, TestContainsLinkedStateValues_MissingMetric2StateLinks) {
    int32_t uid1 = 1000;
    HashableDimensionKey whatKey;
    getOverlayKey(uid1, "package", &whatKey);
    HashableDimensionKey primaryKey;
    getUidProcessKey(uid1, &primaryKey);

    EXPECT_FALSE(containsLinkedStateValues(whatKey, primaryKey, {}, {}));
}

/**
 * Test that #containsLinkedStateValues returns true when the key values are
 * linked and equal.
 */
TEST(HashableDimensionKeyTest, TestContainsLinkedStateValues_AllConditionsMet) {
    int stateAtomId = UID_PROCESS_STATE_ATOM_ID;

    FieldMatcher whatMatcher;
    whatMatcher.set_field(util::OVERLAY_STATE_CHANGED);
    FieldMatcher* child11 = whatMatcher.add_child();
    child11->set_field(1);

    FieldMatcher stateMatcher;
    stateMatcher.set_field(stateAtomId);
    FieldMatcher* child21 = stateMatcher.add_child();
    child21->set_field(1);

    std::vector<Matcher> metricFields;
    std::vector<Matcher> stateFields;
    translateFieldMatcher(whatMatcher, &metricFields);
    translateFieldMatcher(stateMatcher, &stateFields);

    int32_t uid1 = 1000;
    HashableDimensionKey whatKey;
    getOverlayKey(uid1, "package", &whatKey);
    HashableDimensionKey primaryKey;
    getUidProcessKey(uid1, &primaryKey);

    EXPECT_TRUE(containsLinkedStateValues(whatKey, primaryKey, metricFields, stateFields));
}

/**
 * Test that FieldValues with STORAGE values are hashed differently.
 */
TEST(HashableDimensionKeyTest, TestHashDimensionStorage) {
    int pos[] = {1, 1, 1};
    Field field(1, pos, 1);
    vector<uint8_t> bytesField1{10, 20, 30};
    vector<uint8_t> bytesField2{10, 20, 30, 40};
    FieldValue fieldValue1(field, Value(bytesField1));
    FieldValue fieldValue2(field, Value(bytesField2));
    HashableDimensionKey dimKey1;
    dimKey1.addValue(fieldValue1);
    HashableDimensionKey dimKey2;
    dimKey2.addValue(fieldValue2);

    EXPECT_NE(std::hash<HashableDimensionKey>{}(dimKey1),
              std::hash<HashableDimensionKey>{}(dimKey2));
}
/**
 * Test that FieldValues with DOUBLE values are hashed differently.
 */
TEST(HashableDimensionKeyTest, TestHashDimensionDouble) {
    int pos[] = {1, 1, 1};
    Field field(1, pos, 1);
    FieldValue fieldValue1(field, Value((double)100.00));
    FieldValue fieldValue2(field, Value((double)200.00));
    HashableDimensionKey dimKey1;
    dimKey1.addValue(fieldValue1);
    HashableDimensionKey dimKey2;
    dimKey2.addValue(fieldValue2);

    EXPECT_NE(std::hash<HashableDimensionKey>{}(dimKey1),
              std::hash<HashableDimensionKey>{}(dimKey2));
}

TEST(HashableDimensionKeyTest, TestFilterPrimaryKey_NoMatcher) {
    auto event =
            CreateOverlayStateChangedEvent(0, 100, "pkg1", false, OverlayStateChanged::ENTERED);
    HashableDimensionKey output;
    filterPrimaryKey(event->getValues(), &output);
    ASSERT_EQ(output.getValues().size(), 2);
    EXPECT_EQ(output.getValues()[0].mValue.get<int32_t>(), 100);
    EXPECT_EQ(output.getValues()[1].mValue.get<string>(), "pkg1");
}

TEST(HashableDimensionKeyTest, TestFilterPrimaryKey_SingularMatcher) {
    auto event =
            CreateOverlayStateChangedEvent(0, 100, "pkg1", false, OverlayStateChanged::ENTERED);

    SimpleAtomMatcher matcher;
    matcher.set_atom_id(util::OVERLAY_STATE_CHANGED);
    auto fvm = matcher.add_field_value_matcher();
    fvm->set_field(1);
    fvm->set_eq_int(100);

    HashableDimensionKey output;
    // uid field (100) should be skipped. packageName ("pkg1") should remain.
    filterPrimaryKeyReduced(event->getValues(), matcher, &output);
    ASSERT_EQ(output.getValues().size(), 1);
    EXPECT_EQ(output.getValues()[0].mValue.get<string>(), "pkg1");
    EXPECT_EQ(output.getValues()[0].mField.getPosAtDepth(0), 2);
}

TEST(HashableDimensionKeyTest, TestFilterPrimaryKey_SingularMatcher_Nested) {
    // Simulate AttributionNode: field 1 is attribution chain, field 1.1.1 is uid.
    auto event = CreateBleScanStateChangedEvent(0, {1001}, {"tag1"}, BleScanStateChanged::ON, false,
                                                false, false);
    const vector<FieldValue>& values = event->getValues();

    SimpleAtomMatcher matcher;
    matcher.set_atom_id(util::BLE_SCAN_STATE_CHANGED);
    auto fvm = matcher.add_field_value_matcher();
    fvm->set_field(1);
    fvm->set_position(Position::FIRST);
    auto sub = fvm->mutable_matches_tuple()->add_field_value_matcher();
    sub->set_field(1);
    sub->set_eq_int(1001);

    HashableDimensionKey output;
    // uid (1.1.1) should be skipped.
    // Other primary fields (2, 3, 4) in BleScanStateChanged remain.
    filterPrimaryKeyReduced(values, matcher, &output);
    EXPECT_EQ(output.getValues().size(), 3);
}

TEST(HashableDimensionKeyTest, TestFilterPrimaryKey_NonSingularMatcher) {
    auto event =
            CreateOverlayStateChangedEvent(0, 100, "pkg1", false, OverlayStateChanged::ENTERED);

    SimpleAtomMatcher matcher;
    matcher.set_atom_id(util::OVERLAY_STATE_CHANGED);
    auto fvm = matcher.add_field_value_matcher();
    fvm->set_field(1);
    fvm->set_gt_int(50);  // Range matcher, not singular.

    HashableDimensionKey output;
    // uid field should NOT be skipped because gt_int is not considered a singular matcher.
    filterPrimaryKeyReduced(event->getValues(), matcher, &output);
    ASSERT_EQ(output.getValues().size(), 2);
}

TEST(HashableDimensionKeyTest, TestFilterPrimaryKey_AllFieldsSingularlyMatched) {
    auto event =
            CreateOverlayStateChangedEvent(0, 100, "pkg1", false, OverlayStateChanged::ENTERED);

    SimpleAtomMatcher matcher;
    matcher.set_atom_id(util::OVERLAY_STATE_CHANGED);
    auto fvm1 = matcher.add_field_value_matcher();
    fvm1->set_field(1);
    fvm1->set_eq_int(100);
    auto fvm2 = matcher.add_field_value_matcher();
    fvm2->set_field(2);
    fvm2->set_eq_string("pkg1");

    HashableDimensionKey output;
    // All fields are singularly matched, so all should be skipped.
    filterPrimaryKeyReduced(event->getValues(), matcher, &output);
    EXPECT_EQ(output.getValues().size(), 0);
}

TEST(HashableDimensionKeyTest, TestFilterValues_Reduction) {
    auto event =
            CreateOverlayStateChangedEvent(0, 100, "pkg1", false, OverlayStateChanged::ENTERED);

    FieldMatcher primaryFields;
    primaryFields.set_field(util::OVERLAY_STATE_CHANGED);
    primaryFields.add_child()->set_field(1);  // uid
    primaryFields.add_child()->set_field(2);  // packageName
    vector<Matcher> matcherFields;
    translateFieldMatcher(primaryFields, &matcherFields);

    SimpleAtomMatcher matcher;
    matcher.set_atom_id(util::OVERLAY_STATE_CHANGED);
    auto fvm = matcher.add_field_value_matcher();
    fvm->set_field(1);
    fvm->set_eq_int(100);

    HashableDimensionKey output;
    // uid field (100) should be skipped because it matches the singular matcher.
    // PackageName ("pkg1") should remain.
    EXPECT_TRUE(filterValuesReduced(matcherFields, event->getValues(), matcher, &output));
    ASSERT_EQ(output.getValues().size(), 1);
    EXPECT_EQ(output.getValues()[0].mValue.get<string>(), "pkg1");
}

}  // namespace statsd
}  // namespace os
}  // namespace android
#else
GTEST_LOG_(INFO) << "This test does nothing.\n";
#endif
