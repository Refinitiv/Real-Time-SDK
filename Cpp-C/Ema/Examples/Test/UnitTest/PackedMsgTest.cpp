/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2024-2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "TestUtilities.h"
#include "Thread.h"
#include <thread>

#include "Ema.h"

using namespace refinitiv::ema::access;
using namespace refinitiv::ema::rdm;
using namespace std;

static UInt64 clientHandle = 0;
static UInt64 itemHandle = 0;
static const Int32 packedMsgNum = 10;

static void sleep(int millisecs)
{
#if defined WIN32
	::Sleep((DWORD)(millisecs));
#else
	struct timespec sleeptime;
	sleeptime.tv_sec = millisecs / 1000;
	sleeptime.tv_nsec = (millisecs % 1000) * 1000000;
	nanosleep(&sleeptime, 0);
#endif
}

class EmaMsgPackingTest : public ::testing::Test {
public:
	static DataDictionary* dataDictionary;
	static const char* emaConfigTest;

	void SetUp()
	{
		dataDictionary = new DataDictionary();
		try
		{
			if (!dataDictionary->isFieldDictionaryLoaded())
				dataDictionary->loadFieldDictionary("RDMFieldDictionaryTest");
			if (!dataDictionary->isEnumTypeDefLoaded())
				dataDictionary->loadEnumTypeDictionary("enumtypeTest.def");
		}
		catch (const OmmException& excp)
		{
			std::cout << "Caught unexpected exception!!!" << std::endl << excp << std::endl;
			EXPECT_TRUE(false) << "Unexpected exception in EmaMsgPackingTest load dictionary";
		}
	}

	void TearDown()
	{
		if (dataDictionary)
			delete dataDictionary;
		dataDictionary = nullptr;
	}

	// Connects a WebSocket channel using the given queryParams string.
	// expectSuccess true: the query is accepted and the connection goes active.
	// expectSuccess false: the server rejects the handshake, so the login times out and the constructor throws.
	void runWebSocketQueryParamsTest(const char* queryParams, bool expectSuccess);
};

DataDictionary* EmaMsgPackingTest::dataDictionary;
const char* EmaMsgPackingTest::emaConfigTest = "./EmaConfigTest.xml";

class OmmProviderTestClient : public refinitiv::ema::access::OmmProviderClient
{
public:

	void processLoginRequest(const ReqMsg& reqMsg, const OmmProviderEvent& event)
	{
		event.getProvider().submit(RefreshMsg().domainType(MMT_LOGIN).name(reqMsg.getName()).nameType(USER_NAME).complete().
			attrib(ElementList().complete()).solicited(true).state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Login accepted"),
			event.getHandle());

		clientHandle = event.getClientHandle();
	}

	void processMarketPriceRequest(const ReqMsg& reqMsg, const OmmProviderEvent& event)
	{
		if (itemHandle != 0)
		{
			processInvalidItemRequest(reqMsg, event);
			return;
		}

		event.getProvider().submit(RefreshMsg().name(reqMsg.getName()).serviceName(reqMsg.getServiceName()).solicited(true).
			state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed").
			payload(FieldList().
				addReal(22, 3990, OmmReal::ExponentNeg2Enum).
				addReal(25, 3994, OmmReal::ExponentNeg2Enum).
				addReal(30, 9, OmmReal::Exponent0Enum).
				addReal(31, 19, OmmReal::Exponent0Enum).
				complete()).
			complete(), event.getHandle());

		itemHandle = event.getHandle();
	}

	void processInvalidItemRequest(const ReqMsg& reqMsg, const OmmProviderEvent& event)
	{
		event.getProvider().submit(StatusMsg().name(reqMsg.getName()).serviceName(reqMsg.getServiceName()).
			domainType(reqMsg.getDomainType()).
			state(OmmState::ClosedEnum, OmmState::SuspectEnum, OmmState::NotFoundEnum, "Item not found"),
			event.getHandle());
	}

