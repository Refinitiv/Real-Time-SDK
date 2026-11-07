/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2023-2025 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

using LSEG.Eta.Codec;
using LSEG.Eta.Common;
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using Buffer = LSEG.Eta.Codec.Buffer;

namespace LSEG.Ema.Access
{
    internal sealed class EtaObjectGlobalPool
    {
        private static EtaObjectGlobalPool m_instance = new EtaObjectGlobalPool();

        public const int INITIAL_POOL_SIZE = 100;
        public const int MIN_BYTEBUFFER_SIZE = 8;

        internal ConcurrentBag<EncodeIterator> m_etaEncodeIteratorPool;
        internal ConcurrentBag<Buffer> m_etaBufferPool;
        internal ConcurrentDictionary<int, ConcurrentBag<ByteBuffer>> m_etaByteBufferBySizePool;  
        internal ObjectPoolingTracker m_objectPoolTracker;

        private EtaObjectGlobalPool()
        {
            m_etaEncodeIteratorPool = new ConcurrentBag<EncodeIterator>();
            m_etaBufferPool = new ConcurrentBag<Buffer>();
            m_etaByteBufferBySizePool = new ConcurrentDictionary<int, ConcurrentBag<ByteBuffer>>();
            m_objectPoolTracker = new();

            InitEtaObjectPool(m_etaEncodeIteratorPool, INITIAL_POOL_SIZE);
            InitEtaObjectPool(m_etaBufferPool, INITIAL_POOL_SIZE);
            InitByteBufferPool(INITIAL_POOL_SIZE);
        }

        public static EtaObjectGlobalPool Instance { get => m_instance; }

        /// <summary>
        /// Resets the global pool to a new instance. This is useful for unit tests that need to ensure a clean state between tests.
        /// This method must be used in unit tests only.
        /// </summary>
        internal static void Reset()
        {
            m_instance.Free();
            m_instance = new EtaObjectGlobalPool();
        }

        #region Methods for getting objects

        public EncodeIterator GetEncodeIterator()
        {
            EncodeIterator? result;
            if (!m_etaEncodeIteratorPool.TryTake(out result))
            {
                result = new EncodeIterator();
            }
            m_objectPoolTracker.OnGetFromPool(result);
            return result;
        }

        public Buffer GetBuffer()
        {
            Buffer? result;
            if (!m_etaBufferPool.TryTake(out result))
            {
                result = new Buffer();
            }
            m_objectPoolTracker.OnGetFromPool(result);
            return result;
        }

        public ByteBuffer GetByteBuffer2(int powOfTwoSize)
        {
            ByteBuffer? result;
            if (m_etaByteBufferBySizePool.ContainsKey(powOfTwoSize))
            {
                if (!m_etaByteBufferBySizePool[powOfTwoSize].TryTake(out result))
                {
                    result = new ByteBuffer(powOfTwoSize);
                    GC.SuppressFinalize(result);
                }               
            }
            else
            {
                var bag = new ConcurrentBag<ByteBuffer>();
                if (m_etaByteBufferBySizePool.TryAdd(powOfTwoSize, bag)) // if false, bag for this size already added by another thread
                {
                    InitByteBufferBag(bag, INITIAL_POOL_SIZE, powOfTwoSize);
                }
                if (!m_etaByteBufferBySizePool[powOfTwoSize].TryTake(out result))
                {
                    result = new ByteBuffer(powOfTwoSize);
                    GC.SuppressFinalize(result);
                }
            }
            m_objectPoolTracker.OnGetFromPool(result);
            return result;
        }

        public ByteBuffer GetByteBuffer(int minSize)
        {
            int val = (int)Math.Log2(minSize) + 1;
            return GetByteBuffer2((int)Math.Pow(2, val));
        }

        #endregion

        #region Methods for returning objects

