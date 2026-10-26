/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2020,2023-2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

 /************************************************************************
  *	 Server allocate/deallocate Unit Test
  *
  *  Unit testing for the ETA Transport.
  *  Includes multithreaded tests.
  *
  ***********************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include <iostream>
#include <atomic>

#include "gtest/gtest.h"

#include "rtr/rsslTransport.h"
#include "rtr/rsslAlloc.h"
#include "TransportUnitTest.h"


#if defined(_WIN32)
#include <time.h>
#include <winsock2.h>
#include <windows.h>
#include <process.h>
#else
#include <sys/types.h>
#include <sys/time.h>
#include <sys/timeb.h> 
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#endif

const char* pServerKey = "localhost.key";
const char* pServerCert = "localhost.crt";
const char* pOpenSSLCAStore = "RootCA.crt";

class ServerStartStopTests : public ::testing::Test {
protected:
	RsslBool _testBlockingIO;
	RsslConnectionTypes	_testConnectionType;

	virtual void SetUp()
	{
		_testBlockingIO = RSSL_FALSE;
		_testConnectionType = RSSL_CONN_TYPE_SOCKET;
	}

	virtual void TearDown()
	{
		rsslUninitialize();
	}
};

/* Run Server on a standard TCP socket
 * Test should verify:
 * 1) Server creating stage (rsslBind).
 * - Allocates rsslServerImpl instance - using the pool of preallocated objects FreeServerList;
 * - Allocates RsslServerSocketChannel - using the pool of preallocated objects FreeServerSocketChannelList.
 * 2) Server close stage (rsslCloseServer).
 * - Deallocates rsslServerImpl instance;
 * - Deallocates RsslServerSocketChannel instance;
 * - Calls close_socket API for RsslServerSocketChannel->stream.
 */