	void onReqMsg(const ReqMsg& reqMsg, const OmmProviderEvent& event)
	{
		try
		{
			switch (reqMsg.getDomainType())
			{
			case MMT_LOGIN:
				processLoginRequest(reqMsg, event);
				break;
			case MMT_MARKET_PRICE:
				processMarketPriceRequest(reqMsg, event);
				break;
			default:
				processInvalidItemRequest(reqMsg, event);
				break;
			}
		}
		catch (const std::exception& e)
		{
			EXPECT_TRUE(false) << "Exception caught in onReqMsg: " << e.what();
		}
	}
};

class OmmConsumerTestClient : public refinitiv::ema::access::OmmConsumerClient
{
public:

	OmmConsumerTestClient():_updateMsgCount(0)
	{
		memset(_exponent0Enum, 0, packedMsgNum);
	}

	void onUpdateMsg(const UpdateMsg& updateMsg, const OmmConsumerEvent&)
	{
		try
		{
			if (_updateMsgCount > packedMsgNum)
			{
				EXPECT_TRUE(false) << "Received more UpdateMsg than expected. Received: " << _updateMsgCount;
			}

			const FieldList &fList = updateMsg.getPayload().getFieldList();
			while (fList.forth())
			{
				_exponent0Enum[_updateMsgCount] = atoi(fList.getEntry().getReal().toString().c_str());
			}
			_updateMsgCount++;
		}
		catch (const std::exception& e)
		{
			EXPECT_TRUE(false) << "Exception caught in onUpdateMsg: " << e.what();
		}
	}

