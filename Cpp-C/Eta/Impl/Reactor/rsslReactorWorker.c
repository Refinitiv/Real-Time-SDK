/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2015-2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "rtr/rsslReactorImpl.h"
#include "rtr/rsslReactorEventsImpl.h"
#include <stddef.h>
#include <xmlDump.h>

#include <assert.h>
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

static RsslRet _UnregisterTokenSessionList(RsslReactorChannelImpl *pReactorChannel, RsslReactorImpl *pReactorImpl);

/* Default notification timeout in milliseconds if the worker thread is not waiting on a new ping, reconnection, or connection timeout event. */
static const int defaultSelectTimeoutMs = 5000;

/* A factor for how long the worker thread should wait to send a ping() with regard to each channel's ping timeout. 
 * (this should be significantly less than 1 so we don't risk pinging too late, yet large enough
 * that we don't do too much unnecessary pinging) */
static const float pingIntervalFactor = 1.0f/3.0f;

/* Handles a newly connected channel and starts initializing it */
static RsslRet _reactorWorkerProcessNewChannel(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel);

/* Cleans up the worker thread */
static void _reactorWorkerHandleShutdownRequest(RsslReactorImpl *pReactorImpl, RsslErrorInfo *pErrorInfo);

/* Signals back to reactor that it has stopped flushing for the given channel */
static RsslRet _reactorWorkerSendFlushComplete(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel);

/* Handle failure in worker thread on a given channel. Reports failure to read thread. */
RsslRet _reactorWorkerHandleChannelFailure(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel, RsslErrorInfo *pError);

/* Handles a successfully initialized channel */
RsslRet _reactorWorkerProcessChannelUp(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel);

/* Recalculate the "ping interval." It is the maximum time the worker wait for notification, since it must check for pings
 * it may need to send. */
static void _reactorWorkerCalculateNextTimeout(RsslReactorImpl *pReactorImpl, RsslUInt32 newPingTimeoutSeconds);

static void _reactorWorkerMoveChannel(RsslQueue *pNewList, RsslReactorChannelImpl *pReactorChannel);

/* Shutdown the worker due to some error. Sends a request to the reactor and waits for response, then shuts down. */
void _reactorWorkerShutdown(RsslReactorImpl *pReactorImpl, RsslErrorInfo *pErrorInfo);

/* Shuts down in response to a request from the reactor */
void _reactorWorkerHandleShutdownRequest(RsslReactorImpl *pReactorImpl, RsslErrorInfo *pErrorInfo);

/* Cleans up any memory of copied RDMMsgs. */
static void _reactorWorkerFreeChannelRDMMsgs(RsslReactorChannelImpl *pReactorChannel);

/* Setup and start the worker thread (Should be called from rsslCreateReactor) */
RsslRet _reactorWorkerStart(RsslReactorImpl *pReactorImpl, RsslCreateReactorOptions *pReactorOptions, rtr_atomic_val reactorIndex, RsslErrorInfo *pError);

static RsslRet _reactorWorkerRegisterEventForRestClient(RsslReactorWorker* pReactorWorker, RsslReactorImpl *pReactorImpl);

static RsslRestRequestArgs* _reactorWorkerCreateRequestArgsForRefreshToken(RsslReactorTokenSessionImpl *pReactorTokenSession, 
	RsslReactorImpl *pRsslReactor, RsslErrorInfo* pError);

static void rsslRestServiceDiscoveryResponseCallback(RsslRestResponse* restresponse, RsslRestResponseEvent* event);

static void rsslRestErrorCallback(RsslError* rsslError, RsslRestResponseEvent* event);

static void notifySensitiveInfoReq(RsslReactorTokenSessionImpl* pTokenSession, RsslReactorWorker* pReactorWorker);

static void notifyLoginRenewalReq(RsslReactorChannelImpl* pChannelImpl, RsslReactorLoginRequestMsgCredential* pRequestCredentals, RsslReactorWorker* pReactorWorker);

static void rsslRestAuthTokenResponseWithoutSessionCallbackV1(RsslRestResponse* restresponse, RsslRestResponseEvent* event);
static void rsslRestAuthTokenResponseWithoutSessionCallbackV2(RsslRestResponse* restresponse, RsslRestResponseEvent* event);

static void rsslRestAuthTokenErrorCallback(RsslError* rsslError, RsslRestResponseEvent* event);

static void rsslRestErrorWithoutSessionCallback(RsslError* rsslError, RsslRestResponseEvent* event);

static void _reactorWorkerFreeRsslReactorOAuthCredentialRenewal(RsslReactorOAuthCredentialRenewalImpl *pReactorOAuthCredentialRenewalImpl);

static void rsslRestAuthTokenResponseCallback(RsslRestResponse* restresponse, RsslRestResponseEvent* event);

static RsslRet restResponseErrDump(RsslReactorImpl* pReactorImpl, RsslError* pErrorOutput);

/* Build the ReactorWorker's thread name by format <processName>-RWT.<numeric> */
static RsslRet _reactorWorkerBuildName(RsslReactorWorker* pReactorWorker, rtr_atomic_val reactorIndex, RsslErrorInfo* pError);

/* This is used by the rsslReactorQueryServiceDiscovery() method for the non-blocking mode for both V1 and V2 */
static void rsslRestAuthTokenResponseCallbackForExplicitSD(RsslRestResponse* restresponse, RsslRestResponseEvent* event);

static void rsslRestErrorCallbackForExplicitSD(RsslError* rsslError, RsslRestResponseEvent* event);

static void rsslRestServiceDiscoveryResponseCallbackForExplicitSD(RsslRestResponse* restresponse, RsslRestResponseEvent* event);

static RsslRet rsslAddTokenSessionFromExplicitSD(RsslReactorImpl* pReactorImpl, RsslReactorExplicitServiceDiscoveryInfo* pExplicitServiceDiscoveryInfo, 
	RsslErrorInfo* pError);

/* Preferred host. Handles ChannelUp. Calculate the new time to switch over to the preferred host if necessary. */
static RsslRet _reactorWorkerPreferredHostProcessComplete(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel);

/* Preferred host. Reset implementation state. */
static RsslRet _reactorWorkerPreferredHostResetState(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel);

static RsslRet _reactorWorkerPreferredHostHandleChannelFailure(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel);

/* Preferred host. Apply new PreferredHost options. */
static void _reactorWorkerPreferredHostApplyNewOpts(RsslReactorChannelImpl* pReactorChannel, RsslPreferredHostOptions* pNewPreferredHostOpts);

static RsslRet _reactorWorkerProcessReconnect(RsslReactorChannelImpl* pReactorChannel, RsslReactorImpl* pReactorImpl);

RsslRet _reactorWorkerReconnectAfterCredentialUpdate(RsslReactorChannelImpl* pReactorChannel, RsslReactorImpl* pReactorImpl, RsslReactorConnectInfoImpl* pReactorConnectInfoImpl, RsslBool submitOriginalCredential);

RsslRet _reactorWorkerStart(RsslReactorImpl *pReactorImpl, RsslCreateReactorOptions *pReactorOptions, rtr_atomic_val reactorIndex, RsslErrorInfo *pError)
{
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	int eventQueueFd;
	int i;
	int initErrorPoolSize = (int)(RSSL_REACTOR_WORKER_ERROR_INFO_MAX_POOL_SIZE * 0.5);

	if (_reactorWorkerBuildName(pReactorWorker, reactorIndex, pError) != RSSL_RET_SUCCESS)
	{
		return RSSL_RET_FAILURE;
	}

	if (rsslInitReactorEventQueueGroup(&pReactorImpl->reactorWorker.activeEventQueueGroup) != RSSL_RET_SUCCESS)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to initialize worker activeEventQueueGroup.");
		return RSSL_RET_FAILURE;
	}

	if (rsslInitReactorEventQueue(&pReactorImpl->reactorWorker.workerQueue, 10, &pReactorImpl->reactorWorker.activeEventQueueGroup) != RSSL_RET_SUCCESS)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to init worker event queue.");
		return RSSL_RET_FAILURE;
	}

	/* Prepare worker's channel lists */
	rsslInitQueue(&pReactorImpl->reactorWorker.initializingChannels);
	rsslInitQueue(&pReactorImpl->reactorWorker.activeChannels);
	rsslInitQueue(&pReactorImpl->reactorWorker.inactiveChannels);
	rsslInitQueue(&pReactorImpl->reactorWorker.reconnectingChannels);
	rsslInitQueue(&pReactorImpl->reactorWorker.disposableRestHandles);
	rsslInitQueue(&pReactorImpl->reactorWorker.freeInvalidTokenSessions);

	/* Initialize the error information pool for the session management */
	rsslInitQueue(&pReactorImpl->reactorWorker.errorInfoPool);
	rsslInitQueue(&pReactorImpl->reactorWorker.errorInfoInUsedPool);
	RSSL_MUTEX_INIT(&pReactorImpl->reactorWorker.errorInfoPoolLock);

	/* Initialize error information pool */
	for (i = 0; i < initErrorPoolSize ; ++i)
	{
		RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = (RsslReactorErrorInfoImpl*)malloc(sizeof(RsslReactorErrorInfoImpl));

		if (!pReactorErrorInfoImpl)
		{
			rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to create reactorWorker error pool.");
			return RSSL_RET_FAILURE;
		}

		rsslInitQueueLink(&pReactorErrorInfoImpl->poolLink);
		rsslQueueAddLinkToBack(&pReactorImpl->reactorWorker.errorInfoPool, &pReactorErrorInfoImpl->poolLink);
	}

	pReactorImpl->reactorWorker.pNotifier = rsslCreateNotifier(1024);
	if (pReactorImpl->reactorWorker.pNotifier == NULL)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to initialize notifier.");
		return RSSL_RET_FAILURE;
	}

	eventQueueFd = rsslGetEventQueueGroupSignalFD(&pReactorImpl->reactorWorker.activeEventQueueGroup);
	if ((pReactorWorker->pQueueNotifierEvent = rsslCreateNotifierEvent()) == NULL)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to create event queue notifier event.");
		return RSSL_RET_FAILURE;
	}

	if (rsslNotifierAddEvent(pReactorWorker->pNotifier, pReactorWorker->pQueueNotifierEvent, eventQueueFd, &pReactorWorker->workerQueue) < 0)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to add event queue notifier event.");
		return RSSL_RET_FAILURE;
	}

	if (rsslNotifierRegisterRead(pReactorWorker->pNotifier, pReactorWorker->pQueueNotifierEvent) < 0)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to register event queue notifier event for reading.");
		return RSSL_RET_FAILURE;
	}

	/* Clears the token management */
	rsslClearReactorTokenManagementImpl(&pReactorWorker->reactorTokenManagement);

	RSSL_MUTEX_LOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

	/* Initializes the Hash table to keep the current token session */
	if (rsslHashTableInit(&pReactorWorker->reactorTokenManagement.sessionByNameAndClientIdHt, 10, rsslHashBufferSum,
		rsslHashBufferCompare, RSSL_TRUE, pError) != RSSL_RET_SUCCESS)
	{
		RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to initialize RsslHashTable for token management.");
		return RSSL_RET_FAILURE;
	}

	RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

	/* Initialize memory block for decoding RDM structures */
	if (pReactorOptions->cpuBindWorkerThread.length > 0 && pReactorOptions->cpuBindWorkerThread.data != NULL)
	{
		char* buf = (char*)malloc(pReactorOptions->cpuBindWorkerThread.length + 1);
		if (!buf)
		{
			rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to create reactor worker binding memory buffer (%u).",
				(pReactorOptions->cpuBindWorkerThread.length + 1));
			return RSSL_RET_FAILURE;
		}

		memcpy(buf, pReactorOptions->cpuBindWorkerThread.data, pReactorOptions->cpuBindWorkerThread.length);
		*(buf + pReactorOptions->cpuBindWorkerThread.length) = '\0';

		pReactorWorker->cpuBindWorkerThread.data = buf;
		pReactorWorker->cpuBindWorkerThread.length = pReactorOptions->cpuBindWorkerThread.length;
	}

	/* Start write reactor thread */
	if (RSSL_THREAD_START(&pReactorImpl->reactorWorker.thread, runReactorWorker, pReactorImpl) < 0)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to start reactorWorker.");
		return RSSL_RET_FAILURE;
	}

	/* Waits for the worker thread start. */
	while (pReactorImpl->reactorWorker.threadStarted == RSSL_REACTOR_WORKER_THREAD_ST_INIT)
	{
#if defined(_WIN32)
		Sleep(100);
#else
		struct timespec sleeptime;
		sleeptime.tv_sec = 0;
		sleeptime.tv_nsec = 100000000;
		nanosleep(&sleeptime, 0);
#endif
	}
	if (pReactorImpl->reactorWorker.threadStarted == RSSL_REACTOR_WORKER_THREAD_ERROR)
	{
		RsslThreadId thread = pReactorImpl->reactorWorker.thread;
		rsslCopyErrorInfo(pError, &pReactorImpl->reactorWorker.workerCerr);

		RSSL_THREAD_JOIN(thread);
		return RSSL_RET_FAILURE;
	}

	return RSSL_RET_SUCCESS;
}

/* Free reactor channel. */
RTR_C_INLINE void _rsslFreeReactorChannel(RsslReactorChannelImpl* pReactorChannel)
{
	RsslErrorInfo errorInfo;

	/* Reactor destruction can bypass normal channel close, so release its token-session and tunnel-manager resources here. */
	if (pReactorChannel->pTokenSessionList != NULL || pReactorChannel->pCurrentTokenSession != NULL)
		_UnregisterTokenSessionList(pReactorChannel, pReactorChannel->pParentReactor);
	if (pReactorChannel->pTunnelManager != NULL)
	{
		memset(&errorInfo, 0, sizeof(errorInfo));
		tunnelManagerClose(pReactorChannel->pTunnelManager, &errorInfo);
		pReactorChannel->pTunnelManager = NULL;
	}

	_reactorWorkerFreeChannelRDMMsgs(pReactorChannel);
	_rsslChannelFreeConnectionList(pReactorChannel);
	_rsslCleanUpPackedBufferHashTable(pReactorChannel);
	_cleanupReactorChannelDebugInfo(pReactorChannel);
	rsslCleanupReactorEventQueue(&pReactorChannel->eventQueue);
	if (pReactorChannel->pWatchlist)
		rsslWatchlistDestroy(pReactorChannel->pWatchlist);
	if (pReactorChannel->pNotifierEvent)
		rsslDestroyNotifierEvent(pReactorChannel->pNotifierEvent);
	if (pReactorChannel->pWorkerNotifierEvent)
		rsslDestroyNotifierEvent(pReactorChannel->pWorkerNotifierEvent);
	if (pReactorChannel->pWorkerPreferredHostNotifierEvent)
		rsslDestroyNotifierEvent(pReactorChannel->pWorkerPreferredHostNotifierEvent);
	rsslFreePreferredHostOpts(&pReactorChannel->preferredHostOptions);
	if (pReactorChannel->newPreferredHostOptions != NULL)
	{
		rsslFreePreferredHostOpts(pReactorChannel->newPreferredHostOptions);
		free(pReactorChannel->newPreferredHostOptions);
	}
	if (pReactorChannel->userName.data)
	{
		free(pReactorChannel->userName.data);
		rsslClearBuffer(&pReactorChannel->userName);
	}
	RSSL_MUTEX_DESTROY(&pReactorChannel->preferredHostCopyMutex);
	free(pReactorChannel);
}

void _reactorWorkerCleanupReactor(RsslReactorImpl *pReactorImpl)
{
	RsslQueueLink *pLink;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	rsslCleanupReactorEventQueue(&pReactorImpl->reactorEventQueue);
	rsslCleanupReactorEventQueue(&pReactorImpl->reactorWorker.workerQueue);
	rsslCleanupReactorEventQueueGroup(&pReactorImpl->reactorWorker.activeEventQueueGroup);
	rsslCleanupReactorEventQueueGroup(&pReactorImpl->activeEventQueueGroup);
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->channelPool)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->initializingChannels)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->activeChannels)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->inactiveChannels)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->closingChannels)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->reconnectingChannels)))
	{
		RsslReactorChannelImpl *pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, reactorQueueLink, pLink);
		_rsslFreeReactorChannel(pReactorChannel);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->closingWarmstandbyChannel)))
	{
		RsslReactorWarmStandByHandlerImpl* pReactorWarmStandByHandlerImpl = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorWarmStandByHandlerImpl, reactorQueueLink, pLink);
		RSSL_MUTEX_DESTROY(&pReactorWarmStandByHandlerImpl->warmStandByHandlerMutex);
		rsslHashTableCleanup(&pReactorWarmStandByHandlerImpl->directoryCallbacksByStreamId);
		free(pReactorWarmStandByHandlerImpl);
	}
	while ((pLink = rsslQueueRemoveFirstLink(&pReactorImpl->warmstandbyChannelPool)))
	{
		RsslReactorWarmStandByHandlerImpl* pReactorWarmStandByHandlerImpl = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorWarmStandByHandlerImpl, reactorQueueLink, pLink);
		RSSL_MUTEX_DESTROY(&pReactorWarmStandByHandlerImpl->warmStandByHandlerMutex);
		rsslHashTableCleanup(&pReactorWarmStandByHandlerImpl->directoryCallbacksByStreamId);
		free(pReactorWarmStandByHandlerImpl);
	}

	if (pReactorImpl->pNotifier)
		rsslDestroyNotifier(pReactorImpl->pNotifier);

	if (pReactorWorker->pNotifier)
		rsslDestroyNotifier(pReactorWorker->pNotifier);

	if (pReactorImpl->pQueueNotifierEvent)
		rsslDestroyNotifierEvent(pReactorImpl->pQueueNotifierEvent);

	if (pReactorWorker->pQueueNotifierEvent)
		rsslDestroyNotifierEvent(pReactorWorker->pQueueNotifierEvent);

	if (pReactorImpl->memoryBuffer.data)
		free(pReactorImpl->memoryBuffer.data);

	RSSL_MUTEX_DESTROY(&pReactorImpl->interfaceLock);
	RSSL_MUTEX_DESTROY(&pReactorImpl->debugLock);

	/* Ensure that the worker thread is started before cleaning up its resources */
	if (pReactorImpl->rsslWorkerStarted)
	{
		while ((pLink = rsslQueueRemoveFirstLink(&pReactorWorker->reactorTokenManagement.tokenSessionList)))
		{
			RsslReactorTokenSessionImpl *pTokenSession = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenSessionImpl, sessionLink, pLink);

			rsslFreeReactorTokenSessionImpl(pTokenSession);
		}

		while ((pLink = rsslQueueRemoveFirstLink(&pReactorWorker->freeInvalidTokenSessions)))
		{
			RsslReactorTokenSessionImpl* pTokenSession = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenSessionImpl, invalidSessionLink, pLink);

			rsslFreeReactorTokenSessionImpl(pTokenSession);
		}

		/* Cleaning up the HashTable for keeping track of token session */
		RSSL_MUTEX_LOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);
		rsslHashTableCleanup(&pReactorWorker->reactorTokenManagement.sessionByNameAndClientIdHt);
		RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

		RSSL_MUTEX_DESTROY(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

		if (pReactorWorker->cpuBindWorkerThread.data)
			free(pReactorWorker->cpuBindWorkerThread.data);
		rsslClearBuffer(&pReactorWorker->cpuBindWorkerThread);

		/* Free RsslReactorErrorInfoImpl from the Reactor worker's pool */
		RSSL_MUTEX_LOCK(&pReactorWorker->errorInfoPoolLock);
		while ((pLink = rsslQueueRemoveFirstLink(&pReactorWorker->errorInfoPool)))
		{
			RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorErrorInfoImpl, poolLink, pLink);
			free(pReactorErrorInfoImpl);
		}

		/* Free RsslReactorErrorInfoImpl from the Reactor worker's in used pool if any */
		while ((pLink = rsslQueueRemoveFirstLink(&pReactorWorker->errorInfoInUsedPool)))
		{
			RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorErrorInfoImpl, poolLink, pLink);
			free(pReactorErrorInfoImpl);
		}

		RSSL_MUTEX_UNLOCK(&pReactorWorker->errorInfoPoolLock);

		RSSL_MUTEX_DESTROY(&pReactorWorker->errorInfoPoolLock);
	}

	if (pReactorImpl->pRestClient)
	{
		RsslError rsslError;
		if (rsslDestroyRestClient(pReactorImpl->pRestClient, &rsslError))
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to destroy RsslRestClient. Text: %s", rsslError.text);
		}

		/* Destroy the notifier for RsslRestClient to register to the Reactor worker's notifier */
		if (pReactorImpl->pWorkerNotifierEvent)
			rsslDestroyNotifierEvent(pReactorImpl->pWorkerNotifierEvent);

		if (rsslRestClientUninitialize(&rsslError))
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
				"Failed to uninitialize RsslRestClient. Text: %s", rsslError.text);
		}
	}

	/* Checks whether the JSON converter has been initialized and cleaning up associated memory. */
	if (pReactorImpl->jsonConverterInitialized == RSSL_TRUE)
	{
		pReactorImpl->jsonConverterInitialized = RSSL_FALSE;

		rsslJsonUninitialize();

		if (pReactorImpl->pJsonConverter)
		{
			RsslJsonConverterError rjcError;
			rsslDestroyRsslJsonConverter(pReactorImpl->pJsonConverter, &rjcError);
			pReactorImpl->pJsonConverter = NULL;
		}

		if (pReactorImpl->pDictionaryList)
		{
			free(pReactorImpl->pDictionaryList);
			pReactorImpl->pDictionaryList = NULL;
		}

		if (pReactorImpl->pJsonErrorInfo)
		{
			free(pReactorImpl->pJsonErrorInfo);
			pReactorImpl->pJsonErrorInfo = NULL;
		}
	}

	if (pReactorImpl->pReactorDebugInfo)
	{
		RsslReactorDebugInfoImpl* pReactorDebugInfo = pReactorImpl->pReactorDebugInfo;

		if (pReactorDebugInfo)
		{
			if (pReactorDebugInfo->debuggingMemory.data)
			{
				free(pReactorDebugInfo->debuggingMemory.data);
			}

			if (pReactorDebugInfo->outputMemory.data)
			{
				free(pReactorDebugInfo->outputMemory.data);
			}

			free(pReactorDebugInfo);
		}
	}

	rsslFreeProxyOpts(&pReactorImpl->restProxyOptions);

	/* For RDP token management and service discovery */
	free(pReactorImpl->accessTokenRespBuffer.data);
	free(pReactorImpl->tokenInformationBuffer.data);
	free(pReactorImpl->serviceDiscoveryRespBuffer.data);
	free(pReactorImpl->restServiceEndpointRespBuf.data);
	free(pReactorImpl->argumentsAndHeaders.data);
	free(pReactorImpl->tokenServiceURLBufferV1.data);
	free(pReactorImpl->tokenServiceURLBufferV2.data);
	free(pReactorImpl->serviceDiscoveryURLBuffer.data);

	free(pReactorImpl);

	/* rsslInitialize/rsslUninitialize are reference counted, so decrement the reactor's call. */
	rsslUninitialize();
	return;
}


/* Prereq: pChannelSessionInfo is not null */
RsslRet _UnregisterTokenSession(RsslReactorTokenChannelInfo* pChannelInfo, RsslReactorImpl* pReactorImpl)
{
	RsslReactorTokenSessionImpl* pTokenSessionImpl = pChannelInfo->pSessionImpl;

	if (pChannelInfo->tokenSessionLink.next != NULL && pChannelInfo->tokenSessionLink.prev != NULL)
	{
		rsslQueueRemoveLink(&pTokenSessionImpl->reactorChannelList, &pChannelInfo->tokenSessionLink);
	}

	/* This is the case when the channel hasn't been added of the list of token session yet */
	if (pChannelInfo->hasBeenActivated == RSSL_FALSE)
		RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);

	pChannelInfo->pSessionImpl = NULL;

	/* Ensure that all channels has been removed and there is no others channel is waiting to add to the list of token session */
	if (pTokenSessionImpl->reactorChannelList.count == 0 && pTokenSessionImpl->numberOfWaitingChannels == 0)
	{
		/* Close the existing the REST request if any */
		if (pTokenSessionImpl->pRestHandle)
		{
			RsslRestHandle* pRestHandle = pTokenSessionImpl->pRestHandle;
			pTokenSessionImpl->pRestHandle = NULL;
			if (rsslRestCloseHandle(pRestHandle, &(pReactorImpl->reactorWorker.workerCerr.rsslError)) != RSSL_RET_SUCCESS)
			{
				return RSSL_RET_FAILURE;
			}

			/* Release the access token mutex as the new token request to the token service is canceled */
			RTR_ATOMIC_SET(pTokenSessionImpl->stopTokenRequest, 1);
			RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);
		}

		RSSL_MUTEX_LOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
		if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
		{
			rsslHashTableRemoveLink(&(pReactorImpl->reactorWorker.reactorTokenManagement.sessionByNameAndClientIdHt), &pTokenSessionImpl->hashLinkNameAndClientId);
		}

		if (pTokenSessionImpl->sessionLink.next != NULL && pTokenSessionImpl->sessionLink.prev != NULL)
			rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSessionImpl->sessionLink);

		if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 && pTokenSessionImpl->waitingForResponseOfExplicitSD > 0)
		{
			rsslQueueAddLinkToBack(&pReactorImpl->reactorWorker.freeInvalidTokenSessions, &pTokenSessionImpl->invalidSessionLink);
		}
		else
		{
			rsslFreeReactorTokenSessionImpl(pTokenSessionImpl);
		}

		RSSL_MUTEX_UNLOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
	}

	return RSSL_RET_SUCCESS;
}

static RsslRet _UnregisterTokenSessionList(RsslReactorChannelImpl *pReactorChannel, RsslReactorImpl *pReactorImpl )
{
	RsslRet ret;
	int i;
	RsslReactorTokenChannelInfo* pTokenSessionImpl;
	/* Unregister the channel for the token session */
	if (pReactorChannel->pTokenSessionList)
	{
		for (i = 0; i < pReactorChannel->channelRole.ommConsumerRole.oAuthCredentialCount; i++)
		{
			pTokenSessionImpl = &pReactorChannel->pTokenSessionList[i];

			if (pTokenSessionImpl != NULL && pTokenSessionImpl->pSessionImpl != NULL)
			{
				if ((ret = _UnregisterTokenSession(pTokenSessionImpl, pReactorImpl)) != RSSL_RET_SUCCESS)
				{
					return ret;
				}
			}
		}
	}
	else if (pReactorChannel->pCurrentTokenSession)
	{
		pTokenSessionImpl = pReactorChannel->pCurrentTokenSession;

		if ((ret = _UnregisterTokenSession(pTokenSessionImpl, pReactorImpl)) != RSSL_RET_SUCCESS)
		{
			return ret;
		}
	}

	return RSSL_RET_SUCCESS;
}

/* Restore the changes of the original login request information in pPrevConnectInfo */
/* Then, set the login request by the new connection information in pNewConnectInfo  */
// Deep copy the current login in the consumer with user name currently in the reactor channel if that has changed.
// Then, swap the previous connect Info's login index in the Login request list with the deep copied value.
RsslRet _reactorUpdateReactorChannelLoginRequest(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl *pReactorChannel, RsslReactorConnectInfoImpl *pNewConnectInfo, RsslReactorConnectInfoImpl *pPrevConnectInfo, RsslBool *submitOriginalCredential)
{
	RsslRet ret;
	/*  pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[prevConnectInfo->base.loginReqIndex]->loginRequestMsg should be the
					same as pReactorChannel->channelRole.ommConsumerRole.pLoginRequest*/
	RsslRDMLoginRequest* pRDMLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequest;
	if (pRDMLoginRequest->userName.data != pReactorChannel->userName.data)
	{
		pRDMLoginRequest->flags = pReactorChannel->flags;
		pRDMLoginRequest->userName = pReactorChannel->userName;
		pRDMLoginRequest->userNameType = pReactorChannel->userNameType;

		RsslUInt8 loginReqIndex = pPrevConnectInfo->base.loginReqIndex;
		pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[loginReqIndex]->loginRequestMsg =
			(RsslRDMLoginRequest*)rsslCreateRDMMsgCopy((RsslRDMMsg*)pRDMLoginRequest, 256, &ret);

		if (pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[loginReqIndex]->loginRequestMsg == NULL)
		{
			switch (ret)
			{
			case RSSL_RET_BUFFER_NO_BUFFERS:
				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE,
					__FILE__, __LINE__, "Failed to update rdm login request: failed to allocate memory.");
				break;

			case RSSL_RET_INVALID_ARGUMENT:
				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_INVALID_ARGUMENT,
					__FILE__, __LINE__, "Failed to update rdm login request: it does not appear to be a valid object.");
				break;

			default:
				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE,
					__FILE__, __LINE__, "Failed to update rdm login request: failed to copy login request.");
				break;
			}

			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorImpl->reactorWorker.workerCerr))
			{
				return RSSL_RET_FAILURE;
			}

			return RSSL_RET_SUCCESS;
		}

		free(pRDMLoginRequest);

		/* Get the next login request message */
		pReactorChannel->channelRole.ommConsumerRole.pLoginRequest = 
			pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pNewConnectInfo->base.loginReqIndex]->loginRequestMsg;

		*submitOriginalCredential = RSSL_TRUE;
	}

	return RSSL_RET_SUCCESS;
}

