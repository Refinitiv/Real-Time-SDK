/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "reactorUnitTests.h"

#include <iostream>

namespace rsslReactorTests {

enum CallbackFailureType {
	CBF_UPDATE,
	CBF_LOGIN_REFRESH,
	CBF_MARKETPRICE_REFRESH,
	CBF_LOGIN_REQUEST,
	CBF_MARKETPRICE_REQUEST,
	CBF_POST
};

static CallbackFailureType g_callbackFailureType = CBF_UPDATE;

static RsslReactorCallbackRet defaultMsgCallbackFailure(RsslReactor* pReactor, RsslReactorChannel* pReactorChannel, RsslMsgEvent* pInfo)
{
	MyReactor *pMyReactor = (MyReactor*)pReactor->userSpecPtr;
	MutMsg *pMutMsg = &pMyReactor->mutMsg;

	EXPECT_TRUE(pReactor);
	EXPECT_TRUE(pReactorChannel);
	EXPECT_TRUE(pInfo->pRsslMsg);
	EXPECT_TRUE(pInfo->pRsslMsgBuffer);
	EXPECT_TRUE(!pInfo->pErrorInfo);

	copyMutRsslMsg(pMutMsg, pInfo->pRsslMsg, pReactorChannel);

	switch(g_callbackFailureType)
	{
    case CBF_UPDATE:
        if (pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_UPDATE)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for update" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
    case CBF_LOGIN_REFRESH:
        if (pInfo->pRsslMsg->msgBase.domainType == RSSL_DMT_LOGIN && 
            pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_REFRESH)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for login refresh" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
    case CBF_MARKETPRICE_REFRESH:
        if (pInfo->pRsslMsg->msgBase.domainType == RSSL_DMT_MARKET_PRICE && 
            pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_REFRESH)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for market price refresh" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
    case CBF_LOGIN_REQUEST:
        if (pInfo->pRsslMsg->msgBase.domainType == RSSL_DMT_LOGIN &&
            pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_REQUEST)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for login request" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
    case CBF_MARKETPRICE_REQUEST:
        if (pInfo->pRsslMsg->msgBase.domainType == RSSL_DMT_MARKET_PRICE &&
            pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_REQUEST)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for market price request" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
    case CBF_POST:
        if (pInfo->pRsslMsg->msgBase.msgClass == RSSL_MC_POST)
        {
            pMutMsg->msgCount++;
            std::cout << "TEST: defaultMsgCallbackFailure: returning RSSL_RC_CRET_FAILURE for post" << std::endl;
            return RSSL_RC_CRET_FAILURE;
        }
        break;
	}

	return RSSL_RC_CRET_SUCCESS;
}

struct CallbackFailureScenarioFlags
{
	bool isProvider;         // false = consumer, true = provider
	bool useDispatchAll;     // false = dispatchChannel, true = dispatchAll
	CallbackFailureType failureType;
	RsslConnectionTypes connectionType;
};

inline std::ostream& operator<<(std::ostream& os, const CallbackFailureScenarioFlags& flags)
{
	os << "Provider=" << (flags.isProvider ? "1" : "0")
	   << " DispatchAll=" << (flags.useDispatchAll ? "1" : "0")
	   << " FailOn=";
	switch(flags.failureType)
	{
    case CBF_UPDATE:              os << "UPDATE"; break;
    case CBF_LOGIN_REFRESH:       os << "LOGIN_REFRESH"; break;
    case CBF_MARKETPRICE_REFRESH: os << "MARKETPRICE_REFRESH"; break;
    case CBF_LOGIN_REQUEST:       os << "LOGIN_REQUEST"; break;
    case CBF_MARKETPRICE_REQUEST: os << "MARKETPRICE_REQUEST"; break;
    case CBF_POST:                os << "POST"; break;
	}
	os << " ConnectionType=" << (flags.connectionType == RSSL_CONN_TYPE_SOCKET ? "SOCKET" : "WEBSOCKET");
	return os;
}

static void reactorUnitTests_CallbackFailureScenario(const CallbackFailureScenarioFlags& flags)
{
	RsslReactorChannel *pProvCh = NULL;
	RsslReactorChannel *pConsCh = NULL;
	RsslRequestMsg requestMsg;
	RsslRefreshMsg refreshMsg;
	RsslUpdateMsg updateMsg;
	RsslMsgBase *msgBase;
	RsslRet ret;
	RsslBool gotFailure = RSSL_FALSE;
	RsslBool gotCallbackFailure = RSSL_FALSE;
	int index = (flags.connectionType == RSSL_CONN_TYPE_WEBSOCKET) ? 1 : 0;

	auto dispatchByMode = [&](MyReactor *pMon, RsslReactorChannel *pCh, RsslUInt32 timeout) -> RsslRet
	{
		return flags.useDispatchAll ? dispatchEvent(pMon, timeout) : dispatchChannelEvent(pMon, pCh, timeout);
	};

	auto submitRsslMsg = [&](MyReactor *pMon, RsslReactorChannel *pCh, RsslMsg *pMsg, RsslUInt32 bufferSize)
	{
		RsslBuffer *pMsgBuf;
		RsslEncodeIterator msgEncodeIter;
		RsslReactorSubmitOptions submitOpts;

		rsslClearReactorSubmitOptions(&submitOpts);
		pMsgBuf = rsslReactorGetBuffer(pCh, bufferSize, RSSL_FALSE, &rsslErrorInfo);
		ASSERT_TRUE(pMsgBuf != NULL);

		rsslClearEncodeIterator(&msgEncodeIter);
		rsslSetEncodeIteratorRWFVersion(&msgEncodeIter, pCh->majorVersion, pCh->minorVersion);
		ASSERT_TRUE(rsslSetEncodeIteratorBuffer(&msgEncodeIter, pMsgBuf) == RSSL_RET_SUCCESS);
		ASSERT_TRUE(rsslEncodeMsg(&msgEncodeIter, pMsg) == RSSL_RET_SUCCESS);
		pMsgBuf->length = rsslGetEncodedBufferLength(&msgEncodeIter);
		ASSERT_TRUE(rsslReactorSubmit(pMon->pReactor, pCh, pMsgBuf, &submitOpts, &rsslErrorInfo) == RSSL_RET_SUCCESS);
	};

	auto dispatchUntil = [&](MyReactor *pMon, MutMsgType expected) -> RsslBool
	{
		RsslUInt32 timeout = 1000;
		while (pMon->mutMsg.mutMsgType != expected && timeout > 0)
		{
			dispatchEvent(pMon, 100);
			timeout -= 100;
		}
		return pMon->mutMsg.mutMsgType == expected;
	};

	/* Detect failure on pMon starting from current msgCount, dispatching up to 20 times */
	auto detectFailure = [&](MyReactor *pMon, RsslReactorChannel *pCh)
	{
		int initialCount = pMon->mutMsg.msgCount;
		for (int j = 0; j <= 20 && (!gotFailure || !gotCallbackFailure); ++j)
		{
			RsslRet r = (j == 0) ? dispatchByMode(pMon, pCh, 1000) : dispatchByMode(pMon, pCh, 200);
			if (!gotCallbackFailure && pMon->mutMsg.msgCount > initialCount)
				gotCallbackFailure = RSSL_TRUE;
			if (r < RSSL_RET_SUCCESS)
				gotFailure = RSSL_TRUE;
		}
	};

	connectOpts[index].reconnectAttemptLimit = 0;

	// Connect and accept
	ASSERT_TRUE(rsslReactorConnect(pConsMon->pReactor, &connectOpts[index], (RsslReactorChannelRole*)&ommConsumerRole, &rsslErrorInfo) == RSSL_RET_SUCCESS);
	ASSERT_TRUE(waitForConnection(pServer[index], 1000));
	ASSERT_TRUE(rsslReactorAccept(pProvMon->pReactor, pServer[index], &acceptOpts, (RsslReactorChannelRole*)&ommProviderRole, &rsslErrorInfo) == RSSL_RET_SUCCESS);

	// Provider: CHANNEL_UP + CHANNEL_READY
	ASSERT_TRUE(dispatchUntil(pProvMon, MUT_MSG_CONN));
	ASSERT_TRUE(pProvMon->mutMsg.channelEvent.channelEventType == RSSL_RC_CET_CHANNEL_UP);
	pProvCh = pProvMon->mutMsg.pReactorChannel;
	pProvMon->mutMsg.mutMsgType = MUT_MSG_NONE;
	ASSERT_TRUE(dispatchUntil(pProvMon, MUT_MSG_CONN));
	ASSERT_TRUE(pProvMon->mutMsg.channelEvent.channelEventType == RSSL_RC_CET_CHANNEL_READY);

	// Consumer: CHANNEL_UP
	pConsMon->mutMsg.mutMsgType = MUT_MSG_NONE;
	ASSERT_TRUE(dispatchUntil(pConsMon, MUT_MSG_CONN));
	ASSERT_TRUE(pConsMon->mutMsg.channelEvent.channelEventType == RSSL_RC_CET_CHANNEL_UP);
	pConsCh = pConsMon->mutMsg.pReactorChannel;

	// Flush consumer login request
	ASSERT_TRUE(dispatchByMode(pConsMon, pConsCh, 100) >= RSSL_RET_SUCCESS);

	if (flags.failureType == CBF_LOGIN_REQUEST /* provider fails when it receives the login request */)
	{
		detectFailure(pProvMon, pProvCh);
		ASSERT_TRUE(gotCallbackFailure);
		ASSERT_TRUE(gotFailure);
		return;
	}

	// Provider receives login request
	ASSERT_TRUE(dispatchEvent(pProvMon, 1000) >= RSSL_RET_SUCCESS);
	ASSERT_TRUE(pProvMon->mutMsg.mutMsgType == MUT_MSG_RSSL);
	ASSERT_TRUE(pProvMon->mutMsg.pRsslMsg->msgBase.domainType == RSSL_DMT_LOGIN);

	// Provider sends login refresh
	sendRDMMsg(pProvMon->pReactor, pProvCh, (RsslRDMMsg*)&loginRefresh, 400);
	ASSERT_TRUE(dispatchEvent(pProvMon, 100) >= RSSL_RET_SUCCESS);

	if (flags.failureType == CBF_LOGIN_REFRESH /* consumer fails when it receives the login refresh */)
	{
		detectFailure(pConsMon, pConsCh);
		ASSERT_TRUE(gotCallbackFailure);
		ASSERT_TRUE(gotFailure);
		return;
	}

	// Normal login: consumer receives refresh and continues
	ret = dispatchByMode(pConsMon, pConsCh, 1000);
	ASSERT_TRUE(ret >= RSSL_RET_SUCCESS);

	// Item request: Consumer sends request, Provider receives and sends refresh
	rsslClearRequestMsg(&requestMsg);
	msgBase = &requestMsg.msgBase;
	requestMsg.flags = RSSL_RQMF_STREAMING | RSSL_RQMF_HAS_QOS | RSSL_RQMF_HAS_PRIORITY;
	msgBase->msgKey.flags = RSSL_MKF_HAS_SERVICE_ID | RSSL_MKF_HAS_NAME | RSSL_MKF_HAS_NAME_TYPE;
	msgBase->msgKey.serviceId = 1;
	msgBase->msgKey.name = itemName;
	msgBase->msgKey.nameType = RDM_INSTRUMENT_NAME_TYPE_RIC;
	msgBase->domainType = RSSL_DMT_MARKET_PRICE;
	msgBase->containerType = RSSL_DT_NO_DATA;
	msgBase->streamId = 5;
	requestMsg.priorityClass = 1;
	requestMsg.priorityCount = 1;
	requestMsg.qos.dynamic = RSSL_FALSE;
	requestMsg.qos.rate = RSSL_QOS_RATE_TICK_BY_TICK;
	requestMsg.qos.timeliness = RSSL_QOS_TIME_REALTIME;
	submitRsslMsg(pConsMon, pConsCh, (RsslMsg*)&requestMsg, 500);
	ASSERT_TRUE(dispatchByMode(pConsMon, pConsCh, 100) >= RSSL_RET_SUCCESS);

	if (flags.failureType == CBF_MARKETPRICE_REQUEST /* provider fails when it receives the item request */)
	{
		detectFailure(pProvMon, pProvCh);
		ASSERT_TRUE(gotCallbackFailure);
		ASSERT_TRUE(gotFailure);
		return;
	}

	ASSERT_TRUE(dispatchEvent(pProvMon, 1000) >= RSSL_RET_SUCCESS);
	ASSERT_TRUE(pProvMon->mutMsg.mutMsgType == MUT_MSG_RSSL);
	ASSERT_TRUE(pProvMon->mutMsg.pRsslMsg->msgBase.domainType == RSSL_DMT_MARKET_PRICE);
	ASSERT_TRUE(pProvMon->mutMsg.pRsslMsg->msgBase.msgClass == RSSL_MC_REQUEST);

	rsslClearRefreshMsg(&refreshMsg);
	msgBase = &refreshMsg.msgBase;
	refreshMsg.flags = RSSL_RFMF_HAS_MSG_KEY | RSSL_RFMF_REFRESH_COMPLETE | RSSL_RFMF_HAS_QOS;
	refreshMsg.state.streamState = RSSL_STREAM_OPEN;
	refreshMsg.state.dataState = RSSL_DATA_OK;
	refreshMsg.state.code = RSSL_SC_NONE;
	msgBase->msgKey.flags = RSSL_MKF_HAS_SERVICE_ID | RSSL_MKF_HAS_NAME | RSSL_MKF_HAS_NAME_TYPE;
	msgBase->msgKey.serviceId = 1;
	msgBase->msgKey.name = itemName;
	msgBase->msgKey.nameType = RDM_INSTRUMENT_NAME_TYPE_RIC;
	refreshMsg.qos.dynamic = RSSL_FALSE;
	refreshMsg.qos.rate = RSSL_QOS_RATE_TICK_BY_TICK;
	refreshMsg.qos.timeliness = RSSL_QOS_TIME_REALTIME;
	msgBase->domainType = RSSL_DMT_MARKET_PRICE;
	msgBase->containerType = RSSL_DT_NO_DATA;
	msgBase->streamId = 5;
	submitRsslMsg(pProvMon, pProvCh, (RsslMsg*)&refreshMsg, 500);
	ASSERT_TRUE(dispatchEvent(pProvMon, 100) >= RSSL_RET_SUCCESS);

	if (flags.failureType == CBF_MARKETPRICE_REFRESH /* consumer fails when it receives the item refresh */)
	{
		detectFailure(pConsMon, pConsCh);
		ASSERT_TRUE(gotCallbackFailure);
		ASSERT_TRUE(gotFailure);
		return;
	}

	// failureType == 0/5 (UPDATE/POST): consumer receives refresh normally
	ret = dispatchByMode(pConsMon, pConsCh, 1000);
	ASSERT_TRUE(ret >= RSSL_RET_SUCCESS);

	if (flags.failureType == CBF_POST /* provider fails when it receives a post from consumer */)
	{
		RsslPostMsg postMsg;
		rsslClearPostMsg(&postMsg);
		postMsg.msgBase.msgKey.flags = RSSL_MKF_HAS_SERVICE_ID | RSSL_MKF_HAS_NAME | RSSL_MKF_HAS_NAME_TYPE;
		postMsg.msgBase.msgKey.serviceId = 1;
		postMsg.msgBase.msgKey.name = itemName;
		postMsg.msgBase.msgKey.nameType = RDM_INSTRUMENT_NAME_TYPE_RIC;
		postMsg.msgBase.domainType = RSSL_DMT_MARKET_PRICE;
		postMsg.msgBase.containerType = RSSL_DT_NO_DATA;
		postMsg.msgBase.streamId = 5;
		postMsg.postUserInfo.postUserId = 1;
		postMsg.postUserInfo.postUserAddr = 1;
		submitRsslMsg(pConsMon, pConsCh, (RsslMsg*)&postMsg, 500);
		ASSERT_TRUE(dispatchByMode(pConsMon, pConsCh, 100) >= RSSL_RET_SUCCESS);
		detectFailure(pProvMon, pProvCh);
		ASSERT_TRUE(gotCallbackFailure);
		ASSERT_TRUE(gotFailure);
		return;
	}

	MyReactor *pSubmitMon = flags.isProvider ? pConsMon : pProvMon;
	RsslReactorChannel *pSubmitCh = flags.isProvider ? pConsCh : pProvCh;
	MyReactor *pFailureMon = flags.isProvider ? pProvMon : pConsMon;
	RsslReactorChannel *pFailureCh = flags.isProvider ? pProvCh : pConsCh;

	rsslClearUpdateMsg(&updateMsg);
	msgBase = &updateMsg.msgBase;
	updateMsg.flags = RSSL_UPMF_HAS_MSG_KEY;
	msgBase->msgKey.flags = RSSL_MKF_HAS_SERVICE_ID | RSSL_MKF_HAS_NAME | RSSL_MKF_HAS_NAME_TYPE;
	msgBase->msgKey.serviceId = 1;
	msgBase->msgKey.name = itemName;
	msgBase->msgKey.nameType = RDM_INSTRUMENT_NAME_TYPE_RIC;
	msgBase->domainType = RSSL_DMT_MARKET_PRICE;
	msgBase->containerType = RSSL_DT_NO_DATA;
	msgBase->streamId = 5;
	submitRsslMsg(pSubmitMon, pSubmitCh, (RsslMsg*)&updateMsg, 500);

	pSubmitMon->mutMsg.mutMsgType = MUT_MSG_NONE;
	ASSERT_TRUE(dispatchByMode(pSubmitMon, pSubmitCh, 100) >= RSSL_RET_SUCCESS);

	detectFailure(pFailureMon, pFailureCh);
	ASSERT_TRUE(gotCallbackFailure);
	ASSERT_TRUE(gotFailure);
}

/* Test class for refactored callback failure tests with multiple scenarios */
struct ReactorCallbackFailureTest : public ::testing::TestWithParam<CallbackFailureScenarioFlags>
{
	static void SetUpTestSuite()
	{
		/* Initialize RSSL transport */
		RsslError rsslError;
		rsslInitialize(RSSL_LOCK_GLOBAL_AND_CHANNEL, &rsslError);

		/* Bind socket server on port 14009 */
		RsslBindOptions bindOpts;
		rsslClearBindOpts(&bindOpts);
		bindOpts.serviceName = const_cast<char*>("14009");
		pServer[0] = rsslBind(&bindOpts, &rsslError);
		ASSERT_TRUE(pServer[0] != NULL) << "Failed to bind socket server: " << rsslError.text;

		/* Bind WebSocket server on port 15000 */
		rsslClearBindOpts(&bindOpts);
		bindOpts.serviceName = const_cast<char*>("15000");
		bindOpts.wsOpts.protocols = const_cast<char*>("rssl.json.v2");
		pServer[1] = rsslBind(&bindOpts, &rsslError);
		ASSERT_TRUE(pServer[1] != NULL) << "Failed to bind websocket server: " << rsslError.text;
	}

