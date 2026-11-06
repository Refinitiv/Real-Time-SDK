/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#ifndef RSSL_REACTOR_UNIT_TESTS_H
#define RSSL_REACTOR_UNIT_TESTS_H

#include "rtr/rsslReactor.h"
#include "testFramework.h"
#include "gtest/gtest.h"
#include "rtr/rsslVAUtils.h"
#include "rtr/rsslNotifier.h"

#include "rtr/rsslQueue.h"
#include "rtr/rsslEventSignal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include "rtr/rsslThread.h"
#include "rtr/rsslGetTime.h"
#ifndef NO_ETA_CPU_BIND
#include "rtr/rsslBindThread.h"
#include "rtr/bindthread.h"
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <time.h>
#define strtok_r strtok_s
#undef FD_SETSIZE
#define FD_SETSIZE 6400
#else
//#define FD_SETSIZE 6400
#include <sys/time.h>
#include <sys/types.h>
#include <sys/timeb.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#ifndef INSTANTIATE_TEST_SUITE_P
#define INSTANTIATE_TEST_SUITE_P INSTANTIATE_TEST_CASE_P
#endif

#define MAX_REACTOR_CONS (FD_SETSIZE/3)

namespace rsslReactorTests
{

/* When we dispatch, we will copy whatever message we got from the callback
 * so we can verify it's what we expected. */

typedef enum
{
	MUT_MSG_NONE,
	MUT_MSG_CONN,
	MUT_MSG_RDM,
	MUT_MSG_RSSL
} MutMsgType;

/* Note: Keeping things simple for now -- using a struct and not a union for this */
typedef struct
{
	MutMsgType mutMsgType;
	RsslReactorChannelEvent channelEvent;
	RsslRDMMsg  rdmMsg;

	char memoryBlock[4000];
	RsslBuffer memoryBuffer;

	char rsslMsgBlock[4000];
	RsslBuffer rsslMsgBuffer;
	RsslMsg *pRsslMsg;

	RsslReactorChannel *pReactorChannel;

	/* Count for number of times the callback has been invoked */
	int msgCount;

} MutMsg;

typedef struct
{
	RsslReactor *pReactor;
	MutMsg mutMsg;
	fd_set readFds, writeFds, exceptFds;
	RsslBool closeConnections; /* Automatically close connections when they go down(return RSSL_RC_CRET_CLOSE instead of RSSL_RC_CRET_SUCCESS) */
	RsslInt32 reconnectAttempts; /* For some callbacks, means an additional connection will be added in the callback */
	RsslRet previousDispatchRet;
	RsslNotifier *pNotifier; /* Notifier the test will use for this reactor's descriptors. If not set, it will use select() for notification. */
	RsslNotifierEvent *pReactorNotifierEvent; /* Notification for the Reactor's event queue. */

	RsslInt32 channelDownEventCount; /* Number of channel-down events received. */
	RsslInt32 channelDownReconnectingEventCount; /* Number of channel-down-reconnecting events received. */

	RsslInt32 numOfAuthTokenInfoCount; /* Number of authentication token received. */
	RsslInt32 numOfAuthTokenInfoErrorCount; /* Number of authentication token error received. */
	RsslInt32 authTokenInfoErrorTextLength; /* The length of the error message if any. */
	RsslUInt32 authEventStatusCode; /* The HTTP status code */

} MyReactor;

typedef struct
{
	MyReactor *pMyReactor;
	RsslReactorChannel *pReactorChannel;
	RsslBool isServer;

	/* Used by Multithreaded dispatch test */
	RsslInt32 msgsToSend;
	RsslInt32 msgsToRecv;

	RsslNotifierEvent *pNotifierEvent; /* Notification for the reactorChannel. */
} MyReactorChannel;

/*These copy of structures from Reactor structures need to be used for casting in reactorUnitTests_EventPoolSize
@ATTENTION! 
@These structures would be modified if the original (from Reactor) structures were modified!
*/
typedef struct 
{
	RsslQueue eventPool;
	RsslQueue eventQueue;
	RsslMutex eventPoolLock;
	RsslMutex eventQueueLock;
	void *pLastEvent;
	void *pParentGroup;
	RsslQueueLink readyEventQueueLink;
	RsslBool isInActiveEventQueueGroup;
} MyReactorEventQueue;

typedef struct 
{
	RsslQueue readyEventQueueGroup;
	RsslMutex lock;
	RsslEventSignal eventSignal;
} MyReactorEventQueueGroup;

typedef struct 
{
	RsslQueue initializingChannels;	
	RsslQueue activeChannels;			
	RsslQueue inactiveChannels;			
	RsslQueue reconnectingChannels;
	RsslQueue disposableRestHandles; 
	RsslNotifier *pNotifier; 
	RsslNotifierEvent *pQueueNotifierEvent;	
	RsslInt64 lastRecordedTimeMs;
	RsslThreadId thread;
	MyReactorEventQueue workerQueue;
} MyRsslReactorWorker;

typedef struct 
{
	RsslReactor reactor;							
	void *channelPoolArray;
	RsslQueue channelPool;				
	RsslQueue initializingChannels;	
	RsslQueue activeChannels;			
	RsslQueue inactiveChannels;			
	RsslQueue closingChannels;			
	RsslQueue reconnectingChannels;		
	RsslThreadId thread;
	MyReactorEventQueue reactorEventQueue; 
	RsslNotifier *pNotifier; 
	RsslNotifierEvent *pQueueNotifierEvent; 
	RsslBuffer memoryBuffer;
	RsslInt64 lastRecordedTimeMs;
	RsslInt32 channelCount;			
	RsslInt32 maxEventsInPool;
	RsslBool sendJsonConvError;
	RsslMutex interfaceLock; 
	RsslBool inReactorFunction;
	MyReactorEventQueueGroup activeEventQueueGroup;
	MyRsslReactorWorker reactorWorker;			
} MyReactorImpl;

void clearMutMsg(MutMsg *pMutMsg);
void copyMutRDMMsg(MutMsg *pMutMsg, RsslRDMMsg *pRDMMsg, RsslReactorChannel *pReactorChannel);
void copyMutRsslMsg(MutMsg *pMutMsg, RsslMsg *pRsslMsg, RsslReactorChannel *pReactorChannel);

RsslReactorCallbackRet channelEventCallback(RsslReactor *pReactor, RsslReactorChannel *pReactorChannel, RsslReactorChannelEvent *pEvent);
RsslReactorCallbackRet defaultMsgCallback(RsslReactor* pReactor, RsslReactorChannel* pReactorChannel, RsslMsgEvent* pInfo);
RsslReactorCallbackRet loginMsgCallback(RsslReactor* pReactor, RsslReactorChannel* pReactorChannel, RsslRDMLoginMsgEvent *pInfo);
RsslReactorCallbackRet authTokenEventCallback(RsslReactor *pReactor, RsslReactorChannel *pReactorChannel, RsslReactorAuthTokenEvent *pAuthTokenEvent);
RsslReactorCallbackRet serviceEndpointEventCallback(RsslReactor *pReactor, RsslReactorServiceEndpointEvent *pServiceEndpointEvent);
RsslReactorCallbackRet serviceEndpointEventCallbackForError(RsslReactor *pReactor, RsslReactorServiceEndpointEvent *pServiceEndpointEvent);
RsslReactorCallbackRet serviceEndpointEventCallbackMultiUserSpec(RsslReactor* pReactor, RsslReactorServiceEndpointEvent* pServiceEndpointEvent);
RsslReactorCallbackRet serviceEndpointEventCallbackForErrorMultiUserSpec(RsslReactor* pReactor, RsslReactorServiceEndpointEvent* pServiceEndpointEvent);

void removeConnection(MyReactor *pMyReactor, RsslReactorChannel *pReactorChannel);
RsslBool waitForConnection(RsslServer *pRsslServer, RsslUInt32 msec);
void sendRDMMsg(RsslReactor *pReactor, RsslReactorChannel *pReactorChannel, RsslRDMMsg *pRDMMsg, RsslUInt32 bufferSize);

void clearObjects();
void initReactors(RsslCreateReactorOptions *pOpts, RsslBool sameReactor);
void cleanupReactors(RsslBool sameReactor);

RsslRet dispatchEvent(MyReactor *pMyReactor, RsslUInt32 timeoutMsec);
RsslRet dispatchEvents(MyReactor *pMyReactor, RsslUInt32 timeoutMsec, RsslUInt32 maxMessages);

RsslRet dispatchChannelEvent(MyReactor *pMyReactor, RsslReactorChannel *pChannel, RsslUInt32 timeoutMsec);
RsslRet dispatchChannelEvents(MyReactor *pMyReactor, RsslReactorChannel *pChannel, RsslUInt32 timeoutMsec, RsslUInt32 maxMessages);

// vars {
extern RsslErrorInfo rsslErrorInfo;
extern RsslCreateReactorOptions mOpts;
extern RsslBindOptions bindOpts[2];
extern RsslReactorConnectOptions connectOpts[2];
extern RsslReactorAcceptOptions acceptOpts;

extern RsslReactorOMMConsumerRole ommConsumerRole;
extern RsslReactorOMMProviderRole ommProviderRole;
extern RsslReactorOMMNIProviderRole ommNIProviderRole;

extern RsslEncodeIterator eIter;

extern RsslRDMLoginRequest loginRequest;
extern RsslRDMLoginRefresh loginRefresh;
extern RsslRDMLoginStatus loginSuspectStatus;

extern RsslRDMDirectoryRequest directoryRequest;
extern RsslRDMDirectoryRefresh directoryRefresh;
extern RsslBuffer fieldDictionaryName;
extern RsslBuffer enumDictionaryName;
extern RsslBuffer dictionariesProvidedList[];
extern RsslUInt32 dictionariesProvidedCount;
extern RsslBuffer itemName;
extern RsslRDMService directoryService;

extern RsslDataDictionary dataDictionary;
extern RsslRDMDictionaryRefresh fieldDictionaryRefresh, enumDictionaryRefresh;

extern MyReactor myReactors[2];
extern RsslServer* pServer[2];
extern MyReactor *pConsMon, *pProvMon;
extern RsslReactorChannel *pConsCh[1], *pProvCh[1];
// } vars

} // namespace rsslReactorTests

#endif // RSSL_REACTOR_UNIT_TESTS_H