// Processes the reconnection call, calling the main thread back if necessary for token credentials or login info.
// Prerequsites: pReactorChannel and pReactorImpl are not null
// Returns RSSL_RET_SUCCESS on success, RSSL_RET_FAILURE, indicating that the worker thread is in a terminally bad state and needs to shut down.
RsslRet _reactorWorkerProcessReconnect(RsslReactorChannelImpl* pReactorChannel, RsslReactorImpl* pReactorImpl)
{
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorConnectInfoImpl* pReactorConnectInfoImpl;
	RsslReactorConnectInfoImpl* prevConnectInfo = NULL;
	RsslReactorTokenChannelInfo* pReactorTokenChannelInfo = NULL;
	RsslBool submitOriginalCredential = RSSL_FALSE;
	RsslBool preferredHostInProgress = RSSL_FALSE;
	RsslReactorWarmStandbyGroupImpl* pWarmStandByGroupImpl;
	RsslReactorWarmStandbyServerInfoImpl* pWarmStandbyServerInfoImpl;

	if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER && pReactorChannel->preferredHostOptions.enablePreferredHostOptions && pReactorChannel->connectingToPreferredHost)
	{
		// We've initiated the preferred host operation.  This function should only be called once in the entire process, after this, the channel will be moved to another queue based on the 
		preferredHostInProgress = RSSL_TRUE;
	}
	// Return if the channel is in a wait state for either preferred host or regular reconnection.
	if (pReactorChannel->preferredHostConnectionOpts != NULL && ((pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_LOGIN_MSG) ||
		(pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN) ||
		(pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY)))
	{
		return RSSL_RET_SUCCESS;
	}

	if ((pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_LOGIN_MSG) ||
		(pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN) ||
		(pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY))
	{
		return RSSL_RET_SUCCESS; /* Still waiting for response from the token service or service discovery before switching to another RsslReactorConnectInfoImpl */
	}
	else if (pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_STOP_REQUESTING)
	{
		/* Ensure that the worker notifies the reactor only the first time */
		if (pReactorChannel->workerParentList == &pReactorWorker->reconnectingChannels)
		{
			/* Stop reconnecting the channel */
			pReactorChannel->reconnectAttemptLimit = 0;

			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				return RSSL_RET_FAILURE;
		}

		return RSSL_RET_SUCCESS; /* Move to next channel */
	}

	if (preferredHostInProgress)
	{
		/* pRsslPreferredHostChannel is opened */
		/* Here we prepare to switch over the preferred host's Rssl channel */
		if (pReactorChannel->pWarmStandByHandlerImpl != NULL)
		{
			RsslReactorWarmStandbyGroupImpl* pWarmStandByGroupImpl = &pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupList[pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex];

			/* Fallbacks the the staring server of the current group when the PHFallBackWithInWSBGroup option is set the RSSL_TRUE for the login based WSB mode. */
			if (pWarmStandByGroupImpl->warmStandbyMode == RSSL_RWSB_MODE_LOGIN_BASED && pReactorChannel->preferredHostOptions.fallBackWithInWSBGroup == RSSL_TRUE)
			{
				pReactorConnectInfoImpl = &pWarmStandByGroupImpl->startingActiveServer.reactorConnectInfoImpl;
				prevConnectInfo = pReactorChannel->currentConnectionOpts;
			}
			else
			{
				// In the warm standby case, get the starting server for the new preferred host wsb group.
				// The preferred host switch should only happen on starting active channels, not the secondary connections.
				pReactorConnectInfoImpl = &pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupList[pReactorChannel->preferredHostOptions.warmStandbyGroupListIndex].startingActiveServer.reactorConnectInfoImpl;
				prevConnectInfo = pReactorChannel->currentConnectionOpts;
			}
		}
		else
		{
			pReactorConnectInfoImpl = &pReactorChannel->connectionOptList[pReactorChannel->preferredHostOptions.connectionListIndex];
			prevConnectInfo = pReactorChannel->currentConnectionOpts;
		}
	}
	/* Checks whether this channel belongs to the warmstandby feature. */
	else if (_reactorHandlesWarmStandby(pReactorChannel))
	{
		pWarmStandByGroupImpl = &pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupList[pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex];

		if (pReactorChannel->isStartingServerConfig)
		{
			if (pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState == RSSL_RWSB_STATE_CONNECTING_TO_A_STARTING_SERVER
				&& ((pReactorChannel->preferredHostOptions.enablePreferredHostOptions && pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex != pReactorChannel->preferredHostOptions.warmStandbyGroupListIndex)
					|| (!pReactorChannel->preferredHostOptions.enablePreferredHostOptions && pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex > 0))
				)
			{
				RsslUInt32 prevIndex;
				if (pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex > 0)
					prevIndex = pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex - 1;
				else
					prevIndex = pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupCount - 1;

				/* This should be incremented at this point so we know that we can check against the previous index */
				prevConnectInfo = &(pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupList[prevIndex].startingActiveServer.reactorConnectInfoImpl);
			}
			else
			{
				prevConnectInfo = pReactorChannel->currentConnectionOpts;
			}
			pWarmStandbyServerInfoImpl = &pWarmStandByGroupImpl->startingActiveServer;

			pReactorConnectInfoImpl = &(pWarmStandbyServerInfoImpl->reactorConnectInfoImpl);

			/* Updates with from the reactor connect info, only set this if we're not doing a preferred host operation */
			if ((pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState & RSSL_RWSB_STATE_CLOSING_STANDBY_CHANNELS) != 0)
			{
				return RSSL_RET_SUCCESS; /* Do nothing while waiting for standby channels to close. */
			}

			pReactorChannel->reactorChannel.userSpecPtr = pReactorConnectInfoImpl->base.rsslConnectOptions.userSpecPtr;
		}
		else
		{
			pWarmStandbyServerInfoImpl = &pWarmStandByGroupImpl->standbyServerList[pReactorChannel->standByServerListIndex];
			pReactorConnectInfoImpl = (&pWarmStandbyServerInfoImpl->reactorConnectInfoImpl);
			prevConnectInfo = pReactorChannel->currentConnectionOpts;

			/* Updates with from the reactor connect info */
			pReactorChannel->reactorChannel.userSpecPtr = pReactorConnectInfoImpl->base.rsslConnectOptions.userSpecPtr;
		}

		if (!pWarmStandbyServerInfoImpl->isActiveChannelConfig)
		{
			rsslQueueRemoveLink(pReactorChannel->workerParentList, &pReactorChannel->workerLink);
			rsslInitQueueLink(&pReactorChannel->workerLink);
			return RSSL_RET_SUCCESS; /* Do nothing as this channel config is no longer active */
		}
	}
	else
	{
		// A normal channelset or the WSB is currently in a MOVE_TO_CHANNEL_LIST state.
		prevConnectInfo = pReactorChannel->currentConnectionOpts;

		if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER && pReactorChannel->preferredHostOptions.enablePreferredHostOptions)
		{
			if (pReactorChannel->nextReconnectShouldBeFallback)
			{
				pReactorChannel->connectionListIter = pReactorChannel->preferredHostOptions.connectionListIndex;
				pReactorChannel->nextReconnectShouldBeFallback = RSSL_FALSE;
			}
			else
			{
				// First, check to see if incrementing the last connection will repeat the preferred host, so try to skip it.
				if ((pReactorChannel->lastConnectionNonPreferred + 1) == pReactorChannel->preferredHostOptions.connectionListIndex)
				{
					// If skipping the preferred host will result in an overflow, set the index to 0, otherwise increment by 2.
					// This also covers the initial last wsb group getting set to -1, for both cases if the group count is 1 or more than 1.
					if ((pReactorChannel->lastConnectionNonPreferred + 2) >= pReactorChannel->connectionListCount)
					{
						pReactorChannel->lastConnectionNonPreferred = 0;
					}
					else
					{
						pReactorChannel->lastConnectionNonPreferred += 2;
					}
				}
				// If incrementing will overflow the count, check to see if the preferred index is 0.  If so, and there are more than 1 in the connection list count, skip the
				// preferred host by setting the next connection's index to 1, otherwise set it to 0.
				else if ((pReactorChannel->lastConnectionNonPreferred + 1) >= pReactorChannel->connectionListCount)
				{
					if (pReactorChannel->preferredHostOptions.connectionListIndex == 0 && (pReactorChannel->connectionListCount > 1))
					{
						pReactorChannel->lastConnectionNonPreferred = 1;
					}
					else
					{
						pReactorChannel->lastConnectionNonPreferred = 0;
					}
				}
				else
				{
					// if the last index is set to -1, this will increment it to 0
					pReactorChannel->lastConnectionNonPreferred++;
				}

				pReactorChannel->connectionListIter = pReactorChannel->lastConnectionNonPreferred;
				pReactorChannel->nextReconnectShouldBeFallback = RSSL_TRUE;
			}
		}
		else
		{
			// _reactorHandlesWarmStandby checks for the MOVE_TO_CHANNEL_LIST state.
			if (pReactorChannel->pWarmStandByHandlerImpl != NULL && ((pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState & RSSL_RWSB_STATE_MOVED_TO_CHANNEL_LIST) == 0))
			{
				pReactorChannel->connectionListIter = 0;
				pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState |= RSSL_RWSB_STATE_MOVED_TO_CHANNEL_LIST;
			}
			else
			{
				pReactorChannel->connectionListIter++;
				if (pReactorChannel->connectionListIter >= pReactorChannel->connectionListCount)
				{
					pReactorChannel->connectionListIter = 0;
				}
			}
		}

		pReactorConnectInfoImpl = &pReactorChannel->connectionOptList[pReactorChannel->connectionListIter];
	}

	if (preferredHostInProgress == RSSL_TRUE)
	{
		pReactorChannel->preferredHostConnectionOpts = pReactorConnectInfoImpl;
	}
	else
	{
		pReactorChannel->reactorChannel.userSpecPtr = pReactorConnectInfoImpl->base.rsslConnectOptions.userSpecPtr;
		pReactorChannel->currentConnectionOpts = pReactorConnectInfoImpl;
	}


	/* Restore the states of RsslReactorChannelImpl before moving to the next RsslReactorConnectInfoImpl */
	if (pReactorConnectInfoImpl->base.enableSessionManagement)
	{
		/* Store any changes to the original login request information if there is a login request list */
		if (pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList)
		{
			// Do not re-set the reactor channel's login request if we're in a preferred host operation and if the login request is different between the previous and next connection info
			// This will be cleared once the channel is swapped.
			if (preferredHostInProgress == RSSL_FALSE)
			{
				if (prevConnectInfo->base.loginReqIndex != pReactorConnectInfoImpl->base.loginReqIndex)
				{
					if (_reactorUpdateReactorChannelLoginRequest(pReactorImpl, pReactorChannel, pReactorConnectInfoImpl, prevConnectInfo, &submitOriginalCredential) == RSSL_RET_FAILURE)
					{
						// Error has already been setup and we're probably in a really bad place anyway so just return failure.
						return RSSL_RET_FAILURE;
					}
				}
				else
				{
					// Re-set the username information on the current because it's been set by a login request submit call.
					// We can copy it here because the same login is currently in use
					RsslRDMLoginRequest* pRDMLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequest;
					if (pRDMLoginRequest->userName.data != pReactorChannel->userName.data)
					{
						pRDMLoginRequest->flags = pReactorChannel->flags;
						pRDMLoginRequest->userName = pReactorChannel->userName;
						pRDMLoginRequest->userNameType = pReactorChannel->userNameType;
						submitOriginalCredential = RSSL_TRUE;
					}
				}
			}
			else
			{
				// Preferred host, it doesn't matter if this is different or the same login as previous, we're going to update it with the new credentials anyway.
				// Submissions should be suppressed anyway.
				pReactorChannel->pPreferredHostLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pReactorConnectInfoImpl->base.loginReqIndex]->loginRequestMsg;
			}
		}
		else if (pReactorChannel->channelRole.ommConsumerRole.pLoginRequest)
		{
			if (preferredHostInProgress == RSSL_FALSE)
			{
				// Re-set the username information because it's been set by a login request submit call.
				RsslRDMLoginRequest* pRDMLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequest;
				if (pRDMLoginRequest->userName.data != pReactorChannel->userName.data)
				{
					pRDMLoginRequest->flags = pReactorChannel->flags;
					pRDMLoginRequest->userName = pReactorChannel->userName;
					pRDMLoginRequest->userNameType = pReactorChannel->userNameType;
					submitOriginalCredential = RSSL_TRUE;
				}
			}
			else
			{
				// Re-set the username information because it's been set by a login request submit call.
				pReactorChannel->pPreferredHostLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequest;
				if (pReactorChannel->pPreferredHostLoginRequest->userName.data != pReactorChannel->userName.data)
				{
					pReactorChannel->pPreferredHostLoginRequest->flags = pReactorChannel->flags;
					pReactorChannel->pPreferredHostLoginRequest->userName = pReactorChannel->userName;
					pReactorChannel->pPreferredHostLoginRequest->userNameType = pReactorChannel->userNameType;
				}
			}
		}

		/* Removes the channel from the token session for V1 only */
		if (preferredHostInProgress == RSSL_FALSE && pReactorChannel->pCurrentTokenSession && pReactorChannel->pCurrentTokenSession->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
		{
			if (pReactorChannel->pCurrentTokenSession->tokenSessionLink.next != NULL && pReactorChannel->pCurrentTokenSession->tokenSessionLink.prev != NULL)
			{
				rsslQueueRemoveLink(&pReactorChannel->pCurrentTokenSession->pSessionImpl->reactorChannelList, &pReactorChannel->pCurrentTokenSession->tokenSessionLink);
				pReactorConnectInfoImpl->lastTokenUpdatedTime = 0;
			}
		}
	}

	/* IF session management is enabled, do not use the login callback, because we will get the token automatically */
	if (pReactorChannel->currentConnectionOpts->base.enableSessionManagement == RSSL_TRUE)
	{
		if (pReactorChannel->pTokenSessionList != NULL)
		{
			// Setup the next token session here.  
			if (preferredHostInProgress == RSSL_TRUE)
			{
				pReactorChannel->pPreferredHostTokenSesion = &pReactorChannel->pTokenSessionList[pReactorConnectInfoImpl->base.oAuthCredentialIndex];
				pReactorTokenChannelInfo = pReactorChannel->pPreferredHostTokenSesion;
			}
			else
			{
				pReactorChannel->pCurrentTokenSession = &pReactorChannel->pTokenSessionList[pReactorConnectInfoImpl->base.oAuthCredentialIndex];
				pReactorTokenChannelInfo = pReactorChannel->pCurrentTokenSession;
			}
		}
		else if (pReactorChannel->pCurrentTokenSession != NULL)
		{
			if (preferredHostInProgress == RSSL_TRUE)
			{
				pReactorChannel->pPreferredHostTokenSesion = pReactorChannel->pCurrentTokenSession;
				pReactorTokenChannelInfo = pReactorChannel->pPreferredHostTokenSesion;
			}
			else
			{
				pReactorTokenChannelInfo = pReactorChannel->pCurrentTokenSession;
			}
		}

		if (pReactorTokenChannelInfo != NULL &&
			pReactorTokenChannelInfo->pSessionImpl->tokenSessionState == RSSL_RC_TOKEN_SESSION_IMPL_STOP_REQUESTING)
		{
			// This has failed previously, we don't know when, but we're trying it now.  Set the accessToken.data to 0 and try again.
			RSSL_MUTEX_LOCK(&pReactorTokenChannelInfo->pSessionImpl->accessTokenMutex);
			pReactorTokenChannelInfo->pSessionImpl->tokenInformation.accessToken.data = 0;
			RSSL_MUTEX_UNLOCK(&pReactorTokenChannelInfo->pSessionImpl->accessTokenMutex);
		}
	}
	else if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER
		&& pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList)
	{
		// If in preferred host, cache the login request pointer here for usage later.
		if (preferredHostInProgress == RSSL_TRUE)
		{
			pReactorChannel->pPreferredHostLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pReactorConnectInfoImpl->base.loginReqIndex]->loginRequestMsg;
		}
		else
		{
			if (pReactorChannel->deepCopyRole == RSSL_TRUE
				&& pReactorChannel->channelRole.ommConsumerRole.pLoginRequest != NULL
				&& _reactorLoginRequestIsShared(&pReactorChannel->channelRole.ommConsumerRole) == RSSL_FALSE)
			{
				free(pReactorChannel->channelRole.ommConsumerRole.pLoginRequest);
			}

			/* Get the next login request message */
			pReactorChannel->channelRole.ommConsumerRole.pLoginRequest = pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pReactorConnectInfoImpl->base.loginReqIndex]->loginRequestMsg;
		}

		/* If the login index has changed, set submitOriginalCredential to true */
		if (prevConnectInfo->base.loginReqIndex != pReactorConnectInfoImpl->base.loginReqIndex)
			submitOriginalCredential = RSSL_TRUE;

		if (pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pReactorConnectInfoImpl->base.loginReqIndex]->pLoginRenewalEventCallback != NULL)
		{
			/* If there is a login request callback, tell the main thread to dispatch it */
			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_LOGIN_MSG;
			notifyLoginRenewalReq(pReactorChannel, pReactorChannel->channelRole.ommConsumerRole.pLoginRequestList[pReactorConnectInfoImpl->base.loginReqIndex], pReactorWorker);
			return RSSL_RET_SUCCESS;
		}
	}

	if (_reactorWorkerReconnectAfterCredentialUpdate(pReactorChannel, pReactorImpl, pReactorConnectInfoImpl, submitOriginalCredential) == RSSL_RET_FAILURE)
	{
		return RSSL_RET_FAILURE;
	}

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerReconnectAfterCredentialUpdate(RsslReactorChannelImpl* pReactorChannel, RsslReactorImpl* pReactorImpl, RsslReactorConnectInfoImpl *pReactorConnectInfoImpl, RsslBool submitOriginalCredential)
{
	RsslRestHeader* pRestHeader = 0;
	RsslRestRequestArgs* pRestRequestArgs = 0;
	RsslReactorWorker* pReactorWorker = &(pReactorImpl->reactorWorker);
	RsslReactorTokenSessionImpl* pTokenSessionImpl = NULL;
	RsslReactorTokenMgntEvent* pEvent = NULL;

	RsslChannel* pRsslChannel = NULL;

	RsslBool preferredHostInProgress = RSSL_FALSE;

	// This has been triggered as either a timeout or as a function call.
	if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER && pReactorChannel->preferredHostOptions.enablePreferredHostOptions
		&& pReactorChannel->connectingToPreferredHost)
	{
		/* Fallback to the preferred host was initiated by timeout */
		/* pRsslPreferredHostChannel. Here we connect to the preferred host at the transport level by rsslConnect */
		preferredHostInProgress = RSSL_TRUE;
		pRsslChannel = pReactorChannel->pRsslPreferredHostChannel;  // This should be NULL here.
	}
	else
	{
		pRsslChannel = pReactorChannel->reactorChannel.pRsslChannel;
	}

	if (pReactorConnectInfoImpl->base.enableSessionManagement)
	{
		if (preferredHostInProgress)
		{
			pTokenSessionImpl = pReactorChannel->pPreferredHostTokenSesion->pSessionImpl;
		}
		else
		{
			pTokenSessionImpl = pReactorChannel->pCurrentTokenSession->pSessionImpl;
		}

		if (_reactorWorkerRegisterEventForRestClient(pReactorWorker, pReactorImpl) != RSSL_RET_SUCCESS)
		{
			return RSSL_RET_FAILURE;
		}

		/* Checks whether the access token is being requested by the user's thread */
		if (pTokenSessionImpl->requestingAccessToken == 1 ||
			pTokenSessionImpl->tokenSessionState == RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN ||
			pTokenSessionImpl->tokenSessionState == RSSL_RC_TOKEN_SESSION_IMPL_REQ_AUTH_TOKEN_REISSUE)
			return RSSL_RET_SUCCESS;

		RSSL_MUTEX_LOCK(&pTokenSessionImpl->accessTokenMutex);

		/* Checks whether the token session has the token information */
		if (pTokenSessionImpl->tokenInformation.accessToken.data == 0)
		{
			pTokenSessionImpl->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;

			/* Assign proxy information if any from the first connection for the token session */
			if (pTokenSessionImpl->copiedProxyOpts == RSSL_FALSE)
			{
				if (rsslDeepCopyConnectOpts(&pTokenSessionImpl->proxyConnectOpts, &pReactorConnectInfoImpl->base.rsslConnectOptions) != RSSL_RET_SUCCESS)
				{
					rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
						"Failed to copy proxy configuration parameters for the token session.");

					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);
						return RSSL_RET_FAILURE;
					}

					RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);
					return RSSL_RET_SUCCESS;
				}

				pTokenSessionImpl->copiedProxyOpts = RSSL_TRUE;
			}

			if (pTokenSessionImpl->pOAuthCredential->pOAuthCredentialEventCallback == 0 || pTokenSessionImpl->initialTokenRetrival == RSSL_TRUE)
			{
				if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
				{
					/* Handling error cases to get authentication token using the password */
					pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &pTokenSessionImpl->sessionAuthUrl,
						&pTokenSessionImpl->pOAuthCredential->userName,
						&pTokenSessionImpl->pOAuthCredential->password,
						NULL, /* For specifying a new password */
						&pTokenSessionImpl->pOAuthCredential->clientId,
						&pTokenSessionImpl->pOAuthCredential->clientSecret,
						&pTokenSessionImpl->pOAuthCredential->tokenScope,
						pTokenSessionImpl->pOAuthCredential->takeExclusiveSignOnControl,
						&pTokenSessionImpl->rsslPostDataBodyBuf, pTokenSessionImpl, &pTokenSessionImpl->tokenSessionWorkerCerr);
				}
				else
				{
					pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &pTokenSessionImpl->sessionAuthUrl, &pTokenSessionImpl->pOAuthCredential->clientId,
						&pTokenSessionImpl->pOAuthCredential->clientSecret, &pTokenSessionImpl->pOAuthCredential->clientJWK,
						&pTokenSessionImpl->pOAuthCredential->audience, &pTokenSessionImpl->pOAuthCredential->tokenScope,
						&pTokenSessionImpl->rsslPostDataBodyBuf, pTokenSessionImpl, &pTokenSessionImpl->tokenSessionWorkerCerr);
				}

				if (pRestRequestArgs)
				{
					_assignConnectionArgsToRequestArgs(&pTokenSessionImpl->proxyConnectOpts,
						&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

					if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
						(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pTokenSessionImpl->tokenSessionWorkerCerr.rsslError);

					if ((pTokenSessionImpl->pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
						rsslRestAuthTokenResponseCallback, rsslRestAuthTokenErrorCallback,
						&pTokenSessionImpl->rsslAccessTokenRespBuffer, &pTokenSessionImpl->tokenSessionWorkerCerr.rsslError)) != 0)
					{
						pTokenSessionImpl->originalExpiresIn = 0; /* Unset to indicate that the password grant is sent. */
						pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
						pTokenSessionImpl->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN;
						pTokenSessionImpl->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE_NEW_CONNECTION;
						free(pRestRequestArgs);

						/* Add the channel to the token session for V1, or V2 if there isn't any other channel in the token session's channel list */
						if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 || (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2 && pTokenSessionImpl->reactorChannelList.count == 0))
						{
							if (preferredHostInProgress)
							{
								if (pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.next == NULL && pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.prev == NULL)
									rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink);

								if (pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated == RSSL_FALSE)
								{
									RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
								}

								RTR_ATOMIC_SET(pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
							}
							else
							{
								if (pReactorChannel->pCurrentTokenSession->tokenSessionLink.next == NULL && pReactorChannel->pCurrentTokenSession->tokenSessionLink.prev == NULL)
									rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pCurrentTokenSession->tokenSessionLink);

								if (pReactorChannel->pCurrentTokenSession->hasBeenActivated == RSSL_FALSE)
								{
									RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
								}
								RTR_ATOMIC_SET(pReactorChannel->pCurrentTokenSession->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
							}
						}
						/* Unlock the access mutex whenever receives the response */
					}
					else
					{
						RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);

						free(pRestRequestArgs);

						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSessionImpl->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							return RSSL_RET_FAILURE;
						}
					}
				}
				else
				{
					RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSessionImpl->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
				}
			}
			else
			{
				RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);

				/* Notifies the application via the callback method to pass in sensitive information */
				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
				pTokenSessionImpl->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_WAITING_TO_REQ_AUTH_TOKEN;
				if (submitOriginalCredential == RSSL_TRUE)
				{
					pTokenSessionImpl->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE_NEW_CONNECTION;
				}
				else
				{
					pTokenSessionImpl->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE;
				}

				/* Add the channel to the token session for V1, or V2 if there isn't any other channel in the token session's channel list */
				if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 || (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2 && pTokenSessionImpl->reactorChannelList.count == 0))
				{
					if (preferredHostInProgress)
					{
						if (pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.next == NULL && pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.prev == NULL)
							rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink);

						if (pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated == RSSL_FALSE)
						{
							RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
						}

						RTR_ATOMIC_SET(pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
					}
					else
					{
						if (pReactorChannel->pCurrentTokenSession->tokenSessionLink.next == NULL && pReactorChannel->pCurrentTokenSession->tokenSessionLink.prev == NULL)
							rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pCurrentTokenSession->tokenSessionLink);

						if (pReactorChannel->pCurrentTokenSession->hasBeenActivated == RSSL_FALSE)
						{
							RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
						}
						RTR_ATOMIC_SET(pReactorChannel->pCurrentTokenSession->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
					}
				}

				notifySensitiveInfoReq(pTokenSessionImpl, pReactorWorker);
			}

			return RSSL_RET_SUCCESS;
		}
		else
		{
			RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);

			/* Checks to ensure that the access token is still valid before establishing the connection */
			if (pTokenSessionImpl->lastTokenUpdatedTime == 0)
			{
				return RSSL_RET_SUCCESS;
			}

			/* Add the channel to the token session for V1, or V2 if there isn't any other channel in the token session's channel list */
			if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 || (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2 && pTokenSessionImpl->reactorChannelList.count == 0))
			{
				if(preferredHostInProgress)
				{
					if (pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.next == NULL && pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.prev == NULL)
						rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink);

					if (pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated == RSSL_FALSE)
					{
						RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
					}

					RTR_ATOMIC_SET(pReactorChannel->pPreferredHostTokenSesion->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
				}
				else
				{
					if (pReactorChannel->pCurrentTokenSession->tokenSessionLink.next == NULL && pReactorChannel->pCurrentTokenSession->tokenSessionLink.prev == NULL)
						rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannel->pCurrentTokenSession->tokenSessionLink);

					if (pReactorChannel->pCurrentTokenSession->hasBeenActivated == RSSL_FALSE)
					{
						RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
					}
					RTR_ATOMIC_SET(pReactorChannel->pCurrentTokenSession->hasBeenActivated, RSSL_TRUE); /* Ensure that this flag is set when the channel is added from recovering the connection */
				}
			}
		}

		if ((!pReactorConnectInfoImpl->userSetConnectionInfo && pReactorConnectInfoImpl->base.serviceDiscoveryRetryCount != 0
			&& (pReactorConnectInfoImpl->reconnectEndpointAttemptCount % pReactorConnectInfoImpl->base.serviceDiscoveryRetryCount == 0)) ||
			((!pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address || !(*pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address)) &&
			(!pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName || !(*pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName))))
		{	/* Get host name and port for RDP service discovery */
			RsslBuffer rsslBuffer = RSSL_INIT_BUFFER;
			RsslQueueLink* pLink = NULL;
			RsslError rsslError;
			RsslReactorDiscoveryTransportProtocol transport = RSSL_RD_TP_INIT;
			RsslRestRequestArgs* pRestRequestArgs;

			switch (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionType)
			{
			case RSSL_CONN_TYPE_ENCRYPTED:
			{
				if (pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol == RSSL_CONN_TYPE_SOCKET)
				{
					transport = RSSL_RD_TP_TCP;
				}
				else if (pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol == RSSL_CONN_TYPE_WEBSOCKET)
				{
					transport = RSSL_RD_TP_WEBSOCKET;
				}
				else
				{
					rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_INVALID_ARGUMENT, __FILE__, __LINE__,
						"Invalid encrypted protocol type(%d) for requesting RDP service discovery.", pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol);

					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_INVALID_CONNECTION_TYPE;

					/* Notify error back to the application via the channel event */
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}

					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
					return RSSL_RET_SUCCESS;
				}

				break;
			}
			default:

				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_INVALID_ARGUMENT, __FILE__, __LINE__,
					"Invalid connection type(%d) for requesting RDP service discovery.",
					pReactorConnectInfoImpl->base.rsslConnectOptions.connectionType);

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_INVALID_CONNECTION_TYPE;

				/* Notify error back to the application via the channel event */
				if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					return RSSL_RET_FAILURE;
				}

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
				return RSSL_RET_SUCCESS;
			}

			/* Keeps the transport protocol value for subsequence request for HTTP error handling */
			pReactorConnectInfoImpl->transportProtocol = transport;

			rsslClearBuffer(&rsslBuffer);
			if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorImpl, &pReactorChannel->pParentReactor->serviceDiscoveryURL,
				pReactorConnectInfoImpl->transportProtocol, RSSL_RD_DP_INIT, &pTokenSessionImpl->tokenInformation.tokenType,
				&pTokenSessionImpl->tokenInformation.accessToken,
				&rsslBuffer, pReactorChannel, &pReactorChannel->channelWorkerCerr)) == 0)
			{
				/* Notify error back to the application via the channel event */
				if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					free(rsslBuffer.data);
					return RSSL_RET_FAILURE;
				}

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
				free(rsslBuffer.data);
				return RSSL_RET_SUCCESS;
			}

			if (pTokenSessionImpl->rsslServiceDiscoveryRespBuffer.data == 0)
			{
				pTokenSessionImpl->rsslServiceDiscoveryRespBuffer.length = RSSL_REST_INIT_SVC_DIS_BUF_SIZE;
				pTokenSessionImpl->rsslServiceDiscoveryRespBuffer.data = (char*)malloc(pTokenSessionImpl->rsslServiceDiscoveryRespBuffer.length);

				if (pTokenSessionImpl->rsslServiceDiscoveryRespBuffer.data == 0)
				{
					rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
						"Failed to allocate memory for service discovery response buffer.");

					/* Notify error back to the application via the channel event */
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						free(pRestRequestArgs);
						free(rsslBuffer.data);
						return RSSL_RET_FAILURE;
					}

					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
					free(pRestRequestArgs);
					free(rsslBuffer.data);
					return RSSL_RET_SUCCESS;
				}
			}

			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY;

			_assignConnectionArgsToRequestArgs(&pReactorConnectInfoImpl->base.rsslConnectOptions,
				&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

			if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
				(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslError);

			if ((pReactorChannel->pRestHandle = rsslRestClientNonBlockingRequest(pReactorChannel->pParentReactor->pRestClient, pRestRequestArgs,
				rsslRestServiceDiscoveryResponseCallback,
				rsslRestErrorCallback,
				&pTokenSessionImpl->rsslServiceDiscoveryRespBuffer, &rsslError)) == 0)
			{
				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
			}

			free(pRestRequestArgs);
			free(rsslBuffer.data);

			if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE)
			{
				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
					"Failed to send the REST request. Text: %s", rsslError.text);

				/* Notify error back to the application via the channel event */
				if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					return RSSL_RET_FAILURE;
				}
			}
		}
		else
		{
			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_RECEIVED_AUTH_TOKEN;

			/* This is connection recovery after the previous connection is closed */
			if (pRsslChannel == NULL)
			{
				if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
				{
					pReactorChannel->isInitialChannelConnect = RSSL_FALSE;
				}

				if (!(pRsslChannel = rsslConnect((&pReactorConnectInfoImpl->base.rsslConnectOptions), &pReactorChannel->channelWorkerCerr.rsslError)))
				{
					if (!preferredHostInProgress)
					{
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(
							pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							return RSSL_RET_FAILURE;
						}
					}
					else
					{
						/* Only set an error about failure on connect to the preferred host. */
						/* The current non-preferred channel continue to work. */
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							return RSSL_RET_FAILURE;
						}
					}
				}
				else
				{
					RsslRet ret = RSSL_RET_SUCCESS;

					if (!preferredHostInProgress)
					{
						pReactorChannel->reactorChannel.pRsslChannel = pRsslChannel;

						/* Reset channel statistics as the new connection is established */
						if (pReactorChannel->pChannelStatistic)
						{
							rsslClearReactorChannelStatistic(pReactorChannel->pChannelStatistic);
						}

						/* Set debug callback usage here. */
						if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
						{
							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							{
								return RSSL_RET_FAILURE;
							}
							return RSSL_RET_SUCCESS;
						}

						pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT;
					}
					else
					{
						pReactorChannel->pRsslPreferredHostChannel = pRsslChannel;

						/* Set debug callback usage here. */
						if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
						{
							/* Only set an error about failure on connect to the preferred host. */
							/* The current non-preferred channel continue to work. */
							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							{
								return RSSL_RET_FAILURE;
							}
							return RSSL_RET_SUCCESS;
						}
					}

					pReactorChannel->initializationTimeout = pReactorConnectInfoImpl->base.initializationTimeout;
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerProcessNewChannel(pReactorChannel->pParentReactor, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))

					{
						return RSSL_RET_FAILURE;
					}
				}
			}
		}
	}
	else
	{
		/* Create an event to submit the original login message when it is changed */
		/* When the preferred host is initializing, the event will be delayed to channel open and switch over */
		if (preferredHostInProgress == RSSL_FALSE && pReactorChannel->pWatchlist && submitOriginalCredential)
		{
			RsslReactorTokenMgntEvent* pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->pParentReactor->reactorEventQueue);

			rsslClearReactorTokenMgntEvent(pEvent);
			pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_SUBMIT_LOGIN_MSG_NEW_CONNECTION;

			pEvent->pReactorChannel = &pReactorChannel->reactorChannel;
			pEvent->pAuthTokenEventCallback = pReactorConnectInfoImpl->base.pAuthTokenEventCallback;

			if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
				== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				return RSSL_RET_FAILURE;
		}

		pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_DONE;

		if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
		{
			pReactorChannel->isInitialChannelConnect = RSSL_FALSE;
		}

		if (!(pRsslChannel = rsslConnect(&(pReactorConnectInfoImpl->base.rsslConnectOptions), &pReactorChannel->channelWorkerCerr.rsslError)))
		{
			if (!preferredHostInProgress)
			{
				if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					return RSSL_RET_FAILURE;
				}
			}
			else
			{
				/* Only set an error about failure on connect to the preferred host. */
				/* The current non-preferred channel continue to work. */
				if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					return RSSL_RET_FAILURE;
				}
			}
		}
		else
		{
			if (!preferredHostInProgress)
			{
				pReactorChannel->reactorChannel.pRsslChannel = pRsslChannel;

				/* Reset channel statistics as the new connection is established */
				if (pReactorChannel->pChannelStatistic)
				{
					rsslClearReactorChannelStatistic(pReactorChannel->pChannelStatistic);
				}

				/* Set debug callback usage here. */
				if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
				{
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
					return RSSL_RET_SUCCESS;
				}

				pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT;
			}
			else
			{
				pReactorChannel->pRsslPreferredHostChannel = pRsslChannel;

				/* Set debug callback usage here. */
				if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
				{
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
					return RSSL_RET_SUCCESS;
				}
			}

			pReactorChannel->initializationTimeout = pReactorConnectInfoImpl->base.initializationTimeout;
			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerProcessNewChannel(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				return RSSL_RET_FAILURE;
		}
	}

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerProcessChannelOpened(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel)
{
	if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER
		&& pReactorChannel->pWatchlist
		&& pReactorChannel->channelRole.ommConsumerRole.watchlistOptions.channelOpenCallback)
	{
		RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

		/* Send channel opened event. */
		RsslReactorChannelEventImpl *pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);

		rsslClearReactorChannelEventImpl(pEvent);
		pEvent->channelEvent.channelEventType = RSSL_RC_CET_CHANNEL_OPENED;
		pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
		if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			return RSSL_RET_FAILURE;
	}

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerProcessChannelUp(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel)
{
	RsslReactorChannelEventImpl *pEvent = NULL;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslBool preferredHostInProgress = RSSL_FALSE;
	RsslNotifierEvent *pNotifierEvent = pReactorChannel->pWorkerNotifierEvent;

	RsslReactorConnectInfoImpl* pReactorConnectInfoImpl;
	RsslReactorTokenChannelInfo* pReactorTokenChannelInfo;
	// Make sure that this isn't an accepted channel on a server 
	if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER && pReactorChannel->reactorChannel.pRsslServer == NULL)
	{
		// This has been triggered as either a timeout or as a function call.
		if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions
			&& pReactorChannel->connectingToPreferredHost)
		{
			/* Fallback to the preferred host was initiated */
			preferredHostInProgress = RSSL_TRUE;
		}

		// Set the current set of connection info and notifiers
		if (preferredHostInProgress == RSSL_TRUE)
		{
			pReactorConnectInfoImpl = pReactorChannel->preferredHostConnectionOpts;
			pReactorTokenChannelInfo = pReactorChannel->pPreferredHostTokenSesion;
			pNotifierEvent = pReactorChannel->pWorkerPreferredHostNotifierEvent;
		}
		else
		{
			pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;
			pReactorTokenChannelInfo = pReactorChannel->pCurrentTokenSession;
			pNotifierEvent = pReactorChannel->pWorkerNotifierEvent;
		}

		/* Notify the current token information from the token session */
		if (pReactorConnectInfoImpl->base.enableSessionManagement && pReactorTokenChannelInfo->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
		{
			// For V1, if we're in preferred host, update the cached preferred host login request, but do not send the event.  This will be sent later on.
			if (preferredHostInProgress == RSSL_TRUE)
			{
				RSSL_MUTEX_LOCK(&pReactorTokenChannelInfo->pSessionImpl->accessTokenMutex);
				pReactorChannel->pPreferredHostLoginRequest->userName = pReactorTokenChannelInfo->pSessionImpl->tokenInformation.accessToken;
				pReactorChannel->pPreferredHostLoginRequest->userNameType = RDM_LOGIN_USER_AUTHN_TOKEN;

				pReactorChannel->pPreferredHostLoginRequest->flags |= RDM_LG_RQF_HAS_USERNAME_TYPE;

				pReactorChannel->pPreferredHostLoginRequest->flags &= (~RDM_LG_RQF_HAS_PASSWORD);
				RSSL_MUTEX_UNLOCK(&pReactorTokenChannelInfo->pSessionImpl->accessTokenMutex);
			}
			else
			{
				if (!pReactorConnectInfoImpl->sendInitialAuthTokenInfo || pReactorConnectInfoImpl->lastTokenUpdatedTime != pReactorTokenChannelInfo->pSessionImpl->lastTokenUpdatedTime)
				{
					RsslReactorTokenMgntEvent* pEventTokenMgntEvent;
					pReactorConnectInfoImpl->lastTokenUpdatedTime = pReactorTokenChannelInfo->pSessionImpl->lastTokenUpdatedTime;

					pEventTokenMgntEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
					rsslClearReactorTokenMgntEvent(pEventTokenMgntEvent);

					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_RECEIVED_AUTH_TOKEN;
					pEventTokenMgntEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE;
					pEventTokenMgntEvent->pReactorChannel = &pReactorChannel->reactorChannel;
					pEventTokenMgntEvent->pAuthTokenEventCallback = pReactorConnectInfoImpl->base.pAuthTokenEventCallback;
					pEventTokenMgntEvent->pTokenSessionImpl = pReactorTokenChannelInfo->pSessionImpl;

					/* This is used by V1 to indicate that the initial access token is sent. */
					pReactorConnectInfoImpl->sendInitialAuthTokenInfo = RSSL_TRUE;

					if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEventTokenMgntEvent)
						== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
				}
			}
		}/* For V2, always update the access token from the current token session. */
		else if (pReactorConnectInfoImpl->base.enableSessionManagement && pReactorTokenChannelInfo->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2)
		{
			/* Update the login request only when users specified to send initial login request after the connection is recovered. */
			if (pReactorChannel->channelRole.base.roleType == RSSL_RC_RT_OMM_CONSUMER && pReactorChannel->channelRole.ommConsumerRole.pLoginRequest)
			{
				if (preferredHostInProgress == RSSL_TRUE)
				{
					pReactorChannel->pPreferredHostLoginRequest->userName = pReactorTokenChannelInfo->pSessionImpl->tokenInformation.accessToken;
					pReactorChannel->pPreferredHostLoginRequest->flags |= RDM_LG_RQF_HAS_USERNAME_TYPE;
					pReactorChannel->pPreferredHostLoginRequest->userNameType = RDM_LOGIN_USER_AUTHN_TOKEN;
				}
				else
				{
					// Update the login and send it to the reactor thread.  This will ensure that the watchlist gets it's login updated.
					RsslReactorTokenMgntEvent* pEventTokenMgntEvent;

					pReactorChannel->channelRole.ommConsumerRole.pLoginRequest->userName = pReactorTokenChannelInfo->pSessionImpl->tokenInformation.accessToken;
					pReactorChannel->channelRole.ommConsumerRole.pLoginRequest->flags |= RDM_LG_RQF_HAS_USERNAME_TYPE;
					pReactorChannel->channelRole.ommConsumerRole.pLoginRequest->userNameType = RDM_LOGIN_USER_AUTHN_TOKEN;

					pEventTokenMgntEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
					rsslClearReactorTokenMgntEvent(pEventTokenMgntEvent);

					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_RECEIVED_AUTH_TOKEN;
					pEventTokenMgntEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE;
					pEventTokenMgntEvent->pReactorChannel = &pReactorChannel->reactorChannel;
					pEventTokenMgntEvent->pTokenSessionImpl = pReactorTokenChannelInfo->pSessionImpl;

					if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEventTokenMgntEvent)
						== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
				}
			}
		}

		// Swap the token sessions here.
		if (preferredHostInProgress == RSSL_TRUE && pReactorChannel->pPreferredHostTokenSesion != NULL)
		{
			/* Swap out the token session now so we don't send any additional info */
			/* Removes the channel from the token session if this is V1 and not the same as the preferred host token session. */
			if (pReactorChannel->pCurrentTokenSession != NULL && pReactorChannel->pCurrentTokenSession != pReactorChannel->pPreferredHostTokenSesion && pReactorChannel->pCurrentTokenSession->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
			{
				if (pReactorChannel->pCurrentTokenSession->tokenSessionLink.next != NULL && pReactorChannel->pCurrentTokenSession->tokenSessionLink.prev != NULL)
				{
					rsslQueueRemoveLink(&pReactorChannel->pCurrentTokenSession->pSessionImpl->reactorChannelList, &pReactorChannel->pCurrentTokenSession->tokenSessionLink);
				}
			}

			pReactorChannel->pCurrentTokenSession = pReactorChannel->pPreferredHostTokenSesion;
			pReactorChannel->pPreferredHostTokenSesion = NULL;
		}
	}

	pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);

	/* Initialization succeeded. Send channel up event. */

	/* Remove read fd -- from now on the worker thread should mainly handle flushing */
	rsslNotifierUnregisterRead(pReactorWorker->pNotifier, pNotifierEvent);
	rsslNotifierUnregisterWrite(pReactorWorker->pNotifier, pNotifierEvent);
	
	// This needs to be set before calling the user back.  In the preferred host case, this will get updated at a later point.
	if (preferredHostInProgress == RSSL_FALSE)
	{
		_reactorWorkerMoveChannel(&pReactorWorker->activeChannels, pReactorChannel);

		_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->reactorChannel.pRsslChannel->pingTimeout * 1000 * pingIntervalFactor));
		pReactorChannel->lastPingSentMs = pReactorWorker->lastRecordedTimeMs;

		/* Copy RsslChannel parameters */
		pReactorChannel->reactorChannel.socketId = pReactorChannel->reactorChannel.pRsslChannel->socketId;
		pReactorChannel->reactorChannel.oldSocketId = pReactorChannel->reactorChannel.pRsslChannel->oldSocketId;
		pReactorChannel->reactorChannel.majorVersion = pReactorChannel->reactorChannel.pRsslChannel->majorVersion;
		pReactorChannel->reactorChannel.minorVersion = pReactorChannel->reactorChannel.pRsslChannel->minorVersion;
		pReactorChannel->reactorChannel.protocolType = pReactorChannel->reactorChannel.pRsslChannel->protocolType;

		// Calculate the next wakeup time.
		pReactorChannel->preferredHostNextReconnectMs =
			getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);
		if (pReactorChannel->preferredHostNextReconnectMs > 0)
		{
			_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
		}
	}

	/* Preferred Host update state, only if we're not in a preferred host reconnection state. */
	if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions && preferredHostInProgress == RSSL_FALSE)
	{
		_reactorWorkerPreferredHostResetState(pReactorImpl, pReactorChannel);
		/* Calculate the new time to switch over to the preferred host if necessary. */
		_reactorWorkerPreferredHostProcessComplete(pReactorImpl, pReactorChannel);
	}

	rsslClearReactorChannelEventImpl(pEvent);
	if (preferredHostInProgress == RSSL_TRUE)
	{
		// Clear out the notifiers
		if (pReactorChannel->reactorChannel.pRsslChannel != NULL)
		{
			// Make sure descriptors are cleared for the old notifier.  This will be re-set when everything completed in the RSSL_RCIMPL_CET_PREFERRED_HOST_SWITCHOVER_COMPLETE event.
			if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
			{
				rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
					"Failed to remove channel from notifier.");
				return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_RET_FAILURE);
			}
		}

		// Clear out the preferred host notifier.
		if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerPreferredHostNotifierEvent) < 0)
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to remove channel from notifier.");
			return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_RET_FAILURE);
		}

		pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RCIMPL_CET_PREFERRED_HOST_RECONNECT_COMPLETE;

		// This is needed for failure conditions.
		pReactorChannel->sentReconnectCompleteEvent = RSSL_TRUE;
	}
	else
	{
		pEvent->channelEvent.channelEventType = RSSL_RC_CET_CHANNEL_UP;

		// Set the next reconnect should be fallback here to make sure that we attempt this again when it goes down when the preferred host is enabled for the connection list.
		pReactorChannel->nextReconnectShouldBeFallback = RSSL_TRUE;
	}
	pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		return RSSL_RET_FAILURE;

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerPreferredHostProcessComplete(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel)
{
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;

	/* Checks whether to perform a fallback when a detection time is specified. */
	if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions == RSSL_TRUE)
	{
		/* Calculate the new time to switch over to the preferred host if necessary. */
		pReactorChannel->preferredHostNextReconnectMs =
			getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);

		if (isReactorDebugLevelEnabled(pReactorImpl, RSSL_RC_DEBUG_LEVEL_CONNECTION))
		{
			char debugtext[128];
			RsslInt64 timeout = 0;
			if (pReactorChannel->preferredHostNextReconnectMs != 0)
			{
				timeout = (pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs);
			}
			snprintf(debugtext, 128, "ChannelUp. Preferred Host timeout calculated: %lld (milliseconds).", timeout);
			_writeDebugInfoFallbackToPreferredHost(pReactorImpl, pReactorChannel, debugtext, &pReactorWorker->workerCerr);
		}

		if (pReactorChannel->preferredHostNextReconnectMs > 0)
		{
			_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
		}

	}
	return RSSL_RET_SUCCESS;
}


