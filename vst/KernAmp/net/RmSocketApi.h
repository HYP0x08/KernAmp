// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The platform's socket API (BSD headers or Winsock 2) plus net/RmSocket.h, for .cpp files that call
// socket() / bind() / recvfrom() ... themselves: RmServer.cpp, RmSocket.cpp, tests. Include it FIRST in
// those files (winsock2.h must come before any windows.h). Never include it from a header: see
// RmSocket.h. Portable call sites cast buffers to char* and option values to const char* (Winsock's
// types; BSD takes void*, so the casts change nothing there) and compare handles with kNoSocket.
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <type_traits>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "net/RmSocket.h"

#ifdef _WIN32
static_assert(std::is_same<kernamp::rmnet::SocketHandle, SOCKET>::value, "SocketHandle must be SOCKET");
static_assert(kernamp::rmnet::kNoSocket == INVALID_SOCKET, "kNoSocket must be INVALID_SOCKET");
#endif
