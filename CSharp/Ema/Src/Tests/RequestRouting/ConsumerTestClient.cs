/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2025-2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

using LSEG.Ema.Rdm;
using LSEG.Eta.Codec;
using LSEG.Eta.Common;
using LSEG.Eta.Tests.Common.Utils;
using System;
using System.Collections.Generic;
using System.Threading.Tasks;

namespace LSEG.Ema.Access.Tests.RequestRouting
{
    internal class ConsumerTestClient : IOmmConsumerClient, IDisposable
    {
        private readonly WaitableMessageQueue<Msg> m_MessageQueue = new();

        private readonly Queue<ChannelInformation> m_ChannelInfoQueue = new();

        private readonly Queue<List<ChannelInformation>> m_SessionChannelInfoQueue = new();
        private MonitorWriteLocker AccessLock { get; set; } = new MonitorWriteLocker(new object());

        private ConsumerTestOptions m_ConsumerTestOptoins;

        private readonly HashSet<long> m_Handles = new();

        private long m_PostId = 0;

        private OmmConsumer? m_Consumer;

        readonly ITestOutputHelper m_Output;

        /* Keep a list of messages to mark for clear at the end of each test case. */
        private HashSet<Msg> EmaCallbackMsgSet = new();

        private bool _isDisposed = false;

        internal Dictionary<string, long> NameHandleMap = new();

        public ConsumerTestClient(ITestOutputHelper output)
        {
            m_ConsumerTestOptoins = new ConsumerTestOptions();
            m_Output = output;
        }

        public ConsumerTestClient(ITestOutputHelper output, ConsumerTestOptions consumerTestOptoins)
        {
            m_ConsumerTestOptoins = consumerTestOptoins;
            m_Output = output;
        }

        public void Consumer(OmmConsumer consumer)
        {
            m_Consumer = consumer;
        }