	Int32 _updateMsgCount;
	Int32 _exponent0Enum[packedMsgNum];
};

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_Encoding_Decoding)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14003"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig()
							 .dataDictionary(*dataDictionary)
							 .operationModel(OmmConsumerConfig::UserDispatchEnum)
							 .host("localhost:14003")
							 .username("user"));

		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			std::this_thread::yield();
			count++;
		}

		FieldList fieldList;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		// Pack Refresh Message first
		fieldList.addReal(22, 3990, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(25, 3994, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(30, 9, OmmReal::Exponent0Enum);
		fieldList.addReal(31, 19, OmmReal::Exponent0Enum);
		fieldList.complete();

		packedMsg.addMsg(RefreshMsg().serviceName("DIRECT_FEED").name("IBM.N").solicited(true).
			state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed").
			payload(fieldList).
			complete(), itemHandle);

		for (Int32 i = 0; i < packedMsgNum; i++)
		{
			msg.clear();
			fieldList.clear();
			fieldList.addReal(30, 10 + i, OmmReal::Exponent0Enum);
			exponent0Enum[i] = 10 + i;
			fieldList.complete();

			msg.serviceName("DIRECT_FEED").name("IBM.N");
			msg.payload(fieldList);

			(void)packedMsg.addMsg(msg, itemHandle);
		}

		EXPECT_TRUE(packedMsg.maxSize() > packedMsg.remainingSize());
		EXPECT_TRUE(packedMsg.packedMsgCount() == packedMsgNum + 1); // 1 RefreshMsg + 10 UpdateMsg

		provider.submit(packedMsg);
		sleep(100);
		packedMsg.clear();
		consumer.dispatch(1000);
		

		EXPECT_EQ(packedMsg.maxSize(), 6000);
		EXPECT_EQ(packedMsg.remainingSize(), 0);
		EXPECT_EQ(packedMsg.packedMsgCount(), 0);

		EXPECT_EQ(packedMsgNum, consumerCallback._updateMsgCount);

		for (Int32 i = 0; i < packedMsgNum; i++)
		{
			EXPECT_EQ(exponent0Enum[i], consumerCallback._exponent0Enum[i])
				<< "Failed: "<< exponent0Enum[i] << " != " << consumerCallback._exponent0Enum[i];
		}
	}
	catch (const OmmException& excp)
	{
		EXPECT_TRUE(false) << "PackedMsg Encoding & Decoding -- exception NOT expected : " << excp;
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_Encoding_Decoding_JSON)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig(emaConfigTest).consumerName("Consumer_Websocket").dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;


		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList fieldList;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		// Pack Refresh Message first
		fieldList.addReal(22, 3990, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(25, 3994, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(30, 9, OmmReal::Exponent0Enum);
		fieldList.addReal(31, 19, OmmReal::Exponent0Enum);
		fieldList.complete();

		packedMsg.addMsg(RefreshMsg().serviceName("DIRECT_FEED").name("IBM.N").solicited(true).
			state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed").
			payload(fieldList).
			complete(), itemHandle);

		for (Int32 i = 0; i < packedMsgNum; i++)
		{
			msg.clear();
			fieldList.clear();
			fieldList.addReal(30, 10 + i, OmmReal::Exponent0Enum);
			exponent0Enum[i] = 10 + i;
			fieldList.complete();

			msg.serviceName("DIRECT_FEED").name("IBM.N");
			msg.payload(fieldList);

			(void)packedMsg.addMsg(msg, itemHandle);
		}

		EXPECT_TRUE(packedMsg.maxSize() > packedMsg.remainingSize());
		EXPECT_TRUE(packedMsg.packedMsgCount() == packedMsgNum + 1); // 1 RefreshMsg + 10 UpdateMsg

		provider.submit(packedMsg);
		packedMsg.clear();
		sleep(1000);
		consumer.dispatch(1000);
		sleep(1000);

		EXPECT_TRUE(packedMsg.maxSize() == 6000);
		EXPECT_TRUE(packedMsg.remainingSize() == 0);
		EXPECT_TRUE(packedMsg.packedMsgCount() == 0);

		EXPECT_TRUE(packedMsgNum == consumerCallback._updateMsgCount);

		for (Int32 i = 0; i < packedMsgNum; i++)
		{
			EXPECT_TRUE(exponent0Enum[i] == consumerCallback._exponent0Enum[i])
				<< "Failed: " << exponent0Enum[i] << " != " << consumerCallback._exponent0Enum[i];
		}
	}
	catch (const OmmException& excp)
	{
		EXPECT_TRUE(false) << "PackedMsg Encoding & Decoding -- exception NOT expected : " << excp;
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_BufferOverflow)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14004").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList flist;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle, 10);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		for (Int32 i = 0; i < packedMsgNum; i++)
		{
			msg.clear();
			flist.clear();
			flist.addReal(30, 10 + i, OmmReal::Exponent0Enum);
			exponent0Enum[i] = 10 + i;
			flist.complete();

			msg.serviceName("DIRECT_FEED").name("IBM.N");
			msg.payload(flist);

			(void)packedMsg.addMsg(msg, itemHandle);
		}

		EXPECT_TRUE(false) << "PackedMsg buffer overflow -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Failed rsslEncodeBuffer(). Buffer too small.");
		EXPECT_TRUE(strPos != EmaString::npos) << "PackedMsg buffer overflow get wrong exception: "<< excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_BufferOverflow_JSONMsgEncode)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig(emaConfigTest).consumerName("Consumer_Websocket").dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) GTEST_FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList flist;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		// This pack buffer length is long enough to encode the 9 converted JSON messages
		// but not long enough for the 10th RWF message to be added for the Reactor pack
		packedMsg.initBuffer(clientHandle, 1020);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		try {
			for (Int32 i = 0; i < packedMsgNum; i++)
			{
				msg.clear();
				flist.clear();
				flist.addReal(30, 10 + i, OmmReal::Exponent0Enum);
				exponent0Enum[i] = 10 + i;
				flist.complete();

				msg.serviceName("DIRECT_FEED").name("IBM.N");
				msg.payload(flist);

				(void)packedMsg.addMsg(msg, itemHandle);
			}

			GTEST_FAIL() << "PackedMsg JSON buffer overflow -- exception expected";
		}
		catch (const OmmInvalidUsageException& excp)
		{
			EXPECT_EQ(excp.getErrorCode(), OmmInvalidUsageException::BufferTooSmallEnum) << "JSON PackedMsg buffer overflow test get wrong exception error code";

			Int32 strPos = excp.getText().find("Failed rsslEncodeBuffer(). Buffer too small.");
			if (strPos == EmaString::npos)
				GTEST_FAIL() << "PackedMsg JSON buffer overflow get wrong exception text: " << excp.getText();
		}

		EXPECT_LT(packedMsg.remainingSize(), packedMsg.maxSize());
		EXPECT_EQ(packedMsg.packedMsgCount(), packedMsgNum - 1);

		provider.submit(packedMsg);
		packedMsg.clear();
		sleep(100);
		consumer.dispatch(1000);

		EXPECT_EQ(packedMsgNum - 1, consumerCallback._updateMsgCount);
	}
	catch (const OmmException& excp)
	{
		GTEST_FAIL() << "PackedMsg JSON buffer overflow test get wrong exception: " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_BufferOverflow_JSONConversion)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig(emaConfigTest).consumerName("Consumer_Websocket").dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) GTEST_FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList flist;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		// This pack buffer length is long enough to encode the 10th JSON update messages plus the RWF message for the reactor to convert,
		// but not long enough for the converted JSON message
		packedMsg.initBuffer(clientHandle, 1030);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		try {
			for (Int32 i = 0; i < packedMsgNum; i++)
			{
				msg.clear();
				flist.clear();
				flist.addReal(30, 10 + i, OmmReal::Exponent0Enum);
				exponent0Enum[i] = 10 + i;
				flist.complete();

				msg.serviceName("DIRECT_FEED").name("IBM.N");
				msg.payload(flist);

				(void)packedMsg.addMsg(msg, itemHandle);
			}

			GTEST_FAIL() << "PackedMsg JSON buffer overflow -- exception expected";
		}
		catch (const OmmInvalidUsageException& excp)
		{
			EXPECT_EQ(excp.getErrorCode(), OmmInvalidUsageException::BufferTooSmallEnum) << "JSON PackedMsg buffer overflow test get wrong exception error code";

			Int32 strPos = excp.getText().find("Failed to pack buffer during addMsg(). Buffer too small.");
			if (strPos == EmaString::npos)
				GTEST_FAIL() << "PackedMsg JSON buffer overflow get wrong exception text: " << excp.getText();
		}

		EXPECT_LT(packedMsg.remainingSize(), packedMsg.maxSize());
		EXPECT_EQ(packedMsg.packedMsgCount(), packedMsgNum - 1);

		provider.submit(packedMsg);
		packedMsg.clear();
		sleep(100);
		consumer.dispatch(1000);
		

		EXPECT_EQ(packedMsgNum - 1, consumerCallback._updateMsgCount);
	}
	catch (const OmmException& excp)
	{
		GTEST_FAIL() << "PackedMsg JSON buffer overflow test get wrong exception: "<< excp.getText();
	}
}
TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_ChannelNotActive)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14004").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		PackedMsg packedMsg(provider);

		provider.submit(packedMsg);
		sleep(100);
		packedMsg.clear();
		consumer.dispatch(1000);


		EXPECT_TRUE(false) << "PackedMsg channel not set -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Attempt to submit PackedMsg with non set channel");
		EXPECT_TRUE(strPos != EmaString::npos) << "Attempt to submit PackedMsg with non set channel != " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_BufferNotSet)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14004").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;

		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		UpdateMsg msg;
		PackedMsg packedMsg(provider);

		(void)packedMsg.addMsg(msg, itemHandle);
		provider.submit(packedMsg);
		sleep(100);
		packedMsg.clear();
		consumer.dispatch(1000);
		


		EXPECT_TRUE(false) << "initBuffer() was not called -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("addMsg() fails because initBuffer() was not called.");
		EXPECT_TRUE(strPos != EmaString::npos) << "addMsg() fails because initBuffer() was not called. != " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WrongClientHandle)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14003"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14003").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;


		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle+1);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		EXPECT_TRUE(false) << "PackedMsg wrong client handle -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Client handle is not valid");
		EXPECT_TRUE(strPos != EmaString::npos) << "Client handle is not valid. != " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WrongItemHandle)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14003"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14003").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;


		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList flist;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle);

		flist.clear();
		flist.addReal(30, 10, OmmReal::Exponent0Enum);
		flist.complete();

		msg.serviceName("DIRECT_FEED").name("IBM.N");
		msg.payload(flist);

		(void)packedMsg.addMsg(msg, itemHandle+1);

		EXPECT_TRUE(false) << "PackedMsg wrong item handle -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Incorrect handler incoming message.");
		EXPECT_TRUE(strPos != EmaString::npos) << "Incorrect handler incoming message. != " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WrongServiceName)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14003"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14003").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;


		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList fieldList;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		// Pack Refresh Message first
		fieldList.addReal(22, 3990, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(25, 3994, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(30, 9, OmmReal::Exponent0Enum);
		fieldList.addReal(31, 19, OmmReal::Exponent0Enum);
		fieldList.complete();

		packedMsg.addMsg(RefreshMsg().serviceName("DIRECT_FEED_123").name("IBM.N").solicited(true).
			state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed").
			payload(fieldList).
			complete(), itemHandle);

		EXPECT_TRUE(false) << "PackedMsg wrong service name -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Attempt to add RSSL_MC_REFRESH with service name of DIRECT_FEED_123 that was not included in the SourceDirectory. Dropping this \"RSSL_MC_REFRESH\"");
		EXPECT_TRUE(strPos != EmaString::npos) << "Attempt to add RSSL_MC_REFRESH with service name of DIRECT_FEED_123 that was not included in the SourceDirectory. Dropping this \"RSSL_MC_REFRESH\" != " << excp.getText();
	}
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WrongServiceId)
{
	try
	{
		clientHandle = 0;
		itemHandle = 0;

		OmmProviderTestClient providerCallback;
		OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14003"), providerCallback);

		OmmConsumerTestClient consumerCallback;
		OmmConsumer consumer(OmmConsumerConfig().dataDictionary(*dataDictionary).operationModel(OmmConsumerConfig::UserDispatchEnum).host("localhost:14003").username("user"));
		consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

		Int32 count = 0;


		while (clientHandle == 0 || itemHandle == 0)
		{
			/*Timeout 5 sec*/
			if (count == 10) FAIL() << "UNABLE TO CONNECT TO CLIENT";
			consumer.dispatch(500);
			sleep(500);
			count++;
		}

		FieldList fieldList;
		UpdateMsg msg;
		PackedMsg packedMsg(provider);
		packedMsg.initBuffer(clientHandle);
		Int32 exponent0Enum[packedMsgNum] = { 0 };

		// Pack Refresh Message first
		fieldList.addReal(22, 3990, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(25, 3994, OmmReal::ExponentNeg2Enum);
		fieldList.addReal(30, 9, OmmReal::Exponent0Enum);
		fieldList.addReal(31, 19, OmmReal::Exponent0Enum);
		fieldList.complete();

		packedMsg.addMsg(RefreshMsg().serviceId(12345).name("IBM.N").solicited(true).
			state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed").
			payload(fieldList).
			complete(), itemHandle);

		EXPECT_TRUE(false) << "PackedMsg wrong service id -- exception expected";
	}
	catch (const OmmException& excp)
	{
		Int32 strPos = excp.getText().find("Attempt to add RSSL_MC_REFRESH with service id of 12345 that was not included in the SourceDirectory. Dropping this \"RSSL_MC_REFRESH\"");
		EXPECT_TRUE(strPos != EmaString::npos) << "Attempt to add RSSL_MC_REFRESH with service id of 12345 that was not included in the SourceDirectory. Dropping this \"RSSL_MC_REFRESH\" != " << excp.getText();
	}
}

void EmaMsgPackingTest::runWebSocketQueryParamsTest(const char* queryParams, bool expectSuccess)
{
	clientHandle = 0;
	itemHandle = 0;

	OmmProviderTestClient providerCallback;
	OmmProvider provider(OmmIProviderConfig(emaConfigTest).port("14004"), providerCallback);

	Map configMap;
	ElementList consumerGroup;
	ElementList channelGroup;
	Map innerMap;

	ElementList consumerEntry;
	consumerEntry.addAscii("Channel", "Channel_WS_QueryParams");
	consumerEntry.addUInt("LoginRequestTimeOut", 1000);
	consumerEntry.complete();

	innerMap.addKeyAscii("Consumer_WS_QueryParams", MapEntry::AddEnum, consumerEntry).complete();
	consumerGroup.addMap("ConsumerList", innerMap).complete();
	configMap.addKeyAscii("ConsumerGroup", MapEntry::AddEnum, consumerGroup);
	innerMap.clear();

	innerMap.addKeyAscii("Channel_WS_QueryParams", MapEntry::AddEnum,
		ElementList()
		.addEnum("ChannelType", RSSL_CONN_TYPE_WEBSOCKET)
		.addAscii("Host", "localhost")
		.addAscii("Port", "14004")
		.addAscii("WsQueryParams", queryParams)
		.complete()).complete();
	channelGroup.addMap("ChannelList", innerMap).complete();
	configMap.addKeyAscii("ChannelGroup", MapEntry::AddEnum, channelGroup);
	configMap.complete();

	OmmConsumerTestClient consumerCallback;

	if (expectSuccess)
	{
		Int32 count = 0;

		try
		{
			OmmConsumer consumer(OmmConsumerConfig()
				.config(configMap)
				.consumerName("Consumer_WS_QueryParams")
				.dataDictionary(*dataDictionary)
				.operationModel(OmmConsumerConfig::UserDispatchEnum)
				.username("user"));
			consumer.registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), consumerCallback);

			while (clientHandle == 0 || itemHandle == 0)
			{
				/* Timeout 1 sec */
				if (count == 10) GTEST_FAIL() << "WebSocket handshake with query string timeout";
				consumer.dispatch(100);
				std::this_thread::yield();
				count++;
			}

			EXPECT_NE(clientHandle, 0u) << "Client did not connect with query string";
			EXPECT_NE(itemHandle, 0u) << "Item refresh not received over WebSocket with query string";
		}
		catch (const OmmException& excp)
		{
			GTEST_FAIL() << "WebSocket queryParams connect(count:" << count << ") -- exception NOT expected : " << excp.getText();
		}
	}
	else
	{
		bool threw = false;
		try
		{
			OmmConsumer consumer(OmmConsumerConfig()
				.config(configMap)
				.consumerName("Consumer_WS_QueryParams")
				.dataDictionary(*dataDictionary)
				.operationModel(OmmConsumerConfig::UserDispatchEnum)
				.username("user"));
		}
		catch (const OmmInvalidUsageException& iue)
		{
			threw = true;
			EXPECT_EQ(iue.getErrorCode(), OmmInvalidUsageException::LoginRequestTimeOutEnum)
				<< "Expected login timeout caused by the rejected handshake: " << iue.getText();
		}

		EXPECT_TRUE(threw) << "Malformed query string must prevent the WebSocket login from completing";
		EXPECT_EQ(clientHandle, 0u) << "Server must reject the handshake when the query string is malformed";
		EXPECT_EQ(itemHandle, 0u) << "Consumer must not receive a refresh when the query string is malformed";
	}
}

