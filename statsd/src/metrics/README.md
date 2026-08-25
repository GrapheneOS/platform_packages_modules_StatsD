# JourneyMetric in StatsD

`JourneyMetric` is a stateful sequence aggregator in `statsd` designed to track and analyze **Critical User Journeys (CUJs)**.

Unlike traditional metrics that count discrete events or measure simple durations, `JourneyMetric` manages in-flight "sessions" across time. It uses a combination of a state machine and unique identifiers (Join Keys) to stitch related events together, supporting concurrent journeys of the same type.

---

## 1. Core Architecture & Configuration

A journey is defined in `statsd_config.proto` under `JourneyMetric`. It consists of a **Start Event**, an **End Event**, and optional **Intermediary, Required, and Excluded Events**.

### Event Stitching (Join Keys)
To support concurrent journeys (e.g., two different apps initiating Bluetooth bonding simultaneously), events are stitched together using common fields (e.g., UID or a Session ID) mapped back to the Start event's **Join Key** based on the configured `JourneyEventLink`.

### Granular Output Filtering (Zero-Overhead Design)
To balance on-device memory constraints with cloud debuggability, `JourneyMetric` uses an optional `FieldFilter output_filter` message on events. By default, events are "Silent" (used for state machine transitions but never uploaded when `output_filter` is unset). Developers can opt-in to lightweight logging (timestamps and role only, by setting an empty `FieldFilter`) or detailed logging (by configuring specific fields to preserve or setting `include_all` to true).

### Proto Definitions (`statsd_config.proto`)

```protobuf
message JourneyStartEvent {
  optional int64 matcher_id = 1;
  optional FieldMatcher join_key = 2; // Establishes the session ID

  // If set, event will be written to the report.
  // If output_filter.include_all=true or fields/omit_fields is specified,
  // event is DETAILED (includes atom payload).
  // If set as an empty FieldFilter (include_all=false, no fields), event is
  // LIGHTWEIGHT (event metadata only: timestamp, role).
  // If unset, event is SILENT (not written to report).
  optional FieldFilter output_filter = 3;
}

message JourneyLinkedEvent {
  optional int64 matcher_id = 1;
  optional JourneyEventLink link = 2; // Maps this event's fields to the Start join_key

  optional FieldFilter output_filter = 3;
}

message OrJourneyEventGroup {
  repeated JourneyLinkedEvent events = 1;
}

message JourneyMetric {
  optional int64 id = 1;
  optional JourneyStartEvent start = 2;
  optional JourneyLinkedEvent end = 3;

  repeated JourneyLinkedEvent intermediary = 4;

  // Timeout window. If not set, defaults to 10 minutes.
  optional int64 time_out_ms = 5;
  optional int32 max_active_journeys = 6; // Guardrail limit (defaults to 800)

  // ALL groups specified here must be satisfied (AND relation).
  // A strictly required event is represented as a group containing a single event.
  repeated OrJourneyEventGroup and_required_groups = 7;

  repeated JourneyLinkedEvent excluded_events = 8;

  enum MultipleEventBounds {
    LAST_START_TO_FIRST_END = 1;
    FIRST_START_TO_FIRST_END = 2;
  }
  optional MultipleEventBounds event_bounds = 9 [default = LAST_START_TO_FIRST_END];

  // Guardrail limit on event occurrences per session (defaults to 100, clamped [2, 1000]).
  optional int32 max_events_per_journey = 10;
}
```

---

## 2. The Stateful State Machine

The metric is managed by `JourneyMetricProducer`, which maintains a state machine for each active session (keyed by the resolved Join Key).

```
          [ Start Event (New Join Key) ]
                         │
                         ▼
                 ┌───────────────┐
                 │    ACTIVE     │◄─── [ Intermediary Event ] (Record)
                 └───────┬───────┘◄─── [ Required Event ] (Mark present)
                         │
         ┌───────────────┼───────────────┬───────────────┐
         ▼               ▼               ▼               ▼
   [ End Event ]   [ End Event ]    [ Excluded ]    [ Timeout ]
   (All Req Met)   (Missing Req)     (Occurred)     (Duration > Max)
         │               │               │               │
         ▼               ▼               ▼               ▼
       SUCCESS         INVALID_        INVALID_        TIME_OUT
                  MISSING_REQUIRED  CONTAINING_EXCLUDED
```