	static void TearDownTestSuite()
	{
		/* Close servers */
		RsslError rsslError;
		if (pServer[0])
		{
			rsslCloseServer(pServer[0], &rsslError);
			pServer[0] = NULL;
		}
		if (pServer[1])
		{
			rsslCloseServer(pServer[1], &rsslError);
			pServer[1] = NULL;
		}
		/* Uninitialize RSSL */
		rsslUninitialize();
	}

	void SetUp() override
	{
		/* Reuse the global setup from test suite - pServer and reactors are already initialized */
		clearObjects();
		rsslClearCreateReactorOptions(&mOpts);
		initReactors(&mOpts, RSSL_FALSE);
	}

	void TearDown() override
	{
		cleanupReactors(RSSL_FALSE);
	}
};

TEST_P(ReactorCallbackFailureTest, WithDispatchModes)
{
	const CallbackFailureScenarioFlags flags = GetParam();

	std::cout << "RUN: flags: " << flags << std::endl;

	clearObjects();
	ommConsumerRole.pLoginRequest = &loginRequest;
	/* For LOGIN_REFRESH, skip loginMsgCallback so defaultMsgCallback receives the login refresh */
	if (flags.failureType != CBF_LOGIN_REFRESH)
		ommConsumerRole.loginMsgCallback = loginMsgCallback;

	g_callbackFailureType = flags.failureType;

	if (flags.isProvider)
		ommProviderRole.base.defaultMsgCallback = defaultMsgCallbackFailure;
	else
		ommConsumerRole.base.defaultMsgCallback = defaultMsgCallbackFailure;

	reactorUnitTests_CallbackFailureScenario(flags);

	/* Leave suite in a clean reactor state after fatal callback behavior. */
	cleanupReactors(RSSL_FALSE);
	rsslClearCreateReactorOptions(&mOpts);
	initReactors(&mOpts, RSSL_FALSE);
}

INSTANTIATE_TEST_SUITE_P(
	CallbackFailureScenarios,
	ReactorCallbackFailureTest,
	::testing::Values(
		/* UPDATE: consumer and provider both valid */
		/* Consumer, DispatchChannel, UPDATE, SOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_UPDATE, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchChannel, UPDATE, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_UPDATE, RSSL_CONN_TYPE_WEBSOCKET },
		/* Consumer, DispatchAll, UPDATE, SOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_UPDATE, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchAll, UPDATE, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_UPDATE, RSSL_CONN_TYPE_WEBSOCKET },
		/* Provider, DispatchChannel, UPDATE, SOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_UPDATE, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchChannel, UPDATE, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_UPDATE, RSSL_CONN_TYPE_WEBSOCKET },
		/* Provider, DispatchAll, UPDATE, SOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_UPDATE, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchAll, UPDATE, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_UPDATE, RSSL_CONN_TYPE_WEBSOCKET },
		/* LOGIN_REFRESH: consumer only (provider never receives a login refresh) */
		/* Consumer, DispatchChannel, LOGIN_REFRESH, SOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_LOGIN_REFRESH, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchChannel, LOGIN_REFRESH, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_LOGIN_REFRESH, RSSL_CONN_TYPE_WEBSOCKET },
		/* Consumer, DispatchAll, LOGIN_REFRESH, SOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_LOGIN_REFRESH, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchAll, LOGIN_REFRESH, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_LOGIN_REFRESH, RSSL_CONN_TYPE_WEBSOCKET },
		/* MARKETPRICE_REFRESH: consumer only (provider never receives a market price refresh) */
		/* Consumer, DispatchChannel, MARKETPRICE_REFRESH, SOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_MARKETPRICE_REFRESH, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchChannel, MARKETPRICE_REFRESH, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, false, CBF_MARKETPRICE_REFRESH, RSSL_CONN_TYPE_WEBSOCKET },
		/* Consumer, DispatchAll, MARKETPRICE_REFRESH, SOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_MARKETPRICE_REFRESH, RSSL_CONN_TYPE_SOCKET },
		/* Consumer, DispatchAll, MARKETPRICE_REFRESH, WEBSOCKET */
		CallbackFailureScenarioFlags{ false, true,  CBF_MARKETPRICE_REFRESH, RSSL_CONN_TYPE_WEBSOCKET },
		/* LOGIN_REQUEST: provider only (consumer never receives a login request) */
		/* Provider, DispatchChannel, LOGIN_REQUEST, SOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_LOGIN_REQUEST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchChannel, LOGIN_REQUEST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_LOGIN_REQUEST, RSSL_CONN_TYPE_WEBSOCKET },
		/* Provider, DispatchAll, LOGIN_REQUEST, SOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_LOGIN_REQUEST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchAll, LOGIN_REQUEST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_LOGIN_REQUEST, RSSL_CONN_TYPE_WEBSOCKET },
		/* MARKETPRICE_REQUEST: provider only (consumer never receives a market price request) */
		/* Provider, DispatchChannel, MARKETPRICE_REQUEST, SOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_MARKETPRICE_REQUEST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchChannel, MARKETPRICE_REQUEST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_MARKETPRICE_REQUEST, RSSL_CONN_TYPE_WEBSOCKET },
		/* Provider, DispatchAll, MARKETPRICE_REQUEST, SOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_MARKETPRICE_REQUEST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchAll, MARKETPRICE_REQUEST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_MARKETPRICE_REQUEST, RSSL_CONN_TYPE_WEBSOCKET },
		/* POST: provider only (provider receives post from consumer) */
		/* Provider, DispatchChannel, POST, SOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_POST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchChannel, POST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  false, CBF_POST, RSSL_CONN_TYPE_WEBSOCKET },
		/* Provider, DispatchAll, POST, SOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_POST, RSSL_CONN_TYPE_SOCKET },
		/* Provider, DispatchAll, POST, WEBSOCKET */
		CallbackFailureScenarioFlags{ true,  true,  CBF_POST, RSSL_CONN_TYPE_WEBSOCKET }
	));
} // namespace rsslReactorTests