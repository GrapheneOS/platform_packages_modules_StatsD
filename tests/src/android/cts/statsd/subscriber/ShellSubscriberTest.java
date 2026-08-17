/*
 * Copyright (C) 2019 The Android Open Source Project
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
package android.cts.statsd.subscriber;

import static com.google.common.truth.Truth.assertThat;

import com.android.compatibility.common.util.CpuFeatures;
import com.android.internal.os.StatsdConfigProto;
import com.android.os.AtomsProto;
import com.android.os.AtomsProto.Atom;
import com.android.os.ShellConfig;
import com.android.os.statsd.ShellDataProto;
import com.android.tradefed.device.CollectingByteOutputReceiver;
import com.android.tradefed.device.DeviceNotAvailableException;
import com.android.tradefed.device.ITestDevice;
import com.android.tradefed.log.LogUtil;
import com.android.tradefed.testtype.DeviceJUnit4ClassRunner;
import com.android.tradefed.testtype.junit4.BaseHostJUnit4Test;
import com.android.tradefed.util.RunUtil;

import com.google.common.io.Files;
import com.google.common.truth.Expect;
import com.google.protobuf.InvalidProtocolBufferException;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

import org.junit.After;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.runner.RunWith;

import android.cts.statsdatom.lib.AtomTestUtils;

/**
 * Statsd shell data subscription test.
 */
@RunWith(DeviceJUnit4ClassRunner.class)
public class ShellSubscriberTest extends BaseHostJUnit4Test {
    private static final int SUBSCRIPTION_TIMEOUT_SEC = 60;
    private static final int BREADCRUMB_LABEL = 1;
    private int sizetBytes;
    private ExecutorService mExecutor;

    @Rule
    public final Expect expect = Expect.create();

    @Before
    public void setUp() throws Exception {
        sizetBytes = getSizetBytes();
        mExecutor = Executors.newCachedThreadPool();
        // Use regex bracket trick ([d]) to prevent pkill -f from matching its own
        // invoking shell wrapper (sh -c 'pkill -f ...') and killing itself prematurely.
        getDevice().executeShellCommand("pkill -f \"cmd stats [d]ata-subscribe\"");
        RunUtil.getDefault().sleep(2000);
    }

    @After
    public void tearDown() throws Exception {
        if (mExecutor != null) {
            mExecutor.shutdownNow();
        }
        // Use regex bracket trick ([d]) to prevent pkill -f from matching its own
        // invoking shell wrapper (sh -c 'pkill -f ...') and killing itself prematurely.
        getDevice().executeShellCommand("pkill -f \"cmd stats [d]ata-subscribe\"");
    }

    private static class CountdownReceiver extends CollectingByteOutputReceiver {
        private final CountDownLatch mLatch;
        private final int mSizetBytes;
        private int mDataCount;

        CountdownReceiver(CountDownLatch latch, int dataCount, int sizetBytes) {
            mLatch = latch;
            mDataCount = dataCount;
            mSizetBytes = sizetBytes;
        }

        @Override
        public synchronized void addOutput(byte[] data, int offset, int length) {
            super.addOutput(data, offset, length);
            if (mDataCount > 0 && length > mSizetBytes) {
                mDataCount--;
                mLatch.countDown();
            }
        }
    }

    @Test
    public void testShellSubscription() throws Exception {
        if (sizetBytes < 0) {
            return;
        }

        CollectingByteOutputReceiver receiver = startSubscription();
        checkOutput(receiver);

        receiver.cancel();
    }

    // This is testShellSubscription but 5x
    @Test
    public void testShellSubscriptionReconnect() throws Exception {
        int numOfSubs = 5;
        if (sizetBytes < 0) {
            return;
        }

        for (int i = 0; i < numOfSubs; i++) {
            CollectingByteOutputReceiver receiver = startSubscription();
            checkOutput(receiver);
            receiver.cancel();
        }
    }

