/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MtkCpuFreqIoctl.h"

static void OutStr(const char *s)
{
    DWORD w = 0;
    int len = 0;
    while (s[len]) len++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)len, &w, NULL);
}

static int StrEq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static ULONG ParseU32(const char *s)
{
    ULONG v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10U + (ULONG)(*s - '0');
        s++;
    }
    return v;
}

static int ParseArgs(const char *cmd, char *argv[], int maxArgv, char *buf, int bufSize)
{
    int argc = 0, out = 0;
    while (*cmd && argc < maxArgv) {
        while (*cmd == ' ' || *cmd == '\t') cmd++;
        if (!*cmd) break;
        int inQuote = 0;
        if (*cmd == '"') { inQuote = 1; cmd++; }
        argv[argc++] = buf + out;
        while (*cmd && (inQuote ? (*cmd != '"') : (*cmd != ' ' && *cmd != '\t'))) {
            if (out + 1 < bufSize) buf[out++] = *cmd;
            cmd++;
        }
        if (inQuote && *cmd == '"') cmd++;
        if (out < bufSize) buf[out++] = '\0';
    }
    return argc;
}

static void PrintCluster(const char *Name, const MTK_CPUFREQ_CLUSTER_STATE *Cl, int ShowLut)
{
    char line[384];
    wsprintfA(line,
              "[%s] En=%lu St=0x%lX Row=%lu/%lu Req=%lu MHz PLL=%lu MHz Div=0x%lX "
              "BusyMax=%lu%% BusyAvg=%lu%% Up=%lu Down=%lu Fault=%lu (%lu..%lu MHz)\r\n",
              Name, Cl->Enable, Cl->Status, Cl->CurrentRow, Cl->LutCount,
              Cl->RequestedMhz, Cl->MeasuredPllMhz, Cl->Divider,
              Cl->MaxCoreBusyPct, Cl->AvgClusterBusyPct,
              Cl->Upshifts, Cl->Downshifts, Cl->VerifyFaults,
              Cl->MinMhz, Cl->MaxMhz);
    OutStr(line);
    if (ShowLut) {
        for (ULONG i = 0; i < Cl->LutCount && i < MTK_CPUFREQ_MAX_ROWS; ++i) {
            ULONG w = Cl->LutWords[i];
            ULONG mhz = w & 0xFFFU;
            ULONG uv = ((w >> 12) & 0x1FFFFU) * 10U;
            wsprintfA(line, "  Row %2lu: 0x%08lX  %4lu MHz  %lu uV\r\n", i, w, mhz, uv);
            OutStr(line);
        }
    }
}

typedef struct _BURN_PARAM {
    ULONG Core;
    ULONG DurationMs;
    volatile ULONGLONG Ops;
} BURN_PARAM;

static DWORD WINAPI BurnThread(LPVOID lpParam)
{
    BURN_PARAM *p = (BURN_PARAM *)lpParam;
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1ULL << p->Core);
    ULONGLONG endTick = GetTickCount64() + p->DurationMs;
    ULONGLONG x = 0x123456789ABCDEF0ULL;
    ULONGLONG ops = 0;
    while (GetTickCount64() < endTick) {
        for (int i = 0; i < 4096; ++i) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
        }
        ops += 4096;
    }
    p->Ops = ops ^ (x & 1ULL);
    return 0;
}

