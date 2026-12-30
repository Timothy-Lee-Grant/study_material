// LAB 002 COPY: unchanged from 001 except the include path in the build line below.
// tgfind.c - AN APPLICATION THAT FINDS DEVICES. What every app does to locate hardware.
//
// LAYER: user mode, an ordinary console program. Listing needs no admin rights; opening the
// device may, depending on its security settings (in the lab, just run it elevated).
//
// An app never scans a bus. By the time it looks, the kernel has already enumerated the
// device, chosen a driver, started it, and the driver has ENABLED a device interface.
// The app asks the PnP manager (through cfgmgr32.dll) for "every enabled interface of
// class GUID_DEVINTERFACE_TGSENSOR" and opens the path it gets back.
//
//   tgfind list    list every ready TG sensor: path, devnode, IDs, driver, tree, a reading
//   tgfind watch   print arrival/removal events live (run it, then use tgplug in another window)
//
// Build (Developer Command Prompt):  cl /W4 /I ..\driver\include tgfind.c cfgmgr32.lib
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <initguid.h>          // defines the GUIDs and DEVPKEYs in this program
#include <devpkey.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "tg_public.h"

#ifdef _MSC_VER
#pragma comment(lib, "cfgmgr32.lib")
#endif

// Returns NUL-separated interface paths ending in an extra NUL (a "multi-sz"), or NULL.
static PWSTR get_interface_list(const GUID *interfaceClass)
{
    PWSTR list = NULL;
    ULONG chars = 0;
    CONFIGRET cr;
    do {
        cr = CM_Get_Device_Interface_List_SizeW(&chars, (LPGUID)interfaceClass, NULL,
                                                CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr != CR_SUCCESS) return NULL;
        free(list);
        list = (PWSTR)malloc(chars * sizeof(WCHAR));
        if (!list) return NULL;
        cr = CM_Get_Device_Interface_ListW((LPGUID)interfaceClass, NULL, list, chars,
                                           CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    } while (cr == CR_BUFFER_SMALL);       // a device arrived between the two calls: ask again
    if (cr != CR_SUCCESS) { free(list); return NULL; }
    return list;
}

static void print_string_property(DEVINST devnode, const DEVPROPKEY *key, const char *label)
{
    WCHAR value[512];
    ULONG size = sizeof(value);
    DEVPROPTYPE type;
    if (CM_Get_DevNode_PropertyW(devnode, key, &type, (PBYTE)value, &size, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_STRING)
        printf("    %-16s %ls\n", label, value);
}

static void print_string_list_property(DEVINST devnode, const DEVPROPKEY *key, const char *label)
{
    WCHAR value[1024];
    ULONG size = sizeof(value);
    DEVPROPTYPE type;
    if (CM_Get_DevNode_PropertyW(devnode, key, &type, (PBYTE)value, &size, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING_LIST)
        return;
    for (PCWSTR item = value; *item; item += wcslen(item) + 1) {
        printf("    %-16s %ls\n", label, item);
        label = "";                        // print the label on the first line only
    }
}

// Walk UP the device tree: sensor -> TG bus -> root. The same tree Device Manager shows
// under View > Devices by connection.
static void print_ancestors(DEVINST devnode)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    DEVINST current = devnode, parent;
    int depth = 0;
    printf("    device tree (this device first, then each parent):\n");
    while (CM_Get_Device_IDW(current, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
        printf("      %*s%ls\n", depth * 2, "", id);
        if (CM_Get_Parent(&parent, current, 0) != CR_SUCCESS) break;
        current = parent;
        depth++;
    }
}

static int cmd_list(void)
{
    PWSTR list = get_interface_list(&GUID_DEVINTERFACE_TGSENSOR);
    int count = 0;
    if (!list) { printf("could not query interfaces\n"); return 1; }

    for (PWSTR path = list; *path; path += wcslen(path) + 1) {
        WCHAR instanceId[MAX_DEVICE_ID_LEN];
        ULONG size = sizeof(instanceId);
        DEVPROPTYPE type;
        DEVINST devnode;
        HANDLE device;
        TG_SENSOR_READING reading;
        DWORD bytes;

        printf("[%d] interface path  %ls\n", ++count, path);

        // Interface -> the device node that owns it -> properties the PnP manager stored.
        if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type,
                                              (PBYTE)instanceId, &size, 0) == CR_SUCCESS &&
            CM_Locate_DevNodeW(&devnode, instanceId, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
            printf("    %-16s %ls\n", "instance path", instanceId);
            print_string_list_property(devnode, &DEVPKEY_Device_HardwareIds,   "hardware IDs");
            print_string_list_property(devnode, &DEVPKEY_Device_CompatibleIds, "compatible IDs");
            print_string_property(devnode, &DEVPKEY_Device_Service,       "driver service");
            print_string_property(devnode, &DEVPKEY_Device_DriverInfPath, "INF in store");
            print_ancestors(devnode);
        }

        // Open the interface path like a file. The I/O manager routes the handle to the
        // top of that device's stack: tgsensor.sys's FDO.
        device = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                             OPEN_EXISTING, 0, NULL);
        if (device == INVALID_HANDLE_VALUE) {
            printf("    CreateFile failed, error %lu\n", GetLastError());
            continue;
        }
        if (DeviceIoControl(device, IOCTL_TGSENSOR_READ, NULL, 0, &reading, sizeof(reading),
                            &bytes, NULL) && bytes == sizeof(reading))
            printf("    reading          serial %lu: %ld.%02ld C\n", reading.SerialNumber,
                   reading.CentiCelsius / 100, reading.CentiCelsius % 100);
        else
            printf("    DeviceIoControl failed, error %lu\n", GetLastError());
        CloseHandle(device);
    }
    if (count == 0) printf("no TG sensor is ready (no enabled interface of that class)\n");
    free(list);
    return 0;
}

// Runs on a thread-pool thread that cfgmgr32 owns, whenever an interface of our class
// is enabled (ARRIVAL) or disabled (REMOVAL).
static DWORD CALLBACK on_interface_event(HCMNOTIFICATION notification, PVOID context,
                                         CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA data,
                                         DWORD dataSize)
{
    (void)notification; (void)context; (void)dataSize;
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL)
        printf("ARRIVAL  %ls\n", data->u.DeviceInterface.SymbolicLink);
    else if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
        printf("REMOVAL  %ls\n", data->u.DeviceInterface.SymbolicLink);
    fflush(stdout);
    return ERROR_SUCCESS;
}

static int cmd_watch(void)
{
    CM_NOTIFY_FILTER filter;
    HCMNOTIFICATION notification;
    PWSTR list;

    ZeroMemory(&filter, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = GUID_DEVINTERFACE_TGSENSOR;

    // Register FIRST, then list what already exists. In the other order, a device that
    // arrives in between would be in neither.
    if (CM_Register_Notification(&filter, NULL, on_interface_event, &notification) != CR_SUCCESS) {
        printf("CM_Register_Notification failed\n");
        return 1;
    }
    list = get_interface_list(&GUID_DEVINTERFACE_TGSENSOR);
    if (list) {
        for (PWSTR path = list; *path; path += wcslen(path) + 1)
            printf("PRESENT  %ls\n", path);
        free(list);
    }
    printf("watching for TG sensors... press Enter to stop\n");
    (void)getchar();
    CM_Unregister_Notification(notification);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "list") == 0)  return cmd_list();
    if (argc == 2 && strcmp(argv[1], "watch") == 0) return cmd_watch();
    printf("usage: tgfind list | tgfind watch\n");
    return 2;
}