RsslRet _reactorWorkerPreferredHostResetState(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel)
{
	/* Reset Preferred host implementation state. */
	pReactorChannel->pRsslPreferredHostChannel = NULL;

	pReactorChannel->connectingToPreferredHost = RSSL_FALSE;
	pReactorChannel->sentReconnectCompleteEvent = RSSL_FALSE;
	pReactorChannel->preferredHostConnectionOpts = NULL;

	if (pReactorChannel->pPreferredHostTokenSesion != NULL && pReactorChannel->pPreferredHostTokenSesion != pReactorChannel->pCurrentTokenSession)
	{
		// Reset the token session only if it's not the same as the current token session on the channel.
		if (pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.next != NULL && pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink.prev != NULL)
		{
			rsslQueueRemoveLink(&pReactorChannel->pPreferredHostTokenSesion->pSessionImpl->reactorChannelList, &pReactorChannel->pPreferredHostTokenSesion->tokenSessionLink);
		}
	}

	pReactorChannel->pPreferredHostTokenSesion = NULL;

	pReactorChannel->preferredHostNextReconnectMs = 0;

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerPreferredHostHandleChannelFailure(RsslReactorImpl* pReactorImpl, RsslReactorChannelImpl* pReactorChannel)
{
	/* Only set an error about failure on connect to the preferred host. */
	/* The current non-preferred channel continue to work. */
	char debugtext[1320];
	RsslError* pRsslError = &pReactorChannel->channelWorkerCerr.rsslError;
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorChannelEventImpl* pEvent = NULL;


	rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Preferred host connection failed. Error text: %s", pRsslError->text);

	snprintf(debugtext, sizeof(debugtext), "Preferred Host failed. rsslErrorId=%d, sysErr=%d, text=%s.",
		pRsslError->rsslErrorId, pRsslError->sysError, pRsslError->text);
	_writeDebugInfoFallbackToPreferredHost(pReactorImpl, pReactorChannel, debugtext, &pReactorWorker->workerCerr);

	if (pReactorChannel->pRsslPreferredHostChannel != 0 &&
		pReactorChannel->pRsslPreferredHostChannel->socketId != REACTOR_INVALID_SOCKET)
	{
		if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerPreferredHostNotifierEvent) < 0)
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to remove preferred channel from notifier.");
			return RSSL_RET_FAILURE;
		}
	}
	// Close the channel, the pointer will be cleared in the clear call below.
	if (pReactorChannel->pRsslPreferredHostChannel)
	{
		rsslCloseChannel(pReactorChannel->pRsslPreferredHostChannel, pRsslError);
	}

	/* Reset Preferred host state */
	_reactorWorkerPreferredHostResetState(pReactorImpl, pReactorChannel);
	/* Calculate the new time to switch over to the preferred host if necessary. */
	_reactorWorkerPreferredHostProcessComplete(pReactorImpl, pReactorChannel);

	pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
	rsslClearReactorChannelEventImpl(pEvent);
	pEvent->channelEvent.channelEventType = RSSL_RC_CET_PREFERRED_HOST_COMPLETE;
	pEvent->channelEvent.pError = &pReactorChannel->channelWorkerCerr;

	pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorChannel->channelWorkerCerr))
		return RSSL_RET_FAILURE;

	// If there is not an RSSL channel, that indicates that the previous connection has failed during the preferred host operation, so move the channel back to the reconnecting queue.
	// On the reactor side, this should have already been handled in dispatch/submit with the user called back with DOWN_RECONNECTING, and the appropriate queue moves done.
	// So queue up a DOWN_RECONNECTING event for the worker to properly handle everything.
	if(pReactorChannel->reactorChannel.pRsslChannel == NULL)
	{
		RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorWorker.workerQueue);

		rsslClearReactorChannelEventImpl(pEvent);
		pEvent->channelEvent.channelEventType = RSSL_RC_CET_CHANNEL_DOWN_RECONNECTING;
		pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
		if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorWorker.workerQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE,& pReactorChannel->channelWorkerCerr))
			return RSSL_RET_FAILURE;
	}
	else
	{
		// re-set the channel state and move the channel back to the active channels.
		pReactorChannel->channelSetupState = RSSL_RC_CHST_READY;
		_reactorWorkerMoveChannel(&pReactorImpl->reactorWorker.activeChannels, pReactorChannel);
	}

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerHandleChannelFailure(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel, RsslErrorInfo *pError)
{
	RsslReactorChannelEventImpl *pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	/* Need to indicate if the worker was attempting to connect or initialize the channel. */
	RsslBool isConnectFailure = (pReactorChannel->workerParentList == &pReactorWorker->initializingChannels || pReactorChannel->workerParentList == &pReactorWorker->reconnectingChannels);

	if (pReactorChannel == NULL)
	{
		rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Reactor channel is not set.");
		return RSSL_RET_FAILURE;
	}

	if(pReactorChannel->reactorChannel.pRsslChannel != 0 &&
	   pReactorChannel->reactorChannel.pRsslChannel->socketId != REACTOR_INVALID_SOCKET)
	{
		if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
					"Failed to remove channel from notifier.");
			return RSSL_RET_FAILURE;
		}
	}

	/* The RsslReactorChannelImpl must not be moved to RsslReactorWorker.inactiveChannels when the channel is closed by the users as it will be returned to the 
	channel pool of RsslReactorImpl for reusing later. */  
	if (pReactorChannel->workerParentList != NULL)
	{
		_reactorWorkerMoveChannel(&pReactorImpl->reactorWorker.inactiveChannels, pReactorChannel);
	}

	if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
	{
		pReactorChannel->reconnectAttemptLimit = 0;
	}

	rsslClearReactorChannelEventImpl(pEvent);

	pEvent->channelEvent.channelEventType = RSSL_RC_CET_CHANNEL_DOWN;
	pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
	pEvent->channelEvent.pError = pError;
	pEvent->isConnectFailure = isConnectFailure;

	_reactorWorkerCalculateNextTimeout(pReactorImpl, defaultSelectTimeoutMs);

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		return RSSL_RET_FAILURE;

	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerSendFlushComplete(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel)
{
	/* Signal reactor that worker is done flushing */
	RsslReactorFlushEvent *pEvent = (RsslReactorFlushEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	rsslInitFlushEvent(pEvent);
	pEvent->pReactorChannel = (RsslReactorChannel*)pReactorChannel;
	pEvent->flushEventType = RSSL_RCIMPL_FET_FLUSH_DONE;
	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		return RSSL_RET_FAILURE;
	return RSSL_RET_SUCCESS;
}

RsslRet _reactorWorkerSendTimerExpired(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel, RsslInt64 currentTime)
{
	RsslReactorTimerEvent *pEvent = (RsslReactorTimerEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	rsslInitTimerEvent(pEvent);
	pEvent->pReactorChannel = (RsslReactorChannel*)pReactorChannel;
	pEvent->expireTime = currentTime;
	pReactorChannel->nextExpireTime = RCIMPL_TIMER_UNSET;
	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		return RSSL_RET_FAILURE;
	return RSSL_RET_SUCCESS;
}

static void _reactorWorkerCalculateNextTimeout(RsslReactorImpl *pReactorImpl, RsslUInt32 newTimeoutMicroSeconds)
{
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	if (newTimeoutMicroSeconds < pReactorWorker->sleepTimeMs)
		pReactorWorker->sleepTimeMs = newTimeoutMicroSeconds;
}

void _reactorWorkerMoveChannel(RsslQueue *pNewList, RsslReactorChannelImpl *pReactorChannel)
{ 
	if (pReactorChannel->workerParentList)
	{
		rsslQueueRemoveLink(pReactorChannel->workerParentList, &pReactorChannel->workerLink);
		rsslInitQueueLink(&pReactorChannel->workerLink);
	}

	pReactorChannel->workerParentList = pNewList; 

	if (pNewList)
		rsslQueueAddLinkToBack(pNewList, &pReactorChannel->workerLink);
}

RSSL_THREAD_DECLARE(runReactorWorker, pArg)
{
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)pArg;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorEventQueue *pEventQueue = &pReactorWorker->workerQueue;

#if !defined(_WIN32)
	pthread_setname_np(pthread_self(), pReactorWorker->nameReactorWorker);
#endif
	pReactorWorker->sleepTimeMs = 3000;

#ifndef NO_ETA_CPU_BIND
	/* Bind cpu for the worker thread. */
	if (pReactorWorker->cpuBindWorkerThread.length > 0 && pReactorWorker->cpuBindWorkerThread.data != NULL)
	{
		if (rsslBindThread(pReactorWorker->cpuBindWorkerThread.data, &pReactorWorker->workerCerr) != RSSL_RET_SUCCESS)
		{
			/* Indicates the worker thread is started. */
			/* So the _reactorWorkerCleanupReactor() function can cleanup resources related to the worker thread properly. */
			pReactorImpl->rsslWorkerStarted = RSSL_TRUE;
			RTR_ATOMIC_SET(pReactorWorker->threadStarted, RSSL_REACTOR_WORKER_THREAD_ERROR);
			return RSSL_THREAD_RETURN();
		}
	}
#endif

	RTR_ATOMIC_SET(pReactorWorker->threadStarted, RSSL_REACTOR_WORKER_THREAD_STARTED);

	while (1)
	{
		RsslRet ret;
		RsslReactorChannelImpl *pReactorChannel;
		RsslRestHandle *pRestHandle;
		RsslQueueLink *pLink;

		ret = rsslNotifierWait(pReactorWorker->pNotifier, pReactorWorker->sleepTimeMs * 1000);

		pReactorWorker->lastRecordedTimeMs = getCurrentTimeMs(pReactorImpl->ticksPerMsec);
		pReactorWorker->sleepTimeMs = defaultSelectTimeoutMs;

		if (ret > 0)
		{
			int i;

			for (i = 0; i < pReactorWorker->pNotifier->notifiedEventCount; ++i)
			{
				RsslNotifierEvent *pNotifierEvent = pReactorWorker->pNotifier->notifiedEvents[i];
				void *object = rsslNotifierEventGetObject(pNotifierEvent);
				if (object == &pReactorWorker->workerQueue)
				{
					RsslReactorEventImpl *pEvent;
					/* Message in event queue */
					if ((pEvent = rsslReactorEventQueueGet(pEventQueue, pReactorImpl->maxEventsInPool, &ret)))
					{
						switch(pEvent->base.eventType)
						{
							case RSSL_RCIMPL_ET_CHANNEL:
								{
									RsslReactorChannelEventImpl *pConnEvent = &pEvent->channelEventImpl;
									pReactorChannel = (RsslReactorChannelImpl*)pConnEvent->channelEvent.pReactorChannel;

									switch((int)pConnEvent->channelEvent.channelEventType)
									{
										case RSSL_RCIMPL_CET_NEW_CHANNEL:
											{
												if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerProcessNewChannel(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
												break;
											}
										case RSSL_RC_CET_CHANNEL_DOWN:
											{
												if(pReactorChannel->reactorChannel.pRsslChannel != 0)
												{
													/* Make sure descriptors are cleared */
													if (pReactorChannel->reactorChannel.pRsslChannel->socketId != REACTOR_INVALID_SOCKET)
													{
														if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
														{
															rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
																	"Failed to remove channel from notifier.");
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}
													}
												}

												/* Remove channel from worker's list */
												_reactorWorkerMoveChannel(&pReactorWorker->inactiveChannels, pReactorChannel);
												pReactorChannel->lastPingSentMs = 0;

												break;
											}
										case RSSL_RC_CET_CHANNEL_DOWN_RECONNECTING:
											{
												// Only do this if the preferred host operation is prior to sending the RECONNECT_COMPLETE event to the main reactor.
												if (pReactorChannel->connectingToPreferredHost == RSSL_TRUE && pReactorChannel->sentReconnectCompleteEvent == RSSL_TRUE)
												{
													break;
												}

												if(pReactorChannel->reactorChannel.pRsslChannel != 0)
												{
													/* Make sure descriptors are cleared */
													if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
													{
														rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
																"Failed to remove channel from notifier.");
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}

													pReactorChannel->reactorChannel.socketId = (RsslSocket)REACTOR_INVALID_SOCKET;

													/* Close the channel */
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->reactorChannel.pRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
													pReactorChannel->reactorChannel.pRsslChannel = 0;
												}

												// Only do this if we're not in a preferred host operation.
												// If we are, the channel should already be in the reconnecting or initializing worker queues
												if (pReactorChannel->connectingToPreferredHost == RSSL_FALSE)
												{
													_reactorWorkerMoveChannel(&pReactorImpl->reactorWorker.reconnectingChannels, pReactorChannel);
													pReactorChannel->lastPingSentMs = 0;

													pReactorChannel->channelSetupState = RSSL_RC_CHST_RECONNECTING;

													/* If the channel is using session V2 and has connected, clear out the access token, forcing the reconnection to get a new access token. */
													if (pReactorChannel->hasConnected == RSSL_TRUE)
													{
														if (pReactorChannel->pTokenSessionList != NULL)
														{
															int tokenIter;
															for (tokenIter = 0; tokenIter < pReactorChannel->channelRole.ommConsumerRole.oAuthCredentialCount; tokenIter++)
															{
																if (pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2)
																{
																	rsslClearReactorAuthTokenInfo(&(pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformation));
																	if (pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data != NULL)
																	{
																		free(pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data);
																		pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data = NULL;
																		pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.length = 0;
																	}
																}
															}
														}
														if (pReactorChannel->pCurrentTokenSession != NULL && pReactorChannel->pCurrentTokenSession->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2)
														{
															rsslClearReactorAuthTokenInfo(&(pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformation));
															free(pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.data);
															pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.data = NULL;
															pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.length = 0;
															
														}

														pReactorChannel->hasConnected = RSSL_FALSE;
													}


													if (pReactorChannel->reconnectAttemptCount == 0)
													{
														pReactorChannel->reconnectDelay = pReactorChannel->reconnectMinDelay;

													}
													else
													{
														pReactorChannel->reconnectDelay = 2 * pReactorChannel->reconnectDelay;

														if (pReactorChannel->reconnectDelay > pReactorChannel->reconnectMaxDelay)
															pReactorChannel->reconnectDelay = pReactorChannel->reconnectMaxDelay;
													}

													pReactorChannel->reconnectAttemptCount++;

													pReactorChannel->lastReconnectAttemptMs = pReactorImpl->reactorWorker.lastRecordedTimeMs;

													if (pReactorChannel->connectionOptList)
														(pReactorChannel->currentConnectionOpts->reconnectEndpointAttemptCount)++;

													_reactorWorkerCalculateNextTimeout(pReactorImpl, pReactorChannel->reconnectDelay);
												}

												break;

											}
										case RSSL_RCIMPL_CET_CLOSE_CHANNEL:
											{
												RsslReactorChannelEventImpl *pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
												RsslRet ret;

												if (pReactorChannel->workerParentList != &pReactorWorker->inactiveChannels)
												{
													if (pReactorChannel->reactorChannel.pRsslChannel != NULL)
													{
														/* Make sure descriptors are cleared */
														if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
														{
															rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
																"Failed to remove channel from notifier.");
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}
													}

													if (pReactorChannel->pRsslPreferredHostChannel != NULL)
													{
														/* Make sure descriptors are cleared */
														if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerPreferredHostNotifierEvent) < 0)
														{
															rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
																"Failed to remove channel from notifier.");
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}
													}
												}

												/* Close RSSL channel if present. */
												if (pReactorChannel->reactorChannel.pRsslChannel && !pReactorChannel->isRsslChannelClosed)
												{
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->reactorChannel.pRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
												}

												if (pReactorChannel->oldRsslChannel)
												{
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->oldRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
													pReactorChannel->oldRsslChannel = NULL;
												}

												/* Close the preferred host channel if present. */
												if (pReactorChannel->pRsslPreferredHostChannel)
												{
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->pRsslPreferredHostChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
													pReactorChannel->pRsslPreferredHostChannel = NULL;
												}

												if (pReactorChannel->pWarmStandByHandlerImpl)
												{
													RSSL_MUTEX_LOCK(&pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerMutex);
													if (pReactorChannel->warmstandbyChannelLink.next != NULL && pReactorChannel->warmstandbyChannelLink.prev != NULL)
													{
														rsslQueueRemoveLink(&pReactorChannel->pWarmStandByHandlerImpl->rsslChannelQueue, &pReactorChannel->warmstandbyChannelLink);
													}
													RSSL_MUTEX_UNLOCK(&pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerMutex);
												}

												/* Unregister the channel for the token session */
												if (_UnregisterTokenSessionList(pReactorChannel, pReactorImpl) != RSSL_RET_SUCCESS)
												{
													return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
												}

												/* Close the existing the REST request if any */
												if (pReactorChannel->pRestHandle)
												{
													RsslRestHandle *pRestHandle = pReactorChannel->pRestHandle;
													pReactorChannel->pRestHandle = NULL;
													if (rsslRestCloseHandle(pRestHandle, &pReactorWorker->workerCerr.rsslError) != RSSL_RET_SUCCESS)
													{
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
												}

												/* Free copied RDMMsgs and any allocated credential information */
												_reactorWorkerFreeChannelRDMMsgs(pReactorChannel);

												/* Free connection list */
												if(pReactorChannel->connectionOptList)
												{
													_rsslChannelFreeConnectionList(pReactorChannel);
												}

												rsslFreePreferredHostOpts(&pReactorChannel->preferredHostOptions);
												if (pReactorChannel->newPreferredHostOptions != NULL)
												{
													rsslFreePreferredHostOpts(pReactorChannel->newPreferredHostOptions);
													free(pReactorChannel->newPreferredHostOptions);
													pReactorChannel->newPreferredHostOptions = NULL;
												}

												if (pReactorChannel->userName.data)
												{
													free(pReactorChannel->userName.data);
													rsslClearBuffer(&pReactorChannel->userName);
												}

												_reactorWorkerMoveChannel(NULL, pReactorChannel);

												/* Acknowledge that this channel has been closed. */
												rsslClearReactorChannelEventImpl((RsslReactorChannelEventImpl*)pEvent);
												pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RCIMPL_CET_CLOSE_CHANNEL_ACK;
												pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
												pEvent->channelEvent.pError = pConnEvent->channelEvent.pError;
												if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
											}
											break;
										case RSSL_RCIMPL_CET_PREFERRED_HOST_START_FALLBACK:
										{
											RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);

											// Preferred host. Initiate the fallback procedure. 
											// 
											
											/* Send the STARTING_FALLBACK event to the main reactor.  The worker thread does not need to wait for a response. */
											rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_SUCCESS, RSSL_RET_SUCCESS, __FILE__, __LINE__,
												"Preferred Host operation started.");

											rsslClearReactorChannelEventImpl((RsslReactorChannelEventImpl*)pEvent);
											pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RC_CET_PREFERRED_HOST_STARTING_FALLBACK;
											pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
											pEvent->channelEvent.pError = &pReactorChannel->channelWorkerCerr;
											if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
												return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

											// This is like the DOWN_RECONNECTING case in that we move the channel to the worker's reconnection queue, but do not change the channel setup state or close out any of the current info.
											// For WSB, this should only happen to the starting reactor channel, and if we're here, we're falling back to a WSB group, so the only check we need to make is if there is a WSB handler
											if (pReactorChannel->pWarmStandByHandlerImpl != NULL && pReactorChannel->workerParentList != &pReactorWorker->activeChannels)
											{
												// The current starting channel for the wsb group is in reconnection, so close the current rsslChannel(if present)
												if (pReactorChannel->reactorChannel.pRsslChannel != 0)
												{
													/* Make sure descriptors are cleared */
													if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
													{
														rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
															"Failed to remove channel from notifier.");
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}

													pReactorChannel->reactorChannel.socketId = (RsslSocket)REACTOR_INVALID_SOCKET;

													/* Close the channel */
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->reactorChannel.pRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
													pReactorChannel->reactorChannel.pRsslChannel = 0;
												}
											}

											/* If the channel is using session V2 and has connected, clear out the access tokens, forcing the reconnection to get a new access token. */
											if (pReactorChannel->hasConnected == RSSL_TRUE)
											{
												if (pReactorChannel->pTokenSessionList != NULL)
												{
													int tokenIter;
													for (tokenIter = 0; tokenIter < pReactorChannel->channelRole.ommConsumerRole.oAuthCredentialCount; tokenIter++)
													{
														if (pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2)
														{
															rsslClearReactorAuthTokenInfo(&(pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformation));
															if (pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data != NULL)
															{
																free(pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data);
																pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.data = NULL;
																pReactorChannel->pTokenSessionList[tokenIter].pSessionImpl->tokenInformationBuffer.length = 0;
															}
														}
													}
												}
												if (pReactorChannel->pCurrentTokenSession != NULL && pReactorChannel->pCurrentTokenSession->pSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V2)
												{
													rsslClearReactorAuthTokenInfo(&(pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformation));
													free(pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.data);
													pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.data = NULL;
													pReactorChannel->pCurrentTokenSession->pSessionImpl->tokenInformationBuffer.length = 0;

												}
											}

											// move the channel to the worker's reconnection list
											_reactorWorkerMoveChannel(&pReactorImpl->reactorWorker.reconnectingChannels, pReactorChannel);
											// Clear out the reconnect attempt count, and set the next timeout to be immedately following this.
												/* Initiate fallback to the preferred host */
											pReactorChannel->connectingToPreferredHost = RSSL_TRUE;
											pReactorChannel->reconnectAttemptCount = 0;
											pReactorChannel->reconnectDelay = 0;

											pReactorChannel->channelSetupState = RSSL_RC_CHST_RECONNECTING;

											_reactorWorkerCalculateNextTimeout(pReactorImpl, pReactorChannel->reconnectDelay);

											break;
										}
										case RSSL_RCIMPL_CET_PREFERRED_HOST_SWITCHOVER_COMPLETE:
										{
											RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);

											_reactorWorkerMoveChannel(&pReactorWorker->activeChannels, pReactorChannel);


											// Register the new channel to the worker's notifier.
											if (rsslNotifierAddEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent, (int)pReactorChannel->reactorChannel.pRsslChannel->socketId, pReactorChannel) < 0)
											{
												rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
													"Failed to add notifier event for initializing channel.");
												return RSSL_THREAD_RETURN();
											}

											// Close out the old rsslChannel, if present.
											if (pReactorChannel->oldRsslChannel != NULL)
											{
												if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->oldRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
												{
													rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
													return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
												}
											}
											pReactorChannel->oldRsslChannel = NULL;

											pReactorChannel->connectingToPreferredHost = RSSL_FALSE;
											pReactorChannel->sentReconnectCompleteEvent = RSSL_FALSE;

											// Calculate the next ping timeout.
											_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->reactorChannel.pRsslChannel->pingTimeout * 1000 * pingIntervalFactor));
											pReactorChannel->lastPingSentMs = pReactorWorker->lastRecordedTimeMs;

											// If a new set of preferred host options was set by ioctl, handle it here
											if (pReactorChannel->newPreferredHostOptions != NULL)
											{
												RSSL_MUTEX_LOCK(&pReactorChannel->preferredHostCopyMutex);
												_reactorWorkerPreferredHostApplyNewOpts(pReactorChannel, pReactorChannel->newPreferredHostOptions);
												RSSL_MUTEX_UNLOCK(&pReactorChannel->preferredHostCopyMutex);

												// Do not free the deep copied buffer information, just the newPreferredHost pointer, and clear it.
												free(pReactorChannel->newPreferredHostOptions);
												pReactorChannel->newPreferredHostOptions = NULL;
											}

											// Calculate the next wakeup time.
											pReactorChannel->preferredHostNextReconnectMs =
												getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);
											if (pReactorChannel->preferredHostNextReconnectMs > 0)
											{
												_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
											}

											rsslClearReactorChannelEventImpl((RsslReactorChannelEventImpl*)pEvent);
											pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RC_CET_PREFERRED_HOST_COMPLETE;
											pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
											pEvent->channelEvent.pError = &pReactorChannel->channelWorkerCerr;

											rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_SUCCESS, RSSL_RET_SUCCESS, __FILE__, __LINE__,
												"Preferred Host operation complete.");

											if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
												return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

											
											break;
										}
										
										case RSSL_RCIMPL_CET_CLOSE_WARMSTANDBY_CHANNEL:
											{
												RsslReactorWarmStandByHandlerImpl* pReactorWarmStandbyHandlerImpl = pReactorChannel->pWarmStandByHandlerImpl;

												if (pReactorWarmStandbyHandlerImpl)
												{
													RsslReactorWarmStandbyEvent* pEvent = NULL;
													_rsslFreeWarmStandbyHandler(pReactorWarmStandbyHandlerImpl, pReactorWarmStandbyHandlerImpl->warmStandbyGroupCount, RSSL_FALSE);
													pReactorWarmStandbyHandlerImpl->warmStandByHandlerState = RSSL_RWSB_STATE_INACTIVE;

													pEvent = (RsslReactorWarmStandbyEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
													rsslClearReactorWarmStandbyEvent(pEvent);

													pEvent->reactorWarmStandByEventType = RSSL_RCIMPL_WSBET_MOVE_WSB_HANDLER_BACK_TO_POOL;
													pEvent->pReactorWarmStandByHandlerImpl = (void*)pReactorWarmStandbyHandlerImpl;

													if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
												}

												break;
											}
										case RSSL_RCIMPL_CET_CLOSE_RSSL_CHANNEL_ONLY:
											{
												RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
												RsslRet ret;

												if ((pReactorChannel->workerParentList != &pReactorWorker->inactiveChannels) && (pReactorChannel->reactorChannel.pRsslChannel != NULL))
												{
													/* Make sure descriptors are cleared */
													if (rsslNotifierRemoveEvent(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
													{
														rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
															"Failed to remove channel from notifier.");
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
												}

												/* Close RSSL channel if present. */
												if (pReactorChannel->reactorChannel.pRsslChannel)
												{
													if (!RSSL_ERROR_INFO_CHECK((ret = rsslCloseChannel(pReactorChannel->reactorChannel.pRsslChannel, &pReactorWorker->workerCerr.rsslError)) >= RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
												}

												/* Remove channel from the active worker's list */
												_reactorWorkerMoveChannel(&pReactorWorker->inactiveChannels, pReactorChannel);
												pReactorChannel->isRsslChannelClosed = RSSL_TRUE;
												
												break;
											}
										case RSSL_RCIMPL_CET_PREFERRED_HOST_OPTS:
											{
												/* New preferred host options */
												RsslPreferredHostOptions* pRsslPreferredHostOpts = pConnEvent->pRsslPreferredHostOpts;

												// Overwrite any pending newPreferredHostOptions in the pReactorChannel
												if (pReactorChannel->connectingToPreferredHost == RSSL_TRUE)
												{
													// If there's a pending preferred host option here, clear it and set the new one.
													if (pReactorChannel->newPreferredHostOptions != NULL)
													{
														rsslFreePreferredHostOpts(pReactorChannel->newPreferredHostOptions);
														free(pReactorChannel->newPreferredHostOptions);
													}
													pReactorChannel->newPreferredHostOptions = pRsslPreferredHostOpts;

												}
												else
												{
													RSSL_MUTEX_LOCK(&pReactorChannel->preferredHostCopyMutex);
													_reactorWorkerPreferredHostApplyNewOpts(pReactorChannel, pRsslPreferredHostOpts);
													RSSL_MUTEX_UNLOCK(&pReactorChannel->preferredHostCopyMutex);
													// Do not free the deep copied buffer information, just the pRsslPreferredHostOpts pointer.
													free(pRsslPreferredHostOpts);

													// Calculate the next wakeup time.
													pReactorChannel->preferredHostNextReconnectMs =
														getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);
													if (pReactorChannel->preferredHostNextReconnectMs > 0)
													{
														_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
													}
												}
												break;
											}
										default:
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Unknown channel event type %d", pConnEvent->channelEvent.channelEventType);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}

									break;
								}

							case RSSL_RCIMPL_ET_FLUSH:
								{
									RsslReactorFlushEvent *pFlushEvent = &pEvent->flushEvent;

									switch(pFlushEvent->flushEventType)
									{
										case RSSL_RCIMPL_FET_START_FLUSH:
											pReactorChannel = (RsslReactorChannelImpl*)pFlushEvent->pReactorChannel;
											if (pReactorChannel->reactorChannel.pRsslChannel != NULL && pReactorChannel->reactorChannel.pRsslChannel->socketId != REACTOR_INVALID_SOCKET)
											{
												if (rsslNotifierRegisterWrite(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
												{
													rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
															"Failed to register write notification for flushing channel.");
													return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
												}
											}
											break;
										default:
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Unknown flush event type %d", pFlushEvent->flushEventType);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
									break;
								}

							case RSSL_RCIMPL_ET_TIMER:
								{
									RsslReactorTimerEvent *pTimerEvent = &pEvent->timerEvent;
									((RsslReactorChannelImpl*)pTimerEvent->pReactorChannel)->nextExpireTime = pTimerEvent->expireTime;
									break;
								}

							case RSSL_RCIMPL_ET_REACTOR:
								{
									RsslReactorStateEvent *pReactorEvent = &pEvent->reactorEvent;

									switch(pReactorEvent->reactorEventType)
									{
										case RSSL_RCIMPL_STET_SHUTDOWN:
											_reactorWorkerHandleShutdownRequest(pReactorImpl, pReactorEvent->pErrorInfo);
											break;
										case RSSL_RCIMPL_STET_DESTROY:
											return (_reactorWorkerCleanupReactor(pReactorImpl), RSSL_THREAD_RETURN());
										default:
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Unknown reactor event type %d", pReactorEvent->reactorEventType);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
									break;
								}
							case RSSL_RCIMPL_ET_LOGIN_RENEWAL:
							{
								RsslReactorLoginCredentialRenewalEvent* pReactorLoginRenewalEvent = (RsslReactorLoginCredentialRenewalEvent*)pEvent;
								RsslReactorChannelImpl* pReactorChannel = (RsslReactorChannelImpl*)pEvent->loginRenewalEvent.pReactorChannel;
								RsslReactorConnectInfoImpl* pConnectInfo;
								

								pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_RECEIVED_LOGIN_MSG;

								if (pReactorChannel->preferredHostConnectionOpts != NULL)
								{
									pConnectInfo = pReactorChannel->preferredHostConnectionOpts;
								}
								else
								{
									pConnectInfo = pReactorChannel->currentConnectionOpts;
								}

								if (_reactorWorkerReconnectAfterCredentialUpdate(pReactorChannel, pReactorChannel->pParentReactor, pConnectInfo, RSSL_TRUE) == RSSL_RET_FAILURE)
								{
									return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
								}

								break;
							}
							case RSSL_RCIMPL_ET_CREDENTIAL_RENEWAL:
								{
									RsslReactorCredentialRenewalEvent *pReactorCredentialRenewalEvent = (RsslReactorCredentialRenewalEvent*)pEvent;
									RsslReactorOAuthCredentialRenewalImpl *pOAuthCredentialRenewalImpl = (RsslReactorOAuthCredentialRenewalImpl*)pReactorCredentialRenewalEvent->pOAuthCredentialRenewal;
									RsslReactorTokenSessionImpl *pTokenSessionImpl = pOAuthCredentialRenewalImpl->pParentTokenSession;

									switch (pReactorCredentialRenewalEvent->reactorCredentialRenewalEventType)
									{
										case RSSL_RCIMPL_CRET_AUTH_REQ_WITH_PASSWORD:
										case RSSL_RCIMPL_CRET_AUTH_REQ_WITH_PASSWORD_CHANGE:
										{
											RsslReactorConnectInfoImpl *pReactorConnectInfoImpl = NULL;
											void* pUserSpec = NULL;
											RsslRestRequestArgs * pRestRequestArgs;
											RsslBuffer *pNewPasword = NULL;
											RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)(pTokenSessionImpl ? pTokenSessionImpl->pReactor : pOAuthCredentialRenewalImpl->pRsslReactor);
											RsslBuffer tokenServiceURL;
												
											if (pTokenSessionImpl)
											{
												pUserSpec = (void*)pTokenSessionImpl;

												if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
												{
													tokenServiceURL = (pTokenSessionImpl->temporaryURL.data == 0) ? pTokenSessionImpl->sessionAuthUrl : pTokenSessionImpl->temporaryURL;

													/* Handling error cases to get authentication token using the password */
													pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl,
														&tokenServiceURL,
														&pTokenSessionImpl->pOAuthCredential->userName,
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.password, // Specified by users as needed.
														(pReactorCredentialRenewalEvent->reactorCredentialRenewalEventType == RSSL_RCIMPL_CRET_AUTH_REQ_WITH_PASSWORD_CHANGE) ?
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.newPassword : NULL,
														&pTokenSessionImpl->pOAuthCredential->clientId,
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientSecret, // Specified by users as needed.
														&pTokenSessionImpl->pOAuthCredential->tokenScope,
														pTokenSessionImpl->pOAuthCredential->takeExclusiveSignOnControl,
														&pTokenSessionImpl->rsslPostDataBodyBuf,
														pUserSpec, &pTokenSessionImpl->tokenSessionWorkerCerr);
												}
												else
												{
													tokenServiceURL = (pTokenSessionImpl->temporaryURL.data == 0) ? pTokenSessionImpl->sessionAuthUrl : pTokenSessionImpl->temporaryURL;

													pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &tokenServiceURL, &pTokenSessionImpl->pOAuthCredential->clientId,
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientSecret, &pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientJWK, &pTokenSessionImpl->pOAuthCredential->audience, &pTokenSessionImpl->pOAuthCredential->tokenScope, &pTokenSessionImpl->rsslPostDataBodyBuf, pUserSpec, &pTokenSessionImpl->tokenSessionWorkerCerr);
												}

												if (pRestRequestArgs)
												{
													RsslRestHandle* pRsslRestHandle = NULL;

													/* Checks whether the access token is being request by the user's thread */
													if (pTokenSessionImpl->requestingAccessToken == 1)
													{
														/* Clears sensitive information */
														rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);
														free(pRestRequestArgs);
														rsslClearBuffer(&pTokenSessionImpl->temporaryURL);
														break;
													}

													RSSL_MUTEX_LOCK(&pTokenSessionImpl->accessTokenMutex);

													_assignConnectionArgsToRequestArgs(&pTokenSessionImpl->proxyConnectOpts,
														&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);


													if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
														(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs,
															pTokenSessionImpl ? &pTokenSessionImpl->tokenSessionWorkerCerr.rsslError : &pReactorWorker->workerCerr.rsslError);

													if ((pRsslRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
														rsslRestAuthTokenResponseCallback, rsslRestAuthTokenErrorCallback, &pTokenSessionImpl->rsslAccessTokenRespBuffer,
														&pTokenSessionImpl->tokenSessionWorkerCerr.rsslError)) != 0)
													{
														rsslClearBuffer(&pTokenSessionImpl->temporaryURL);

														pTokenSessionImpl->pRestHandle = pRsslRestHandle;

														pTokenSessionImpl->originalExpiresIn = 0; /* Unset to indicate that the password grant is sent. */

														/* Checks whether the token session has the initial token information */
														if (pTokenSessionImpl->tokenInformation.accessToken.data == 0)
														{
															pTokenSessionImpl->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN;
														}
														else
														{
															pTokenSessionImpl->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_AUTH_TOKEN_REISSUE;
															pTokenSessionImpl->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE_NO_REFRESH;
														}

														/* Clears sensitive information */
														rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);

														free(pRestRequestArgs);
													}
													else
													{
														free(pRestRequestArgs);

														/* Clears sensitive information */
														rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);

														rsslClearBuffer(&pTokenSessionImpl->temporaryURL);

														RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);

														RSSL_QUEUE_FOR_EACH_LINK(&pTokenSessionImpl->reactorChannelList, pLink)
														{
															pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

															if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSessionImpl->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
															{
																return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
															}
														}
													}
												}
												else
												{
													/* Clears sensitive information */
													rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);

													RSSL_QUEUE_FOR_EACH_LINK(&pTokenSessionImpl->reactorChannelList, pLink)
													{
														pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

														if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSessionImpl->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
														{
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}
													}
												}

												break;
											}
											else
											{
												RsslReactorSessionMgmtVersion sessionVersion;
												pUserSpec = (void*)pOAuthCredentialRenewalImpl;

												/* Figure out if the credentials provided are V1 or V2 */
												if (pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.userName.data != 0 && pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.userName.length != 0)
												{
													tokenServiceURL = pReactorImpl->tokenServiceURLV1;

													sessionVersion = RSSL_RC_SESSMGMT_V1;
													/* Handling error cases to get authentication token using the password */
													pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl,
														&tokenServiceURL,
														 (&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.userName),
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.password, // Specified by users as needed.
														(pReactorCredentialRenewalEvent->reactorCredentialRenewalEventType == RSSL_RCIMPL_CRET_AUTH_REQ_WITH_PASSWORD_CHANGE) ?
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.newPassword : NULL,
														(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientId),
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientSecret, // Specified by users as needed.
														(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.tokenScope),
														(pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.takeExclusiveSignOnControl),
														&pOAuthCredentialRenewalImpl->rsslPostDataBodyBuf,
														pUserSpec, &pReactorWorker->workerCerr);
												}
												else
												{
													tokenServiceURL = pReactorImpl->tokenServiceURLV2;
													sessionVersion = RSSL_RC_SESSMGMT_V2;
													pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &tokenServiceURL, 
														(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientId),
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientSecret, 
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.clientJWK, 
														&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.audience,
														(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal.tokenScope), 
														&pOAuthCredentialRenewalImpl->rsslPostDataBodyBuf,
														pUserSpec, &pReactorWorker->workerCerr);
												}
												if (pRestRequestArgs)
												{
													RsslRestHandle* pRsslRestHandle = NULL;

													if (pTokenSessionImpl)
													{
														/* Checks whether the access token is being request by the user's thread */
														if (pTokenSessionImpl->requestingAccessToken == 1)
														{
															/* Clears sensitive information */
															rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);
															free(pRestRequestArgs);
															rsslClearBuffer(&pTokenSessionImpl->temporaryURL);
															break;
														}

														RSSL_MUTEX_LOCK(&pTokenSessionImpl->accessTokenMutex);

														_assignConnectionArgsToRequestArgs(&pTokenSessionImpl->proxyConnectOpts,
															&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);
													}
													else
													{
														if (_reactorWorkerRegisterEventForRestClient(pReactorWorker, pReactorImpl) != RSSL_RET_SUCCESS)
														{
															/* Clears sensitive information */
															rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);
															free(pRestRequestArgs);
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}

														/* Specify proxy configurations when there is no token session */
														/* Select the set of the proxy options that will assign to pRestRequestArgs. */
														/* When RsslCreateReactorOptions.restProxyOptions is specified we will use it, */
														/* otherwise we will assign proxy settings from RsslReactorOAuthCredentialRenewalImpl. */
														if (pReactorImpl->restProxyOptions.proxyHostName != 0 && *pReactorImpl->restProxyOptions.proxyHostName != '\0'
															&& pReactorImpl->restProxyOptions.proxyPort != 0 && *pReactorImpl->restProxyOptions.proxyPort != '\0')
														{
															RsslProxyOpts* proxyOpts = &pReactorImpl->restProxyOptions;

															if (proxyOpts->proxyHostName && *proxyOpts->proxyHostName != '\0')
															{
																pRestRequestArgs->networkArgs.proxyArgs.proxyHostName.data = proxyOpts->proxyHostName;
																pRestRequestArgs->networkArgs.proxyArgs.proxyHostName.length = (RsslUInt32)strlen(proxyOpts->proxyHostName);
															}

															if (proxyOpts->proxyPort && *proxyOpts->proxyPort != '\0')
															{
																pRestRequestArgs->networkArgs.proxyArgs.proxyPort.data = proxyOpts->proxyPort;
																pRestRequestArgs->networkArgs.proxyArgs.proxyPort.length = (RsslUInt32)strlen(proxyOpts->proxyPort);
															}

															if (proxyOpts->proxyUserName && *proxyOpts->proxyUserName != '\0')
															{
																pRestRequestArgs->networkArgs.proxyArgs.proxyUserName.data = proxyOpts->proxyUserName;
																pRestRequestArgs->networkArgs.proxyArgs.proxyUserName.length = (RsslUInt32)strlen(proxyOpts->proxyUserName);
															}

															if (proxyOpts->proxyPasswd && *proxyOpts->proxyPasswd != '\0')
															{
																pRestRequestArgs->networkArgs.proxyArgs.proxyPassword.data = proxyOpts->proxyPasswd;
																pRestRequestArgs->networkArgs.proxyArgs.proxyPassword.length = (RsslUInt32)strlen(proxyOpts->proxyPasswd);
															}

															if (proxyOpts->proxyDomain && *proxyOpts->proxyDomain != '\0')
															{
																pRestRequestArgs->networkArgs.proxyArgs.proxyDomain.data = proxyOpts->proxyDomain;
																pRestRequestArgs->networkArgs.proxyArgs.proxyDomain.length = (RsslUInt32)strlen(proxyOpts->proxyDomain);
															}
														}
														else
														{
															pRestRequestArgs->networkArgs.proxyArgs.proxyDomain = pOAuthCredentialRenewalImpl->proxyDomain;
															pRestRequestArgs->networkArgs.proxyArgs.proxyHostName = pOAuthCredentialRenewalImpl->proxyHostName;
															pRestRequestArgs->networkArgs.proxyArgs.proxyPassword = pOAuthCredentialRenewalImpl->proxyPasswd;
															pRestRequestArgs->networkArgs.proxyArgs.proxyPort = pOAuthCredentialRenewalImpl->proxyPort;
															pRestRequestArgs->networkArgs.proxyArgs.proxyUserName = pOAuthCredentialRenewalImpl->proxyUserName;
														}
													}

													if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
														(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs,
															pTokenSessionImpl ? &pTokenSessionImpl->tokenSessionWorkerCerr.rsslError : &pReactorWorker->workerCerr.rsslError);

													if (sessionVersion == RSSL_RC_SESSMGMT_V1)
													{
														pRsslRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
															rsslRestAuthTokenResponseWithoutSessionCallbackV1, rsslRestErrorWithoutSessionCallback, &pOAuthCredentialRenewalImpl->rsslAccessTokenRespBuffer,
															&pReactorWorker->workerCerr.rsslError);
													}
													else
													{
														pRsslRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
															rsslRestAuthTokenResponseWithoutSessionCallbackV2, rsslRestErrorWithoutSessionCallback, &pOAuthCredentialRenewalImpl->rsslAccessTokenRespBuffer,
															&pReactorWorker->workerCerr.rsslError);
													}

													free(pRestRequestArgs);

													/* Clears sensitive information */
													rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);

													if (pRsslRestHandle == 0)
													{
														RsslReactorTokenMgntEvent* pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
														RsslReactorErrorInfoImpl* pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);

														rsslClearReactorTokenMgntEvent(pEvent);
														rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

														pEvent->pOAuthCredentialRenewal = (RsslReactorOAuthCredentialRenewal*)pOAuthCredentialRenewalImpl;
														pEvent->pAuthTokenEventCallback = pOAuthCredentialRenewalImpl->pAuthTokenEventCallback;
														pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;

														pReactorErrorInfoImpl->referenceCount++;
														rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
															"Failed to send the REST request. Text: %s", pReactorWorker->workerCerr.rsslError.text);

														pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

														if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
															== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
														{
															return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
														}

													}
												}
												else
												{
													/* Clears sensitive information */
													rsslClearReactorOAuthCredentialRenewal(&pOAuthCredentialRenewalImpl->reactorOAuthCredentialRenewal);


													RsslReactorTokenMgntEvent* pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
													RsslReactorErrorInfoImpl* pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);

													rsslClearReactorTokenMgntEvent(pEvent);
													rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

													pEvent->pOAuthCredentialRenewal = (RsslReactorOAuthCredentialRenewal*)pOAuthCredentialRenewalImpl;
													pEvent->pAuthTokenEventCallback = pOAuthCredentialRenewalImpl->pAuthTokenEventCallback;
													pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;

													pReactorErrorInfoImpl->referenceCount++;
													rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
														"Failed to send the REST request. Text: %s", pReactorWorker->workerCerr.rsslError.text);

													pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

													if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
														== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
													{
														return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
													}
												}
											}

											break;
										}
										case RSSL_RCIMPL_CRET_MEMORY_DEALLOCATION:
										{
											_reactorWorkerFreeRsslReactorOAuthCredentialRenewal(pOAuthCredentialRenewalImpl);
											break;
										}
									}

									break;
								}
							case RSSL_RCIMPL_ET_TOKEN_SESSION_MGNT:
								{
									RsslReactorTokenSessionEvent *pTokenSessionEvent = (RsslReactorTokenSessionEvent*)pEvent;
									RsslReactorTokenSessionImpl *pTokenSessionImpl = pTokenSessionEvent->pTokenSessionImpl;
									RsslReactorChannelImpl *pReactorChannelImpl = (RsslReactorChannelImpl*)pTokenSessionEvent->pReactorChannel;

									switch (pTokenSessionEvent->reactorTokenSessionEventType)
									{
										case RSSL_RCIMPL_TSET_REGISTER_CHANNEL_TO_SESSION:
										{
											if (pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink.next == NULL && pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink.prev == NULL)
												rsslQueueAddLinkToBack(&pTokenSessionImpl->reactorChannelList, &pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink);

											if (pReactorChannelImpl->pCurrentTokenSession->hasBeenActivated == RSSL_FALSE)
											{
												RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);
											}

											RTR_ATOMIC_SET(pReactorChannelImpl->pCurrentTokenSession->hasBeenActivated, RSSL_TRUE);
											break;
										}
										case RSSL_RCIMPL_TSET_UNREGISTER_CHANNEL_FROM_SESSION:
										{
											RsslReactorTokenSessionEvent* pEvent;

											if (pReactorChannelImpl->pCurrentTokenSession)
											{
												/* If the channel never became active, subtract it from the number of waiting channels. */
												if (pReactorChannelImpl->pCurrentTokenSession->hasBeenActivated == RSSL_FALSE)
													RTR_ATOMIC_DECREMENT(pTokenSessionImpl->numberOfWaitingChannels);

												if (pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink.next != NULL && pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink.prev != NULL)
													rsslQueueRemoveLink(&pTokenSessionImpl->reactorChannelList, &pReactorChannelImpl->pCurrentTokenSession->tokenSessionLink);

												/* A single-credential record is separately allocated; list entries are owned by pTokenSessionList. */
												if (pReactorChannelImpl->pTokenSessionList == NULL)
													free(pReactorChannelImpl->pCurrentTokenSession);

												pReactorChannelImpl->pCurrentTokenSession = NULL;
											}

											if (pTokenSessionImpl->reactorChannelList.count == 0 && pTokenSessionImpl->numberOfWaitingChannels == 0 && pTokenSessionImpl->waitingForResponseOfExplicitSD == 0)
											{
												if (pTokenSessionImpl->sessionLink.next != NULL && pTokenSessionImpl->sessionLink.prev != NULL)
													rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSessionImpl->sessionLink);

												rsslFreeReactorTokenSessionImpl(pTokenSessionImpl);
											}

											pEvent = (RsslReactorTokenSessionEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
											rsslClearReactorTokenSessionEvent(pEvent);

											pEvent->reactorTokenSessionEventType = RSSL_RCIMPL_TSET_RETURN_CHANNEL_TO_CHANNEL_POOL;
											pEvent->pReactorChannel = (RsslReactorChannel*)pReactorChannelImpl;
											pEvent->pTokenSessionImpl = NULL;

											if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
											{
												return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
											}

											break;
										}
									}

									break;
								}
							case RSSL_RCIMPL_ET_REST_REQ_RESP:
								{
									RsslReactorRestRequestResponseEvent* pRestEvent = (RsslReactorRestRequestResponseEvent*)pEvent;
									RsslRestRequestArgs* pRestRequestArgs = pRestEvent->pExplicitSDInfo->pRestRequestArgs;
									RsslErrorInfo errorInfo;
									RsslReactorErrorInfoImpl* pReactorErrorInfoImpl = NULL;
									RsslRestHandle* pHandle = 0;

									if (pRestRequestArgs != NULL) /* RSSL_RC_SESSMGMT_V1 doesn't have a request argument yet. */
									{
										pRestRequestArgs->pUserSpecPtr = pRestEvent->pExplicitSDInfo;
									}

									if (_reactorWorkerRegisterEventForRestClient(pReactorWorker, pReactorImpl) != RSSL_RET_SUCCESS)
									{
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
									
									if (pRestEvent->pExplicitSDInfo->restRequestType == RSSL_RCIMPL_ET_REST_REQ_AUTH_SERVICE)
									{
										/* Try to check whether there is an token session for the user */
										if (pRestEvent->pExplicitSDInfo->sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
										{
											RsslHashLink* pHashLink = NULL;
											RsslReactorTokenManagementImpl* pTokenManagementImpl = &pReactorImpl->reactorWorker.reactorTokenManagement;
											RsslReactorTokenSessionImpl* pTokenSessionImpl = NULL;

											RSSL_MUTEX_LOCK(&pTokenManagementImpl->tokenSessionMutex);

											if (pTokenManagementImpl->sessionByNameAndClientIdHt.elementCount != 0)
												pHashLink = rsslHashTableFind(&pTokenManagementImpl->sessionByNameAndClientIdHt, 
													&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.userName, NULL);

											if (pHashLink != 0)
											{
												pTokenSessionImpl = RSSL_HASH_LINK_TO_OBJECT(RsslReactorTokenSessionImpl, hashLinkNameAndClientId, pHashLink);

												/* Checks whether the token session stops sending token reissue requests. */
												RSSL_MUTEX_LOCK(&pTokenSessionImpl->accessTokenMutex);
												if (pTokenSessionImpl->stopTokenRequest == 0)
												{
													/* Uses the access token from the token session if it is valid */
													if (pTokenSessionImpl->tokenInformation.accessToken.data != 0 && pTokenSessionImpl->tokenInformation.accessToken.length != 0)
													{
														pRestEvent->pExplicitSDInfo->pTokenSessionImpl = pTokenSessionImpl;
														RTR_ATOMIC_INCREMENT(pRestEvent->pExplicitSDInfo->pTokenSessionImpl->waitingForResponseOfExplicitSD);
														
														pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorImpl, &pReactorImpl->serviceDiscoveryURL,
															pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.transport, pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.dataFormat,
															&pRestEvent->pExplicitSDInfo->pTokenSessionImpl->tokenInformation.tokenType, &pRestEvent->pExplicitSDInfo->pTokenSessionImpl->tokenInformation.accessToken,
															&pRestEvent->pExplicitSDInfo->restRequestBuf, pRestEvent->pExplicitSDInfo, &errorInfo);

														if (pRestRequestArgs != NULL)
														{
															_assignServiceDiscoveryOptionsToRequestArgs(&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions,
																&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

															if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
																(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pReactorWorker->workerCerr.rsslError);

															pRestEvent->pExplicitSDInfo->restRequestType = RSSL_RCIMPL_ET_REST_REQ_SERVICE_DISCOVERY;
															pHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
																rsslRestServiceDiscoveryResponseCallbackForExplicitSD,
																rsslRestErrorCallbackForExplicitSD,
																&pRestEvent->pExplicitSDInfo->restResponseBuf, &errorInfo.rsslError);

															free(pRestRequestArgs);
														}
														else
														{
															pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
															rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
															if (pReactorErrorInfoImpl)
															{
																rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
																	"%s", errorInfo.rsslError.text);
															}
														}
													}
													else
													{
														pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
														rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

														if (pReactorErrorInfoImpl)
														{
															rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
																"Failed to retrieve token information from the existing token session of the same user name.");
														}
													}
												}

												RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);
											}
											else
											{
												pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &pReactorImpl->tokenServiceURLV1,
													&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.userName, &pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.password, NULL,
													&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.clientId, &pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.clientSecret,
													&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.tokenScope, pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions.takeExclusiveSignOnControl, 
													&pRestEvent->pExplicitSDInfo->restRequestBuf, pRestEvent->pExplicitSDInfo, &errorInfo);

												if (pRestRequestArgs != NULL)
												{
													_assignServiceDiscoveryOptionsToRequestArgs(&pRestEvent->pExplicitSDInfo->serviceDiscoveryOptions,
														&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

													if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
														(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pReactorWorker->workerCerr.rsslError);

													if (rsslAddTokenSessionFromExplicitSD(pReactorImpl, pRestEvent->pExplicitSDInfo, &errorInfo) == RSSL_RET_SUCCESS)
													{
														/* Acquires the access token mutex to start sending authentication request. */
														RSSL_MUTEX_LOCK(&pRestEvent->pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);
														pHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
															rsslRestAuthTokenResponseCallbackForExplicitSD,
															rsslRestErrorCallbackForExplicitSD,
															&pRestEvent->pExplicitSDInfo->restResponseBuf, &errorInfo.rsslError);

														RTR_ATOMIC_INCREMENT(pRestEvent->pExplicitSDInfo->pTokenSessionImpl->waitingForResponseOfExplicitSD);

														if (pHandle == 0)
														{
															RSSL_MUTEX_UNLOCK(&pRestEvent->pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);

															/* Remove the newly created token session as it fails to send the request for V1 */
															if (pRestEvent->pExplicitSDInfo->pTokenSessionImpl)
															{
																pTokenSessionImpl = pRestEvent->pExplicitSDInfo->pTokenSessionImpl;

																rsslHashTableRemoveLink(&(pReactorImpl->reactorWorker.reactorTokenManagement.sessionByNameAndClientIdHt), &pTokenSessionImpl->hashLinkNameAndClientId);

																if (pTokenSessionImpl->sessionLink.next != NULL && pTokenSessionImpl->sessionLink.prev != NULL)
																	rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSessionImpl->sessionLink);

																rsslQueueAddLinkToBack(&pReactorWorker->freeInvalidTokenSessions, &pTokenSessionImpl->invalidSessionLink);
															}
														}
													}
													else
													{
														pHandle = 0; /* Indicate that there is an error */
													}

													free(pRestRequestArgs);
												}
												else
												{
													pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
													rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
													if (pReactorErrorInfoImpl)
													{
														rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
															"%s", errorInfo.rsslError.text);
													}
												}
											}

											RSSL_MUTEX_UNLOCK(&pTokenManagementImpl->tokenSessionMutex);
										}
										else
										{   /* This is the case for handling RSSL_RC_SESSMGMT_V2 */
										 
											if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
												(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pReactorWorker->workerCerr.rsslError);

											if (rsslAddTokenSessionFromExplicitSD(pReactorImpl, pRestEvent->pExplicitSDInfo, &errorInfo) == RSSL_RET_SUCCESS)
											{
												/* Acquires the access token mutex to start sending authentication request. */
												RSSL_MUTEX_LOCK(&pRestEvent->pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);
												pHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
													rsslRestAuthTokenResponseCallbackForExplicitSD,
													rsslRestErrorCallbackForExplicitSD,
													&pRestEvent->pExplicitSDInfo->restResponseBuf, &errorInfo.rsslError);

												if (pHandle == 0)
												{
													RSSL_MUTEX_UNLOCK(&pRestEvent->pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);
												}
											}
											else
											{
												pHandle = 0; /* Indicate that there is an error */
											}

											free(pRestRequestArgs);
										}
									}

									if (pRestRequestArgs == NULL) /* Handle error cases */
									{
										RsslReactorRestRequestResponseEvent* pRestErrorEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
										rsslClearReactorRestRequestResponseEvent(pRestErrorEvent);

										pRestErrorEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;
										pRestErrorEvent->pExplicitSDInfo = pRestEvent->pExplicitSDInfo;

										if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pRestErrorEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
										{
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
									}
									else if (pHandle == 0)
									{
										pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
										rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
										if (pReactorErrorInfoImpl)
										{
											rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
												"%s", errorInfo.rsslError.text);
										}

										RsslReactorRestRequestResponseEvent* pRestErrorEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
										rsslClearReactorRestRequestResponseEvent(pRestErrorEvent);

										pRestErrorEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;
										pRestErrorEvent->pExplicitSDInfo = pRestEvent->pExplicitSDInfo;

										if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pRestErrorEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
										{
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
									}

									break;
								}
							default:
								{
									rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Unknown event type %d", pEvent->base.eventType);
									return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
								}
						}
					}
					else if (!RSSL_ERROR_INFO_CHECK(ret >= RSSL_RET_SUCCESS, ret, &pReactorWorker->workerCerr))
						return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
				}
				else if (object == pReactorImpl->pRestClient)
				{
					/* Dispatch events from RsslRestClient */
					rsslRestClientDispatch(pReactorImpl->pRestClient);
				}
				else
				{
					pReactorChannel = (RsslReactorChannelImpl*)object;
					RsslChannel* pRsslChannel = NULL;
					RsslNotifierEvent* pWorkerNotifierEvent;
					RsslBool preferredHostInProgress = RSSL_FALSE;
					char* extraErrorText = "";

					// We should never be in a situation where both the main rsslChannel and the preferred host rsslChannel are in the initializing state
					if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions
						&& pReactorChannel->connectingToPreferredHost
						&& pReactorChannel->pRsslPreferredHostChannel != NULL)
					{
						/* Fallback to the preferred host was initiated by timeout */
						/* pRsslPreferredHostChannel is initializing now */
						preferredHostInProgress = RSSL_TRUE;
						extraErrorText = " Preferred";
						pRsslChannel = pReactorChannel->pRsslPreferredHostChannel;
						pWorkerNotifierEvent = pReactorChannel->pWorkerPreferredHostNotifierEvent;
					}
					else
					{
						pRsslChannel = pReactorChannel->reactorChannel.pRsslChannel;
						pWorkerNotifierEvent = pReactorChannel->pWorkerNotifierEvent;
					}

					if (pRsslChannel == NULL)
					{
						/* We may have just closed this channel and started reconnecting it. Do not process notification for it. */
					}
					else if (rsslNotifierEventIsFdBad(pNotifierEvent))
					{
						/* When a bad file descriptor is encountered in the reactorWorker, it is likely because the
						 * Reactor thread received an FD_CHANGE return from rsslRead. Update it when the FD is still valid. */
						if (pRsslChannel->socketId != REACTOR_INVALID_SOCKET && rsslNotifierUpdateEventFd(pReactorWorker->pNotifier, pWorkerNotifierEvent, (int)pRsslChannel->socketId) < 0)
						{
							rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
									"Failed to update file descriptor for channel.%s", extraErrorText);
							return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
						}
					}
					else if (pRsslChannel->state == RSSL_CH_STATE_INITIALIZING)
					{
						RsslInProgInfo inProg = RSSL_INIT_IN_PROG_INFO;

						/* Write descriptor is set initially in case this end starts the message hanshakes that rsslInitChannel() performs. 
						 * Once rsslInitChannel() is called for the first time the channel can wait on the read descriptor for more messages.  
						 * We will set the write descriptor again if an FD_CHANGE event occurs. */
						if (rsslNotifierUnregisterWrite(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
						{
							rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
									"Failed to unregister write notification for initializing channel.%s", extraErrorText);
							return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
						}

						ret = rsslInitChannel(pRsslChannel, &inProg, &pReactorChannel->channelWorkerCerr.rsslError);


						switch(ret)
						{
							case RSSL_RET_CHAN_INIT_IN_PROGRESS:
								{
									if (inProg.flags & RSSL_IP_FD_CHANGE)
									{
										/* File descriptor changed. Update descriptor set.
										 * No need to send an event back -- the application will only get the descriptors when we're done initializing. */
										if (rsslNotifierUpdateEventFd(pReactorWorker->pNotifier, pWorkerNotifierEvent, (int)pRsslChannel->socketId) < 0)
										{
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Failed to update notification event for initializing channel that is changing descriptor.%s", extraErrorText);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
										if (rsslNotifierRegisterRead(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
										{
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Failed to register read notification for initializing channel that is changing descriptor.%s", extraErrorText);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
										if (rsslNotifierRegisterWrite(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
										{
											rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
													"Failed to register write notification for initializing channel that is changing descriptor.%s", extraErrorText);
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
									}

									break;
								}

							case RSSL_RET_SUCCESS:
								{
									if (preferredHostInProgress)
									{
										_writeDebugInfoFallbackToPreferredHost(pReactorImpl, pReactorChannel,
											"Preferred Host. Initiated the switch over to the preferred host's Rssl channel.", &pReactorWorker->workerCerr);
									}

									if (_reactorWorkerProcessChannelUp(pReactorImpl, pReactorChannel) != RSSL_RET_SUCCESS)
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

									/* Channel is now active. Clear descriptor so we don't think we need to flush right away */
									if (rsslNotifierUnregisterWrite(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
									{
										rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
											"Failed to unregister write notification for initializing channel.%s", extraErrorText);
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
									
									break;
								}

							default:
								{
									if (!preferredHostInProgress)
									{
										/* Error */
										rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
										/* Set the channelSetupState to INIT_FAIL so _reactorHandleChannelDown handles the down event correctly */
										pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT_FAIL;
										if (_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) != RSSL_RET_SUCCESS)
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
									else
									{
										/* Only set an error about failure on connect to the preferred host. */
										/* The current non-preferred channel continue to work. */
										if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
										{
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
									}
									break;
								}
						}
					}
					else
					{
						if (pReactorChannel->reactorChannel.pRsslChannel->socketId != REACTOR_INVALID_SOCKET &&
								rsslNotifierEventIsWritable(pNotifierEvent))
						{
							/* Flush */
							ret = rsslFlush(pReactorChannel->reactorChannel.pRsslChannel, &pReactorChannel->channelWorkerCerr.rsslError);
							/* Checks whether the users wants the Reactor to always a ping message for the JSON protocol by not updating the lastPingSentMs field */
							if (pReactorChannel->sendWSPingMessage == RSSL_FALSE)
							{
								pReactorChannel->lastPingSentMs = pReactorWorker->lastRecordedTimeMs;
							}

							if (ret < 0)
							{
								// If we have sent the preferred host reconnection complete event, do not send failure, this will be handled naturally by the preferred host process.
								if (pReactorChannel->sentReconnectCompleteEvent == RSSL_FALSE)
								{
									rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
								
									if (_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) != RSSL_RET_SUCCESS)
									{
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
								}
							}
							else if (ret == 0)
							{
								/* Can stop flushing now */
								if (rsslNotifierUnregisterWrite(pReactorWorker->pNotifier, pReactorChannel->pWorkerNotifierEvent) < 0)
								{
									rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
											"Failed to unregister write notification for flushing channel.");
									return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
								}
								_reactorWorkerSendFlushComplete(pReactorImpl, pReactorChannel);
							}
						}
					}
					
				}

			}
		}
		else if (ret < 0)
		{
#ifdef WIN32
			switch(WSAGetLastError())
#else
			switch(errno)
#endif
			{
#ifdef WIN32
				case WSAEINTR:
#else
				case EINTR:
#endif
					continue;

				default:
					rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, 
#ifdef WIN32
							"rsslNotifierWait() failed: %d", WSAGetLastError()
#else
							"rsslNotifierWait() failed: %d", errno
#endif
							);
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
			}
		}

		/* Ping/initialization/recovery timeout check/renew the access token */

		/* Check whether the initialization time period has passed. */
		RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->initializingChannels, pLink)
		{
			pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);
			if ((pReactorWorker->lastRecordedTimeMs - pReactorChannel->initializationStartTimeMs) > pReactorChannel->initializationTimeout * 1000)
			{
				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Initialization timed out.");
				if (pReactorChannel->connectingToPreferredHost == RSSL_FALSE)
				{
					/* Set the channelSetupState to INIT_FAIL so _reactorHandleChannelDown handles the down event correctly */
					pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT_FAIL;
				
					if (_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) != RSSL_RET_SUCCESS)
						return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
				}
				else
				{
					/* The current non-preferred channel should continue to work. */
					if(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) != RSSL_RET_SUCCESS)
						return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
				}
			}
			else
			{
				_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->initializationStartTimeMs + (pReactorChannel->initializationTimeout * 1000) - pReactorWorker->lastRecordedTimeMs));
			}

			// Check to see if the channel needs to ping because the preferred host is currently in operation
			if (pReactorChannel->connectingToPreferredHost == RSSL_TRUE && pReactorChannel->reactorChannel.pRsslChannel != NULL)
			{
				ret = _reactorWorkerHandlePingTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
				if (ret == RSSL_RET_FAILURE)
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
			}

			// If this is a warm standby channel, handle the preferred host.  This is if fallback in group is set to TRUE.
			// This will only apply to the starting channel in the warm standby handler group.  All other channels should have preferred host turned off.
			// Also do not proceed if the wsb handler is in the CONNECTING_TO_STARTING_SERVER state only.
			if (_reactorHandlesWarmStandby(pReactorChannel) == RSSL_TRUE && ((pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState & RSSL_RWSB_STATE_CONNECTING_TO_A_STARTING_SERVER) != 0))
			{
				
				ret = _reactorWorkerHandlePreferredHostTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
				if (ret == RSSL_RET_FAILURE)
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
			}
		}

		RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->activeChannels, pLink)
		{
			
			pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);

			ret = _reactorWorkerHandlePingTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
			if(ret == RSSL_RET_FAILURE)
				return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

			ret = _reactorWorkerHandlePreferredHostTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
			if (ret == RSSL_RET_FAILURE)
				return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

			/* Process any channels that are waiting for a timeout. */
			if (pReactorChannel->nextExpireTime != RCIMPL_TIMER_UNSET)
			{
				if (pReactorChannel->nextExpireTime < pReactorWorker->lastRecordedTimeMs)
				{
					/* Timer expired for this channel, send event back. */
					_reactorWorkerSendTimerExpired(pReactorImpl, pReactorChannel, pReactorWorker->lastRecordedTimeMs);
				}
				else
					_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->nextExpireTime - pReactorWorker->lastRecordedTimeMs));
			}
		}

		RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->reconnectingChannels, pLink)
		{
			pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);

			RsslBool preferredHostEnabled = pReactorChannel->preferredHostOptions.enablePreferredHostOptions;

			if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE && _reactorHandlesWarmStandby(pReactorChannel) == RSSL_FALSE)
				/* Attempt initial connect here */
			{
				RsslReactorConnectInfoImpl *pReactorConnectInfoImpl;
				RsslBool submitOriginalCredential = RSSL_FALSE;
				if (pReactorChannel->preferredHostConnectionOpts != NULL && ((pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_LOGIN_MSG) ||
					(pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN) ||
					(pReactorChannel->preferredHostConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY)))
				{
					continue;
				}
				else if ((pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_LOGIN_MSG) ||
					(pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN) ||
					(pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY))
				{
					continue; /* Still waiting for response from the token service or service discovery before switching to another RsslReactorConnectInfoImpl */
				}
				else if (pReactorChannel->currentConnectionOpts->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_STOP_REQUESTING)
				{
					/* Ensure that the worker notifies the reactor only the first time */
					if (pReactorChannel->workerParentList == &pReactorWorker->reconnectingChannels)
					{
						/* Stop reconnecting the channel */
						pReactorChannel->reconnectAttemptLimit = 0;

						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
					}

					continue; /* Move to next channel */
				}

				pReactorConnectInfoImpl = &pReactorChannel->connectionOptList[pReactorChannel->connectionListIter];

				pReactorChannel->reactorChannel.userSpecPtr = pReactorConnectInfoImpl->base.rsslConnectOptions.userSpecPtr;
				pReactorChannel->currentConnectionOpts = pReactorConnectInfoImpl;

				// Initial connection should be the preferred host, if configured, so set this to false in all cases.
				pReactorChannel->nextReconnectShouldBeFallback = RSSL_FALSE;

				if (_reactorWorkerReconnectAfterCredentialUpdate(pReactorChannel, pReactorImpl, pReactorConnectInfoImpl, submitOriginalCredential) == RSSL_RET_FAILURE)
				{
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
				}
			}
			else if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE ||
				(pReactorWorker->lastRecordedTimeMs - pReactorChannel->lastReconnectAttemptMs) >= pReactorChannel->reconnectDelay)
				/* Attempt to reconnect here */
			{
				ret = _reactorWorkerProcessReconnect(pReactorChannel, pReactorImpl);
				if (ret != RSSL_RET_SUCCESS)
				{
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
				}
			}
			else
			{
				_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->lastReconnectAttemptMs + pReactorChannel->reconnectDelay - pReactorWorker->lastRecordedTimeMs));
			}

			// Check to see if the channel needs to ping because the preferred host is currently in operation
			if (pReactorChannel->connectingToPreferredHost == RSSL_TRUE && pReactorChannel->reactorChannel.pRsslChannel != NULL)
			{
				ret = _reactorWorkerHandlePingTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
				if (ret == RSSL_RET_FAILURE)
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());

				/* Process any channels that are waiting for a timeout. */
				if (pReactorChannel->nextExpireTime != RCIMPL_TIMER_UNSET)
				{
					if (pReactorChannel->nextExpireTime < pReactorWorker->lastRecordedTimeMs)
					{
						/* Timer expired for this channel, send event back. */
						_reactorWorkerSendTimerExpired(pReactorImpl, pReactorChannel, pReactorWorker->lastRecordedTimeMs);
					}
					else
						_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->nextExpireTime - pReactorWorker->lastRecordedTimeMs));
				}
			}

			// If this is a warm standby channel, handle the preferred host.  This is if fallback in group is set to TRUE.
			// This will only apply to the starting channel in the warm standby handler group.  All other channels should have preferred host turned off.
			// Also do not proceed if the wsb handler is in the CONNECTING_TO_STARTING_SERVER state only.
			if (_reactorHandlesWarmStandby(pReactorChannel) == RSSL_TRUE && ((pReactorChannel->pWarmStandByHandlerImpl->warmStandByHandlerState & RSSL_RWSB_STATE_CONNECTING_TO_A_STARTING_SERVER) != 0))
			{
				ret = _reactorWorkerHandlePreferredHostTimeout(pReactorChannel, pReactorWorker, pReactorImpl);
				if (ret == RSSL_RET_FAILURE)
					return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
			}
		}

		/* Ensure that there is token sessions in the token management */
		if (pReactorWorker->reactorTokenManagement.tokenSessionList.count != 0)
		{
			RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->reactorTokenManagement.tokenSessionList, pLink)
			{
				RsslReactorTokenSessionImpl *pTokenSession = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenSessionImpl, sessionLink, pLink);

				/* Checks whether the token is still valid */
				if  ( (pTokenSession->tokenExpiresTime != 0 ) && ((pReactorWorker->lastRecordedTimeMs - pTokenSession->tokenExpiresTime) > 0) )
				{
					RTR_ATOMIC_SET64(pTokenSession->tokenExpiresTime, 0);
					pTokenSession->lastTokenUpdatedTime = 0;
				}

				if (pTokenSession->sendTokenRequest && ((pReactorWorker->lastRecordedTimeMs - pTokenSession->nextExpiresTime) > 0))
				{
					RsslRestRequestArgs *pRestRequestArgs;
					RsslQueueLink* pLink = rsslQueueStart(&pTokenSession->reactorChannelList);

					if (pLink != NULL)
						pReactorChannel = ((RsslReactorChannelImpl*)RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl);
					else
					{
						pReactorChannel = NULL;

						/* Remove and free the token session if there is channel associated with it yet for V1. */
						if (pTokenSession->pExplicitServiceDiscoveryInfo && pTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
						{
							RSSL_MUTEX_LOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));

							/* Checks whether the token session has been assigned to the channel */
							if (pTokenSession->pExplicitServiceDiscoveryInfo->assignedToChannel == 0)
							{
								/* Checks to ensure that there is no channel that is waiting to register or added with the token session */
								if (pTokenSession->reactorChannelList.count == 0 && pTokenSession->numberOfWaitingChannels == 0 &&
									pTokenSession->waitingForResponseOfExplicitSD == 0)
								{
									rsslHashTableRemoveLink(&(pReactorImpl->reactorWorker.reactorTokenManagement.sessionByNameAndClientIdHt), &pTokenSession->hashLinkNameAndClientId);

									if (pTokenSession->sessionLink.next != NULL && pTokenSession->sessionLink.prev != NULL)
										rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSession->sessionLink);

									rsslFreeReactorTokenSessionImpl(pTokenSession);

									RSSL_MUTEX_UNLOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));

									continue;
								}
							}
							RSSL_MUTEX_UNLOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
						}
					}

					// There's only one channel per token session in sessmgmt v2.  If the associated channel is connected, don't do a rerequest.
					if (pTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V2 && (pReactorChannel == NULL || pReactorChannel->channelSetupState != RSSL_RC_CHST_RECONNECTING))
					{
						continue;
					}

					RTR_ATOMIC_SET(pTokenSession->sendTokenRequest, 0);

					if (_reactorWorkerRegisterEventForRestClient(pReactorWorker, pReactorImpl) != RSSL_RET_SUCCESS)
					{
						return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
					}

					pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;

					if (pTokenSession->resendFromFailure)
					{
						// Reset the indication flag
						pTokenSession->resendFromFailure = 0;

						/* Checks whether the access token is being request by the user's thread */
						if (pTokenSession->requestingAccessToken == 1)
						{
							continue;
						}

						RSSL_MUTEX_LOCK(&pTokenSession->accessTokenMutex);

						if (pTokenSession->pOAuthCredential->pOAuthCredentialEventCallback == 0)
						{
							if (pTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
							{
								/* Handling error cases to get authentication token using the password */
								pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &pTokenSession->sessionAuthUrl,
									&pTokenSession->pOAuthCredential->userName,
									&pTokenSession->pOAuthCredential->password,
									NULL, /* For specifying a new password */
									&pTokenSession->pOAuthCredential->clientId,
									&pTokenSession->pOAuthCredential->clientSecret,
									&pTokenSession->pOAuthCredential->tokenScope,
									pTokenSession->pOAuthCredential->takeExclusiveSignOnControl,
									&pTokenSession->rsslPostDataBodyBuf, pTokenSession, &pTokenSession->tokenSessionWorkerCerr);
							}
							else
							{
								pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &pTokenSession->sessionAuthUrl, &pTokenSession->pOAuthCredential->clientId,
									&pTokenSession->pOAuthCredential->clientSecret, &pTokenSession->pOAuthCredential->clientJWK,
									&pTokenSession->pOAuthCredential->audience, &pTokenSession->pOAuthCredential->tokenScope,
									&pTokenSession->rsslPostDataBodyBuf, pTokenSession, &pTokenSession->tokenSessionWorkerCerr);
							}
							

							if (pRestRequestArgs)
							{
								_assignConnectionArgsToRequestArgs(&pTokenSession->proxyConnectOpts,
									&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

								if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
									(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pTokenSession->tokenSessionWorkerCerr.rsslError);

								if ( (pTokenSession->pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
									rsslRestAuthTokenResponseCallback, rsslRestAuthTokenErrorCallback,
									&pTokenSession->rsslAccessTokenRespBuffer, &pTokenSession->tokenSessionWorkerCerr.rsslError)) != 0)
								{
									pTokenSession->originalExpiresIn = 0; /* Unset to indicate that the password grant is sent. */
									pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_AUTH_TOKEN_REISSUE;
									pTokenSession->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE_NO_REFRESH;

									free(pRestRequestArgs);
								}
								else
								{
									RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

									free(pRestRequestArgs);

									RSSL_QUEUE_FOR_EACH_LINK(&pTokenSession->reactorChannelList, pLink)
									{
										pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

										if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
										{
											return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
										}
									}
								}
							}
							else
							{
								RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

								RSSL_QUEUE_FOR_EACH_LINK(&pTokenSession->reactorChannelList, pLink)
								{
									pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
								}
							}
						}
						else
						{
							RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

							/* Notifies the application via the callback method to pass in sensitive information */
							pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_WAITING_TO_REQ_AUTH_TOKEN;
							notifySensitiveInfoReq(pTokenSession, pReactorWorker);
						}
					}
					else
					{
						if (pTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
						{
							pRestRequestArgs = _reactorWorkerCreateRequestArgsForRefreshToken(pTokenSession, pReactorImpl, &pTokenSession->tokenSessionWorkerCerr);
						}
						else
						{
							if (pTokenSession->pOAuthCredential->pOAuthCredentialEventCallback == 0)
							{
								/* V2 does not have a refresh token concept, so request a new token from the token generator. */
								pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &pTokenSession->sessionAuthUrl, &pTokenSession->pOAuthCredential->clientId,
									&pTokenSession->pOAuthCredential->clientSecret, &pTokenSession->pOAuthCredential->clientJWK,
									&pTokenSession->pOAuthCredential->audience, &pTokenSession->pOAuthCredential->tokenScope,
									&pTokenSession->rsslPostDataBodyBuf, pTokenSession, &pTokenSession->tokenSessionWorkerCerr);
							}
							else
							{
								/* Notifies the application via the callback method to pass in sensitive information */
								pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_WAITING_TO_REQ_AUTH_TOKEN;
								notifySensitiveInfoReq(pTokenSession, pReactorWorker);
								continue;
							}
						}

						/* Checks whether the access token is being request by the user's thread */
						if (pTokenSession->requestingAccessToken == 1)
						{
							continue;
						}

						RSSL_MUTEX_LOCK(&pTokenSession->accessTokenMutex);

						if (pRestRequestArgs)
						{
							_assignConnectionArgsToRequestArgs(&pTokenSession->proxyConnectOpts,
								&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

							if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
								(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pTokenSession->tokenSessionWorkerCerr.rsslError);

							if ( (pTokenSession->pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
								rsslRestAuthTokenResponseCallback,
								rsslRestAuthTokenErrorCallback,
								&pTokenSession->rsslAccessTokenRespBuffer, &pTokenSession->tokenSessionWorkerCerr.rsslError)) != 0)
							{
								pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_AUTH_TOKEN_REISSUE;
								pTokenSession->tokenMgntEventType = RSSL_RCIMPL_TKET_REISSUE_NO_REFRESH;

								free(pRestRequestArgs);
							}
							else
							{
								RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

								free(pRestRequestArgs);

								RSSL_QUEUE_FOR_EACH_LINK(&pTokenSession->reactorChannelList, pLink)
								{
									pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;
									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
									}
								}
							}
						}
						else
						{
							RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

							RSSL_QUEUE_FOR_EACH_LINK(&pTokenSession->reactorChannelList, pLink)
							{
								pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;
								if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
								{
									free(pRestRequestArgs);
									return (_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr), RSSL_THREAD_RETURN());
								}
							}
						}
					}
				}
			}
		}

		/* Cleaning up the RsslRestHandles outside of the callback methods */
		while ((pLink = rsslQueueRemoveFirstLink(&pReactorWorker->disposableRestHandles)))
		{
			pRestHandle = RSSL_QUEUE_LINK_TO_OBJECT(RsslRestHandle, queueLink, pLink);

			rsslRestCloseHandle(pRestHandle, &pReactorWorker->workerCerr.rsslError);
		}

		/* Free inactive token sessions when it is no longer needed. */
		if (pReactorWorker->freeInvalidTokenSessions.count != 0)
		{
			RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->freeInvalidTokenSessions, pLink)
			{
				RsslReactorTokenSessionImpl* pTokenSessionImpl = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenSessionImpl, invalidSessionLink, pLink);
				if (pTokenSessionImpl)
				{	/* Invalid token sessions is added to the freeInvalidTokenSessions queue only when there is no ReactorChannel for V1 OAuth associated with it. */
					if (pTokenSessionImpl->waitingForResponseOfExplicitSD == 0)
					{
						if (pTokenSessionImpl->invalidSessionLink.next != NULL && pTokenSessionImpl->invalidSessionLink.prev != NULL)
							rsslQueueRemoveLink(&pReactorWorker->freeInvalidTokenSessions, &pTokenSessionImpl->invalidSessionLink);

						rsslFreeReactorTokenSessionImpl(pTokenSessionImpl);
					}
				}
			}
		}
	}
}