### State Transitions
1.  **Initialization & Duplicate Starts**:
    *   A matched `start` event with a unique Join Key creates a new active session in `mActiveCujs`.
    *   If a subsequent `start` event arrives for an existing active session:
        *   **`LAST_START_TO_FIRST_END`** (default): The existing session is cleanly restarted from the new start event (previous events are discarded).
        *   **`FIRST_START_TO_FIRST_END`**: The subsequent start event is ignored, preserving the initial start timestamp and accumulated events.
2.  **Timeout**: If the session duration exceeds `time_out_ms`, it transitions to `TIME_OUT` and is evicted.
3.  **Excluded Event**: If an `excluded_event` matching the Join Key occurs, the journey terminates immediately as `INVALID_CONTAINING_EXCLUDED`.
4.  **Required Event Groups**: The configuration defines a list of required groups (`and_required_groups`). For the journey to be successful, **ALL** of these groups must be satisfied. An `OrJourneyEventGroup` is satisfied if **ANY** of its configured `JourneyLinkedEvent`s occur (and match the link, if a `JourneyEventLink` is configured).
5.  **End Event**: When the `end` event matches the Join Key, `statsd` checks if all `and_required_groups` are satisfied:
    *   **Yes**: Transitions to `SUCCESS`.
    *   **No**: Transitions to `INVALID_MISSING_REQUIRED`.

---

## 3. Output Report Structure (`stats_log.proto`)

When a journey session finishes, it writes its results to the `StatsLogReport`.

```protobuf
message JourneyEvent {
  enum EventRole {
    UNKNOWN = 0;
    START = 1;
    END = 2;
    INTERMEDIARY = 3;
    REQUIRED = 4;
    EXCLUDED = 5;
  }
  optional EventRole role = 2;

  // Populated only when JourneyStartEvent.output_filter or JourneyLinkedEvent.output_filter is configured.
  // Contains deduplicated atom payload and nanosecond timestamps.
  optional AggregatedAtomInfo aggregated_atom_info = 3;
}

message Journey {
  enum JourneyState {
    UNKNOWN = 0;
    SUCCESS = 1;
    TIME_OUT = 2;
    INVALID_MISSING_REQUIRED = 3;
    INVALID_CONTAINING_EXCLUDED = 4;
  }
  optional JourneyState state = 1;
  optional int64 duration_millis = 2;
  repeated JourneyEvent journey_events = 3;
  optional bool events_truncated = 4;
}

message JourneyMetricData {
  optional DimensionsValue join_key = 1;
  repeated Journey journeys = 2;
  repeated DimensionsValue join_key_leaf_values = 3;
}
```

### Behavior in Non-Success States (Failures & Timeouts)
`journey_events` are populated for **all** final states because sequence tracking is critical for diagnosing failures:
*   **`TIME_OUT`**: Outputs all events that occurred up to the timeout (helps locate where the journey got stuck).
*   **`INVALID_CONTAINING_EXCLUDED`**: Outputs all events up to the Excluded event (identifies the exact killer event).
*   **`INVALID_MISSING_REQUIRED`**: Outputs the full start-to-end sequence (helps identify which required step was skipped).

---

## 4. Concrete Example: Bluetooth Bonding

Below is a config example representing a Bluetooth Bonding journey. It utilizes **Granular Output Filtering** to capture packages and profiles while completely silencing intermediate steps to save memory.

```protobuf
journey_metric {
  id: 99999
  time_out_ms: 20000 # 20 seconds

  # START: Stitch using first UID in the attribution chain.
  # Capture the calling package name, but omit all other fields.
  start {
    matcher_id: 101 # BONDING_STARTED
    join_key {
      field: 1 # attribution_node
      position: FIRST
      child { field: 1 } # uid
    }
    output_filter {
      fields { field: 2 } # calling_package
    }
  }

  # END: Link back to the start UID.
  # Capture only the profile ID (field 3).
  end {
    matcher_id: 102 # PROFILE_CONNECTED
    link {
      fields_in_event {
        field: 1 # attribution_node
        position: FIRST
        child { field: 1 } # uid
      }
      fields_in_start {
        field: 1 # attribution_node
        position: FIRST
        child { field: 1 } # uid
      }
    }
    output_filter {
      fields { field: 3 } # profile_id
    }
  }

  # EXCLUDED: If bonding state resets to NONE, the journey fails.
  # Track this silently (omitting output_filter -> 0 output bytes!).
  excluded_events {
    matcher_id: 103 # BOND_STATE_IS_NONE
    link {
      fields_in_event {
        field: 1 # attribution_node
        position: FIRST
        child { field: 1 } # uid
      }
      fields_in_start {
        field: 1 # attribution_node
        position: FIRST
        child { field: 1 } # uid
      }
    }
  }
}
```
