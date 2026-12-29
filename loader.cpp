#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "config.h"

namespace {

constexpr wchar_t kWindowClass[] = L"ItpBypassWindow";
constexpr wchar_t kWindowTitle[] = L"ITP BYPASS";
constexpr UINT WM_STATUS_UPDATE = WM_APP + 1;

constexpr int kIdPayload = 101;
constexpr int kIdIcon = 1;

// Logical layout at 96 DPI; S() scales everything by the monitor DPI.
constexpr int kLogicalW = 420;
constexpr int kLogicalH = 280;
constexpr int kCornerRadius = 18;

// ITP signature palette: deep navy shell, cold cyan accent, steel-blue text.
constexpr COLORREF kBgTop = RGB(15, 28, 49);
constexpr COLORREF kBgBottom = RGB(7, 12, 21);
constexpr COLORREF kBorder = RGB(38, 70, 104);
constexpr COLORREF kText = RGB(232, 242, 255);
constexpr COLORREF kSub = RGB(128, 156, 188);
constexpr COLORREF kFaint = RGB(78, 102, 132);
constexpr COLORREF kAccent = RGB(68, 226, 255);
constexpr COLORREF kAccentHot = RGB(112, 244, 255);
constexpr COLORREF kTrackOff = RGB(21, 34, 52);
constexpr COLORREF kKnobOn = RGB(4, 16, 26);
constexpr COLORREF kKnobOff = RGB(96, 126, 160);
constexpr COLORREF kCloseHover = RGB(16, 42, 68);
constexpr COLORREF kGood = RGB(112, 240, 218);
constexpr COLORREF kBad = RGB(255, 120, 140);
constexpr COLORREF kIdle = RGB(96, 126, 160);

float g_scale = 1.0f;
int S(int v) { return static_cast<int>(v * g_scale + 0.5f); }

struct StatusState {
    std::mutex m;
    std::wstring head = L"Bypass disabled";
    std::wstring detail = L"Toggle to arm";
    COLORREF dot = kIdle;
};

StatusState g_status;
std::atomic<bool> g_armed{ false };
std::atomic<bool> g_stop{ true };
std::atomic<std::uint64_t> g_hits{ 0 };
std::thread g_worker;
HWND g_hwnd = nullptr;
int g_clientW = 0;
int g_clientH = 0;

RECT g_toggleRect{};
RECT g_closeRect{};
RECT g_hitsRect{};
float g_knob = 0.0f;

struct LogCursor {
    std::uint64_t fileId = 0;
    std::uint64_t offset = 0;
};

constexpr char kJoinMarker[] = "! Joining game ";
constexpr std::size_t kJoinMarkerLen = sizeof(kJoinMarker) - 1;
constexpr DWORD kLogPollMs = 400;

// Loaded hook images keep their temp file open until the target exits, so the
// loader sweeps leftovers from earlier runs on each arm.
void CleanupStalePayloads() {
    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempDir);
    if (!len || len >= MAX_PATH) return;
    const std::wstring pattern = std::wstring(tempDir, len) + L"itp_*.tmp";
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring path = std::wstring(tempDir, len) + fd.cFileName;
        DeleteFileW(path.c_str());
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

// Worker-thread state: per-log read offsets, keyed by full path.
std::unordered_map<std::wstring, LogCursor> g_logs;
DWORD g_lastLogScan = 0;
bool g_animTarget = false;
bool g_closeHover = false;
bool g_tracking = false;

HFONT g_fontTitle = nullptr;
HFONT g_fontTag = nullptr;
HFONT g_fontHead = nullptr;
HFONT g_fontDetail = nullptr;
HFONT g_fontToggle = nullptr;

COLORREF Blend(COLORREF a, COLORREF b, float t) {
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    auto mix = [t](int x, int y) { return static_cast<int>(x + (y - x) * t + 0.5f); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
               mix(GetBValue(a), GetBValue(b)));
}

void SetStatus(const std::wstring& head, const std::wstring& detail, COLORREF dot) {
    {
        std::lock_guard<std::mutex> lk(g_status.m);
        g_status.head = head;
        g_status.detail = detail;
        g_status.dot = dot;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_STATUS_UPDATE, 0, 0);
}

bool IsProcessAlive(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

bool IsHookReady(DWORD pid) {
    const std::wstring name = std::wstring(kReadyEventPrefix) + std::to_wstring(pid);
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
    if (!h) return false;
    const bool ready = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ready;
}

std::wstring HitsFilePath() {
    wchar_t base[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring dir;
    if (len > 0 && len < MAX_PATH) {
        dir.assign(base, len);
    } else {
        const DWORD cur = GetCurrentDirectoryW(MAX_PATH, base);
        dir.assign(base, cur > 0 ? cur : 0);
    }
    dir += L"\\ITP_Bypass";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\hits.txt";
}

void SaveHits(std::uint64_t total) {
    const std::wstring path = HitsFilePath();
    const std::wstring temp = path + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    const std::string text = std::to_string(total);
    DWORD written = 0;
    const BOOL ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written,
                              nullptr) && written == text.size();
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);

    if (ok) {
        MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } else {
        DeleteFileW(temp.c_str());
    }
}

void SetHits(std::uint64_t total) {
    g_hits.store(total, std::memory_order_relaxed);
    SaveHits(total);
    if (g_hwnd) PostMessageW(g_hwnd, WM_STATUS_UPDATE, 0, 0);
}

std::wstring PlayerLogDir() {
    wchar_t base[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring dir;
    if (len > 0 && len < MAX_PATH) {
        dir.assign(base, len);
    } else {
        const DWORD cur = GetCurrentDirectoryW(MAX_PATH, base);
        dir.assign(base, cur > 0 ? cur : 0);
    }
    dir += L"\\Roblox\\logs";
    return dir;
}

// Reads new bytes from every Roblox player log and counts "! Joining game "
// lines. Prime mode records current EOFs so past joins are not re-counted.
std::uint64_t ScanPlayerLogs(bool prime) {
    const std::wstring dir = PlayerLogDir();
    const std::wstring pattern = dir + L"\\*_Player_*_last.log";
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;

    std::unordered_set<std::wstring> seen;
    std::uint64_t delta = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring path = dir + L"\\" + fd.cFileName;
        seen.insert(path);
        LogCursor& cur = g_logs[path];

        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(h, &info)) {
            CloseHandle(h);
            continue;
        }
        const std::uint64_t fileId =
            (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
        const std::uint64_t size =
            (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;

        if (cur.fileId != fileId) {
            cur.fileId = fileId;
            cur.offset = 0;
        }
        if (prime) {
            cur.offset = size;
            CloseHandle(h);
            continue;
        }
        if (size < cur.offset) cur.offset = 0;

        if (size > cur.offset) {
            LARGE_INTEGER li{};
            li.QuadPart = static_cast<LONGLONG>(cur.offset);
            if (SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
                std::string tail;
                std::uint64_t remaining = size - cur.offset;
                char buf[65536];
                while (remaining > 0) {
                    const DWORD want = remaining > sizeof(buf)
                                           ? static_cast<DWORD>(sizeof(buf))
                                           : static_cast<DWORD>(remaining);
                    DWORD got = 0;
                    if (!ReadFile(h, buf, want, &got, nullptr) || got == 0) break;
                    std::string chunk = tail;
                    chunk.append(buf, got);
                    std::size_t pos = 0;
                    while ((pos = chunk.find(kJoinMarker, pos)) != std::string::npos) {
                        ++delta;
                        pos += kJoinMarkerLen;
                    }
                    const std::size_t keep = kJoinMarkerLen - 1;
                    tail = chunk.size() >= keep ? chunk.substr(chunk.size() - keep) : chunk;
                    cur.offset += got;
                    remaining -= got;
                }
            }
        }
        CloseHandle(h);
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    for (auto it = g_logs.begin(); it != g_logs.end();) {
        if (seen.count(it->first)) {
            ++it;
        } else {
            it = g_logs.erase(it);
        }
    }
    return delta;
}

void MaybeScanJoins() {
    const DWORD now = GetTickCount();
    if (now - g_lastLogScan < kLogPollMs) return;
    g_lastLogScan = now;
    const std::uint64_t joins = ScanPlayerLogs(false);
    if (joins) SetHits(g_hits.load(std::memory_order_relaxed) + joins);
}

std::vector<DWORD> FindTargets() {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"RobloxPlayerBeta.exe") == 0) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

// The hook DLL is embedded in this executable as an RCDATA resource. It is
// written to a delete-on-close temp file just long enough for the remote
// LoadLibrary call to map it, so no DLL has to ship next to this program.
struct PayloadFile {
    std::wstring path;
    DWORD error = 0;
};

PayloadFile DropPayload() {
    PayloadFile out;
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kIdPayload), RT_RCDATA);
    if (!res) {
        out.error = GetLastError();
        return out;
    }
    const DWORD size = SizeofResource(nullptr, res);
    HGLOBAL block = LoadResource(nullptr, res);
    const void* data = block ? LockResource(block) : nullptr;
    if (!size || !data) {
        out.error = ERROR_RESOURCE_DATA_NOT_FOUND;
        return out;
    }