RsslRet _reactorWorkerHandlePingTimeout(RsslReactorChannelImpl* pReactorChannel, RsslReactorWorker* pReactorWorker, RsslReactorImpl* pReactorImpl)
{
	RsslBool sendPingMessage = RSSL_TRUE;
	RsslRet ret;
	/* Checks whether to send a ping message for the JSON protocol. */
	if (pReactorChannel->reactorChannel.pRsslChannel->protocolType == RSSL_JSON_PROTOCOL_TYPE)
	{
		sendPingMessage = pReactorChannel->sendWSPingMessage;
	}

	if (pReactorChannel->reactorChannel.pRsslChannel->state == RSSL_CH_STATE_ACTIVE && sendPingMessage)
	{
		/* Check if the elapsed time is greater than our ping-send interval. */
		if ((pReactorWorker->lastRecordedTimeMs - pReactorChannel->lastPingSentMs) > pReactorChannel->reactorChannel.pRsslChannel->pingTimeout * 1000 * pingIntervalFactor)
		{

			/* If so, send a ping. */
			ret = rsslPing(pReactorChannel->reactorChannel.pRsslChannel, &pReactorChannel->channelWorkerCerr.rsslError);
			if (ret < 0)
			{
				// If we have sent the preferred host reconnection complete event, do not send failure, this will be handled naturally by the preferred host process.
				if (pReactorChannel->sentReconnectCompleteEvent == RSSL_FALSE)
				{
					rsslSetErrorInfoLocation(&pReactorChannel->channelWorkerCerr, __FILE__, __LINE__);
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						return RSSL_RET_FAILURE;
				}
			}
			else
			{
				if ((pReactorChannel->statisticFlags & RSSL_RC_ST_PING) && pReactorChannel->pChannelStatistic)
				{
					RsslReactorChannelPingEvent* pEvent = (RsslReactorChannelPingEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->pParentReactor->reactorEventQueue);
					rsslClearReactorChannelPingEvent(pEvent);

					pEvent->pReactorChannel = (RsslReactorChannel*)pReactorChannel;

					if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
						== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						return RSSL_RET_FAILURE;
					}
				}

				pReactorChannel->lastPingSentMs = pReactorWorker->lastRecordedTimeMs;
				_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->reactorChannel.pRsslChannel->pingTimeout * 1000 * pingIntervalFactor));
			}
		}
		else
		{
			/* Otherwise, figure out when to wake up again. (Ping interval - (current time - time of last ping). */
			_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->lastPingSentMs + (RsslInt64)(pReactorChannel->reactorChannel.pRsslChannel->pingTimeout * 1000 * pingIntervalFactor) - pReactorWorker->lastRecordedTimeMs));
		}
	}

	return RSSL_RET_SUCCESS;
}
RsslRet _reactorWorkerHandlePreferredHostTimeout(RsslReactorChannelImpl* pReactorChannel, RsslReactorWorker* pReactorWorker, RsslReactorImpl* pReactorImpl)
{
	RsslErrorInfo errorInfo;
	/* Preferred Host */
	/* Checks whether to perform a fallback to the preferred host when a detection time is specified. */
	if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions == RSSL_TRUE
		&& pReactorChannel->preferredHostNextReconnectMs > 0)
	{
		RsslPreferredHostOptions* pPreferredHostOpts = &pReactorChannel->preferredHostOptions;

		if (_writeDebugInfoFallbackToPreferredHost(pReactorImpl, pReactorChannel, "Preferred host: Time interval triggered to attempt switching to preferred host", &errorInfo) != RSSL_RET_SUCCESS)
			return RSSL_RET_FAILURE;

		// If this channel is already in a preferred host operation, just continue and do not re-set the next timer(it will be re-set once the operation completes)
		if (pReactorChannel->connectingToPreferredHost == RSSL_TRUE)
		{
			return RSSL_RET_SUCCESS;
		}

		/* Check if the elapsed time is greater than the next time to switch over. */
		if (pReactorChannel->preferredHostNextReconnectMs <= pReactorWorker->lastRecordedTimeMs)
		{
			pReactorChannel->preferredHostNextReconnectMs = 0;

			// If warm standby is enabled and the fallbackwithinwsbgroup flag is TRUE, send the fallback in group event to the reactor.
			if (_reactorHandlesWarmStandby(pReactorChannel) == RSSL_TRUE && pReactorChannel->preferredHostOptions.fallBackWithInWSBGroup == RSSL_TRUE)
			{
				RsslReactorWarmStandbyGroupImpl* pWarmStandByGroupImpl = &pReactorChannel->pWarmStandByHandlerImpl->warmStandbyGroupList[pReactorChannel->pWarmStandByHandlerImpl->currentWSyGroupIndex];

				/* Checks whether the WSB channel needs to fallback to the starting server for the current WSB group as the PHFallBackWithInWSBGroup option is set to true. */
				if (pWarmStandByGroupImpl->warmStandbyMode == RSSL_RWSB_MODE_LOGIN_BASED && pReactorChannel->pWarmStandByHandlerImpl->pStartingReactorChannel->channelSetupState != RSSL_RC_CHST_READY)
				{
					// Initiate the fallback procedure to switch to the starting sever of the current WSB group.
					// Send a preferred host START_FALLBACK event to the worker thread.
					RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorWorker.workerQueue);

					rsslClearReactorChannelEventImpl(pEvent);
					pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RCIMPL_CET_PREFERRED_HOST_START_FALLBACK;
					pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
					if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorWorker.workerQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorChannel->channelWorkerCerr))
						return RSSL_RET_FAILURE;
				}
				else
				{
					RsslReactorWarmStandbyEvent* pWSBEvent = (RsslReactorWarmStandbyEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);

					rsslClearReactorWarmStandbyEvent(pWSBEvent);
					pWSBEvent->reactorWarmStandByEventType = RSSL_RCIMPL_WSBET_PREFERRED_HOST_FALLBACK_IN_GROUP;
					pWSBEvent->pReactorChannel = (RsslReactorChannel*)pReactorChannel;
					if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pWSBEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorChannel->channelWorkerCerr))
					{
						return RSSL_RET_FAILURE;
					}

					pReactorChannel->preferredHostNextReconnectMs =
						getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);
					if (pReactorChannel->preferredHostNextReconnectMs > 0)
					{
						_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
					}
				}
			}
			/* Check that pReactorChannel is not preferred host */
			else if (!isCurrentReactorChannelPreferred(pReactorChannel))
			{
				// Preferred host. Initiate the fallback procedure. 
				// Send a preferred host START_FALLBACK event to the worker thread.
				RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorWorker.workerQueue);

				rsslClearReactorChannelEventImpl(pEvent);
				pEvent->channelEvent.channelEventType = (RsslReactorChannelEventType)RSSL_RCIMPL_CET_PREFERRED_HOST_START_FALLBACK;
				pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
				if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorWorker.workerQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorChannel->channelWorkerCerr))
					return RSSL_RET_FAILURE;
			}
			else
			{
				// Send the no fallback event and re-calculate the next time.
				RsslReactorChannelEventImpl* pEvent = (RsslReactorChannelEventImpl*)rsslReactorEventQueueGetFromPool(&pReactorChannel->eventQueue);
				rsslClearReactorChannelEventImpl(pEvent);
				pEvent->channelEvent.channelEventType = RSSL_RC_CET_PREFERRED_HOST_NO_FALLBACK;
				pEvent->channelEvent.pReactorChannel = (RsslReactorChannel*)pReactorChannel;
				pEvent->channelEvent.pError = &pReactorChannel->channelWorkerCerr;

				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_SUCCESS, RSSL_RET_SUCCESS, __FILE__, __LINE__,
					"Channel is already connected to the Preferred Host.");

				if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->eventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorChannel->channelWorkerCerr))
					return RSSL_RET_FAILURE;
				/* Calculate the new time to switch over to the preferred host if necessary. */
				pReactorChannel->preferredHostNextReconnectMs =
					getNextFallbackPreferredHostTime(&pReactorChannel->preferredHostOptions, pReactorWorker->lastRecordedTimeMs);
				if (pReactorChannel->preferredHostNextReconnectMs > 0)
				{
					_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
				}
			}
		}
		else
		{
			_reactorWorkerCalculateNextTimeout(pReactorImpl, (RsslUInt32)(pReactorChannel->preferredHostNextReconnectMs - pReactorWorker->lastRecordedTimeMs));
		}
	}
	return RSSL_RET_SUCCESS;
}

