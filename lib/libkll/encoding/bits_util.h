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

#include <assert.h>

#include <bit>
#include <cstdint>
#include <limits>

namespace dist_proc::aggregation::encoding {

class BitsUtil {
public:
    // ⌊log2(n)⌋, resp. numbers of bits needed to represent n in binary encoding
    // minus one. Input cannot be zero.
    // Same as util/bits/Bits::Log2FloorNonZero64(..).
    static uint8_t Log2FloorNonZero64(uint64_t n);

private:
    static uint8_t CountLeadingZeros64(uint64_t x);
};

inline uint8_t BitsUtil::Log2FloorNonZero64(uint64_t n) {
    assert(n != 0);
    return std::numeric_limits<uint64_t>::digits - CountLeadingZeros64(n) - 1;
}

inline uint8_t BitsUtil::CountLeadingZeros64(uint64_t x) {
    return static_cast<uint8_t>(std::countl_zero(x));
}

}  // namespace dist_proc::aggregation::encoding
