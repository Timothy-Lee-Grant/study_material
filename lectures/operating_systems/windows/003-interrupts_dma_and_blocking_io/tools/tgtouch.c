// tgtouch.c - THE APP FOR THE TG TOUCH CONTROLLER (LAB 003, TRACK A).
//
//   tgtouch read [count] [timeout-seconds]   blocking reads, one touch per line (default 10, 10 s)
//   tgtouch stats                            the driver's and the device's counters
//   tgtouch watch [seconds]                  counters once a second, as rates (default 20 s)
//   tgtouch fault <none|T1|T2|T3|T4>         lab faults in tgtouch.sys (see tg_public.h)
//   tgtouch reset                            hard-reset the controller (empties its FIFO)
//
// LAYER: user mode. It finds the device by interface class (like tgfind in lab 001), opens it for
// OVERLAPPED I/O, and reads with IOCTL_TGTOUCH_READ_PACKET. That request BLOCKS in the driver until
// a packet exists (the "inverted call"). The app waits for it with a timeout, and gives up with
// CancelIoEx: KMDF then cancels the request that was waiting in the driver's queue.
//
// Exit codes: 0 ok, 1 error, 2 usage, 3 timed out waiting for a packet.
// Build (Developer Command Prompt):  cl /W4 /I ..\driver\include tgtouch.c cfgmgr32.lib
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "tg_public.h"

#ifdef _MSC_VER
#pragma comment(lib, "cfgmgr32.lib")
#endif

static HANDLE open_touch(void)
{
    WCHAR paths[2048];
    HANDLE h;
    if (CM_Get_Device_Interface_ListW((LPGUID)&GUID_DEVINTERFACE_TGTOUCH, NULL, paths, ARRAYSIZE(paths),
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || paths[0] == L'\0') {
        printf("no TG touch controller found. Plug one in: tgplug in 3 3 [level|edge]\n");
        return INVALID_HANDLE_VALUE;
    }
    h = CreateFileW(paths, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) printf("CreateFile failed, error %lu\n", GetLastError());
    return h;
}

// One DeviceIoControl on an overlapped handle. timeoutMs = INFINITE waits forever.
// Returns ERROR_SUCCESS, WAIT_TIMEOUT (after cancelling), or a Win32 error.
static DWORD ioctl_wait(HANDLE h, DWORD code, void *in, DWORD inLength, void *out, DWORD outLength,
                        DWORD *bytes, DWORD timeoutMs)
{
    OVERLAPPED ov;
    DWORD error = ERROR_SUCCESS;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    *bytes = 0;
    if (!DeviceIoControl(h, code, in, inLength, out, outLength, NULL, &ov)) {
        error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            // The request is now inside the driver. This thread sleeps here; no CPU is used.
            if (WaitForSingleObject(ov.hEvent, timeoutMs) == WAIT_TIMEOUT) {
                CancelIoEx(h, &ov);                          // ask the driver to give it back
                GetOverlappedResult(h, &ov, bytes, TRUE);    // wait until it has (ERROR_OPERATION_ABORTED)
                CloseHandle(ov.hEvent);
                return WAIT_TIMEOUT;
            }
            error = ERROR_SUCCESS;
        }
    }
    if (error == ERROR_SUCCESS && !GetOverlappedResult(h, &ov, bytes, TRUE))
        error = GetLastError();
    CloseHandle(ov.hEvent);
    return error;
}

static int cmd_read(HANDLE h, int count, DWORD timeoutSec)
{
    int i;
    for (i = 0; i < count; i++) {
        TG_TOUCH_PACKET p;
        DWORD bytes, rc = ioctl_wait(h, IOCTL_TGTOUCH_READ_PACKET, NULL, 0, &p, sizeof(p), &bytes, timeoutSec * 1000);
        if (rc == WAIT_TIMEOUT) {
            printf("no packet within %lu s: the waiting request was cancelled\n", timeoutSec);
            return 3;
        }
        if (rc != ERROR_SUCCESS) { printf("read failed, error %lu\n", rc); return 1; }
        if (p.Length == 4)
            printf("packet %lu: x=%u y=%u\n", p.Sequence, p.Data[0] | (p.Data[1] << 8), p.Data[2] | (p.Data[3] << 8));
        else
            printf("packet %lu: %u data bytes\n", p.Sequence, p.Length);
    }
    return 0;
}

static BOOL get_stats(HANDLE h, TG_TOUCH_STATS *s)
{
    DWORD bytes;
    return ioctl_wait(h, IOCTL_TGTOUCH_GET_STATS, NULL, 0, s, sizeof(*s), &bytes, INFINITE) == ERROR_SUCCESS;
}