        public void ReturnEncodeIterator(EncodeIterator? encodeIterator)
        {
            if (encodeIterator != null)
            {
                var buffer = encodeIterator.Buffer();
                if (m_etaEncodeIteratorPool.Count() < INITIAL_POOL_SIZE)
                {
                    encodeIterator.Clear();
                    m_etaEncodeIteratorPool.Add(encodeIterator);
                    m_objectPoolTracker.OnReturnToPool(encodeIterator);
                }
                ReturnBuffer(buffer);
            }
        }

        public void ReturnBuffer(Buffer buffer)
        {
            if (m_etaBufferPool.Count() < INITIAL_POOL_SIZE)
            {
                buffer.Clear();
                m_etaBufferPool.Add(buffer);
                m_objectPoolTracker.OnReturnToPool(buffer);
            }
        }

        public void ReturnByteBuffer(ByteBuffer? byteBuffer)
        {
            if (byteBuffer != null && byteBuffer.Contents != null && m_etaByteBufferBySizePool.ContainsKey(byteBuffer.Contents.Length))
            {
                if (m_etaByteBufferBySizePool[byteBuffer.Contents.Length].Count() < INITIAL_POOL_SIZE)
                {
                    byteBuffer.Clear();
                    m_etaByteBufferBySizePool[byteBuffer.Contents.Length].Add(byteBuffer);
                    m_objectPoolTracker.OnReturnToPool(byteBuffer);
                }
                else
                {
                    byteBuffer.Dispose();
                }
            }
        }

        #endregion

        private void InitEtaObjectPool<T>(ConcurrentBag<T> pool, int poolSize) where T : new()
        {
            for (int i = 0; i < poolSize; i++)
            {
                var val = new T();
                pool.Add(val);
            }
        }

        private void InitByteBufferPool(int byteBufferBagSize)
        {
            for (int i = 1; i < 4096; i *= 2)
            {
                var bag = new ConcurrentBag<ByteBuffer>();
                int currentSize = MIN_BYTEBUFFER_SIZE * i;
                InitByteBufferBag(bag, byteBufferBagSize, currentSize);
                m_etaByteBufferBySizePool!.TryAdd(currentSize, bag);
            }
        }

        private void InitByteBufferBag(ConcurrentBag<ByteBuffer> bag, int byteBufferBagSize, int byteBufferSize)
        {
            for (int j = 0; j < byteBufferBagSize; j++)
            {
                ByteBuffer byteBuffer = new (byteBufferSize);
                GC.SuppressFinalize(byteBuffer);
                bag.Add(byteBuffer);
            }
        }

        internal void Free()
        {
            foreach (var poolSize in m_etaByteBufferBySizePool)
                foreach (var buf in poolSize.Value)
                {
                    buf.Dispose();
                }
        }

        ~EtaObjectGlobalPool()
        {
            Free();
        }

        public class ObjectPoolingTracker
        {
            private readonly ConditionalWeakTable<object, ObjectInfo> m_Info = new();

            public bool Enabled { get; set; } = false;

            public void OnGetFromPool(object obj)
            {
                if (!Enabled) return;
                lock (m_Info)
                {
                    var info = m_Info.GetOrCreateValue(obj);
                    info.ObjectType = obj.GetType();
                    info.InPool = false;
                    info.RequestedFrom = Environment.StackTrace;
                }
            }

            public void OnReturnToPool(object obj)
            {
                if (!Enabled) return;
                lock (m_Info)
                {
                    var info = m_Info.GetOrCreateValue(obj);
                    info.ObjectType = obj.GetType();
                    info.InPool = true;
                    info.RequestedFrom = "";
                }
            }

            public IReadOnlyList<ObjectInfo> GetNonReturnedObjectInfos()
            {
                lock (m_Info)
                {
                    return m_Info.Where(_ => !_.Value.InPool).Select(_ => _.Value).ToList();
                }
            }

            public class ObjectInfo
            {
                public bool InPool { get; set; }

                public string? RequestedFrom { get; set; }

                public Type? ObjectType { get; set; }
            }
        }
    }
}