void _reactorWorkerShutdown(RsslReactorImpl *pReactorImpl, RsslErrorInfo *pErrorInfo)
{
	RsslReactorStateEvent *pEvent = (RsslReactorStateEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;

	/* Send reactor shutdown request to reactor */
	rsslClearReactorEvent(pEvent);
	pEvent->reactorEventType = RSSL_RCIMPL_STET_SHUTDOWN;
	pEvent->pErrorInfo = &pReactorImpl->reactorWorker.workerCerr;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		return;

	/* Wait for reactor to send back shutdown request */
	while (RSSL_TRUE)
	{
		RsslRet ret;

		pEvent = (RsslReactorStateEvent*)rsslReactorEventQueueGet(&pReactorImpl->reactorWorker.workerQueue, pReactorImpl->maxEventsInPool, &ret);
		if (!RSSL_ERROR_INFO_CHECK(ret >= RSSL_RET_SUCCESS, ret, &pReactorWorker->workerCerr))
			return;

		if (pEvent && pEvent->base.eventType == RSSL_RCIMPL_ET_REACTOR && pEvent->reactorEventType == RSSL_RCIMPL_STET_SHUTDOWN)
		{
			_reactorWorkerHandleShutdownRequest(pReactorImpl, pErrorInfo);
			return;
		}
	}
}

void _reactorWorkerHandleShutdownRequest(RsslReactorImpl *pReactorImpl, RsslErrorInfo *pErrorInfo)
{
	RsslReactorChannelImpl *pReactorChannel;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslQueueLink *pLink;

	RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->activeChannels, pLink)
	{
		pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);
		_reactorWorkerMoveChannel(&pReactorWorker->inactiveChannels, pReactorChannel);
	}

	RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->initializingChannels, pLink)
	{
		pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);
		_reactorWorkerMoveChannel(&pReactorWorker->inactiveChannels, pReactorChannel);
	}

	RSSL_QUEUE_FOR_EACH_LINK(&pReactorWorker->reconnectingChannels, pLink)
	{
		pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorChannelImpl, workerLink, pLink);
		_reactorWorkerMoveChannel(&pReactorWorker->inactiveChannels, pReactorChannel);
	}
	
	return;
}

RsslRet _reactorWorkerProcessNewChannel(RsslReactorImpl *pReactorImpl, RsslReactorChannelImpl *pReactorChannel)
{
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslChannel* pRsslChannel;
	RsslNotifierEvent* pWorkerNotifierEvent;

	RsslBool preferredHostInProgress = RSSL_FALSE;
	char* extraErrorText = "";

	if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions
		&& pReactorChannel->connectingToPreferredHost
		&& pReactorChannel->pRsslPreferredHostChannel != NULL)
	{
		/* Fallback to the preferred host was initiated by timeout or as a function call. */
		/* pRsslPreferredHostChannel is initializing now */
		preferredHostInProgress = RSSL_TRUE;
		extraErrorText = " Preferred";
		pRsslChannel = pReactorChannel->pRsslPreferredHostChannel;
		pWorkerNotifierEvent = pReactorChannel->pWorkerPreferredHostNotifierEvent;
	}
	else
	{
		pRsslChannel = pReactorChannel->reactorChannel.pRsslChannel;
		pWorkerNotifierEvent = pReactorChannel->pWorkerNotifierEvent;
	}

	/* Add channel to descriptor set */
	if (rsslNotifierAddEvent(pReactorWorker->pNotifier, pWorkerNotifierEvent, (int)pRsslChannel->socketId, pReactorChannel) < 0)
	{
		rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to add notifier event for initializing channel.%s", extraErrorText);
		return RSSL_RET_FAILURE;
	}

	if (rsslNotifierRegisterWrite(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
	{
		rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to register write notification for initializing channel.%s", extraErrorText);
		return RSSL_RET_FAILURE;
	}

	switch (pRsslChannel->state)
	{
		case RSSL_CH_STATE_INITIALIZING:
		{
			_reactorWorkerMoveChannel(&pReactorWorker->initializingChannels, pReactorChannel);

			_reactorWorkerCalculateNextTimeout(pReactorImpl, pReactorChannel->initializationTimeout*1000);
			pReactorChannel->initializationStartTimeMs = pReactorWorker->lastRecordedTimeMs;
			if (rsslNotifierRegisterRead(pReactorWorker->pNotifier, pWorkerNotifierEvent) < 0)
			{
 				rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
					"Failed to register read notification for initializing channel.%s", extraErrorText);
				return RSSL_RET_FAILURE;
			}
			return RSSL_RET_SUCCESS;
		}
		case RSSL_CH_STATE_ACTIVE:
		{
			_reactorWorkerMoveChannel(&pReactorWorker->activeChannels, pReactorChannel);
			// Process Channel up handles both preferred host and non-preferred host.
			return _reactorWorkerProcessChannelUp(pReactorImpl, pReactorChannel);
		}
		default:
		{
			if (!preferredHostInProgress)
			{
				/* Channel failed, set the channelSetupState to INIT_FAIL so _reactorHandleChannelDown handles the down event correctly */
				pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT_FAIL;
				return _reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr);
			}
			else
			{
				/* Only set an error about failure on connect to the preferred host. */
				/* The current non-preferred channel continue to work. */
				return _reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel);
			}
		}
	}
	return RSSL_RET_SUCCESS;
}

static RsslRet _reactorWorkerRegisterEventForRestClient(RsslReactorWorker *pReactorWorker, RsslReactorImpl *pReactorImpl)
{
	if (!pReactorImpl->registeredRsslRestClientEventFd)
	{
		if (rsslNotifierAddEvent(pReactorWorker->pNotifier, pReactorImpl->pWorkerNotifierEvent, (int)(pReactorImpl->pRestClient->eventFd), pReactorImpl->pRestClient) < 0)
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to add notifier event for RsslRestClient events");
			return RSSL_RET_FAILURE;
		}

		if (rsslNotifierRegisterRead(pReactorWorker->pNotifier, pReactorImpl->pWorkerNotifierEvent) < 0)
		{
			rsslSetErrorInfo(&pReactorWorker->workerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to register read notifier events for RsslRestClient.");
			return RSSL_RET_FAILURE;
		}
					
		pReactorImpl->registeredRsslRestClientEventFd = RSSL_TRUE;
	}

	return RSSL_RET_SUCCESS;
}

static void _reactorWorkerFreeChannelRDMMsgs(RsslReactorChannelImpl *pReactorChannel)
{
	int i = 0;
	/* Free any copied RDM messages. */
	switch(pReactorChannel->channelRole.base.roleType)
	{
		case RSSL_RC_RT_OMM_CONSUMER:
		{
			RsslReactorOMMConsumerRole *pConsRole = (RsslReactorOMMConsumerRole*)&pReactorChannel->channelRole;

			if (pReactorChannel->deepCopyRole == RSSL_TRUE)
			{
				if (pConsRole->pLoginRequestList != NULL)
				{
					RsslReactorOMMConsumerRole* pHandlerConsRole = NULL;

					if (pReactorChannel->pWarmStandByHandlerImpl != NULL)
						pHandlerConsRole = (RsslReactorOMMConsumerRole*)&pReactorChannel->pWarmStandByHandlerImpl->mainReactorChannelImpl.channelRole;

					/* A standby channel may own a copied login request while borrowing the handler's credential list. */
					if (pHandlerConsRole != NULL && pConsRole->pLoginRequestList == pHandlerConsRole->pLoginRequestList)
					{
						/* Reconnection may have replaced the private request with a shared list entry. */
						if (pConsRole->pLoginRequest != NULL && _reactorLoginRequestIsShared(pConsRole) == RSSL_FALSE)
						{
							free(pConsRole->pLoginRequest);
						}
					}
					else
					{
						for (i = 0; i < pConsRole->loginRequestMsgCredentialCount; i++)
						{
							if (pConsRole->pLoginRequestList[i]->loginRequestMsg)
							{
								free(pConsRole->pLoginRequestList[i]->loginRequestMsg);
								pConsRole->pLoginRequestList[i]->loginRequestMsg = NULL;
							}
						}

						/* pLoginRequestList[0] is the base of the single contiguous struct array allocated in _reactorChannelCopyRole (via tmpLoginRequestArray) */
						if (pConsRole->loginRequestMsgCredentialCount > 0)
							free(pConsRole->pLoginRequestList[0]);

						free(pConsRole->pLoginRequestList);
					}

					pConsRole->pLoginRequestList = NULL;
					/* This has already been free'd in the above */
					pConsRole->pLoginRequest = NULL;
				}
				/* If the login request message list exists, pLoginRequest is a pointer to one of the list elements, so it does not need to be specifically free'd */
				else if (pConsRole->pLoginRequest)
				{
					free(pConsRole->pLoginRequest);
					pConsRole->pLoginRequest = NULL;
				}

				/* We only copy the oAuth credential list, not the pOAuthCredential element */
				if (pConsRole->pOAuthCredentialList)
				{
					for (i = 0; i < pConsRole->oAuthCredentialCount; i++)
					{
						if (pConsRole->pOAuthCredentialList[i])
						{
							// Clear out all of the credential information
							if (pConsRole->pOAuthCredentialList[i]->clientId.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->clientId.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->clientId.length));

							if (pConsRole->pOAuthCredentialList[i]->clientSecret.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->clientSecret.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->clientSecret.length));

							if (pConsRole->pOAuthCredentialList[i]->clientJWK.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->clientJWK.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->clientJWK.length));

							if (pConsRole->pOAuthCredentialList[i]->password.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->password.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->password.length));

							if (pConsRole->pOAuthCredentialList[i]->tokenScope.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->tokenScope.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->tokenScope.length));

							if (pConsRole->pOAuthCredentialList[i]->userName.data)
								memset((void*)(pConsRole->pOAuthCredentialList[i]->userName.data), 0, (size_t)(pConsRole->pOAuthCredentialList[i]->userName.length));

							memset((void*)pConsRole->pOAuthCredentialList[i], 0, sizeof(RsslReactorOAuthCredential));
							free((void*)pConsRole->pOAuthCredentialList[i]);
						}
					}
					free(pConsRole->pOAuthCredentialList);

					pConsRole->pOAuthCredentialList = NULL;
					pConsRole->pOAuthCredential = NULL;

				}
				else if (pConsRole->pOAuthCredential)
				{
					free(pConsRole->pOAuthCredential);

					pConsRole->pOAuthCredential = NULL;
				}

				if (pReactorChannel->pTokenSessionList != NULL)
				{
					free(pReactorChannel->pTokenSessionList);
					pReactorChannel->pTokenSessionList = NULL;
				}
				else if (pReactorChannel->pCurrentTokenSession != NULL)
				{
					free(pReactorChannel->pCurrentTokenSession);
				}

				pReactorChannel->pCurrentTokenSession = NULL;
			}

			if (pConsRole->pDirectoryRequest)
			{
				free(pConsRole->pDirectoryRequest);
				pConsRole->pDirectoryRequest = NULL;
			}

			pReactorChannel->deepCopyRole = RSSL_FALSE;


			break;
		}

		case RSSL_RC_RT_OMM_NI_PROVIDER:
		{
			RsslReactorOMMNIProviderRole *pNIProvRole = (RsslReactorOMMNIProviderRole*)&pReactorChannel->channelRole;

			if (pNIProvRole->pLoginRequest)
			{
				free(pNIProvRole->pLoginRequest);
				pNIProvRole->pLoginRequest = NULL;
			}

			if (pNIProvRole->pDirectoryRefresh)
			{
				free(pNIProvRole->pDirectoryRefresh);
				pNIProvRole->pDirectoryRefresh = NULL;
			}

			break;
		}

		default:
			break;
	}
}

static void _reactorWorkerFreeRsslReactorOAuthCredentialRenewal(RsslReactorOAuthCredentialRenewalImpl *pReactorOAuthCredentialRenewalImpl)
{
	if (pReactorOAuthCredentialRenewalImpl->pParentTokenSession == 0)
	{
		free(pReactorOAuthCredentialRenewalImpl->rsslAccessTokenRespBuffer.data);
		free(pReactorOAuthCredentialRenewalImpl->rsslPostDataBodyBuf.data);
		free(pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data);
		free(pReactorOAuthCredentialRenewalImpl);
	}
}