    // Tests that only max 20 subscriptions are active at a time.
    // -Runs maximum number of active subscriptions (20) at once.
    // -Attempt to run one more subscription, which will fail.
    @Test
    public void testShellMaxSubscriptions() throws Exception {
        // Maximum number of active subscriptions, set in ShellSubscriber.h
        final int maxSubs = 20;
        if (sizetBytes < 0) {
            return;
        }
        CollectingByteOutputReceiver[] receivers = new CollectingByteOutputReceiver[maxSubs + 1];
        Future<Boolean>[] futures = new Future[maxSubs + 1];
        ShellConfig.ShellSubscription config = createConfig();
        byte[] validConfig = makeValidConfig(config);

        // Push the shell config file to the device
        String remotePath = pushShellConfigToDevice(validConfig);

        String cmd = "cat " + remotePath + " |  cmd stats data-subscribe "
            + SUBSCRIPTION_TIMEOUT_SEC;

        // Up to 20 subscriptions will receive 1 atom event each and use the same latch.
        // There can be an active subscription started outside this test so it's possible not all
        // 20 subscriptions are started.
        CountDownLatch latch = new CountDownLatch(maxSubs);

        for (int i = 0; i < maxSubs; i++) {
            receivers[i] = new CountdownReceiver(latch, /*dataCount=*/1, sizetBytes);

            final CollectingByteOutputReceiver receiver = receivers[i];

            futures[i] = mExecutor.submit(() -> {
                // Execute shell command without any timeout.
                getDevice().executeShellCommand(cmd, receiver,
                        /*maxTimeToOutputShellResponse=*/0, /*timeUnit=*/null,
                        /*retryAttempts=*/0);

                // This return value is unused but it forces the Callable interface to be used
                // instead of Runnable. Callable interface has throws declaration in the
                // definition which is what we need to avoid having to handle exceptions here.
                return true;
            });
            LogUtil.CLog.d("Starting new shell subscription.");
        }

        // Wait to make sure all subscription clients are initialized
        RunUtil.getDefault().sleep(2_000);

        // ShellSubscriber only allows max 20 subscriptions at a time. This is the 21st which will
        // be ignored
        receivers[maxSubs] = new CollectingByteOutputReceiver();
        final CollectingByteOutputReceiver receiver = receivers[maxSubs];
        futures[maxSubs] = mExecutor.submit(() -> {
            getDevice().executeShellCommand(cmd, receiver,
                    /*maxTimeToOutputShellResponse=*/0, /*timeUnit=*/null,
                    /*retryAttempts=*/0);
            return true;
        });

        // Wait in case the 21st subscription gets initialized even though it shouldn't.
        RunUtil.getDefault().sleep(2_000);

        // Pushed event.
        AtomTestUtils.sendAppBreadcrumbReportedAtom(getDevice(),
                AtomsProto.AppBreadcrumbReported.State.UNSPECIFIED.getNumber(), BREADCRUMB_LABEL);

        // Sleep up to 10 seconds to make sure the event is processed.
        latch.await(10, TimeUnit.SECONDS);

        // Some of the 20 subscriptions should have received the event.
        expect.withMessage("latch did not count down at all")
            .that(latch.getCount()).isLessThan(maxSubs);

        // Ensure that the 21st subscription got rejected and has an empty output
        byte[] output = receivers[maxSubs].getOutput();
        expect.that(output).isEmpty();

        // Terminate all subscriptions.
        for (int i = 0; i <= maxSubs; i++) {
            receivers[i].cancel();
        }

        // Remove config from device if not already deleted
        getDevice().executeShellCommand("rm " + remotePath);
    }

    private int getSizetBytes() throws Exception {
        ITestDevice device = getDevice();
        if (CpuFeatures.isArm64(device)) {
            return 8;
        }
        if (CpuFeatures.isArm32(device)) {
            return 4;
        }
        return -1;
    }

    private ShellConfig.ShellSubscription createConfig() {
        return ShellConfig.ShellSubscription.newBuilder()
                .addPushed(StatsdConfigProto.SimpleAtomMatcher.newBuilder()
                                .setAtomId(Atom.APP_BREADCRUMB_REPORTED_FIELD_NUMBER)
                                .addFieldValueMatcher(
                                        StatsdConfigProto.FieldValueMatcher.newBuilder()
                                                .setField(2)
                                                .setEqInt(BREADCRUMB_LABEL))
                                .build())
                .build();
    }

    private byte[] makeValidConfig(ShellConfig.ShellSubscription config) {
        int length = config.toByteArray().length;
        byte[] validConfig = new byte[sizetBytes + length];
        System.arraycopy(IntToByteArrayLittleEndian(length), 0, validConfig, 0, sizetBytes);
        System.arraycopy(config.toByteArray(), 0, validConfig, sizetBytes, length);
        return validConfig;
    }