        public int QueueSize()
        {
            AccessLock.Enter();
            try
            {
                return m_MessageQueue.Count;
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public Msg PopMessage()
        {
            AccessLock.Enter();
            try
            {
                return m_MessageQueue.Dequeue();
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public T WaitForMessage<T>(TimeSpan timeout)
            where T : Msg
            => m_MessageQueue.WaitForMessage<T>(timeout);

        public T WaitForMessage<T>()
            where T : Msg
            => m_MessageQueue.WaitForMessage<T>();

        public void WaitForNonEmptiness(TimeSpan timeout)
            => WaitForNonEmptinessAsync(timeout).GetAwaiter().GetResult();

        public void WaitForNonEmptiness()
            => WaitForNonEmptinessAsync().GetAwaiter().GetResult();

        public Task WaitForNonEmptinessAsync(TimeSpan timeout)
            => m_MessageQueue.WaitForNonEmptinessAsync(timeout);

        public Task WaitForNonEmptinessAsync()
            => m_MessageQueue.WaitForNonEmptinessAsync();

        public int ChannelInfoSize()
        {
            AccessLock.Enter();
            try
            {
                return m_ChannelInfoQueue.Count;
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public ChannelInformation PopChannelInfo()
        {
            AccessLock.Enter();
            try
            {
                return m_ChannelInfoQueue.Dequeue();
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public int SessionChannelInfoSize()
        {
            AccessLock.Enter();
            try
            {
                return m_SessionChannelInfoQueue.Count;
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public List<ChannelInformation> PopSessionChannelInfo()
        {
            AccessLock.Enter();
            try
            {
                return m_SessionChannelInfoQueue.Dequeue();
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        private void AddChannelAndSessionInfo(IOmmConsumerEvent consumerEvent)
        {
            if (m_ConsumerTestOptoins.GetChannelInformation)
            {
                ChannelInformation eventChannelInfo = consumerEvent.ChannelInformation();
                ChannelInformation channelInfo = new()
                {
                    ChannelState = eventChannelInfo.ChannelState,
                    ConnectionType = eventChannelInfo.ConnectionType,
                    ProtocolType = eventChannelInfo.ProtocolType,
                    PingTimeout = eventChannelInfo.PingTimeout,
                    MajorVersion = eventChannelInfo.MajorVersion,
                    MinorVersion = eventChannelInfo.MinorVersion,
                    IpAddress = eventChannelInfo.IpAddress,
                    Hostname = eventChannelInfo.Hostname,
                    ComponentInfo = eventChannelInfo.ComponentInfo,
                    Port = eventChannelInfo.Port,
                    MaxFragmentSize = eventChannelInfo.MaxFragmentSize,
                    MaxOutputBuffers = eventChannelInfo.MaxOutputBuffers,
                    GuaranteedOutputBuffers = eventChannelInfo.GuaranteedOutputBuffers,
                    NumInputBuffers = eventChannelInfo.NumInputBuffers,
                    SysSendBufSize = eventChannelInfo.SysSendBufSize,
                    SysRecvBufSize = eventChannelInfo.SysRecvBufSize,
                    CompressionType = eventChannelInfo.CompressionType,
                    CompressionThreshold = eventChannelInfo.CompressionThreshold,
                    EncryptedConnectionType = eventChannelInfo.EncryptedConnectionType,
                    EncryptionProtocol = eventChannelInfo.EncryptionProtocol,
                    ChannelName = eventChannelInfo.ChannelName,
                    SessionChannelName = eventChannelInfo.SessionChannelName,
                    PreferredHostInfo = eventChannelInfo.PreferredHostInfo
                };

                m_ChannelInfoQueue.Enqueue(channelInfo);

                m_Output.WriteLine(consumerEvent.ChannelInformation().ToString());
            }

            if (m_ConsumerTestOptoins.GetSessionChannelInfo)
            {
                List<ChannelInformation> sessionInfo = new ();

                consumerEvent.SessionChannelInfo(sessionInfo);

                m_SessionChannelInfoQueue.Enqueue(sessionInfo);
            }
        }

        public void UnregisterAllHandles()
        {
            foreach(var handle in m_Handles)
            {
                m_Consumer?.Unregister(handle);
            }

            m_Handles.Clear();
        }

        public void OnRefreshMsg(RefreshMsg refreshMsg, IOmmConsumerEvent consumerEvent) 
        {
            AccessLock.Enter();

            using var _ = EtaGlobalPoolTestUtil.CreateClearableSection();

            if (!EmaCallbackMsgSet.Contains(refreshMsg))
            {
                EmaCallbackMsgSet.Add(refreshMsg);
            }

            try
            {
                m_Handles.Add(consumerEvent.Handle);
                if (refreshMsg.HasName) 
                { 
                    if (NameHandleMap.ContainsKey(refreshMsg.Name())) NameHandleMap.Remove(refreshMsg.Name());
                    NameHandleMap.Add(refreshMsg.Name(), consumerEvent.Handle); 
                }

                RefreshMsg cloneMsg = new(refreshMsg);

                if (!EmaCallbackMsgSet.Contains(cloneMsg))
                {
                    EmaCallbackMsgSet.Add(cloneMsg);
                }

                m_Output.WriteLine($"\n>>>>>>>>>>>>>> Consumer received refresh message in domain {cloneMsg.DomainType()}");
                if (cloneMsg.HasServiceName)
                    m_Output.WriteLine($", serviceName: {cloneMsg.ServiceName()}");

                if (refreshMsg.DomainType() == EmaRdm.MMT_DICTIONARY)
                {
                    if (m_ConsumerTestOptoins.DumpDictionaryRefreshMsg)
                        m_Output.WriteLine(cloneMsg.ToString());
                }
                else
                {
                    if (m_ConsumerTestOptoins.SubmitPostOnLoginRefresh)
                    {
                        if (refreshMsg.DomainType() == EmaRdm.MMT_LOGIN &&
                                refreshMsg.State().StreamState == OmmState.StreamStates.OPEN &&
                                refreshMsg.State().DataState == OmmState.DataStates.OK)
                        {
                            /* Submit a PostMsg to the login stream */
                            PostMsg postMsg = new ();
                            UpdateMsg nestedUpdateMsg = new ();
                            FieldList nestedFieldList = new ();

                            nestedFieldList.AddReal(22, 34, OmmReal.MagnitudeTypes.EXPONENT_POS_1);
                            nestedFieldList.AddReal(25, 35, OmmReal.MagnitudeTypes.EXPONENT_POS_1);
                            nestedFieldList.AddTime(18, 11, 29, 30);
                            nestedFieldList.AddEnumValue(37, 3);
                            nestedFieldList.MarkForClear().Complete();

                            nestedUpdateMsg.Payload(nestedFieldList);

                            m_Consumer?.Submit(postMsg.PostId(++m_PostId).ServiceName("DIRECT_FEED")
                                                                        .Name("IBM.N").SolicitAck(false).Complete(true)
                                                                        .Payload(nestedUpdateMsg.MarkForClear()).MarkForClear(), consumerEvent.Handle);
                        }
                    }

                    m_Output.WriteLine(cloneMsg.ToString());
                }

                m_MessageQueue.Enqueue(cloneMsg);

                AddChannelAndSessionInfo(consumerEvent);
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public void OnUpdateMsg(UpdateMsg updateMsg, IOmmConsumerEvent consumerEvent)
        {
            AccessLock.Enter();

            if (!EmaCallbackMsgSet.Contains(updateMsg))
            {
                EmaCallbackMsgSet.Add(updateMsg);
            }

            try
            {
                UpdateMsg cloneMsg = new(updateMsg);

                if (!EmaCallbackMsgSet.Contains(cloneMsg))
                {
                    EmaCallbackMsgSet.Add(cloneMsg);
                }

                m_Output.WriteLine(cloneMsg.ToString());

                m_MessageQueue.Enqueue(cloneMsg);

                AddChannelAndSessionInfo(consumerEvent);
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public void OnStatusMsg(StatusMsg statusMsg, IOmmConsumerEvent consumerEvent) 
        {
            AccessLock.Enter();

            if(!EmaCallbackMsgSet.Contains(statusMsg))
            {
                EmaCallbackMsgSet.Add(statusMsg);
            }

            try
            {
                StatusMsg cloneMsg = new(statusMsg);

                if (!EmaCallbackMsgSet.Contains(cloneMsg))
                {
                    EmaCallbackMsgSet.Add(cloneMsg);
                }

                m_Output.WriteLine(cloneMsg.ToString());

                m_MessageQueue.Enqueue(cloneMsg);

                AddChannelAndSessionInfo(consumerEvent);
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public void OnAckMsg(AckMsg ackMsg, IOmmConsumerEvent consumerEvent) 
        {
            AccessLock.Enter();

            if (!EmaCallbackMsgSet.Contains(ackMsg))
            {
                EmaCallbackMsgSet.Add(ackMsg);
            }

            try
            {
                AckMsg cloneMsg = new(ackMsg);

                if (!EmaCallbackMsgSet.Contains(cloneMsg))
                {
                    EmaCallbackMsgSet.Add(cloneMsg);
                }

                m_Output.WriteLine(cloneMsg.ToString());

                m_MessageQueue.Enqueue(cloneMsg);

                AddChannelAndSessionInfo(consumerEvent);
            }
            finally
            {
                AccessLock.Exit();
            }
        }

        public void OnGenericMsg(GenericMsg genericMsg, IOmmConsumerEvent consumerEvent)
        {
            AccessLock.Enter();

            if (!EmaCallbackMsgSet.Contains(genericMsg))
            {
                EmaCallbackMsgSet.Add(genericMsg);
            }

            try
            {
                GenericMsg cloneMsg = new(genericMsg);

                if (!EmaCallbackMsgSet.Contains(cloneMsg))
                {
                    EmaCallbackMsgSet.Add(cloneMsg);
                }

                m_Output.WriteLine(cloneMsg.ToString());

                m_MessageQueue.Enqueue(cloneMsg);

                AddChannelAndSessionInfo(consumerEvent);
            }
            finally
            {
                AccessLock.Exit();
            }
        }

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

            while (m_MessageQueue.Count > 0)
            {
                Msg msg = m_MessageQueue.Dequeue();
                msg.MarkForClear();
            }

            _isDisposed = true;
        }
    }
}