static RsslRestRequestArgs* _reactorWorkerCreateRequestArgsForRefreshToken(RsslReactorTokenSessionImpl *pReactorTokenSession, RsslReactorImpl *pRsslReactor,
	RsslErrorInfo* pError)
{
	RsslRestHeader  *pRsslRestAcceptHeader;
	RsslRestHeader  *pRsslRestContentTypeHeader;
	RsslUInt32 neededSize = 0;
	RsslRestRequestArgs *pRequestArgs = 0;
	RsslBuffer *pRsslUserNameEncodedUrl = 0;
	RsslBool	deallocateUserNameEncodedBuffer = RSSL_FALSE;
	RsslReactorOAuthCredential *pReactorOAuthCredential = pReactorTokenSession->pOAuthCredential;
	RsslBuffer* pUserName = &pReactorOAuthCredential->userName;
	RsslBool	hasClientSecret = RSSL_FALSE;
	char* pCurPos = 0;
	RsslBuffer clientId = RSSL_INIT_BUFFER;
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)pReactorTokenSession->pReactor;

	pRsslUserNameEncodedUrl = rsslRestEncodeUrlData(pUserName, &pError->rsslError);

	if (pError->rsslError.rsslErrorId == RSSL_RET_FAILURE)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to encode URL for the HTTP data body.");

		return 0;
	}

	if (pUserName != pRsslUserNameEncodedUrl)
	{
		pUserName = pRsslUserNameEncodedUrl;
		deallocateUserNameEncodedBuffer = RSSL_TRUE;
	}

	pRequestArgs = (RsslRestRequestArgs*)malloc(sizeof(RsslRestRequestArgs));

	if (pRequestArgs == 0) goto memoryAllocationFailed;

	rsslClearRestRequestArgs(pRequestArgs);

	if (pReactorOAuthCredential->clientId.length && pReactorOAuthCredential->clientId.data)
	{
		clientId = pReactorOAuthCredential->clientId;
	}
	else
	{
		clientId = *pUserName;
	}

	neededSize = rssl_rest_grant_type_refresh_token_text.length + rssl_rest_username_text.length + pUserName->length +
		rssl_rest_client_id_text.length + clientId.length + rssl_rest_refresh_token_text.length +
		pReactorTokenSession->tokenInformation.refreshToken.length + 1;

	if (pReactorOAuthCredential->clientSecret.length && pReactorOAuthCredential->clientSecret.data)
	{
		hasClientSecret = RSSL_TRUE;
		neededSize += rssl_rest_client_secret_text.length + pReactorOAuthCredential->clientSecret.length;
	}

	neededSize += (RsslUInt32)(sizeof(RsslRestHeader) * 2);

	if (pReactorTokenSession->rsslPostDataBodyBuf.length < neededSize)
	{
		free(pReactorTokenSession->rsslPostDataBodyBuf.data);
		pReactorTokenSession->rsslPostDataBodyBuf.length = neededSize;
		pReactorTokenSession->rsslPostDataBodyBuf.data = (char*)malloc(neededSize);

		if (pReactorTokenSession->rsslPostDataBodyBuf.data == 0)
		{
			rsslClearBuffer(&pReactorTokenSession->rsslPostDataBodyBuf);
			goto memoryAllocationFailed;
		}
	}

	memset(pReactorTokenSession->rsslPostDataBodyBuf.data, 0, pReactorTokenSession->rsslPostDataBodyBuf.length);

	pRequestArgs->httpBody.data = pReactorTokenSession->rsslPostDataBodyBuf.data;

	strncat(pRequestArgs->httpBody.data, rssl_rest_grant_type_refresh_token_text.data, rssl_rest_grant_type_refresh_token_text.length);
	strncat(pRequestArgs->httpBody.data, rssl_rest_username_text.data, rssl_rest_username_text.length);
	strncat(pRequestArgs->httpBody.data, pUserName->data, pUserName->length);
	strncat(pRequestArgs->httpBody.data, rssl_rest_client_id_text.data, rssl_rest_client_id_text.length);
	strncat(pRequestArgs->httpBody.data, clientId.data, clientId.length);
	if (hasClientSecret)
	{
		strncat(pRequestArgs->httpBody.data, rssl_rest_client_secret_text.data, rssl_rest_client_secret_text.length);
		strncat(pRequestArgs->httpBody.data, pReactorOAuthCredential->clientSecret.data, pReactorOAuthCredential->clientSecret.length);
	}
	strncat(pRequestArgs->httpBody.data, rssl_rest_refresh_token_text.data, rssl_rest_refresh_token_text.length);
	strncat(pRequestArgs->httpBody.data, pReactorTokenSession->tokenInformation.refreshToken.data, pReactorTokenSession->tokenInformation.refreshToken.length);
	pRequestArgs->httpBody.length = (RsslUInt32)strlen(pRequestArgs->httpBody.data);

	pCurPos = (pRequestArgs->httpBody.data + pRequestArgs->httpBody.length + 1); // Adding 1 for null terminate string
	pRsslRestAcceptHeader = (RsslRestHeader*)pCurPos;

	rsslClearRestHeader(pRsslRestAcceptHeader);
	pRsslRestAcceptHeader->key.data = rssl_rest_accept_text.data;
	pRsslRestAcceptHeader->key.length = rssl_rest_accept_text.length;
	pRsslRestAcceptHeader->value.data = rssl_rest_application_json_text.data;
	pRsslRestAcceptHeader->value.length = rssl_rest_application_json_text.length;
	rsslQueueAddLinkToBack(&pRequestArgs->httpHeaders, &pRsslRestAcceptHeader->queueLink);

	pRsslRestContentTypeHeader = (RsslRestHeader*)(pCurPos + sizeof(RsslRestHeader));

	rsslClearRestHeader(pRsslRestContentTypeHeader);
	pRsslRestContentTypeHeader->key.data = rssl_rest_content_type_text.data;
	pRsslRestContentTypeHeader->key.length = rssl_rest_content_type_text.length;
	pRsslRestContentTypeHeader->value.data = rssl_rest_application_form_urlencoded_text.data;
	pRsslRestContentTypeHeader->value.length = rssl_rest_application_form_urlencoded_text.length;
	rsslQueueAddLinkToBack(&pRequestArgs->httpHeaders, &pRsslRestContentTypeHeader->queueLink);

	pRequestArgs->httpMethod = RSSL_REST_HTTP_POST;
	pRequestArgs->url.data = pReactorTokenSession->sessionAuthUrl.data;
	pRequestArgs->url.length = pReactorTokenSession->sessionAuthUrl.length;

	if (deallocateUserNameEncodedBuffer)
	{
		free(pRsslUserNameEncodedUrl->data);
		free(pRsslUserNameEncodedUrl);
	}

	pRequestArgs->pUserSpecPtr = pReactorTokenSession;

	/* Assigned the request timeout in seconds */
	pRequestArgs->requestTimeOut = pReactorImpl->restRequestTimeout;

	return pRequestArgs;

memoryAllocationFailed:

	if (deallocateUserNameEncodedBuffer)
	{
		free(pRsslUserNameEncodedUrl->data);
		free(pRsslUserNameEncodedUrl);
	}

	if (pRequestArgs) free(pRequestArgs);

	rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Failed to allocate memory for creating request arguments for the token service using the refresh token.");

	return 0;
}

static void notifySensitiveInfoReq(RsslReactorTokenSessionImpl* pTokenSession, RsslReactorWorker* pReactorWorker)
{
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)pTokenSession->pReactor;
	RsslReactorCredentialRenewalEvent *pEvent = (RsslReactorCredentialRenewalEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	rsslClearReactorCredentialRenewalEvent(pEvent);

	pEvent->pOAuthCredentialEventCallback = pTokenSession->pOAuthCredential->pOAuthCredentialEventCallback;
	pEvent->reactorCredentialRenewalEventType = RSSL_RCIMPL_CRET_RENEWAL_CALLBACK;
	pEvent->pTokenSessionImpl = pTokenSession;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
		== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

static void notifyLoginRenewalReq(RsslReactorChannelImpl* pChannelImpl, RsslReactorLoginRequestMsgCredential* pRequestCredentals, RsslReactorWorker* pReactorWorker)
{
	RsslReactorImpl* pReactorImpl = pChannelImpl->pParentReactor;
	RsslReactorLoginCredentialRenewalEvent* pEvent = (RsslReactorLoginCredentialRenewalEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	rsslClearReactorLoginCredentialRenewalEvent(pEvent);

	pEvent->pReactorChannel = (RsslReactorChannel*)pChannelImpl;
	pEvent->pRequest = pRequestCredentals;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
		== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

static void _reactorWorkerPreferredHostApplyNewOpts(RsslReactorChannelImpl* pReactorChannel,
		RsslPreferredHostOptions* pNewPreferredHostOpts)
{
	if (pReactorChannel->preferredHostOptions.detectionTimeSchedule.data != NULL)
	{
		free(pReactorChannel->preferredHostOptions.detectionTimeSchedule.data);
		pReactorChannel->preferredHostOptions.detectionTimeSchedule.data = NULL;
		pReactorChannel->preferredHostOptions.detectionTimeSchedule.length = 0;
	}

	// Shallow copy the options, any allocated detection time schdule buffer will get transfered
	pReactorChannel->preferredHostOptions = *pNewPreferredHostOpts;
}

static void handlingAuthRequestFailure(RsslReactorTokenSessionImpl* pReactorTokenSession, RsslReactorWorker* pReactorWorker)
{
	RsslReactorTokenMgntEvent *pEvent;
	RsslReactorChannelImpl *pReactorChannel;
	RsslReactorConnectInfoImpl *pReactorConnectInfoImpl;
	RsslQueueLink *pLink;
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl *)pReactorTokenSession->pReactor;
	RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = NULL;
	RsslBool notifyChannelWarning = RSSL_FALSE;

	RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
	{
		pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

		if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
		{
			pReactorChannel->reconnectAttemptLimit = 0;
		}

		pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

		/* Gets RsslReactorErrorInfoImpl for a channel from the pool. */
		pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
		rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
		rsslCopyErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, &pReactorTokenSession->tokenSessionWorkerCerr);

		notifyChannelWarning = (pReactorChannel->reactorChannel.pRsslChannel && (pReactorChannel->reactorChannel.pRsslChannel->state == RSSL_CH_STATE_ACTIVE));

		/* Increase the reference count for notifying the channel warning  */
		if (notifyChannelWarning)
			pReactorErrorInfoImpl->referenceCount++;

		// Notifies users with pAuthTokenEventCallback and the session matches with the current session on the channel if exists otherwise the RSSL_RC_CET_WARNING event when the channel is active
		if (pReactorConnectInfoImpl->base.pAuthTokenEventCallback && pReactorChannel->pCurrentTokenSession != NULL && pReactorChannel->pCurrentTokenSession->pSessionImpl == pReactorTokenSession)
		{
			pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->pParentReactor->reactorEventQueue);
			rsslClearReactorTokenMgntEvent(pEvent);

			pEvent->pTokenSessionImpl = pReactorTokenSession;
			pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;
			pEvent->pReactorChannel = &pReactorChannel->reactorChannel;
			pEvent->pAuthTokenEventCallback = pReactorConnectInfoImpl->base.pAuthTokenEventCallback;
			pReactorErrorInfoImpl->referenceCount++;
			pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

			if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
				== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}
		}

		// Check to see if this is registered to a preferred host in operation
		if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions == RSSL_TRUE && pReactorChannel->connectingToPreferredHost == RSSL_TRUE
			 && pReactorChannel->pPreferredHostTokenSesion != NULL && pReactorChannel->pPreferredHostTokenSesion->pSessionImpl == pReactorTokenSession)
		{
			if (pReactorConnectInfoImpl->base.pAuthTokenEventCallback)
			{
				pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->pParentReactor->reactorEventQueue);
				rsslClearReactorTokenMgntEvent(pEvent);

				pEvent->pTokenSessionImpl = pReactorTokenSession;
				pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;
				pEvent->pReactorChannel = &pReactorChannel->reactorChannel;
				pEvent->pAuthTokenEventCallback = pReactorConnectInfoImpl->base.pAuthTokenEventCallback;
				pReactorErrorInfoImpl->referenceCount++;
				pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

				if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
					== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
				{
					_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
					return;
				}
			}

			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}
		}

		if (notifyChannelWarning)
		{
			pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorChannel->pParentReactor->reactorEventQueue);
			rsslClearReactorTokenMgntEvent(pEvent);

			pEvent->pTokenSessionImpl = pReactorTokenSession;
			pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_CHANNEL_WARNING;
			pEvent->pReactorChannel = &pReactorChannel->reactorChannel;
			pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

			if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorChannel->pParentReactor->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
				== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}
		}
		else if ((pReactorChannel->reactorChannel.pRsslChannel == NULL) || (pReactorChannel->reactorChannel.pRsslChannel->state == RSSL_CH_STATE_CLOSED))
		{
			/* Notify error back to the application via the channel event */
			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}
		}

		

		/* Do not shut down the channel right now, if it's already connected somewhere else. */
		if (pReactorChannel->pCurrentTokenSession != NULL && pReactorChannel->pCurrentTokenSession->pSessionImpl == pReactorTokenSession)
		{
			if (pReactorTokenSession->tokenSessionState == RSSL_RC_TOKEN_SESSION_IMPL_STOP_REQUESTING)
			{
				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_STOP_REQUESTING;
			}
			else
			{
				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
			}
		}
	}

	if (pReactorTokenSession->tokenSessionState != RSSL_RC_TOKEN_SESSION_IMPL_STOP_REQUESTING)
	{
		/* Setting this flag to resend the authentication request with password */
		if (pReactorTokenSession->tokenMgntEventType == RSSL_RCIMPL_TKET_REISSUE_NO_REFRESH ||
			pReactorTokenSession->tokenMgntEventType == RSSL_RCIMPL_TKET_REISSUE)
		{
			if (pReactorTokenSession->reissueTokenAttemptLimit == -1) /* there is no limit. */
			{
				pReactorTokenSession->resendFromFailure = 1;
				RTR_ATOMIC_SET(pReactorTokenSession->sendTokenRequest, 1);
				pReactorTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + pReactorImpl->reissueTokenAttemptInterval;
			}
			else if (pReactorTokenSession->reissueTokenAttemptLimit > 0)
			{
				--pReactorTokenSession->reissueTokenAttemptLimit;
				pReactorTokenSession->resendFromFailure = 1;
				RTR_ATOMIC_SET(pReactorTokenSession->sendTokenRequest, 1);
				pReactorTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + pReactorImpl->reissueTokenAttemptInterval;
			}
			else
			{
				/* Indicates that the Reactor will not attempt to send token reissue request. */
				RTR_ATOMIC_SET(pReactorTokenSession->stopTokenRequest, 1);
				pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_STOP_REQUESTING;
			}
		}
	}
	else
	{
		/* Indicates that the Reactor will not attempt to send token reissue request. */
		RTR_ATOMIC_SET(pReactorTokenSession->stopTokenRequest, 1);
	}
}

static void rsslRestServiceDiscoveryResponseCallback(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorChannelImpl *pReactorChannel = (RsslReactorChannelImpl*)event->closure;
	RsslError rsslError;
	RsslReactorConnectInfoImpl* pReactorConnectInfoImpl = NULL;
	RsslReactorWorker *pReactorWorker = &pReactorChannel->pParentReactor->reactorWorker;
	RsslReactorImpl *pReactorImpl = pReactorChannel->pParentReactor;
	RsslReactorTokenSessionImpl *pTokenSessionImpl = pReactorChannel->pCurrentTokenSession->pSessionImpl;
	RsslBool preferredHostInProgress = RSSL_FALSE;
	RsslChannel* pRsslChannel = NULL;

	if (pReactorChannel->preferredHostOptions.enablePreferredHostOptions && pReactorChannel->connectingToPreferredHost)
	{
		// We've initiated the preferred host operation.  This function should only be called once in the entire process, after this, the channel will be moved to another queue based on the 
		preferredHostInProgress = RSSL_TRUE;
	}

	if (preferredHostInProgress)
	{
		pReactorConnectInfoImpl = pReactorChannel->preferredHostConnectionOpts;
	}
	else
	{
		pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;
	}

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pReactorImpl, restresponse, &rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Set the HTTP response status code for the channel */
	pReactorChannel->httpStatusCode = restresponse->statusCode;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles,&event->handle->queueLink);
	pReactorChannel->pRestHandle = NULL;

	switch (restresponse->statusCode)
	{
		case 200: /* OK */
		{
			if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY)
			{
				RsslBuffer parseBuffer;
				RsslBuffer hostName;
				RsslBuffer port;

				parseBuffer.length = RSSL_REST_STORE_HOST_AND_PORT_BUF_SIZE;
				parseBuffer.data = (char*)malloc(parseBuffer.length);

				if (parseBuffer.data == 0)
				{
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
					return;
				}

				if (rsslRestParseEndpoint(&restresponse->dataBody, &pReactorConnectInfoImpl->base.location, &hostName, &port, &parseBuffer, &rsslError) != RSSL_RET_SUCCESS)
				{
					free(parseBuffer.data);
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_PARSE_RESP_FAILURE;

					rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
						"Failed to query host name and port from the RDP service discovery for the \"%s\" location", pReactorConnectInfoImpl->base.location.data);

					/* Notify error back to the application via the channel event */
					goto RequestFailed;
				}

				// Free the original copy if any such as empty string
				if (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address)
					free(pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address);

				pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address = (char*)malloc(hostName.length + 1);

				if (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address == 0)
				{
					free(parseBuffer.data);
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
					return;
				}

				strncpy(pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address, hostName.data, hostName.length + 1);

				// Free the original copy if any such as empty string
				if (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName)
					free(pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName);

				pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName = (char*)malloc(port.length + 1);

				if (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName == 0)
				{
					free(parseBuffer.data);
					free(pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address);
					pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address = 0;
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
					return;
				}

				strncpy(pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName, port.data, port.length + 1);
				free(parseBuffer.data);

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_ASSIGNED_HOST_PORT;
				pReactorConnectInfoImpl->reconnectEndpointAttemptCount = 0;

				if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
				{
					pReactorChannel->isInitialChannelConnect = RSSL_FALSE;
					/* notify application channel opened */
					if (_reactorWorkerProcessChannelOpened(pReactorImpl, pReactorChannel) != RSSL_RET_SUCCESS)
					{
						_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
						return;
					}
				}

				if (!(pRsslChannel = rsslConnect((&pReactorConnectInfoImpl->base.rsslConnectOptions), &pReactorChannel->channelWorkerCerr.rsslError)))
				{
					if (isReactorDebugLevelEnabled(pReactorImpl, RSSL_RC_DEBUG_LEVEL_CONNECTION))
					{
						if (pReactorImpl->pReactorDebugInfo == NULL || pReactorChannel->pChannelDebugInfo == NULL)
						{
							if (_initReactorAndChannelDebugInfo(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS)
							{
								_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
								return;
							}
						}

						pReactorChannel->pChannelDebugInfo->debugInfoState |= RSSL_RC_DEBUG_INFO_CHANNEL_CLOSE;

						_writeDebugInfo(pReactorImpl, "Reactor(0x%p), Reactor channel(0x%p) is RECONNECTING to RDP on channel fd="RSSL_REACTOR_SOCKET_PRINT_TYPE".]\n", pReactorImpl, pReactorChannel, pReactorChannel->reactorChannel.socketId);
					}

					if (!preferredHostInProgress)
					{
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
						return;
					}
					else
					{
						/* Only set an error about failure on connect to the preferred host. */
						/* The current non-preferred channel continue to work. */
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
							return;
						}
					}
				}
				else
				{
					RsslRet ret = RSSL_RET_SUCCESS;

					if (preferredHostInProgress)
					{
						pReactorChannel->pRsslPreferredHostChannel = pRsslChannel;
					}
					else
					{
						pReactorChannel->reactorChannel.pRsslChannel = pRsslChannel;

						/* Reset channel statistics as the new connection is established */
						if (pReactorChannel->pChannelStatistic)
						{
							rsslClearReactorChannelStatistic(pReactorChannel->pChannelStatistic);
						}
					}

					/* Set debug callback usage here. */
					if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
					{
						if (!preferredHostInProgress)
						{
							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
								_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
								return;
						}
						else
						{
							/* Only set an error about failure on connect to the preferred host. */
							/* The current non-preferred channel continue to work. */
							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerPreferredHostHandleChannelFailure(pReactorImpl, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							{
								_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
								return;
							}
						}
						return;
					}

					pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT;
					pReactorChannel->initializationTimeout = pReactorConnectInfoImpl->base.initializationTimeout;
					if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerProcessNewChannel(pReactorChannel->pParentReactor, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
					{
						_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
						return;
					}
				}
			}

			break;
		}
		case 301: /* Moved Permanently */
		case 308: /* Permanent Redirect */
		{
			RsslBuffer* uri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			if (uri != NULL)
			{
				RsslBuffer rsslBuffer;
				RsslRestRequestArgs *pRestRequestArgs;

				/* Ensure that there is no thread accessing the service discovery URL while updating it */
				RSSL_MUTEX_LOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex); 

				/* Copy the new URL to the rsslReactorImpl */
				if (uri->length > pReactorImpl->serviceDiscoveryURLBuffer.length)
				{
					free(pReactorImpl->serviceDiscoveryURLBuffer.data);
					pReactorImpl->serviceDiscoveryURLBuffer.length = uri->length + 1;
					pReactorImpl->serviceDiscoveryURLBuffer.data = (char*)malloc(pReactorImpl->serviceDiscoveryURLBuffer.length);
					if (pReactorImpl->serviceDiscoveryURLBuffer.data == 0)
					{
						RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);
						goto RequestFailed;
					}
				}

				memset(pReactorImpl->serviceDiscoveryURLBuffer.data, 0, pReactorImpl->serviceDiscoveryURLBuffer.length);
				pReactorImpl->serviceDiscoveryURL.data = pReactorImpl->serviceDiscoveryURLBuffer.data;
				pReactorImpl->serviceDiscoveryURL.length = uri->length - 1;
				memcpy(pReactorImpl->serviceDiscoveryURL.data, uri->data + 1, pReactorImpl->serviceDiscoveryURL.length);

				RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

				rsslClearBuffer(&rsslBuffer);
				if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorChannel->pParentReactor, &pReactorChannel->pParentReactor->serviceDiscoveryURL,
					pReactorConnectInfoImpl->transportProtocol, RSSL_RD_DP_INIT, &pTokenSessionImpl->tokenInformation.tokenType,
					&pTokenSessionImpl->tokenInformation.accessToken,
					&rsslBuffer, pReactorChannel, &pReactorChannel->channelWorkerCerr)) == 0)
				{
					goto RequestFailed;
				}

				_assignConnectionArgsToRequestArgs(&pReactorConnectInfoImpl->base.rsslConnectOptions,
					&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY;

				if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
					(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslError);

				if ((pReactorChannel->pRestHandle = rsslRestClientNonBlockingRequest(pReactorChannel->pParentReactor->pRestClient, pRestRequestArgs,
					rsslRestServiceDiscoveryResponseCallback,
					rsslRestErrorCallback,
					&pTokenSessionImpl->rsslServiceDiscoveryRespBuffer, &rsslError)) == 0)
				{
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
				}

				free(pRestRequestArgs);
				free(rsslBuffer.data);

				if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE)
				{
					goto RequestFailed;
				}
			}
			else
			{
				goto RequestFailed;
			}

			break;
		}
		case 302: /* Found (Previously "Moved temporarily") */
		case 303: /* See Other(Another URI using the GET method) */
		case 307: /* Temporary Redirect (Request method is not allowed to be changed) */
		{
			RsslBuffer* tempUri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			if (tempUri != NULL)
			{
				RsslBuffer rsslBuffer;
				RsslRestRequestArgs *pRestRequestArgs;

				if ( pReactorChannel->temporaryURLBufLength < (tempUri->length - 1) )
				{
					if (pReactorChannel->temporaryURL.data)
					{
						free(pReactorChannel->temporaryURL.data);
					}

					pReactorChannel->temporaryURLBufLength = tempUri->length - 1;
					pReactorChannel->temporaryURL.data = (char*)malloc(pReactorChannel->temporaryURLBufLength);
					if (pReactorChannel->temporaryURL.data == 0)
					{
						pReactorChannel->temporaryURLBufLength = 0;
						rsslClearBuffer(&pReactorChannel->temporaryURL);
						goto RequestFailed;
					}

					memset(pReactorChannel->temporaryURL.data, 0, pReactorChannel->temporaryURLBufLength);
					pReactorChannel->temporaryURL.length = pReactorChannel->temporaryURLBufLength;
				}
				else
				{
					memset(pReactorChannel->temporaryURL.data, 0, pReactorChannel->temporaryURLBufLength);
					pReactorChannel->temporaryURL.length = tempUri->length - 1;
				}

				memcpy(pReactorChannel->temporaryURL.data, tempUri->data + 1, pReactorChannel->temporaryURL.length);

				rsslClearBuffer(&rsslBuffer);
				if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorChannel->pParentReactor, &pReactorChannel->temporaryURL,
					pReactorConnectInfoImpl->transportProtocol, RSSL_RD_DP_INIT, &pTokenSessionImpl->tokenInformation.tokenType,
					&pTokenSessionImpl->tokenInformation.accessToken,
					&rsslBuffer, pReactorChannel, &pReactorChannel->channelWorkerCerr)) == 0)
				{
					goto RequestFailed;
				}

				_assignConnectionArgsToRequestArgs(&pReactorConnectInfoImpl->base.rsslConnectOptions,
					&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

				pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY;

				if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
					(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslError);

				if ((pReactorChannel->pRestHandle = rsslRestClientNonBlockingRequest(pReactorChannel->pParentReactor->pRestClient, pRestRequestArgs,
					rsslRestServiceDiscoveryResponseCallback,
					rsslRestErrorCallback,
					&pTokenSessionImpl->rsslServiceDiscoveryRespBuffer, &rsslError)) == 0)
				{
					pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
				}

				free(pRestRequestArgs);
				free(rsslBuffer.data);

				if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE)
				{
					goto RequestFailed;
				}
			}
			else
			{
				goto RequestFailed;
			}

			break;
		}
		case 400: /* Bad Request */
		case 401: /* Unauthorized */
		{
			RSSL_MUTEX_LOCK(&pTokenSessionImpl->accessTokenMutex);

			/* Clears the exiting access token before requesting it */
			rsslClearBuffer(&pTokenSessionImpl->tokenInformation.accessToken);

			RSSL_MUTEX_UNLOCK(&pTokenSessionImpl->accessTokenMutex);

			goto RequestFailed;
		}
		case 403: /* Forbidden */
		case 404: /* Forbidden */
		case 410: /* Forbidden */
		case 451: /* Unavailable For Legal Reasons */
		{
			/* Stop retrying with the request */
			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_STOP_REQUESTING;

			rsslSetErrorInfo(&pTokenSessionImpl->tokenSessionWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to query host name and port from the RDP service discovery. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pTokenSessionImpl->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}

			break;
		}
		default:
		{
			rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to query host name and port from the RDP service discovery. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

			if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY)
			{
				goto RequestFailed;
			}
		}
	}

	return;

RequestFailed:

	/* Notify error back to the application via the channel event */
	if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
	}

	pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
}

static void rsslRestErrorCallback(RsslError* rsslError, RsslRestResponseEvent* event)
{
	RsslReactorChannelImpl *pReactorChannel = (RsslReactorChannelImpl*)event->closure;
	RsslReactorWorker *pReactorWorker = &pReactorChannel->pParentReactor->reactorWorker;
	RsslReactorConnectInfoImpl *pReactorConnectInfoImpl = NULL;
	RsslReactorImpl *pReactorImpl = pReactorChannel->pParentReactor;

	pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)restResponseErrDump(pReactorImpl, rsslError);

	rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Failed to send the REST request. Text: %s", rsslError->text);

	/* Reset the HTTP response status code as there is no response */
	pReactorChannel->httpStatusCode = 0;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);
	pReactorChannel->pRestHandle = NULL;

	if (rsslError->rsslErrorId == RSSL_RET_BUFFER_TOO_SMALL)
	{
		/* Notify error back to the application via the channel event */
		if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		{
			_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
			return;
		}

		pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_BUFFER_TOO_SMALL;
	}
	else
	{
		if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY)
		{
			/* Notify error back to the application via the channel event */
			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}

			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
		}
	}
}