    wchar_t tempDir[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempDir);
    if (!len || len >= MAX_PATH) {
        out.error = GetLastError();
        return out;
    }
    const std::wstring path = std::wstring(tempDir, len) + L"itp_" +
                              std::to_wstring(GetCurrentProcessId()) + L"_" +
                              std::to_wstring(GetTickCount64()) + L".tmp";

    // The write handle must be closed before LoadLibraryW opens the file:
    // an open write handle without FILE_SHARE_WRITE makes the loader fail
    // with ERROR_SHARING_VIOLATION. The file is deleted after the inject
    // thread returns; the mapped image stays loaded without the file.
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        out.error = GetLastError();
        return out;
    }

    DWORD written = 0;
    const BOOL ok = WriteFile(h, data, size, &written, nullptr) && written == size;
    if (ok) FlushFileBuffers(h);
    if (!ok) out.error = GetLastError();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(path.c_str());
        return out;
    }
    out.path = path;
    return out;
}

bool InjectDll(DWORD pid, const std::wstring& dllPath, DWORD* outErr) {
    DWORD err = 0;
    HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_READ |
                                   PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION,
                               FALSE, pid);
    if (!hProc) {
        if (outErr) *outErr = GetLastError();
        return false;
    }

    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        if (outErr) *outErr = GetLastError();
        CloseHandle(hProc);
        return false;
    }

    bool ok = false;
    SIZE_T written = 0;
    if (!WriteProcessMemory(hProc, remoteBuf, dllPath.c_str(), bytes, &written) || written != bytes) {
        err = GetLastError();
    } else {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            reinterpret_cast<void*>(GetProcAddress(k32, "LoadLibraryW")));
        if (!loadLib) {
            err = ERROR_PROC_NOT_FOUND;
        } else {
            HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, loadLib, remoteBuf, 0, nullptr);
            if (!hThread) {
                err = GetLastError();
            } else {
                if (WaitForSingleObject(hThread, 10000) == WAIT_OBJECT_0) {
                    DWORD code = 0;
                    GetExitCodeThread(hThread, &code);
                    if (code != 0) {
                        ok = true;
                    } else {
                        err = ERROR_MOD_NOT_FOUND;
                    }
                } else {
                    err = WAIT_TIMEOUT;
                }
                CloseHandle(hThread);
            }
        }
    }

    VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    CloseHandle(hProc);
    if (!ok && outErr) *outErr = err ? err : ERROR_GEN_FAILURE;
    return ok;
}

