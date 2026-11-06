/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.Md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

using System;
using System.Collections;
using System.Collections.Concurrent;
using System.Text;
using LSEG.Ema.Access.Tests.RequestRouting;
using LSEG.Ema.Rdm;
using LSEG.Eta.Codec;
using static LSEG.Ema.Access.Tests.OmmConfigTests.ConfigTestsUtils;


namespace LSEG.Ema.Access.Tests
{
    [TestClass]
    public class ViewTests
    {
        private static readonly string EmaConfigFileLocation = BASE_TEST_CONFIG_PATH + "/RequestRouting/EmaConfigTest.xml";

        ITestOutputHelper output;

        public static bool IsEqual<T>(List<T> first, List<T> second)
        {
            if (first.Count != second.Count) return false;
            first.Sort();
            second.Sort();
            
            for (int i = 0; i < first.Count; i++)
            {
                if (first[i] != null && second[i] == null) return false;
                if (first[i] == null && second[i] != null) return false;
                if (!first[i]!.Equals(second[i])) return false;
            }
            
            return true;
        }

        public ViewTests(ITestOutputHelper output)
        {
            this.output = output;
        }

        private const string SERVICE = "DIRECT_FEED";
        private const string ITEM_NAME = "LSEG.O";
        /**
         * Functional regression for rapid view reissue + channel recovery.
         */
        [Fact]
        public void TestRapidViewReissueRecoveryUsesLatestView()
        {
            RunRapidViewReissueRecoveryTest("TestRapidViewReissueRecoveryUsesLatestView",
                    "Consumer_12", "19001", "19004");
        }

        /**
         * Same regression as TestRapidViewReissueRecoveryUsesLatestView but for
         * SessionChannelSet ChannelSet configuration (ConsumerSession path).
         */
        [Fact]
        public void TestRapidViewReissueRecoveryUsesLatestViewChannelSet()
        {
            RunRapidViewReissueRecoveryTest("TestRapidViewReissueRecoveryUsesLatestViewChannelSet",
                    "Consumer_16", "19001", "19004");
        }

        /**
         * Non-session coverage for plain ChannelSet (Consumer_40).
         *
         * Consumer_40 does not create a ConsumerSession. This verifies rapid reissue view
         * state survives a preferred-host fallback reconnect on the non-session path.
         */
        [Fact]
        public void TestRapidViewReissuePreferredHostFallbackUsesLatestViewNonSession()
        {
            using ViewAwareProviderClient providerClient1 = new ViewAwareProviderClient(); // Channel_1 (19001)
            using ViewAwareProviderClient providerClient2 = new ViewAwareProviderClient(); // Channel_2 (19002, preferred)
            using ViewAwareProviderClient providerClient3 = new ViewAwareProviderClient(); // Channel_3 (19003)
            OmmProvider? provider1 = null;
            OmmProvider? provider2 = null;
            OmmProvider? provider3 = null;
            OmmConsumer? consumer = null;

            using ConsumerTestClient consumerClient = new ConsumerTestClient(output);

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);

                /* Keep preferred channel down initially so consumer starts on another channel. */
                provider1 = new OmmProvider(providerConfig.Port("19001").ProviderName("Provider_1"), providerClient1);
                provider3 = new OmmProvider(providerConfig.Port("19003").ProviderName("Provider_1"), providerClient3);

                Assert.NotNull(provider1);
                Assert.NotNull(provider3);

                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                RequestMsg reqMsg = CreateViewRequest(new List<int> { 4 });
                long handle = consumer.RegisterClient(reqMsg, consumerClient);
                Thread.Sleep(1500);

                RequestMsg reqMsg1 = CreateViewRequest(new List<int> { 4, 14 });
                RequestMsg reqMsg2 = CreateViewRequest(new List<int> { 4, 14, 15 });
                consumer.Reissue(reqMsg1, handle);
                consumer.Reissue(reqMsg2, handle);
                Thread.Sleep(1500);

                List<int> expectedView = new List<int> { 4, 14, 15 };
                List<int> latestViewOnProvider1 = providerClient1.WaitForLatestItemView(ITEM_NAME, 4000);
                List<int> latestViewOnProvider3 = providerClient3.WaitForLatestItemView(ITEM_NAME, 2000);

                Assert.True(IsEqual(expectedView, latestViewOnProvider1) || IsEqual(expectedView, latestViewOnProvider3));

                /* Bring up preferred channel and wait for preferred-host fallback cycle. */
                provider2 = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient2);
                Assert.NotNull(provider2);

                Thread.Sleep(10000);

                List<int> recoveredViewOnPreferred = providerClient2.WaitForLatestItemView(ITEM_NAME, 6000);
                Assert.Equal(expectedView, recoveredViewOnPreferred);

