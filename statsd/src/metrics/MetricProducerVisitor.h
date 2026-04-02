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

#ifndef METRIC_PRODUCER_VISITOR_H
#define METRIC_PRODUCER_VISITOR_H

namespace android {
namespace os {
namespace statsd {

class MetricProducer;
class RestrictedEventMetricProducer;

class MetricProducerVisitor {
public:
    virtual void visit(MetricProducer& metricProducer) {};
    virtual void visit(RestrictedEventMetricProducer& metricProducer) {};

    virtual ~MetricProducerVisitor() = default;
};

}  // namespace statsd
}  // namespace os
}  // namespace android
#endif  // METRIC_PRODUCER_VISITOR_H