bool WaitStop(DWORD ms) {
    const DWORD end = GetTickCount() + ms;
    while (GetTickCount() < end) {
        if (g_stop.load(std::memory_order_relaxed)) return true;
        MaybeScanJoins();
        const DWORD left = end - GetTickCount();
        Sleep(left > 50 ? 50 : left);
    }
    return g_stop.load(std::memory_order_relaxed);
}

void WorkerProc() {
    std::unordered_set<DWORD> injected;
    std::unordered_set<DWORD> ready;
    DWORD shownPid = 0;

    while (!g_stop.load(std::memory_order_relaxed)) {
        MaybeScanJoins();
        for (auto it = injected.begin(); it != injected.end();) {
            if (!IsProcessAlive(*it)) {
                if (*it == shownPid) shownPid = 0;
                ready.erase(*it);
                it = injected.erase(it);
            } else {
                ++it;
            }
        }
        for (DWORD pid : injected) {
            if (!ready.count(pid) && IsHookReady(pid)) ready.insert(pid);
        }
        if (!shownPid && !injected.empty()) shownPid = *injected.begin();

        const std::vector<DWORD> targets = FindTargets();
        bool interrupted = false;
        bool failedThisPass = false;

        for (DWORD pid : targets) {
            if (g_stop.load(std::memory_order_relaxed)) {
                interrupted = true;
                break;
            }
            if (injected.count(pid)) continue;

            SetStatus(L"Roblox found", L"Injecting in 3s  -  PID " + std::to_wstring(pid), kAccent);
            if (WaitStop(kInjectDelayMs)) {
                interrupted = true;
                break;
            }
            if (!IsProcessAlive(pid)) {
                SetStatus(L"Waiting for Roblox", L"Process exited, rescanning", kAccent);
                continue;
            }

            PayloadFile payload = DropPayload();
            if (payload.path.empty()) {
                failedThisPass = true;
                SetStatus(L"Payload error", L"Could not stage hook (error " +
                                               std::to_wstring(payload.error) + L")", kBad);
                continue;
            }

            DWORD err = 0;
            const bool ok = InjectDll(pid, payload.path, &err);
            DeleteFileW(payload.path.c_str());

            if (ok) {
                injected.insert(pid);
                shownPid = pid;

                // The hook resolves its patch site in-process on every Roblox
                // build and signals readiness through a named event.
                const DWORD deadline = GetTickCount() + kReadyTimeoutMs;
                bool hookReady = false;
                while (GetTickCount() < deadline) {
                    if (g_stop.load(std::memory_order_relaxed)) {
                        interrupted = true;
                        break;
                    }
                    if (IsHookReady(pid)) {
                        hookReady = true;
                        break;
                    }
                    if (!IsProcessAlive(pid)) break;
                    Sleep(50);
                }
                if (interrupted) break;
                if (hookReady) ready.insert(pid);

                if (hookReady) {
                    SetStatus(L"Connected  -  PID " + std::to_wstring(pid), L"Bypass active", kGood);
                } else {
                    SetStatus(L"Connected  -  PID " + std::to_wstring(pid), L"Resolving hook site...", kAccent);
                }
            } else {
                failedThisPass = true;
                SetStatus(L"Injection failed",
                          L"PID " + std::to_wstring(pid) + L"  -  error " + std::to_wstring(err), kBad);
            }
        }

        if (interrupted) break;

        if (!failedThisPass && shownPid) {
            for (DWORD pid : injected) {
                if (!ready.count(pid) && IsHookReady(pid)) ready.insert(pid);
            }
            if (ready.count(shownPid)) {
                SetStatus(L"Connected  -  PID " + std::to_wstring(shownPid), L"Bypass active", kGood);
            } else {
                SetStatus(L"Connected  -  PID " + std::to_wstring(shownPid), L"Resolving hook site...", kAccent);
            }
        } else if (!failedThisPass && targets.empty()) {
            SetStatus(L"Waiting for Roblox", L"Scanning for RobloxPlayerBeta.exe", kAccent);
        }

        const DWORD pollEnd = GetTickCount() + kLoaderPollMs;
        bool idleStopped = false;
        while (GetTickCount() < pollEnd) {
            MaybeScanJoins();
            const DWORD left = pollEnd - GetTickCount();
            if (WaitStop(left > 100 ? 100 : left)) {
                idleStopped = true;
                break;
            }
        }
        if (idleStopped) break;
    }
}

