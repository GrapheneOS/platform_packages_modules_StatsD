#pragma once

// TODO(b/194872653): Remove the friend class and the build dependencies once
// the feature is publicly available.
#include "kll.h"

namespace dist_proc::aggregation {

// The class is used as a friend class in KllQuantileOptions to access the
// private method that enables the diff encoding. It is used for the testing
// environments until the feature is available to the public.
class KllDiffEncodingForTest {
public:
    // Wrapper method used to set the diff encoding to true, using the private
    // method from KllQuantileOptions.
    static void set_use_diff_encoding(KllQuantileOptions& kll_options) {
        kll_options.set_use_diff_encoding(true);
    }
};

}  // namespace dist_proc::aggregation