void Entry(void)
{
    char argBuf[1024];
    char *argv[32];
    int argc = ParseArgs(GetCommandLineA(), argv, 32, argBuf, sizeof(argBuf));

    int showLut = 0;
    int watchCount = 0;
    int setMode = -1;
    ULONG a55Mhz = 0, a76Mhz = 0;
    int burnCore = -1;
    ULONG burnMs = 1500;

    for (int i = 1; i < argc; ++i) {
        if (StrEq(argv[i], "--lut")) {
            showLut = 1;
        } else if (StrEq(argv[i], "--watch") && i + 1 < argc) {
            watchCount = (int)ParseU32(argv[++i]);
        } else if (StrEq(argv[i], "--auto")) {
            setMode = MtkCpuFreqModeAuto;
        } else if (StrEq(argv[i], "--a76") && i + 1 < argc) {
            setMode = MtkCpuFreqModeManual;
            a76Mhz = ParseU32(argv[++i]);
        } else if (StrEq(argv[i], "--a55") && i + 1 < argc) {
            setMode = MtkCpuFreqModeManual;
            a55Mhz = ParseU32(argv[++i]);
        } else if (StrEq(argv[i], "--burn") && i + 2 < argc) {
            burnCore = (int)ParseU32(argv[++i]);
            burnMs = ParseU32(argv[++i]);
        }
    }

    DWORD access = (setMode >= 0) ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
    HANDLE h = CreateFileW(MTK_CPUFREQ_USER_PATH, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        char err[128];
        wsprintfA(err, "Failed to open MtkCpuFreq (err=%lu)\r\n", GetLastError());
        OutStr(err);
        ExitProcess(1);
    }

    if (setMode >= 0) {
        MTK_CPUFREQ_SET_MODE req;
        RtlSecureZeroMemory(&req, sizeof(req));
        req.Size = sizeof(req);
        req.Version = MTK_CPUFREQ_IOCTL_VERSION;
        req.Mode = (ULONG)setMode;
        req.A55Mhz = a55Mhz;
        req.A76Mhz = a76Mhz;
        DWORD br = 0;
        if (!DeviceIoControl(h, IOCTL_MTK_CPUFREQ_SET_MODE, &req, sizeof(req), NULL, 0, &br, NULL)) {
            char err[128];
            wsprintfA(err, "SET_MODE failed (err=%lu)\r\n", GetLastError());
            OutStr(err);
            CloseHandle(h);
            ExitProcess(2);
        }
        Sleep(30);
    }

    HANDLE hBurn = NULL;
    BURN_PARAM bp = { 0, 0, 0 };
    if (burnCore >= 0 && burnCore < 8) {
        bp.Core = (ULONG)burnCore;
        bp.DurationMs = burnMs;
        hBurn = CreateThread(NULL, 0, BurnThread, &bp, 0, NULL);
    }

    int iterations = watchCount > 0 ? watchCount : 1;
    for (int it = 0; it < iterations; ++it) {
        MTK_CPUFREQ_STATUS st;
        DWORD br = 0;
        if (!DeviceIoControl(h, IOCTL_MTK_CPUFREQ_STATUS, NULL, 0, &st, sizeof(st), &br, NULL)) {
            char err[128];
            wsprintfA(err, "STATUS failed (err=%lu)\r\n", GetLastError());
            OutStr(err);
            CloseHandle(h);
            ExitProcess(3);
        }
        LONG tc = st.ThermalMilliC;
        LONG tcWhole = tc / 1000;
        LONG tcFrac = (tc < 0 ? -tc : tc) % 1000 / 100;
        char hdr[256];
        wsprintfA(hdr, "MtkCpuFreq v%lu CPUs=%lu Mode=%s Polls=%lu Therm=%ld.%ldC(valid=%lu) A76Cap=%lu MHz\r\n",
                  st.Version, st.ActiveCpuCount,
                  st.Mode == MtkCpuFreqModeAuto ? "AUTO" : "MANUAL",
                  st.PollCount, tcWhole, tcFrac, st.ThermalValid, st.ThermalCapA76Mhz);
        OutStr(hdr);
        PrintCluster("A55", &st.Cluster[0], showLut && it == 0);
        PrintCluster("A76", &st.Cluster[1], showLut && it == 0);
        if (it + 1 < iterations) {
            Sleep(200);
        }
    }

    if (hBurn) {
        WaitForSingleObject(hBurn, INFINITE);
        CloseHandle(hBurn);
        char bmsg[128];
        wsprintfA(bmsg, "BURN core=%lu ms=%lu kOps=%lu\r\n",
                  bp.Core, bp.DurationMs, (ULONG)(bp.Ops / 1000ULL));
        OutStr(bmsg);
    }

    CloseHandle(h);
    ExitProcess(0);
}
