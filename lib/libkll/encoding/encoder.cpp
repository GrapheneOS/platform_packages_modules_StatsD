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

#include <android/util/ProtoOutputStream.h>

#include <cstdint>
#include <string>
#include <vector>

#include "kll-quantiles.pb.h"
#include "varint.h"

namespace dist_proc::aggregation::encoding {

void Encoder::AppendToString(const int64_t src, std::string* dst) {
    char buf[kMaxLength];
    Encoder enc(buf, kMaxLength);
    assert(Varint::Length64(src) <= kMaxLength);
    // We encode int64s as uint64s.
    enc.put_varint64(static_cast<uint64_t>(src));
    dst->append(enc.base(), enc.length());
}

void Encoder::SerializeToPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                         std::vector<int64_t>::const_iterator end,
                                         std::string* dst) {
    dst->clear();
    for (; begin != end; ++begin) {
        Encoder::AppendToString(*begin, dst);
    }
}

void Encoder::SerializeToProtoPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                              std::vector<int64_t>::const_iterator end,
                                              uint64_t fieldId,
                                              android::util::ProtoOutputStream* proto) {
    size_t total_size = 0;
    for (auto it = begin; it != end; ++it) {
        total_size += Varint::Length64(static_cast<uint64_t>(*it));
    }

    proto->writeLengthDelimitedHeader(static_cast<uint32_t>(fieldId), total_size);
    for (auto it = begin; it != end; ++it) {
        proto->writeRawVarint(static_cast<uint64_t>(*it));
    }
}
void Encoder::SerializeToDiffEncodedPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                                    std::vector<int64_t>::const_iterator end,
                                                    std::string* dst) {
    dst->clear();
    int64_t last_value = 0;
    for (; begin != end; ++begin) {
        Encoder::AppendToString(*begin - last_value, dst);
        last_value = *begin;
    }
}

void Encoder::SerializeToProtoDiffEncodedPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                                         std::vector<int64_t>::const_iterator end,
                                                         uint64_t fieldId,
                                                         android::util::ProtoOutputStream* proto) {
    size_t total_size = 0;
    int64_t last_value = 0;
    for (auto it = begin; it != end; ++it) {
        total_size += Varint::Length64(static_cast<uint64_t>(*it - last_value));
        last_value = *it;
    }

    proto->writeLengthDelimitedHeader(static_cast<uint32_t>(fieldId), total_size);
    last_value = 0;
    for (auto it = begin; it != end; ++it) {
        proto->writeRawVarint(static_cast<uint64_t>(*it - last_value));
        last_value = *it;
    }
}
}  // namespace dist_proc::aggregation::encoding
