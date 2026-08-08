# AI Agent Guidelines for StatsD Development

This document provides guidelines, common workflows, and commands for AI agents working on the StatsD module.

## Environment Setup
StatsD is a native platform module. You must initialize the Android build environment before running any build or test commands.

```bash
source build/envsetup.sh
# Use the lunch target matching the connected device or leftovers file
lunch cf_x86_64_phone-trunk_staging-eng
```

## Building StatsD
Always use the `build_sdk` tool from the workspace root to compile changes. Do NOT use raw `m` commands.

*   **Build StatsD APEX**:
    ```bash
    build_sdk build '{"targets": ["com.google.android.os.statsd"]}'
    ```
*   **Build StatsD Benchmarks**:
    ```bash
    build_sdk build '{"targets": ["statsd_benchmark"]}'
    ```

## Installing StatsD APEX (for CTS/MTS testing)
To install the built APEX onto a device for testing:

```bash
adb install -r --staged $OUT/system/apex/com.google.android.os.statsd.apex
adb reboot
```
> [!NOTE]
> Installing the APEX is primarily necessary for running CTS/MTS tests. It is usually not needed if you are only running local unit tests.

## Running Tests
Prefer using `atest` for running tests.

*   **Unit Tests**:
    ```bash
    atest statsd_test
    ```
*   **Host/CTS Tests**:
    ```bash
    atest CtsStatsdHostTestCases
    ```
*   **Debugging Flaky Tests**:
    ```bash
    # Run a test multiple times to detect flakiness
    atest --iterations 10 CtsStatsdHostTestCases:<test_class>#<test_method>
    # Rerun until failure
    atest --rerun-until-failure 10 CtsStatsdHostTestCases:<test_class>#<test_method>
    ```

## Testing Guidelines
StatsD tests are located under `packages/modules/StatsD/statsd/tests`.

*   **Test Types**:
    *   **Unit Tests**: For testing isolated logic within a class. Located in subdirectories of `tests/` (e.g., `tests/metrics/`).
    *   **End-to-End (E2E) Tests**: For testing the entire pipeline (config ingestion -> event injection -> reporting). Located in `tests/e2e/`.
*   **Best Practices**:
    *   **Reuse Helpers**: Prioritize using helper functions in [`statsd_test_util.h`](file:///usr/local/google/home/muhammadq/android/main/packages/modules/StatsD/statsd/tests/statsd_test_util.h) for config creation and event simulation.
    *   **Use Custom Matchers**: Use custom GTest matchers in [`gtest_matchers.h`](file:///usr/local/google/home/muhammadq/android/main/packages/modules/StatsD/lib/libstatsgtestmatchers/include/gtest_matchers.h) for clean assertions on metric data.
    *   **Fake Pullers**: For E2E tests involving pulled atoms, register fake pullers via `StatsLogProcessorOptions`.

## Running Benchmarks
To run microbenchmarks in `statsd_benchmark`:

1.  Build the benchmark target (see above).
2.  Push the benchmark binary to the device:
    ```bash
    adb push $OUT/data/nativetest64/statsd_benchmark/statsd_benchmark /data/local/tmp/statsd_benchmark
    ```
3.  Execute the benchmark with a filter:
    ```bash
    adb shell /data/local/tmp/statsd_benchmark --benchmark_filter=<benchmark_name>
    ```

## Useful Debugging Commands
Use these commands to inspect StatsD state and logs on the device:

*   **Print StatsD statistics**:
    ```bash
    adb shell cmd stats print-stats
    ```
*   **Print logcat logs for atoms logged to StatsD**:
    ```bash
    adb shell cmd stats print-logs 1  # Turn on
    adb shell cmd stats print-logs 0  # Turn off
    ```
*   **Get device's secure Android ID**:
    ```bash
    adb shell settings get secure android_id
    ```
*   **Show help for other stats commands**:
    ```bash
    adb shell cmd stats --help
    ```

## Verification and Linting (MANDATORY)
Before proposing any diff or committing changes, you **MUST** run `alint` to ensure style and policy compliance.
*   `alint` only analyzes tracked changes. **Stage your changes first** using `git add`.
*   Run the tool from the workspace root targeting the StatsD project root:

```bash
git -C packages/modules/StatsD add <modified_files>
./vendor/unbundled_google/tools/gemini-utils/skills/alint/scripts/run_alint.sh packages/modules/StatsD
```

## Flag-Guarding Policy
*   Any changes to StatsD that introduce new functionality, modify behavior, or have potential performance/resource impact **MUST** be flag-guarded using `aconfig` flags.
*   Refer to the `aconfig` skill for instructions on creating and managing flags.