static void rsslRestAuthTokenResponseCallback(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorTokenSessionImpl *pReactorTokenSession = (RsslReactorTokenSessionImpl*)event->closure;
	RsslError rsslError;
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)pReactorTokenSession->pReactor;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorChannelImpl *pReactorChannel = NULL;
	RsslReactorConnectInfoImpl *pReactorConnectInfoImpl = NULL;
	RsslQueueLink *pLink;
	RsslBool preferredHostInProgress = RSSL_FALSE;
	RsslChannel *pRsslChannel = NULL;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pReactorImpl, restresponse, &rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Set the HTTP response status code for the channel */
	pReactorTokenSession->httpStatusCode = restresponse->statusCode;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);
	pReactorTokenSession->pRestHandle = NULL;

	switch (restresponse->statusCode)
	{
		case 200: /* OK */
		{
			RsslReactorTokenMgntEvent *pEvent = NULL;

			/* Reset the token reissue attempt limit to the user defined value */
			pReactorTokenSession->reissueTokenAttemptLimit = pReactorImpl->reissueTokenAttemptLimit;

			if (pReactorTokenSession->tokenInformationBuffer.length < restresponse->dataBody.length)
			{
				if (pReactorTokenSession->tokenInformationBuffer.data)
				{
					free(pReactorTokenSession->tokenInformationBuffer.data);
				}

				pReactorTokenSession->tokenInformationBuffer.length = restresponse->dataBody.length;
				pReactorTokenSession->tokenInformationBuffer.data = (char*)malloc(pReactorTokenSession->tokenInformationBuffer.length);

				if (pReactorTokenSession->tokenInformationBuffer.data == 0)
				{
					rsslClearBuffer(&pReactorTokenSession->tokenInformationBuffer);
					pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_MEM_ALLOCATION_FAILURE;
					RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);
					return;
				}
			}

			RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

			if (pReactorTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
			{
				if (rsslRestParseAccessTokenV1(&restresponse->dataBody, &pReactorTokenSession->tokenInformation.accessToken, &pReactorTokenSession->tokenInformation.refreshToken,
					&pReactorTokenSession->tokenInformation.expiresIn, &pReactorTokenSession->tokenInformation.tokenType,
					&pReactorTokenSession->tokenInformation.scope, &pReactorTokenSession->tokenInformationBuffer, &rsslError) != RSSL_RET_SUCCESS)
				{
					pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_PARSE_RESP_FAILURE;
					goto RequestFailed;
				}

				if (pReactorTokenSession->originalExpiresIn != 0)
				{
					if (pReactorTokenSession->originalExpiresIn != pReactorTokenSession->tokenInformation.expiresIn)
					{
						goto ReAuthorization; /* Perform another authorization using the password grant type as the refresh token is about to expire. */
					}
				}
				else
				{
					/* Set the original expires in seconds for the password grant. */
					pReactorTokenSession->originalExpiresIn = pReactorTokenSession->tokenInformation.expiresIn;
				}

				pReactorTokenSession->lastTokenUpdatedTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec);

				if (pReactorTokenSession->tokenSessionState == RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN)
				{
					/* Adds the token session to the session list and starts the timer for the token reissue */
					if (pReactorTokenSession->sessionLink.next == 0 && pReactorTokenSession->sessionLink.prev == 0)
						rsslQueueAddLinkToBack(&pReactorWorker->reactorTokenManagement.tokenSessionList, &pReactorTokenSession->sessionLink);

					if (pReactorTokenSession->sendTokenRequest == 0)
					{
						RsslInt tokenExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (pReactorTokenSession->tokenInformation.expiresIn * 1000);
						pReactorTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (RsslInt)(((double)pReactorTokenSession->tokenInformation.expiresIn * pReactorImpl->tokenReissueRatio) * 1000);
						RTR_ATOMIC_SET64(pReactorTokenSession->tokenExpiresTime, tokenExpiresTime);
						RTR_ATOMIC_SET(pReactorTokenSession->sendTokenRequest, 1);
					}
				}
			}
			else
			{
				RsslInt expiresTime;
				RsslInt tokenExpiresTime;
			
				if (rsslRestParseAccessTokenV2(&restresponse->dataBody, &pReactorTokenSession->tokenInformation.accessToken, &pReactorTokenSession->tokenInformation.refreshToken,
					&pReactorTokenSession->tokenInformation.expiresIn, &pReactorTokenSession->tokenInformation.tokenType,
					&pReactorTokenSession->tokenInformation.scope, &pReactorTokenSession->tokenInformationBuffer, &rsslError) != RSSL_RET_SUCCESS)
				{
					pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_PARSE_RESP_FAILURE;
					goto RequestFailed;
				}

				expiresTime = (pReactorTokenSession->tokenInformation.expiresIn > 600) ? pReactorTokenSession->tokenInformation.expiresIn - 300 : (RsslInt)(.95 * pReactorTokenSession->tokenInformation.expiresIn);
				tokenExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (pReactorTokenSession->tokenInformation.expiresIn * 1000);
				pReactorTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (expiresTime * 1000);
				pReactorTokenSession->lastTokenUpdatedTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec);
				RTR_ATOMIC_SET64(pReactorTokenSession->tokenExpiresTime, tokenExpiresTime);
				RTR_ATOMIC_SET(pReactorTokenSession->sendTokenRequest, 1);

				/* Adds the token session to the session list if it hasn't been added.  */
				if (pReactorTokenSession->sessionLink.next == 0 && pReactorTokenSession->sessionLink.prev == 0)
					rsslQueueAddLinkToBack(&pReactorWorker->reactorTokenManagement.tokenSessionList, &pReactorTokenSession->sessionLink);

				pReactorTokenSession->originalExpiresIn = pReactorTokenSession->tokenInformation.expiresIn;
			}

			pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_RECEIVED_AUTH_TOKEN;
			
			// We've gotten a token, so we can now clear the session's sensitive data
			if ((pReactorTokenSession->pOAuthCredential->pOAuthCredentialEventCallback != 0) && pReactorTokenSession->initialTokenRetrival == RSSL_TRUE)
			{
				_clearOAuthCredentialSensitiveData(pReactorTokenSession->pOAuthCredential);
			}

			pReactorTokenSession->initialTokenRetrival = RSSL_FALSE;

			// Set the callback to the RsslReactorChannel for the current RsslReactorConnectInfo
			RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
			{
				RsslBool matchCurrentTokenSession = RSSL_FALSE;
				RsslBool matchPreferredTokenSession = RSSL_FALSE;
				pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

				if (pReactorChannel->pCurrentTokenSession && pReactorChannel->pCurrentTokenSession->pSessionImpl == pReactorTokenSession)
				{
					matchCurrentTokenSession = RSSL_TRUE;
				}

				if (pReactorChannel->pPreferredHostTokenSesion && pReactorChannel->pPreferredHostTokenSesion->pSessionImpl == pReactorTokenSession)
				{
					matchPreferredTokenSession = RSSL_TRUE;
				}

				/* Signal the channel if the current token session matches this session */
				if (matchCurrentTokenSession == RSSL_TRUE || matchPreferredTokenSession == RSSL_TRUE)
				{
					// Check to see if we're actually in preferred host here
					if (matchPreferredTokenSession == RSSL_TRUE &&
							pReactorChannel->preferredHostOptions.enablePreferredHostOptions && pReactorChannel->connectingToPreferredHost)
					{
						preferredHostInProgress = RSSL_TRUE;
						pReactorConnectInfoImpl = pReactorChannel->preferredHostConnectionOpts;
					}
					else
					{
						pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;
					}

					pReactorConnectInfoImpl->lastTokenUpdatedTime = pReactorTokenSession->lastTokenUpdatedTime;

					// Only send this event if the current token session for the channel matches the token session and preferred host is not in progress
					// OR if this is the current token session for the channel, preferred host is in progress, and the session version is V1.
					// This ensures that the token will not get submitted to the reactor to update the channel's login 
					// if this is a preferred host operation and it's a V2 login(that does not need to be updated after initial login to the connection)
					// and also will ensure that the current V1 channel gets the updated token, so it will not fail when the previous token expires if the preferred host operation fails
					if (matchCurrentTokenSession == RSSL_TRUE && (preferredHostInProgress == RSSL_FALSE
						|| (preferredHostInProgress == RSSL_TRUE && pReactorTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)))
					{
						pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
						rsslClearReactorTokenMgntEvent(pEvent);

						pEvent->reactorTokenMgntEventType = pReactorTokenSession->tokenMgntEventType;
						pEvent->pTokenSessionImpl = pReactorTokenSession;
						pEvent->pReactorChannel = &pReactorChannel->reactorChannel;
						pEvent->pAuthTokenEventCallback = pReactorConnectInfoImpl->base.pAuthTokenEventCallback;

						/* This is used by V1 to indicate that the initial access token is sent. */
						pReactorConnectInfoImpl->sendInitialAuthTokenInfo = RSSL_TRUE;

						if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
							== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
							return;
						}
					}

					// Submit this to the reactor if:
					// This is in the reconnecting channels list AND the channel is not in a preferred host in progress state
					// OR if it is in a preferred host state AND the preferred connection's token session is also the same as pReactorTokenSession.
					// This is to make sure the worker does not attempt to reconnect if this isn't for the specific preferred token session the channel is waiting on.
					if (pReactorChannel->workerParentList == &pReactorWorker->reconnectingChannels 
							&& (preferredHostInProgress == RSSL_FALSE 
							|| (preferredHostInProgress == RSSL_TRUE && matchPreferredTokenSession == RSSL_TRUE)))
					{
						if ((!pReactorConnectInfoImpl->userSetConnectionInfo && pReactorConnectInfoImpl->base.serviceDiscoveryRetryCount != 0
							&& (pReactorConnectInfoImpl->reconnectEndpointAttemptCount % pReactorConnectInfoImpl->base.serviceDiscoveryRetryCount == 0)) ||
							((!pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address || !(*pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.address)) &&
							(!pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName || !(*pReactorConnectInfoImpl->base.rsslConnectOptions.connectionInfo.unified.serviceName))))
						{	/* Get host name and port for RDP service discovery */
							RsslBuffer rsslBuffer = RSSL_INIT_BUFFER;
							RsslQueueLink* pLink = NULL;
							RsslError rsslError;
							RsslReactorDiscoveryTransportProtocol transport = RSSL_RD_TP_INIT;
							RsslRestRequestArgs* pRestRequestArgs;

							switch (pReactorConnectInfoImpl->base.rsslConnectOptions.connectionType)
							{
							case RSSL_CONN_TYPE_ENCRYPTED:
							{
								if (pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol == RSSL_CONN_TYPE_SOCKET)
								{
									transport = RSSL_RD_TP_TCP;
								}
								else if (pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol == RSSL_CONN_TYPE_WEBSOCKET)
								{
									transport = RSSL_RD_TP_WEBSOCKET;
								}
								else
								{
									rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_INVALID_ARGUMENT, __FILE__, __LINE__,
										"Invalid encrypted protocol type(%d) for requesting RDP service discovery.", pReactorConnectInfoImpl->base.rsslConnectOptions.encryptionOpts.encryptedProtocol);

									pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_INVALID_CONNECTION_TYPE;

									/* Notify error back to the application via the channel event */
									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
										return;
									}

									pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
									continue;
								}

								break;
							}
							default:
								rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_INVALID_ARGUMENT, __FILE__, __LINE__,
									"Invalid connection type(%d) for requesting RDP service discovery.",
									transport);

								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_INVALID_CONNECTION_TYPE;

								/* Notify error back to the application via the channel event */
								if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
								{
									_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
									return;
								}

								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
								continue;
							}

							/* Keeps the transport protocol value for subsequence request for HTTP error handling */
							pReactorConnectInfoImpl->transportProtocol = transport;

							rsslClearBuffer(&rsslBuffer);
							if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorChannel->pParentReactor, &pReactorChannel->pParentReactor->serviceDiscoveryURL,
								pReactorConnectInfoImpl->transportProtocol, RSSL_RD_DP_INIT, &pReactorTokenSession->tokenInformation.tokenType,
								&pReactorTokenSession->tokenInformation.accessToken,
								&rsslBuffer, pReactorChannel, &pReactorChannel->channelWorkerCerr)) == 0)
							{
								/* Notify error back to the application via the channel event */
								if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
								{
									_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
									free(rsslBuffer.data);
									return;
								}

								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
								free(rsslBuffer.data);
								continue;
							}

							if (pReactorTokenSession->rsslServiceDiscoveryRespBuffer.data == 0)
							{
								pReactorTokenSession->rsslServiceDiscoveryRespBuffer.length = RSSL_REST_INIT_SVC_DIS_BUF_SIZE;
								pReactorTokenSession->rsslServiceDiscoveryRespBuffer.data = (char*)malloc(pReactorTokenSession->rsslServiceDiscoveryRespBuffer.length);

								if (pReactorTokenSession->rsslServiceDiscoveryRespBuffer.data == 0)
								{
									rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
										"Failed to allocate memory for service discovery response buffer.");

									/* Notify error back to the application via the channel event */
									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
										free(pRestRequestArgs);
										free(rsslBuffer.data);
										return;
									}

									pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_MEM_ALLOCATION_FAILURE;
									free(pRestRequestArgs);
									free(rsslBuffer.data);
									continue;
								}
							}

							_assignConnectionArgsToRequestArgs(&pReactorConnectInfoImpl->base.rsslConnectOptions,
								&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

							if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
								(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslError);

							if ((pReactorChannel->pRestHandle = rsslRestClientNonBlockingRequest(pReactorChannel->pParentReactor->pRestClient, pRestRequestArgs,
								rsslRestServiceDiscoveryResponseCallback,
								rsslRestErrorCallback,
								&pReactorTokenSession->rsslServiceDiscoveryRespBuffer, &rsslError)) == 0)
							{
								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE;
							}

							free(pRestRequestArgs);
							free(rsslBuffer.data);

							if (pReactorConnectInfoImpl->reactorChannelInfoImplState == RSSL_RC_CHINFO_IMPL_ST_REQUEST_FAILURE)
							{
								rsslSetErrorInfo(&pReactorChannel->channelWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
									"Failed to send the REST request. Text: %s", rsslError.text);

								/* Notify error back to the application via the channel event */
								if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
								{
									_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
									return;
								}
							}
							else
							{
								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_QUERYING_SERVICE_DISOVERY;
							}
						}
						else
						{
							pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_RECEIVED_AUTH_TOKEN;

							/* This is connection recovery after the previous connection is closed */
							if (pReactorChannel->reactorChannel.pRsslChannel == 0)
							{
								if (pReactorChannel->isInitialChannelConnect == RSSL_TRUE)
								{
									pReactorChannel->isInitialChannelConnect = RSSL_FALSE;
									/* notify application channel opened */
									if (_reactorWorkerProcessChannelOpened(pReactorImpl, pReactorChannel) != RSSL_RET_SUCCESS)
									{
										_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
										return;
									}
								}

								if (!(pRsslChannel = rsslConnect((&pReactorConnectInfoImpl->base.rsslConnectOptions), &pReactorChannel->channelWorkerCerr.rsslError)))
								{
									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorChannel->pParentReactor, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
										return;
									}
								}
								else
								{
									RsslRet ret = RSSL_RET_SUCCESS;

									if (preferredHostInProgress == RSSL_TRUE)
									{
										pReactorChannel->pRsslPreferredHostChannel = pRsslChannel;
									}
									else
									{
										pReactorChannel->reactorChannel.pRsslChannel = pRsslChannel;

										/* Reset channel statistics as the new connection is established */
										if (pReactorChannel->pChannelStatistic)
										{
											rsslClearReactorChannelStatistic(pReactorChannel->pChannelStatistic);
										}
									}

									/* Set debug callback usage here. */
									if (pReactorChannel->connectionDebugFlags != 0 && rsslIoctl(pRsslChannel, RSSL_DEBUG_FLAGS, (void*)&(pReactorChannel->connectionDebugFlags), &pReactorChannel->channelWorkerCerr.rsslError) != RSSL_RET_SUCCESS)
									{
										if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorChannel->channelWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
										{
											_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
											return;
										}
										return;
									}

									pReactorChannel->channelSetupState = RSSL_RC_CHST_INIT;
									pReactorChannel->initializationTimeout = pReactorConnectInfoImpl->base.initializationTimeout;
									if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerProcessNewChannel(pReactorChannel->pParentReactor, pReactorChannel) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
									{
										_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
										return;
									}
								}
							}
						}
					}
				}
			}

			break;
		}
		case 301: /* Moved Permanently */
		case 308: /* Permanent Redirect */
		{
			RsslBuffer* uri = NULL;

			RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex); /* Releases the access token mutex before locking the session mutex */

			uri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			if (uri != NULL)
			{
				RsslRestRequestArgs *pRestRequestArgs;

				/* Ensure that there is no thread accessing the token service URL while updating it */
				RSSL_MUTEX_LOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

				/* Copy the new URL to the rsslReactorImpl */
				if (uri->length > pReactorTokenSession->sessionAuthUrl.length)
				{
					free(pReactorTokenSession->sessionAuthUrl.data);
					pReactorTokenSession->sessionAuthUrl.length = uri->length + 1;
					pReactorTokenSession->sessionAuthUrl.data = (char*)malloc(pReactorTokenSession->sessionAuthUrl.length);
					if (pReactorTokenSession->sessionAuthUrl.data == 0)
					{
						RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);
						goto RequestFailed;
					}
				}

				memset(pReactorTokenSession->sessionAuthUrl.data, 0, pReactorTokenSession->sessionAuthUrl.length);
				pReactorTokenSession->sessionAuthUrl.length = uri->length - 1;
				memcpy(pReactorTokenSession->sessionAuthUrl.data, uri->data + 1, pReactorTokenSession->sessionAuthUrl.length);

				RSSL_MUTEX_UNLOCK(&pReactorWorker->reactorTokenManagement.tokenSessionMutex);

				RSSL_MUTEX_LOCK(&pReactorTokenSession->accessTokenMutex);
				if (pReactorTokenSession->pOAuthCredential->pOAuthCredentialEventCallback == 0 || pReactorTokenSession->initialTokenRetrival == RSSL_TRUE)
				{
					if (pReactorTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
					{
						pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &pReactorTokenSession->sessionAuthUrl,
							&pReactorTokenSession->pOAuthCredential->userName,
							&pReactorTokenSession->pOAuthCredential->password,
							NULL, /* For specifying a new password */
							&pReactorTokenSession->pOAuthCredential->clientId,
							&pReactorTokenSession->pOAuthCredential->clientSecret,
							&pReactorTokenSession->pOAuthCredential->tokenScope,
							pReactorTokenSession->pOAuthCredential->takeExclusiveSignOnControl,
							&pReactorTokenSession->rsslPostDataBodyBuf, pReactorTokenSession, &pReactorTokenSession->tokenSessionWorkerCerr);
					}
					else
					{
						pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &pReactorTokenSession->sessionAuthUrl, &pReactorTokenSession->pOAuthCredential->clientId,
							&pReactorTokenSession->pOAuthCredential->clientSecret, &pReactorTokenSession->pOAuthCredential->clientJWK,
							&pReactorTokenSession->pOAuthCredential->audience, &pReactorTokenSession->pOAuthCredential->tokenScope,
							&pReactorTokenSession->rsslPostDataBodyBuf, pReactorTokenSession, &pReactorTokenSession->tokenSessionWorkerCerr);
					}

					if (pRestRequestArgs)
					{
						_assignConnectionArgsToRequestArgs(&pReactorTokenSession->proxyConnectOpts,
							&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

						if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
							(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pReactorTokenSession->tokenSessionWorkerCerr.rsslError);

						if ((pReactorTokenSession->pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
							rsslRestAuthTokenResponseCallback, rsslRestAuthTokenErrorCallback,
							&pReactorTokenSession->rsslAccessTokenRespBuffer, &pReactorTokenSession->tokenSessionWorkerCerr.rsslError)) != 0)
						{
							RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
							{
								pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

								pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
							}

							pReactorTokenSession->originalExpiresIn = 0; /* Unset to indicate that the password grant is sent. */
							pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN;
							free(pRestRequestArgs);

							/* Unlock the access mutex whenever receives the response */
						}
						else
						{
							RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

							free(pRestRequestArgs);

							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							{
								_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
								return;
							}
						}
					}
					else
					{
						RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
							return;
						}
					}
				}
				else
				{
					RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

					/* Notifies the application via the callback method to pass in sensitive information */
					RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
					{
						pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

						pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

						pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
					}

					pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_WAITING_TO_REQ_AUTH_TOKEN;

					notifySensitiveInfoReq(pReactorTokenSession, pReactorWorker);
				}
			}
			else
			{
				goto RequestFailed;
			}

			break;
		}
		case 302: /* Found (Previously "Moved temporarily") */
		case 307: /* Temporary Redirect (Request method is not allowed to be changed) */
		{
			RsslBuffer* tempUri = NULL;

			RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);
				
			tempUri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			if (tempUri != NULL)
			{
				RsslRestRequestArgs *pRestRequestArgs;

				RSSL_MUTEX_LOCK(&pReactorTokenSession->accessTokenMutex);
				if (pReactorTokenSession->pOAuthCredential->pOAuthCredentialEventCallback == 0 || pReactorTokenSession->initialTokenRetrival == RSSL_TRUE)
				{
					RsslBuffer requestURL;
					requestURL.data = (tempUri->data + 1);
					requestURL.length = tempUri->length - 1;

					if (pReactorTokenSession->sessionVersion == RSSL_RC_SESSMGMT_V1)
					{
						pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &requestURL,
							&pReactorTokenSession->pOAuthCredential->userName,
							&pReactorTokenSession->pOAuthCredential->password,
							NULL, /* For specifying a new password */
							&pReactorTokenSession->pOAuthCredential->clientId,
							&pReactorTokenSession->pOAuthCredential->clientSecret,
							&pReactorTokenSession->pOAuthCredential->tokenScope,
							pReactorTokenSession->pOAuthCredential->takeExclusiveSignOnControl,
							&pReactorTokenSession->rsslPostDataBodyBuf, pReactorTokenSession, &pReactorTokenSession->tokenSessionWorkerCerr);
					}
					else
					{
						pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &pReactorTokenSession->sessionAuthUrl, &pReactorTokenSession->pOAuthCredential->clientId,
							&pReactorTokenSession->pOAuthCredential->clientSecret, &pReactorTokenSession->pOAuthCredential->clientJWK,
							&pReactorTokenSession->pOAuthCredential->audience, &pReactorTokenSession->pOAuthCredential->tokenScope,
							&pReactorTokenSession->rsslPostDataBodyBuf, pReactorTokenSession, &pReactorTokenSession->tokenSessionWorkerCerr);
					}
					if (pRestRequestArgs)
					{
						_assignConnectionArgsToRequestArgs(&pReactorTokenSession->proxyConnectOpts,
							&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

						if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
							(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &pReactorTokenSession->tokenSessionWorkerCerr.rsslError);

						if ((pReactorTokenSession->pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
							rsslRestAuthTokenResponseCallback, rsslRestAuthTokenErrorCallback,
							&pReactorTokenSession->rsslAccessTokenRespBuffer, &pReactorTokenSession->tokenSessionWorkerCerr.rsslError)) != 0)
						{
							RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
							{
								pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

								pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

								pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
							}

							pReactorTokenSession->originalExpiresIn = 0; /* Unset to indicate that the password grant is sent. */
							pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQ_INIT_AUTH_TOKEN;
							free(pRestRequestArgs);

							/* Unlock the access mutex whenever receives the response */
						}
						else
						{
							RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

							free(pRestRequestArgs);

							if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
							{
								_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
								return;
							}
						}
					}
					else
					{
						RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);
						if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
						{
							_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
							return;
						}
					}
				}
				else
				{
					RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

					/* Copy the new URL to the rsslReactorImpl */
					if (tempUri->length > pReactorTokenSession->temporaryURLBuffer.length)
					{
						free(pReactorTokenSession->temporaryURLBuffer.data);
						pReactorTokenSession->temporaryURLBuffer.length = tempUri->length + 1;
						pReactorTokenSession->temporaryURLBuffer.data = (char*)malloc(pReactorTokenSession->temporaryURLBuffer.length);
						if (pReactorTokenSession->temporaryURLBuffer.data == 0)
						{
							goto RequestFailed;
						}
					}

					memset(pReactorTokenSession->temporaryURLBuffer.data, 0, pReactorTokenSession->temporaryURLBuffer.length);
					pReactorTokenSession->temporaryURL.data = pReactorTokenSession->temporaryURLBuffer.data;
					pReactorTokenSession->temporaryURL.length = tempUri->length - 1;
					memcpy(pReactorTokenSession->temporaryURL.data, tempUri->data + 1, pReactorTokenSession->temporaryURL.length);


					/* Notifies the application via the callback method to pass in sensitive information */
					RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
					{
						pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

						pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

						pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_REQ_AUTH_TOKEN;
					}

					pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_WAITING_TO_REQ_AUTH_TOKEN;

					notifySensitiveInfoReq(pReactorTokenSession, pReactorWorker);
				}
			}
			else
			{
				goto RequestFailed;
			}

			break;
		}
		case 403: /* Forbidden */
		case 404: /* Forbidden */
		case 410: /* Forbidden */
		case 451: /* Unavailable For Legal Reasons */
		{
			/* Stop retrying with the request */
			RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

			pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_STOP_REQUESTING;

			rsslSetErrorInfo(&pReactorTokenSession->tokenSessionWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to request authentication token information. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

			_clearOAuthCredentialSensitiveData(pReactorTokenSession->pOAuthCredential);

			handlingAuthRequestFailure(pReactorTokenSession, pReactorWorker);

			break;
		}
		case 400: /* Bad Request */
		case 401: /* Unauthorized */
		{
			/* Clears the exiting access token before requesting it */
			rsslClearBuffer(&pReactorTokenSession->tokenInformation.accessToken);
			
			/* Fall through to retry */
		}
		default:
		{
			RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

			pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;

			rsslSetErrorInfo(&pReactorTokenSession->tokenSessionWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to request authentication token information. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

			handlingAuthRequestFailure(pReactorTokenSession, pReactorWorker);
		}
	}

	return;

RequestFailed:
	rsslSetErrorInfo(&pReactorTokenSession->tokenSessionWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Failed to send the REST request. Text: %s", rsslError.text);

	handlingAuthRequestFailure(pReactorTokenSession, pReactorWorker);

	pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;

	return;

ReAuthorization:

	/* Send another request using password grant type */
	pReactorTokenSession->resendFromFailure = 1;
	RTR_ATOMIC_SET(pReactorTokenSession->sendTokenRequest, 1);
	pReactorTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec);
	pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;
	pReactorTokenSession->originalExpiresIn = 0; /* Unset to indicate that the password grant will be sent. */
}

static void rsslRestAuthTokenErrorCallback(RsslError* rsslError, RsslRestResponseEvent* event)
{
	RsslReactorTokenSessionImpl *pReactorTokenSession = (RsslReactorTokenSessionImpl*)event->closure;
	RsslReactorImpl *pReactorImpl = (RsslReactorImpl*)pReactorTokenSession->pReactor;
	RsslReactorWorker *pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorChannelImpl *pReactorChannel = NULL;
	RsslReactorConnectInfoImpl *pReactorConnectInfoImpl = NULL;
	RsslQueueLink *pLink;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)restResponseErrDump(pReactorImpl, rsslError);

	rsslSetErrorInfo(&pReactorTokenSession->tokenSessionWorkerCerr, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Failed to send the REST request. Text: %s", rsslError->text);

	/* Reset the HTTP response status code as there is no response */
	pReactorTokenSession->httpStatusCode = 0;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);
	pReactorTokenSession->pRestHandle = NULL;

	RSSL_MUTEX_UNLOCK(&pReactorTokenSession->accessTokenMutex);

	if (rsslError->rsslErrorId == RSSL_RET_BUFFER_TOO_SMALL)
	{
		RSSL_QUEUE_FOR_EACH_LINK(&pReactorTokenSession->reactorChannelList, pLink)
		{
			pReactorChannel = RSSL_QUEUE_LINK_TO_OBJECT(RsslReactorTokenChannelInfo, tokenSessionLink, pLink)->pChannelImpl;

			pReactorConnectInfoImpl = pReactorChannel->currentConnectionOpts;

			/* Notify error back to the application via the channel event */
			if (!RSSL_ERROR_INFO_CHECK(_reactorWorkerHandleChannelFailure(pReactorImpl, pReactorChannel, &pReactorTokenSession->tokenSessionWorkerCerr) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorChannel->pParentReactor, &pReactorWorker->workerCerr);
				return;
			}

			pReactorConnectInfoImpl->reactorChannelInfoImplState = RSSL_RC_CHINFO_IMPL_ST_BUFFER_TOO_SMALL;
		}
	}
	else
	{
		pReactorTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_REQUEST_FAILURE;
		handlingAuthRequestFailure(pReactorTokenSession, pReactorWorker);
	}
}

static void rsslRestAuthTokenResponseWithoutSessionCallbackV1(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorOAuthCredentialRenewalImpl *pReactorOAuthCredentialRenewalImpl = (RsslReactorOAuthCredentialRenewalImpl*)event->closure;
	RsslReactorImpl *pRsslReactorImpl = (RsslReactorImpl*)pReactorOAuthCredentialRenewalImpl->pRsslReactor;
	RsslReactorWorker *pReactorWorker = &pRsslReactorImpl->reactorWorker;
	RsslError rsslError;
	RsslReactorTokenMgntEvent *pEvent;
	RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = NULL;

	if (pRsslReactorImpl->restEnableLog || pRsslReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pRsslReactorImpl, restresponse, &rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	pReactorOAuthCredentialRenewalImpl->httpStatusCode = restresponse->statusCode;

	pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pRsslReactorImpl->reactorEventQueue);
	rsslClearReactorTokenMgntEvent(pEvent);

	pEvent->pOAuthCredentialRenewal = (RsslReactorOAuthCredentialRenewal*)pReactorOAuthCredentialRenewalImpl;
	pEvent->pAuthTokenEventCallback = pReactorOAuthCredentialRenewalImpl->pAuthTokenEventCallback;

	switch (restresponse->statusCode)
	{
		case 200:
		{
			if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length < restresponse->dataBody.length)
			{
				if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data)
				{
					free(pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data);
				}

				pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length = restresponse->dataBody.length;
				pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data = (char*)malloc(pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length);

				if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data == 0)
				{
					pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
					rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

					pReactorErrorInfoImpl->referenceCount++;
					rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
						"Failed to allocate memory for parsing the token information");

					pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

					goto RequestFailed;
				}
			}

			if (rsslRestParseAccessTokenV1(&restresponse->dataBody, &pReactorOAuthCredentialRenewalImpl->tokenInformation.accessToken, &pReactorOAuthCredentialRenewalImpl->tokenInformation.refreshToken,
				&pReactorOAuthCredentialRenewalImpl->tokenInformation.expiresIn, &pReactorOAuthCredentialRenewalImpl->tokenInformation.tokenType,
				&pReactorOAuthCredentialRenewalImpl->tokenInformation.scope, &pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer, &rsslError) != RSSL_RET_SUCCESS)
			{
				pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
				rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

				pReactorErrorInfoImpl->referenceCount++;
				rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
					"Failed to parse the token information. Text: %s", rsslError.text);

				pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

				goto RequestFailed;
			}

			pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RENEW_TOKEN;

			if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pRsslReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
				== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pRsslReactorImpl, &pReactorWorker->workerCerr);
				return;
			}

			break;
		}
		default:
		{
			pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
			rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

			pReactorErrorInfoImpl->referenceCount++;
			rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to request V1 authentication token information. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

			pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

			goto RequestFailed;
		}
	}

	return;

RequestFailed:

	pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pRsslReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
		== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pRsslReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

static void rsslRestAuthTokenResponseWithoutSessionCallbackV2(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorOAuthCredentialRenewalImpl* pReactorOAuthCredentialRenewalImpl = (RsslReactorOAuthCredentialRenewalImpl*)event->closure;
	RsslReactorImpl* pRsslReactorImpl = (RsslReactorImpl*)pReactorOAuthCredentialRenewalImpl->pRsslReactor;
	RsslReactorWorker* pReactorWorker = &pRsslReactorImpl->reactorWorker;
	RsslError rsslError;
	RsslReactorTokenMgntEvent* pEvent;
	RsslReactorErrorInfoImpl* pReactorErrorInfoImpl = NULL;

	if (pRsslReactorImpl->restEnableLog || pRsslReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pRsslReactorImpl, restresponse, &rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	pReactorOAuthCredentialRenewalImpl->httpStatusCode = restresponse->statusCode;

	pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pRsslReactorImpl->reactorEventQueue);
	rsslClearReactorTokenMgntEvent(pEvent);

	pEvent->pOAuthCredentialRenewal = (RsslReactorOAuthCredentialRenewal*)pReactorOAuthCredentialRenewalImpl;
	pEvent->pAuthTokenEventCallback = pReactorOAuthCredentialRenewalImpl->pAuthTokenEventCallback;

	switch (restresponse->statusCode)
	{
	case 200:
	{
		if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length < restresponse->dataBody.length)
		{
			if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data)
			{
				free(pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data);
			}

			pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length = restresponse->dataBody.length;
			pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data = (char*)malloc(pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.length);

			if (pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer.data == 0)
			{
				pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
				rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

				pReactorErrorInfoImpl->referenceCount++;
				rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
					"Failed to allocate memory for parsing the token information");

				pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

				goto RequestFailed;
			}
		}

		if (rsslRestParseAccessTokenV2(&restresponse->dataBody, &pReactorOAuthCredentialRenewalImpl->tokenInformation.accessToken, &pReactorOAuthCredentialRenewalImpl->tokenInformation.refreshToken,
			&pReactorOAuthCredentialRenewalImpl->tokenInformation.expiresIn, &pReactorOAuthCredentialRenewalImpl->tokenInformation.tokenType,
			&pReactorOAuthCredentialRenewalImpl->tokenInformation.scope, &pReactorOAuthCredentialRenewalImpl->tokenInformationBuffer, &rsslError) != RSSL_RET_SUCCESS)
		{
			pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
			rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

			pReactorErrorInfoImpl->referenceCount++;
			rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to parse the token information. Text: %s", rsslError.text);

			pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

			goto RequestFailed;
		}

		pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RENEW_TOKEN;

		if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pRsslReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
			== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
		{
			_reactorWorkerShutdown(pRsslReactorImpl, &pReactorWorker->workerCerr);
			return;
		}

		break;
	}
	default:
	{
		pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);
		rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

		pReactorErrorInfoImpl->referenceCount++;
		rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to request V2 authentication token information. Received HTTP error %u status code with data body : %s.", restresponse->statusCode, restresponse->dataBody.data);

		pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

		goto RequestFailed;
	}
	}

	return;

RequestFailed:

	pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pRsslReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
		== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pRsslReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

static void rsslRestErrorWithoutSessionCallback(RsslError* rsslError, RsslRestResponseEvent* event)
{
	RsslReactorOAuthCredentialRenewalImpl *pReactorOAuthCredentialRenewalImpl = (RsslReactorOAuthCredentialRenewalImpl*)event->closure;
	RsslReactorImpl *pRsslReactorImpl = (RsslReactorImpl*)pReactorOAuthCredentialRenewalImpl->pRsslReactor;
	RsslReactorWorker *pReactorWorker = &pRsslReactorImpl->reactorWorker;
	RsslReactorTokenMgntEvent *pEvent;
	RsslReactorErrorInfoImpl *pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(pReactorWorker);

	if (pRsslReactorImpl->restEnableLog || pRsslReactorImpl->restEnableLogViaCallback)
		(void)restResponseErrDump(pRsslReactorImpl, rsslError);

	rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	/* Reset the HTTP response status code as there is no response */
	pReactorOAuthCredentialRenewalImpl->httpStatusCode = 0;

	pEvent = (RsslReactorTokenMgntEvent*)rsslReactorEventQueueGetFromPool(&pRsslReactorImpl->reactorEventQueue);
	rsslClearReactorTokenMgntEvent(pEvent);

	pEvent->pOAuthCredentialRenewal = (RsslReactorOAuthCredentialRenewal*)pReactorOAuthCredentialRenewalImpl;
	pEvent->pAuthTokenEventCallback = pReactorOAuthCredentialRenewalImpl->pAuthTokenEventCallback;
	pEvent->reactorTokenMgntEventType = RSSL_RCIMPL_TKET_RESP_FAILURE;

	pReactorErrorInfoImpl->referenceCount++;
	rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
		"Failed to send the REST request. Text: %s", rsslError->text);

	pEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pRsslReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
		== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pRsslReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

/* Build the ReactorWorker's thread name by format <processName>-RWT.<numeric> */
static RsslRet _reactorWorkerBuildName(RsslReactorWorker* pReactorWorker, rtr_atomic_val reactorIndex, RsslErrorInfo* pError)
{
	void getProgramTitle(char* title, const RsslUInt32 buflen);

	char bufTitle[1024];
	const RsslUInt32 lenBufTitle = sizeof(bufTitle) / sizeof(bufTitle[0]);
	size_t lenTitle;

	char rwtBuf[MAX_THREADNAME_STRLEN] = "";
	size_t lenRwtStr;


	getProgramTitle(bufTitle, lenBufTitle);
	lenTitle = strlen(bufTitle);

	memset(pReactorWorker->nameReactorWorker, 0, MAX_THREADNAME_STRLEN);

	/* build the thread name */
	/* whose length is restricted to 16 characters, including the terminating null byte('\0'). */
	snprintf(rwtBuf, MAX_THREADNAME_STRLEN, "RWT.%d", reactorIndex);
	lenRwtStr = strlen(rwtBuf);

	if (lenTitle > 0)
	{
		// length is restricted to 16 characters, including the terminating null byte('\0').
		if (lenTitle + 1 + lenRwtStr + 1 > MAX_THREADNAME_STRLEN)   // title-RWT.xx
		{	// truncate the thread name
			if (lenRwtStr > 8)  // RWT.xxxx
			{	// truncate numeric
				size_t diffLen = (lenTitle + 1 + lenRwtStr + 1) - MAX_THREADNAME_STRLEN;
				if (lenRwtStr - 8 > diffLen)
					lenRwtStr -= diffLen;
				else
					lenRwtStr = 8;
				rwtBuf[lenRwtStr] = '\0';
			}
			if (lenTitle + lenRwtStr + 2 > MAX_THREADNAME_STRLEN)
			{
				lenTitle = MAX_THREADNAME_STRLEN - lenRwtStr - 2;
				bufTitle[lenTitle] = '\0';
			}
		}
#if defined(__GNUC__) && (__GNUC__ >= 9)
	#pragma GCC diagnostic push
	#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif
		snprintf(pReactorWorker->nameReactorWorker, MAX_THREADNAME_STRLEN, "%s-%s", bufTitle, rwtBuf);
#if defined(__GNUC__) && (__GNUC__ >= 9)
	#pragma GCC diagnostic pop
#endif
	}
	else
	{
		snprintf(pReactorWorker->nameReactorWorker, MAX_THREADNAME_STRLEN, "%s", rwtBuf);
	}

	return RSSL_RET_SUCCESS;
}

#if defined(_WIN32)
void getProgramTitle(char* title, const RsslUInt32 buflen)
{
	STARTUPINFO startupInfo;
	GetStartupInfo(&startupInfo);
	if (startupInfo.lpTitle != NULL)
	{
		char* pTitle = strtok(startupInfo.lpTitle, "\\");
		char* pFileTitle = NULL;
		while (pTitle != NULL)
		{
			pFileTitle = pTitle;
			pTitle = strtok(NULL, "\\");
		}

		if (pFileTitle != NULL)
		{
			strncpy(title, pFileTitle, (buflen - 1));
			title[buflen - 1] = '\0';
		}
		else
		{
			*title = '\0';
		}
	}
	return;
}
#else  // Linux
void getProgramTitle(char* title, const RsslUInt32 buflen)
{
	// uses: extern char *program_invocation_short_name;
	if (program_invocation_short_name != NULL)
	{
		strncpy(title, program_invocation_short_name, (buflen - 1));
		title[buflen - 1] = '\0';
	}
	else
	{
		*title = '\0';
	}
	return;
}
#endif

RsslRet rsslRestRequestDump(RsslReactorImpl* pReactorImpl, RsslRestRequestArgs* pRestRequestArgs, RsslError* pError)
{
	if (pError == NULL)
		return RSSL_RET_INVALID_ARGUMENT;
	if (pReactorImpl == NULL || pRestRequestArgs == NULL)
		return RSSL_RET_INVALID_ARGUMENT;

	// Allocates memory for buffer and fills up it.
	RsslBuffer* restRequestBuffer = rsslRestRequestDumpBuffer(pRestRequestArgs, pError);

	if (restRequestBuffer == NULL)
		return RSSL_RET_FAILURE;
	if (restRequestBuffer->data == NULL || restRequestBuffer->length == 0)
	{
		if (restRequestBuffer->data)
			free(restRequestBuffer->data);
		free(restRequestBuffer);
		return RSSL_RET_FAILURE;
	}

	RsslRet ret = RSSL_RET_SUCCESS;
	RsslBool shouldFreeBuffer = RSSL_TRUE;

	if (pReactorImpl->restEnableLog)
	{
		// Prints the logging message and frees the allocated memory buffer.
		FILE* pOutputStream = pReactorImpl->restLogOutputStream;

		if (!pOutputStream)
			pOutputStream = stdout;

		fprintf(pOutputStream, "%s", restRequestBuffer->data);
		fflush(pOutputStream);
	}
	if (pReactorImpl->restEnableLogViaCallback  &&  pReactorImpl->pRestLoggingCallback)
	{
		// Sends Rest Logging event.
		// ReactorDispatch should free the allocated memory buffer (restRequestBuffer, restRequestBuffer->data).
		shouldFreeBuffer = RSSL_FALSE;
		RsslReactorLoggingEvent* pEvent = (RsslReactorLoggingEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);

		rsslClearReactorLoggingEvent(pEvent);
		pEvent->pRestLoggingMessage = restRequestBuffer;

		ret = rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent);
	}

	if (shouldFreeBuffer == RSSL_TRUE)
	{
		free(restRequestBuffer->data);
		free(restRequestBuffer);
	}

	return ret;
}

