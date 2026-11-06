/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

package com.refinitiv.ema.perftools.emajconsperf;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotSame;
import static org.junit.Assert.assertSame;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.any;
import static org.mockito.Mockito.doAnswer;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

import org.junit.After;
import org.junit.Before;
import org.junit.Test;

import com.refinitiv.ema.access.EmaFactory;
import com.refinitiv.ema.access.FieldList;
import com.refinitiv.ema.access.OmmConsumer;
import com.refinitiv.ema.access.OmmConsumerClient;
import com.refinitiv.ema.access.OmmConsumerEvent;
import com.refinitiv.ema.access.OmmState;
import com.refinitiv.ema.access.Payload;
import com.refinitiv.ema.access.RefreshMsg;
import com.refinitiv.ema.access.ReqMsg;
import com.refinitiv.ema.access.StatusMsg;
import com.refinitiv.ema.access.UpdateMsg;
import com.refinitiv.ema.perftools.common.CommandLine;
import com.refinitiv.ema.perftools.common.ItemInfo;
import com.refinitiv.ema.perftools.common.PostUserInfo;
import com.refinitiv.ema.perftools.common.XmlItemInfo;
import com.refinitiv.ema.perftools.common.XmlItemInfoList;
import com.refinitiv.ema.perftools.common.XmlMsgData;
import com.refinitiv.eta.rdm.DomainTypes;

public class ConsumerThreadPrimeJvmTest
{
    private Map<String, List<String>> parameters;
    private Map<String, List<String>> savedParameters;

    @Before
    @SuppressWarnings("unchecked")
    public void isolateCommandLineParameters() throws Exception
    {
        // The parser appends repeated option values instead of resetting them.
        Field field = CommandLine.class.getDeclaredField("_parameters");
        field.setAccessible(true);
        parameters = (Map<String, List<String>>)field.get(null);
        savedParameters = new HashMap<>(parameters);
        parameters.clear();
    }

    @After
    public void restoreCommandLineParameters()
    {
        parameters.clear();
        parameters.putAll(savedParameters);
    }

    @Test
    public void givenCompletedPriming_whenReceiveStaleAndActiveCallbacks_thenIgnoreStaleCallbacksAndProcessActiveCallbacks()
    {
        ConsPerfConfig config = primeJvmConfig();
        ConsumerThreadInfo threadInfo = new ConsumerThreadInfo();
        threadInfo.itemListCount(2);
        threadInfo.itemListUniqueIndex(0);

        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config, itemList(), fakeConsumer);
        consumerThread.populateRequests();

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(2, fakeConsumer.registrations.size());

        for (int index = 0; index < 2; ++index)
        {
            assertFalse(fakeConsumer.registrations.get(index).closure instanceof ItemInfo);
            assertNotSame(consumerThread.request(index).itemInfo(),
                    fakeConsumer.registrations.get(index).closure);
            assertFalse(fakeConsumer.registrations.get(index).request.interestAfterRefresh());
        }

        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        fakeConsumer.deliverCompleteRefresh(1, OmmState.StreamState.NON_STREAMING);

        assertTrue("Completed snapshots must not be explicitly unregistered",
                fakeConsumer.unregisteredHandles.isEmpty());

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(4, fakeConsumer.registrations.size());
        for (int index = 0; index < 2; ++index)
        {
            assertSame(consumerThread.request(index).itemInfo(),
                    fakeConsumer.registrations.get(index + 2).closure);
            assertTrue(fakeConsumer.registrations.get(index + 2).request.interestAfterRefresh());
        }
        assertEquals("Both request phases must register without redundant cleanup",
                Arrays.asList("register:1", "register:2", "register:3", "register:4"),
                fakeConsumer.events);

        // Registration 0 belongs to the completed priming generation. A late
        // callback for it must not count toward streaming image retrieval.
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        fakeConsumer.deliverCompleteRefresh(2, OmmState.StreamState.OPEN);
        assertEquals("A stale priming refresh must not complete streaming image retrieval", 0,
                threadInfo.stats().imageRetrievalEndTime());

