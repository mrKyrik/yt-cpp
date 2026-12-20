#pragma once

// Windows headers must be included in this order so winsock2.h precedes windows.h.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <objbase.h>
#include <wingdi.h>
#include <mmsystem.h>
#include <conio.h>
