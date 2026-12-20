// tgfault.c - ARMS THE LAB'S FAULTS, and gives the harness simple, scriptable verbs.
//
// LAYER: user mode. Run from an elevated prompt (arming opens the sensor for write, and
// start-time faults write to the device's hardware key in the registry).
//
//   tgfault list                          every TG device: serial, model, problem code, driver
//   tgfault arm   <serial> <fault> [pct]  arm a runtime fault (F03-F11), optionally with a % chance
//   tgfault start <serial> <fault|none>   set/clear a start-time fault (F02, F12), then restart
//   tgfault read  <serial> [count] [ms]   read the temperature <count> times, <ms> apart
//   tgfault restart <serial>              restart the device (pnputil /restart-device)
//
// Faults are written F02 ... F12 (or just the number). Exit codes, for scripts:
//   0 = OK, 1 = the operation failed, 2 = usage error, 3 = no TG device with that serial.
//
// Build (Developer Command Prompt):  cl /W4 /I ..\driver\include tgfault.c cfgmgr32.lib advapi32.lib
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "tg_public.h"

#ifdef _MSC_VER
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

#define EXIT_OK 0
#define EXIT_FAILED 1
#define EXIT_USAGE 2
#define EXIT_NOT_FOUND 3

// ---------------------------------------------------------------------------------------------
// Finding a TG device by serial. We ask the PnP manager for every devnode whose enumerator is
// "TGBUS" (the bus driver's prefix), not for interfaces, because a device that failed to start
// (Code 10/43) has no enabled interface but still has a devnode.
// The instance path ends in the serial number as 8 hex digits: ...\2&1a2b3c4d&0&00000002
// ---------------------------------------------------------------------------------------------
static PWSTR get_tgbus_device_ids(void)
{
    ULONG chars = 0;
    PWSTR list = NULL;
    CONFIGRET cr;
    do {
        cr = CM_Get_Device_ID_List_SizeW(&chars, L"TGBUS", CM_GETIDLIST_FILTER_ENUMERATOR);
        if (cr != CR_SUCCESS) return NULL;
        free(list);
        list = (PWSTR)malloc(chars * sizeof(WCHAR));
        if (!list) return NULL;
        cr = CM_Get_Device_ID_ListW(L"TGBUS", list, chars, CM_GETIDLIST_FILTER_ENUMERATOR);
    } while (cr == CR_BUFFER_SMALL);
    if (cr != CR_SUCCESS) { free(list); return NULL; }
    return list;
}

static int ends_with_serial(PCWSTR instanceId, ULONG serial)
{
    WCHAR suffix[16];
    size_t n = wcslen(instanceId);
    swprintf(suffix, 16, L"%08X", serial);
    return n >= 8 && _wcsicmp(instanceId + n - 8, suffix) == 0;
}

// Copies the matching instance path into out (MAX_DEVICE_ID_LEN chars). Returns 1 if found.
static int find_device(ULONG serial, PWSTR out)
{
    PWSTR list = get_tgbus_device_ids();
    int found = 0;
    if (!list) return 0;
    for (PWSTR id = list; *id; id += wcslen(id) + 1) {
        if (ends_with_serial(id, serial)) {
            wcsncpy(out, id, MAX_DEVICE_ID_LEN - 1);
            out[MAX_DEVICE_ID_LEN - 1] = L'\0';
            found = 1;
            break;
        }
    }
    free(list);
    return found;
}