bool Arm() {
    if (g_worker.joinable()) g_worker.join();

    CleanupStalePayloads();
    g_logs.clear();
    ScanPlayerLogs(true);
    g_lastLogScan = GetTickCount();
    g_stop.store(false, std::memory_order_relaxed);
    SetStatus(L"Waiting for Roblox", L"Scanning for RobloxPlayerBeta.exe", kAccent);
    g_worker = std::thread(WorkerProc);
    return true;
}

void Disarm() {
    g_stop.store(true, std::memory_order_relaxed);
    if (g_worker.joinable()) g_worker.join();
    SetStatus(L"Bypass disabled", L"Toggle to arm", kIdle);
}

HFONT MakeFont(int px, int weight) {
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

void FillSolid(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void FillRound(HDC dc, const RECT& r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

void FillRoundNoBorder(HDC dc, const RECT& r, int rad, COLORREF fill) {
    FillRound(dc, r, rad, fill, fill);
}

void FillVerticalGradient(HDC dc, const RECT& r, COLORREF top, COLORREF bottom) {
    const int height = r.bottom - r.top;
    if (height <= 0) return;
    for (int y = 0; y < height; ++y) {
        const float t = height > 1 ? static_cast<float>(y) / static_cast<float>(height - 1) : 0.0f;
        RECT row{ r.left, r.top + y, r.right, r.top + y + 1 };
        FillSolid(dc, row, Blend(top, bottom, t));
    }
}

void FillCircle(HDC dc, int cx, int cy, int rad, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

int TextWidth(HDC dc, const std::wstring& s, HFONT f) {
    SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &sz);
    return sz.cx;
}

void DrawTextIn(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT flags) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, flags | DT_NOPREFIX);
}

void DrawLine(HDC dc, int x0, int y0, int x1, int y1, int width, COLORREF c) {
    HPEN p = CreatePen(PS_SOLID, width, c);
    HGDIOBJ op = SelectObject(dc, p);
    MoveToEx(dc, x0, y0, nullptr);
    LineTo(dc, x1, y1);
    SelectObject(dc, op);
    DeleteObject(p);
}

void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int W = rc.right;
    const int H = rc.bottom;

    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    FillVerticalGradient(mem, rc, kBgTop, kBgBottom);

    // Thin inner frame.
    {
        RECT frame = { 0, 0, W, H };
        HBRUSH hollow = static_cast<HBRUSH>(GetStockObject(HOLLOW_BRUSH));
        HPEN pen = CreatePen(PS_SOLID, 1, kBorder);
        HGDIOBJ ob = SelectObject(mem, hollow);
        HGDIOBJ op = SelectObject(mem, pen);
        RoundRect(mem, frame.left, frame.top, frame.right - 1, frame.bottom - 1,
                  S(kCornerRadius) * 2, S(kCornerRadius) * 2);
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(pen);
    }

    // Brand mark: cyan tile with a dark bolt, then the ITP wordmark and BYPASS tag.
    const int markX = S(22), markY = S(22), markS = S(28);
    {
        RECT mr = { markX, markY, markX + markS, markY + markS };
        FillRoundNoBorder(mem, mr, S(8), kAccent);
        const POINT bolt[6] = {
            { markX + S(17), markY + S(4) },
            { markX + S(8),  markY + S(15) },
            { markX + S(13), markY + S(15) },
            { markX + S(11), markY + S(24) },
            { markX + S(20), markY + S(13) },
            { markX + S(15), markY + S(13) },
        };
        HBRUSH boltBrush = CreateSolidBrush(kKnobOn);
        HPEN boltPen = CreatePen(PS_SOLID, 1, kKnobOn);
        HGDIOBJ oldBrush = SelectObject(mem, boltBrush);
        HGDIOBJ oldPen = SelectObject(mem, boltPen);
        Polygon(mem, bolt, 6);
        SelectObject(mem, oldBrush);
        SelectObject(mem, oldPen);
        DeleteObject(boltBrush);
        DeleteObject(boltPen);
    }

    const std::wstring brand = L"ITP";
    const int brandX = markX + markS + S(10);
    DrawTextIn(mem, brand, RECT{ brandX, markY - S(2), W - S(80), markY + S(34) },
               g_fontTitle, kText, DT_LEFT | DT_TOP | DT_SINGLELINE);
    const int brandW = TextWidth(mem, brand, g_fontTitle);
    DrawTextIn(mem, L"BYPASS", RECT{ brandX + brandW + S(8), markY + S(7), W - S(80), markY + S(30) },
               g_fontTag, kSub, DT_LEFT | DT_TOP | DT_SINGLELINE);

    // Header rule, matching the hub's hairline under its title row.
    DrawLine(mem, markX, S(64), W - markX, S(64), 1, RGB(24, 58, 90));

    // Hits chip: server joins counted by the injected hook.
    {
        const RECT chip = g_hitsRect;
        FillRound(mem, chip, S(8), RGB(10, 21, 37), RGB(38, 70, 104));
        RECT lbl = chip;
        lbl.left += S(10);
        DrawTextIn(mem, L"HITS", lbl, g_fontTag, kSub,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        const std::wstring count = std::to_wstring(g_hits.load(std::memory_order_relaxed));
        RECT val = chip;
        val.left = chip.left + S(52);
        val.right -= S(10);
        DrawTextIn(mem, count, val, g_fontHead, kAccent,
                   DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Close button.
    {
        const COLORREF glyph = g_closeHover ? kText : kSub;
        if (g_closeHover) {
            FillRoundNoBorder(mem, g_closeRect, S(8), kCloseHover);
        }
        const int cx = (g_closeRect.left + g_closeRect.right) / 2;
        const int cy = (g_closeRect.top + g_closeRect.bottom) / 2;
        const int a = S(5);
        const int pw = S(1) + 1;
        DrawLine(mem, cx - a, cy - a, cx + a, cy + a, pw, glyph);
        DrawLine(mem, cx - a, cy + a, cx + a, cy - a, pw, glyph);
    }

    // Toggle pill.
    const float k = g_knob;
    const RECT tr = g_toggleRect;
    const int trW = tr.right - tr.left;
    const int trH = tr.bottom - tr.top;
    const int rad = trH / 2;

    if (k > 0.01f) {
        RECT glow = tr;
        InflateRect(&glow, S(7), S(7));
        FillRoundNoBorder(mem, glow, rad + S(7), Blend(RGB(12, 22, 39), kAccent, 0.10f * k));
    }
    FillRound(mem, tr, rad, Blend(kTrackOff, kAccent, k), Blend(kTrackOff, kAccent, k));

    const int pad = S(9);
    const int knobD = trH - pad * 2;
    const int knobRad = knobD / 2;
    const int travel = trW - knobD - pad * 2;
    const int cx = tr.left + pad + knobRad + static_cast<int>(travel * k + 0.5f);
    const int cy = (tr.top + tr.bottom) / 2;

    FillCircle(mem, cx + S(1), cy + S(2), knobRad, RGB(3, 8, 15));
    FillCircle(mem, cx, cy, knobRad, Blend(kKnobOff, kKnobOn, k));

    {
        RECT half = tr;
        std::wstring word;
        COLORREF wordCol;
        if (k < 0.5f) {
            half.left = tr.left + trW / 2;
            word = L"OFF";
            wordCol = kSub;
        } else {
            half.right = tr.left + trW / 2;
            word = L"ON";
            wordCol = RGB(5, 18, 32);
        }
        DrawTextIn(mem, word, half, g_fontToggle, wordCol,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    std::wstring head;
    std::wstring detail;
    COLORREF dot;
    {
        std::lock_guard<std::mutex> lk(g_status.m);
        head = g_status.head;
        detail = g_status.detail;
        dot = g_status.dot;
    }

    const int headW = TextWidth(mem, head, g_fontHead);
    const int headY = tr.bottom + S(34);
    const int dotR = S(5);
    if (dot != kIdle) {
        const int gx = W / 2 - headW / 2 - S(14);
        FillCircle(mem, gx + S(1), headY + S(12), dotR + S(2),
                   Blend(Blend(kBgTop, kBgBottom, 0.55f), dot, 0.25f));
    }
    const int dotX = W / 2 - headW / 2 - S(14);
    FillCircle(mem, dotX, headY + S(12), dotR, dot);
    DrawTextIn(mem, head, RECT{ 0, headY, W, headY + S(24) }, g_fontHead, kText,
               DT_CENTER | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawTextIn(mem, detail, RECT{ S(24), headY + S(26), W - S(24), headY + S(48) }, g_fontDetail,
               kSub, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

void Layout(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    g_clientW = rc.right;
    g_clientH = rc.bottom;
    const int tw = S(236);
    const int th = S(68);
    const int tx = (g_clientW - tw) / 2;
    const int ty = S(94);
    g_toggleRect = { tx, ty, tx + tw, ty + th };
    const int cb = S(30);
    g_closeRect = { g_clientW - S(20) - cb, S(20), g_clientW - S(20), S(20) + cb };
    const int hw = S(120);
    const int hh = S(26);
    const int hx = g_closeRect.left - S(10) - hw;
    const int hy = S(22);
    g_hitsRect = { hx, hy, hx + hw, hy + hh };
}

void ApplyRounded(HWND hwnd, int w, int h) {
    DWORD pref = 2;  // DWMWCP_ROUND
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, 33, &pref, sizeof(pref)))) {
        SetWindowRgn(hwnd, nullptr, TRUE);
        return;
    }
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, S(kCornerRadius), S(kCornerRadius));
    if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
}

void ToggleArm(HWND hwnd) {
    if (!g_armed.load()) {
        if (Arm()) {
            g_armed.store(true);
            g_animTarget = true;
            SetTimer(hwnd, 1, 15, nullptr);
        }
    } else {
        // Armed state is intentionally one-way: the bypass stays on until the app closes.
        SetStatus(L"Bypass locked", L"On until the app closes", kGood);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_fontTitle = MakeFont(S(24), FW_BOLD);
        g_fontTag = MakeFont(S(11), FW_SEMIBOLD);
        g_fontHead = MakeFont(S(15), FW_SEMIBOLD);
        g_fontDetail = MakeFont(S(12), FW_NORMAL);
        g_fontToggle = MakeFont(S(15), FW_SEMIBOLD);
        Layout(hwnd);
        return 0;

    case WM_SIZE:
        Layout(hwnd);
        ApplyRounded(hwnd, LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        PaintWindow(hwnd);
        return 0;

    case WM_STATUS_UPDATE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_NCHITTEST: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        if (PtInRect(&g_toggleRect, pt) || PtInRect(&g_closeRect, pt)) return HTCLIENT;
        return HTCAPTION;
    }

    case WM_MOUSEMOVE: {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const bool hover = PtInRect(&g_closeRect, pt) != FALSE;
        if (hover != g_closeHover) {
            g_closeHover = hover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!g_tracking) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_tracking = false;
        if (g_closeHover) {
            g_closeHover = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            const bool hot = PtInRect(&g_toggleRect, pt) || PtInRect(&g_closeRect, pt);
            SetCursor(LoadCursorW(nullptr, hot ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_LBUTTONUP: {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (PtInRect(&g_toggleRect, pt)) {
            ToggleArm(hwnd);
        } else if (PtInRect(&g_closeRect, pt)) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_SPACE || wp == VK_RETURN) {
            ToggleArm(hwnd);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;

    case WM_TIMER:
        if (wp == 1) {
            const float tgt = g_animTarget ? 1.0f : 0.0f;
            g_knob += (tgt - g_knob) * 0.28f;
            if (std::fabs(tgt - g_knob) < 0.01f) {
                g_knob = tgt;
                KillTimer(hwnd, 1);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_CLOSE:
        Disarm();
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        for (HFONT* f : { &g_fontTitle, &g_fontTag, &g_fontHead, &g_fontDetail, &g_fontToggle }) {
            if (*f) {
                DeleteObject(*f);
                *f = nullptr;
            }
        }
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDPIAware();

    HDC sdc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(sdc, LOGPIXELSX);
    ReleaseDC(nullptr, sdc);
    g_scale = dpi / 96.0f;
    if (g_scale < 0.75f) g_scale = 0.75f;
    if (g_scale > 2.5f) g_scale = 2.5f;

    // Hits are per-session: every app boot starts the counter at zero.
    g_hits.store(0, std::memory_order_relaxed);
    SaveHits(0);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(kIdIcon), IMAGE_ICON,
                                            0, 0, LR_DEFAULTSIZE));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) return 0;

    const int w = S(kLogicalW);
    const int h = S(kLogicalH);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + ((work.right - work.left) - w) / 2;
    const int y = work.top + ((work.bottom - work.top) - h) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kWindowClass, kWindowTitle, WS_POPUP, x, y, w, h,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 0;

    g_hwnd = hwnd;
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
