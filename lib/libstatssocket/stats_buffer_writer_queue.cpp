/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "stats_buffer_writer_queue.h"

#include <com_android_os_statsd_flags.h>
#include <private/android_filesystem_config.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <chrono>
#include <queue>
#include <thread>

#include "stats_buffer_writer_impl.h"
#include "stats_buffer_writer_queue_impl.h"
#include "stats_socket_loss_reporter.h"
#include "utils.h"

namespace flags = com::android::os::statsd::flags;

namespace {
constexpr int32_t kBootTimeEventElapsedTimeAtomId = 240;
}

BufferWriterQueue::BufferWriterQueue() {
}

BufferWriterQueue::~BufferWriterQueue() {
    terminate();
    // at this stage there can be N elements in the queue for which memory needs to be freed
    // explicitly
    drainQueue();
}

bool BufferWriterQueue::write(const uint8_t* buffer, size_t size, AStatsEventAtomId atomId) {
    Cmd cmd = createWriteBufferCmd(buffer, size, atomId);
    if (cmd.buffer == NULL) {
        return false;
    }
    return pushToQueue(cmd);
}

size_t BufferWriterQueue::getQueueSize() const {
    std::lock_guard lock(mMutex);
    return mCmdQueue.size();
}

void BufferWriterQueue::startWorkerThread() {
    // in Android pthread creation triggers wakelockStateChanged atom logging:
    // to prevent re-entrance here atomic check is added.
    // see http://b/415498159#comment4
    if (!mWorkerThreadStarted.exchange(true, std::memory_order_relaxed)) {
        mWorkThread = std::thread(&BufferWriterQueue::processCommands, this);
    }
}

bool BufferWriterQueue::pushToQueue(const Cmd& cmd) {
    // start worker thread only when there is an actual data to be processed
    startWorkerThread();
    {
        std::lock_guard lock(mMutex);
        if (mCmdQueue.size() >= kQueueMaxSizeLimit) {
            // TODO (b/258003151): add logging info about internal queue overflow with appropriate
            // error code
            return false;
        }
        mCmdQueue.push(cmd);
    }
    if (mWorkAvailable.exchange(1, std::memory_order_release) == 0) {
        mWorkAvailable.notify_one();
    }
    return true;
}

BufferWriterQueue::Cmd BufferWriterQueue::createWriteBufferCmd(const uint8_t* buffer, size_t size,
                                                               AStatsEventAtomId atomId) {
    BufferWriterQueue::Cmd writeCmd;
    writeCmd.atomId = atomId;
    writeCmd.buffer = (uint8_t*)malloc(size);
    if (writeCmd.buffer == NULL) {
        return writeCmd;
    }
    memcpy(writeCmd.buffer, buffer, size);
    writeCmd.size = size;
    return writeCmd;
}

void BufferWriterQueue::terminate() {
    if (mWorkThread.joinable()) {
        mDoTerminate = true;
        Cmd terminateCmd;
        terminateCmd.buffer = NULL;
        pushToQueue(terminateCmd);
        mWorkThread.join();
    }
}

void BufferWriterQueue::drainQueue() {
    std::lock_guard lock(mMutex);
    while (!mCmdQueue.empty()) {
        free(mCmdQueue.front().buffer);
        mCmdQueue.pop();
    }
}

void BufferWriterQueue::processCommands() {
    prctl(PR_SET_NAME, "socket_writer_queue");
    int retryCount = 0;

    while (true) {
        while (mWorkAvailable.load(std::memory_order_acquire) == 0) {
            mWorkAvailable.wait(0, std::memory_order_acquire);
        }

        // temporary thread-local copy
        Cmd cmd;
        {
            std::lock_guard lock(mMutex);
            if (mCmdQueue.empty()) {
                if (mDoTerminate) {
                    return;
                }
                mWorkAvailable.store(0, std::memory_order_relaxed);
                continue;
            }
            cmd = mCmdQueue.front();
        }

        if (cmd.buffer == NULL) {
            // null buffer ptr used as a marker of the termination request
            return;
        }

        // for the final retry if it is failed - the log drop will be noted
        const bool isFinalRetry = ++retryCount >= kQueueRetryCount;
        const bool writeSuccess = handleCommand(cmd, isFinalRetry);
        // when write fails, command remains in the queue and worker thread will
        // try to write it later, until it reaches kQueueRetryCount attempts
        if (writeSuccess || isFinalRetry) {
            retryCount = 0;

            // call free() explicitly here to free memory before the mutex lock
            free(cmd.buffer);
            {
                std::lock_guard lock(mMutex);
                // this will lead to Cmd destructor call which will be no-op since now the
                // buffer is NULL
                mCmdQueue.pop();
                if (mCmdQueue.empty() && !mDoTerminate) {
                    mWorkAvailable.store(0, std::memory_order_relaxed);
                }
            }
        }

        if (mDoTerminate) {
            return;
        }

        // attempt to enforce the logging frequency constraints
        // in case of failed write due to socket overflow the sleep can be longer
        // to not overload socket continuously
        if (!writeSuccess) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kDelayOnFailedWriteMs));
        }
    }
}

bool BufferWriterQueue::handleCommand(const Cmd& cmd, bool doNoteDrop) const {
    // skip log drop if occurs, since the atom remains in the queue and write will be retried
    int ret = write_buffer_to_statsd_impl(cmd.buffer, cmd.size, cmd.atomId, doNoteDrop);
    if (flags::dump_atoms_loss_stats_fix()) {
        if (ret > 0) {
            // try to send socket loss info only when socket connection established
            // and it is proved by previous write that socket is available.
            // decoupled to prevent recursion as `dumpAtomsLossStats` can call to
            // `write_buffer_to_statsd_impl`.
            // below call internally rate limited.
            StatsSocketLossReporter::getInstance().dumpAtomsLossStats();
        }
    }
    return ret > 0;
}

bool write_buffer_to_statsd_queue(const uint8_t* buffer, size_t size, AStatsEventAtomId atomId) {
    static BufferWriterQueue queue;
    return queue.write(buffer, size, atomId);
}

bool should_write_via_queue(uid_t appUid, AStatsEventAtomId atomId) {
    // bootstats is very short living process - queue does not have sufficient
    // time to be drained entirely so writing this atom straight to socket
    if (atomId == kBootTimeEventElapsedTimeAtomId) {
        return false;
    }

    // hard-coded push all atoms to queue for the system user
    if (appUid == AID_SYSTEM) {
        return true;
    }

#ifdef ENABLE_BENCHMARK_SUPPORT
    // some hand-picked atoms to be pushed into the queue
    switch (atomId) {
        case 47:  // APP_BREADCRUMB_REPORTED for statsd_benchmark purpose
            return true;
        default:
            return false;
    }
#endif  // ENABLE_BENCHMARK_SUPPORT
    return false;
}
