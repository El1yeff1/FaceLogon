#pragma once

// NTSTATUS codes. win_pre.h defines WIN32_NO_STATUS so windows.h does not
// pull them in; ntstatus.h must then be included with the macro cleared.

#include "win_pre.h"

#include <windows.h>

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif

#ifdef WIN32_NO_STATUS
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#define WIN32_NO_STATUS
#else
#include <ntstatus.h>
#endif