// The interface path of that device's sensor interface (only exists while the device is started).
static int find_interface(PCWSTR instanceId, PWSTR out, ULONG outChars)
{
    if (CM_Get_Device_Interface_ListW((LPGUID)&GUID_DEVINTERFACE_TGSENSOR, (DEVINSTID_W)instanceId,
                                      out, outChars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
        return 0;
    return out[0] != L'\0';
}

static ULONG parse_fault(const char *text)
{
    if (_stricmp(text, "none") == 0) return TG_FAULT_NONE;
    if (text[0] == 'F' || text[0] == 'f') text++;
    return (ULONG)strtoul(text, NULL, 10);
}

static HANDLE open_sensor(ULONG serial, DWORD access, WCHAR *idOut)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    WCHAR path[1024];
    HANDLE h;
    if (!find_device(serial, id)) {
        printf("no TG device with serial %lu\n", serial);
        return NULL;
    }
    if (idOut) wcscpy(idOut, id);
    if (!find_interface(id, path, ARRAYSIZE(path))) {
        printf("serial %lu has no enabled sensor interface (not started? run 'tgfault list')\n", serial);
        return INVALID_HANDLE_VALUE;
    }
    h = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        printf("CreateFile failed, error %lu\n", GetLastError());
    return h;
}

// ---------------------------------------------------------------------------------------------
// Verbs
// ---------------------------------------------------------------------------------------------
static int cmd_list(void)
{
    PWSTR list = get_tgbus_device_ids();
    int count = 0;
    if (!list) { printf("could not query devices\n"); return EXIT_FAILED; }
    printf("%-10s %-6s %-8s %-10s %s\n", "serial", "model", "state", "driver", "instance path");
    for (PWSTR id = list; *id; id += wcslen(id) + 1) {
        DEVINST dn;
        ULONG status = 0, problem = 0, size;
        WCHAR service[64] = L"-";
        DEVPROPTYPE type;
        ULONG serial = (ULONG)wcstoul(id + wcslen(id) - 8, NULL, 16);
        PCWSTR pid = wcsstr(id, L"PID_");
        if (CM_Locate_DevNodeW(&dn, id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
        if (CM_Get_DevNode_Status(&status, &problem, dn, 0) != CR_SUCCESS) { status = 0; problem = 0; }
        size = sizeof(service);
        if (CM_Get_DevNode_PropertyW(dn, &DEVPKEY_Device_Service, &type, (PBYTE)service, &size, 0) != CR_SUCCESS)
            wcscpy(service, L"-");
        {
            char state[24];
            if (status & DN_HAS_PROBLEM)  sprintf(state, "Code %lu", problem);
            else if (status & DN_STARTED) strcpy(state, "OK");
            else                          strcpy(state, "absent");
            printf("%-10lu %-6.4ls %-8s %-10ls %ls\n", serial, pid ? pid + 4 : L"?", state, service, id);
        }
        count++;
    }
    if (count == 0) printf("(no TG devices: is Root\\TgBus installed and started?)\n");
    free(list);
    return EXIT_OK;
}

static int cmd_arm(ULONG serial, ULONG fault, ULONG percent)
{
    TG_FAULT_REQUEST fr = { fault, percent };
    DWORD bytes;
    BOOL ok;
    HANDLE h = open_sensor(serial, GENERIC_READ | GENERIC_WRITE, NULL);
    if (h == NULL) return EXIT_NOT_FOUND;
    if (h == INVALID_HANDLE_VALUE) return EXIT_FAILED;
    ok = DeviceIoControl(h, IOCTL_TGSENSOR_ARM_FAULT, &fr, sizeof(fr), NULL, 0, &bytes, NULL);
    if (ok) printf("armed F%02lu on serial %lu (chance %lu%%)\n", fault, serial, percent);
    else    printf("arming F%02lu failed, error %lu (a non-lab build answers 50 = not supported)\n", fault, GetLastError());
    CloseHandle(h);
    return ok ? EXIT_OK : EXIT_FAILED;
}

static int cmd_read(ULONG serial, int count, int intervalMs)
{
    TG_SENSOR_READING r;
    DWORD bytes;
    int failures = 0;
    HANDLE h = open_sensor(serial, GENERIC_READ, NULL);
    if (h == NULL) return EXIT_NOT_FOUND;
    if (h == INVALID_HANDLE_VALUE) return EXIT_FAILED;
    for (int i = 0; i < count; i++) {
        if (i > 0 && intervalMs > 0) Sleep(intervalMs);
        if (DeviceIoControl(h, IOCTL_TGSENSOR_READ, NULL, 0, &r, sizeof(r), &bytes, NULL) && bytes == sizeof(r))
            printf("read %d: serial %lu %ld.%02ld C\n", i + 1, r.SerialNumber, r.CentiCelsius / 100, r.CentiCelsius % 100);
        else {
            printf("read %d: FAILED, error %lu\n", i + 1, GetLastError());
            failures++;
        }
        fflush(stdout);
    }
    CloseHandle(h);
    return failures ? EXIT_FAILED : EXIT_OK;
}

static int cmd_restart(ULONG serial)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    WCHAR command[MAX_DEVICE_ID_LEN + 64];
    if (!find_device(serial, id)) { printf("no TG device with serial %lu\n", serial); return EXIT_NOT_FOUND; }
    swprintf(command, ARRAYSIZE(command), L"pnputil /restart-device \"%ls\"", id);
    printf("%ls\n", command);
    fflush(stdout);
    return _wsystem(command) == 0 ? EXIT_OK : EXIT_FAILED;
}

// Start-time faults go into HKLM\SYSTEM\CurrentControlSet\Enum\<instance>\Device Parameters,
// which CM_Open_DevNode_Key calls the device's HARDWARE key. The driver reads the same value
// with WdfDeviceOpenRegistryKey(PLUGPLAY_REGKEY_DEVICE) in PrepareHardware.
static int cmd_start(ULONG serial, ULONG fault)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    DEVINST dn;
    HKEY key;
    LONG rc;
    if (fault != TG_FAULT_NONE && fault != TG_FAULT_START_FAILS && fault != TG_FAULT_BOOT_CRASH) {
        printf("start-time faults are F02 and F12 (or none)\n");
        return EXIT_USAGE;
    }
    if (!find_device(serial, id)) { printf("no TG device with serial %lu\n", serial); return EXIT_NOT_FOUND; }
    if (CM_Locate_DevNodeW(&dn, id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS ||
        CM_Open_DevNode_Key(dn, KEY_SET_VALUE, 0, RegDisposition_OpenAlways, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS) {
        printf("could not open the hardware key of %ls (elevated prompt?)\n", id);
        return EXIT_FAILED;
    }
    if (fault == TG_FAULT_NONE)
        rc = RegDeleteValueW(key, TG_START_FAULT_VALUE_NAME);
    else
        rc = RegSetValueExW(key, TG_START_FAULT_VALUE_NAME, 0, REG_DWORD, (const BYTE *)&fault, sizeof(fault));
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS && !(fault == TG_FAULT_NONE && rc == ERROR_FILE_NOT_FOUND)) {
        printf("registry write failed, error %ld\n", rc);
        return EXIT_FAILED;
    }
    if (fault == TG_FAULT_NONE)
        printf("start-time fault cleared on serial %lu\n", serial);
    else
        printf("start-time fault F%02lu set on serial %lu; it fires the next time the device starts\n", fault, serial);
    return EXIT_OK;
}

static void usage(void)
{
    printf("usage:\n"
           "  tgfault list\n"
           "  tgfault arm     <serial> <F03-F11> [percent]\n"
           "  tgfault start   <serial> <F02|F12|none>\n"
           "  tgfault read    <serial> [count] [interval-ms]\n"
           "  tgfault restart <serial>\n");
}

int main(int argc, char **argv)
{
    if (argc >= 2 && _stricmp(argv[1], "list") == 0)
        return cmd_list();
    if (argc >= 4 && _stricmp(argv[1], "arm") == 0)
        return cmd_arm(strtoul(argv[2], NULL, 10), parse_fault(argv[3]),
                       argc >= 5 ? strtoul(argv[4], NULL, 10) : 100);
    if (argc >= 4 && _stricmp(argv[1], "start") == 0)
        return cmd_start(strtoul(argv[2], NULL, 10), parse_fault(argv[3]));
    if (argc >= 3 && _stricmp(argv[1], "read") == 0)
        return cmd_read(strtoul(argv[2], NULL, 10), argc >= 4 ? atoi(argv[3]) : 1,
                        argc >= 5 ? atoi(argv[4]) : 0);
    if (argc >= 3 && _stricmp(argv[1], "restart") == 0)
        return cmd_restart(strtoul(argv[2], NULL, 10));
    usage();
    return EXIT_USAGE;
}
