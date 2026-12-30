// tgedu.c - THE APP FOR QEMU'S edu DEVICE (LAB 003, TRACK B).
//
//   tgedu info                                what the driver found: BAR, interrupt kind, DMA width
//   tgedu factorial <n> [timeout-seconds]     the device computes n! and interrupts when done
//   tgedu dma <length> [seed] [timeout-s]     RAM -> device buffer -> RAM, by DMA, then compare
//   tgedu fault <none|E1|E2>                  lab faults in tgedu.sys
//   tgedu msi <on|off>                        hardware key: ask Windows for MSI, or the INTx line
//   tgedu dmabits <24..32|default>            hardware key: the DMA width the driver declares (E3)
//   tgedu restart                             restart the device so the two settings above apply
//
// LAYER: user mode. "msi" and "dmabits" write values into the device's HARDWARE registry key
// (Enum\PCI\VEN_1234&DEV_11E8...\Device Parameters) through CM_Open_DevNode_Key, the same way
// lab 002's tgfault writes FaultOnStart. Both are read only when the device starts.
//
// Run elevated for msi, dmabits and restart. Exit codes: 0 ok, 1 error, 2 usage, 3 timed out.
// Build (Developer Command Prompt):  cl /W4 /I ..\driver\include tgedu.c cfgmgr32.lib advapi32.lib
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
#pragma comment(lib, "advapi32.lib")
#endif

static HANDLE open_edu(void)
{
    WCHAR paths[2048];
    HANDLE h;
    if (CM_Get_Device_Interface_ListW((LPGUID)&GUID_DEVINTERFACE_TGEDU, NULL, paths, ARRAYSIZE(paths),
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || paths[0] == L'\0') {
        printf("no edu device with a started tgedu driver. Is the VM started with -device edu?\n");
        return INVALID_HANDLE_VALUE;
    }
    h = CreateFileW(paths, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) printf("CreateFile failed, error %lu\n", GetLastError());
    return h;
}

// Same pattern as tgtouch.exe: the request may wait in the driver; we wait for it with a timeout.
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
            if (WaitForSingleObject(ov.hEvent, timeoutMs) == WAIT_TIMEOUT) {
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, bytes, TRUE);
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

// The edu device's instance ID, e.g. PCI\VEN_1234&DEV_11E8&SUBSYS_11001AF4&REV_10\3&267A616A&0&20
static BOOL find_edu_instance(WCHAR *id, ULONG idChars)
{
    static WCHAR list[64 * 1024];
    WCHAR *p;
    if (CM_Get_Device_ID_ListW(L"PCI", list, ARRAYSIZE(list),
                               CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS)
        return FALSE;
    for (p = list; *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, L"PCI\\VEN_1234&DEV_11E8", 21) == 0) {
            wcsncpy_s(id, idChars, p, _TRUNCATE);
            return TRUE;
        }
    }
    return FALSE;
}

// Opens the device's hardware key ("Device Parameters"), optionally a subkey of it.
static HKEY open_hardware_key(const WCHAR *subkey)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    DEVINST dn;
    HKEY key = NULL, sub = NULL;
    if (!find_edu_instance(id, ARRAYSIZE(id))) { printf("no PCI\\VEN_1234&DEV_11E8 device present\n"); return NULL; }
    if (CM_Locate_DevNodeW(&dn, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Open_DevNode_Key(dn, KEY_ALL_ACCESS, 0, RegDisposition_OpenAlways, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS) {
        printf("could not open the hardware key of %ls (elevated prompt?)\n", id);
        return NULL;
    }
    if (subkey == NULL) return key;
    if (RegCreateKeyExW(key, subkey, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &sub, NULL) != ERROR_SUCCESS) sub = NULL;
    RegCloseKey(key);
    return sub;
}

static int cmd_restart(void)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    WCHAR command[MAX_DEVICE_ID_LEN + 64];
    if (!find_edu_instance(id, ARRAYSIZE(id))) { printf("no edu device present\n"); return 1; }
    swprintf(command, ARRAYSIZE(command), L"pnputil /restart-device \"%ls\"", id);
    printf("%ls\n", command);
    return _wsystem(command) == 0 ? 0 : 1;
}

static const char *kind_name(ULONG k)
{
    return k == TGEDU_INTERRUPT_MESSAGE ? "MSI (message-signaled: a memory write, nothing to hold asserted)" :
           k == TGEDU_INTERRUPT_LINE_LATCHED ? "line, latched (edge-triggered)" :
                                               "line, level-sensitive (PCI INTx)";
}