static const char *fault_name(ULONG f)
{
    static const char *names[] = { "none", "T1 read one packet per interrupt", "T2 ISR never drains",
                                   "T3 parser forgets state between transfers", "T4 blocking read in the DPC" };
    return f <= TG_TOUCH_FAULT_MAX ? names[f] : "?";
}

static int cmd_stats(HANDLE h)
{
    TG_TOUCH_STATS s;
    if (!get_stats(h, &s)) { printf("stats failed, error %lu\n", GetLastError()); return 1; }
    printf("driver: interrupts %lu  isr runs %lu  fifo reads %lu  bytes read %lu\n",
           s.Interrupts, s.IsrRuns, s.FifoReads, s.BytesRead);
    printf("        packets ok %lu  checksum errors %lu  bytes skipped %lu  dropped %lu  queued %lu\n",
           s.PacketsOk, s.ChecksumErrors, s.BytesSkipped, s.PacketsDropped, s.PacketsQueued);
    printf("device: line %s  asserted %s  fifo %lu/%u  in service %s\n",
           s.Device.LineMode == TG_LINE_LEVEL_LOW ? "LEVEL (active low)" : "EDGE (falling)",
           s.Device.LineAsserted ? "YES" : "no", s.Device.FifoCount, TG_TOUCH_FIFO_BYTES,
           s.Device.InService ? "yes" : "no");
    printf("        produced %lu  overflow %lu  edges %lu  deliveries %lu\n",
           s.Device.BytesProduced, s.Device.OverflowBytes, s.Device.Edges, s.Device.Deliveries);
    printf("fault:  %s\n", fault_name(s.Fault));
    return 0;
}

static int cmd_watch(HANDLE h, int seconds)
{
    TG_TOUCH_STATS prev, now;
    int i;
    if (!get_stats(h, &prev)) return 1;
    printf(" sec  interrupts/s  isr runs/s  packets/s  fifo  asserted  overflow  dropped\n");
    for (i = 1; i <= seconds; i++) {
        Sleep(1000);
        if (!get_stats(h, &now)) return 1;
        printf("%4d  %12lu  %10lu  %9lu  %4lu  %8s  %8lu  %7lu\n", i,
               now.Interrupts - prev.Interrupts, now.IsrRuns - prev.IsrRuns, now.PacketsOk - prev.PacketsOk,
               now.Device.FifoCount, now.Device.LineAsserted ? "YES" : "no",
               now.Device.OverflowBytes, now.PacketsDropped);
        prev = now;
    }
    return 0;
}

int main(int argc, char **argv)
{
    HANDLE h;
    int rc = 2;
    DWORD bytes;

    if (argc < 2) goto usage;
    h = open_touch();
    if (h == INVALID_HANDLE_VALUE) return 1;

    if (_stricmp(argv[1], "read") == 0) {
        rc = cmd_read(h, argc > 2 ? atoi(argv[2]) : 10, argc > 3 ? (DWORD)atoi(argv[3]) : 10);
    } else if (_stricmp(argv[1], "stats") == 0) {
        rc = cmd_stats(h);
    } else if (_stricmp(argv[1], "watch") == 0) {
        rc = cmd_watch(h, argc > 2 ? atoi(argv[2]) : 20);
    } else if (_stricmp(argv[1], "fault") == 0 && argc > 2) {
        ULONG f = (_stricmp(argv[2], "none") == 0) ? 0 : (ULONG)strtoul(argv[2] + (toupper(argv[2][0]) == 'T'), NULL, 10);
        DWORD e = ioctl_wait(h, IOCTL_TGTOUCH_SET_FAULT, &f, sizeof(f), NULL, 0, &bytes, INFINITE);
        printf(e == ERROR_SUCCESS ? "fault: %s\n" : "set fault failed (%s)\n", fault_name(f));
        rc = e == ERROR_SUCCESS ? 0 : 1;
    } else if (_stricmp(argv[1], "reset") == 0) {
        DWORD e = ioctl_wait(h, IOCTL_TGTOUCH_RESET, NULL, 0, NULL, 0, &bytes, INFINITE);
        printf(e == ERROR_SUCCESS ? "controller reset\n" : "reset failed, error %lu\n", e);
        rc = e == ERROR_SUCCESS ? 0 : 1;
    } else {
        CloseHandle(h);
        goto usage;
    }
    CloseHandle(h);
    return rc;

usage:
    printf("usage:\n  tgtouch read [count] [timeout-seconds]\n  tgtouch stats\n  tgtouch watch [seconds]\n"
           "  tgtouch fault <none|T1|T2|T3|T4>\n  tgtouch reset\n");
    return 2;
}
