/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

package com.refinitiv.eta.valueadd.reactor;

import static java.util.Arrays.asList;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertTrue;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import org.junit.After;
import org.junit.Test;

import com.refinitiv.eta.codec.*;
import com.refinitiv.eta.rdm.DomainTypes;
import com.refinitiv.eta.rdm.ElementNames;
import com.refinitiv.eta.rdm.ViewTypes;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.DirectoryMsgFactory;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.DirectoryMsgType;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.DirectoryUpdate;
import com.refinitiv.eta.valueadd.domainrep.rdm.directory.Service;

/**
 * Tests which item requests the watchlist sends to the provider, and when: requests which are closed in a callback,
 * requests waiting for the refresh of the same item, request timeouts and the OpenWindow of the service.
 */
public class ReactorWatchlistItemRequestJunit
{
    private static final List<String> NOTHING = Collections.emptyList();
    private static final int LONG_TIMEOUT = 15000;
    private static final byte[] ITEM_GROUP = { 0, 1 };

    private TestReactor consumerReactor;
    private TestReactor providerReactor;
    private Consumer consumer;
    private Provider provider;
    private String serviceName = Provider.defaultService().info().serviceName().toString();
    private boolean isPrivate;

    /** What was received since the last check, for example "REQUEST A" by the provider and "REFRESH 5" by the consumer. */
    private final List<String> providerReceived = new ArrayList<>();
    private final List<String> consumerReceived = new ArrayList<>();

    /** Number of user requests for an item, as told to the provider with the priority count of the last request. */
    private final Map<String, Integer> userCounts = new HashMap<>();
    private final Map<String, Integer> providerStreamIds = new HashMap<>();
    private final Map<Integer, String> providerItems = new HashMap<>();

    /** What the consumer does inside the callback for a message, for example for "REFRESH 5". */
    private final Map<String, Runnable> inCallback = new HashMap<>();

    private class CallbackConsumer extends Consumer
    {
        CallbackConsumer(TestReactor testReactor)
        {
            super(testReactor);
        }

        @Override
        public int defaultMsgCallback(ReactorMsgEvent event)
        {
            int ret = super.defaultMsgCallback(event);
            Runnable action = inCallback.remove(describe(event.msg()));
            if (action != null)
                action.run();
            return ret;
        }
    }

    @After
    public void tearDown()
    {
        consumerReactor.close();
        providerReactor.close();
    }

    /* ---------- Requests closed in a callback ---------- */

