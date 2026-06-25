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
#pragma once

#include <android/util/ProtoOutputStream.h>

#include <cstdint>
#include <string>
#include <vector>

#include "varint.h"

namespace dist_proc::aggregation::encoding {

class Encoder {
public:
    // Initialize encoder to encode into "buf"
    Encoder(void* buf, size_t maxn);
    static void AppendToString(const int64_t src, std::string* dst);

    static void SerializeToPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                           std::vector<int64_t>::const_iterator end,
                                           std::string* dst);

    static void SerializeToProtoPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                                std::vector<int64_t>::const_iterator end,
                                                uint64_t fieldId,
                                                android::util::ProtoOutputStream* proto);

    // Computes the diff encoding of values in [begin + 1, end) except for the
    // first value that remains unchanged and serializes all of them to *dst.
    // Serialized values are encoded one after another in the resulting
    // output, e.g. {1, 3, 4, 6, 7} => "\x1\x2\x1\x2\x1"
    static void SerializeToDiffEncodedPackedStringAll(std::vector<int64_t>::const_iterator begin,
                                                      std::vector<int64_t>::const_iterator end,
                                                      std::string* dst);

    static void SerializeToProtoDiffEncodedPackedStringAll(
            std::vector<int64_t>::const_iterator begin, std::vector<int64_t>::const_iterator end,
            uint64_t fieldId, android::util::ProtoOutputStream* proto);

private:
    // Max number of bytes needed to encode 64 bits as a varint (= ceil(64 / 7)).
    static const int8_t kMaxLength = 10;
    // buf_ points into the orig_ buffer, just past the last encoded byte.
    unsigned char* buf_ = nullptr;
    // limits_ points just past the last allocated byte in the orig_ buffer.
    [[maybe_unused]] unsigned char* limit_ = nullptr;
    // orig_ points to the start of the encoding buffer, whether or not the
    // Encoder owns it.
    unsigned char* orig_ = nullptr;

    void put_varint64(uint64_t v);

    // Return number of bytes encoded so far.
    size_t length() const;

    // Return ptr to start of encoded data.
    const char* base() const {
        return reinterpret_cast<const char*>(orig_);
    }
};

inline Encoder::Encoder(void* b, size_t maxn)
    : buf_(reinterpret_cast<unsigned char*>(b)),
      limit_(reinterpret_cast<unsigned char*>(b) + maxn),
      orig_(reinterpret_cast<unsigned char*>(b)) {
}

inline size_t Encoder::length() const {
    assert(buf_ >= orig_);
    assert(buf_ <= limit_);
    return buf_ - orig_;
}

inline void Encoder::put_varint64(uint64_t v) {
    buf_ = reinterpret_cast<unsigned char*>(Varint::Encode64(reinterpret_cast<char*>(buf_), v));
}

}  // namespace dist_proc::aggregation::encoding