        // The remaining current-generation refresh must still complete image
        // retrieval; rejecting a stale callback cannot block the valid stream.
        fakeConsumer.deliverCompleteRefresh(3, OmmState.StreamState.OPEN);
        assertTrue("Current streaming refreshes must complete image retrieval after a stale callback",
                threadInfo.stats().imageRetrievalEndTime() > 0);

        // A late update from the completed priming generation must not be
        // counted, while an update from the active stream must be received.
        fakeConsumer.deliverUpdate(0);
        assertEquals("A stale priming update must be ignored", 0,
                threadInfo.stats().steadyStateUpdateCount().getTotal());

        fakeConsumer.deliverUpdate(2);
        assertEquals("An active streaming update must be counted", 1,
                threadInfo.stats().steadyStateUpdateCount().getTotal());
        assertTrue("An active streaming update must set the first update time",
                threadInfo.stats().firstUpdateTime() > 0);

        fakeConsumer.deliverStatus(0, OmmState.StreamState.CLOSED, OmmState.DataState.SUSPECT);
        assertEquals("A stale priming status must not affect statistics", 0,
                threadInfo.stats().statusCount().getTotal());
        assertEquals("A stale status must preserve the active streaming handle", 3,
                consumerThread.request(0).itemInfo().clientHandle());
        verify(fakeConsumer.consumer, never()).uninitialize();