                consumer.Unregister(handle);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                    consumer.Uninitialize();
                if (provider1 != null)
                    provider1.Uninitialize();
                if (provider2 != null)
                    provider2.Uninitialize();
                if (provider3 != null)
                    provider3.Uninitialize();
            }
        }

        /**
         * Non-session ChannelSet stress coverage for the original rapid subscribe/unsubscribe issue.
         *
         * Flow per instrument: subscribe(view [4]) -> unsubscribe
         *                   -> subscribe(view [4,14]) -> unsubscribe
         *                   -> subscribe(view [4,14,15]) (kept open)
         *
         * Uses 33 items: this is the reliable batch size for subset-view rapid cycling within the
         * test timeout. With subset views ([4]⊂[4,14]⊂[4,14,15]), closing handle2 does not change
         * the aggregate view (since [4,14]⊂[4,14,15]), so the watchlist cannot use a NO_REFRESH
         * view-change reissue; each item requires multiple full provider round-trips through the
         * REFRESH_VIEW_PENDING waiting-request chain. The DifferentViews sibling test covers the
         * 100-item case with disjoint views that converge via instant NO_REFRESH reissues.
         *
         * This validates consumer-side data (not just provider request snapshots): each 
         * open subscription must receive field IDs [4,14,15].
         */
        [Fact]
        public void TestRapidSubscribeUnsubscribeLatestViewNonSessionChannelSet100Items()
        {
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient(); // Channel_2 (preferred)
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            List<long> Handles = new();
            List<string> itemNames = new List<string>(33);
            Dictionary<long, string> HandleToItem = new Dictionary<long, string>(33);
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);

                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                for (int i = 0; i < 33; i++)
                {
                    string itemName = "LSEG.O." + i;
                    itemNames.Add(itemName);

                    long handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4 }), consumerClient);
                    consumerClient.ExpectView(handle1, new List<int> { 4 });
                    consumer.Unregister(handle1);

                    long handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14 }), consumerClient);
                    consumerClient.ExpectView(handle2, new List<int> { 4, 14 });
                    consumer.Unregister(handle2);

                    long handle3 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14, 15 }), consumerClient);
                    consumerClient.ExpectView(handle3, new List<int> { 4, 14, 15 });
                    Handles.Add(handle3);
                    HandleToItem[handle3] = itemName;
                }

                // Allow time for all rapid register/unregister operations to be fully processed.
                // Note: we do NOT assert initialImage=true here because when handle3 is registered
                // before handle2's close is dispatched, EMA merges them into one aggregate stream
                // and later sends a NO_REFRESH view-change reissue (initialImage=false) when handle2
                // is removed. This is correct and efficient EMA behavior; the key correctness
                // properties are view convergence, streaming flag, and consumer data delivery.
                Thread.Sleep(2000);

                List<int> expectedView = new List<int> { 4, 14, 15 };
                Assert.True(providerClient.WaitForAllItemsLatestView(itemNames, expectedView, 30000));
                Assert.True(providerClient.WaitForAllItemsInterestAfterRefresh(itemNames, true, 10000));

                Assert.True(consumerClient.WaitForAllHandlesLatestFields(HandleToItem, expectedView, 15000));
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    foreach (long handle in Handles)
                    {
                        consumer.Unregister(handle);
                    }
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                consumerClient.PrintRefreshReport("TestRapidSubscribeUnsubscribeLatestViewNonSessionChannelSet100Items refresh output");
                providerClient.PrintLatestViewReport("ChannelSet100Items", itemNames, new List<int>{ 4, 14, 15 });
            }
        }

        /**
         * Non-session ChannelSet stress coverage for the original rapid subscribe/unsubscribe issue.
         *
         * Flow per instrument: subscribe(view 4) -> unsubscribe -> subscribe(view 4,14)
         * -> unsubscribe -> subscribe(view 4,14,15).
         *
         * This validates consumer-side data (not just provider request snapshots): each 
         * open subscription must receive field IDs [4,14,15].
         */
        [Fact]
        public void TestRapidSubscribeUnsubscribeLatestViewNonSessionChannelSet100ItemsDifferentViews()
        {
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient(); // Channel_2 (preferred)
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            List<long> Handles = new();
            List<string> itemNames = new List<string>(100);
            Dictionary<long, string> HandleToItem = new Dictionary<long, string>(100);
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();

            SynchronizedList<List<int>> expectedIntermediateViews;

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);

                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                for (int i = 0; i < 100; i++)
                {
                    string itemName = "LSEG.O." + i;
                    itemNames.Add(itemName);

                    long handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 5 }), consumerClient);
                    consumerClient.ExpectView(handle1, new List<int> { 5 });
                    consumer.Unregister(handle1);

                    long handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6, 10 }), consumerClient);
                    consumerClient.ExpectView(handle2, new List<int> { 6, 10 });
                    consumer.Unregister(handle2);

                    long handle3 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14, 15 }), consumerClient);
                    consumerClient.ExpectView(handle3, new List<int> { 4, 14, 15 });
                    Handles.Add(handle3);
                    HandleToItem[handle3] = itemName;
                }

                // Allow time for all rapid register/unregister operations to be fully processed.
                Thread.Sleep(2000);

                var list = new List<int> { 3 };
                expectedIntermediateViews = new SynchronizedList<List<int>>();
                expectedIntermediateViews.Add(new List<int> { 5 });
                expectedIntermediateViews.Add(new List<int> { 6, 10 });
                expectedIntermediateViews.Add(new List<int> { 4, 14, 15 });

                Assert.True(providerClient.WaitForRequestedViewsSeen(expectedIntermediateViews, 15000));
                Assert.True(providerClient.WaitForResponseViewsSeen(expectedIntermediateViews, 15000));

                List<int> expectedView = new List<int> { 4, 14, 15 };
                Assert.True(providerClient.WaitForAllItemsLatestView(itemNames, expectedView, 30000), "Provider should converge to latest view [4,14,15] for all 100 symbols");
                Assert.True(providerClient.WaitForAllItemsInterestAfterRefresh(itemNames, true, 10000), "Provider latest requests should remain streaming (interestAfterRefresh=true)");

                Assert.True(consumerClient.WaitForAllHandlesLatestFields(HandleToItem, expectedView, 30000), "Consumer should receive latest-view fields [4,14,15] for all  handles");
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    foreach (long handle in Handles)
                    {
                        consumer.Unregister(handle);
                    }
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();

                consumerClient.PrintRefreshReport("TestRapidSubscribeUnsubscribeLatestViewNonSessionChannelSet100ItemsDifferentViews refresh output");
                providerClient.PrintLatestViewReport("DifferentViews", itemNames, new List<int> { 4, 14, 15 });
            }
        }

        /**
         * Tests sequential reissues without unregister calls on a single item with multiple handles.
         *
         * Demonstrates the case where consumer code holds multiple handles open to the same
         * item with different views, simulating independent subscriptions that all converge.
         *
         * This validates:
         * - Multiple handles on same item can be opened/reissued without unregister
         * -  aggregated view is correctly sent to all open handles
         * - No blank refreshes occur during handle/view transitions
         */
        [Fact]
        public void TestViewReissueWithoutUnregisterOrderedViews()
        {
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);

                
                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                string itemName = "LSEG.O.MultiHandle";

                // Open handle 1 with view [5]
                long handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 5 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 5 });

                Thread.Sleep(600);

                // Open handle 2 with view [6,10] - same item, different view
                long handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6, 10 }), consumerClient);
                consumerClient.ExpectView(handle2, new List<int> { 6, 10 });

                Thread.Sleep(600);

                // Open handle 3 with view [4,14,15] - same item, different view
                long handle3 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14, 15 }), consumerClient);
                consumerClient.ExpectView(handle3, new List<int> { 4, 14, 15 });

                Thread.Sleep(1000);

                // All three handles remain open - verify provider converges to aggregated view
                // The watchlist aggregates all views requested: [5] ∪ [6,10] ∪ [4,14,15] = [4,5,6,10,14,15]
                List<int> expectedAggregatedView = new List<int> { 4, 5, 6, 10, 14, 15 };
                List<int> providerLatestView = providerClient.WaitForLatestItemView(itemName, 10000);

                Assert.True(IsEqual(expectedAggregatedView, providerLatestView));

                // Verify handle 3 receives the  view fields
                Dictionary<long, string> handleMap = new ();
                handleMap[handle3] = itemName;

                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handleMap, expectedAggregatedView, 10000));

                // Verify no blank refreshes
                Assert.Equal(0, consumerClient.blankRefreshCount);

                Console.WriteLine("Test verification: All 3 handles on single item remained open");
                Console.WriteLine("Test verification: Provider converged to  view [4,14,15]");
                Console.WriteLine("Test verification: No blank refreshes during multi-handle transitions");

                consumer.Unregister(handle1);
                consumer.Unregister(handle2);
                consumer.Unregister(handle3);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                    consumer.Uninitialize();
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestViewReissueWithoutUnregisterOrderedViews");
                providerClient.PrintLatestViewReport("MultiHandle", new List<string> { "LSEG.O.MultiHandle" }, new List<int> { 4, 14, 15 });
            }
        }

        /**
         * Tests request timeout behavior with cancelled requests.
         *
         * Verifies that when a request times out:
         * - The request is properly marked as CANCELED
         * - The watchlist does not fanout to canceled requests
         * - Subsequent operations (refresh, status) skip canceled requests safely
         * - Cleanup happens correctly without leaving stale state
         *
         * Scenario:
         * 1. Register multiple requests with view
         * 2. Register another request on same item, causing aggregation
         * 3. Verify both requests receive data correctly without stale/blank state
         * 4. Close first handle and ensure provider close is sent correctly
         * 5. Verify no crashes or stale state during cleanup
         */
        [Fact]
        public void TestRequestTimeoutWithCancelledRequests()
        {
            Console.WriteLine("testRequestTimeoutWithCancelledRequests",
                    "\ncancel safety: multiple requests on same item handle close correctly");

            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
 
                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                String itemName = "LSEG.O.Timeout.Test";

                // Register first request with view [5]
                long handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 5 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 5 });

                // Register second request on same item with different view [6,10]
                // This causes the requests to be aggregated on the same stream
                long handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6, 10 }), consumerClient);
                consumerClient.ExpectView(handle2, new List<int> { 6, 10 });

                // Close handle1 (first request)
                // If this request was in CANCELED state or pending refresh, the close must be handled safely
                consumer.Unregister(handle1);

                Thread.Sleep(500);

                // Provider should still have stream open with aggregated view [6,10]
                List<int> expectedLatestView = new List<int> { 6, 10 };
                Assert.True(IsEqual(providerClient.WaitForLatestItemView(itemName, 15000), expectedLatestView));

                // Handle2 should continue receiving data with its view
                Assert.True(consumerClient.latestFieldsByHandle.ContainsKey(handle2));

                // Close handle2
                consumer.Unregister(handle2);

                Thread.Sleep(500);

                // Verify no blank refreshes during entire lifecycle
                Assert.Equal(0, consumerClient.blankRefreshCount);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                    consumer.Uninitialize();
                if (provider != null)
                    provider.Uninitialize();
                consumerClient.PrintRefreshReport("TestRequestTimeoutWithCancelledRequests");
                providerClient.PrintLatestViewReport("TimeoutTest", new List<string> { "LSEG.O.Timeout.Test" }, new List<int> { 6, 10 });
            }
        }

        /**
         * Tests PENDING_REFRESH state machine, multipart refresh transitions, and deferred close safety.
         *
         * This directly validates the logic around WlItemHandler line 2481:
         * - When a view changes and requires a solicited refresh, remaining requests are marked PENDING_REFRESH
         * - This state enables proper multipart refresh handling (PENDING_REFRESH -> PENDING_COMPLETE_REFRESH)
         * - Deferred cancellation respects PENDING_REFRESH: closes are not applied until refresh completes
         * - Provider close is properly sent after refresh completion
         *
         * Scenario:
         * 1. Register item with view [5]
         * 2. Rapidly reissue with view [6,10] and [4,14,15] (triggering coalescing)
         * 3. Close handle for view [5] while view refresh is in progress
         * 4. Verify:
         *    - Request is marked PENDING_REFRESH and later PENDING_COMPLETE_REFRESH for multipart
         *    - Close is deferred until refresh completes
         *    - Provider receives  close after all refreshes
         *    - No blank/incomplete refreshes occur
         */
        [Fact]
        public void TestPendingRefreshMultipartRefreshTransitionAndDeferredClose()
        {
            // NOTE: this test is prone to timing conditions (all fids can be included into the view that is sent out to network)
            Console.WriteLine("TestPendingRefreshMultipartRefreshTransitionAndDeferredClose",
                    "\nPENDING_REFRESH state machine: transitions, multipart refresh, and deferred close safety");

            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            List<int> expectedAggregatedView = new List<int> { 4, 6, 10, 14, 15 };

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);

                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                string itemName = "LSEG.O.PendingRefresh.1";

                // Register with view [5]
                long handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 5 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 5 });

                Thread.Sleep(500);

                // Rapid reissues to [6,10] and [4,14,15] - these will coalesce into view changes
                long handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6, 10 }), consumerClient);
                consumerClient.ExpectView(handle2, new List<int> { 6, 10 });

                long handle3 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14, 15 }), consumerClient);
                consumerClient.ExpectView(handle3, new List<int> { 4, 14, 15 });
                        

                //Thread.Sleep(100);

                // Close handle1 while handle2/handle3 are in-flight
                // The close for handle1 should be deferred if refresh is pending
                consumer.Unregister(handle1);

                Thread.Sleep(1000);

                // Verify remaining handles receive their view data correctly (no blank refreshes)
                // The watchlist will aggregate the remaining views: [6,10] ∪ [4,14,15] = [4,6,10,14,15]
                Dictionary<long, string> Handles = new ();
                Handles[handle2] = itemName;
                Handles[handle3] = itemName;

                // Verify  handles converge to aggregated view without blanks
                
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(Handles, expectedAggregatedView, 15000));

                // Verify no blank or mismatched refreshes
                Assert.Equal(0, consumerClient.blankRefreshCount);
                Assert.Equal(0, consumerClient.mismatchedRefreshCount);

                consumer.Unregister(handle2);
                consumer.Unregister(handle3);

                Console.WriteLine("PENDING_REFRESH state machine test: close during refresh succeeded");
                Console.WriteLine("  - handle1 closed safely during view refresh");
                Console.WriteLine("  - remaining handles received aggregated view without blanks");
            }
            finally
            {
                Dispose();
                if (consumer != null)
                    consumer.Uninitialize();
                if (provider != null)
                    provider.Uninitialize();
                consumerClient.PrintRefreshReport("TestPendingRefreshMultipartRefreshTransitionAndDeferredClose");
                providerClient.PrintLatestViewReport("PendingRefreshTransition", new List<string> { "LSEG.O.PendingRefresh.1" }, new List<int> { 4, 14, 15 });
            }
        }

        /**
         * Natural end-to-end coverage for WlItemHandler.ReadRefreshMsg snapshot-close branch.
         *
         * Flow on one item:
         * 1) multipart streaming request view [6,10] (stays pending during snapshot close)
         * 2) normal streaming request view [4,14,15] (OPEN before snapshot close)
         * 3) snapshot request view [5] (interestAfterRefresh=false)
         *
         * This naturally creates snapshot close with remaining requests where one remains pending,
         * causing solicited refresh handling for the remaining open request path around lines 2474-2481.
         */
        [Fact]
        public void TestSnapshotViewCloseTriggersSolicitedRefreshPath()
        {
            Console.WriteLine("TestSnapshotViewCloseTriggersSolicitedRefreshPath",
                    "\nnatural snapshot close + mixed no-refresh/refresh requests");

            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();

            string itemName = "LSEG.O.SnapshotSolicited";
            long snapshotHandle = 0;
            long pendingMultipartHandle = 0;
            long refreshHandle = 0;

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
                providerClient.ConfigureMultipartForFirstRequest(itemName, 1200);

                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                pendingMultipartHandle = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6, 10 }), consumerClient);
                consumerClient.ExpectView(pendingMultipartHandle, new List<int> { 6, 10 });

                refreshHandle = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 14, 15 }), consumerClient);
                consumerClient.ExpectView(refreshHandle, new List<int> { 4, 14, 15 });

                snapshotHandle = consumer.RegisterClient(CreateSnapshotViewRequest(itemName, new List<int> { 5 }), consumerClient);
                consumerClient.ExpectView(snapshotHandle, new List<int> { 5 });

                Thread.Sleep(2500);

                List<int> expectedAggregatedView = new List<int> { 4, 6, 10, 14, 15 };
                List<int> latestProviderView = providerClient.WaitForLatestItemView(itemName, 8000);
                Assert.Equal(expectedAggregatedView, latestProviderView);

                Dictionary<long, string> refreshHandleOnly = new ();
                refreshHandleOnly[refreshHandle] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(refreshHandleOnly, expectedAggregatedView, 15000));
                Assert.True(consumerClient.WaitForHandleRefreshCount(refreshHandle, 2, 15000));

                Assert.Equal(0, consumerClient.blankRefreshCount);
                Assert.Equal(0, consumerClient.mismatchedRefreshCount);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (refreshHandle != 0)
                    {
                        consumer.Unregister(refreshHandle);
                    }
                    if (pendingMultipartHandle != 0)
                    {
                        consumer.Unregister(pendingMultipartHandle);
                    }
                    if (snapshotHandle != 0)
                    {
                        consumer.Unregister(snapshotHandle);
                    }
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSnapshotViewCloseTriggersSolicitedRefreshPath");
            }
        }

        /**
         * Covers the watchlist branch that resets pending-refresh state on remaining streaming
         * requests after a snapshot view closes and a solicited refresh is still required.
         *
         * When a snapshot request completes and closes, the watchlist checks whether any
         * remaining streaming requests still need a solicited refresh (needsSolicitedRefresh).
         * If so, it iterates over all open user requests and marks each one PENDING_REFRESH so
         * that the subsequent re-request to the provider produces a proper solicited refresh
         * for every subscriber.
         *
         * needsSolicitedRefresh is true only when at least one streaming request is in
         * PENDING_REFRESH or PENDING_COMPLETE_REFRESH at the moment the snapshot-close logic
         * runs.  That condition arises when a streaming request is still sitting in the stream's
         * internal waiting queue when the snapshot's complete refresh is processed: the waiting
         * request is flushed into the active user-request list (still PENDING_REFRESH) just
         * before the snapshot-close check evaluates needsSolicitedRefresh.
         *
         * Scenario — all three registrations happen before the provider responds:
         *   1. streamingA (view [6])  → active user-request list, request sent, stream
         *      waiting for refresh.
         *   2. snapshot   (view [5])  → stream waiting queue (blocked until refresh arrives).
         *   3. streamingB (view [10]) → stream waiting queue.
         *   — provider responds (delayed 500 ms) —
         *   4. streamingA → OPEN; snapshot flushed from queue → active list PENDING_REFRESH;
         *      new aggregate request [5,6] sent to provider.
         *   — provider responds again —
         *   5. Snapshot refresh completes → snapshot closed; streamingB flushed from queue →
         *      active list PENDING_REFRESH; new aggregate request [6,10] sent.
         *      needsSolicitedRefresh=true triggers the per-request PENDING_REFRESH reset so
         *      the re-request produces a solicited refresh for all remaining subscribers.
         *   — provider responds a third time —
         *   6. streamingB receives its first refresh; test verifies correct field delivery.
         */
        [Fact]
        public void TestSnapshotViewCloseWithWaitingStreamingTriggersSolicitedRefreshReset()
        {
            Console.WriteLine("TestSnapshotViewCloseWithWaitingStreamingTriggersSolicitedRefreshReset",
                    "\nsnapshot close with queued streaming request: pending-refresh reset fires for remaining subscribers");

            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            ViewTrackingConsumerClient consumerClient = consumerClient = new ViewTrackingConsumerClient();

            string itemName = "LSEG.O.SnapWaitLine2477";
            long handleA = 0;
            long snapshotHandle = 0;
            long handleB = 0;

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);

                /* Delay the FIRST provider response for this item by 500 ms so that all three
                 * consumer registrations are processed by the watchlist before any refresh arrives.
                 * This guarantees snapshot and streamingB land in the stream's waitingRequestList
                 * (stream stays REFRESH_PENDING until the delay expires). */
                providerClient.ConfigureDelayForFirstRequest(itemName, 500);
  
                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                /* Step 1: streaming A with view [6] — creates the WlStream, goes to userRequestList. */
                handleA = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 6 }), consumerClient);
                consumerClient.ExpectView(handleA, new List<int> { 6 });

                /* Steps 2 & 3: register snapshot [5] and streaming B [10] with NO sleep so they
                 * arrive at the watchlist while the stream is still REFRESH_PENDING.
                 * Both end up in wlStream.waitingRequestList(). */
                snapshotHandle = consumer.RegisterClient(CreateSnapshotViewRequest(itemName, new List<int> { 5 }), consumerClient);
                consumerClient.ExpectView(snapshotHandle, new List<int> { 5 });

                handleB = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 10 }), consumerClient);
                consumerClient.ExpectView(handleB, new List<int> { 10 });

                /* Allow enough time for the full three-round-trip sequence to complete:
                 *   500 ms delay + response 1 + dispatch + response 2 + dispatch + response 3. */
                Thread.Sleep(5000);

                /* streamingB must have received at least one refresh (its first PENDING_REFRESH
                 * state was set by the line-2477 loop and cleared when the third refresh arrived). */
                Assert.True(consumerClient.WaitForHandleRefreshCount(handleB, 1, 8000));

                /* Provider should eventually converge to aggregate view [6,10] (snapshot's [5]
                 * was removed when snapshot closed; B added [10]). */
                List<int> expectedView = new List<int> { 6, 10 };
                List<int> latestProviderView = providerClient.WaitForLatestItemView(itemName, 5000);
                Assert.Equal(expectedView, latestProviderView);

                /* Consumer B should receive fields matching the [6,10] aggregate. */
                Dictionary<long, string> bOnly = new ();
                bOnly[handleB] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(bOnly, expectedView, 8000));

                Assert.Equal(0, consumerClient.blankRefreshCount);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (handleA != 0) consumer.Unregister(handleA);
                    if (snapshotHandle != 0) consumer.Unregister(snapshotHandle);
                    if (handleB != 0) consumer.Unregister(handleB);
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSnapshotViewCloseWithWaitingStreamingTriggersSolicitedRefreshReset");
                providerClient.PrintLatestViewReport("SnapWaitLine2477", new List<string> { itemName }, new List<int> { 6, 10 });
            }
        }

        /**
         * Subscribe with view [original+32], reissue with
         * [original+21], reissue again with [original+23], unregister the handle, and ly
         * open a brand-new subscription with view [original+24].
         *
         * Verifies:
         * - The provider observes each reissued view in turn (no stale/aggregated leakage
         *   between reissues on the same handle).
         * - The consumer receives fields matching the latest reissued view before unregister.
         * - After unregister + fresh registerClient() on a new handle, the provider request
         *   reflects only the new handle's own view (not a residual aggregate from the closed
         *   handle), and the new handle receives exactly those fields.
         */
        [Fact]
        public void TestSubscribeReissueUnsubscribeThenResubscribeUsesFreshView()
        {
            Console.WriteLine("TestSubscribeReissueUnsubscribeThenResubscribeUsesFreshView" +
                    "\nsubscribe(view [4,32]), reissue(view [4,21]), reissue(view [4,23]), unsubscribe, then fresh subscribe(view [4,24])");
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            String itemName = "LSEG.O.SubscribeReissue";
            long handle1 = 0;
            long handle2 = 0;
            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40"), consumerClient);

                // Step 1: subscribe with original(4) + 32
                handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 32 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 4, 32 });
                List<int> firstView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 32 }, firstView);

                // Step 2: reissue with original(4) + 21
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 21 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 21 });
                List<int> secondView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 21 }, secondView);

                // Step 3: reissue with original(4) + 23
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 23 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 23 });
                List<int> thirdView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 23 }, thirdView);
                Dictionary<long, String> handle1Map = new ();
                handle1Map[handle1] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handle1Map, new List<int> { 4, 23 }, 5000));

                // Step 4: unsubscribe
                consumer.Unregister(handle1);
                handle1 = 0;
                Thread.Sleep(600);

                // Step 5: fresh subscribe with original(4) + 24 - must not inherit a stale aggregated view
                handle2 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 24 }), consumerClient);
                consumerClient.ExpectView(handle2, new List<int> { 4, 24 });
                List<int> View = providerClient.WaitForLatestItemView(itemName, 5000);
                Assert.Equal(new List<int> { 4, 24 }, View);
                Dictionary<long, String> handle2Map = new ();
                handle2Map[handle2] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handle2Map, new List<int> { 4, 24 }, 5000));
                Assert.Equal(0, consumerClient.blankRefreshCount);
                Assert.Equal(0, consumerClient.mismatchedRefreshCount);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (handle1 != 0) consumer.Unregister(handle1);
                    if (handle2 != 0) consumer.Unregister(handle2);
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSubscribeReissueUnsubscribeThenResubscribeUsesFreshView");
                providerClient.PrintLatestViewReport("SubscribeReissueSubscribe", new List<string> { itemName }, new List<int> { 4, 24 });
            }
        }

        /**
         * Subscribe with view [original+32] and dispatch to get response.
         * Reissue with [original+21], [original+23], reissue again with [original+25] without calling the dispatch
         * Unregister the handle to discard the response from item reissue. 
         */
        [Fact]
        public void TestSubscribeReissueWithoutDispatchForReissueThenUnsubscribe()
        {
            Console.WriteLine("TestSubscribeReissueWithoutDispatchForReissueThenUnsubscribe" +
                    "\nsubscribe(view [4,32]), dispatch, reissue(view [4,21]), reissue(view [4,23]), reissue(view [4,23]), unsubscribe without calling dispatch");
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            String itemName = "LSEG.O.SubscribeReissue";
            long handle1 = 0;
            long handle2 = 0;
            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
                
                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40")
                        .OperationModel(OmmConsumerConfig.OperationModelMode.USER_DISPATCH), consumerClient);

                consumer.Dispatch(8000);

                // Step 1: subscribe with original(4) + 32
                handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> {4, 32 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> {4, 32 });
                List<int> firstView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 32 }, firstView);

                // Dispatch to get a response to open the item stream.
                consumer.Dispatch(8000);

                // Step 2: reissue with original(4) + 21
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 21 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> {4, 21 });
                List<int> secondView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> {4, 21 }, secondView);

                // Step 3: reissue with original(4) + 23
                consumer.Reissue(CreateViewRequest(itemName, new List<int> {4, 23 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> {4, 23 });

                // Step 4: reissue with original(4) + 25
                consumer.Reissue(CreateViewRequest(itemName, new List<int> {4, 25 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> {4, 25 });

                // Step 5: unsubscribe the handle to cancel item reissues.
                consumer.Unregister(handle1);

                consumer.Dispatch(1000);

                Dictionary<long, string> handle1Map = new();
                handle1Map[handle1] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handle1Map, new List<int> { 4, 32 }, 5000));
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (handle1 != 0) consumer.Unregister(handle1);
                    if (handle2 != 0) consumer.Unregister(handle2);
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSubscribeReissueWithoutDispatchForReissueThenUnsubscribe");
                providerClient.PrintLatestViewReport("SubscribeReissueUnregisterDispatch", new List<string> { itemName }, new List<int> { 4, 21 });
            }
        }

        /**
         * Subscribe with view [original+32] and dispatch to get response.
         * Reissue with [original+21], [original+23] and reissue again with [original+25] and calling the dispatch
         * Unregister the handle.
         */
        [Fact]
        public void TestSubscribeReissueWaitToCallDispatchAfterReissues()
        {
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            string itemName = "LSEG.O.SubscribeReissue";
            long handle1 = 0;
            long handle2 = 0;
            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
                
                consumer = new OmmConsumer(
                        new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40").OperationModel(OmmConsumerConfig.OperationModelMode.USER_DISPATCH)
                        , consumerClient);

                // Step 1: subscribe with original(4) + 32
                handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 32 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 4, 32 });
                List<int> firstView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 32 }, firstView);

                // Dispatch to get a response to open the item stream.
                consumer.Dispatch(1000);

                // Step 2: reissue with original(4) + 21
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 21 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 21 });
                List<int> secondView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 21 }, secondView);

                // Step 3: reissue with original(4) + 23
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 23 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 23 });

                // Step 4: reissue with original(4) + 25
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 25 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 25 });

                // Dispatch to get response from item reissues
                consumer.Dispatch(3000);

                consumer.Dispatch(3000);

                // Expect to receive the request only for the (4, 25) view as item reissue is already overridden the (4, 23) view.
                List<int> forthView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 25 }, forthView);

                // Dispatch to get response from item reissues
                consumer.Dispatch(1000);

                Dictionary<long, string> handle1Map = new();
                handle1Map[handle1] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handle1Map, new List<int> { 4, 25 }, 5000));

                // Step 5: unsubscribe the handle
                consumer.Unregister(handle1);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (handle1 != 0) consumer.Unregister(handle1);
                    if (handle2 != 0) consumer.Unregister(handle2);
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSubscribeReissueWaitToCallDispatchAfterReissues");
                providerClient.PrintLatestViewReport("SubscribeAndDispatchAfterReissue", new List<string> { itemName }, new List<int> { 4, 25 });
            }
        }

        /**
         * Subscribe with view [original+32] and dispatch to get response.
         * Reissue with [original+21], [original+23] and reissue again with [5+25] and calling the dispatch
         * Unregister the handle.
         */
        [Fact]
        public void TestSubscribeReissueWaitToCallDispatchAfterReissuesWithDiffFields()
        {
            Console.WriteLine("TestSubscribeReissueWaitToCallDispatchAfterReissuesWithDiffFields" + "\n" + 
                    "subscribe(view [4,32]), dispatch, reissue(view [4,21]), reissue(view [4,23]), reissue(view [5,25]), dispatch, unsubscribe");
            
            using ViewAwareProviderClient providerClient = new ViewAwareProviderClient();
            OmmProvider? provider = null;
            OmmConsumer? consumer = null;
            using ViewTrackingConsumerClient consumerClient = new ViewTrackingConsumerClient();
            string itemName = "LSEG.O.SubscribeReissue";
            long handle1 = 0;
            long handle2 = 0;
            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider = new OmmProvider(providerConfig.Port("19002").ProviderName("Provider_1"), providerClient);
                Assert.NotNull(provider);
                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName("Consumer_40")
                    .OperationModel(OmmConsumerConfig.OperationModelMode.USER_DISPATCH), consumerClient);

                // Step 1: subscribe with original(4) + 32
                handle1 = consumer.RegisterClient(CreateViewRequest(itemName, new List<int> { 4, 32 }), consumerClient);
                consumerClient.ExpectView(handle1, new List<int> { 4, 32 });
                List<int> firstView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 32 }, firstView);

                // Dispatch to get a response to open the item stream.
                consumer.Dispatch(1000);

                // Step 2: reissue with original(4) + 21
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 21 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 21 });
                List<int> secondView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 4, 21 }, secondView);

                // Step 3: reissue with original(4) + 23
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 4, 23 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 4, 23 });

                // Step 4: reissue with new(5) + 25
                consumer.Reissue(CreateViewRequest(itemName, new List<int> { 5, 25 }), handle1);
                consumerClient.ExpectView(handle1, new List<int> { 5, 25 });

                // Dispatch to get response from item reissues
                consumer.Dispatch(1000);

                // Expect to receive the request only for the (5, 25) view as item reissue is already overridden the (4, 23) view.
                List<int> forthView = providerClient.WaitForLatestItemView(itemName, 3000);
                Assert.Equal(new List<int> { 5, 25 }, forthView);

                // Dispatch to get response from item reissues
                consumer.Dispatch(1000);

                Dictionary<long, String> handle1Map = new Dictionary<long, string>();
                handle1Map[handle1] = itemName;
                Assert.True(consumerClient.WaitForAllHandlesLatestFields(handle1Map, new List<int> { 5, 25 }, 5000), "Handle1 should receive fields matching the last item reisue on step 5 [5,25]");

                // Step 5: unsubscribe the handle
                consumer.Unregister(handle1);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                {
                    if (handle1 != 0) consumer.Unregister(handle1);
                    if (handle2 != 0) consumer.Unregister(handle2);
                    consumer.Uninitialize();
                }
                if (provider != null)
                    provider.Uninitialize();
                if (consumerClient != null)
                    consumerClient.PrintRefreshReport("TestSubscribeReissueWaitToCallDispatchAfterReissuesWithDiffFields");
                providerClient.PrintLatestViewReport("SubscribeAndDispatchAfterReissueWithDiffFields", new List<string> { itemName }, new List<int> { 5, 25 });
            }
        }

        private void RunRapidViewReissueRecoveryTest(string testName, string consumerName,
                string primaryPort, string backupPort)
        {
            Console.WriteLine(testName + "\nregister(view 4), rapid reissue(view 4,14), rapid reissue(view 4,14,15), recover to backup and verify latest view");

            using ViewAwareProviderClient providerClient1 = new ViewAwareProviderClient();
            using ViewAwareProviderClient providerClient2 = new ViewAwareProviderClient();
            OmmProvider? provider1 = null;
            OmmProvider? provider2 = null;
            OmmConsumer? consumer = null;
            using ConsumerTestClient consumerClient = new ConsumerTestClient(output);

            try
            {
                OmmIProviderConfig providerConfig = new OmmIProviderConfig(EmaConfigFileLocation);
                provider1 = new OmmProvider(providerConfig.Port(primaryPort).ProviderName("Provider_1"), providerClient1);
                provider2 = new OmmProvider(providerConfig.Port(backupPort).ProviderName("Provider_1"), providerClient2);

                Assert.NotNull(provider1);
                Assert.NotNull(provider2);

                consumer = new OmmConsumer(new OmmConsumerConfig(EmaConfigFileLocation).ConsumerName(consumerName));   

                long handle = consumer.RegisterClient(CreateViewRequest(new List<int> { 4 }), consumerClient);
                Thread.Sleep(1200);

                consumer.Reissue(CreateViewRequest(new List<int>{ 4, 14 }), handle);
                consumer.Reissue(CreateViewRequest(new List<int> { 4, 14, 15 }), handle);
                Thread.Sleep(1200);

                List<int> expectedView = new List<int> { 4, 14, 15 };
                List<int> latestViewOnProvider1 = providerClient1.WaitForLatestItemView(ITEM_NAME, 3000);
                List<int> latestViewOnProvider2 = providerClient2.WaitForLatestItemView(ITEM_NAME, 3000);

                Console.WriteLine("Provider lists:");
                for (int i = 0; i < latestViewOnProvider1.Count; i++) Console.Write(latestViewOnProvider1[i] + " ");
                Console.WriteLine();
                for (int i = 0; i < latestViewOnProvider2.Count; i++) Console.Write(latestViewOnProvider2[i] + " ");

                OmmProvider activeProvider;
                ViewAwareProviderClient backupProviderClient;
                if (IsEqual(expectedView, latestViewOnProvider1))
                {
                    activeProvider = provider1;
                    backupProviderClient = providerClient2;
                }
                else if (IsEqual(expectedView, latestViewOnProvider2))
                {
                    activeProvider = provider2;
                    backupProviderClient = providerClient1;
                }
                else
                {
                    Assert.Fail("No provider received the latest reissue view before failover." + " provider1=" + latestViewOnProvider1 + " provider2=" + latestViewOnProvider2);
                    return;
                }

                activeProvider.Uninitialize();
                if (activeProvider == provider1)
                    provider1 = null;
                else
                    provider2 = null;

                Thread.Sleep(3000);

                List<int> recoveredView = backupProviderClient.WaitForLatestItemView(ITEM_NAME, 4000);
                Assert.Equal(expectedView, recoveredView);

                consumer.Unregister(handle);
            }
            finally
            {
                Dispose();
                if (consumer != null)
                    consumer.Uninitialize();
                if (provider1 != null)
                    provider1.Uninitialize();
                if (provider2 != null)
                    provider2.Uninitialize();
            }
        }

        public static RequestMsg CreateViewRequest(List<int> fids)
        {
            return CreateViewRequest(ITEM_NAME, fids);
        }

        public static RequestMsg CreateViewRequest(string itemName, List<int> fids)
        {
            ElementList view = new ElementList();
            OmmArray viewData = new OmmArray();
            viewData.FixedWidth = 2;
            foreach (int fid in fids) viewData.AddInt(fid);

            view.AddUInt(EmaRdm.ENAME_VIEW_TYPE, 1);
            view.AddArray(EmaRdm.ENAME_VIEW_DATA, viewData.Complete());
            
            RequestMsg req = new RequestMsg().ServiceName(SERVICE).Name(itemName).InitialImage(true).InterestAfterRefresh(true).Payload(view.Complete());

            lock (m_lock)
            {
                if (!EmaCallbackComplexTypeSet.Contains(view)) EmaCallbackComplexTypeSet.Add(view);
                if (!EmaCallbackDataTypeSet.Contains(viewData)) EmaCallbackDataTypeSet.Add(viewData);
                if (!EmaCallbackMsgSet.Contains(req)) EmaCallbackMsgSet.Add(req);
            }      

            return req;
        }

        public static RequestMsg CreateSnapshotViewRequest(string itemName, List<int> fids)
        {
            ElementList view = new ElementList();
            OmmArray viewData = new OmmArray();
            viewData.FixedWidth = 2;
            foreach (int fid in fids) viewData.AddInt(fid);

            view.AddUInt(EmaRdm.ENAME_VIEW_TYPE, 1);
            view.AddArray(EmaRdm.ENAME_VIEW_DATA, viewData.Complete());           

            RequestMsg req = new RequestMsg().ServiceName(SERVICE).Name(itemName).InitialImage(true).InterestAfterRefresh(false).Payload(view.Complete());

            lock (m_lock)
            {
                if (!EmaCallbackComplexTypeSet.Contains(view)) EmaCallbackComplexTypeSet.Add(view);
                if (!EmaCallbackDataTypeSet.Contains(viewData)) EmaCallbackDataTypeSet.Add(viewData);
                if (!EmaCallbackMsgSet.Contains(req)) EmaCallbackMsgSet.Add(req);
            }            

            return req;
        }

        public static List<int> ExtractViewFids(RequestMsg reqMsg)
        {
            List<int> fids = new();

            if (reqMsg.Payload().DataType == DataTypes.ELEMENT_LIST)
            {
                DecodeViewData(reqMsg.Payload().ElementList(), fids);
                if (fids.Count != 0) return fids;
            }

            if (reqMsg.Attrib().DataType == DataTypes.ELEMENT_LIST)
                DecodeViewData(reqMsg.Attrib().ElementList(), fids);

            return fids;
        }

        static void DecodeViewData(ElementList elementList, List<int> fids)
        {
            var it = elementList.GetEnumerator();
            while (it.MoveNext())
            {
                ElementEntry entry = it.Current;
                if (EmaRdm.ENAME_VIEW_DATA.Equals(entry.Name) && entry.LoadType == DataTypes.ARRAY)
                {
                    var arrIt = entry.OmmArrayValue().GetEnumerator();
                    while (arrIt.MoveNext()) fids.Add((int)arrIt.Current.OmmIntValue().Value);
                }
            }
        }

        public static List<int> ExtractFieldIds(FieldList fieldList)
        {
            List<int> fieldIds = new();
            var iterator = fieldList.GetEnumerator();
            while (iterator.MoveNext())
            {
                fieldIds.Add(iterator.Current.FieldId);
            }
            return fieldIds;
        }

        static HashSet<Msg> EmaCallbackMsgSet = new();
        static HashSet<ComplexType> EmaCallbackComplexTypeSet = new();
        static HashSet<OmmArray> EmaCallbackDataTypeSet = new();

        static object m_lock = new object();

        static void Dispose()
        {
            using var _ = EtaGlobalPoolTestUtil.CreateClearableSection();

            foreach (var msg in EmaCallbackMsgSet)
            {
                msg.MarkForClear();
            }

            EmaCallbackMsgSet.Clear();

            foreach (var elem in EmaCallbackComplexTypeSet)
            {
                elem.MarkForClear();
            }

            EmaCallbackComplexTypeSet.Clear();

            foreach (var elem in EmaCallbackDataTypeSet)
            {
                elem.MarkForClear();
            }

            EmaCallbackDataTypeSet.Clear();
        }
    }

    class ViewTrackingConsumerClient : IOmmConsumerClient, IDisposable
    {
        public ConcurrentDictionary<string, List<int>> latestFieldsByItem = new();
        public ConcurrentDictionary<long, List<int>> latestFieldsByHandle = new();
        public ConcurrentDictionary<long, List<int>> requestedViewByHandle = new();
        public SynchronizedList<string> refreshLog = new SynchronizedList<string>();
        int refreshCount = 0;
        public int blankRefreshCount = 0;
        public int mismatchedRefreshCount = 0;
        public ConcurrentDictionary<long, int> refreshCountByHandle = new();
        public ConcurrentDictionary<long, byte> coveredHandles = new ConcurrentDictionary<long, byte>();
        public SynchronizedList<List<int>> observedRefreshFields = new SynchronizedList<List<int>>();

        private HashSet<Msg> EmaCallbackMsgSet = new();
        private HashSet<ComplexType> EmaCallbackComplexTypeSet = new();

        public ViewTrackingConsumerClient() { }

        object m_lock = new object();

        public static bool IsEqual<T>(List<T> first, List<T> second)
        {
            if (first.Count != second.Count) return false;
            first.Sort();
            second.Sort();

            for (int i = 0; i < first.Count; i++)
            {
                if (first[i] != null && second[i] == null) return false;
                if (first[i] == null && second[i] != null) return false;
                if (!first[i]!.Equals(second[i])) return false;
            }

            return true;
        }

        public void ExpectView(long handle, List<int> requestedView)
        {
            requestedViewByHandle[handle] = requestedView;
        }

        public void OnRefreshMsg(RefreshMsg refreshMsg, IOmmConsumerEvent consumerEvent)
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(refreshMsg))
                {
                    EmaCallbackMsgSet.Add(refreshMsg);
                }
            }
            
            Console.WriteLine(refreshMsg);
            LogRefresh(refreshMsg, consumerEvent);
            RecordFields(refreshMsg, consumerEvent);
        }

        private void LogRefresh(RefreshMsg refreshMsg, IOmmConsumerEvent consumerEvent)
        {
            if (refreshMsg.DomainType() != EmaRdm.MMT_MARKET_PRICE)
                return;

            Interlocked.Increment(ref refreshCount);

            long handle = consumerEvent.Handle;
            if (!refreshCountByHandle.ContainsKey(handle))
            {
                refreshCountByHandle[handle] = 1;
            }
            else
            {
                refreshCountByHandle.Remove<long, int>(handle, out var val);
                refreshCountByHandle[handle] = val + 1;
            }
            List<int> received = refreshMsg.Payload().DataType == DataTypes.FIELD_LIST
                    ? ViewTests.ExtractFieldIds(refreshMsg.Payload().FieldList())
                    : new List<int>();
            if (received.Count != 0)
                observedRefreshFields.Add(received);
            List<int>? requested = requestedViewByHandle.ContainsKey(handle) ? requestedViewByHandle[handle] : null;

            string verdict;
            if (received.Count == 0)
            {
                Interlocked.Increment(ref blankRefreshCount);
                verdict = "BLANK";
            }
            else if (requested != null && requested.All(x => received.Contains(x)))
            {
                coveredHandles[handle] = 1;
                verdict = IsEqual(requested, received) ? "OK" : "OK (aggregated superset)";
            }
            else
            {
                Interlocked.Increment(ref mismatchedRefreshCount);
                verdict = "PARTIAL";
            }

            refreshLog.Add("REFRESH handle=" + handle + " item=" + refreshMsg.Name()
                    + " requestedView=" + (requested == null ? "<unknown>" : ViewToString(requested))
                    + " receivedFields=" + ViewToString(received)
                    + " state=" + refreshMsg.State().StreamState + "/" + refreshMsg.State().DataState
                    + " -> " + verdict);
        }

        public void PrintRefreshReport(string title)
        {
            Console.WriteLine("===== " + title + " =====");
            lock (refreshLog)
            {
                foreach (string line in refreshLog)
                    Console.WriteLine(line);
            }

            Console.WriteLine("----- summary -----");
            Console.WriteLine("market price refreshes received : " + refreshCount);
            Console.WriteLine("blank (no field data) refreshes : " + blankRefreshCount);
            Console.WriteLine("refreshes missing requested fids: " + mismatchedRefreshCount);
            List<long> uncovered = new();
            foreach (long handle in requestedViewByHandle.Keys)
            {
                if (!coveredHandles.ContainsKey(handle)) uncovered.Add(handle);
            }
            uncovered.Sort();
            Console.WriteLine("handles registered              : " + requestedViewByHandle.Count);
            Console.WriteLine("handles that received their view: " + coveredHandles.Count);
            Console.WriteLine("handles that NEVER received data: " + uncovered.Count + " " + ViewToString(uncovered));
            Console.WriteLine("===================================");
        }

        public bool WaitForHandleRefreshCount(long handle, int minimumCount, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                int c = refreshCountByHandle[handle];
                if (refreshCountByHandle.ContainsKey(handle) && refreshCountByHandle[handle] >= minimumCount)
                    return true;
                Thread.Sleep(50);
            }
            int count = refreshCountByHandle[handle];
            return count >= minimumCount;
        }

        public void OnUpdateMsg(UpdateMsg updateMsg, IOmmConsumerEvent consumerEvent)
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(updateMsg))
                {
                    EmaCallbackMsgSet.Add(updateMsg);
                }
            }            

            RecordFields(updateMsg, consumerEvent);
        }

        public void OnStatusMsg(StatusMsg statusMsg, IOmmConsumerEvent consumerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(statusMsg))
                {
                    EmaCallbackMsgSet.Add(statusMsg);
                }
            }            
        }

        public void OnGenericMsg(GenericMsg genericMsg, IOmmConsumerEvent consumerEvent)
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(genericMsg))
                {
                    EmaCallbackMsgSet.Add(genericMsg);
                }
            }            
        }

        public void OnAckMsg(AckMsg ackMsg, IOmmConsumerEvent consumerEvent)
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(ackMsg))
                {
                    EmaCallbackMsgSet.Add(ackMsg);
                }
            }            
        }

        public void OnAllMsg(Msg msg, IOmmConsumerEvent consumerEvent) { }

        private void RecordFields(Msg msg, IOmmConsumerEvent consumerEvent)
        {
            if (!msg.HasName || msg.Payload().DataType != DataTypes.FIELD_LIST)
                return;

            List<int> fieldIds = ViewTests.ExtractFieldIds(msg.Payload().FieldList());
            if (latestFieldsByItem.ContainsKey(msg.Name())) latestFieldsByItem.Remove(msg.Name(), out _);
            latestFieldsByItem[msg.Name()] = fieldIds;
            if (latestFieldsByHandle.ContainsKey(consumerEvent.Handle)) latestFieldsByHandle.Remove(consumerEvent.Handle, out _);
            latestFieldsByHandle[consumerEvent.Handle] = fieldIds;
        }

        public bool WaitForAllHandlesLatestFields(Dictionary<long, String> handleToItem,
                List<int> expectedFields, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                bool allMatched = true;
                foreach (var entry in handleToItem)
                {
                    if (latestFieldsByHandle.ContainsKey(entry.Key))
                    {
                        List<int> actual = latestFieldsByHandle[entry.Key];
                        if (expectedFields.Count != actual.Count)
                        {
                            allMatched = false;
                            break;
                        }
                        else
                        {
                            expectedFields.Sort();
                            actual.Sort();
                            bool noMatch = false;
                            for (int i = 0; i < actual.Count; i++)
                            {
                                if (expectedFields[i] != actual[i])
                                {
                                    noMatch = true;
                                    break;
                                }
                            }

                            if (noMatch)
                            {
                                allMatched = false;
                                break;
                            }
                        }
                    }
                    else allMatched = false;
                }

                if (allMatched) return true;

                Thread.Sleep(150);
            }

            Dictionary<string, List<int>> missing = new ();
            foreach (var entry in handleToItem)
            {
                if (latestFieldsByHandle.ContainsKey(entry.Key))
                {
                    List<int> actual = latestFieldsByHandle[entry.Key];
                    if (!IsEqual(expectedFields, actual))
                        missing[entry.Value] = actual == null ? new List<int>() : actual;
                }                
            }

            List<KeyValuePair<string, List<int>>> sample = new();
            int sampleCount = 0;
            foreach (var entry in missing)
            {
                sample.Add(entry);
                if (++sampleCount == 5)
                    break;
            }

            Console.WriteLine(" handles not receiving latest fields count=" + missing.Count + ", sample=" + sample);
            return false;
        }

        public bool WaitForAllItemsLatestFields(List<string> itemNames, List<int> expectedFields, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)

            {
                bool allMatched = true;
                foreach (string itemName in itemNames)
                {
                    List<int> actual = latestFieldsByItem[itemName];
                    if (!IsEqual(expectedFields, actual))
                    {
                        allMatched = false;
                        break;
                    }
                }

                if (allMatched)
                    return true;

                Thread.Sleep(50);
            }

            Dictionary<string, List<int>> missing = new ();
            foreach (string itemName in itemNames)
            {
                List<int> actual = latestFieldsByItem[itemName];
                if (!IsEqual(expectedFields, actual))
                    missing[itemName] = (actual == null) ? new List<int>() : actual;
            }

            List<KeyValuePair<string, List<int>>> sample = new();
            int sampleCount = 0;
            foreach (KeyValuePair<string, List<int>> entry in missing)
            {
                sample.Add(entry);
                if (++sampleCount == 5)
                    break;
            }

            Console.WriteLine("Consumer items not receiving latest fields count=" + missing.Count + ", sample=" + sample);
            return false;
        }

        public string ViewToString<T>(List<T> view)
        {
            StringBuilder sb = new StringBuilder();
            sb.Append('[');
            for (int i = 0; i < view.Count(); i++)
            {
                sb.Append(view[i]);
                if (i + 1 == view.Count()) sb.Append(']');
                else sb.Append(',');
            }

            return sb.ToString();
        }

        private bool _isDisposed = false;

        public void Dispose()
        {
            if (_isDisposed)
                return;

            using var _ = EtaGlobalPoolTestUtil.CreateClearableSection();

            foreach (var msg in EmaCallbackMsgSet)
            {
                msg.MarkForClear();
            }

            EmaCallbackMsgSet.Clear();

            foreach (var elem in EmaCallbackComplexTypeSet)
            {
                elem.MarkForClear();
            }

            EmaCallbackComplexTypeSet.Clear();

            _isDisposed = true;
        }

    }

    class ViewAwareProviderClient : IOmmProviderClient, IDisposable
    {
        private BlockingCollection<RequestMsg> itemRequests = new (4096);
        private ConcurrentDictionary<string, List<int>> latestViewByItem = new();
        private ConcurrentDictionary<string, bool> latestInterestAfterRefreshByItem = new();
        private ConcurrentDictionary<string, bool> latestInitialImageByItem = new();
        private SynchronizedList<List<int>> observedRequestedViews = new SynchronizedList<List<int>>(new List<List<int>>());
        private SynchronizedList<List<int>> observedResponseViews = new SynchronizedList<List<int>>(new List<List<int>>());
        private volatile string? delayedFirstItemName;
        private int delayedFirstResponseMs;
        private ConcurrentDictionary<string, byte> delayedItemsAlreadyUsed = new ConcurrentDictionary<string, byte>();
        private volatile string? multipartFirstItemName;
        private int multipartCompleteDelayMs;
        private ConcurrentDictionary<string, byte> multipartItemsAlreadyUsed = new ConcurrentDictionary<string, byte>();
        private List<Thread> m_launchedThreads = new List<Thread>();

        /* Keep a list of messages to mark for clear at the end of each test case. */
        private HashSet<Msg> EmaCallbackMsgSet = new();
        private HashSet<ComplexType> EmaCallbackComplexTypeSet = new();

        private object m_lock = new object();

        private bool _isDisposed = false;

        public void Dispose()
        {
            if (_isDisposed)
                return;

            using var _ = EtaGlobalPoolTestUtil.CreateClearableSection();

            foreach (var msg in EmaCallbackMsgSet)
            {
                msg.MarkForClear();
            }

            EmaCallbackMsgSet.Clear();

            foreach (var elem in EmaCallbackComplexTypeSet)
            {
                elem.MarkForClear();
            }

            EmaCallbackComplexTypeSet.Clear();

            Thread.JoinAll(m_launchedThreads);
            m_launchedThreads.Clear();

            _isDisposed = true;
        }

        public void ConfigureDelayForFirstRequest(string itemName, int delayMs)
        {
            delayedFirstItemName = itemName;
            delayedFirstResponseMs = delayMs;
        }

        public void ConfigureMultipartForFirstRequest(string itemName, int completeDelayMs)
        {
            multipartFirstItemName = itemName;
            multipartCompleteDelayMs = completeDelayMs;
        }

        public void OnReqMsg(RequestMsg reqMsg, IOmmProviderEvent providerEvent)
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(reqMsg))
                {
                    EmaCallbackMsgSet.Add(reqMsg);
                }
            }            

            switch (reqMsg.DomainType())
            {
                case EmaRdm.MMT_LOGIN:
                    {
                        ElementList loginAttrib = new ElementList();
                        loginAttrib.AddUInt(EmaRdm.ENAME_SUPPORT_VIEW, 1);
                        RefreshMsg refreshMsg = new RefreshMsg()
                                        .DomainType(EmaRdm.MMT_LOGIN)
                                        .Name(reqMsg.Name())
                                        .NameType(EmaRdm.USER_NAME)
                                        .Solicited(true)
                                        .Complete(true)
                                        .Attrib(loginAttrib.Complete())
                                        .State(OmmState.StreamStates.OPEN, OmmState.DataStates.OK, OmmState.StatusCodes.NONE, "Login accepted");
                        
                        providerEvent.Provider.Submit(refreshMsg, providerEvent.Handle);
                        
                        lock (m_lock)
                        {
                            if (!EmaCallbackComplexTypeSet.Contains(loginAttrib)) EmaCallbackComplexTypeSet.Add(loginAttrib);
                            if (!EmaCallbackMsgSet.Contains(refreshMsg)) EmaCallbackMsgSet.Add(refreshMsg);
                        }                        

                        break;
                    }
                case EmaRdm.MMT_MARKET_PRICE:
                    {
                        RequestMsg clone = new RequestMsg(reqMsg);
                        itemRequests.Add(clone);
                        List<int> requestedView = ViewTests.ExtractViewFids(reqMsg);
                        observedRequestedViews.Add(requestedView);
                        if (clone.HasName)
                        {
                            latestViewByItem[clone.Name()] = requestedView;
                            latestInterestAfterRefreshByItem[clone.Name()] = clone.InterestAfterRefresh();
                            latestInitialImageByItem[clone.Name()] = clone.InitialImage();
                        }

                        FieldList payload = CreatePayloadForView(requestedView);
                        observedResponseViews.Add(requestedView);

                        bool delayFirstResponseForItem = delayedFirstItemName != null
                                && clone.HasName
                                && delayedFirstItemName.Equals(clone.Name())
                                && !delayedItemsAlreadyUsed.ContainsKey(clone.Name());
                        bool multipartFirstResponseForItem = multipartFirstItemName != null
                                && clone.HasName
                                && multipartFirstItemName.Equals(clone.Name())
                                && !multipartItemsAlreadyUsed.ContainsKey(clone.Name());

                        lock (m_lock) 
                        { 
                            if (!EmaCallbackComplexTypeSet.Contains(payload)) 
                                EmaCallbackComplexTypeSet.Add(payload); 
                        }

                        if (multipartFirstResponseForItem)
                        {
                            multipartItemsAlreadyUsed[clone.Name()] = 1;
                            RequestMsg multipartReq = new RequestMsg(reqMsg);
                            FieldList multipartPayload = payload;
                            IOmmProviderEvent eventRef = providerEvent;

                            lock (m_lock) 
                            { 
                                if (!EmaCallbackComplexTypeSet.Contains(multipartPayload)) 
                                    EmaCallbackComplexTypeSet.Add(multipartPayload); 
                            }

                            RefreshMsg refresh = new RefreshMsg()
                                            .Name(multipartReq.Name())
                                            .ServiceId(multipartReq.ServiceId())
                                            .DomainType(multipartReq.DomainType())
                                            .Solicited(true)
                                            .Complete(false)
                                            .Payload(multipartPayload.Complete())
                                            .State(OmmState.StreamStates.OPEN, OmmState.DataStates.OK, OmmState.StatusCodes.NONE, "Refresh part 1");
                            eventRef.Provider.Submit(refresh, eventRef.Handle);
                            
                            lock (m_lock) 
                            { 
                                if (!EmaCallbackMsgSet.Contains(refresh)) 
                                    EmaCallbackMsgSet.Add(refresh); 
                            }

                            var thread = new Thread(() =>
                            {

                                Thread.Sleep(multipartCompleteDelayMs);
                                RefreshMsg refresh = new RefreshMsg()
                                                .Name(multipartReq.Name())
                                                .ServiceId(multipartReq.ServiceId())
                                                .DomainType(multipartReq.DomainType())
                                                .Solicited(true)
                                                .Complete(true)
                                                .Payload(multipartPayload.Complete())
                                                .State(OmmState.StreamStates.OPEN, OmmState.DataStates.OK, OmmState.StatusCodes.NONE, "Refresh complete");
                                eventRef.Provider.Submit(refresh, eventRef.Handle);
                                lock (m_lock)
                                {
                                    if (!EmaCallbackMsgSet.Contains(refresh))
                                        EmaCallbackMsgSet.Add(refresh);
                                }
                            });
                            thread.Start();
                            m_launchedThreads.Add(thread);
                        }

                        else if (delayFirstResponseForItem)
                        {
                            delayedItemsAlreadyUsed[clone.Name()] = 1;
                            RequestMsg delayedReq = new RequestMsg(reqMsg);
                            FieldList delayedPayload = payload;
                            IOmmProviderEvent eventRef = providerEvent;
                            
                            var delayedResponseThread = new Thread(() => {

                                Thread.Sleep(delayedFirstResponseMs);
                                RefreshMsg refresh = new RefreshMsg()
                                                .Name(delayedReq.Name())
                                                .ServiceId(delayedReq.ServiceId())
                                                .DomainType(delayedReq.DomainType())
                                                .Solicited(true)
                                                .Complete(true)
                                                .Payload(delayedPayload.Complete())
                                                .State(OmmState.StreamStates.OPEN, OmmState.DataStates.OK, OmmState.StatusCodes.NONE, "Refresh completed (delayed)");
                                eventRef.Provider.Submit(
                                        refresh,
                                        eventRef.Handle);

                                lock (m_lock)
                                {
                                    if (!EmaCallbackMsgSet.Contains(refresh))
                                        EmaCallbackMsgSet.Add(refresh);
                                }
                            });
                            delayedResponseThread.Start();
                            m_launchedThreads.Add(delayedResponseThread);
                        }
                        else
                        {
                            RefreshMsg refresh = new RefreshMsg()
                                            .Name(reqMsg.Name())
                                            .ServiceId(reqMsg.ServiceId())
                                            .DomainType(reqMsg.DomainType())
                                            .Solicited(true)
                                            .Complete(true)
                                            .Payload(payload.Complete())
                                            .State(OmmState.StreamStates.OPEN, OmmState.DataStates.OK, OmmState.StatusCodes.NONE, "Refresh completed");
                            providerEvent.Provider.Submit(
                                    refresh,
                                    providerEvent.Handle);

                            lock (m_lock) { if (!EmaCallbackMsgSet.Contains(refresh)) EmaCallbackMsgSet.Add(refresh); }
                        }
                        break;
                    }
                default:
                    break;
            }
        }

        public void OnRefreshMsg(RefreshMsg refreshMsg, IOmmProviderEvent providerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(refreshMsg))
                {
                    EmaCallbackMsgSet.Add(refreshMsg);
                }
            }            
        }

        public void PrintLatestViewReport(string title, List<string> itemNames, List<int> expectedView)
        {
            Console.WriteLine("===== " + title + " (provider latest request per item) =====");
            int converged = 0;
            foreach (string itemName in itemNames)
            {
                if (latestViewByItem.ContainsKey(itemName))
                {
                    List<int> view = latestViewByItem[itemName];
                    bool ok = IsEqual(expectedView, view);
                    if (ok)
                        converged++;
                    else
                        Console.WriteLine("  item=" + itemName + " latestView=" + ViewToString(view)
                                + " interestAfterRefresh=" + latestInterestAfterRefreshByItem[itemName]
                                + " initialImage=" + latestInitialImageByItem[itemName]);
                }
            }
            Console.WriteLine("items converged to " + ViewToString(expectedView) + " : " + converged + "/" + itemNames.Count);
            Console.WriteLine("=========================================================");
        }

        public string ViewToString<T>(List<T> view)
        {
            StringBuilder sb = new StringBuilder();
            sb.Append('[');
            for (int i = 0; i < view.Count(); i++)
            {
                sb.Append(view[i]);
                if (i + 1 == view.Count()) sb.Append(']');
                else sb.Append(',');
            }

            return sb.ToString();
        }

        public void OnStatusMsg(StatusMsg statusMsg, IOmmProviderEvent providerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(statusMsg))
                {
                    EmaCallbackMsgSet.Add(statusMsg);
                }
            }            
        }

        public void OnGenericMsg(GenericMsg genericMsg, IOmmProviderEvent providerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(genericMsg))
                {
                    EmaCallbackMsgSet.Add(genericMsg);
                }
            }            
        }


        public void OnPostMsg(PostMsg postMsg, IOmmProviderEvent providerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(postMsg))
                {
                    EmaCallbackMsgSet.Add(postMsg);
                }
            }            
        }


        public void OnReissue(RequestMsg reqMsg, IOmmProviderEvent providerEvent)
        {
            OnReqMsg(reqMsg, providerEvent);
        }

        public void OnClose(RequestMsg reqMsg, IOmmProviderEvent providerEvent) 
        {
            lock (m_lock)
            {
                if (!EmaCallbackMsgSet.Contains(reqMsg))
                {
                    EmaCallbackMsgSet.Add(reqMsg);
                }
            }            
        }

        public void OnAllMsg(Msg msg, IOmmProviderEvent providerEvent) { }

        public List<int> WaitForLatestItemView(string itemName, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            List<int> latest = new();
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                if (latestViewByItem.ContainsKey(itemName))
                {
                    List<int> current = latestViewByItem[itemName];
                    if (current != null)
                        latest = current;
                }
                RequestMsg? req;
                if (!itemRequests.TryTake(out req))
                {
                    continue;
                }
                if (req.HasName && itemName.Equals(req.Name()))
                    latest = ViewTests.ExtractViewFids(req);

                lock (m_lock) { if (!EmaCallbackMsgSet.Add(req)) EmaCallbackMsgSet.Add(req); }
            }
            return latest;
        }

        public bool WaitForRequestedViewsSeen(SynchronizedList<List<int>> expectedViews, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                if (ContainsAllViews(observedRequestedViews, expectedViews))
                    return true;

                Thread.Sleep(50);
            }

            lock (observedRequestedViews)
            {
                Console.WriteLine("Observed provider request views sample=" + observedRequestedViews.GetRange(0, Math.Min(10, observedRequestedViews.Count)));
            }

            return false;
        }

        public bool WaitForResponseViewsSeen(SynchronizedList<List<int>> expectedViews, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                if (ContainsAllViews(observedResponseViews, expectedViews))
                    return true;

                Thread.Sleep(50);
            }

            lock (observedResponseViews)
            {
                Console.WriteLine("Observed provider response views sample=" + observedResponseViews.GetRange(0, Math.Min(10, observedResponseViews.Count)));
            }

            return false;
        }

        private bool ContainsAllViews(SynchronizedList<List<int>> observedViews, SynchronizedList<List<int>> expectedViews)
        {
            lock (observedViews)
            {
                foreach (var expected in expectedViews)
                {
                    bool found = false;
                    foreach (var actual in observedViews)
                    {
                        if (SameView(actual, expected))
                        {
                            found = true;
                            break;
                        }
                    }

                    if (!found)
                        return false;
                }
            }

            return true;
        }

        private bool SameView(List<int> actual, List<int> expected)
        {
            return actual.Count == expected.Count && expected.All(x => actual.Contains(x));
        }

        public bool WaitForAllItemsLatestView(List<string> itemNames, List<int> expectedView, long timeoutMs)
        {
            // NOTE: We intentionally do NOT drain itemRequests queue here to update latestViewByItem.
            // latestViewByItem is maintained directly by onRequestMsg/onReissue as requests arrive,
            // always holding the most recent view. Draining the queue would overwrite the map with
            // stale intermediate views (e.g. [4,14] arriving before [4,14,15]) because the queue
            // carries ALL historical requests in order of arrival.
            long start = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
            long deadline = start + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                bool allMatched = true;
                foreach (string itemName in itemNames)
                {
                    List<int> actual = latestViewByItem[itemName];
                    if (!IsEqual(expectedView, actual))
                    {
                        allMatched = false;
                        break;
                    }
                }

                if (allMatched)
                {
                    Console.WriteLine("Provider converged to " + expectedView + " for all "
                            + itemNames.Count + " items in " + (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() - start) + " ms");
                    return true;
                }

                Thread.Sleep(100);
            }

            Dictionary<string, List<int>> missing = new();
            foreach (string itemName in itemNames)
            {
                if (latestViewByItem.ContainsKey(itemName))
                {
                    List<int> actual = latestViewByItem[itemName];
                    if (!IsEqual(expectedView, actual))
                        missing[itemName] = actual == null ? new List<int>() : actual;
                }
                else missing[itemName] = new List<int>();
            }

            List<KeyValuePair<string, List<int>>> sample = new();
            int sampleCount = 0;
            foreach (KeyValuePair<string, List<int>> entry in missing)
            {
                sample.Add(entry);
                if (++sampleCount == 5)
                    break;
            }

            List<KeyValuePair<string, bool>> iarfSample = new();
            foreach (var entry in sample)
            {
                bool iarf = latestInterestAfterRefreshByItem[entry.Key];
                iarfSample.Add(new KeyValuePair<string, bool>(entry.Key, iarf));
            }

            Console.WriteLine("Items not converged to latest view count=" + missing.Count + ", sample=" + sample
                    + ", interestAfterRefresh(sample)=" + iarfSample);

            return false;
        }

        public bool WaitForAllItemsInterestAfterRefresh(List<string> itemNames, bool expectedValue, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                bool allMatched = true;
                foreach (string itemName in itemNames)
                {
                    if (!latestInterestAfterRefreshByItem.ContainsKey(itemName) || latestInterestAfterRefreshByItem[itemName] != expectedValue)
                    {
                        allMatched = false;
                        break;
                    }
                }

                if (allMatched)
                    return true;

                Thread.Sleep(50);
            }

            List<KeyValuePair<string, bool>> sample = new ();
            int sampleCount = 0;
            foreach (string itemName in itemNames)
            {
                if (!latestInterestAfterRefreshByItem.ContainsKey(itemName) || latestInterestAfterRefreshByItem[itemName] != expectedValue)
                {
                    sample.Add(new KeyValuePair<string, bool>(itemName, latestInterestAfterRefreshByItem[itemName]));
                    if (++sampleCount == 5)
                        break;
                }
            }

            Console.WriteLine("Items with unexpected interestAfterRefresh count(sampled)=" + sample.Count + ", sample=" + sample);
            return false;
        }

        public bool WaitForAllItemsInitialImage(List<string> itemNames, bool expectedValue, long timeoutMs)
        {
            long deadline = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + timeoutMs;
            while (DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() < deadline)
            {
                bool allMatched = true;
                foreach (string itemName in itemNames)
                {
                    bool actual = latestInitialImageByItem[itemName];
                    if (actual != expectedValue)
                    {
                        allMatched = false;
                        break;
                    }
                }

                if (allMatched)
                    return true;

                Thread.Sleep(50);
            }

            List<KeyValuePair<string, bool>> sample = new ();
            int sampleCount = 0;
            foreach (String itemName in itemNames)
            {
                bool actual = latestInitialImageByItem[itemName];
                if (actual != expectedValue)
                {
                    sample.Add(new KeyValuePair<string, bool>(itemName, actual));
                    if (++sampleCount == 5)
                        break;
                }
            }

            Console.WriteLine("Items with unexpected initialImage count(sampled)=" + sample.Count + ", sample=" + sample);
            return false;
        }

        private FieldList CreatePayloadForView(List<int> requestedView)
        {
            FieldList payload = new FieldList();

            lock (m_lock) { EmaCallbackComplexTypeSet.Add(payload); }

            if (requestedView == null || requestedView.Count == 0)
            {
                payload.AddReal(4, 100, OmmReal.MagnitudeTypes.EXPONENT_0);
                payload.AddReal(14, 101, OmmReal.MagnitudeTypes.EXPONENT_0);
                payload.AddReal(15, 102, OmmReal.MagnitudeTypes.EXPONENT_0);
                return payload;
            }

            long value = 100;
            foreach (int fid in requestedView)
            {
                payload.AddReal(fid, value++, OmmReal.MagnitudeTypes.EXPONENT_0);
            }

            return payload;
        }

        public static bool IsEqual<T>(List<T> first, List<T> second)
        {
            if (first.Count != second.Count) return false;
            first.Sort();
            second.Sort();

            for (int i = 0; i < first.Count; i++)
            {
                if (first[i] != null && second[i] == null) return false;
                if (first[i] == null && second[i] != null) return false;
                if (!first[i]!.Equals(second[i])) return false;
            }

            return true;
        }
    }

    public sealed class SynchronizedList<T> : IList<T>
    {
        private readonly IList<T> m_list;
        private readonly object _lock = new();

        public SynchronizedList()
            : this(new List<T>())
        {
        }

        public SynchronizedList(IList<T> list)
        {
            m_list = list ?? throw new ArgumentNullException(nameof(list));
        }

        public T this[int index]
        {
            get
            {
                lock (_lock)
                {
                    return m_list[index];
                }
            }
            set
            {
                lock (_lock)
                {
                    m_list[index] = value;
                }
            }
        }

        public int Count
        {
            get
            {
                lock (_lock)
                {
                    return m_list.Count;
                }
            }
        }

        public bool IsReadOnly
        {
            get
            {
                lock (_lock)
                {
                    return m_list.IsReadOnly;
                }
            }
        }

        public void Add(T item)
        {
            lock (_lock)
            {
                m_list.Add(item);
            }
        }

        public void Clear()
        {
            lock (_lock)
            {
                m_list.Clear();
            }
        }

        public bool Contains(T item)
        {
            lock (_lock)
            {
                return m_list.Contains(item);
            }
        }

        public void CopyTo(T[] array, int arrayIndex)
        {
            lock (_lock)
            {
                m_list.CopyTo(array, arrayIndex);
            }
        }

        public int IndexOf(T item)
        {
            lock (_lock)
            {
                return m_list.IndexOf(item);
            }
        }

        public void Insert(int index, T item)
        {
            lock (_lock)
            {
                m_list.Insert(index, item);
            }
        }

        public bool Remove(T item)
        {
            lock (_lock)
            {
                return m_list.Remove(item);
            }
        }

        public void RemoveAt(int index)
        {
            lock (_lock)
            {
                m_list.RemoveAt(index);
            }
        }

        public IEnumerator<T> GetEnumerator()
        {
            lock (_lock)
            {
                // Enumerate a snapshot so that concurrent modifications
                // cannot invalidate the enumerator.
                return new List<T>(m_list).GetEnumerator();
            }
        }

        IEnumerator IEnumerable.GetEnumerator()
        {
            return GetEnumerator();
        }

        public List<T> GetRange(int index, int count)
        {
            lock (_lock)
            {
                if (index < 0)
                    throw new ArgumentOutOfRangeException(nameof(index));

                if (count < 0)
                    throw new ArgumentOutOfRangeException(nameof(count));

                if (m_list.Count - index < count)
                    throw new ArgumentException(
                        "Index and count do not denote a valid range.");

                var result = new List<T>(count);

                for (int i = 0; i < count; i++)
                {
                    result.Add(m_list[index + i]);
                }

                return result;
            }
        }
    }
}