RsslRet rsslRestResponseDump(RsslReactorImpl* pReactorImpl, RsslRestResponse* pRestResponseArgs, RsslError* pError)
{
	if (pError == NULL)
		return RSSL_RET_INVALID_ARGUMENT;
	if (pReactorImpl == NULL || pRestResponseArgs == NULL)
		return RSSL_RET_INVALID_ARGUMENT;

	// Allocates memory for buffer and fills up it.
	RsslBuffer* pResponseBuffer = rsslRestResponseDumpBuffer(pRestResponseArgs, pError);

	if (pResponseBuffer == NULL)
		return RSSL_RET_FAILURE;
	if (pResponseBuffer->data == NULL || pResponseBuffer->length == 0)
	{
		if (pResponseBuffer->data)
			free(pResponseBuffer->data);
		free(pResponseBuffer);
		return RSSL_RET_FAILURE;
	}

	RsslRet ret = RSSL_RET_SUCCESS;
	RsslBool shouldFreeBuffer = RSSL_TRUE;

	if (pReactorImpl->restEnableLog)
	{
		// Prints the logging message and frees the allocated memory buffer.
		FILE* pOutputStream = pReactorImpl->restLogOutputStream;

		if (!pOutputStream)
			pOutputStream = stdout;

		fprintf(pOutputStream, "%s", pResponseBuffer->data);
		fflush(pOutputStream);
	}
	if (pReactorImpl->restEnableLogViaCallback &&  pReactorImpl->pRestLoggingCallback)
	{
		// Sends Rest Logging event.
		// ReactorDispatch should free the allocated memory buffer (pResponseBuffer, pResponseBuffer->data).
		shouldFreeBuffer = RSSL_FALSE;
		RsslReactorLoggingEvent* pEvent = (RsslReactorLoggingEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);

		rsslClearReactorLoggingEvent(pEvent);
		pEvent->pRestLoggingMessage = pResponseBuffer;

		ret = rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent);
	}

	if (shouldFreeBuffer == RSSL_TRUE)
	{
		free(pResponseBuffer->data);
		free(pResponseBuffer);
	}

	return ret;
}

RsslRet restResponseErrDump(RsslReactorImpl* pReactorImpl, RsslError* pErrorOutput)
{
	if (pErrorOutput == NULL)
		return RSSL_RET_INVALID_ARGUMENT;

	// Allocates memory for buffer and fills up it.
	RsslBuffer* pResponseErrBuffer = rsslRestResponseErrDumpBuffer(pErrorOutput);

	if (pResponseErrBuffer == NULL)
		return RSSL_RET_FAILURE;
	if (pResponseErrBuffer->data == NULL || pResponseErrBuffer->length == 0)
	{
		if (pResponseErrBuffer->data)
			free(pResponseErrBuffer->data);
		free(pResponseErrBuffer);
		return RSSL_RET_FAILURE;
	}

	RsslRet ret = RSSL_RET_SUCCESS;
	RsslBool shouldFreeBuffer = RSSL_TRUE;

	if (pReactorImpl->restEnableLog)
	{
		// Prints the logging message and frees the allocated memory buffer.
		FILE* pOutputStream = pReactorImpl->restLogOutputStream;

		if (!pOutputStream)
			pOutputStream = stdout;

		fprintf(pOutputStream, "%s", pResponseErrBuffer->data);
		fflush(pOutputStream);
	}
	if (pReactorImpl->restEnableLogViaCallback &&  pReactorImpl->pRestLoggingCallback)
	{
		// Sends Rest Logging event.
		// ReactorDispatch should free the allocated memory buffer (pResponseErrBuffer, pResponseErrBuffer->data).
		shouldFreeBuffer = RSSL_FALSE;
		RsslReactorLoggingEvent* pEvent = (RsslReactorLoggingEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);

		rsslClearReactorLoggingEvent(pEvent);
		pEvent->pRestLoggingMessage = pResponseErrBuffer;

		ret = rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent);
	}

	if (shouldFreeBuffer == RSSL_TRUE)
	{
		free(pResponseErrBuffer->data);
		free(pResponseErrBuffer);
	}

	return ret;
}

static void rsslRestAuthTokenResponseCallbackForExplicitSD(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorExplicitServiceDiscoveryInfo* pExplicitSDInfo = (RsslReactorExplicitServiceDiscoveryInfo*)event->closure;
	RsslErrorInfo rsslErrorInfo;
	RsslReactorImpl* pReactorImpl = (RsslReactorImpl*)pExplicitSDInfo->pReactor;
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;
	RsslUInt32 statusCode;
	RsslRestRequestArgs* pRestRequestArgs;
	RsslReactorTokenSessionImpl* pTokenSession = pExplicitSDInfo->pTokenSessionImpl;
	RsslReactorErrorInfoImpl* pReactorErrorInfoImpl;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pReactorImpl, restresponse, &rsslErrorInfo.rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Set the HTTP response status code for the channel */
	statusCode = restresponse->statusCode;
	pExplicitSDInfo->httpStatusCode = statusCode;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	switch (statusCode)
	{
		case 200: /* OK*/
		{
			RsslRestHandle* pRestHandle;

			if (pTokenSession->rsslAccessTokenRespBuffer.length < restresponse->dataBody.length)
			{
				if (pTokenSession->rsslAccessTokenRespBuffer.data)
				{
					free(pTokenSession->rsslAccessTokenRespBuffer.data);
				}

				pTokenSession->rsslAccessTokenRespBuffer.length = restresponse->dataBody.length;
				pTokenSession->rsslAccessTokenRespBuffer.data = (char*)malloc(pTokenSession->rsslAccessTokenRespBuffer.length);

				if (pTokenSession->rsslAccessTokenRespBuffer.data == 0)
				{
					rsslClearBuffer(&pTokenSession->rsslAccessTokenRespBuffer);
					RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
					goto HandleRequestFailure;
				}
			}

			if (pExplicitSDInfo->sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
			{
				RsslInt tokenExpiresTime;

				if (rsslRestParseAccessTokenV1(&restresponse->dataBody, &pTokenSession->tokenInformation.accessToken, &pTokenSession->tokenInformation.refreshToken,
					&pTokenSession->tokenInformation.expiresIn, &pTokenSession->tokenInformation.tokenType,
					&pTokenSession->tokenInformation.scope, &pTokenSession->rsslAccessTokenRespBuffer, &rsslErrorInfo.rsslError) != RSSL_RET_SUCCESS)
				{
					RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
					goto HandleRequestFailure;
				}

				/* Set the original expires in seconds for the password grant. */
				pTokenSession->originalExpiresIn = pTokenSession->tokenInformation.expiresIn;

				tokenExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (pTokenSession->tokenInformation.expiresIn * 1000);
				pTokenSession->nextExpiresTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec) + (RsslInt)(((double)pTokenSession->tokenInformation.expiresIn * pReactorImpl->tokenReissueRatio) * 1000);
				pTokenSession->tokenSessionState = RSSL_RC_TOKEN_SESSION_IMPL_RECEIVED_AUTH_TOKEN;
				pTokenSession->lastTokenUpdatedTime = getCurrentTimeMs(pReactorImpl->ticksPerMsec);
				RTR_ATOMIC_SET64(pTokenSession->tokenExpiresTime, tokenExpiresTime);
				RTR_ATOMIC_SET(pTokenSession->sendTokenRequest, 1);

				RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
			}
			else
			{
				if (rsslRestParseAccessTokenV2(&restresponse->dataBody, &pTokenSession->tokenInformation.accessToken, &pTokenSession->tokenInformation.refreshToken,
					&pTokenSession->tokenInformation.expiresIn, &pTokenSession->tokenInformation.tokenType,
					&pTokenSession->tokenInformation.scope, &pTokenSession->rsslAccessTokenRespBuffer, &rsslErrorInfo.rsslError) != RSSL_RET_SUCCESS)
				{
					RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
					goto HandleRequestFailure;
				}

				RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
			}

			/* Send a non-blocking request to the service discovery */
			if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorImpl, &pReactorImpl->serviceDiscoveryURL,
				pExplicitSDInfo->serviceDiscoveryOptions.transport, pExplicitSDInfo->serviceDiscoveryOptions.dataFormat, &pTokenSession->tokenInformation.tokenType,
				&pTokenSession->tokenInformation.accessToken,
				&pExplicitSDInfo->restRequestBuf, pExplicitSDInfo, &rsslErrorInfo)) == 0)
			{
				goto HandleRequestFailure;
			}

			_assignServiceDiscoveryOptionsToRequestArgs(&pExplicitSDInfo->serviceDiscoveryOptions,
				&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

			if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
				(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslErrorInfo.rsslError);

			pExplicitSDInfo->restRequestType = RSSL_RCIMPL_ET_REST_REQ_SERVICE_DISCOVERY;
			if ((pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
				rsslRestServiceDiscoveryResponseCallbackForExplicitSD,
				rsslRestErrorCallbackForExplicitSD,
				&pExplicitSDInfo->restResponseBuf, &rsslErrorInfo.rsslError)) == 0)
			{
				free(pRestRequestArgs);
				goto HandleRequestFailure;
			}

			free(pRestRequestArgs);
			
			break;
		}
		case 301: /* Moved Permanently */
		case 308: /* Permanent Redirect */
		case 302: /* Found (Previously "Moved temporarily") */
		case 307: /* Temporary Redirect (Request method is not allowed to be changed) */
		{
			RsslBuffer* tempUri = NULL;

			tempUri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);

			if (tempUri != NULL)
			{
				RsslRestRequestArgs* pRestRequestArgs;
				RsslBuffer requestURL;

				requestURL.data = (tempUri->data + 1);
				requestURL.length = tempUri->length - 1;

				if (pExplicitSDInfo->sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
				{
					pRestRequestArgs = _reactorCreateTokenRequestV1(pReactorImpl, &requestURL,
						&pExplicitSDInfo->serviceDiscoveryOptions.userName, &pExplicitSDInfo->serviceDiscoveryOptions.password,
						NULL, /* For specifying a new password */
						&pExplicitSDInfo->serviceDiscoveryOptions.clientId,
						&pExplicitSDInfo->serviceDiscoveryOptions.clientSecret,
						&pExplicitSDInfo->serviceDiscoveryOptions.tokenScope,
						pExplicitSDInfo->serviceDiscoveryOptions.takeExclusiveSignOnControl,
						&pExplicitSDInfo->restRequestBuf, pExplicitSDInfo, &rsslErrorInfo);
				}
				else
				{
					pRestRequestArgs = _reactorCreateTokenRequestV2(pReactorImpl, &requestURL,
						&pExplicitSDInfo->serviceDiscoveryOptions.clientId, &pExplicitSDInfo->serviceDiscoveryOptions.clientSecret,
						&pExplicitSDInfo->serviceDiscoveryOptions.clientJWK, &pExplicitSDInfo->serviceDiscoveryOptions.audience,
						&pExplicitSDInfo->serviceDiscoveryOptions.tokenScope, &pExplicitSDInfo->restRequestBuf,
						pExplicitSDInfo, &rsslErrorInfo);
				}

				if (pRestRequestArgs)
				{
					RsslRestHandle* pHandle = NULL;
					_assignServiceDiscoveryOptionsToRequestArgs(&pExplicitSDInfo->serviceDiscoveryOptions,
						&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

					if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
						(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslErrorInfo.rsslError);

					/* Acquires the access token mutex to start sending authentication request. */
					RSSL_MUTEX_LOCK(&pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);
					if ((pHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
						rsslRestAuthTokenResponseCallbackForExplicitSD, rsslRestErrorCallbackForExplicitSD,
						&pExplicitSDInfo->restResponseBuf, &rsslErrorInfo.rsslError)) != 0)
					{
						/* Successfully sent the REST request */
						free(pRestRequestArgs);

						/* Unlock the access mutex whenever receives the response */
						return;
					}
					else
					{
						RSSL_MUTEX_UNLOCK(&pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);
						free(pRestRequestArgs);

						goto HandleRequestFailure;
					}
				}
				else
				{
					goto HandleRequestFailure;
				}
			}
			else
			{
				rsslErrorInfo.rsslError.rsslErrorId = RSSL_RET_FAILURE;
				snprintf(rsslErrorInfo.rsslError.text, MAX_RSSL_ERROR_TEXT, "Failed to retrive a redirect token service URL.");
				goto HandleRequestFailure;
			}
		}
		default:
		{
			RSSL_MUTEX_UNLOCK(&pTokenSession->accessTokenMutex);
			rsslErrorInfo.rsslError.rsslErrorId = RSSL_RET_FAILURE;
			snprintf(rsslErrorInfo.rsslError.text, MAX_RSSL_ERROR_TEXT, "%s", restresponse->dataBody.data);
			goto HandleRequestFailure;
		}
	}

	return;

HandleRequestFailure:

	pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
	rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
	if (pReactorErrorInfoImpl)
	{
		rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"%s", rsslErrorInfo.rsslError.text);
	}

	RsslReactorRestRequestResponseEvent* pRestErrorEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	rsslClearReactorRestRequestResponseEvent(pRestErrorEvent);

	pRestErrorEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;
	pRestErrorEvent->pExplicitSDInfo = pExplicitSDInfo;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pRestErrorEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
	}

	// Add to the inactive token session list for freeing it later when the token session is created by explicit service discovery
	if (pExplicitSDInfo->pTokenSessionImpl)
	{
		RsslReactorTokenSessionImpl* pTokenSessionImpl = pExplicitSDInfo->pTokenSessionImpl;
		if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 && pTokenSessionImpl->pExplicitServiceDiscoveryInfo)
		{
			RSSL_MUTEX_LOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
			if (pTokenSessionImpl->reactorChannelList.count == 0 && pTokenSessionImpl->numberOfWaitingChannels == 0)
			{
				rsslHashTableRemoveLink(&(pReactorImpl->reactorWorker.reactorTokenManagement.sessionByNameAndClientIdHt), &pTokenSessionImpl->hashLinkNameAndClientId);

				if (pTokenSessionImpl->sessionLink.next != NULL && pTokenSessionImpl->sessionLink.prev != NULL)
					rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSessionImpl->sessionLink);

				rsslQueueAddLinkToBack(&pReactorWorker->freeInvalidTokenSessions, &pTokenSessionImpl->invalidSessionLink);
			}
			RSSL_MUTEX_UNLOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
		}
	}

	return;
}

static void rsslRestErrorCallbackForExplicitSD(RsslError* rsslError, RsslRestResponseEvent* event)
{
	RsslReactorExplicitServiceDiscoveryInfo* pExplicitSDInfo = (RsslReactorExplicitServiceDiscoveryInfo*)event->closure;
	RsslReactorImpl* pReactorImpl = (RsslReactorImpl*)pExplicitSDInfo->pReactor;
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;
	RsslReactorErrorInfoImpl* pReactorErrorInfoImpl;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)restResponseErrDump(pReactorImpl, rsslError);

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	pExplicitSDInfo->httpStatusCode = 0;

	RSSL_MUTEX_UNLOCK(&pExplicitSDInfo->pTokenSessionImpl->accessTokenMutex);

	pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
	rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
	if (pReactorErrorInfoImpl)
	{
		rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"%s", rsslError->text);
	}

	RsslReactorRestRequestResponseEvent* pRestErrorEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	rsslClearReactorRestRequestResponseEvent(pRestErrorEvent);

	pRestErrorEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;
	pRestErrorEvent->pExplicitSDInfo = pExplicitSDInfo;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pRestErrorEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
		return;
	}

	if (pExplicitSDInfo->restRequestType == RSSL_RCIMPL_ET_REST_REQ_AUTH_SERVICE)
	{
		RsslReactorTokenSessionImpl* pTokenSessionImpl = pExplicitSDInfo->pTokenSessionImpl;
		if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1 && pTokenSessionImpl->pExplicitServiceDiscoveryInfo)
		{
			RSSL_MUTEX_LOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
			if (pTokenSessionImpl->reactorChannelList.count == 0 && pTokenSessionImpl->numberOfWaitingChannels == 0)
			{
				rsslHashTableRemoveLink(&(pReactorImpl->reactorWorker.reactorTokenManagement.sessionByNameAndClientIdHt), &pTokenSessionImpl->hashLinkNameAndClientId);

				if (pTokenSessionImpl->sessionLink.next != NULL && pTokenSessionImpl->sessionLink.prev != NULL)
					rsslQueueRemoveLink(&pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionList, &pTokenSessionImpl->sessionLink);

				rsslQueueAddLinkToBack(&pReactorWorker->freeInvalidTokenSessions, &pTokenSessionImpl->invalidSessionLink);
			}
			RSSL_MUTEX_UNLOCK(&(pReactorImpl->reactorWorker.reactorTokenManagement.tokenSessionMutex));
		}
	}
}

static void rsslRestServiceDiscoveryResponseCallbackForExplicitSD(RsslRestResponse* restresponse, RsslRestResponseEvent* event)
{
	RsslReactorExplicitServiceDiscoveryInfo* pExplicitSDInfo = (RsslReactorExplicitServiceDiscoveryInfo*)event->closure;
	RsslErrorInfo rsslErrorInfo;
	RsslReactorImpl* pReactorImpl = (RsslReactorImpl*)pExplicitSDInfo->pReactor;
	RsslReactorWorker* pReactorWorker = &pReactorImpl->reactorWorker;
	RsslUInt32 statusCode;
	RsslRestRequestArgs* pRestRequestArgs;
	RsslReactorTokenSessionImpl* pTokenSession = pExplicitSDInfo->pTokenSessionImpl;
	RsslReactorErrorInfoImpl* pReactorErrorInfoImpl;

	if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
		(void)rsslRestResponseDump(pReactorImpl, restresponse, &rsslErrorInfo.rsslError);

	/* Releases the old memory and points the buffer to the new location. */
	if (restresponse->isMemReallocated)
	{
		free(event->userMemory->data);
		(*event->userMemory) = restresponse->reallocatedMem;
	}

	/* Set the HTTP response status code for the channel */
	statusCode = restresponse->statusCode;
	pExplicitSDInfo->httpStatusCode = statusCode;

	/* Cleaning up the RsslRestHandle later by the ReactorWorker */
	rsslQueueAddLinkToBack(&pReactorWorker->disposableRestHandles, &event->handle->queueLink);

	switch (statusCode)
	{
		case 200: /* OK*/
		{
			if (pExplicitSDInfo->parseRespBuffer.length < restresponse->dataBody.length)
			{
				free(pExplicitSDInfo->parseRespBuffer.data);
				pExplicitSDInfo->parseRespBuffer.length = restresponse->dataBody.length + 1;
				pExplicitSDInfo->parseRespBuffer.data = (char*)malloc(pExplicitSDInfo->parseRespBuffer.length);

				if (pExplicitSDInfo->parseRespBuffer.data == 0)
				{
					rsslClearBuffer(&pExplicitSDInfo->parseRespBuffer);
					goto HandleRequestFailure;
				}

				memset(pExplicitSDInfo->parseRespBuffer.data, 0, pExplicitSDInfo->parseRespBuffer.length);

			}

			memcpy(pExplicitSDInfo->parseRespBuffer.data, restresponse->dataBody.data, restresponse->dataBody.length);

			RsslReactorRestRequestResponseEvent* pEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
			rsslClearReactorRestRequestResponseEvent(pEvent);

			pEvent->pExplicitSDInfo = pExplicitSDInfo;

			if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pEvent)
				== RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
			{
				_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
				return;
			}

			break;
		}
		case 301: /* Moved Permanently */
		case 308: /* Permanent Redirect */
		case 302: /* Found (Previously "Moved temporarily") */
		case 307: /* Temporary Redirect (Request method is not allowed to be changed) */
		{
			RsslBuffer* tempUri = getHeaderValue(&restresponse->headers, &rssl_rest_location_header_text);

			if (tempUri != NULL)
			{
				RsslBuffer requestURL;
				RsslRestHandle* pRestHandle;

				requestURL.data = (tempUri->data + 1);
				requestURL.length = tempUri->length - 1;

				if ((pRestRequestArgs = _reactorCreateRequestArgsForServiceDiscovery(pReactorImpl, &requestURL,
					pExplicitSDInfo->serviceDiscoveryOptions.transport, RSSL_RD_DP_INIT, &pTokenSession->tokenInformation.tokenType,
					&pTokenSession->tokenInformation.accessToken,
					&pExplicitSDInfo->restRequestBuf, pExplicitSDInfo, &rsslErrorInfo)) == 0)
				{
					goto HandleRequestFailure;
				}

				_assignServiceDiscoveryOptionsToRequestArgs(&pExplicitSDInfo->serviceDiscoveryOptions,
					&pReactorImpl->restProxyOptions, pReactorImpl->restVerboseMode, pRestRequestArgs);

				if (pReactorImpl->restEnableLog || pReactorImpl->restEnableLogViaCallback)
					(void)rsslRestRequestDump(pReactorImpl, pRestRequestArgs, &rsslErrorInfo.rsslError);

				pExplicitSDInfo->restRequestType = RSSL_RCIMPL_ET_REST_REQ_SERVICE_DISCOVERY;
				if ((pRestHandle = rsslRestClientNonBlockingRequest(pReactorImpl->pRestClient, pRestRequestArgs,
					rsslRestServiceDiscoveryResponseCallbackForExplicitSD,
					rsslRestErrorCallbackForExplicitSD,
					&pExplicitSDInfo->restResponseBuf, &rsslErrorInfo.rsslError)) == 0)
				{
					free(pRestRequestArgs);
					goto HandleRequestFailure;
				}

				free(pRestRequestArgs);
			}
			else
			{
				rsslErrorInfo.rsslError.rsslErrorId = RSSL_RET_FAILURE;
				snprintf(rsslErrorInfo.rsslError.text, MAX_RSSL_ERROR_TEXT, "Failed to retrive a redirect service discovery URL.");
			}

			break;
		}
		default:
		{
			rsslErrorInfo.rsslError.rsslErrorId = RSSL_RET_FAILURE;
			snprintf(rsslErrorInfo.rsslError.text, MAX_RSSL_ERROR_TEXT, "%s", restresponse->dataBody.data);
			goto HandleRequestFailure;
		}
	}

	return;

HandleRequestFailure:

	pReactorErrorInfoImpl = rsslReactorGetErrorInfoFromPool(&pReactorImpl->reactorWorker);
	rsslClearReactorErrorInfoImpl(pReactorErrorInfoImpl);
	if (pReactorErrorInfoImpl)
	{
		rsslSetErrorInfo(&pReactorErrorInfoImpl->rsslErrorInfo, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"%s", rsslErrorInfo.rsslError.text);
	}

	RsslReactorRestRequestResponseEvent* pRestErrorEvent = (RsslReactorRestRequestResponseEvent*)rsslReactorEventQueueGetFromPool(&pReactorImpl->reactorEventQueue);
	rsslClearReactorRestRequestResponseEvent(pRestErrorEvent);

	pRestErrorEvent->pReactorErrorInfoImpl = pReactorErrorInfoImpl;
	pRestErrorEvent->pExplicitSDInfo = pExplicitSDInfo;

	if (!RSSL_ERROR_INFO_CHECK(rsslReactorEventQueuePut(&pReactorImpl->reactorEventQueue, (RsslReactorEventImpl*)pRestErrorEvent) == RSSL_RET_SUCCESS, RSSL_RET_FAILURE, &pReactorWorker->workerCerr))
	{
		_reactorWorkerShutdown(pReactorImpl, &pReactorWorker->workerCerr);
		return;
	}
}

/* This function supports both OAuth V1 and V2 versions of session management */
static RsslReactorOAuthCredential* rsslCreateOAuthCredentialFromExplicitSD(int sessionMgntVersion, RsslReactorServiceDiscoveryOptions* pServiceDiscoveryOptions)
{
	RsslReactorOAuthCredential* pOAuthCredentialOut;
	RsslReactorOAuthCredential defaultOAuthCredential;
	RsslBuffer dataBuffer;
	char* pData;
	char* pCurPos;
	size_t msgSize = sizeof(RsslReactorOAuthCredential);
	size_t clientIdLength = (pServiceDiscoveryOptions->clientId.length) ? pServiceDiscoveryOptions->clientId.length : 0;
	size_t userNameLength = pServiceDiscoveryOptions->userName.length;
	size_t dataLength = 0;
	RsslBuffer tokenScope;
	rsslClearReactorOAuthCredential(&defaultOAuthCredential);
	tokenScope = pServiceDiscoveryOptions->tokenScope.length > 0 ? pServiceDiscoveryOptions->tokenScope : defaultOAuthCredential.tokenScope;
	dataLength += tokenScope.length;
	dataLength += clientIdLength;
	
	if (sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
	{
		dataLength += userNameLength;
		dataLength += pServiceDiscoveryOptions->password.length;
	}
	else
	{
		dataLength += pServiceDiscoveryOptions->clientJWK.length;
		dataLength += pServiceDiscoveryOptions->clientSecret.length;
		dataLength += pServiceDiscoveryOptions->audience.length;
	}

	/* Returns the NULL as there is no OAth credential available */
	if ( (sessionMgntVersion == RSSL_RC_SESSMGMT_V1 &&userNameLength == 0) ||
		(sessionMgntVersion == RSSL_RC_SESSMGMT_V2 && clientIdLength == 0))
	{
		return NULL;
	}

	if ((pData = (char*)malloc(msgSize + dataLength)) == NULL)
	{
		return NULL;
	}

	memset(pData, 0, msgSize + dataLength);

	pOAuthCredentialOut = (RsslReactorOAuthCredential*)pData;

	/* Copies a reference to the callback if specified by users */
	pOAuthCredentialOut->pOAuthCredentialEventCallback = NULL;
	pOAuthCredentialOut->takeExclusiveSignOnControl = pServiceDiscoveryOptions->takeExclusiveSignOnControl;
	pOAuthCredentialOut->userSpecPtr = NULL;

	pCurPos = pData + msgSize;

	rsslClearBuffer(&dataBuffer);
	if (sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
	{
		dataBuffer = pServiceDiscoveryOptions->userName;

		if (dataBuffer.length)
		{
			pOAuthCredentialOut->userName.length = dataBuffer.length;
			pOAuthCredentialOut->userName.data = pCurPos;
			memcpy(pOAuthCredentialOut->userName.data, dataBuffer.data, pOAuthCredentialOut->userName.length);
			pCurPos += pOAuthCredentialOut->userName.length;
		}
	}

	rsslClearBuffer(&dataBuffer);
	dataBuffer = pServiceDiscoveryOptions->clientId;

	if (dataBuffer.length)
	{
		pOAuthCredentialOut->clientId.length = dataBuffer.length;
		pOAuthCredentialOut->clientId.data = pCurPos;
		memcpy(pOAuthCredentialOut->clientId.data, dataBuffer.data, pOAuthCredentialOut->clientId.length);
		pCurPos += pOAuthCredentialOut->clientId.length;
	}


	rsslClearBuffer(&dataBuffer);
	if (sessionMgntVersion == RSSL_RC_SESSMGMT_V1)
	{
		dataBuffer = pServiceDiscoveryOptions->password;

		if (dataBuffer.length)
		{
			pOAuthCredentialOut->password.length = dataBuffer.length;
			pOAuthCredentialOut->password.data = pCurPos;
			memcpy(pOAuthCredentialOut->password.data, dataBuffer.data, pOAuthCredentialOut->password.length);
			pCurPos += pOAuthCredentialOut->password.length;
		}
	}
	else
	{
		if (pServiceDiscoveryOptions->clientSecret.length && pServiceDiscoveryOptions->clientSecret.data)
		{
			pOAuthCredentialOut->clientSecret.length = pServiceDiscoveryOptions->clientSecret.length;
			pOAuthCredentialOut->clientSecret.data = pCurPos;
			memcpy(pOAuthCredentialOut->clientSecret.data, pServiceDiscoveryOptions->clientSecret.data, pOAuthCredentialOut->clientSecret.length);
			pCurPos += pOAuthCredentialOut->clientSecret.length;
		}

		if (pServiceDiscoveryOptions->clientJWK.length && pServiceDiscoveryOptions->clientJWK.data)
		{
			pOAuthCredentialOut->clientJWK.length = pServiceDiscoveryOptions->clientJWK.length;
			pOAuthCredentialOut->clientJWK.data = pCurPos;
			memcpy(pOAuthCredentialOut->clientJWK.data, pServiceDiscoveryOptions->clientJWK.data, pOAuthCredentialOut->clientJWK.length);
			pCurPos += pOAuthCredentialOut->clientJWK.length;
		}

		if (pServiceDiscoveryOptions->audience.length && pServiceDiscoveryOptions->audience.data)
		{
			pOAuthCredentialOut->audience.length = pServiceDiscoveryOptions->audience.length;
			pOAuthCredentialOut->audience.data = pCurPos;
			memcpy(pOAuthCredentialOut->audience.data, pServiceDiscoveryOptions->audience.data, pOAuthCredentialOut->audience.length);
			pCurPos += pOAuthCredentialOut->audience.length;
		}
	}

	if (tokenScope.length && tokenScope.data)
	{
		pOAuthCredentialOut->tokenScope.length = tokenScope.length;
		pOAuthCredentialOut->tokenScope.data = pCurPos;
		memcpy(pOAuthCredentialOut->tokenScope.data, tokenScope.data, pOAuthCredentialOut->tokenScope.length);
		pCurPos += pOAuthCredentialOut->tokenScope.length;
	}

	return pOAuthCredentialOut;
}

static RsslRet rsslAddTokenSessionFromExplicitSD(RsslReactorImpl* pReactorImpl, RsslReactorExplicitServiceDiscoveryInfo* pExplicitServiceDiscoveryInfo, 
	RsslErrorInfo *pError)
{
	RsslReactorTokenSessionImpl* pTokenSessionImpl = NULL;
	RsslHashLink* pHashLink = NULL;
	RsslReactorTokenManagementImpl* pTokenManagementImpl = &pReactorImpl->reactorWorker.reactorTokenManagement;
	RsslBuffer sessionKey = RSSL_INIT_BUFFER;
	RsslReactorOAuthCredential* pReactorOAuthCredential = NULL;

	pReactorOAuthCredential = rsslCreateOAuthCredentialFromExplicitSD(pExplicitServiceDiscoveryInfo->sessionMgntVersion,
		&pExplicitServiceDiscoveryInfo->serviceDiscoveryOptions);

	if (pReactorOAuthCredential == NULL)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to allocate memory for creating RsslReactorOAuthCredential.");

		return RSSL_RET_FAILURE;
	}

	pTokenSessionImpl = (RsslReactorTokenSessionImpl*)malloc(sizeof(RsslReactorTokenSessionImpl));

	if (pTokenSessionImpl == 0)
	{
		rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
			"Failed to allocate memory for creating RsslReactorTokenSessionImpl.");

		free(pReactorOAuthCredential);
		return RSSL_RET_FAILURE;
	}

	rsslClearReactorTokenSessionImpl(pTokenSessionImpl);
	pTokenSessionImpl->pReactor = (RsslReactor*)pReactorImpl;
	pTokenSessionImpl->reissueTokenAttemptLimit = pReactorImpl->reissueTokenAttemptLimit;
	pTokenSessionImpl->sessionVersion = pExplicitServiceDiscoveryInfo->sessionMgntVersion;

	if (pTokenSessionImpl->sessionVersion == RSSL_RC_SESSMGMT_V1)
	{
		/* Copy the rsslReactor's token service URL if present.  If not, use the default location for V1 */
		if (pReactorImpl->tokenServiceURLV1.data != 0 && pReactorImpl->tokenServiceURLV1.length != 0)
		{
			pTokenSessionImpl->sessionAuthUrl.length = pReactorImpl->tokenServiceURLBufferV1.length;
			if (!(pTokenSessionImpl->sessionAuthUrl.data = (char*)malloc(pReactorImpl->tokenServiceURLBufferV1.length + 1)))
			{
				rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to allocate memory for the token service URL.");

				free(pReactorOAuthCredential);
				free(pTokenSessionImpl);
				return RSSL_RET_FAILURE;
			}

			memset(pTokenSessionImpl->sessionAuthUrl.data, 0, pReactorImpl->tokenServiceURLBufferV1.length + 1);
			strncpy(pTokenSessionImpl->sessionAuthUrl.data, pReactorImpl->tokenServiceURLBufferV1.data, pTokenSessionImpl->sessionAuthUrl.length);
		}
		else
		{
			pTokenSessionImpl->sessionAuthUrl.length = rssl_rest_token_url_v1.length;
			if (!(pTokenSessionImpl->sessionAuthUrl.data = (char*)malloc(rssl_rest_token_url_v1.length + 1)))
			{
				rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__, "Failed to allocate memory for the token service URL.");

				free(pReactorOAuthCredential);
				free(pTokenSessionImpl);
				return RSSL_RET_FAILURE;
			}

			memset(pTokenSessionImpl->sessionAuthUrl.data, 0, rssl_rest_token_url_v1.length + 1);
			strncpy(pTokenSessionImpl->sessionAuthUrl.data, rssl_rest_token_url_v1.data, pTokenSessionImpl->sessionAuthUrl.length);
		}

		sessionKey.length = pExplicitServiceDiscoveryInfo->serviceDiscoveryOptions.userName.length;
		sessionKey.data = (char*)malloc(sessionKey.length);
		if (sessionKey.data == 0)
		{
			free(pReactorOAuthCredential);
			free(pTokenSessionImpl->sessionAuthUrl.data);
			free(pTokenSessionImpl);

			rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to allocate memory for creating session identifier.");

			return RSSL_RET_FAILURE;
		}

		memcpy(sessionKey.data, pExplicitServiceDiscoveryInfo->serviceDiscoveryOptions.userName.data, sessionKey.length);

		/* Allocates memory to store temporary URL redirect */
		pTokenSessionImpl->temporaryURLBuffer.length = RSSL_REACTOR_DEFAULT_URL_LENGHT;
		pTokenSessionImpl->temporaryURLBuffer.data = (char*)malloc(pTokenSessionImpl->temporaryURLBuffer.length);
		if (pTokenSessionImpl->temporaryURLBuffer.data == 0)
		{
			rsslSetErrorInfo(pError, RSSL_EIC_FAILURE, RSSL_RET_FAILURE, __FILE__, __LINE__,
				"Failed to allocate memory for storing temporary URL redirect.");

			free(pReactorOAuthCredential);
			free(pTokenSessionImpl->sessionAuthUrl.data);
			free(sessionKey.data);
			free(pTokenSessionImpl);

			return RSSL_RET_FAILURE;
		}

		/* Copy the key for the HashTable */
		pTokenSessionImpl->userNameAndClientId = sessionKey;

		/* Inserted to the HashTable for searching the token sessions */
		rsslHashTableInsertLink(&pTokenManagementImpl->sessionByNameAndClientIdHt, &pTokenSessionImpl->hashLinkNameAndClientId,
			&pTokenSessionImpl->userNameAndClientId, NULL);

		/* Inserted to the token session list for token renewal */
		if (pTokenSessionImpl->sessionLink.next == 0 || pTokenSessionImpl->sessionLink.prev == 0)
			rsslQueueAddLinkToBack(&pTokenManagementImpl->tokenSessionList, &pTokenSessionImpl->sessionLink);
	}

	/* Assigned the token session */
	pTokenSessionImpl->pOAuthCredential = pReactorOAuthCredential;
	pTokenSessionImpl->pExplicitServiceDiscoveryInfo = pExplicitServiceDiscoveryInfo;
	pExplicitServiceDiscoveryInfo->pTokenSessionImpl = pTokenSessionImpl;

	return RSSL_RET_SUCCESS;
}

