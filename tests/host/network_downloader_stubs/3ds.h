#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>

using u8 = uint8_t;
using u64 = uint64_t;
using LightLock = int;

// The host test runs the downloader and its simulated reader on one thread.
inline void LightLock_Lock(LightLock *) {}
inline void LightLock_Unlock(LightLock *) {}
inline void threadExit(int) { std::abort(); }

constexpr u64 SYSCLOCK_ARM11 = 268111856;
u64 svcGetSystemTick();