TEST_F(ServerStartStopTests, ServerTCPStartStopTest)
{
	RsslServer* server = NULL;
	RsslError err;
	TUServerConfig serverConfig;
	rsslServerCountersInfo* pServerCountersInfo;

	rsslInitialize(RSSL_LOCK_NONE, &err);

	_testConnectionType = RSSL_CONN_TYPE_SOCKET;

	clearTUServerConfig(&serverConfig);
	serverConfig.blocking = _testBlockingIO;
	serverConfig.connType = _testConnectionType;
	strncpy(serverConfig.portNo, "15010", sizeof(serverConfig.portNo));

	server = bindRsslServer(&serverConfig);
	ASSERT_NE(server, (RsslServer*)NULL) << "Server creation failed!";

	pServerCountersInfo = rsslGetServerCountersInfo(server);

	EXPECT_EQ(1, pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(9, pServerCountersInfo->countOfFreeServerList);
	EXPECT_EQ(1, pServerCountersInfo->countOfActiveServerSocketChannelList);
	EXPECT_EQ(9, pServerCountersInfo->countOfFreeServerSocketChannelList);

	RsslRet ret = rsslCloseServer(server, &err);

	EXPECT_EQ(RSSL_RET_SUCCESS, ret);

	EXPECT_EQ(0,  pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(10, pServerCountersInfo->countOfFreeServerList);
	EXPECT_EQ(0,  pServerCountersInfo->countOfActiveServerSocketChannelList);
	EXPECT_EQ(10, pServerCountersInfo->countOfFreeServerSocketChannelList);
}

TEST_F(ServerStartStopTests, ServerTCPStartStop100Test)
{
	RsslError err;
	const int NumConfigs = 100;
	const int basePortIndex = 15100;
	RsslServer* server[NumConfigs];
	TUServerConfig serverConfig[NumConfigs];
	int i;
	RsslRet ret;

	rsslServerCountersInfo* pServerCountersInfo;

	rsslInitialize(RSSL_LOCK_GLOBAL_AND_CHANNEL, &err);

	// Run the first 10 servers
	// Instances for the first 10 servers have already created and pushed into queues:
	// rsslServerImpl -> FreeServerList
	// RsslServerSocketChannel -> FreeServerSocketChannelList
	for (i = 0; i < 10; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		server[i] = NULL;
		server[i] = bindRsslServer( &(serverConfig[i]) );
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed!";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 1 .. 10
		// count of free list should be: 9 .. 0
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ( (10 - (i + 1)), pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ( (10 - (i + 1)), pServerCountersInfo->countOfFreeServerSocketChannelList);
	}

	// All the next instances (more than 10) are not allocated now
	// and will create when a server run
	for (i = 10; i < NumConfigs; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		server[i] = NULL;
		server[i] = bindRsslServer(&(serverConfig[i]));
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed!";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 11 .. NumConfigs
		// count of free list should be: 0
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ( 0, pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ( 0, pServerCountersInfo->countOfFreeServerSocketChannelList);
	}

	// Verify close server
	for (i = 0; i < NumConfigs; ++i)
	{
		ret = rsslCloseServer(server[i], &err);
		EXPECT_EQ(RSSL_RET_SUCCESS, ret);

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: (NumConfigs-1) .. 0
		// count of free list should be: 1 .. NumConfigs
		EXPECT_EQ( (NumConfigs - (i + 1)), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ( (NumConfigs - (i + 1)), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ( (i + 1), pServerCountersInfo->countOfFreeServerSocketChannelList);
	}
}


const char* getPathServerKey()
{
	return pServerKey;
}

const char* getPathServerCert()
{
	return pServerCert;
}

const char* getOpenSSLCAStore()
{
	return pOpenSSLCAStore;
}

bool checkCertificateFiles()
{
	struct stat buffer;
	bool isExistServerKey = (stat(pServerKey, &buffer) == 0);
	bool isExistServerCert = (stat(pServerCert, &buffer) == 0);
	return (isExistServerKey && isExistServerCert);
}

bool checkClientCertificateFiles()
{
	struct stat buffer;
	bool isExistOpenSSLCAStore = (stat(pOpenSSLCAStore, &buffer) == 0);
	return (isExistOpenSSLCAStore);
}

/* Run Server on a encrypted socket
 * Test should verify:
 * 1) Server creating stage (rsslBind).
 * - Allocates rsslServerImpl instance - using the pool of preallocated objects FreeServerList;
 * - Allocates RsslServerSocketChannel - using the pool of preallocated objects FreeServerSocketChannelList.
 * 2) Server close stage (rsslCloseServer).
 * - Deallocates rsslServerImpl instance;
 * - Deallocates RsslServerSocketChannel instance;
 * - Calls close_socket API for RsslServerSocketChannel->stream;
 * +++ Encrypted socket specific +++
 * - Calls freeSSLServer method for RsslServerSocketChannel->transportInfo.
 */
TEST_F(ServerStartStopTests, ServerSSLStartStopTest)
{
	RsslServer* server = NULL;
	RsslError err;
	TUServerConfig serverConfig;

	rsslServerCountersInfo* pServerCountersInfo;

	//DWORD length = 1024;
	//char* temp = new char[length];
	//DWORD dwRet = GetCurrentDirectory(length, temp);

	// Run Server on a encrypted socket
	_testConnectionType = RSSL_CONN_TYPE_ENCRYPTED;

	rsslInitialize(RSSL_LOCK_NONE, &err);

	clearTUServerConfig(&serverConfig);
	serverConfig.blocking = _testBlockingIO;
	serverConfig.connType = _testConnectionType;
	strncpy(serverConfig.portNo, "15020", sizeof(serverConfig.portNo));

	snprintf(serverConfig.serverKey, sizeof(serverConfig.serverKey), "%s", pServerKey);
	snprintf(serverConfig.serverCert, sizeof(serverConfig.serverCert), "%s", pServerCert);
	snprintf(serverConfig.cipherSuite, sizeof(serverConfig.cipherSuite), "%s", "");
	snprintf(serverConfig.cipherSuite_TLSV1_3, sizeof(serverConfig.cipherSuite_TLSV1_3), "%s", "");

	server = bindRsslServer(&serverConfig);
	ASSERT_NE(server, (RsslServer*)NULL) << "Server creation failed! Creation of server on an encrypted connection"
		<< " requires key-file \"" << pServerKey << "\" and certificate-file \"" << pServerCert << "\".";

	pServerCountersInfo = rsslGetServerCountersInfo(server);

	EXPECT_EQ(1, pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(9, pServerCountersInfo->countOfFreeServerList);
	EXPECT_EQ(1, pServerCountersInfo->countOfActiveServerSocketChannelList);
	EXPECT_EQ(9, pServerCountersInfo->countOfFreeServerSocketChannelList);

	RsslUInt32 numReleaseSSLServer0 = pServerCountersInfo->numberCallsOfReleaseSSLServer;

	RsslRet ret = rsslCloseServer(server, &err);

	EXPECT_EQ(RSSL_RET_SUCCESS, ret);

	EXPECT_EQ(0, pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(10, pServerCountersInfo->countOfFreeServerList);
	EXPECT_EQ(0, pServerCountersInfo->countOfActiveServerSocketChannelList);
	EXPECT_EQ(10, pServerCountersInfo->countOfFreeServerSocketChannelList);

	EXPECT_EQ(numReleaseSSLServer0 + 1, pServerCountersInfo->numberCallsOfReleaseSSLServer);
}

TEST_F(ServerStartStopTests, ServerSSLStartStop100Test)
{
	RsslError err;
	const int NumConfigs = 100;
	const int basePortIndex = 15300;
	RsslServer* server[NumConfigs];
	TUServerConfig serverConfig[NumConfigs];
	int i;
	RsslRet ret;

	rsslServerCountersInfo* pServerCountersInfo;

	// Run Server on a encrypted socket
	_testConnectionType = RSSL_CONN_TYPE_ENCRYPTED;

	rsslInitialize(RSSL_LOCK_GLOBAL_AND_CHANNEL, &err);

	// Run the first 10 servers
	// Instances for the first 10 servers have already created and pushed into queues:
	// rsslServerImpl -> FreeServerList
	// RsslServerSocketChannel -> FreeServerSocketChannelList
	for (i = 0; i < 10; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		snprintf(serverConfig[i].serverKey, sizeof(serverConfig[i].serverKey), "%s", pServerKey);
		snprintf(serverConfig[i].serverCert, sizeof(serverConfig[i].serverCert), "%s",  pServerCert);
		snprintf(serverConfig[i].cipherSuite, sizeof(serverConfig[i].cipherSuite), "%s", "");
		snprintf(serverConfig[i].cipherSuite_TLSV1_3, sizeof(serverConfig[i].cipherSuite_TLSV1_3), "%s", "");

		server[i] = NULL;
		server[i] = bindRsslServer(&(serverConfig[i]));
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed! Creation of server on an encrypted connection"
			<< " requires key-file \"" << pServerKey << "\" and certificate-file \"" << pServerCert << "\".";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 1 .. 10
		// count of free list should be: 9 .. 0
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ((10 - (i + 1)), pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ((10 - (i + 1)), pServerCountersInfo->countOfFreeServerSocketChannelList);
	}

	// All the next instances (more than 10) are not allocated now
	// and will create when a server run
	for (i = 10; i < NumConfigs; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		snprintf(serverConfig[i].serverKey, sizeof(serverConfig[i].serverKey), "%s", pServerKey);
		snprintf(serverConfig[i].serverCert, sizeof(serverConfig[i].serverCert), "%s", pServerCert);
		snprintf(serverConfig[i].cipherSuite, sizeof(serverConfig[i].cipherSuite), "%s", "");
		snprintf(serverConfig[i].cipherSuite_TLSV1_3, sizeof(serverConfig[i].cipherSuite_TLSV1_3), "%s", "");

		server[i] = NULL;
		server[i] = bindRsslServer(&(serverConfig[i]));
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed! Creation of server on an encrypted connection"
			<< " requires key-file \"" << pServerKey << "\" and certificate-file \"" << pServerCert << "\".";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 11 .. NumConfigs
		// count of free list should be: 0
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ(0, pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ(0, pServerCountersInfo->countOfFreeServerSocketChannelList);
	}

	RsslUInt32 numReleaseSSLServer0 = pServerCountersInfo->numberCallsOfReleaseSSLServer;

	// Verify close server
	for (i = 0; i < NumConfigs; ++i)
	{
		ret = rsslCloseServer(server[i], &err);
		EXPECT_EQ(RSSL_RET_SUCCESS, ret);

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: (NumConfigs-1) .. 0
		// count of free list should be: 1 .. NumConfigs
		EXPECT_EQ((NumConfigs - (i + 1)), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfFreeServerList);
		EXPECT_EQ((NumConfigs - (i + 1)), pServerCountersInfo->countOfActiveServerSocketChannelList);
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfFreeServerSocketChannelList);

		EXPECT_EQ(numReleaseSSLServer0 + (i + 1), pServerCountersInfo->numberCallsOfReleaseSSLServer);
	}
}

/* Run Server on a shared memory connection
 * Test should verify:
 * 1) Server creating stage (rsslBind).
 * - Allocates rsslServerImpl instance - using the pool of preallocated objects FreeServerList;
 * 2) Server close stage (rsslCloseServer).
 * - Deallocates rsslServerImpl instance;
 * +++ Shared memory specific +++
 * - Calls rtrShmTransDestroy method for rsslServerImpl->trasportInfo.
 */
TEST_F(ServerStartStopTests, ServerSHMemStartStopTest)
{
	RsslServer* server = NULL;
	RsslError err;
	TUServerConfig serverConfig;

	rsslServerCountersInfo* pServerCountersInfo;

	//DWORD length = 1024;
	//char* temp = new char[length];
	//DWORD dwRet = GetCurrentDirectory(length, temp);

	// Run Server a shared memory connection
	_testConnectionType = RSSL_CONN_TYPE_UNIDIR_SHMEM;

	rsslInitialize(RSSL_LOCK_NONE, &err);

	clearTUServerConfig(&serverConfig);
	serverConfig.blocking = _testBlockingIO;
	serverConfig.connType = _testConnectionType;
	strncpy(serverConfig.portNo, "15037", sizeof(serverConfig.portNo));

	server = bindRsslServer(&serverConfig);
#if defined(_WIN32)
	ASSERT_NE(server, (RsslServer*)NULL) << "Server creation failed!";
#else
	ASSERT_NE(server, (RsslServer*)NULL) << "Server creation failed! Linux Shared Memory test requires root privilege.";
#endif

	pServerCountersInfo = rsslGetServerCountersInfo(server);

	EXPECT_EQ(1, pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(9, pServerCountersInfo->countOfFreeServerList);

	RsslUInt32 numCallsOfShmTransDestroy0 = pServerCountersInfo->numberCallsOfShmTransDestroy;

	RsslRet ret = rsslCloseServer(server, &err);

	EXPECT_EQ(RSSL_RET_SUCCESS, ret);

	EXPECT_EQ(0, pServerCountersInfo->countOfActiveServerList);
	EXPECT_EQ(10, pServerCountersInfo->countOfFreeServerList);

	EXPECT_EQ(numCallsOfShmTransDestroy0 + 1, pServerCountersInfo->numberCallsOfShmTransDestroy);
}

/* =========================================================================
 *  rsslInitializeEx() allocation-failure tests
 *
 *  These tests override the global rsslMallocFunc allocator (declared in
 *  rsslAlloc.h) with a counting/failing implementation so that memory
 *  allocation failures inside rsslInitializeEx() (and the channel/server
 *  pool preallocation it performs) can be exercised deterministically.
 * ========================================================================= */

static std::atomic<int> g_initMallocInvokeCount(0);
static std::atomic<int> g_initReMallocInvokeCount(0);
static std::atomic<int> g_initMallocFailCount(0);
static std::atomic<int> g_initReMallocFailCount(0);

/* Always fails - simulates a completely exhausted allocator. */
static void* alwaysFailingMalloc(size_t size)
{
	++g_initMallocInvokeCount;
	return NULL;
}

/* Succeeds for the first g_initMallocFailCount calls, then fails for
 * every call afterwards - simulates an allocator that runs out of memory
 * partway through a sequence of allocations (e.g. partway through
 * preallocating the channel/server pools). */
static void* countingMallocFailAfterN(size_t size)
{
	int invocation = ++g_initMallocInvokeCount;

	if (invocation <= g_initMallocFailCount)
		return _rsslMallocDefault(size);

	return NULL;
}

static void* countingReMallocFailAtN(char* buf, size_t origSize, size_t newSize)
{
	int invocation = ++g_initReMallocInvokeCount;

	if (invocation != g_initReMallocFailCount)
		return _rsslReallocDefault(buf, origSize, newSize);

	return NULL;
}

/*
	Fails only for a specific memory allocation count
*/
static void* countingMallocFailAtN(size_t size)
{
	int invocation = ++g_initMallocInvokeCount;

	if (invocation != g_initMallocFailCount)
		return _rsslMallocDefault(size);

	return NULL;
}

class RsslInitializeExAllocFailureTests : public ::testing::Test {
protected:
	RsslMallocFunc _originalMallocFunc;
	RsslReallocFunc _originalReallocFunc;

	virtual void SetUp()
	{
		_originalMallocFunc = rsslMallocFunc;
		_originalReallocFunc = rsslReallocFunc;
		g_initMallocInvokeCount = 0;
		g_initMallocFailCount = 0;
	}

	virtual void TearDown()
	{
		/* Always restore the default allocator so that later tests (and
		 * rsslUninitialize()'s own cleanup, which may need to allocate)
		 * are unaffected by this test's overrides. */
		rsslMallocFunc = _originalMallocFunc;
		rsslReallocFunc = _originalReallocFunc;
		rsslUninitialize();
	}
};

TEST_F(RsslInitializeExAllocFailureTests, RsslInitializeExOpts_initConfig)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	rsslMallocFunc = alwaysFailingMalloc;

	initOpts.initConfig = (void*)1;
	initOpts.initConfigSize = 1;

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_FAILURE, ret) << "rsslInitializeEx() Error: " << err.text;
	EXPECT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	EXPECT_EQ(NULL, err.channel);
	EXPECT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for initConfig.") != NULL);
}

TEST_F(RsslInitializeExAllocFailureTests, rsslJITOpts_libsslName)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	g_initMallocFailCount = 1;
	rsslMallocFunc = countingMallocFailAtN;

	initOpts.jitOpts.libsslName = (char*)"libsslName";
	initOpts.jitOpts.libcryptoName = (char*)"libcryptoName";

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_FAILURE, ret) << "rsslInitializeEx() Error: " << err.text;
	EXPECT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	EXPECT_EQ(NULL, err.channel);
	EXPECT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for libsslName and libcryptoName.") != NULL);
}

TEST_F(RsslInitializeExAllocFailureTests, rsslJITOpts_libcryptoName)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	g_initMallocFailCount = 2;
	rsslMallocFunc = countingMallocFailAtN;

	initOpts.jitOpts.libsslName = (char*)"libsslName";
	initOpts.jitOpts.libcryptoName = (char*)"libcryptoName";

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_FAILURE, ret) << "rsslInitializeEx() Error: " << err.text;
	EXPECT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	EXPECT_EQ(NULL, err.channel);
	EXPECT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for libsslName and libcryptoName.") != NULL);
}

TEST_F(RsslInitializeExAllocFailureTests, rsslJITOpts_libcurlName)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	rsslMallocFunc = alwaysFailingMalloc;

	initOpts.jitOpts.libcurlName = (char*)"libcurlName";

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_FAILURE, ret) << "rsslInitializeEx() Error: " << err.text;
	EXPECT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	EXPECT_EQ(NULL, err.channel);
	EXPECT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for libcurlName.") != NULL);
}

TEST_F(RsslInitializeExAllocFailureTests, rsslJITOpts_rtr_smplcAllocatePool)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	rsslMallocFunc = alwaysFailingMalloc;

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_FAILURE, ret) << "rsslInitializeEx() Error: " << err.text;
	EXPECT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	EXPECT_EQ(NULL, err.channel);
	EXPECT_TRUE(strstr(err.text, "Error: 1001 ipcInitialize() rtr_smplcAllocatePool() failed.") != NULL);
}

