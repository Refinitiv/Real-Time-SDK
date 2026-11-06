/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "EmaString.h"
#include "EmaTestClients.h"
#include "Msg.h"
#include "OmmConsumer.h"
#include "OmmException.h"
#include "OmmInvalidUsageException.h"
#include "OmmInvalidUsageExceptionImpl.h"
#include "OmmProvider.h"
#include "OmmProviderErrorClient.h"
#include "OmmProviderImpl.h"
#include "RefreshMsg.h"
#include "ReqMsg.h"
#include "TestUtilities.h"
#include "gtest/gtest.h"
#include "OmmConsumerImpl.h"
#include "EmaAppClient.h"
#include "TimeOut.h"

#include <atomic>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace refinitiv::ema::access;
using namespace refinitiv::ema::rdm;

namespace
{

const char* TestPort = "15000";
const char* EmaConfigTest = "EmaConfigTest.xml";

struct ScenarioFlags
{
	bool providerErrorClient;
	bool providerUserDispatch;

	bool consumerErrorClient;
	bool consumerUserDispatch;
};

inline std::ostream& operator<<(std::ostream& os, const ScenarioFlags& flags)
{
	os << "Provider(ErrorClient=" << (flags.providerErrorClient ? "1" : "0")
		<< " UserDispatch=" << (flags.providerUserDispatch ? "1" : "0") << ")"
	
	   << " Consumer(ErrorClient=" << (flags.consumerErrorClient ? "1" : "0")
	   << " UserDispatch=" << (flags.consumerUserDispatch ? "1" : "0") << ")";
	return os;
}

struct ProviderErrorClient : public OmmProviderErrorClient
{
	std::atomic<bool> gotDispatchError{false};
	std::atomic<bool> gotInvalidUsage{false};

