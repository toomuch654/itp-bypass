#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include "config.h"

namespace {

struct alignas(16) SsoString {
    char buf[16];
    std::uint64_t size;
    std::uint64_t res;
};

static_assert(sizeof(SsoString) == 32, "");

const SsoString g_payload = { { '{', '}', '\0' }, 2, 15 };

std::uintptr_t g_target = 0;
PVOID g_veh = nullptr;
HANDLE g_worker = nullptr;
HANDLE g_ready_event = nullptr;
std::atomic<bool> g_running{ false };

struct PeInfo {
    const IMAGE_SECTION_HEADER* sections = nullptr;
    WORD count = 0;
    bool valid = false;
};

PeInfo ReadPe(std::uintptr_t base) {
    PeInfo info;
    if (!base) return info;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return info;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return info;
    info.sections = IMAGE_FIRST_SECTION(nt);
    info.count = nt->FileHeader.NumberOfSections;
    info.valid = true;
    return info;
}

// Keeps raw scans from faulting on a sparse or uncommitted section page.
bool RangeReadable(std::uintptr_t addr, std::size_t size) {
    if (!addr || !size) return false;
    std::uintptr_t cur = addr;
    const std::uintptr_t end = addr + size;
    if (end < cur) return false;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & PAGE_GUARD) return false;
        const DWORD prot = mbi.Protect & 0xFF;
        if (prot == PAGE_NOACCESS || prot == 0) return false;
        const std::uintptr_t next = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= cur) return false;
        cur = next;
    }
    return true;
}

bool SafeCheckSite(std::uintptr_t addr) {
    if (!RangeReadable(addr, 16)) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(addr);
    return std::memcmp(p, kExpectedBytes, sizeof(kExpectedBytes)) == 0 && p[15] == kExpectedCallOpcode;
}

// 46-byte block: lea rdx,[reg+disp]; lea rcx,[rsp+disp]; call; mov rdx,rax;
// lea rcx,[rsp+disp]; call; mov rbx,rax; lea rdx,[rip+disp] -> GameJoinContext.
bool MatchesHookBlock(const unsigned char* p, const unsigned char* end, std::uintptr_t literal) {
    if (p + 46 > end) return false;
    if ((p[0] != 0x48 && p[0] != 0x49) || p[1] != 0x8D || (p[2] & 0xF8) != 0x90) return false;
    if (p[7] != 0x48 || p[8] != 0x8D || p[9] != 0x8C || p[10] != 0x24) return false;
    if (p[15] != 0xE8) return false;
    if (p[20] != 0x48 || p[21] != 0x8B || p[22] != 0xD0) return false;
    if (p[23] != 0x48 || p[24] != 0x8D || p[25] != 0x8C || p[26] != 0x24) return false;
    if (p[31] != 0xE8) return false;
    if (p[36] != 0x48 || p[37] != 0x8B || p[38] != 0xD8) return false;
    if (p[39] != 0x48 || p[40] != 0x8D || p[41] != 0x15) return false;
    std::int32_t disp = 0;
    std::memcpy(&disp, p + 42, sizeof(disp));
    return reinterpret_cast<std::uintptr_t>(p) + 39 + 7 + static_cast<std::intptr_t>(disp) == literal;
}

bool IsHookStart(const unsigned char* q, const unsigned char* limit) {
    if (q + 16 > limit) return false;
    if ((q[0] != 0x48 && q[0] != 0x49) || q[1] != 0x8D || (q[2] & 0xF8) != 0x90) return false;
    if (q[7] != 0x48 || q[8] != 0x8D || q[9] != 0x8C || q[10] != 0x24) return false;
    return q[15] == 0xE8;
}

