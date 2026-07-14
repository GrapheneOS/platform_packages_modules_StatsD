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

package android.app;

import static com.google.common.truth.Truth.assertThat;
import static org.junit.Assert.assertThrows;

import android.content.Context;
import android.os.IPullAtomCallback;
import android.os.IPullAtomResultReceiver;
import android.os.IStatsManagerService;
import android.os.IStatsQueryCallback;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import android.util.StatsEvent;
import android.util.StatsEventParcel;

import androidx.test.InstrumentationRegistry;
import androidx.test.filters.SmallTest;
import androidx.test.runner.AndroidJUnit4;

import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;

import java.lang.reflect.Field;
import java.util.List;
import java.util.concurrent.Executor;
import java.util.concurrent.RejectedExecutionException;

@SmallTest
@RunWith(AndroidJUnit4.class)
public final class StatsManagerTest {

    private StatsManager mStatsManager;
    private IPullAtomCallback mRegisteredCallback;

    @Before
    public void setUp() throws Exception {
        Context context = InstrumentationRegistry.getTargetContext();
        mStatsManager = new StatsManager(context);

        IStatsManagerService fakeService = new IStatsManagerService.Stub() {
            @Override
            public void setDataFetchOperation(long configId, PendingIntent pendingIntent,
                    String packageName) {}

            @Override
            public void removeDataFetchOperation(long configId, String packageName) {}

            @Override
            public long[] setActiveConfigsChangedOperation(PendingIntent pendingIntent,
                    String packageName) {
                return new long[0];
            }

            @Override
            public void removeActiveConfigsChangedOperation(String packageName) {}

            @Override
            public void setBroadcastSubscriber(long configKey, long subscriberId,
                    PendingIntent pendingIntent, String packageName) {}

            @Override
            public void unsetBroadcastSubscriber(long configKey, long subscriberId,
                    String packageName) {}

            @Override
            public long[] getRegisteredExperimentIds() {
                return new long[0];
            }

            @Override
            public byte[] getMetadata(String packageName) {
                return new byte[0];
            }

            @Override
            public byte[] getData(long key, String packageName) {
                return new byte[0];
            }

            @Override
            public void addConfiguration(long configId, byte[] config, String packageName) {}

            @Override
            public void removeConfiguration(long configId, String packageName) {}

            @Override
            public void registerPullAtomCallback(int atomTag, long coolDownMillis,
                    long timeoutMillis, int[] additiveFields, IPullAtomCallback pullerCallback) {
                mRegisteredCallback = pullerCallback;
            }

            @Override
            public void unregisterPullAtomCallback(int atomTag) {}

            @Override
            public void querySql(String sqlQuery, int minSqlClientVersion, byte[] policyConfig,
                    IStatsQueryCallback queryCallback, long configKey, String configPackage) {}

            @Override
            public long[] setRestrictedMetricsChangedOperation(PendingIntent pendingIntent,
                    long configKey, String configPackage) {
                return new long[0];
            }

            @Override
            public void removeRestrictedMetricsChangedOperation(long configKey,
                    String configPackage) {}

            @Override
            public void getDataFd(long key, String packageName, ParcelFileDescriptor fd) {}

            @Override
            public void addConfigurationFd(long configId, ParcelFileDescriptor readFd,
                    String packageName) {}
        };

        Field field = StatsManager.class.getDeclaredField("mStatsManagerService");
        field.setAccessible(true);
        field.set(mStatsManager, fakeService);
    }

    @Test
    public void testPullAtomCallback_runtimeExceptionInCallback() throws Exception {
        final int atomTag = 10000;
        StatsManager.StatsPullAtomCallback clientCallback =
                new StatsManager.StatsPullAtomCallback() {
                    @Override
                    public int onPullAtom(int atomTag, List<StatsEvent> data) {
                        throw new UnsupportedOperationException("Test exception");
                    }
                };

        mStatsManager.setPullAtomCallback(atomTag, null, Runnable::run, clientCallback);
        assertThat(mRegisteredCallback).isNotNull();

        final boolean[] pullFinishedCalled = { false };
        final boolean[] pullSuccess = { true };
        IPullAtomResultReceiver resultReceiver = new IPullAtomResultReceiver.Stub() {
            @Override
            public void pullFinished(int tag, boolean success, StatsEventParcel[] output) {
                pullFinishedCalled[0] = true;
                pullSuccess[0] = success;
            }
        };

        assertThrows(UnsupportedOperationException.class,
                () -> mRegisteredCallback.onPullAtom(atomTag, resultReceiver));

        assertThat(pullFinishedCalled[0]).isTrue();
        assertThat(pullSuccess[0]).isFalse();
    }

    @Test
    public void testPullAtomCallback_rejectedExecutionException() throws Exception {
        final int atomTag = 10001;
        StatsManager.StatsPullAtomCallback clientCallback =
                new StatsManager.StatsPullAtomCallback() {
                    @Override
                    public int onPullAtom(int atomTag, List<StatsEvent> data) {
                        return StatsManager.PULL_SUCCESS;
                    }
                };

        Executor rejectingExecutor = r -> {
            throw new RejectedExecutionException("Test rejection");
        };

        mStatsManager.setPullAtomCallback(atomTag, null, rejectingExecutor, clientCallback);
        assertThat(mRegisteredCallback).isNotNull();

        final boolean[] pullFinishedCalled = { false };
        final boolean[] pullSuccess = { true };
        IPullAtomResultReceiver resultReceiver = new IPullAtomResultReceiver.Stub() {
            @Override
            public void pullFinished(int tag, boolean success, StatsEventParcel[] output) {
                pullFinishedCalled[0] = true;
                pullSuccess[0] = success;
            }
        };

        assertThrows(RejectedExecutionException.class,
                () -> mRegisteredCallback.onPullAtom(atomTag, resultReceiver));

        assertThat(pullFinishedCalled[0]).isTrue();
        assertThat(pullSuccess[0]).isFalse();
    }

    @Test
    public void testPullAtomCallback_nullEventInDataList() throws Exception {
        final int atomTag = 10002;
        StatsManager.StatsPullAtomCallback clientCallback =
                new StatsManager.StatsPullAtomCallback() {
                    @Override
                    public int onPullAtom(int atomTag, List<StatsEvent> data) {
                        data.add(null);
                        return StatsManager.PULL_SUCCESS;
                    }
                };

        mStatsManager.setPullAtomCallback(atomTag, null, Runnable::run, clientCallback);
        assertThat(mRegisteredCallback).isNotNull();

        final boolean[] pullFinishedCalled = { false };
        final boolean[] pullSuccess = { true };
        final int[] outputLength = { -1 };
        IPullAtomResultReceiver resultReceiver = new IPullAtomResultReceiver.Stub() {
            @Override
            public void pullFinished(int tag, boolean success, StatsEventParcel[] output) {
                pullFinishedCalled[0] = true;
                pullSuccess[0] = success;
                outputLength[0] = output != null ? output.length : -1;
            }
        };

        assertThrows(NullPointerException.class,
                () -> mRegisteredCallback.onPullAtom(atomTag, resultReceiver));

        assertThat(pullFinishedCalled[0]).isTrue();
        assertThat(pullSuccess[0]).isFalse();
        assertThat(outputLength[0]).isEqualTo(0);
    }
}