	void onInvalidHandle( UInt64 handle, const EmaString& text ) override
	{
		std::cout << "ProviderErrorClient: onInvalidHandle callback function. Handle: " << handle << ". Error text: "
			<< text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onInvalidHandle callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInaccessibleLogFile( const EmaString& filename, const EmaString& text ) override
	{
		std::cout << "ProviderErrorClient: onInaccessibleLogFile callback function. Filename: " << filename
			<< ". Error text: " << text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onInaccessibleLogFile callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onMemoryExhaustion( const EmaString& text ) override
	{
		std::cout << "ProviderErrorClient: onMemoryExhaustion callback function. Error text: " << text << std::endl;

		gotInvalidUsage.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onMemoryExhaustion callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInvalidUsage( const EmaString& text ) override
	{
		std::cout << "ProviderErrorClient: onInvalidUsage(text) callback function. Error text: " << text << std::endl;

		gotInvalidUsage.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onInvalidUsage(text) callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInvalidUsage( const EmaString& text, Int32 errorCode ) override
	{
		std::cout << "ProviderErrorClient: onInvalidUsage(text,errorCode) callback function. Error text: "
			<< text << ". Error code: " << errorCode << std::endl;

		gotInvalidUsage.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onInvalidUsage(text,errorCode) callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onSystemError( Int64 code, void* ptr, const EmaString& text ) override
	{
		std::cout << "ProviderErrorClient: onSystemError callback function. System code: " << code
			<< ". System ptr: " << ptr << ". Error text: " << text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onSystemError callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onJsonConverter( const EmaString& text, Int32 errorCode, const ProviderSessionInfo& ) override
	{
		std::cout << "ProviderErrorClient: onJsonConverter callback function. Error text: " << text
			<< ". Error code: " << errorCode << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onJsonConverter callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onDispatchError( const EmaString& text, Int32 errorCode ) override
	{
		std::cout << "ProviderErrorClient: onDispatchError callback function. Error text: " << text
			<< ". Error code: " << errorCode << std::endl;

		gotDispatchError.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: onDispatchError callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}
};

struct ConsumerErrorClient : public OmmConsumerErrorClient
{
	std::atomic<bool> gotDispatchError{false};
	std::atomic<bool> gotInvalidUsage{false};

	void onInvalidHandle( UInt64 handle, const EmaString& text ) override
	{
		std::cout << "ConsumerErrorClient: onInvalidHandle callback function. Handle: " << handle << ". Error text: "
			<< text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onInvalidHandle callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInaccessibleLogFile( const EmaString& filename, const EmaString& text ) override
	{
		std::cout << "ConsumerErrorClient: onInaccessibleLogFile callback function. Filename: " << filename
			<< ". Error text: " << text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onInaccessibleLogFile callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onMemoryExhaustion( const EmaString& text ) override
	{
		std::cout << "ConsumerErrorClient: onMemoryExhaustion callback function. Error text: " << text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onMemoryExhaustion callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInvalidUsage( const EmaString& text ) override
	{
		std::cout << "ConsumerErrorClient: onInvalidUsage(text) callback function. Error text: " << text << std::endl;

		gotInvalidUsage.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onInvalidUsage(text) callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onInvalidUsage( const EmaString& text, Int32 errorCode ) override
	{
		std::cout << "ConsumerErrorClient: onInvalidUsage(text,errorCode) callback function. Error text: "
			<< text << ". Error code: " << errorCode << std::endl;

		gotInvalidUsage.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onInvalidUsage(text,errorCode) callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onSystemError( Int64 code, void* ptr, const EmaString& text ) override
	{
		std::cout << "ConsumerErrorClient: onSystemError callback function. System code: " << code
			<< ". System ptr: " << ptr << ". Error text: " << text << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onSystemError callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onJsonConverter( const EmaString& text, Int32 errorCode, const ConsumerSessionInfo& ) override
	{
		std::cout << "ConsumerErrorClient: onJsonConverter callback function. Error text: "
			<< text << ". Error code: " << errorCode << std::endl;

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onJsonConverter callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}

	void onDispatchError( const EmaString& text, Int32 errorCode ) override
	{
		std::cout << "ConsumerErrorClient: onDispatchError callback function. Error text: "
			<< text << ". Error code: " << errorCode << std::endl;

		gotDispatchError.store(true);

		OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: onDispatchError callback function",
			OmmInvalidUsageException::InvalidOperationEnum);
	}
};

using MsgHandler = std::function<void(const Msg&)>;

class ProviderClient : public OmmProviderClient
{
	MsgHandler _msgHandler;

public:
	std::atomic<UInt64> itemHandle{ 0 };

	std::atomic<bool> callbackThrown{ false };
	std::atomic<bool> requestProcessed{ false };
	std::atomic<int> postCount{ 0 };

	ProviderClient (const MsgHandler& msgHandler = MsgHandler()) :
		_msgHandler(msgHandler)
	{
	}

	void onAllMsg(const Msg& msg, const OmmProviderEvent& /*event*/) override
	{
		if (g_debugMode)
			std::cout << "TEST: ProviderClient::onAllMsg(): Received message: " << msg << std::endl;
	}

	void onPostMsg(const PostMsg& postMsg, const OmmProviderEvent& event) override
	{
		postCount.fetch_add(1);
		if (postMsg.getSolicitAck())
		{
			event.getProvider().submit(
				AckMsg().ackId(postMsg.getPostId()).domainType(postMsg.getDomainType()),
				event.getHandle());
		}
		if (_msgHandler) _msgHandler(postMsg);
	}

	void onReqMsg(const ReqMsg& reqMsg, const OmmProviderEvent& event) override
	{
		switch (reqMsg.getDomainType())
		{
		case MMT_LOGIN:
			event.getProvider().submit(
				RefreshMsg().domainType(MMT_LOGIN).name(reqMsg.getName()).nameType(USER_NAME).complete()
					.solicited(true)
					.state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Login accepted"),
				event.getHandle());
			break;
		case MMT_MARKET_PRICE:
			event.getProvider().submit(
				RefreshMsg().name(reqMsg.getName()).serviceName(reqMsg.getServiceName()).solicited(true)
					.state(OmmState::OpenEnum, OmmState::OkEnum, OmmState::NoneEnum, "Refresh Completed")
					.payload(FieldList()
						.addReal(22, 3990, OmmReal::ExponentNeg2Enum)
						.addReal(25, 3994, OmmReal::ExponentNeg2Enum)
						.addReal(30, 9, OmmReal::Exponent0Enum)
						.addReal(31, 19, OmmReal::Exponent0Enum)
						.complete())
					.complete(),
				event.getHandle());

			itemHandle = event.getHandle();
			requestProcessed = true;
			callbackThrown = true;
			break;

		default:
			break;
		}

		if (_msgHandler) _msgHandler(reqMsg);
	}
};

class ConsumerClient : public OmmConsumerClient
{
	MsgHandler _msgHandler;

public:
	std::atomic<int> refreshCount{ 0 };
	std::atomic<int> statusCount{ 0 };
	std::atomic<int> updateCount{ 0 };
	std::atomic<int> marketUpdateCount{ 0 };

	ConsumerClient(const MsgHandler& msgHandler = MsgHandler()) :
		_msgHandler(msgHandler)
	{
	}

	void onAllMsg(const Msg& msg, const OmmConsumerEvent& /*consumerEvent*/) override
	{
		if (g_debugMode)
			std::cout << "TEST: ConsumerClient::onAllMsg(): Received message: " << msg << std::endl;
	}
	void onRefreshMsg(const RefreshMsg& msg, const OmmConsumerEvent&) override
	{
		if (msg.getDomainType() == MMT_MARKET_PRICE)
			++marketUpdateCount;
		++refreshCount;
		if (_msgHandler) _msgHandler(msg);
	}
	void onStatusMsg(const StatusMsg& msg, const OmmConsumerEvent&) override
	{
		++statusCount;
		if (_msgHandler) _msgHandler(msg);
	}

	void onUpdateMsg(const UpdateMsg& msg, const OmmConsumerEvent&) override
	{
		++updateCount;
		if (_msgHandler) _msgHandler(msg);
	}
};

struct CallbackExceptionTest : public ::testing::TestWithParam<ScenarioFlags>
{
	std::unique_ptr<ProviderClient> providerClient;
	std::unique_ptr<ConsumerClient> consumerClient;

	std::unique_ptr<ProviderErrorClient> providerErrorClient;
	std::unique_ptr<ConsumerErrorClient> consumerErrorClient;

	std::unique_ptr<OmmProvider> provider;
	std::unique_ptr<OmmConsumerImpl> consumer;

	bool providerInitFailed = false;
	std::atomic<bool> consumerInitFailed{ false };
	bool providerSubmitFailed = false;
	std::atomic<UInt64> consumerHandle{ 0 };
	OmmIProviderConfig::AdminControl providerDirControl = OmmIProviderConfig::ApiControlEnum;
	OmmIProviderConfig::AdminControl providerDictControl = OmmIProviderConfig::ApiControlEnum;
	EmaString dictionaryName = "Dictionary_File";

	void runScenario(
		const ScenarioFlags& flags,
		const MsgHandler& providerHandler,
		const MsgHandler& consumerHandler)
	{
		std::cout << "RUN: flags: " << flags << std::endl;

		providerClient.reset(new ProviderClient(providerHandler));
		consumerClient.reset(new ConsumerClient(consumerHandler));

		// Provider
		if (g_debugMode)
			std::cout << "TEST: Creating provider" << std::endl;
		OmmIProviderConfig provConfig(EmaConfigTest);
		provConfig.providerName("Provider_1").port(TestPort).adminControlDirectory(providerDirControl).adminControlDictionary(providerDictControl);
		if (flags.providerUserDispatch)
		{
			provConfig.operationModel(OmmIProviderConfig::UserDispatchEnum);
		}
		if (flags.providerErrorClient)
		{
			providerErrorClient.reset(new ProviderErrorClient());
		}

		try
		{
			if (flags.providerErrorClient)
			{
				provider.reset(new OmmProvider(provConfig, *providerClient, *providerErrorClient));
				if (providerErrorClient->gotDispatchError.load())
					OmmInvalidUsageExceptionImpl::throwException("ProviderErrorClient: throw because onDispatchError",
						OmmInvalidUsageException::InvalidOperationEnum);
			}
			else
				provider.reset(new OmmProvider(provConfig, *providerClient));
		}
		catch (const OmmException& exc)
		{
			std::cout << "TEST: Caught OmmException during provider creation: " << exc.getText().c_str() << std::endl;
			providerInitFailed = true;
			return;
		}
		if (g_debugMode)
			std::cout << "TEST: Provider created." << std::endl;
		
		// Consumer
		if (g_debugMode)
			std::cout << "TEST: Creating consumer" << std::endl;
		ConsumerProgrammaticTestConfig consProgConfig;
		OmmConsumerConfig consConfig(EmaConfigTest);
		consConfig.host(EmaString("127.0.0.1:").append(TestPort));
		consConfig.consumerName("Consumer_1").username("user");

		// Speed up the test: use a FileDictionary so the constructor doesn't block
		// downloading the dictionary over the channel before returning.
		Map dictionaryConfig;
		dictionaryConfig.addKeyAscii("ConsumerGroup", MapEntry::AddEnum,
			ElementList().addMap("ConsumerList",
				Map().addKeyAscii("Consumer_1", MapEntry::AddEnum,
					ElementList()
						.addAscii("Dictionary", dictionaryName)
						.complete())
				.complete())
			.complete());
		dictionaryConfig.addKeyAscii("DictionaryGroup", MapEntry::AddEnum,
			ElementList().addMap("DictionaryList",
				Map().addKeyAscii("Dictionary_File", MapEntry::AddEnum,
					ElementList()
						.addEnum("DictionaryType", Dictionary::FileDictionaryEnum)
						.addAscii("RdmFieldDictionaryFileName", "./RDMFieldDictionaryTest")
						.addAscii("EnumTypeDefFileName", "./enumtypeTest.def")
						.complete())
				.addKeyAscii("Dictionary_Network", MapEntry::AddEnum,
					ElementList()
					.addEnum("DictionaryType", Dictionary::ChannelDictionaryEnum)
					.complete())
				.complete())
			.complete());
		dictionaryConfig.complete();
		consConfig.config(dictionaryConfig);

		if (flags.consumerUserDispatch)
		{
			consConfig.operationModel(OmmConsumerConfig::UserDispatchEnum);
		}
		if (flags.consumerErrorClient)
		{
			consumerErrorClient.reset(new ConsumerErrorClient());
		}

		// Create provider dispatch thread only in UserDispatch mode
		std::unique_ptr<std::thread> providerDispatchThread;
		if (flags.providerUserDispatch)
		{
			providerDispatchThread.reset(new std::thread([&]() {
				try
				{
					while (!providerClient->requestProcessed.load() && !consumerInitFailed.load())
						provider->dispatch(10);
				} catch (const OmmException& exc) {
					std::cout << "TEST: Caught OmmException in provider dispatch thread: " << exc.getText().c_str() << std::endl;
				}
			}));
		}

		try
		{
			if (flags.consumerErrorClient)
			{
				consumer.reset(new OmmConsumerImpl(consConfig, *consumerClient, *consumerErrorClient, nullptr));

				if (consumerErrorClient->gotDispatchError.load())
					OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: throw because onDispatchError",
						OmmInvalidUsageException::InvalidOperationEnum);

				if (consumer->isAtExit())
					OmmInvalidUsageExceptionImpl::throwException("ConsumerErrorClient: consumer is at exit after creation, likely due to callback exception",
						OmmInvalidUsageException::InvalidOperationEnum);
			}
			else
			{
				consumer.reset(new OmmConsumerImpl(consConfig, *consumerClient, nullptr));
			}
		}
		catch (const OmmException& exc)
		{
			std::cout << "TEST: Caught OmmException during consumer creation: " << exc.getText().c_str() << std::endl;
			consumerInitFailed.store(true);

			if (providerDispatchThread)
				providerDispatchThread->join();
			return;
		}
		if (g_debugMode)
			std::cout << "TEST: Consumer created." << std::endl;

		// Register client
		consumerHandle.store(consumer->registerClient(ReqMsg().serviceName("DIRECT_FEED").name("IBM.N"), *consumerClient));
		
		if (flags.consumerUserDispatch)
		{
			try
			{
				while (consumerClient->marketUpdateCount.load() == 0 && !consumer->isAtExit())
				{
					consumer->dispatch(10);
				}
			} catch (const OmmException& exc) {
				std::cout << "TEST: Caught OmmException in consumer dispatch (register): " << exc.getText().c_str() << std::endl;
			}
		}

		if (providerDispatchThread)
			providerDispatchThread->join();

		while (providerClient->itemHandle.load() == 0 || consumerClient->refreshCount.load() == 0)
		{
			testSleep(5);
		}

		if (g_debugMode)
			std::cout << "TEST: provider->submit" << std::endl;
		try
		{
			provider->submit(
				UpdateMsg().payload(
					FieldList()
						.addReal(22, 3391, OmmReal::ExponentNeg2Enum)
						.addReal(30, 10, OmmReal::Exponent0Enum)
						.complete()),
				providerClient->itemHandle.load());
		}
		catch (const OmmException& exc)
		{
			std::cout << "TEST: Caught OmmException during provider submit: " << exc.getText().c_str() << std::endl;
			providerSubmitFailed = true;
			return;
		}

		while ((consumerClient->updateCount.load() == 0 || providerClient->postCount.load() == 0) &&
		    !consumer->isAtExit())
		{
			if (flags.providerErrorClient && providerErrorClient->gotDispatchError.load())
				break;

			if (flags.consumerUserDispatch)
			{
				try
				{
					consumer->dispatch(10);
				}
				catch (const OmmException& exc)
				{
					std::cout << "TEST: Caught OmmException in consumer dispatch: " << exc.getText().c_str() << std::endl;
					break;
				}
			}
			
			if (flags.providerUserDispatch)
			{
				try
				{
					provider->dispatch(10);
				}
				catch (const OmmException& exc)
				{
					std::cout << "TEST: Caught OmmException in provider dispatch: " << exc.getText().c_str() << std::endl;
					break;
				}
			}

			if (providerClient->postCount.load() > 0)
				break;

			testSleep(5);
		}
	}
};

// Provider throws exception for every login request. The consumer dispatch loop should break and the consumer should fail to initialize.
TEST_P(CallbackExceptionTest, Provider_ExceptionOnLogin)
{
	const ScenarioFlags flags = GetParam();

	runScenario(
		flags,
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_LOGIN && msg.getDataType() == DataType::ReqMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ProviderClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Provider exception on login request");
			}
		},
		[](const Msg& msg) {
			// Avoid waiting login failed timeout and exit early
			if (msg.getDomainType() == MMT_LOGIN && msg.getDataType() == DataType::StatusMsgEnum)
			{
				const StatusMsg& statusMsg = static_cast<const StatusMsg&>(msg);
				// Without intercepting the channel down message on login domain, the consumer remains
				// stuck waiting for directory response
				if (statusMsg.getState().getStatusText() == "channel down")
				{
					if (g_debugMode)
						std::cout << "TEST: ConsumerClient callback predicate: received login closed status message" << std::endl;
					throw std::invalid_argument("Consumer early exit");
				}
			}
		});

	ASSERT_FALSE(providerInitFailed);
	ASSERT_TRUE(consumerInitFailed.load());
	if (flags.providerErrorClient)
	{
		ASSERT_TRUE(providerErrorClient->gotDispatchError.load());
		ASSERT_TRUE(providerErrorClient->gotInvalidUsage.load());
	}
	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

TEST_P(CallbackExceptionTest, Consumer_ExceptionOnMarketUpdate)
{
	const ScenarioFlags flags = GetParam();

	runScenario(
		flags,
		[](const Msg& msg) {},
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_MARKET_PRICE && msg.getDataType() == DataType::UpdateMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ConsumerClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Exception on MMT_MARKET_PRICE refresh");
			}
		});
	
	ASSERT_TRUE(consumerClient->updateCount.load() > 0);

	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

TEST_P(CallbackExceptionTest, Consumer_ExceptionOnLoginRefresh)
{
	const ScenarioFlags flags = GetParam();

	runScenario(
		flags,
		[](const Msg& msg) {},
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_LOGIN && msg.getDataType() == DataType::RefreshMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ConsumerClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Exception on login refresh");
			}
		});

	ASSERT_TRUE(consumerInitFailed.load());
	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

// Cons332 scenario: a TimeOut functor installed after the market price refresh throws, which
// reaches TimeOut::execute -> handleTimeOutException -> rsslDestroyReactor
TEST_P(CallbackExceptionTest, Consumer_TimerExceptionAfterMarketRefresh)
{
	const ScenarioFlags flags = GetParam();
	std::atomic<bool> timerInstalled{ false };

	runScenario(
		flags,
		[](const Msg&) {},
		[this, &timerInstalled](const Msg& msg) {
			// Install the throwing timer exactly once when the market price refresh arrives.
			if (msg.getDomainType() == MMT_MARKET_PRICE
				&& msg.getDataType() == DataType::RefreshMsgEnum
				&& !timerInstalled.exchange(true))
			{
				if (g_debugMode)
					std::cout << "TEST: installing throwing TimeOut on consumer." << std::endl;
				new TimeOut(*consumer, 1000 /*us*/,
					[](void*) {
						if (g_debugMode)
							std::cout << "TEST: Throwing timer exception." << std::endl;
						throw std::runtime_error("timer exception");
					},
					nullptr, true /*allocatedOnHeap*/);
			}
		});

	// Wait 200 ms for the timer to execute
	testSleep(200);

	// Init succeeds; the timer fires after the refresh, not during init.
	ASSERT_FALSE(providerInitFailed);
	ASSERT_FALSE(consumerInitFailed.load());
	ASSERT_TRUE(consumerClient->statusCount.load() > 0);
	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

TEST_P(CallbackExceptionTest, Provider_ExceptionOnMarketRequest)
{
	const ScenarioFlags flags = GetParam();

	runScenario(
		flags,
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_MARKET_PRICE && msg.getDataType() == DataType::ReqMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ProviderClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Exception on MMT_MARKET_PRICE refresh");
			}
		},
		[](const Msg& msg) {});

	if (flags.providerErrorClient)
	{
		ASSERT_TRUE(providerErrorClient->gotDispatchError.load());
		ASSERT_TRUE(providerErrorClient->gotInvalidUsage.load());
	}
	else
	{
		ASSERT_TRUE(providerSubmitFailed);
	}
}

// Consumer sends a POST after receiving market update; provider throws on POST.
TEST_P(CallbackExceptionTest, Provider_ExceptionOnPost)
{
	const ScenarioFlags flags = GetParam();

	runScenario(
		flags,
		[](const Msg& msg) {
			if (msg.getDataType() == DataType::PostMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ProviderClient callback predicate: throwing on POST." << std::endl;
				throw std::invalid_argument("Provider exception on POST");
			}
		},
		[this](const Msg& msg) {
			if (msg.getDomainType() == MMT_MARKET_PRICE && msg.getDataType() == DataType::UpdateMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ConsumerClient callback predicate: sending POST after update." << std::endl;
				consumer->submit(PostMsg().postId(1).solicitAck(false)
					.domainType(MMT_MARKET_PRICE).payload(FieldList().complete()),
					consumerHandle.load());
			}
		});

	ASSERT_TRUE(providerClient->postCount.load() > 0);
	if (flags.providerErrorClient)
	{
		ASSERT_TRUE(providerErrorClient->gotDispatchError.load());
		ASSERT_TRUE(providerErrorClient->gotInvalidUsage.load());
	}
}

// Provider throws exception for every directory request. The consumer dispatch loop should break and the consumer should fail to initialize.
TEST_P(CallbackExceptionTest, Provider_ExceptionOnDirectoryRequest)
{
	const ScenarioFlags flags = GetParam();

	providerDirControl = OmmIProviderConfig::UserControlEnum;

	runScenario(
		flags,
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_DIRECTORY && msg.getDataType() == DataType::ReqMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ProviderClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Provider exception on directory request");
			}
		},
		[](const Msg& msg) {
			// Avoid waiting login failed timeout and exit early
			if (msg.getDomainType() == MMT_LOGIN && msg.getDataType() == DataType::StatusMsgEnum)
			{
				const StatusMsg& statusMsg = static_cast<const StatusMsg&>(msg);
				// Without intercepting the channel down message on login domain, the consumer remains
				// stuck waiting for directory response

				if (statusMsg.getState().getStatusText() == "Channel is down.")
				{
					if (g_debugMode)
						std::cout << "TEST: ConsumerClient callback predicate: received login closed status message" << std::endl;
					throw std::invalid_argument("Consumer early exit");
				}
			}
		});

	ASSERT_FALSE(providerInitFailed);
	ASSERT_TRUE(consumerInitFailed.load());
	if (flags.providerErrorClient)
	{
		ASSERT_TRUE(providerErrorClient->gotDispatchError.load());
		ASSERT_TRUE(providerErrorClient->gotInvalidUsage.load());
	}
	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

// Provider throws exception for every dictionary request. The consumer dispatch loop should break and the consumer should fail to initialize.
TEST_P(CallbackExceptionTest, Provider_ExceptionOnDictionaryRequest)
{
	const ScenarioFlags flags = GetParam();

	providerDictControl = OmmIProviderConfig::UserControlEnum;
	dictionaryName = "Dictionary_Network";

	runScenario(
		flags,
		[](const Msg& msg) {
			if (msg.getDomainType() == MMT_DICTIONARY && msg.getDataType() == DataType::ReqMsgEnum)
			{
				if (g_debugMode)
					std::cout << "TEST: ProviderClient callback predicate: throwing std::invalid_argument." << std::endl;
				throw std::invalid_argument("Provider exception on dictionary request");
			}
		},
		[](const Msg& msg) {
			// Avoid waiting login failed timeout and exit early
			if (msg.getDomainType() == MMT_LOGIN && msg.getDataType() == DataType::StatusMsgEnum)
			{
				const StatusMsg& statusMsg = static_cast<const StatusMsg&>(msg);
				// Without intercepting the channel down message on login domain, the consumer remains
				// stuck waiting for directory response

				if (statusMsg.getState().getStatusText() == "Channel is down.")
				{
					if (g_debugMode)
						std::cout << "TEST: ConsumerClient callback predicate: received login closed status message" << std::endl;
					throw std::invalid_argument("Consumer early exit");
				}
			}
		});

	ASSERT_FALSE(providerInitFailed);
	ASSERT_TRUE(consumerInitFailed.load());
	if (flags.providerErrorClient)
	{
		ASSERT_TRUE(providerErrorClient->gotDispatchError.load());
		ASSERT_TRUE(providerErrorClient->gotInvalidUsage.load());
	}
	if (flags.consumerErrorClient)
	{
		ASSERT_TRUE(consumerErrorClient->gotInvalidUsage.load());
	}
}

INSTANTIATE_TEST_SUITE_P(
	CallbackExceptions,
	CallbackExceptionTest,
	::testing::Values(
		ScenarioFlags{ false, false, false, false },
		ScenarioFlags{ false, false, true, false },
		ScenarioFlags{ false, true, false, false },
		ScenarioFlags{ false, true, true, false },

		ScenarioFlags{ false, false, false, true },
		ScenarioFlags{ false, false, true, true },
		ScenarioFlags{ false, true, false, true },
		ScenarioFlags{ false, true, true, true },
		
		ScenarioFlags{ true, false, false, false },
		ScenarioFlags{ true, false, true, false },
		ScenarioFlags{ true, true, false, false },
		ScenarioFlags{ true, true, true, false },

		ScenarioFlags{ true, false, false, true },
		ScenarioFlags{ true, false, true, true },
		ScenarioFlags{ true, true, false, true },
		ScenarioFlags{ true, true, true, true }

	));

// ─── TimeOut::execute unit tests ────────────────────────────────────────────

// Minimal TimeOutClient stub — no reactor, no pipe, no real threads.
class StubTimeOutClient : public TimeOutClient
{
public:
	EmaList<TimeOut*>	timeOutList;
	Mutex				timeOutMutex;
	int					exceptionCallCount{ 0 };
	std::string			lastExceptionCallbackName;

	EmaList<TimeOut*>&	getTimeOutList() override { return timeOutList; }
	Mutex&				getTimeOutMutex() override { return timeOutMutex; }
	void				installTimeOut() override {}
	void				handleTimeOutException(const char* callbackName) override
	{
		++exceptionCallCount;
		lastExceptionCallbackName = callbackName;
	}
};

// Functor fires and its side-effect is visible after execute().
TEST(TimeOutExecuteTest, NormalFunctor_IsCalled)
{
	StubTimeOutClient client;
	bool called = false;
	TimeOut t(client, 1000 /*µs*/, [](void* arg) {
		*static_cast<bool*>(arg) = true;
	}, &called, false);

	testSleep(2); // let the 1 ms timeout elapse
	TimeOut::execute(client);

	EXPECT_TRUE(called);
	EXPECT_EQ(0, client.exceptionCallCount);
}

// When the functor throws, handleTimeOutException must be called with the right name.
TEST(TimeOutExecuteTest, ThrowingFunctor_CallsHandleTimeOutException)
{
	StubTimeOutClient client;
	TimeOut t(client, 1000, [](void*) {
		throw std::runtime_error("boom");
	}, nullptr, false);

	testSleep(2);
	TimeOut::execute(client);

	EXPECT_EQ(1, client.exceptionCallCount);
	EXPECT_EQ("TimeOut::execute", client.lastExceptionCallbackName);
}

// After one functor throws, execute() must return early and not fire later timers.
TEST(TimeOutExecuteTest, ThrowingFunctor_StopsProcessingRemainingTimers)
{
	StubTimeOutClient client;
	bool secondCalled = false;
	// t1 expires at 1 ms (front of list), t2 expires at 2 ms (behind it).
	TimeOut t1(client, 1000, [](void*) {
		throw std::runtime_error("boom");
	}, nullptr, false);
	TimeOut t2(client, 2000, [](void* arg) {
		*static_cast<bool*>(arg) = true;
	}, &secondCalled, false);

	testSleep(5); // both timeouts have elapsed
	TimeOut::execute(client);

	EXPECT_EQ(1, client.exceptionCallCount);
	EXPECT_FALSE(secondCalled); // early-return after exception prevents t2 from firing
}

// A canceled timer is skipped silently; the next one still fires.
TEST(TimeOutExecuteTest, CanceledFunctor_IsSkipped)
{
	StubTimeOutClient client;
	bool secondCalled = false;
	TimeOut* t1 = new TimeOut(client, 1000, [](void*) {
		FAIL() << "canceled timer fired";
	}, nullptr, true);
	TimeOut  t2 (client, 2000, [](void* arg) {
		*static_cast<bool*>(arg) = true;
	}, &secondCalled, false);

	t1->cancel(); // removes from list and deletes (allocatedOnHeap=true)

	testSleep(5);
	TimeOut::execute(client);

	EXPECT_FALSE(client.exceptionCallCount);
	EXPECT_TRUE(secondCalled);
}

} // namespace