std::uintptr_t FindLiteralInImage(const PeInfo& pe, std::uintptr_t base, const char* needle, std::size_t len) {
    for (WORD i = 0; i < pe.count; ++i) {
        const IMAGE_SECTION_HEADER& s = pe.sections[i];
        // String literals never live in executable sections; skip them to keep the scan short.
        if (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        const std::size_t sz = s.Misc.VirtualSize;
        if (sz < len) continue;
        const std::uintptr_t addr = base + s.VirtualAddress;
        if (!RangeReadable(addr, sz)) continue;
        const auto* p = reinterpret_cast<const unsigned char*>(addr);
        for (std::size_t off = 0; off + len <= sz; ++off) {
            if (p[off] == static_cast<unsigned char>(needle[0]) &&
                std::memcmp(p + off, needle, len) == 0) {
                return addr + off;
            }
        }
    }
    return 0;
}

std::uintptr_t ScanLegacy(const PeInfo& pe, std::uintptr_t base) {
    for (WORD i = 0; i < pe.count; ++i) {
        const IMAGE_SECTION_HEADER& s = pe.sections[i];
        if (std::memcmp(s.Name, ".text", 5) != 0) continue;
        const std::size_t sz = s.Misc.VirtualSize;
        const std::uintptr_t addr = base + s.VirtualAddress;
        if (!RangeReadable(addr, sz)) continue;
        const auto* p = reinterpret_cast<const unsigned char*>(addr);
        for (std::size_t off = 0; off + 16 <= sz; ++off) {
            if (p[off] == kExpectedBytes[0] && p[off + 15] == kExpectedCallOpcode &&
                std::memcmp(p + off, kExpectedBytes, sizeof(kExpectedBytes)) == 0) {
                return addr + off;
            }
        }
    }
    return 0;
}

std::uintptr_t ResolveTarget(std::uintptr_t base) {
    const PeInfo pe = ReadPe(base);
    if (!pe.valid) return 0;

    const std::uintptr_t literal = FindLiteralInImage(pe, base, kJoinContextKey, sizeof(kJoinContextKey));

    if (literal) {
        for (WORD i = 0; i < pe.count; ++i) {
            const IMAGE_SECTION_HEADER& s = pe.sections[i];
            if (std::memcmp(s.Name, ".text", 5) != 0) continue;
            const std::size_t sz = s.Misc.VirtualSize;
            const std::uintptr_t addr = base + s.VirtualAddress;
            if (sz <= 0x100 || !RangeReadable(addr, sz)) break;
            const auto* begin = reinterpret_cast<const unsigned char*>(addr);
            const auto* end = begin + sz;

            // Preferred: exact block whose trailing lea rdx,[rip+disp] points at GameJoinContext.
            for (const unsigned char* p = begin; p + 46 <= end; ++p) {
                if ((p[0] != 0x48 && p[0] != 0x49) || p[1] != 0x8D || (p[2] & 0xF8) != 0x90) continue;
                if (MatchesHookBlock(p, end, literal)) {
                    return reinterpret_cast<std::uintptr_t>(p);
                }
            }

            // Looser: find the xref to the literal, walk back to the nearest matching lea/call block.
            for (const unsigned char* p = begin; p + 7 <= end; ++p) {
                if (!((p[0] == 0x48 || p[0] == 0x4C) && p[1] == 0x8D && p[2] == 0x15)) continue;
                std::int32_t disp = 0;
                std::memcpy(&disp, p + 3, sizeof(disp));
                if (reinterpret_cast<std::uintptr_t>(p) + 7 + static_cast<std::intptr_t>(disp) != literal) continue;
                const std::size_t maxBack = p - begin < 0x100 ? static_cast<std::size_t>(p - begin) : 0x100u;
                for (std::size_t k = 7; k <= maxBack; ++k) {
                    const unsigned char* q = p - k;
                    if (IsHookStart(q, p)) return reinterpret_cast<std::uintptr_t>(q);
                }
            }
            break;
        }
    }

    // Legacy fallbacks: last verified static RVA, then the raw expected-byte scan.
    const std::uintptr_t direct = base + kHookRva;
    if (SafeCheckSite(direct)) return direct;
    const std::uintptr_t scanned = ScanLegacy(pe, base);
    if (scanned) return scanned;
    return 0;
}

void SyncDr0(std::uintptr_t target, bool arm) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId();
    const DWORD selfTid = GetCurrentThreadId();
    constexpr DWORD64 kDr0Mask = 1ULL | (0xFULL << 16);

    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == selfTid) continue;
            HANDLE ht = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
            if (!ht) continue;

            CONTEXT probe{};
            probe.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            bool needWrite = true;
            if (GetThreadContext(ht, &probe)) {
                const bool isArmed = (probe.Dr0 == target) && ((probe.Dr7 & kDr0Mask) == 1ULL);
                const bool isClear = (probe.Dr0 == 0) && ((probe.Dr7 & 1ULL) == 0ULL);
                if (arm ? isArmed : isClear) needWrite = false;
            }

            if (needWrite && SuspendThread(ht) != static_cast<DWORD>(-1)) {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(ht, &ctx)) {
                    if (arm) {
                        ctx.Dr0 = target;
                        ctx.Dr7 = (ctx.Dr7 & ~kDr0Mask) | 1ULL;
                    } else if (ctx.Dr0 == target) {
                        ctx.Dr0 = 0;
                        ctx.Dr7 &= ~kDr0Mask;
                    }
                    SetThreadContext(ht, &ctx);
                }
                ResumeThread(ht);
            }
            CloseHandle(ht);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
}

LONG NTAPI Handler(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    if (reinterpret_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionAddress) != g_target) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    CONTEXT* c = ep->ContextRecord;
    c->Dr6 &= ~1ULL;
    c->EFlags |= 0x10000u;
    c->Rdx = reinterpret_cast<DWORD64>(&g_payload);
    c->Rip += kSkipBytes;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void SignalReady() {
    const std::wstring name = std::wstring(kReadyEventPrefix) + std::to_wstring(GetCurrentProcessId());
    g_ready_event = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
    if (g_ready_event) SetEvent(g_ready_event);
}

DWORD WINAPI WorkerProc(LPVOID) {
    HMODULE mod = GetModuleHandleW(L"RobloxPlayerBeta.exe");
    if (!mod) mod = GetModuleHandleW(nullptr);
    if (!mod) return 0;

    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(mod);

    // Code pages can still be settling right after injection; retry until the site resolves.
    while (g_running.load(std::memory_order_relaxed) && !g_target) {
        g_target = ResolveTarget(base);
        if (!g_target) Sleep(500);
    }
    if (!g_target) return 0;

    g_veh = AddVectoredExceptionHandler(1, Handler);
    if (!g_veh) {
        g_target = 0;
        return 0;
    }

    SyncDr0(g_target, true);
    SignalReady();

    while (g_running.load(std::memory_order_relaxed)) {
        Sleep(kWatchdogMs);
        if (!g_running.load(std::memory_order_relaxed)) break;
        SyncDr0(g_target, true);
    }
    return 0;
}

}

extern "C" BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hMod);
        if (!g_running.exchange(true)) {
            g_worker = CreateThread(nullptr, 0, WorkerProc, nullptr, 0, nullptr);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        g_running.store(false, std::memory_order_relaxed);
        if (g_worker) {
            WaitForSingleObject(g_worker, 3000);
            CloseHandle(g_worker);
            g_worker = nullptr;
        }
        if (g_target) SyncDr0(g_target, false);
        if (g_veh) {
            RemoveVectoredExceptionHandler(g_veh);
            g_veh = nullptr;
        }
        if (g_ready_event) {
            CloseHandle(g_ready_event);
            g_ready_event = nullptr;
        }
    }
    return TRUE;
}
