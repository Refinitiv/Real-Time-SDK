/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2018-2019,2023-2025 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "watchlistTestFramework.h"
#include "gtest/gtest.h"
#include "rtr/rsslDateTime.h"

#include <stdio.h>
#include <signal.h>

RsslBuffer g_userName;
RsslBuffer g_password;
RsslBuffer g_clientId; // For OAuth V2 only
RsslBuffer g_clientSecret; // For OAuth V2 only

RsslBuffer g_proxyHost;
RsslBuffer g_proxyPort;

RsslBool g_signalShutdown = RSSL_FALSE;

// Skip tests until the resumeTestId is reached
// Usefull for long running test suites to resume from a specific test after interruption
static int resumeTestId = 0;

static void signal_handler(int sig)
{
	g_signalShutdown = RSSL_TRUE;
}

// Skips tests not yet started after Ctrl+C, allowing the active test
// to finish and leak checks to run on exit.
class CtrlCShutdownListener : public ::testing::EmptyTestEventListener
{
public:
	void OnTestStart(const ::testing::TestInfo&) override
	{
		if (g_signalShutdown)
			GTEST_SKIP() << "Skipping test after Ctrl+C";
	}
};

// Print test progress when each test starts.
class TestProgressListener : public ::testing::EmptyTestEventListener
{
public:
	TestProgressListener() : _totalTests(0), _startedTests(0), _failedTests(0) {}

	void OnTestIterationStart(const ::testing::UnitTest& unitTest, int) override
	{
		_totalTests = unitTest.test_to_run_count();
		_startedTests = 0;
	}

	void OnTestStart(const ::testing::TestInfo& testInfo) override
	{
		++_startedTests;
		if (_totalTests > 0)
		{
			RsslDateTime currentTime;
			char timeText[12] = "--:--:--";
			if (rsslDateTimeLocalTime(&currentTime) == RSSL_RET_SUCCESS)
				snprintf(timeText, sizeof(timeText), "%02u:%02u:%02u",
					(unsigned int)currentTime.time.hour,
					(unsigned int)currentTime.time.minute,
					(unsigned int)currentTime.time.second);

			printf("[%s] Test progress: %d%% (%d/%d) failed:%d skipped:%d ...\n", timeText,
				_startedTests * 100 / _totalTests, _startedTests, _totalTests,
				_failedTests,
				::testing::UnitTest::GetInstance()->skipped_test_count());
			fflush(stdout);
		}

		// Skip tests until the resumeTestId is reached
		if (resumeTestId > 0 && _startedTests < resumeTestId)
		{
			GTEST_SKIP() << "Skipping test until resumeTestId is reached";
		}
	}

	void OnTestEnd(const ::testing::TestInfo& testInfo) override
	{
		if (testInfo.result()->Failed())
			++_failedTests;
	}

private:
	int _totalTests;
	int _startedTests;
	// Cumulative across --gtest_repeat iterations
	int _failedTests;
};

// Application options, shown above GoogleTest's help text.
static void printAppHelp()
{
	printf("\nApplication Options:\n"
		"  -sig\n      Ctrl+C skips the remaining tests and still runs the leak checks on exit.\n"
		"  -resume <testId>\n      Skip tests until the test with the given 1-based number is reached.\n"
		"\n");
}

int main(int argc, char* argv[])
{
	int i = 1;
	int ret = 0;
	RsslBool useSignalHandler = RSSL_FALSE;

	// Matches the forms GoogleTest treats as help, so its text follows ours.
	for (int j = 1; j < argc; j++)
	{
		if (0 == strcmp("--help", argv[j]) || 0 == strcmp("-help", argv[j]))
		{
			printAppHelp();
			break;
		}
	}

	rsslClearBuffer(&g_userName);
	rsslClearBuffer(&g_password);
	rsslClearBuffer(&g_clientId);
	rsslClearBuffer(&g_clientSecret);

	rsslClearBuffer(&g_proxyHost);
	rsslClearBuffer(&g_proxyPort);

	for(; i < argc; i++)
	{
		if(0 == strcmp("-uname", argv[i]))
		{
			if (++i == argc)
				break;
			g_userName.data = argv[i];
			g_userName.length = (RsslUInt32)strlen(g_userName.data);
		}
		else if (0 == strcmp("-passwd", argv[i]))
		{
			if (++i == argc)
				break;
			g_password.data = argv[i];
			g_password.length = (RsslUInt32)strlen(g_password.data);
		}
		else if (0 == strcmp("-ph", argv[i]))
		{
			if (++i == argc)
				break;
			g_proxyHost.data = argv[i];
			g_proxyHost.length = (RsslUInt32)strlen(g_proxyHost.data);
		}
		else if (0 == strcmp("-pp", argv[i]))
		{
			if (++i == argc)
				break;
			g_proxyPort.data = argv[i];
			g_proxyPort.length = (RsslUInt32)strlen(g_proxyPort.data);
		}
		else if (0 == strcmp("-clientId", argv[i]))
		{
			if (++i == argc)
				break;
			g_clientId.data = argv[i];
			g_clientId.length = (RsslUInt32)strlen(g_clientId.data);
		}
		else if (0 == strcmp("-clientSecret", argv[i]))
		{
			if (++i == argc)
				break;
			g_clientSecret.data = argv[i];
			g_clientSecret.length = (RsslUInt32)strlen(g_clientSecret.data);
		}
		else if (0 == strcmp("-sig", argv[i]))
		{
			useSignalHandler = RSSL_TRUE;
		}
		else if (0 == strcmp("-resume", argv[i]))
		{
			if (++i == argc)
				break;
			resumeTestId = atoi(argv[i]);
		}
	}

	if (useSignalHandler)
	{
		// Usefull to stop test execution but still have the sanitizers check report (especially for memory leaks)
		signal(SIGINT, signal_handler);
	}
    
	wtfClearGlobalConfig();
	
	try {
		::testing::InitGoogleTest(&argc, argv);

		/* Skipping the test cases for ReactorSessionMgntTest when a user credential isn't available */
		if ((g_userName.length == 0) || (g_password.length == 0))
			testing::GTEST_FLAG(filter) += ":-*ReactorSessionMgntTest*:*ReactorQueryServiceDiscoveryTest*";

		::testing::UnitTest::GetInstance()->listeners().Append(new CtrlCShutdownListener());
		::testing::UnitTest::GetInstance()->listeners().Append(new TestProgressListener());

		ret = RUN_ALL_TESTS();
	} catch (const std::exception& e) {
		std::cout << "GoogleTest failed: %s\n" << e.what() << std::endl;
		return 1;
	} catch (...) {
		std::cout << "GoogleTest failed: unknown error\n" << std::endl;
		return 1;
	}
	return ret;
}