        fakeConsumer.deliverStatus(2, OmmState.StreamState.OPEN, OmmState.DataState.SUSPECT);
        assertEquals(1, threadInfo.stats().statusCount().getTotal());
        assertEquals(-1, consumerThread.request(0).itemInfo().clientHandle());
        assertEquals(4, consumerThread.request(1).itemInfo().clientHandle());
    }

    @Test
    public void givenPrimingDisabledAndPrimingLockHeld_whenSendRequestsAndReceiveCallbacks_thenBypassPrimingLock() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        whilePrimingLockHeld(consumerThread, () -> {
            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(2, fakeConsumer.registrations.size());
            assertEquals(2, threadInfo.stats().requestCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalStartTime() > 0);
            for (int index = 0; index < 2; ++index)
            {
                Registration registration = fakeConsumer.registrations.get(index);
                assertTrue(registration.request.interestAfterRefresh());
                assertSame(consumerThread.request(index).itemInfo(), registration.closure);
            }

            fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.OPEN);
            assertEquals(0, threadInfo.stats().imageRetrievalEndTime());
            assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(0).requestState());
            fakeConsumer.deliverUpdate(0);
            assertEquals(1, threadInfo.stats().startupUpdateCount().getTotal());

            fakeConsumer.deliverCompleteRefresh(1, OmmState.StreamState.OPEN);
            assertEquals(2, threadInfo.stats().refreshCount().getTotal());
            assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
            fakeConsumer.deliverUpdate(1);
            assertEquals(1, threadInfo.stats().steadyStateUpdateCount().getTotal());
            assertTrue(threadInfo.stats().firstUpdateTime() > 0);
            assertTrue(fakeConsumer.unregisteredHandles.isEmpty());

            fakeConsumer.deliverStatus(0, mock(StatusMsg.class));
            assertEquals(1, threadInfo.stats().statusCount().getTotal());
            assertEquals(1, consumerThread.request(0).itemInfo().clientHandle());
            fakeConsumer.deliverStatus(1, OmmState.StreamState.OPEN, OmmState.DataState.SUSPECT);
            assertEquals(2, threadInfo.stats().statusCount().getTotal());
            assertEquals(-1, consumerThread.request(1).itemInfo().clientHandle());
            verify(fakeConsumer.consumer, never()).uninitialize();

            // The steady-state burst scheduler must also bypass the monitor.
            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(2, fakeConsumer.registrations.size());
        });
    }

    @Test
    public void givenPrimingDisabled_whenReceiveRefreshBeforeRegistrationReturns_thenPreserveCompletedRequestState() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.onRegistration = index -> {
            assertTrue("Image start must be recorded before an immediate performance refresh",
                    threadInfo.stats().imageRetrievalStartTime() > 0);
            assertEquals(ItemRequestState.WAITING_FOR_REFRESH,
                    consumerThread.request(index).requestState());
            fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.OPEN);
        };

        whilePrimingLockHeld(consumerThread, () -> {
            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(2, threadInfo.stats().requestCount().getTotal());
            assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
            for (int index = 0; index < 2; ++index)
            {
                assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(index).requestState());
                assertEquals(index + 1L, consumerThread.request(index).itemInfo().clientHandle());
            }
        });
    }

    @Test
    public void givenPrimingDisabledAndPrimingLockHeld_whenRegistrationFails_thenRetrySameItemWithoutLocking() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        fakeConsumer.failRegistration = true;
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        whilePrimingLockHeld(consumerThread, () -> {
            assertFalse(consumerThread.sendRequestBurst());
            assertEquals(ItemRequestState.NOT_REQUESTED, consumerThread.request(0).requestState());
            assertEquals(0, threadInfo.stats().requestCount().getTotal());
            long imageStart = threadInfo.stats().imageRetrievalStartTime();

            assertFalse(consumerThread.sendRequestBurst());
            assertEquals(Arrays.asList("ITEM0", "ITEM0"), fakeConsumer.registrationAttempts);
            assertEquals(0, threadInfo.stats().requestCount().getTotal());
            fakeConsumer.failRegistration = false;
            fakeConsumer.onRegistration = index ->
                    fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.OPEN);

            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(Arrays.asList("ITEM0", "ITEM0", "ITEM0", "ITEM1"),
                    fakeConsumer.registrationAttempts);
            assertEquals(2, fakeConsumer.registrations.size());
            assertEquals(2, threadInfo.stats().requestCount().getTotal());
            assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
            assertEquals(imageStart, threadInfo.stats().imageRetrievalStartTime());
            assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(0).requestState());
            assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(1).requestState());
            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(4, fakeConsumer.registrationAttempts.size());
        });
    }

    @Test
    public void givenPrimingDisabled_whenSecondRegistrationFails_thenRetryOnlyFailedItem() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        fakeConsumer.failOnAttempt = 2;
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.onRegistration = index ->
                fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.OPEN);

        whilePrimingLockHeld(consumerThread, () -> {
            assertFalse(consumerThread.sendRequestBurst());
            assertEquals(1, threadInfo.stats().requestCount().getTotal());
            assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(0).requestState());
            assertEquals(ItemRequestState.NOT_REQUESTED, consumerThread.request(1).requestState());
            assertEquals(0, threadInfo.stats().imageRetrievalEndTime());

            assertTrue(consumerThread.sendRequestBurst());
            assertEquals(Arrays.asList("ITEM0", "ITEM1", "ITEM1"), fakeConsumer.registrationAttempts);
            assertEquals(2, threadInfo.stats().requestCount().getTotal());
            assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
        });
    }

    @Test
    public void givenChangedReservation_whenRollbackAttempted_thenPreserveGenerationStateAndCursor() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        assertTrue(consumerThread.sendRequestBurst());
        ItemRequest request = consumerThread.request(1);
        int generation = request.requestGeneration();

        java.lang.reflect.Method rollback = ConsumerThread.class.getDeclaredMethod(
                "rollbackItemRequest", ItemRequest.class, int.class);
        rollback.setAccessible(true);
        Field cursor = ConsumerThread.class.getDeclaredField("_requestListIndex");
        cursor.setAccessible(true);
        Field lock = ConsumerThread.class.getDeclaredField("_primingLock");
        lock.setAccessible(true);
        synchronized (lock.get(consumerThread))
        {
            request.requestGeneration(generation + 1);
            rollback.invoke(consumerThread, request, generation);
            assertEquals(generation + 1, request.requestGeneration());
            assertEquals(ItemRequestState.WAITING_FOR_REFRESH, request.requestState());
            assertEquals(2, cursor.getInt(consumerThread));

            request.requestGeneration(generation);
            request.requestState(ItemRequestState.HAS_REFRESH);
            rollback.invoke(consumerThread, request, generation);
            assertEquals(ItemRequestState.HAS_REFRESH, request.requestState());
            assertEquals(2, cursor.getInt(consumerThread));

            request.requestState(ItemRequestState.WAITING_FOR_REFRESH);
            cursor.setInt(consumerThread, 0);
            rollback.invoke(consumerThread, request, generation);
            assertEquals(ItemRequestState.WAITING_FOR_REFRESH, request.requestState());
            assertEquals(0, cursor.getInt(consumerThread));
            assertEquals(2, threadInfo.stats().requestCount().getTotal());
        }
    }

    @Test
    public void givenPrimingEnabled_whenFirstRegistrationFails_thenRetryAndCompleteBothRequestPhases()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        fakeConsumer.failOnAttempt = 1;
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.completeRefreshOnRegistration();

        assertFalse(consumerThread.sendRequestBurst());
        assertEquals(0, fakeConsumer.registrations.size());
        assertEquals(0, threadInfo.stats().requestCount().getTotal());
        assertEquals(0, threadInfo.stats().imageRetrievalStartTime());

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(Arrays.asList("ITEM0", "ITEM0", "ITEM1"), fakeConsumer.registrationAttempts);
        assertEquals(2, fakeConsumer.registrations.size());
        assertEquals(0, threadInfo.stats().requestCount().getTotal());
        assertEquals(0, threadInfo.stats().imageRetrievalStartTime());
        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(Arrays.asList("ITEM0", "ITEM0", "ITEM1", "ITEM0", "ITEM1"),
                fakeConsumer.registrationAttempts);
        assertEquals(4, fakeConsumer.registrations.size());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertTrue(threadInfo.stats().imageRetrievalStartTime() > 0);
        assertTrue(threadInfo.stats().imageRetrievalEndTime() >= threadInfo.stats().imageRetrievalStartTime());
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
    }

    @Test
    public void givenPrimingEnabled_whenLaterPrimingRegistrationFails_thenRetryOnlyFailedItemAndCompletePerformancePass()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        fakeConsumer.failOnAttempt = 2;
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.completeRefreshOnRegistration();

        assertFalse(consumerThread.sendRequestBurst());
        assertEquals(1, threadInfo.stats().requestCount().getTotal());
        assertEquals(ItemRequestState.NOT_REQUESTED, consumerThread.request(1).requestState());
        assertEquals(0, threadInfo.stats().imageRetrievalStartTime());
        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(Arrays.asList("ITEM0", "ITEM1", "ITEM1", "ITEM0"),
                fakeConsumer.registrationAttempts);
        assertEquals(3, fakeConsumer.registrations.size());
        assertEquals(1, threadInfo.stats().requestCount().getTotal());
        assertEquals(0, threadInfo.stats().imageRetrievalEndTime());

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(Arrays.asList("ITEM0", "ITEM1", "ITEM1", "ITEM0", "ITEM1"),
                fakeConsumer.registrationAttempts);
        assertEquals(4, fakeConsumer.registrations.size());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertTrue(threadInfo.stats().imageRetrievalEndTime() >= threadInfo.stats().imageRetrievalStartTime());
    }

    @Test
    public void givenCompletedPriming_whenPerformanceRegistrationFails_thenRetryAndCompleteImageRetrieval()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        fakeConsumer.failOnAttempt = 4;
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.completeRefreshOnRegistration();

        assertTrue(consumerThread.sendRequestBurst());
        assertFalse(consumerThread.sendRequestBurst());
        assertEquals(1, threadInfo.stats().requestCount().getTotal());
        assertEquals(1, threadInfo.stats().refreshCompleteCount().getTotal());
        assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(0).requestState());
        assertEquals(ItemRequestState.NOT_REQUESTED, consumerThread.request(1).requestState());
        long imageStart = threadInfo.stats().imageRetrievalStartTime();
        assertTrue(imageStart > 0);

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(Arrays.asList("ITEM0", "ITEM1", "ITEM0", "ITEM1", "ITEM1"),
                fakeConsumer.registrationAttempts);
        assertEquals(4, fakeConsumer.registrations.size());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertEquals(imageStart, threadInfo.stats().imageRetrievalStartTime());
        assertTrue(threadInfo.stats().imageRetrievalEndTime() >= imageStart);
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
    }

    @Test
    public void givenPrimingEnabled_whenReceiveRefreshBeforeRegistrationReturns_thenExcludePrimingRequestFromStreamingCount()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();
        fakeConsumer.onRegistration = index -> fakeConsumer.deliverCompleteRefresh(index,
                fakeConsumer.registrations.get(index).request.interestAfterRefresh()
                        ? OmmState.StreamState.OPEN : OmmState.StreamState.NON_STREAMING);

        assertTrue(consumerThread.sendRequestBurst());
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
        assertEquals(0, threadInfo.stats().requestCount().getTotal());
        assertEquals(0, threadInfo.stats().refreshCompleteCount().getTotal());

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(4, fakeConsumer.registrations.size());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
    }

    @Test
    public void givenPrimingEnabledAndBurstCrossesPhases_whenReceiveImmediateRefreshes_thenInitializeImageStartBeforePerformanceRefreshes()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        ConsPerfConfig config = config(true, false, 4);
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config, itemList(), fakeConsumer);
        consumerThread.populateRequests();
        long[] performanceStartTime = new long[1];
        fakeConsumer.onRegistration = index -> {
            Registration registration = fakeConsumer.registrations.get(index);
            if (index < 2)
            {
                assertFalse(registration.request.interestAfterRefresh());
                assertFalse(registration.closure instanceof ItemInfo);
                assertEquals("Priming must not start image retrieval timing", 0,
                        threadInfo.stats().imageRetrievalStartTime());
                fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.NON_STREAMING);
                assertEquals(0, threadInfo.stats().imageRetrievalStartTime());
                assertEquals(0, threadInfo.stats().imageRetrievalEndTime());
            }
            else
            {
                assertTrue(registration.request.interestAfterRefresh());
                assertSame(consumerThread.request(index - 2).itemInfo(), registration.closure);
                assertTrue("Image start must be set before the first performance refresh",
                        threadInfo.stats().imageRetrievalStartTime() > 0);
                if (index == 2)
                    performanceStartTime[0] = threadInfo.stats().imageRetrievalStartTime();
                assertEquals("Later requests must preserve the first start timestamp",
                        performanceStartTime[0], threadInfo.stats().imageRetrievalStartTime());
                fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.OPEN);
            }
        };

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals("Both phases must complete in one burst", 4, fakeConsumer.registrations.size());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCount().getTotal());
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        for (int index = 0; index < 2; ++index)
            assertEquals(ItemRequestState.HAS_REFRESH, consumerThread.request(index).requestState());
        assertTrue(performanceStartTime[0] > 0);
        assertTrue(threadInfo.stats().imageRetrievalEndTime() >= performanceStartTime[0]);
        assertEquals(threadInfo.stats().imageRetrievalEndTime()
                        + config.delaySteadyStateCalc() * 1000000L,
                threadInfo.stats().steadyStateLatencyTime());
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());

        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(4, fakeConsumer.registrations.size());
        assertEquals(performanceStartTime[0], threadInfo.stats().imageRetrievalStartTime());
    }

    @Test
    public void givenSnapshotModeWithoutPriming_whenRequestItems_thenReuseItemInfoAndCompleteImageRetrieval() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false, true), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        whilePrimingLockHeld(consumerThread, () -> {
            assertTrue(consumerThread.sendRequestBurst());
            for (int index = 0; index < 2; ++index)
            {
                Registration registration = fakeConsumer.registrations.get(index);
                assertSame(consumerThread.request(index).itemInfo(), registration.closure);
                assertFalse(registration.request.interestAfterRefresh());
                fakeConsumer.deliverCompleteRefresh(index, OmmState.StreamState.NON_STREAMING);
            }
            assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
            assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
            assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
        });
    }

    @Test
    public void givenSnapshotModeWithCompletedPriming_whenRequestPerformanceItems_thenReuseItemInfoAndIgnoreStalePrimingRefresh()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true, true), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        assertTrue(consumerThread.sendRequestBurst());
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        fakeConsumer.deliverCompleteRefresh(1, OmmState.StreamState.NON_STREAMING);
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
        assertTrue(consumerThread.sendRequestBurst());

        for (int index = 0; index < 2; ++index)
        {
            Registration registration = fakeConsumer.registrations.get(index + 2);
            assertSame(consumerThread.request(index).itemInfo(), registration.closure);
            assertFalse(registration.request.interestAfterRefresh());
        }
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        fakeConsumer.deliverCompleteRefresh(2, OmmState.StreamState.NON_STREAMING);
        assertEquals(1, threadInfo.stats().refreshCompleteCount().getTotal());
        assertEquals(0, threadInfo.stats().imageRetrievalEndTime());
        fakeConsumer.deliverCompleteRefresh(3, OmmState.StreamState.NON_STREAMING);
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
    }

    @Test
    public void givenActiveItemInfoClosure_whenReceiveFinalStatus_thenInvalidateHandleAndShutdown() throws Exception
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(false), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        whilePrimingLockHeld(consumerThread, () -> {
            assertTrue(consumerThread.sendRequestBurst());
            fakeConsumer.deliverStatus(0, OmmState.StreamState.CLOSED, OmmState.DataState.SUSPECT);
            assertEquals(1, threadInfo.stats().statusCount().getTotal());
            assertEquals(-1, consumerThread.request(0).itemInfo().clientHandle());
            verify(fakeConsumer.consumer).uninitialize();
        });
    }

    @Test
    public void givenIncompletePriming_whenReceiveDuplicateCompleteRefresh_thenWaitForRemainingItemBeforeTransition()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        assertTrue(consumerThread.sendRequestBurst());
        int primingGeneration = consumerThread.request(0).requestGeneration();
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.NON_STREAMING);
        assertEquals(ItemRequestState.NOT_REQUESTED, consumerThread.request(0).requestState());
        assertEquals(ItemRequestState.WAITING_FOR_REFRESH, consumerThread.request(1).requestState());
        assertEquals(primingGeneration, consumerThread.request(0).requestGeneration());
        assertEquals(2, threadInfo.stats().requestCount().getTotal());
        assertTrue(consumerThread.sendRequestBurst());
        assertEquals("Duplicate completion must not start the performance pass", 2,
                fakeConsumer.registrations.size());
        assertEquals(0, threadInfo.stats().imageRetrievalStartTime());

        fakeConsumer.deliverCompleteRefresh(1, OmmState.StreamState.NON_STREAMING);
        assertEquals(0, threadInfo.stats().requestCount().getTotal());
        assertTrue(primingGeneration != consumerThread.request(0).requestGeneration());
        assertTrue(consumerThread.sendRequestBurst());
        assertEquals(4, fakeConsumer.registrations.size());
        fakeConsumer.deliverCompleteRefresh(2, OmmState.StreamState.OPEN);
        fakeConsumer.deliverCompleteRefresh(3, OmmState.StreamState.OPEN);
        assertEquals(2, threadInfo.stats().refreshCompleteCount().getTotal());
        assertTrue(threadInfo.stats().imageRetrievalEndTime() > 0);
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
    }

    @Test
    public void givenPrimingEnabled_whenReceiveFinalRefresh_thenShutdownOutsidePrimingLock()
    {
        ConsumerThreadInfo threadInfo = threadInfo();
        FakeOmmConsumer fakeConsumer = new FakeOmmConsumer();
        TestConsumerThread consumerThread = new TestConsumerThread(
                threadInfo, config(true), itemList(), fakeConsumer);
        consumerThread.populateRequests();

        assertTrue(consumerThread.sendRequestBurst());
        fakeConsumer.deliverCompleteRefresh(0, OmmState.StreamState.CLOSED);
        assertTrue(consumerThread.lastShutdownText.startsWith("Received unexpected final state in refresh"));
        verify(fakeConsumer.consumer).uninitialize();
        assertTrue(fakeConsumer.unregisteredHandles.isEmpty());
    }

    private static void whilePrimingLockHeld(ConsumerThread consumerThread, Runnable action) throws Exception
    {
        Field field = ConsumerThread.class.getDeclaredField("_primingLock");
        field.setAccessible(true);
        ExecutorService executor = Executors.newSingleThreadExecutor();
        try
        {
            // A different thread must execute the action: monitors are reentrant.
            synchronized (field.get(consumerThread))
            {
                executor.submit(action).get(10, TimeUnit.SECONDS);
            }
        }
        finally
        {
            executor.shutdownNow();
            assertTrue("Test worker must terminate", executor.awaitTermination(10, TimeUnit.SECONDS));
        }
    }

    private ConsumerThreadInfo threadInfo()
    {
        ConsumerThreadInfo threadInfo = new ConsumerThreadInfo();
        threadInfo.itemListCount(2);
        threadInfo.itemListUniqueIndex(0);
        return threadInfo;
    }

    private ConsPerfConfig primeJvmConfig()
    {
        return config(true);
    }

    private ConsPerfConfig config(boolean primeJvm)
    {
        return config(primeJvm, false);
    }

    private ConsPerfConfig config(boolean primeJvm, boolean snapshot)
    {
        return config(primeJvm, snapshot, 2);
    }

    private ConsPerfConfig config(boolean primeJvm, boolean snapshot, int requestRate)
    {
        ConsPerfConfig config = new ConsPerfConfig();
        config.init(new String[] {
                "-threads", "1",
                "-itemCount", "2",
                "-commonItemCount", "0",
                "-tickRate", "1",
                "-requestRate", Integer.toString(requestRate),
                "-primeJVM", Boolean.toString(primeJvm),
                "-snapshot", Boolean.toString(snapshot),
                "-postingRate", "0",
                "-genericMsgRate", "0",
                "-serviceName", "TEST"
        }, 1);
        return config;
    }

    private XmlItemInfoList itemList()
    {
        XmlItemInfoList itemList = new XmlItemInfoList(2);
        itemList.itemInfoList()[0] = item("ITEM0");
        itemList.itemInfoList()[1] = item("ITEM1");
        return itemList;
    }

    private XmlItemInfo item(String name)
    {
        XmlItemInfo item = new XmlItemInfo();
        item.name(name);
        item.domainType(DomainTypes.MARKET_PRICE);
        return item;
    }

    private static class TestConsumerThread extends ConsumerThread
    {
        private String lastShutdownText;

        TestConsumerThread(ConsumerThreadInfo threadInfo, ConsPerfConfig config,
                           XmlItemInfoList itemList, FakeOmmConsumer fakeConsumer)
        {
            super(threadInfo, config, itemList, new XmlMsgData(), new PostUserInfo(),
                    () -> { }, fakeConsumer.consumer);
        }

        void populateRequests()
        {
            populateItemInfo();
        }

        boolean sendRequestBurst()
        {
            return sendBursts(0);
        }

        @Override
        protected void shutdownConsumer(String text)
        {
            try
            {
                Field field = ConsumerThread.class.getDeclaredField("_primingLock");
                field.setAccessible(true);
                assertFalse("Shutdown must execute outside the priming lock",
                        Thread.holdsLock(field.get(this)));
            }
            catch (ReflectiveOperationException exception)
            {
                throw new AssertionError(exception);
            }
            lastShutdownText = text;
            super.shutdownConsumer(text);
        }

        ItemRequest request(int index)
        {
            try
            {
                Field field = ConsumerThread.class.getDeclaredField("_itemRequestList");
                field.setAccessible(true);
                return ((ItemRequest[])field.get(this))[index];
            }
            catch (ReflectiveOperationException exception)
            {
                throw new AssertionError(exception);
            }
        }
    }

    private static class FakeOmmConsumer
    {
        private final OmmConsumer consumer = mock(OmmConsumer.class);
        private final List<Registration> registrations = new ArrayList<>();
        private final List<Long> unregisteredHandles = new ArrayList<>();
        private final List<String> events = new ArrayList<>();
        private final List<String> registrationAttempts = new ArrayList<>();
        private java.util.function.IntConsumer onRegistration;
        private boolean failRegistration;
        private int failOnAttempt;

        FakeOmmConsumer()
        {
            try
            {
                when(consumer.registerClient(any(ReqMsg.class), any(OmmConsumerClient.class), any()))
                        .thenAnswer(invocation -> {
                            ReqMsg request = invocation.getArgument(0);
                            registrationAttempts.add(request.name());
                            if (failRegistration || registrationAttempts.size() == failOnAttempt)
                                return 0L;
                            long handle = registrations.size() + 1L;
                            registrations.add(new Registration(
                                    EmaFactory.createReqMsg(invocation.getArgument(0)),
                                    invocation.getArgument(1), invocation.getArgument(2), handle));
                            events.add("register:" + handle);
                            if (onRegistration != null)
                                onRegistration.accept(registrations.size() - 1);
                            return handle;
                        });
                doAnswer(invocation -> {
                    long handle = invocation.getArgument(0);
                    unregisteredHandles.add(handle);
                    events.add("unregister:" + handle);
                    return null;
                }).when(consumer).unregister(any(Long.class));
            }
            catch (Exception exception)
            {
                throw new AssertionError("Unable to configure fake OmmConsumer", exception);
            }
        }

        void completeRefreshOnRegistration()
        {
            onRegistration = index -> deliverCompleteRefresh(index,
                    registrations.get(index).request.interestAfterRefresh()
                            ? OmmState.StreamState.OPEN : OmmState.StreamState.NON_STREAMING);
        }

        void deliverCompleteRefresh(int registrationIndex, int streamState)
        {
            Registration registration = registrations.get(registrationIndex);
            RefreshMsg refresh = mock(RefreshMsg.class);
            Payload payload = mock(Payload.class);
            FieldList fieldList = mock(FieldList.class);
            OmmState state = mock(OmmState.class);
            when(refresh.payload()).thenReturn(payload);
            when(payload.fieldList()).thenReturn(fieldList);
            when(fieldList.iteratorByRef()).thenReturn(
                    Collections.emptyIterator());
            when(refresh.state()).thenReturn(state);
            when(state.streamState()).thenReturn(streamState);
            when(state.dataState()).thenReturn(OmmState.DataState.OK);
            when(refresh.complete()).thenReturn(true);
            when(refresh.name()).thenReturn(registration.request.name());
            OmmConsumerEvent event = mock(OmmConsumerEvent.class);
            when(event.handle()).thenReturn(registration.handle);
            when(event.closure()).thenReturn(registration.closure);
            registration.client.onRefreshMsg(refresh, event);
        }

        void deliverUpdate(int registrationIndex)
        {
            Registration registration = registrations.get(registrationIndex);
            UpdateMsg update = mock(UpdateMsg.class);
            Payload payload = mock(Payload.class);
            FieldList fieldList = mock(FieldList.class);
            when(update.payload()).thenReturn(payload);
            when(payload.fieldList()).thenReturn(fieldList);
            when(fieldList.iteratorByRef()).thenReturn(Collections.emptyIterator());
            OmmConsumerEvent event = mock(OmmConsumerEvent.class);
            when(event.handle()).thenReturn(registration.handle);
            when(event.closure()).thenReturn(registration.closure);
            registration.client.onUpdateMsg(update, event);
        }

        void deliverStatus(int registrationIndex, int streamState, int dataState)
        {
            StatusMsg status = mock(StatusMsg.class);
            OmmState state = mock(OmmState.class);
            when(status.hasState()).thenReturn(true);
            when(status.state()).thenReturn(state);
            when(state.streamState()).thenReturn(streamState);
            when(state.dataState()).thenReturn(dataState);
            deliverStatus(registrationIndex, status);
        }

        void deliverStatus(int registrationIndex, StatusMsg status)
        {
            Registration registration = registrations.get(registrationIndex);
            OmmConsumerEvent event = mock(OmmConsumerEvent.class);
            when(event.handle()).thenReturn(registration.handle);
            when(event.closure()).thenReturn(registration.closure);
            registration.client.onStatusMsg(status, event);
        }
    }

    private static class Registration
    {
        private final ReqMsg request;
        private final OmmConsumerClient client;
        private final Object closure;
        private final long handle;

        Registration(ReqMsg request, OmmConsumerClient client, Object closure, long handle)
        {
            this.request = request;
            this.client = client;
            this.closure = closure;
            this.handle = handle;
        }
    }
}
