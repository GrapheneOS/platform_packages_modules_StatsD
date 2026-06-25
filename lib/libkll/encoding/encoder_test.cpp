/*
 * Copyright 2021 Google LLC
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
#include "encoder.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "kll-quantiles.pb.h"

namespace dist_proc::aggregation::encoding {
namespace {

////////////////////////////////////////////////////////////////////////////////
// ------------------------ Tests for AppendToString ------------------------ //

struct EncodedTupleParam {
    int64_t input;
    const char* encoding;
    int8_t encoding_length;
};

class EncodingCorrectnessTest : public ::testing::TestWithParam<EncodedTupleParam> {};

TEST_P(EncodingCorrectnessTest, CorrectEncoding) {
    EncodedTupleParam params = GetParam();
    std::string s;
    Encoder::AppendToString(params.input, &s);

    std::string_view expected(params.encoding, params.encoding_length);
    EXPECT_EQ(expected, s);
    EXPECT_EQ(static_cast<size_t>(params.encoding_length), s.length());
}

TEST_P(EncodingCorrectnessTest, CorrectAppendedEncoding) {
    EncodedTupleParam params = GetParam();
    std::string_view suffix(params.encoding, params.encoding_length);
    std::string with_prefix("thisisaprefix");

    Encoder::AppendToString(params.input, &with_prefix);
    EXPECT_EQ(with_prefix.length(), params.encoding_length + strlen("thisisaprefix"));
    EXPECT_EQ("thisisaprefix", with_prefix.substr(0, strlen("thisisaprefix")));
    EXPECT_EQ(suffix, with_prefix.substr(strlen("thisisaprefix")));
}

const EncodedTupleParam cases[] = {
        {0x0LL, "\0", 1},
        {0x1LL, "\x1\0", 1},
        {0xALL, "\xA\0", 1},
        {0x80LL, "\x80\x01", 2},
        {0x4000LL, "\x80\x80\x01", 3},
        {0x200000LL, "\x80\x80\x80\x01", 4},
        {0x10000000LL, "\x80\x80\x80\x80\x01", 5},
        {0xFFFFFFFFLL, "\xFF\xFF\xFF\xFF\x0F", 5},
        {0x03FFFFFFFFLL, "\xFF\xFF\xFF\xFF\x3F", 5},
        {0x800000000LL, "\x80\x80\x80\x80\x80\x01", 6},
        {0x40000000000LL, "\x80\x80\x80\x80\x80\x80\x01", 7},
        {0x2000000000000LL, "\x80\x80\x80\x80\x80\x80\x80\x01", 8},
        {0x100000000000000LL, "\x80\x80\x80\x80\x80\x80\x80\x80\x01", 9},
        {-0x01LL, "\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x01", 10},
        {std::numeric_limits<int64_t>::min(), "\x80\x80\x80\x80\x80\x80\x80\x80\x80\x1", 10},
        {std::numeric_limits<int64_t>::max(), "\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x7F", 9}};

INSTANTIATE_TEST_SUITE_P(EncodingCorrectnessTestCases, EncodingCorrectnessTest,
                         ::testing::ValuesIn(cases));

////////////////////////////////////////////////////////////////////////////////
// ------------------ Tests for SerializeToPackedStringAll ------------------ //

struct PackedEncodingTupleParam {
    std::vector<int64_t> values;
    const char* encoding;
    int8_t encoding_length;
    const char* proto_header;
};

class PackedSerializationTest : public ::testing::TestWithParam<PackedEncodingTupleParam> {};

TEST_P(PackedSerializationTest, CorrectPackedEncoding) {
    PackedEncodingTupleParam params = GetParam();
    std::string packed;

    Encoder::SerializeToPackedStringAll(params.values.begin(), params.values.end(), &packed);
    std::string_view expected(params.encoding, params.encoding_length);
    EXPECT_EQ(packed, expected);
    EXPECT_EQ(packed.length(), static_cast<size_t>(params.encoding_length));

    android::util::ProtoOutputStream proto_stream;
    Encoder::SerializeToProtoPackedStringAll(
            params.values.begin(), params.values.end(),
            zetasketch::android::KllQuantilesStateProto::Compactor::kPackedValuesFieldNumber,
            &proto_stream);
    std::string out;
    proto_stream.serializeToString(&out);

    std::string proto_expected(params.proto_header);
    proto_expected.append(params.encoding,
                          params.encoding_length ? static_cast<size_t>(params.encoding_length) : 1);
    EXPECT_EQ(out, proto_expected);
}

const PackedEncodingTupleParam packedCases[] = {
        {{}, "", 0, "\n"},
        // // Encoding one item should be identical to AppendToString.
        {{0x0LL}, "\0", 1, "\n\x1"},
        {{0x1LL}, "\x1\0", 1, "\n\x1"},
        {{0x80LL}, "\x80\x01", 2, "\n\x2"},
        {{0x200000LL}, "\x80\x80\x80\x01", 4, "\n\x4"},
        {{0x10000000LL}, "\x80\x80\x80\x80\x01", 5, "\n\x5"},
        {{0x03FFFFFFFFLL}, "\xFF\xFF\xFF\xFF\x3F", 5, "\n\x5"},
        // Combining items from above.
        {{0x1LL, 0x80LL}, "\x1\x80\x1", 3, "\n\x3"},
        {{0x200000LL, 0x03FFFFFFFFLL}, "\x80\x80\x80\x1\xFF\xFF\xFF\xFF?", 9, "\n\t"},
        {{0x1LL, 0x80LL, 0x200000LL, 0x03FFFFFFFFLL},
         "\x1\x80\x1\x80\x80\x80\x1\xFF\xFF\xFF\xFF?",
         12,
         "\n\f"},
        // Multiple items.
        {{1, 0xdeadbeef, 0x0aaabbbbccccddddL, 5},
         "\x1\xEF\xFD\xB6\xF5\r\xDD\xBB\xB3\xE6\xBC\xF7\xAE\xD5\n\x5",
         16,
         "\n\x10"},
        {{1, 2, 3, 4, 5, 6, 7, 8, 9, 0xA, 0xB}, "\x1\x2\x3\x4\x5\x6\a\b\t\n\v", 11, "\n\v"}};

INSTANTIATE_TEST_SUITE_P(PackedSerializationTestCases, PackedSerializationTest,
                         ::testing::ValuesIn(packedCases));

TEST(EncoderTest, SerializeToPackedStringAllClearsPrepopulatedString) {
    std::string empty;
    std::string prepopulated = "some leftovers";
    std::vector<int64_t> v = {1, 2, 3, 4, 5, 6, 7, 8, 9, 0xA, 0xB};
    Encoder::SerializeToPackedStringAll(v.begin(), v.end(), &empty);
    Encoder::SerializeToPackedStringAll(v.begin(), v.end(), &prepopulated);
    EXPECT_EQ(prepopulated, "\x1\x2\x3\x4\x5\x6\a\b\t\n\v");

    EXPECT_EQ(empty, prepopulated);
}

////////////////////////////////////////////////////////////////////////////////
// ------------- Tests for SerializeToDiffEncodedPackedStringAll ------------ //

struct DiffPackedEncodingTupleParam {
    std::vector<int64_t> values;
    const char* encoding;
    int8_t encoding_length;
    const char* proto_header;
};

class DiffPackedSerializationTest : public ::testing::TestWithParam<DiffPackedEncodingTupleParam> {
};

TEST_P(DiffPackedSerializationTest, CorrectDiffPackedEncoding) {
    DiffPackedEncodingTupleParam params = GetParam();
    std::string packed;

    Encoder::SerializeToDiffEncodedPackedStringAll(params.values.begin(), params.values.end(),
                                                   &packed);
    std::string_view expected(params.encoding, params.encoding_length);
    EXPECT_EQ(packed, expected);
    EXPECT_EQ(packed.length(), static_cast<size_t>(params.encoding_length));

    android::util::ProtoOutputStream proto_stream;
    Encoder::SerializeToProtoDiffEncodedPackedStringAll(
            params.values.begin(), params.values.end(),
            zetasketch::android::KllQuantilesStateProto::Compactor::kDiffEncodedPackedValues,
            &proto_stream);
    std::string out;
    proto_stream.serializeToString(&out);

    std::string proto_expected(params.proto_header);
    proto_expected.append(params.encoding,
                          params.encoding_length ? static_cast<size_t>(params.encoding_length) : 1);
    EXPECT_EQ(out, proto_expected);
}

const DiffPackedEncodingTupleParam diffPackedCases[] = {
        {{}, "", 0, "\x12"},
        {{0x1LL}, "\x1\0", 1, "\x12\x1"},
        // Encoded differences.
        {{0x80LL - 0x1LL}, "\x7F", 1, "\x12\x1"},
        {{0x200000LL - 0x80LL}, "\x80\xFF\x7F", 3, "\x12\x3"},
        {{0x03FFFFFFFFLL - 0x200000LL}, "\xFF\xFF\xFF\xFE?", 5, "\x12\x5"},
        {{0xdeadbeef - 1}, "\xEE\xFD\xB6\xF5\r", 5, "\x12\x5"},
        {{0xdeadbeef - 5}, "\xEA\xFD\xB6\xF5\r", 5, "\x12\x5"},
        {{0x0aaabbbbccccddddL - 0xdeadbeef}, "\xEE\xBD\xFC\xF0\xAE\xF7\xAE\xD5\n", 9, "\x12\x9"},
        {{5 - 0x0aaabbbbccccddddL}, "\xA8\xC4\xCC\x99\xC3\x88\xD1\xAA\xF5\x1", 10, "\x12\n"},
        {{7 - 9}, "\xFE\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1", 10, "\x12\n"},
        {{10 - 7}, "\x3", 1, "\x12\x1"},
        {{1 - 10}, "\xF7\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1", 10, "\x12\n"},
        {{5 - 1}, "\x4", 1, "\x12\x1"},
        {{6 - 5}, "\x1", 1, "\x12\x1"},
        {{3 - 6}, "\xFD\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1", 10, "\x12\n"},
        {{2 - 4}, "\xFE\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1", 10, "\x12\n"},
        {{8 - 2}, "\x6", 1, "\x12\x1"},
        // Multiple items.
        {{0x1LL, 0x80LL, 0x200000LL, 0x03FFFFFFFFLL},
         "\x1\x7F\x80\xFF\x7F\xFF\xFF\xFF\xFE?",
         10,
         "\x12\n"},
        {{1, 0xdeadbeef, 0x0aaabbbbccccddddL, 5},
         "\x1\xEE\xFD\xB6\xF5\r\xEE\xBD\xFC\xF0\xAE\xF7\xAE\xD5\n\xA8\xC4\xCC\x99"
         "\xC3\x88\xD1\xAA\xF5\x1",
         25,
         "\x12\x19"},
        {{1, 5, 0xdeadbeef, 0x0aaabbbbccccddddL},
         "\x1\x4\xEA\xFD\xB6\xF5\r\xEE\xBD\xFC\xF0\xAE\xF7\xAE\xD5\n",
         16,
         "\x12\x10"},
        {{1, 2, 3, 4, 5, 6, 7, 8, 9, 0xA, 0xB}, "\x1\x1\x1\x1\x1\x1\x1\x1\x1\x1\x1", 11, "\x12\v"},
        // Unsorted items.
        {{9, 7, 10, 1, 5, 6, 3, 4, 2, 8},
         "\t\xFE\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1\x3\xF7\xFF\xFF\xFF\xFF\xFF\xFF"
         "\xFF\xFF\x1\x4\x1\xFD\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x1\x1\xFE\xFF\xFF"
         "\xFF\xFF\xFF\xFF\xFF\xFF\x1\x6",
         46,
         "\x12."}};

INSTANTIATE_TEST_SUITE_P(DiffPackedSerializationTestCases, DiffPackedSerializationTest,
                         ::testing::ValuesIn(diffPackedCases));

TEST(EncoderTest, SerializeToDiffEncodedPackedStringAllClearsPrepopulatedString) {
    std::string prepopulated = "some leftovers";
    std::vector<int64_t> v = {1, 2, 4, 5, 6, 7, 8, 9, 0xA, 0xB};
    Encoder::SerializeToDiffEncodedPackedStringAll(v.begin(), v.end(), &prepopulated);
    EXPECT_EQ(prepopulated, "\x1\x1\x2\x1\x1\x1\x1\x1\x1\x1");
}

}  // namespace
}  // namespace dist_proc::aggregation::encoding