// Positive: a valid, percent-encoded query string is accepted and the connection reaches an active,
// data-flowing state.
TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParams)
{
	runWebSocketQueryParamsTest("U=550e8400-e29b-41d4-a716-446655440000", true);
}

// Negative counterpart: a query string containing characters disallowed in the "/WebSocket"
// request-target (here '<' and '>') must cause the server to reject the opening handshake, so the
// login never completes and the constructor throws a login timeout.
TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_InvalidQueryParams)
{
	runWebSocketQueryParamsTest("U=<invalid>", false);
}

// A carriage return in the query string would inject an extra line into the client's outgoing
// handshake; it is not a valid request-target character, so the handshake must be rejected.
TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsWithCR)
{
	runWebSocketQueryParamsTest("U=abc\rInjected: header", false);
}

// A line feed in the query string would likewise inject an extra line/header into the client's
// outgoing handshake and must be rejected.
TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsWithLF)
{
	runWebSocketQueryParamsTest("U=abc\nInjected: header", false);
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsPercentEscapes)
{
	runWebSocketQueryParamsTest("A=abc&B=%FF", true);
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsInvalidPercentEscapes1)
{
	runWebSocketQueryParamsTest("U=abc%GG", false);
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsInvalidPercentEscapes2)
{
	runWebSocketQueryParamsTest("A=bc%&B=", false);
}

TEST_F(EmaMsgPackingTest, EmaMsgPackingTest_WebSocket_QueryParamsInvalidPercentEscapes3)
{
	runWebSocketQueryParamsTest("A=bc&B=%", false);
}