    @Test
    public void closeOwnRequestInRefreshCallback()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());

        inCallback.put("REFRESH 5", () -> close(5));
        refresh("A");
        assertEquals(asList("REFRESH 5", "REFRESH 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(1, userCount("A"));

        update("A");
        assertEquals(asList("UPDATE 6"), consumerReceived());
    }

    @Test
    public void closeEarlierRequestInRefreshCallback()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());

        inCallback.put("REFRESH 6", () -> close(5));
        refresh("A");
        assertEquals(asList("REFRESH 5", "REFRESH 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(1, userCount("A"));

        update("A");
        assertEquals(asList("UPDATE 6"), consumerReceived());
    }

    @Test
    public void closeAllRequestsInRefreshCallback()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());

        inCallback.put("REFRESH 6", () -> { close(5); close(6); });
        refresh("A");
        assertEquals(asList("REFRESH 5", "REFRESH 6"), consumerReceived());
        assertEquals("CLOSE A", last(providerReceived()));
    }

    @Test
    public void closeEarlierRequestInRefreshCallbackOfSnapshot()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        snapshot(6, "A");
        request(7, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());

        inCallback.put("REFRESH 6", () -> close(5));
        refresh("A");
        assertEquals(asList("REFRESH 5", "REFRESH 6", "REFRESH 7"), consumerReceived());

        update("A");
        assertEquals(asList("UPDATE 7"), consumerReceived());
    }

    @Test
    public void closeOwnRequestInUpdateCallback()
    {
        openItemWithTwoRequests();

        inCallback.put("UPDATE 5", () -> close(5));
        update("A");
        assertEquals(asList("UPDATE 5", "UPDATE 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(1, userCount("A"));

        update("A");
        assertEquals(asList("UPDATE 6"), consumerReceived());
    }

    @Test
    public void closeAllRequestsInUpdateCallback()
    {
        openItemWithTwoRequests();

        inCallback.put("UPDATE 6", () -> { close(5); close(6); });
        update("A");
        assertEquals(asList("UPDATE 5", "UPDATE 6"), consumerReceived());
        assertEquals("CLOSE A", last(providerReceived()));
    }

    @Test
    public void closeOwnRequestInStatusCallback()
    {
        openItemWithTwoRequests();

        inCallback.put("STATUS 5", () -> close(5));
        status("A");
        assertEquals(asList("STATUS 5", "STATUS 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(1, userCount("A"));
    }

    @Test
    public void closeOwnRequestInGenericCallback()
    {
        openItemWithTwoRequests();

        inCallback.put("GENERIC 5", () -> close(5));
        generic("A");
        assertEquals(asList("GENERIC 5", "GENERIC 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(1, userCount("A"));
    }

    @Test
    public void reuseStreamIdInRefreshCallback()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        assertEquals(asList("REQUEST A"), providerReceived());

        inCallback.put("REFRESH 5", () -> { close(5); request(5, "B"); });
        refresh("A");
        assertEquals(asList("CLOSE A", "REQUEST B"), sorted(providerReceived()));
        refresh("B");
        assertEquals(asList("REFRESH 5", "REFRESH 5"), consumerReceived());
    }

    @Test
    public void requestItemAgainInRefreshCallback()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        assertEquals(asList("REQUEST A"), providerReceived());

        inCallback.put("REFRESH 5", () -> { close(5); request(5, "A"); });
        refresh("A");
        assertEquals(asList("CLOSE A", "REQUEST A"), providerReceived());
        refresh("A");
        update("A");
        assertEquals(asList("REFRESH 5", "REFRESH 5", "UPDATE 5"), consumerReceived());
        assertEquals(1, userCount("A"));
    }

    @Test
    public void requestItemAgainInUpdateCallback()
    {
        openItemWithTwoRequests();

        inCallback.put("UPDATE 6", () -> { close(5); close(6); request(5, "A"); });
        update("A");
        assertEquals(asList("UPDATE 5", "UPDATE 6"), consumerReceived());
        assertEquals(asList("REQUEST A", "CLOSE A", "REQUEST A"), providerReceived());
        refresh("A");
        update("A");
        assertEquals(asList("REFRESH 5", "UPDATE 5"), consumerReceived());
        assertEquals(1, userCount("A"));
    }

    @Test
    public void reuseStreamIdWhileRefreshIsPending()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        assertEquals(asList("REQUEST A"), providerReceived());

        close(5);
        request(5, "B");
        assertEquals("REQUEST B", last(providerReceived()));
        refresh("B");
        assertEquals(asList("REFRESH 5"), consumerReceived());
    }

    @Test
    public void closeInCallbackForUnavailableService()
    {
        open(LONG_TIMEOUT);
        serviceName = "UNKNOWN";
        inCallback.put("STATUS 5", () -> close(5));
        inCallback.put("STATUS 6", () -> close(7));
        isDispatching = true;
        request(5, "A");
        request(6, "B");
        request(7, "C");
        request(8, "D");
        run(200);
        assertEquals(asList("STATUS 5", "STATUS 6", "STATUS 8"), consumerReceived());
    }

    @Test
    public void requestInCallbackForUnavailableService()
    {
        open(LONG_TIMEOUT);
        serviceName = "UNKNOWN";
        inCallback.put("STATUS 5", () -> request(7, "C"));
        isDispatching = true;
        request(5, "A");
        request(6, "B");
        run(200);
        assertEquals(asList("STATUS 5", "STATUS 6", "STATUS 7"), consumerReceived());
    }

    /* ---------- Requests for an item while its refresh is pending ---------- */

    @Test
    public void closeInCallbackOfFirstRefreshPart()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "A");
        inCallback.put("REFRESH PART 5", () -> close(5));
        refreshPart("A");
        assertEquals(asList("REFRESH PART 5", "REFRESH PART 6"), consumerReceived());
        providerReceived();

        // This request has missed the first part, so the last part is not for it.
        request(7, "A");
        refresh("A");
        assertEquals(asList("REFRESH 6"), consumerReceived());
        assertEquals("REQUEST A", last(providerReceived()));
        refresh("A");
        assertEquals(asList("REFRESH 7"), consumerReceived());
    }

    @Test
    public void closeOpenRequestWhileAnotherReceivesRefreshParts()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        refresh("A");
        request(6, "A");
        providerReceived();
        refreshPart("A");
        assertEquals(asList("REFRESH 5", "REFRESH PART 6"), consumerReceived());
        close(5);

        // This request has missed the first part, so the last part is not for it.
        request(7, "A");
        refresh("A");
        assertEquals(asList("REFRESH 6"), consumerReceived());
        assertEquals("REQUEST A", last(providerReceived()));
        refresh("A");
        assertEquals(asList("REFRESH 7"), consumerReceived());
    }

    @Test
    public void requestAfterSecondRefreshPart()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        refreshPart("A");
        refreshPart("A");
        assertEquals(asList("REFRESH PART 5", "REFRESH PART 5"), consumerReceived());
        providerReceived();

        // This request has missed the first two parts, so the last part is not for it.
        request(7, "A");
        refresh("A");
        assertEquals(asList("REFRESH 5"), consumerReceived());
        assertEquals("REQUEST A", last(providerReceived()));
        refresh("A");
        assertEquals(asList("REFRESH 7"), consumerReceived());
    }

    @Test
    public void oneRefreshForTwoRequests()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());
        refreshPart("A");
        request(7, "A");
        assertEquals(NOTHING, providerReceived());

        // The provider answers both requests with this refresh, there will not be another one.
        refresh("A");
        assertEquals(asList("REFRESH PART 5", "REFRESH PART 6", "REFRESH 5", "REFRESH 6"), consumerReceived());
        assertEquals(asList("REQUEST A"), providerReceived());
        assertEquals(3, userCount("A"));
        refresh("A");
        assertEquals(asList("REFRESH 7"), consumerReceived());
    }

    @Test
    public void oneRefreshForTwoRequestsWithView()
    {
        openItemWithViewWaitingForMissingRefresh();
        runUntilProviderReceives("REQUEST A");
        assertEquals(asList("REQUEST A"), providerReceived());
        refresh("A");
        assertEquals("REFRESH 7", last(consumerReceived()));
    }

    @Test
    public void closeOtherRequestsWhileRequestWithViewIsWaiting()
    {
        openItemWithViewWaitingForMissingRefresh();
        close(6);
        run(2300);
        assertEquals("REQUEST A", last(providerReceived()));
        refresh("A");
        assertEquals("REFRESH 7", last(consumerReceived()));
    }

    /* ---------- Request timeouts ---------- */

    @Test
    public void closeInCallbackForRequestTimeout()
    {
        open(1000);
        request(5, "A");
        assertEquals(asList("REQUEST A"), providerReceived());
        inCallback.put("STATUS 5", () -> close(5));
        run(1200);
        assertEquals(asList("STATUS 5"), consumerReceived());
        assertEquals(asList("CLOSE A"), providerReceived());

        request(5, "B");
        assertEquals(asList("REQUEST B"), providerReceived());
    }

    @Test
    public void requestTimeoutAfterAnotherItemWasClosed()
    {
        open(1000);
        request(5, "A");
        refresh("A");
        close(5);
        request(6, "B");
        assertEquals(asList("REQUEST A", "CLOSE A", "REQUEST B"), providerReceived());

        run(1500);
        assertEquals(asList("CLOSE B", "REQUEST B"), providerReceived());
        assertEquals(asList("REFRESH 5", "STATUS 6"), consumerReceived());
    }

    @Test
    public void requestTimeoutAfterSecondRefreshPart()
    {
        open(1000);
        request(5, "A");
        refreshPart("A");
        refreshPart("A");
        assertEquals(asList("REQUEST A"), providerReceived());

        run(1500);
        assertEquals(asList("CLOSE A", "REQUEST A"), providerReceived());
        assertEquals(asList("REFRESH PART 5", "REFRESH PART 5", "STATUS 5"), consumerReceived());
    }

    @Test
    public void requestTimeoutOfPrivateStream()
    {
        open(1000);
        isPrivate = true;
        request(5, "A");
        run(1200);
        assertEquals(asList("REQUEST A", "CLOSE A"), providerReceived());
        assertEquals(asList("STATUS 5"), consumerReceived());
    }

    @Test
    public void requestTimeoutWhileWaitingForPostAck()
    {
        open(1000, 2500, -1);
        request(5, "A");
        refresh("A");
        post(5);
        request(6, "B");
        assertEquals(asList("REQUEST A", "POST A", "REQUEST B"), providerReceived());

        run(1200);
        assertEquals(asList("CLOSE B", "REQUEST B"), providerReceived());
        refresh("B");
        run(1500);
        assertEquals(asList("REFRESH 5", "STATUS 6", "REFRESH 6", "ACK 5"), consumerReceived());
    }

    /* ---------- OpenWindow of the service ---------- */

    @Test
    public void requestTimeoutReleasesWindow()
    {
        open(1000, LONG_TIMEOUT, 2);
        request(5, "A");
        request(6, "B");
        request(7, "C");
        assertEquals(asList("REQUEST A", "REQUEST B"), providerReceived());

        run(1200);
        List<String> received = sorted(providerReceived());
        assertEquals(4, received.size());
        assertEquals(asList("CLOSE A", "CLOSE B"), received.subList(0, 2));
        assertTrue("The request for C still waits: " + received, received.contains("REQUEST C"));
        assertEquals(2, service().numOutstandingRequests());
    }

    @Test
    public void closeRequestWaitingForWindow()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        request(6, "B");
        request(7, "C");
        assertEquals(asList("REQUEST A"), providerReceived());

        close(6);
        refresh("A");
        assertEquals(asList("REQUEST C"), providerReceived());
    }

    @Test
    public void closeRequestWaitingForWindowAfterTimeout()
    {
        open(1000, LONG_TIMEOUT, 1);
        request(5, "A");
        request(6, "B");
        assertEquals(asList("REQUEST A"), providerReceived());

        // Either A or B is sent after the timeout, the other one has to wait. Close both and nothing is sent anymore.
        run(1200);
        providerReceived();
        close(5);
        close(6);
        providerReceived();
        run(2500);
        assertEquals(NOTHING, startingWith("REQUEST", providerReceived()));
        assertEquals(0, service().numOutstandingRequests());
    }

    @Test
    public void windowGetsSmallerThanNumberOfOutstandingRequests()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 4);
        request(5, "A");
        request(6, "B");
        request(7, "C");
        assertEquals(asList("REQUEST A", "REQUEST B", "REQUEST C"), providerReceived());

        window(2);
        request(8, "D");
        assertEquals(NOTHING, providerReceived());
        refresh("A");
        assertEquals(NOTHING, providerReceived());
        refresh("B");
        assertEquals(asList("REQUEST D"), providerReceived());
    }

    @Test
    public void windowGetsLarger()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        request(6, "B");
        request(7, "C");
        request(8, "D");
        assertEquals(asList("REQUEST A"), providerReceived());

        window(3);
        assertEquals(asList("REQUEST B", "REQUEST C"), providerReceived());
    }

    @Test
    public void windowOpensFromZero()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 0);
        request(5, "A");
        request(6, "B");
        assertEquals(NOTHING, providerReceived());

        window(5);
        assertEquals(asList("REQUEST A", "REQUEST B"), providerReceived());
    }

    @Test
    public void unsolicitedRefreshDoesNotReleaseWindow()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        refresh("A");
        assertEquals(0, service().numOutstandingRequests());
        unsolicitedRefresh("A");
        unsolicitedRefresh("A");
        assertEquals(0, service().numOutstandingRequests());

        request(6, "B");
        request(7, "C");
        assertEquals(asList("REQUEST A", "REQUEST B"), providerReceived());
        unsolicitedRefresh("A");
        assertEquals(NOTHING, providerReceived());
        refresh("B");
        assertEquals(asList("REQUEST C"), providerReceived());
    }

    @Test
    public void refreshWithClosedStateReleasesWindow()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        request(6, "B");
        assertEquals(asList("REQUEST A"), providerReceived());

        refresh("A", true, true, StreamStates.CLOSED);
        assertEquals(asList("REQUEST B"), providerReceived());
        assertEquals(1, service().numOutstandingRequests());
    }

    @Test
    public void closeOpenRequestWhileItemIsRequestedAgain()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        refresh("A");
        request(6, "A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());
        close(5);
        providerReceived();

        // The provider has not answered the request for 6 yet, so the window is still used.
        request(7, "B");
        assertEquals(NOTHING, providerReceived());
        refresh("A");
        assertEquals(asList("REQUEST B"), providerReceived());
        assertEquals(1, service().numOutstandingRequests());
    }

    @Test
    public void requestWaitingForWindowComesBeforeRecoveredRequest()
    {
        open(LONG_TIMEOUT, LONG_TIMEOUT, 1);
        request(5, "A");
        request(6, "B");
        assertEquals(asList("REQUEST A"), providerReceived());

        status("A", StreamStates.CLOSED_RECOVER);
        assertEquals(asList("REQUEST B"), providerReceived());
        refresh("B");
        assertEquals(asList("REQUEST A"), providerReceived());
    }

    /* ---------- Status of the service and of item groups ---------- */

    @Test
    public void serviceStatusClosesAllItems()
    {
        openThreeItems();
        serviceStatus(StreamStates.CLOSED_RECOVER);
        assertEquals(asList("STATUS 5", "STATUS 6", "STATUS 7"), consumerReceived());
        assertEquals(asList("REQUEST A", "REQUEST B", "REQUEST C"), providerReceived());
    }

    @Test
    public void groupStatusClosesAllItems()
    {
        openThreeItems();
        groupStatus(StreamStates.CLOSED_RECOVER);
        assertEquals(asList("STATUS 5", "STATUS 6", "STATUS 7"), consumerReceived());
        assertEquals(asList("REQUEST A", "REQUEST B", "REQUEST C"), providerReceived());
    }

    @Test
    public void closeRequestsInCallbackForServiceStatus()
    {
        openThreeItems();
        inCallback.put("STATUS 5", () -> { close(5); close(6); });
        serviceStatus(StreamStates.OPEN);
        assertEquals(asList("STATUS 5", "STATUS 7"), consumerReceived());
        assertEquals(asList("CLOSE A", "CLOSE B"), sorted(providerReceived()));
    }

    @Test
    public void closeRequestsInCallbackForGroupStatus()
    {
        openThreeItems();
        inCallback.put("STATUS 5", () -> { close(5); close(6); });
        groupStatus(StreamStates.OPEN);
        assertEquals(asList("STATUS 5", "STATUS 7"), consumerReceived());
        assertEquals(asList("CLOSE A", "CLOSE B"), sorted(providerReceived()));
    }

    /* ---------- Consumer and provider ---------- */

    private void open(int requestTimeout)
    {
        open(requestTimeout, LONG_TIMEOUT, -1);
    }

    private void open(int requestTimeout, int postAckTimeout, long openWindow)
    {
        consumerReactor = new TestReactor();
        consumer = new CallbackConsumer(consumerReactor);
        ConsumerRole consumerRole = (ConsumerRole)consumer.reactorRole();
        consumerRole.initDefaultRDMLoginRequest();
        consumerRole.initDefaultRDMDirectoryRequest();
        consumerRole.channelEventCallback(consumer);
        consumerRole.loginMsgCallback(consumer);
        consumerRole.directoryMsgCallback(consumer);
        consumerRole.dictionaryMsgCallback(consumer);
        consumerRole.defaultMsgCallback(consumer);
        consumerRole.watchlistOptions().enableWatchlist(true);
        consumerRole.watchlistOptions().channelOpenCallback(consumer);
        consumerRole.watchlistOptions().requestTimeout(requestTimeout);
        consumerRole.watchlistOptions().postAckTimeout(postAckTimeout);

        providerReactor = new TestReactor();
        provider = new Provider(providerReactor);
        ProviderRole providerRole = (ProviderRole)provider.reactorRole();
        providerRole.channelEventCallback(provider);
        providerRole.loginMsgCallback(provider);
        providerRole.directoryMsgCallback(provider);
        providerRole.dictionaryMsgCallback(provider);
        providerRole.defaultMsgCallback(provider);

        ConsumerProviderSessionOptions opts = new ConsumerProviderSessionOptions();
        opts.setupDefaultLoginStream(true);
        opts.setupDefaultDirectoryStream(true);
        opts.openWindow(openWindow);
        provider.bind(opts);
        TestReactor.openSession(consumer, provider, opts);
    }

    /* Opens item A with the user requests 5 and 6. */
    private void openItemWithTwoRequests()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        refresh("A");
        request(6, "A");
        refresh("A");
        assertEquals(asList("REQUEST A", "REQUEST A"), providerReceived());
        assertEquals(asList("REFRESH 5", "REFRESH 6"), consumerReceived());
        assertEquals(2, userCount("A"));
    }

    /* Request 7 has a new view and waits, because the provider has answered two requests with one refresh. */
    private void openItemWithViewWaitingForMissingRefresh()
    {
        open(2000);
        request(5, "A", 22);
        refresh("A");
        request(6, "A", 25);
        request(7, "A", 30);
        close(5);
        assertEquals(asList("REQUEST A", "REQUEST A", "REQUEST A"), providerReceived());
        refresh("A");
        assertEquals(asList("REFRESH 5", "REFRESH 6"), consumerReceived());
    }

    private void openThreeItems()
    {
        open(LONG_TIMEOUT);
        request(5, "A");
        request(6, "B");
        request(7, "C");
        assertEquals(asList("REQUEST A", "REQUEST B", "REQUEST C"), providerReceived());
        refresh("A");
        refresh("B");
        refresh("C");
        assertEquals(asList("REFRESH 5", "REFRESH 6", "REFRESH 7"), consumerReceived());
    }

    private void request(int streamId, String item, int... view)
    {
        request(streamId, item, true, 1, view);
    }

    private void snapshot(int streamId, String item)
    {
        request(streamId, item, false, 1);
    }

    private void request(int streamId, String item, boolean streaming, int priorityCount, int... view)
    {
        RequestMsg msg = (RequestMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.REQUEST);
        msg.streamId(streamId);
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        if (streaming)
            msg.applyStreaming();
        if (isPrivate)
            msg.applyPrivateStream();
        msg.applyHasPriority();
        msg.priority().priorityClass(1);
        msg.priority().count(priorityCount);
        msg.msgKey().applyHasName();
        msg.msgKey().name().data(item);
        if (view.length > 0)
        {
            msg.applyHasView();
            encodeView(msg, view);
        }

        ReactorSubmitOptions submitOptions = ReactorFactory.createReactorSubmitOptions();
        submitOptions.serviceName(serviceName);
        submit(consumer, msg, submitOptions);
    }

    private void encodeView(RequestMsg msg, int... fieldIds)
    {
        Buffer buffer = CodecFactory.createBuffer();
        buffer.data(ByteBuffer.allocate(1024));
        EncodeIterator encodeIter = CodecFactory.createEncodeIterator();
        encodeIter.setBufferAndRWFVersion(buffer, consumer.reactorChannel().majorVersion(), consumer.reactorChannel().minorVersion());

        ElementList elementList = CodecFactory.createElementList();
        elementList.applyHasStandardData();
        assertEquals(CodecReturnCodes.SUCCESS, elementList.encodeInit(encodeIter, null, 0));

        ElementEntry elementEntry = CodecFactory.createElementEntry();
        elementEntry.name(ElementNames.VIEW_TYPE);
        elementEntry.dataType(DataTypes.UINT);
        UInt viewType = CodecFactory.createUInt();
        viewType.value(ViewTypes.FIELD_ID_LIST);
        assertEquals(CodecReturnCodes.SUCCESS, elementEntry.encode(encodeIter, viewType));

        elementEntry.clear();
        elementEntry.name(ElementNames.VIEW_DATA);
        elementEntry.dataType(DataTypes.ARRAY);
        assertEquals(CodecReturnCodes.SUCCESS, elementEntry.encodeInit(encodeIter, 0));
        Array viewArray = CodecFactory.createArray();
        viewArray.primitiveType(DataTypes.INT);
        viewArray.itemLength(2);
        assertEquals(CodecReturnCodes.SUCCESS, viewArray.encodeInit(encodeIter));
        ArrayEntry arrayEntry = CodecFactory.createArrayEntry();
        Int fieldIdValue = CodecFactory.createInt();
        for (int fieldId : fieldIds)
        {
            fieldIdValue.value(fieldId);
            assertEquals(CodecReturnCodes.SUCCESS, arrayEntry.encode(encodeIter, fieldIdValue));
        }
        assertEquals(CodecReturnCodes.SUCCESS, viewArray.encodeComplete(encodeIter, true));
        assertEquals(CodecReturnCodes.SUCCESS, elementEntry.encodeComplete(encodeIter, true));
        assertEquals(CodecReturnCodes.SUCCESS, elementList.encodeComplete(encodeIter, true));

        msg.containerType(DataTypes.ELEMENT_LIST);
        msg.encodedDataBody(buffer);
    }

    private void close(int streamId)
    {
        CloseMsg msg = (CloseMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.CLOSE);
        msg.streamId(streamId);
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        submit(consumer, msg, ReactorFactory.createReactorSubmitOptions());
    }

    private void post(int streamId)
    {
        PostMsg msg = (PostMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.POST);
        msg.streamId(streamId);
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        msg.applyPostComplete();
        msg.applyAck();
        msg.applyHasPostId();
        msg.postId(1);
        msg.applyHasSeqNum();
        msg.seqNum(1);
        submit(consumer, msg, ReactorFactory.createReactorSubmitOptions());
    }

    private void refresh(String item)
    {
        refresh(item, true, true, StreamStates.OPEN);
    }

    private void refreshPart(String item)
    {
        refresh(item, true, false, StreamStates.OPEN);
    }

    private void unsolicitedRefresh(String item)
    {
        refresh(item, false, true, StreamStates.OPEN);
    }

    private void refresh(String item, boolean solicited, boolean complete, int streamState)
    {
        RefreshMsg msg = (RefreshMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.REFRESH);
        msg.streamId(providerStreamId(item));
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        if (solicited)
            msg.applySolicited();
        if (complete)
            msg.applyRefreshComplete();
        msg.groupId().data(ByteBuffer.wrap(ITEM_GROUP));
        msg.state().streamState(streamState);
        msg.state().dataState(streamState == StreamStates.OPEN ? DataStates.OK : DataStates.SUSPECT);
        submit(provider, msg, ReactorFactory.createReactorSubmitOptions());
    }

    private void update(String item)
    {
        UpdateMsg msg = (UpdateMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.UPDATE);
        msg.streamId(providerStreamId(item));
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        submit(provider, msg, ReactorFactory.createReactorSubmitOptions());
    }

    private void status(String item)
    {
        status(item, StreamStates.OPEN);
    }

    private void status(String item, int streamState)
    {
        StatusMsg msg = (StatusMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.STATUS);
        msg.streamId(providerStreamId(item));
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        msg.applyHasState();
        msg.state().streamState(streamState);
        msg.state().dataState(streamState == StreamStates.OPEN ? DataStates.OK : DataStates.SUSPECT);
        submit(provider, msg, ReactorFactory.createReactorSubmitOptions());
    }

    private void generic(String item)
    {
        GenericMsg msg = (GenericMsg)CodecFactory.createMsg();
        msg.msgClass(MsgClasses.GENERIC);
        msg.streamId(providerStreamId(item));
        msg.domainType(DomainTypes.MARKET_PRICE);
        msg.containerType(DataTypes.NO_DATA);
        submit(provider, msg, ReactorFactory.createReactorSubmitOptions());
    }

    /* The provider changes the OpenWindow of its service. */
    private void window(long openWindow)
    {
        Service service = DirectoryMsgFactory.createService();
        service.applyHasLoad();
        service.load().action(FilterEntryActions.UPDATE);
        service.load().applyHasOpenWindow();
        service.load().openWindow(openWindow);
        updateService(service);
    }

    /* The provider changes the status of all items of its service. The service itself stays up. */
    private void serviceStatus(int streamState)
    {
        Service service = DirectoryMsgFactory.createService();
        service.applyHasState();
        service.state().action(FilterEntryActions.UPDATE);
        service.state().serviceState(1);
        service.state().applyHasAcceptingRequests();
        service.state().acceptingRequests(1);
        service.state().applyHasStatus();
        service.state().status().streamState(streamState);
        service.state().status().dataState(DataStates.SUSPECT);
        updateService(service);
    }

    /* The provider changes the status of all items of the default item group. */
    private void groupStatus(int streamState)
    {
        Service.ServiceGroup group = new Service.ServiceGroup();
        group.action(FilterEntryActions.UPDATE);
        group.group().data(ByteBuffer.wrap(ITEM_GROUP));
        group.applyHasStatus();
        group.status().streamState(streamState);
        group.status().dataState(DataStates.SUSPECT);
        Service service = DirectoryMsgFactory.createService();
        service.groupStateList().add(group);
        updateService(service);
    }

    private void updateService(Service service)
    {
        service.action(MapEntryActions.UPDATE);
        service.serviceId(Provider.defaultService().serviceId());
        DirectoryUpdate update = (DirectoryUpdate)DirectoryMsgFactory.createMsg();
        update.rdmMsgType(DirectoryMsgType.UPDATE);
        update.streamId(provider.defaultSessionDirectoryStreamId());
        update.serviceList().add(service);
        assertTrue(provider.submit(update, ReactorFactory.createReactorSubmitOptions()) >= ReactorReturnCodes.SUCCESS);
        run(200);
    }

    private void submit(TestReactorComponent sender, Msg msg, ReactorSubmitOptions submitOptions)
    {
        assertTrue(sender.submit(msg, submitOptions) >= ReactorReturnCodes.SUCCESS);
        if (!isDispatching)
            run(200);
    }

    private boolean isDispatching;

    /* Lets the consumer and the provider process messages and timers. */
    private void run(long msec)
    {
        isDispatching = true;
        long end = System.nanoTime() + msec * 1000000L;
        do
        {
            consumerReactor.dispatch(-1, 20);
            for (TestReactorEvent event = consumerReactor.pollEvent(); event != null; event = consumerReactor.pollEvent())
            {
                if (event.type() == TestReactorEventTypes.MSG)
                    consumerReceived.add(describe(((ReactorMsgEvent)event.reactorEvent()).msg()));
            }

            providerReactor.dispatch(-1, 20);
            for (TestReactorEvent event = providerReactor.pollEvent(); event != null; event = providerReactor.pollEvent())
            {
                if (event.type() == TestReactorEventTypes.MSG)
                    providerReceived(((ReactorMsgEvent)event.reactorEvent()).msg());
            }
        }
        while (System.nanoTime() < end);
        isDispatching = false;
    }

    private void runUntilProviderReceives(String message)
    {
        for (int i = 0; i < 50 && !providerReceived.contains(message); i++)
            run(100);
    }

    private void providerReceived(Msg msg)
    {
        if (msg.msgClass() == MsgClasses.REQUEST)
        {
            String item = msg.msgKey().name().toString();
            providerItems.put(msg.streamId(), item);
            providerStreamIds.put(item, msg.streamId());
            userCounts.put(item, ((RequestMsg)msg).checkHasPriority() ? ((RequestMsg)msg).priority().count() : 1);
        }
        providerReceived.add(MsgClasses.toString(msg.msgClass()) + " " + providerItems.get(msg.streamId()));
    }

    private static String describe(Msg msg)
    {
        boolean isPart = msg.msgClass() == MsgClasses.REFRESH && !((RefreshMsg)msg).checkRefreshComplete();
        return MsgClasses.toString(msg.msgClass()) + (isPart ? " PART " : " ") + msg.streamId();
    }

    private List<String> providerReceived()
    {
        List<String> received = new ArrayList<>(providerReceived);
        providerReceived.clear();
        return received;
    }

    private List<String> consumerReceived()
    {
        List<String> received = new ArrayList<>(consumerReceived);
        consumerReceived.clear();
        return received;
    }

    private int providerStreamId(String item)
    {
        assertTrue("The provider has not received a request for " + item, providerStreamIds.containsKey(item));
        return providerStreamIds.get(item);
    }

    private int userCount(String item)
    {
        return userCounts.get(item);
    }

    private WlService service()
    {
        return consumer.reactorChannel().watchlist().directoryHandler().service(Provider.defaultService().serviceId());
    }

    private static String last(List<String> received)
    {
        return received.isEmpty() ? null : received.get(received.size() - 1);
    }

    private static List<String> sorted(List<String> received)
    {
        Collections.sort(received);
        return received;
    }

    private static List<String> startingWith(String prefix, List<String> received)
    {
        received.removeIf(message -> !message.startsWith(prefix));
        return received;
    }
}