TEST_F(RsslInitializeExAllocFailureTests, createRsslServerSocketChannel_createRsslSocketChannel_createChannel_createServer)
{
	RsslInitializeExOpts initOpts = RSSL_INIT_INITIALIZE_EX_OPTS;
	RsslError err;

	g_initMallocFailCount = 1;
	rsslMallocFunc = countingMallocFailAfterN;

	RsslRet ret = rsslInitializeEx(&initOpts, &err);
	EXPECT_EQ(RSSL_RET_SUCCESS, ret) << "Fails to create any channels to the initial list";

	RsslBindOptions bindOpts;
	rsslClearBindOpts(&bindOpts);

	bindOpts.guaranteedOutputBuffers = 5000;
	bindOpts.interfaceName = (char*)"localhost";
	bindOpts.maxOutputBuffers = 5000;
	bindOpts.serviceName = (char*)"15802";

	bindOpts.majorVersion = RSSL_RWF_MAJOR_VERSION;
	bindOpts.minorVersion = RSSL_RWF_MINOR_VERSION;
	bindOpts.protocolType = RSSL_RWF_PROTOCOL_TYPE;

	RsslServer* server = rsslBind(&bindOpts, &err);
	EXPECT_TRUE(strstr(err.text, "Error: 0005 Could not allocate memory for new server") != NULL);
	ASSERT_EQ((RsslServer*)NULL, server) << "Server creation failed";

	RsslConnectOptions connectOpts;
	rsslClearConnectOpts(&connectOpts);
	connectOpts.connectionType                     = RSSL_CONN_TYPE_SOCKET;
	connectOpts.connectionInfo.unified.address     = (char*)"localhost";
	connectOpts.connectionInfo.unified.serviceName = (char*)"15802";
	connectOpts.blocking                           = RSSL_FALSE;
	RsslChannel* chnl = rsslConnect(&connectOpts, &err);
	EXPECT_EQ((RsslChannel*)NULL, chnl)
		<< "rsslConnect() should fail when no channel objects are free and a new one cannot be allocated";
	EXPECT_TRUE(strstr(err.text, "Error: 0005 Could not allocate memory for new channel") != NULL);
}

/* =========================================================================
 *  WebSocket connection allocation-failure tests
 *
 *  These tests establish a non-blocking WebSocket (rssl.rwf sub-protocol)
 *  connection between a server and a client, while the global
 *  rsslMallocFunc allocator is overridden to fail either always or after
 *  a specific number of invocations. This exercises the memory-allocation
 *  error-handling paths exercised while binding, connecting, accepting,
 *  and driving the WebSocket upgrade handshake to completion.
 * ========================================================================= */

class WebSocketAllocFailureTests : public ::testing::Test {
protected:
	RsslMallocFunc _originalMallocFunc;
	RsslReallocFunc _originalReallocFunc;
	RsslServer* pServer;
	RsslChannel* pServerChnl;
	RsslChannel* pClientChnl;

	virtual void SetUp()
	{
		RsslError err;
		rsslInitialize(RSSL_LOCK_GLOBAL_AND_CHANNEL, &err);

		_originalMallocFunc = rsslMallocFunc;
		_originalReallocFunc = rsslReallocFunc;
		g_initMallocInvokeCount = 0;
		g_initMallocFailCount = 0;
		g_initReMallocInvokeCount = 0;
		g_initReMallocFailCount = 0;

		pServer = NULL;
		pServerChnl = NULL;
		pClientChnl = NULL;
	}

	virtual void TearDown()
	{
		/* Always restore the default allocator before performing any
		 * cleanup, since rsslCloseChannel()/rsslCloseServer()/
		 * rsslUninitialize() may themselves need to allocate memory. */
		rsslMallocFunc = _originalMallocFunc;
		rsslReallocFunc = _originalReallocFunc;

		RsslError err;
		if (pServerChnl) { rsslCloseChannel(pServerChnl, &err); pServerChnl = NULL; }
		if (pClientChnl) { rsslCloseChannel(pClientChnl, &err); pClientChnl = NULL; }
		if (pServer)     { rsslCloseServer(pServer, &err);       pServer     = NULL; }

		rsslUninitialize();

#if !defined(_WIN32)
		/* Make sure no error path closed fd 0 (stdin) by mistake. */
		EXPECT_NE(-1, fcntl(0, F_GETFD)) << "fd 0 (stdin) was closed by this test";
#endif
	}