    private String pushShellConfigToDevice(byte[] validConfig) throws Exception {
        File configFile = File.createTempFile("shellconfig", ".config");
        configFile.deleteOnExit();
        Files.write(validConfig, configFile);
        String remotePath = "/data/local/tmp/" + configFile.getName();
        getDevice().pushFile(configFile, remotePath);
        return remotePath;
    }

    // Starts a subscription and stores shell output in the returned receiver.
    // Must call cancel() on the returned receiver to end the subscription.
    private CollectingByteOutputReceiver startSubscription() throws Exception {
        ShellConfig.ShellSubscription config = createConfig();
        CollectingByteOutputReceiver receiver = new CollectingByteOutputReceiver();
        LogUtil.CLog.d("Uploading the following config:\n" + config.toString());
        byte[] validConfig = makeValidConfig(config);

        // Push the shell config file to the device
        String remotePath = pushShellConfigToDevice(validConfig);

        String cmd = "cat " + remotePath + " |  cmd stats data-subscribe "
            + SUBSCRIPTION_TIMEOUT_SEC;

        // Run data-subscribe on a thread
        mExecutor.submit(() -> {
            getDevice().executeShellCommand(cmd, receiver,
                    /*maxTimeToOutputShellResponse=*/0, /*timeUnit=*/null,
                    /*retryAttempts=*/0);
            return true;
        });
        LogUtil.CLog.d("Starting new shell subscription.");

        // Sleep a second to make sure subscription is initiated
        RunUtil.getDefault().sleep(1000);

        // Pushed event.
        AtomTestUtils.sendAppBreadcrumbReportedAtom(getDevice(),
                AtomsProto.AppBreadcrumbReported.State.UNSPECIFIED.getNumber(), BREADCRUMB_LABEL);

        // Sleep 2 seconds to make sure the event is processed.
        RunUtil.getDefault().sleep(2000);

        // Remove config from device if not already deleted
        getDevice().executeShellCommand("rm " + remotePath);
        return receiver;
    }

    private byte[] IntToByteArrayLittleEndian(int length) {
        ByteBuffer b = ByteBuffer.allocate(sizetBytes);
        b.order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(length);
        return b.array();
    }

    // We do not know how much data will be returned, but we can check the data format.
    private boolean checkOutput(CollectingByteOutputReceiver receiver) throws Exception {
        int atomCount = 0;
        int startIndex = 0;

        byte[] output = receiver.getOutput();
        LogUtil.CLog.d("output length in checkOutput: " + output.length);
        expect.that(output.length).isGreaterThan(0);
        while (output.length > startIndex) {
            if (output.length < startIndex + sizetBytes) {
                expect.withMessage("output.length < startIndex + sizetBytes check failed").fail();
                return false;
            }
            int dataLength = readSizetFromByteArray(output, startIndex);
            if (dataLength == 0) {
                // We have received a heartbeat from statsd. This heartbeat isn't accompanied by any
                // atoms so return to top of while loop.
                startIndex += sizetBytes;
                continue;
            }
            if (output.length < startIndex + sizetBytes + dataLength) {
                expect.withMessage(
                        "output.length < startIndex + sizetBytes + dataLength check failed").fail();
                return false;
            }

            ShellDataProto.ShellData data = null;
            int dataStart = startIndex + sizetBytes;
            int dataEnd = dataStart + dataLength;
            data = ShellDataProto.ShellData.parseFrom(
                    Arrays.copyOfRange(output, dataStart, dataEnd));

            for (int k = 0; k < data.getAtomCount(); k++) {
                if (data.getAtom(k).hasAppBreadcrumbReported()) {
                    AtomsProto.AppBreadcrumbReported atom =
                            data.getAtom(k).getAppBreadcrumbReported();
                    if (atom.getLabel() == BREADCRUMB_LABEL && atom.getState().getNumber() == 1) {
                        atomCount++;
                        break;
                    }
                }
            }
            startIndex += sizetBytes + dataLength;
        }
        if (atomCount <= 0) {
            expect.withMessage("atomCount should be over 0").fail();
            return false;
        }
        return true;
    }

    // Converts the bytes in range [startIndex, startIndex + sizetBytes) from a little-endian array
    // into an integer. Even though sizetBytes could be greater than 4, we assume that the result
    // will fit within an int.
    private int readSizetFromByteArray(byte[] arr, int startIndex) {
        int value = 0;
        for (int j = 0; j < sizetBytes; j++) {
            value += ((int) arr[j + startIndex] & 0xffL) << (8 * j);
        }
        return value;
    }
}