int main(int argc, char **argv)
{
    HANDLE h;
    DWORD bytes, rc;

    if (argc < 2) goto usage;

    // Commands that work on the registry and the devnode, not through the driver.
    if (_stricmp(argv[1], "msi") == 0 && argc > 2) {
        DWORD on = _stricmp(argv[2], "on") == 0 ? 1 : 0;
        HKEY k = open_hardware_key(L"Interrupt Management\\MessageSignaledInterruptProperties");
        if (!k) return 1;
        rc = RegSetValueExW(k, L"MSISupported", 0, REG_DWORD, (const BYTE *)&on, sizeof(on));
        RegCloseKey(k);
        printf(rc == ERROR_SUCCESS ? "MSISupported = %lu. Takes effect at the next start: tgedu restart\n"
                                   : "write failed (%lu)\n", rc == ERROR_SUCCESS ? on : rc);
        return rc == ERROR_SUCCESS ? 0 : 1;
    }
    if (_stricmp(argv[1], "dmabits") == 0 && argc > 2) {
        HKEY k = open_hardware_key(NULL);
        if (!k) return 1;
        if (_stricmp(argv[2], "default") == 0) {
            rc = RegDeleteValueW(k, TGEDU_DMA_BITS_VALUE_NAME);
            if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
        } else {
            DWORD bits = (DWORD)atoi(argv[2]);
            rc = RegSetValueExW(k, TGEDU_DMA_BITS_VALUE_NAME, 0, REG_DWORD, (const BYTE *)&bits, sizeof(bits));
        }
        RegCloseKey(k);
        printf(rc == ERROR_SUCCESS ? "%s set. Takes effect at the next start: tgedu restart\n" : "write failed\n",
               "DmaAddressBits");
        return rc == ERROR_SUCCESS ? 0 : 1;
    }
    if (_stricmp(argv[1], "restart") == 0) return cmd_restart();

    h = open_edu();
    if (h == INVALID_HANDLE_VALUE) return 1;

    if (_stricmp(argv[1], "info") == 0) {
        TGEDU_INFO i;
        rc = ioctl_wait(h, IOCTL_TGEDU_GET_INFO, NULL, 0, &i, sizeof(i), &bytes, INFINITE);
        if (rc != ERROR_SUCCESS) { printf("info failed, error %lu\n", rc); CloseHandle(h); return 1; }
        printf("ID register     0x%08lX (version %lu.%lu)  liveness %s\n", i.IdRegister,
               (i.IdRegister >> 24) & 0xFF, (i.IdRegister >> 16) & 0xFF, i.LivenessOk ? "OK" : "FAILED");
        printf("BAR 0           physical 0x%llX, %lu bytes (mapped uncached by the driver)\n", i.BarPhysical, i.BarLength);
        printf("interrupt       %s, vector 0x%lX\n", kind_name(i.InterruptKind), i.InterruptVector);
        printf("ISR             claimed %lu, not ours %lu\n", i.Interrupts, i.NotOurs);
        printf("DMA             %lu address bits declared; our buffer is at device address 0x%llX\n",
               i.DmaAddressBits, i.CommonBufferDeviceAddress);
        printf("fault           E%lu (0 = none)\n", i.Fault);
    } else if (_stricmp(argv[1], "factorial") == 0 && argc > 2) {
        ULONG n = (ULONG)atoi(argv[2]), result = 0;
        DWORD timeout = argc > 3 ? (DWORD)atoi(argv[3]) : 5;
        rc = ioctl_wait(h, IOCTL_TGEDU_FACTORIAL, &n, sizeof(n), &result, sizeof(result), &bytes, timeout * 1000);
        if (rc == WAIT_TIMEOUT) { printf("no \"done\" interrupt within %lu s: request cancelled\n", timeout); CloseHandle(h); return 3; }
        if (rc != ERROR_SUCCESS) { printf("factorial failed, error %lu\n", rc); CloseHandle(h); return 1; }
        printf("%lu! = %lu (computed by the device, delivered by its interrupt)\n", n, result);
    } else if (_stricmp(argv[1], "dma") == 0 && argc > 2) {
        TGEDU_DMA_REQUEST req;
        TGEDU_DMA_RESULT res;
        DWORD timeout = argc > 4 ? (DWORD)atoi(argv[4]) : 5;
        req.Length = (ULONG)atoi(argv[2]);
        req.Seed   = argc > 3 ? (ULONG)atoi(argv[3]) : 1;
        rc = ioctl_wait(h, IOCTL_TGEDU_DMA_ROUNDTRIP, &req, sizeof(req), &res, sizeof(res), &bytes, timeout * 1000);
        if (rc == WAIT_TIMEOUT) { printf("DMA not done within %lu s: request cancelled\n", timeout); CloseHandle(h); return 3; }
        if (rc != ERROR_SUCCESS) { printf("dma failed, error %lu\n", rc); CloseHandle(h); return 1; }
        if (res.Match) printf("DMA round trip of %lu bytes: MATCH (%lu DMA interrupts)\n", req.Length, res.InterruptsSeen);
        else printf("DMA round trip of %lu bytes: MISMATCH at byte %lu (%lu DMA interrupts)\n",
                    req.Length, res.FirstMismatch, res.InterruptsSeen);
    } else if (_stricmp(argv[1], "fault") == 0 && argc > 2) {
        ULONG f = (_stricmp(argv[2], "none") == 0) ? 0 : (ULONG)strtoul(argv[2] + (toupper(argv[2][0]) == 'E'), NULL, 10);
        rc = ioctl_wait(h, IOCTL_TGEDU_SET_FAULT, &f, sizeof(f), NULL, 0, &bytes, INFINITE);
        printf(rc == ERROR_SUCCESS ? "fault E%lu set (0 = none)\n" : "set fault failed\n", f);
    } else {
        CloseHandle(h);
        goto usage;
    }
    CloseHandle(h);
    return 0;

usage:
    printf("usage:\n  tgedu info\n  tgedu factorial <n> [timeout-s]\n  tgedu dma <length> [seed] [timeout-s]\n"
           "  tgedu fault <none|E1|E2>\n  tgedu msi <on|off>\n  tgedu dmabits <24..32|default>\n  tgedu restart\n");
    return 2;
}