	/* Attempts to establish a non-blocking WebSocket (rssl.rwf sub-protocol)
	 * connection pair on the given port. Drives both rsslInitChannel()
	 * calls until either both channels reach RSSL_CH_STATE_ACTIVE, or one
	 * of the channels is closed/failed (e.g. due to a simulated allocation
	 * failure), or the iteration budget is exhausted.
	 *
	 * Returns true only if both channels reach RSSL_CH_STATE_ACTIVE. */
	bool setupWebSocketChannelPair(const char* port,RsslError* pError, bool useHostName = false, 
		bool useServiceName = false, bool setProxyValues = false, const char* wsProtocol = "rssl.rwf",
		RsslCompTypes compressionType = RSSL_COMP_NONE, RsslUInt32 compressionLevel = 0)
	{
		TUServerConfig serverConfig;
		clearTUServerConfig(&serverConfig);
		serverConfig.blocking = RSSL_FALSE;
		serverConfig.connType = RSSL_CONN_TYPE_WEBSOCKET;
		serverConfig.componentVersion = (char*)"serverside_component_version_string";
		snprintf(serverConfig.portNo, sizeof(serverConfig.portNo), "%s", port);
		snprintf(serverConfig.wsProtocolList, sizeof(serverConfig.wsProtocolList), "%s", wsProtocol);

		serverConfig.guaranteedOutputBuffers = 5;
		serverConfig.maxOutputBuffers = 5;
		serverConfig.compressionType = compressionType;
		serverConfig.compressionLevel = compressionLevel;
		serverConfig.wsMaxFragmentSize = RSSL_MAX_MSG_SIZE;

		RsslBuffer cookiesData[2] = { {100, (char*)"positionName=localhost; applicationName=rsslTransportTest; authTokenName=AuthToken; authToken=xxxxxx"},
									   {69,  (char*)"session_id=xyz123abc; Secure; HttpOnly; SameSite=Strict; Max-Age=3600"} };

		RsslUserCookies userCookies = { const_cast<RsslBuffer*>(cookiesData), 2 };

		serverConfig.userCookies = userCookies;

		pServer = bindRsslServer(&serverConfig, pError);
		if (!pServer)
			return false;

		RsslConnectOptions connectOpts;
		rsslClearConnectOpts(&connectOpts);
		connectOpts.connectionType                     = RSSL_CONN_TYPE_WEBSOCKET;
		if (useHostName)
		{
			connectOpts.hostName = (char*)"localhost";
		}
		else
		{
			connectOpts.connectionInfo.unified.address = (char*)"localhost";
		}

		if (useServiceName)
		{
			connectOpts.serviceName = const_cast<char*>(port);
		}
		else
		{
			connectOpts.connectionInfo.unified.serviceName = const_cast<char*>(port);
		}

		connectOpts.connectionInfo.unified.interfaceName = (char*)"localhost";
		connectOpts.objectName						   = (char*)"/api/data?id=42";
		connectOpts.majorVersion                       = RSSL_RWF_MAJOR_VERSION;
		connectOpts.minorVersion                       = RSSL_RWF_MINOR_VERSION;
		connectOpts.protocolType                        = RSSL_RWF_PROTOCOL_TYPE;
		connectOpts.tcp_nodelay                        = RSSL_TRUE;
		connectOpts.blocking                            = RSSL_FALSE;
		connectOpts.wsOpts.protocols                    = const_cast<char*>(wsProtocol);
		connectOpts.componentVersion			= (char*)"clientside_component_version_string";
		connectOpts.compressionType                     = compressionType;
		
		/* Specify user cookies */
		connectOpts.wsOpts.cookies = userCookies;

		/* Specify WS maximum JSON size */
		connectOpts.wsOpts.maxMsgSize = RSSL_MAX_MSG_SIZE;

		if (setProxyValues)
		{
			connectOpts.proxyOpts.proxyHostName			= (char*)"proxy_hostname";
			connectOpts.proxyOpts.proxyPort				= (char*)"proxy_port";
			connectOpts.proxyOpts.proxyUserName			= (char*)"proxy_username";
			connectOpts.proxyOpts.proxyPasswd			= (char*)"proxy_passwd";
			connectOpts.proxyOpts.proxyDomain			= (char*)"proxy_domain";
		}

		//connectOpts

		pClientChnl = rsslConnect(&connectOpts, pError);
		if (!pClientChnl)
			return false;

		RsslAcceptOptions acceptOpts;
		rsslClearAcceptOpts(&acceptOpts);
		pServerChnl = rsslAccept(pServer, &acceptOpts, pError);
		if (!pServerChnl)
			return false;

		RsslInProgInfo inProg;
		RsslRet retInitClientChnl = RSSL_RET_SUCCESS, retInitServerChanl = RSSL_RET_SUCCESS;
		for (int i = 0; i < 500; ++i)
		{
			bool srvDone = (pServerChnl->state == RSSL_CH_STATE_ACTIVE);
			bool cliDone = (pClientChnl->state == RSSL_CH_STATE_ACTIVE);
			if (srvDone && cliDone)
				return true;

			if (pServerChnl->state == RSSL_CH_STATE_CLOSED ||
				pClientChnl->state == RSSL_CH_STATE_CLOSED)
				return false;

			if (!srvDone)
			{
				rsslClearInProgInfo(&inProg);
				retInitServerChanl = rsslInitChannel(pServerChnl, &inProg, pError);
				if (retInitServerChanl < RSSL_RET_SUCCESS)
				{
					if (pClientChnl->state != RSSL_CH_STATE_CLOSED)
					{
						RsslError err;
						EXPECT_EQ(RSSL_RET_SUCCESS,rsslCloseChannel(pClientChnl, &err));
						pClientChnl = NULL;
					}

					return false;
				}
			}
			if (!cliDone)
			{
				rsslClearInProgInfo(&inProg);
				retInitClientChnl = rsslInitChannel(pClientChnl, &inProg, pError);
				if (retInitClientChnl < RSSL_RET_SUCCESS)
				{
					if (pServerChnl->state != RSSL_CH_STATE_CLOSED)
					{
						RsslError err;
						EXPECT_EQ(RSSL_RET_SUCCESS, rsslCloseChannel(pServerChnl, &err));
						pServerChnl = NULL;
					}

					return false;
				}
			}
			time_sleep(5);
		}

		return (pServerChnl->state == RSSL_CH_STATE_ACTIVE &&
			pClientChnl->state == RSSL_CH_STATE_ACTIVE);
	}
};

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForBufferPool)
{
	rsslMallocFunc = alwaysFailingMalloc;

	RsslError err;
	bool established = setupWebSocketChannelPair("15900", &err);
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 0005 Unable to create buffer pool.") != NULL);

	EXPECT_FALSE(established)
		<< "WebSocket channel pair should not reach ACTIVE state when the allocator always fails";
}
TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerName)
{
	g_initMallocFailCount = 2;
	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15901", &err);

	/* Restore before assertions in case TearDown()'s cleanup needs it;
	 * this also ensures any remaining test infrastructure calls are not
	 * impacted by the overridden allocator. */
	rsslMallocFunc = _originalMallocFunc;

	EXPECT_FALSE(established) << "Failed to bind the server.";

	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for serverName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayToInitializeSharedBufferPool_rtr_dfltcIncreasePool)
{
#if defined(_WIN32)
	g_initMallocFailCount = 3;
#else
	g_initMallocFailCount = 4;
#endif
	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15902", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to initialize shared buffer pool.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayToInitializeSharedBufferPool_rtr_dfltcIncreaseMblks)
{

#if defined(_WIN32)
	g_initMallocFailCount = 4;
#else
	g_initMallocFailCount = 5;
#endif
	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15902", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to initialize shared buffer pool.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForComponentVersiononServer)
{
#if defined(_WIN32)
	g_initMallocFailCount = 5;
#else
	g_initMallocFailCount = 6;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15902", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for componentVersion.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForInitWSServer)
{
#if defined(_WIN32)
	g_initMallocFailCount = 6;
#else
	g_initMallocFailCount = 7;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15903", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for rwsServer struct.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForInitSubProtocolList)
{
#if defined(_WIN32)
	g_initMallocFailCount = 7;
#else
	g_initMallocFailCount = 8;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15904", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to initialize sub-protocols list.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithSubProtocolList_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 20;
#else
	g_initMallocFailCount = 21;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15959", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to initialize sub-protocols list.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForCookiesStructure)
{
#if defined(_WIN32)
	g_initMallocFailCount = 8;
#else
	g_initMallocFailCount = 9;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15905", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate memory for cookies.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForCookieData)
{
#if defined(_WIN32)
	g_initMallocFailCount = 10;
#else
	g_initMallocFailCount = 11;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15906", &err);

	EXPECT_FALSE(established) << "Failed to bind the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate memory for cookie data.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithComponentVersion)
{
#if defined(_WIN32)
	g_initMallocFailCount = 11;
#else
	g_initMallocFailCount = 12;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15913", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "rsslConnect() Error: 0005 Memory allocation failed for component version.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithHostName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 12;
#else
	g_initMallocFailCount = 13;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15907", &err, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy hostName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithUnifiedHostName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 12;
#else
	g_initMallocFailCount = 13;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15908", &err, false);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy unified hostName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithServiceName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 13;
#else
	g_initMallocFailCount = 14;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15909", &err, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy serviceName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithUnifiedServiceName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 13;
#else
	g_initMallocFailCount = 14;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15910", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy unified.serviceName") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithInterfaceName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 14;
#else
	g_initMallocFailCount = 15;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15911", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy interfaceName") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithObjectName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 15;
#else
	g_initMallocFailCount = 16;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15912", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy objectName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectForInitWSSession)
{
#if defined(_WIN32)
	g_initMallocFailCount = 16;
#else
	g_initMallocFailCount = 17;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15914", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate memory for rwsSession struct.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithCookiesStructure)
{
#if defined(_WIN32)
	g_initMallocFailCount = 17;
#else
	g_initMallocFailCount = 18;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15915", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate memory for cookies.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithCookieData)
{
#if defined(_WIN32)
	g_initMallocFailCount = 19;
#else
	g_initMallocFailCount = 20;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15916", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate memory for cookie data.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithSubProtocolList)
{
#if defined(_WIN32)
	g_initMallocFailCount = 20;
#else
	g_initMallocFailCount = 21;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15917", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to initialize sub-protocols list.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithProxyHostName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 21;
#else
	g_initMallocFailCount = 22;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15918", &err, false, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy proxyHostName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithProxyPort)
{
#if defined(_WIN32)
	g_initMallocFailCount = 22;
#else
	g_initMallocFailCount = 23;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15919", &err, false, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy proxyPort.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithProxyUserName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 23;
#else
	g_initMallocFailCount = 24;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15920", &err, false, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy curlOptProxyUser.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithProxyPasswd)
{
#if defined(_WIN32)
	g_initMallocFailCount = 24;
#else
	g_initMallocFailCount = 25;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15921", &err, false, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy curlOptProxyPasswd.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithProxyDomain)
{
#if defined(_WIN32)
	g_initMallocFailCount = 25;
#else
	g_initMallocFailCount = 26;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15922", &err, false, false, true);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Failed to allocate or copy curlOptProxyDomain.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForConnectWithOutputPool)
{
#if defined(_WIN32)
	g_initMallocFailCount = 21;
#else
	g_initMallocFailCount = 24;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15923", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate part of output pool.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForInitializingNewClientConnection)
{
#if defined(_WIN32)
	g_initMallocFailCount = 22;
#else
	g_initMallocFailCount = 25;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15924", &err);

	EXPECT_FALSE(established) << "Failed to establish a connection with the server.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not initialize memory for ripc socket session.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToCreateClientChannelInputBuffer)
{
#if defined(_WIN32)
	g_initMallocFailCount = 23;
#else
	g_initMallocFailCount = 26;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15925", &err);

	EXPECT_FALSE(established) << "Failed to accept client connection.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for channel's input buffer.") != NULL);
}


TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToCreateRipcSocketSession)
{
#if defined(_WIN32)
	g_initMallocFailCount = 24;
#else
	g_initMallocFailCount = 27;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15926", &err);

	EXPECT_FALSE(established) << "Failed to accept client connection.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not initialize memory for ripc socket session.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToInitComponentVersionWithChannel)
{
#if defined(_WIN32)
	g_initMallocFailCount = 25;
#else
	g_initMallocFailCount = 28;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15927", &err);

	EXPECT_FALSE(established) << "Failed to create a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "rsslInitChannel() Error: 0005 Memory allocation failed for component version.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToGenerateWSKey)
{
#if defined(_WIN32)
	g_initMallocFailCount = 27;
#else
	g_initMallocFailCount = 30;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15928", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for client key token, Sec-Websocket-Key token value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToGenerateWSAcceptKey)
{
#if defined(_WIN32)
	g_initMallocFailCount = 28;
#else
	g_initMallocFailCount = 31;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15929", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory expected client token in Sec-Websocket-Accept field.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToCreateRwsSession_t)
{
#if defined(_WIN32)
	g_initMallocFailCount = 29;
#else
	g_initMallocFailCount = 32;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15930", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for rwsSession struct.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToCreateHTTPHeaders)
{
	g_initReMallocFailCount = 3; /* Failed to realloc after adding two headers */
	rsslReallocFunc = countingReMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15931", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory to add HTTP a header") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToParseHTTPHeaders)
{
	/* Failed to malloc after parsing two headers */
#if defined(_WIN32)
	g_initMallocFailCount = 32;
#else
	g_initMallocFailCount = 33;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15932", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory to parse HTTP a header") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateHostToken)
{
#if defined(_WIN32)
	g_initMallocFailCount = 40;
#else
	g_initMallocFailCount = 43;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15933", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for Host token value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateHostNameToken)
{
#if defined(_WIN32)
	g_initMallocFailCount = 41;
#else
	g_initMallocFailCount = 44;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15934", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for HostName token value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocatePortToken)
{
#if defined(_WIN32)
	g_initMallocFailCount = 42;
#else
	g_initMallocFailCount = 45;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15935", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for Port token value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateSecWebsocketKey)
{
#if defined(_WIN32)
	g_initMallocFailCount = 43;
#else
	g_initMallocFailCount = 46;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15936", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for Sec-Websocket-Key value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateProtocolName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 44;
#else
	g_initMallocFailCount = 47;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15937", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for protocolName.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateUserAgent)
{
#if defined(_WIN32)
	g_initMallocFailCount = 45;
#else
	g_initMallocFailCount = 48;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15938", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for User-Agent string.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateSecWebsocketAccept)
{
#if defined(_WIN32)
	g_initMallocFailCount = 46;
#else
	g_initMallocFailCount = 49;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15939", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for response field, Sec-Websocket-Accept value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_rtr_dfltcAllocPool)
{
#if defined(_WIN32)
	g_initMallocFailCount = 47;
#else
	g_initMallocFailCount = 50;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15940", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for session's output buffer.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_ipcAllocGblMsg_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 47;
#else
	g_initMallocFailCount = 50;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15940", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for session's reassembly buffer") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_rtr_dfltcIncreasePool)
{
#if defined(_WIN32)
	g_initMallocFailCount = 48;
#else
	g_initMallocFailCount = 51;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15941", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for session's output buffer.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_ipcDupGblMsg_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 48;
#else
	g_initMallocFailCount = 51;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15941", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for session's current input buffer.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_rtr_dfltcAllocPool_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 49;
#else
	g_initMallocFailCount = 52;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15942", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for session's output buffer") != NULL);
}
TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateWith_rtr_dfltcIncreaseMblks)
{
#if defined(_WIN32)
	g_initMallocFailCount = 53;
#else
	g_initMallocFailCount = 56;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15942", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Could not allocate memory for session's output buffer.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocate_FragmentedDecompressedBuffer_tr_json2_ZLIB)
{
#if defined(_WIN32)
	g_initMallocFailCount = 57;
#else
	g_initMallocFailCount = 60;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15942", &err, false, false, false, "tr_json2", RSSL_COMP_ZLIB, 9);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate buffer memory for decompression the fragmented messages.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateProtocolName)
{
#if defined(_WIN32)
	g_initMallocFailCount = 61;
#else
	g_initMallocFailCount = 64;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15943", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for protocolName") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateProtocolName_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 63;
#else
	g_initMallocFailCount = 66;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15960", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for protocolName") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateSecWebsocketKey)
{
#if defined(_WIN32)
	g_initMallocFailCount = 62;
#else
	g_initMallocFailCount = 65;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15944", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for Sec-Websocket-Key value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateSecWebsocketKey_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 64;
#else
	g_initMallocFailCount = 67;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15944", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error 1001: Failed to allocate memory for Sec-Websocket-Key value.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateSimpleMessageInIpcConnecting)
{
#if defined(_WIN32)
	g_initMallocFailCount = 63;
#else
	g_initMallocFailCount = 66;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15945", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate a simple message.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateSimpleMessageInIpcConnecting_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 65;
#else
	g_initMallocFailCount = 68;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15945", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for session's input buffer") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocate_ipcAllocGblMsg_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 66;
#else
	g_initMallocFailCount = 69;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15945", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for session's reassembly buffer") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocate_ipcDupGblMsg_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 67;
#else
	g_initMallocFailCount = 70;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15945", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate current buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocate_rtr_dfltcSetBufSize_tr_json2)
{
#if defined(_WIN32)
	g_initMallocFailCount = 68;
#else
	g_initMallocFailCount = 71;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15945", &err, false, false, false, "tr_json2");

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate buffer memory") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateInputBufferInIpcProcessHdr)
{
#if defined(_WIN32)
	g_initMallocFailCount = 64;
#else
	g_initMallocFailCount = 67;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15946", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate input buffer memory") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerWithIpcProcessHdr_TempCompressBuffer_LZ4)
{
#if defined(_WIN32)
	g_initMallocFailCount = 64;
#else
	g_initMallocFailCount = 67;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_LZ4, 0);
	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate temporary buffer memory for LZ compression.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerWithIpcProcessHdr_zlibCompInit_ZLIB)
{
#if defined(_WIN32)
	g_initMallocFailCount = 65;
#else
	g_initMallocFailCount = 68;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_ZLIB, 0);
	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for z_stream to compress.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerWithIpcProcessHdr_zlibDecompInit_ZLIB)
{
#if defined(_WIN32)
	g_initMallocFailCount = 66;
#else
	g_initMallocFailCount = 69;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_ZLIB, 0);
	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for z_stream to decompress.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerWithIpcProcessHdr_TempDecompressBuffer_LZ4)
{
#if defined(_WIN32)
	g_initMallocFailCount = 65;
#else
	g_initMallocFailCount = 68;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_LZ4, 0);
	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate temporary buffer memory for LZ decompression.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateClientHostNameInIpcProcessHdr)
{
#if defined(_WIN32)
	g_initMallocFailCount = 65;
#else
	g_initMallocFailCount = 68;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15947", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for client hostname") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateClientIpAddressInIpcProcessHdr)
{
#if defined(_WIN32)
	g_initMallocFailCount = 66;
#else
	g_initMallocFailCount = 69;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15948", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for client IP address") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerWithIpcProcessHdr_CompressionBuffer_LZ4)
{
#if defined(_WIN32)
	g_initMallocFailCount = 66;
#else
	g_initMallocFailCount = 69;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_LZ4, 0);
	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate compression buffer memory") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateComponentVersionInIpcProcessHdr)
{
#if defined(_WIN32)
	g_initMallocFailCount = 67;
#else
	g_initMallocFailCount = 70;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15949", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for component version") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateSimpleMessageInIpcFinishSession)
{
#if defined(_WIN32)
	g_initMallocFailCount = 68;
#else
	g_initMallocFailCount = 71;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15950", &err);

	EXPECT_FALSE(established) << "Failed to initialize a server channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate a simple message.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateComponentVersionInIpcWaitAck)
{
#if defined(_WIN32)
	g_initMallocFailCount = 69;
#else
	g_initMallocFailCount = 72;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15951", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate memory for component version") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateInputBufferInIpcWaitAck)
{
#if defined(_WIN32)
	g_initMallocFailCount = 70;
#else
	g_initMallocFailCount = 73;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15952", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate input buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateCurInputBufferInIpcWaitAck)
{
#if defined(_WIN32)
	g_initMallocFailCount = 71;
#else
	g_initMallocFailCount = 74;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15953", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate input buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToSetBufferSizeInIpcWaitAck)
{
#if defined(_WIN32)
	g_initMallocFailCount = 72;
#else
	g_initMallocFailCount = 75;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15954", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocate_DecompressBuf_tr_json2_ZLIB)
{
#if defined(_WIN32)
	g_initMallocFailCount = 74;
#else
	g_initMallocFailCount = 77;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15942", &err, false, false, false, "tr_json2", RSSL_COMP_ZLIB, 9);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate compression buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientWithIpcWaitAck_CompressionBuffer_LZ4)
{
#if defined(_WIN32)
	g_initMallocFailCount = 76;
#else
	g_initMallocFailCount = 79;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15961", &err, false, false, false, "rssl.rwf", RSSL_COMP_LZ4, 0);
	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Could not allocate compression buffer memory.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateSimpleMessageInIpcSendClientKey)
{
#if defined(_WIN32)
	g_initMallocFailCount = 123;
#else
	g_initMallocFailCount = 126;
#endif

	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15955", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 1001 Unable to allocate a simple message.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForGetBuffer_NewBufferImpl_tr_json2)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so
	 * the failure below is isolated to the rsslGetBuffer() call itself. */
	bool established = setupWebSocketChannelPair("15966", &err, false, false, false, "tr_json2");
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	g_initMallocFailCount = 1;
	rsslMallocFunc = countingMallocFailAtN;

	RsslBuffer** pOriginalBufList = (RsslBuffer**)malloc(sizeof(RsslBuffer*) * 10);
	ASSERT_NE((RsslBuffer * *)NULL, pOriginalBufList);
	
	/* Get all buffer from the pool */
	for (int i = 0; i < 10; i++)
	{
		pOriginalBufList[i] = rsslGetBuffer(pClientChnl, 100, RSSL_FALSE, &err);
	}

	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, 100, RSSL_FALSE, &err);

	EXPECT_EQ((RsslBuffer*)NULL, pBuf);
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 0016 rsslWebSocketGetBuffer() Cannot allocate memory of size 102 for buffer.") != NULL);

	/* Release buffer back to the pool */
	for (int i = 0; i < 10; i++)
	{
		RsslRet ret = rsslReleaseBuffer(pOriginalBufList[i], &err);

		ASSERT_EQ(RSSL_RET_SUCCESS, ret);
	}

	free(pOriginalBufList);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForGetBuffer_POwnBufferHolder_tr_json2)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so
	 * the failure below is isolated to the rsslGetBuffer() call itself. */
	bool established = setupWebSocketChannelPair("15967", &err, false, false, false, "tr_json2");
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	g_initMallocFailCount = 1; /* Let the rsslBufferImpl allocation succeed; fail on pOwnBufferHolder. */
	rsslMallocFunc = countingMallocFailAtN;

	/* Request a buffer larger than maxFragmentSize to force the fragmented/chained
	 * message path, which allocates rsslBufImpl->pOwnBufferHolder. */
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, chnlInfo.maxFragmentSize + 100, RSSL_FALSE, &err);

	EXPECT_EQ((RsslBuffer*)NULL, pBuf);
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 0016 rsslWebSocketGetBuffer() Cannot allocate memory for fragmentation of size") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForGetBuffer_NewBufferImpl_rsslrwf)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so
	 * the failure below is isolated to the rsslGetBuffer() call itself. */
	bool established = setupWebSocketChannelPair("15966", &err, false, false, false);
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	g_initMallocFailCount = 1;
	rsslMallocFunc = countingMallocFailAtN;

	RsslBuffer** pOriginalBufList = (RsslBuffer**)malloc(sizeof(RsslBuffer*) * 10);
	ASSERT_NE((RsslBuffer**)NULL, pOriginalBufList);

	/* Get all buffer from the pool */
	for (int i = 0; i < 10; i++)
	{
		pOriginalBufList[i] = rsslGetBuffer(pClientChnl, 100, RSSL_FALSE, &err);
	}

	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, 100, RSSL_FALSE, &err);

	EXPECT_EQ((RsslBuffer*)NULL, pBuf);
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "Error: 0016 rsslSocketGetBuffer() Cannot allocate memory of size 100 for buffer.") != NULL);

	/* Release buffer back to the pool */
	for (int i = 0; i < 10; i++)
	{
		RsslRet ret = rsslReleaseBuffer(pOriginalBufList[i], &err);

		ASSERT_EQ(RSSL_RET_SUCCESS, ret);
	}

	free(pOriginalBufList);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForGetBuffer_POwnBufferHolder_rsslrwf)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so
	 * the failure below is isolated to the rsslGetBuffer() call itself. */
	bool established = setupWebSocketChannelPair("15967", &err, false, false, false);
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	g_initMallocFailCount = 1; /* Let the rsslBufferImpl allocation succeed; fail on pOwnBufferHolder. */
	rsslMallocFunc = countingMallocFailAtN;

	/* Request a buffer larger than maxFragmentSize to force the fragmented/chained
	 * message path, which allocates rsslBufImpl->pOwnBufferHolder. */
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, chnlInfo.maxFragmentSize + 100, RSSL_FALSE, &err);

	EXPECT_EQ((RsslBuffer*)NULL, pBuf);
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, " Error: 0016 rsslSocketGetBuffer() Cannot allocate memory of size") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForWrite_CompressedBufferData_ZLIB)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so the
	 * failure below is isolated to the rsslWrite() call itself. */
	bool established = setupWebSocketChannelPair("15968", &err, false, false, false, "tr_json2", RSSL_COMP_ZLIB, 6);
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	/* Request a buffer larger than maxFragmentSize to force the fragmented/chained
	 * message write path, which compresses the first fragment into
	 * rsslBufImpl->compressedBuffer.data. */
	RsslUInt32 msgSize = chnlInfo.maxFragmentSize + 100;
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, msgSize, RSSL_FALSE, &err);
	ASSERT_NE((RsslBuffer*)NULL, pBuf) << "Failed to get buffer: " << err.text;

	memset(pBuf->data, 'a', msgSize);
	pBuf->length = msgSize;

	g_initMallocInvokeCount = 0;
	g_initMallocFailCount = 1; /* Fail on the very first malloc() call within rsslWrite(). */
	rsslMallocFunc = countingMallocFailAtN;

	RsslWriteInArgs writeInArgs = RSSL_INIT_WRITE_IN_ARGS;
	RsslWriteOutArgs writeOutArgs = RSSL_INIT_WRITE_OUT_ARGS;
	RsslRet ret = rsslWriteEx(pClientChnl, pBuf, &writeInArgs, &writeOutArgs, &err);

	rsslMallocFunc = _originalMallocFunc;

	EXPECT_EQ(RSSL_RET_FAILURE, ret);
	ASSERT_TRUE(strstr(err.text, "Error: 0016 rsslWebSocketWrite() Cannot allocate memory of size 6498 for compressed buffer.") != NULL)
		<< "Actual error text: " << err.text;
}

static RsslRet driveServerReadUntilDone(RsslChannel* pServerChnl, RsslError* pError, int maxIterations = 500)
{
	RsslRet ret = RSSL_RET_FAILURE;
	for (int i = 0; i < maxIterations; ++i)
	{
		RsslReadInArgs readInArgs = RSSL_INIT_READ_IN_ARGS;
		RsslReadOutArgs readOutArgs = RSSL_INIT_READ_OUT_ARGS;	
		RsslBuffer* pBuf = rsslReadEx(pServerChnl, &readInArgs, &readOutArgs, &ret, pError);

		if (pBuf != NULL)
			return RSSL_RET_SUCCESS;

		if (ret == RSSL_RET_READ_WOULD_BLOCK)
		{
			time_sleep(5);
			continue;
		}

		if (ret < RSSL_RET_SUCCESS)
			return ret;
	}
	return ret;
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocate_CheckSizeAndRealloc_ReassemblyBuffer_tr_json2)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so the
	 * failure below is isolated to the server-side rsslRead() call(s) that
	 * trigger checkSizeAndRealloc() for wsSess->reassemblyBuffer growth. */

	bool established = setupWebSocketChannelPair("15969", &err, false, false, false, "tr_json2");
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	/* Build a fragmented message on the client side large enough to require
	 * the server to reassemble multiple fragments (forcing reassemblyBuffer
	 * growth via checkSizeAndRealloc()). */
	RsslUInt32 msgSize = (chnlInfo.maxFragmentSize * 10) + 500;
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, msgSize, RSSL_FALSE, &err);
	ASSERT_NE((RsslBuffer*)NULL, pBuf) << "Failed to get buffer: " << err.text;

	memset(pBuf->data, 'b', msgSize);
	pBuf->length = msgSize;

	RsslWriteInArgs writeInArgs = RSSL_INIT_WRITE_IN_ARGS;
	RsslWriteOutArgs writeOutArgs = RSSL_INIT_WRITE_OUT_ARGS;
	RsslRet writeRet = rsslWriteEx(pClientChnl, pBuf, &writeInArgs, &writeOutArgs, &err);
	ASSERT_TRUE(writeRet >= RSSL_RET_SUCCESS || writeRet == RSSL_RET_WRITE_CALL_AGAIN)
		<< "rsslWrite() failed unexpectedly: " << err.text;

	/* Flush any remaining fragments and drive both channels so the bytes
	 * actually make it onto the wire before the allocator is overridden. */
	for (int i = 0; i < 50 && writeRet > RSSL_RET_SUCCESS; ++i)
	{
		writeRet = rsslFlush(pClientChnl, &err);
		time_sleep(5);
	}

	g_initMallocFailCount = 1; /* Fail on the very first malloc() call during server-side read/reassembly. */
	rsslMallocFunc = countingMallocFailAtN;

	RsslRet readRet = driveServerReadUntilDone(pServerChnl, &err);

	EXPECT_LT(readRet, RSSL_RET_SUCCESS) << "Expected server-side read to fail due to simulated allocation failure";
	EXPECT_TRUE(strstr(err.text, "Error 1001: Failed to resize for reassemblyBuffer while processing the last WS_CONT frame") != NULL)
		<< "Actual error text: " << err.text;
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocate_DoubleSizeAndRealloc_ReassemblyBuffer_tr_json2_ZLIB)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so the
	 * failure below is isolated to the server-side rsslRead() call(s) that
	 * trigger doubleSizeAndRealloc() for wsSess->reassemblyBuffer growth
	 * (i.e. once the buffer's maxLength must be doubled beyond a single
	 * checkSizeAndRealloc() pass to accommodate a very large fragmented
	 * message). */
	bool established = setupWebSocketChannelPair("15970", &err, false, false, false, "tr_json2", RSSL_COMP_ZLIB, 1);
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	/* Use a much larger multi-fragment message to drive multiple reassembly
	 * buffer growth passes on the server (checkSizeAndRealloc() followed by
	 * doubleSizeAndRealloc() as more fragments arrive). */
	RsslUInt32 msgSize = (chnlInfo.maxFragmentSize * 30) + 500;
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, msgSize, RSSL_FALSE, &err);
	ASSERT_NE((RsslBuffer*)NULL, pBuf) << "Failed to get buffer: " << err.text;

	memset(pBuf->data, 'c', msgSize);
	pBuf->length = msgSize;

	RsslWriteInArgs writeInArgs = RSSL_INIT_WRITE_IN_ARGS;
	RsslWriteOutArgs writeOutArgs = RSSL_INIT_WRITE_OUT_ARGS;
	RsslRet writeRet = rsslWriteEx(pClientChnl, pBuf, &writeInArgs, &writeOutArgs, &err);
	ASSERT_TRUE(writeRet >= RSSL_RET_SUCCESS || writeRet == RSSL_RET_WRITE_CALL_AGAIN)
		<< "rsslWrite() failed unexpectedly: " << err.text;

	for (int i = 0; i < 100 && writeRet > RSSL_RET_SUCCESS; ++i)
	{
		writeRet = rsslFlush(pClientChnl, &err);
		time_sleep(5);
	}

	g_initMallocInvokeCount = 0;
	g_initMallocFailCount = 2; /* Let the first growth (checkSizeAndRealloc) succeed; fail on the next allocation used by doubleSizeAndRealloc(). */
	rsslMallocFunc = countingMallocFailAtN;

	RsslRet readRet = driveServerReadUntilDone(pServerChnl, &err, 1000);

	rsslMallocFunc = _originalMallocFunc;

	EXPECT_LT(readRet, RSSL_RET_SUCCESS) << "Expected server-side read to fail due to simulated allocation failure";
	EXPECT_TRUE(strstr(err.text, "Error 1001: Resizing the reassembly buffer failed for WS frame in reassembly") != NULL)
		<< "Actual error text: " << err.text;
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForServerToAllocateAssemblyBufferData_rsslrwf)
{
	RsslError err;

	/* Establish the channel pair using the default allocator first, so the
	 * failure below is isolated to the server-side rsslRead() call that
	 * allocates rsslAssemblyBuf->buffer.data for the first fragment of a
	 * fragmented rssl.rwf message. */
	bool established = setupWebSocketChannelPair("15971", &err, false, false, false, "rssl.rwf");
	ASSERT_TRUE(established) << "Failed to establish a connection with the server: " << err.text;

	RsslChannelInfo chnlInfo;
	ASSERT_EQ(RSSL_RET_SUCCESS, rsslGetChannelInfo(pClientChnl, &chnlInfo, &err));

	/* Request a buffer larger than maxFragmentSize to force the fragmented/chained
	 * message path on the client, so the server has to reassemble it upon read,
	 * allocating rsslAssemblyBuf and rsslAssemblyBuf->buffer.data. */
	RsslUInt32 msgSize = chnlInfo.maxFragmentSize + 500;
	RsslBuffer* pBuf = rsslGetBuffer(pClientChnl, msgSize, RSSL_FALSE, &err);
	ASSERT_NE((RsslBuffer*)NULL, pBuf) << "Failed to get buffer: " << err.text;

	memset(pBuf->data, 'd', msgSize);
	pBuf->length = msgSize;

	RsslWriteInArgs writeInArgs = RSSL_INIT_WRITE_IN_ARGS;
	RsslWriteOutArgs writeOutArgs = RSSL_INIT_WRITE_OUT_ARGS;
	RsslRet writeRet = rsslWriteEx(pClientChnl, pBuf, &writeInArgs, &writeOutArgs, &err);
	ASSERT_TRUE(writeRet >= RSSL_RET_SUCCESS || writeRet == RSSL_RET_WRITE_CALL_AGAIN)
		<< "rsslWrite() failed unexpectedly: " << err.text;

	/* Flush any remaining fragments and drive both channels so the bytes
	 * actually make it onto the wire before the allocator is overridden. */
	for (int i = 0; i < 50 && writeRet > RSSL_RET_SUCCESS; ++i)
	{
		writeRet = rsslFlush(pClientChnl, &err);
		time_sleep(5);
	}

	/* Let the first malloc() (allocating the rsslAssemblyBuffer struct itself)
	 * succeed, and fail on the second malloc() call, which is the
	 * rsslAssemblyBuf->buffer.data allocation targeted by this test. */
	g_initMallocFailCount = 2;
	rsslMallocFunc = countingMallocFailAtN;

	RsslRet readRet = driveServerReadUntilDone(pServerChnl, &err);

	EXPECT_LT(readRet, RSSL_RET_SUCCESS) << "Expected server-side read to fail due to simulated allocation failure";
	ASSERT_EQ(RSSL_RET_BUFFER_NO_BUFFERS, err.rsslErrorId);
	EXPECT_TRUE(strstr(err.text, "Error: 0005 rsslSocketRead() Cannot allocate memory of size") != NULL
		&& strstr(err.text, "for read assembly buffer.") != NULL)
		<< "Actual error text: " << err.text;
}

