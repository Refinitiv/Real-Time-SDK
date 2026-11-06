/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2018-2021,2024-2025,2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "ErrorClientHandler.h"
#include "OmmBaseImplMap.h"
#include "OmmException.h"
#include "OmmInvalidUsageException.h"

using namespace refinitiv::ema::access;

#ifdef USING_POLL
int OmmCommonImpl::addFd( int fd, short events )
{
	if ( _eventFdsCount == _eventFdsCapacity )
	{
		_eventFdsCapacity *= 2;
		pollfd* tmp( new pollfd[ _eventFdsCapacity ] );
		for ( nfds_t i = 0; i < _eventFdsCount; ++i )
			tmp[ i ] = _eventFds[ i ];
		delete [] _eventFds;
		_eventFds = tmp;
	}
	_eventFds[ _eventFdsCount ].fd = fd;
	_eventFds[ _eventFdsCount ].events = events;
	return _eventFdsCount++;
}

void OmmCommonImpl::removeFd( int fd )
{
  _pipeReadEventFdsIdx = -1;

  nfds_t i;
  for (i = 0; i < _eventFdsCount; ++i)
	if (_eventFds[i].fd == fd)
	  break;

  if (i == _eventFdsCount)		// did not find the fd in the list
	return;
  else if (i == _eventFdsCount - 1) { // removed last item
	--_eventFdsCount;
	return;
  }

  --_eventFdsCount;
  for (; i < _eventFdsCount; ++i)
	_eventFds[i] = _eventFds[i+1];
}

void OmmCommonImpl::removeAllFd()
{
	_pipeReadEventFdsIdx = -1;
	_eventFdsCount = 0;
}
#endif

void OmmCommonImpl::handleCallbackException(const char* callbackName)
{
	EmaString exceptionText = s_handleCallbackException(callbackName);

	// Log the exception text to the OmmLoggerClient
	if (hasLoggerClient())
		getOmmLoggerClient().log(getInstanceName(), OmmLoggerClient::ErrorEnum, exceptionText);

	// Notify the error client handler if it exists
	if (hasErrorClientHandler())
	{
		try
		{
			getErrorClientHandler().onInvalidUsage(exceptionText, OmmInvalidUsageException::FailureEnum);
		}
		catch (...)
		{
			// If the error client handler throws an exception, log it to the OmmLoggerClient
			exceptionText = s_handleCallbackException(EmaString("handleCallbackException.ErrorClientHandler::onInvalidUsage").c_str());
			if (hasLoggerClient())
				getOmmLoggerClient().log(getInstanceName(), OmmLoggerClient::ErrorEnum, exceptionText);
		}
	}

	// Remember that a callback exception has occurred
	_callbackExceptionOccurred = true;
	
	// Exit dispatch loop
	setAtExit();
}
