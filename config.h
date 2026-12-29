#pragma once
#include <cstdint>

// Last-resort static site (version-dd5930ab197f4590). The hook is normally located at
// runtime by scanning for the GameJoinContext join-map assignment, so patch updates
// need no edits here.
inline constexpr std::uint32_t kHookRva = 0x04CDC681u;
inline constexpr std::uint32_t kSkipBytes = 7u;
inline constexpr char kJoinContextKey[] = "GameJoinContext";
inline constexpr unsigned char kExpectedBytes[11] = {
    0x49, 0x8D, 0x95, 0xB0, 0x00, 0x00, 0x00,
    0x48, 0x8D, 0x8C, 0x24
};
inline constexpr unsigned char kExpectedCallOpcode = 0xE8;
inline constexpr wchar_t kReadyEventPrefix[] = L"Local\\itp_bypass_ready_";
inline constexpr std::uint32_t kWatchdogMs = 2000u;
inline constexpr std::uint32_t kLoaderPollMs = 1500u;
inline constexpr std::uint32_t kInjectDelayMs = 3000u;
inline constexpr std::uint32_t kReadyTimeoutMs = 4000u;