#if defined(_WIN32)
TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateChannelInfoByIpcGetSocketRow)
{
	g_initMallocFailCount = 124;
	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15956", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "ipcGetSocketRow() Error: 1001 Could not allocate memory for the Channel Info.") != NULL);
}

TEST_F(WebSocketAllocFailureTests, AllocationFailurePartwayForClientToAllocateTCPTableByIpcGetSocketRow)
{
	g_initMallocFailCount = 125;
	rsslMallocFunc = countingMallocFailAtN;

	RsslError err;
	bool established = setupWebSocketChannelPair("15957", &err);

	EXPECT_FALSE(established) << "Failed to initialize a client channel.";
	ASSERT_EQ(RSSL_RET_FAILURE, err.rsslErrorId);
	ASSERT_TRUE(strstr(err.text, "ipcGetSocketRow() Error: 1001 Could not allocate memory for the TCP Table.") != NULL);
}
#endif

#if defined(_WIN32)
TEST_F(ServerStartStopTests, ServerSHMemStartStop100Test)
{
	RsslError err;
	const int NumConfigs = 100;
	const int basePortIndex = 15500;
	RsslServer* server[NumConfigs];
	TUServerConfig serverConfig[NumConfigs];
	int i;
	RsslRet ret;

	rsslServerCountersInfo* pServerCountersInfo;

	// Run Server a shared memory connection
	_testConnectionType = RSSL_CONN_TYPE_UNIDIR_SHMEM;

	rsslInitialize(RSSL_LOCK_GLOBAL_AND_CHANNEL, &err);

	// Run the first 10 servers
	// Instances for the first 10 servers have already created and pushed into queues:
	// rsslServerImpl -> FreeServerList
	for (i = 0; i < 10; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		snprintf(serverConfig[i].serverKey, sizeof(serverConfig[i].serverKey), "localhost.key");
		snprintf(serverConfig[i].serverCert, sizeof(serverConfig[i].serverCert), "localhost.crt");
		snprintf(serverConfig[i].cipherSuite, sizeof(serverConfig[i].cipherSuite), "%s", "");
		snprintf(serverConfig[i].cipherSuite_TLSV1_3, sizeof(serverConfig[i].cipherSuite_TLSV1_3), "%s", "");

		server[i] = NULL;
		server[i] = bindRsslServer(&(serverConfig[i]));
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed!";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 1 .. 10
		// count of free list should be: 9 .. 0
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ((10 - (i + 1)), pServerCountersInfo->countOfFreeServerList);
	}

	// All the next instances (more than 10) are not allocated now
	// and will create when a server run
	for (i = 10; i < NumConfigs; ++i)
	{
		clearTUServerConfig(&serverConfig[i]);
		serverConfig[i].blocking = _testBlockingIO;
		serverConfig[i].connType = _testConnectionType;
		snprintf(serverConfig[i].portNo, sizeof(serverConfig[i].portNo), "%d", (basePortIndex + i));

		snprintf(serverConfig[i].serverKey, sizeof(serverConfig[i].serverKey), "localhost.key");
		snprintf(serverConfig[i].serverCert, sizeof(serverConfig[i].serverCert), "localhost.crt");
		snprintf(serverConfig[i].cipherSuite, sizeof(serverConfig[i].cipherSuite), "%s", "");
		snprintf(serverConfig[i].cipherSuite_TLSV1_3, sizeof(serverConfig[i].cipherSuite_TLSV1_3), "%s", "");

		server[i] = NULL;
		server[i] = bindRsslServer(&(serverConfig[i]));
		ASSERT_NE(server[i], (RsslServer*)NULL) << "Server creation failed!";

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: 11 .. NumConfigs
		// count of free list should be: 0
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ(0, pServerCountersInfo->countOfFreeServerList);
	}

	RsslUInt32 numCallsOfShmTransDestroy0 = pServerCountersInfo->numberCallsOfShmTransDestroy;

	// Verify close server
	for (i = 0; i < NumConfigs; ++i)
	{
		ret = rsslCloseServer(server[i], &err);
		EXPECT_EQ(RSSL_RET_SUCCESS, ret);

		pServerCountersInfo = rsslGetServerCountersInfo(server[i]);

		// count of active list should be: (NumConfigs-1) .. 0
		// count of free list should be: 1 .. NumConfigs
		EXPECT_EQ((NumConfigs - (i + 1)), pServerCountersInfo->countOfActiveServerList);
		EXPECT_EQ((i + 1), pServerCountersInfo->countOfFreeServerList);

		EXPECT_EQ(numCallsOfShmTransDestroy0 + (i + 1), pServerCountersInfo->numberCallsOfShmTransDestroy);
	}
}
#endif
