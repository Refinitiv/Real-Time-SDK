/*|-----------------------------------------------------------------------------
 *|            This source code is provided under the Apache 2.0 license
 *|  and is provided AS IS with no warranty or guarantee of fit for purpose.
 *|                See the project's LICENSE.md for details.
 *|           Copyright (C) 2015,2019-2020,2024,2026 LSEG. All rights reserved.
 *|-----------------------------------------------------------------------------
 */

#include "ExceptionTranslator.h"

#include "OmmInvalidConfigurationExceptionImpl.h"
#include "OmmInvalidUsageExceptionImpl.h"
#include "OmmSystemExceptionImpl.h"
#include "OmmOutOfRangeExceptionImpl.h"
#include "OmmInvalidHandleExceptionImpl.h"
#include "OmmMemoryExhaustionExceptionImpl.h"
#include "OmmInaccessibleLogFileExceptionImpl.h"
#include "OmmUnsupportedDomainTypeExceptionImpl.h"
#include "OmmJsonConverterExceptionImpl.h"

using namespace refinitiv::ema::access;

void throwIueException( const EmaString& text, Int32 errorCode )
{
	OmmInvalidUsageExceptionImpl::throwException( text, errorCode );
}

void throwIueException( const char* text, Int32 errorCode )
{
	OmmInvalidUsageExceptionImpl::throwException( text, errorCode );
}

void throwIceException( const EmaString& text )
{
	OmmInvalidConfigurationExceptionImpl::throwException( text );
}

void throwOorException( const EmaString& text )
{
	OmmOutOfRangeExceptionImpl::throwException( text );
}

void throwSeException( Int64 code, void* address, const char* text )
{
	OmmSystemExceptionImpl::throwException( text, code, address );
}

void throwSeException( Int64 code, void* address, const EmaString& text )
{
	OmmSystemExceptionImpl::throwException( text, code, address );
}

void throwIheException( UInt64 handle, const EmaString& text )
{
	OmmInvalidHandleExceptionImpl::throwException( text, handle );
}

void throwIheException( UInt64 handle, const char* text )
{
	OmmInvalidHandleExceptionImpl::throwException( text, handle );
}

void throwMeeException( const char* text )
{
	OmmMemoryExhaustionExceptionImpl::throwException( text );
}

void throwLfiException( const EmaString& fileName, const EmaString& text )
{
	OmmInaccessibleLogFileExceptionImpl::throwException( fileName, text );
}

void throwDtuException( refinitiv::ema::access::UInt16 domainType , const refinitiv::ema::access::EmaString& text )
{
	OmmUnsupportedDomainTypeExceptionImpl::throwException( text, domainType );
}

void throwJConverterException(const char* text, Int32 errorCode,
	RsslReactorChannel* reactorChannel, ClientSession* clientSession, OmmProvider* provider)
{
	OmmJsonConverterExceptionImpl::throwException(text, errorCode, reactorChannel, clientSession, provider);
}

// Centralized exception handling for callbacks. This must be called only from within a catch
// block while an exception is actively being handled. It inspects and logs the active exception
// WITHOUT affecting it: like printf, it is a pure side-effect. It never rethrows and never
// consumes the active exception, so the caller may use a bare "throw;" afterwards to propagate
// it, or simply return to suppress it. Calling it without an active exception invokes
// std::terminate().
EmaString s_handleCallbackException(const char* callbackName)
{
	EmaString exceptionText;

	exceptionText.set("Unhandled callback exception caught in ")
		.append(callbackName)
		.append(". Exception details: ");

	// Recover the original exception type for logging only. The nested "throw;" rethrows the
	// currently handled exception so we can inspect its type; the nested catch blocks handle
	// that rethrow WITHOUT rethrowing again, leaving the outer active exception untouched.
	try
	{
		throw;
	}
	catch (const OmmException& exc)
	{
		exceptionText.append("OmmException type=").append(exc.getExceptionTypeAsString()).append(" text=").append(exc.getText());
	}
	catch (const std::exception& exc)
	{
		exceptionText.append("std::exception text=").append(exc.what());
	}
	catch (const char* text)
	{
		exceptionText.append("const char* exception text=").append(text);
	}
	catch (...)
	{
		exceptionText.append("Unknown exception");
	}

	return exceptionText;
}
