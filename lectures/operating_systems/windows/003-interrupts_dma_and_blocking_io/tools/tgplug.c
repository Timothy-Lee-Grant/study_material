// LAB 003 COPY: lab 002's tgplug.c plus model 3 (touch controller) and its interrupt-line mode.
// tgplug.c - PRETEND HARDWARE EVENTS. Stands in for your hand plugging in a cable.
//
// LAYER: user mode, but it plays a HARDWARE role in this example. On a real USB bus the
// hub notices a new device electrically and interrupts; on our software bus this program
// tells tgbus.sys "a device with this descriptor just appeared / disappeared".
// Real apps never do this.
//
//   tgplug in  <serial> [model] [level|edge]
//          model 1 = TG sensor (default), 2 = a model no INF knows, 3 = touch controller (lab 003)
//          level|edge (model 3 only): how its interrupt line signals. Default: level.
//          On real hardware the platform firmware describes this (an ACPI GpioInt resource).
//   tgplug out <serial>
//
// Run from an elevated prompt (the bus interface is opened for write).
// Build (Developer Command Prompt):  cl /W4 /I ..\driver\include tgplug.c cfgmgr32.lib
#include <windows.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tg_public.h"

#ifdef _MSC_VER
#pragma comment(lib, "cfgmgr32.lib")
#endif

// Find the TG bus the same way any app finds any device: by interface class.
static HANDLE open_tg_bus(void)
{
    WCHAR paths[2048];                     // one bus is expected; a small fixed buffer is enough
    HANDLE bus;
    if (CM_Get_Device_Interface_ListW((LPGUID)&GUID_DEVINTERFACE_TGBUS, NULL, paths,
                                      ARRAYSIZE(paths), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS ||
        paths[0] == L'\0') {
        printf("no TG bus found. Is Root\\TgBus installed and started?\n");
        return INVALID_HANDLE_VALUE;
    }
    bus = CreateFileW(paths, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                      OPEN_EXISTING, 0, NULL);
    if (bus == INVALID_HANDLE_VALUE)
        printf("CreateFile(%ls) failed, error %lu\n", paths, GetLastError());
    return bus;
}

int main(int argc, char **argv)
{
    HANDLE bus;
    DWORD bytes;
    BOOL ok;

    if (argc < 3 || (strcmp(argv[1], "in") && strcmp(argv[1], "out"))) {
        printf("usage: tgplug in <serial> [model 1|2|3] [level|edge]  |  tgplug out <serial>\n");
        return 2;
    }
    bus = open_tg_bus();
    if (bus == INVALID_HANDLE_VALUE) return 1;

    if (strcmp(argv[1], "in") == 0) {
        TG_DEVICE_DESCRIPTOR d;
        ZeroMemory(&d, sizeof(d));
        d.VendorId     = TG_VENDOR_ID;
        d.ProductId    = (USHORT)(argc > 3 ? atoi(argv[3]) : TG_PRODUCT_SENSOR);
        d.Revision     = 0x01;
        d.SerialNumber = (ULONG)strtoul(argv[2], NULL, 10);
        if (argc > 4 && strcmp(argv[4], "edge") == 0)
            d.Reserved[0] = TG_LINE_EDGE_FALLING;      // read by tgbus.sys for model 3
        else
            d.Reserved[0] = TG_LINE_LEVEL_LOW;
        ok = DeviceIoControl(bus, IOCTL_TGBUS_PLUG_IN, &d, sizeof(d), NULL, 0, &bytes, NULL);
        printf(ok ? "plugged in VID_%04X PID_%04X serial %lu\n"
                  : "plug-in failed for VID_%04X PID_%04X serial %lu", d.VendorId, d.ProductId, d.SerialNumber);
    } else {
        ULONG serial = (ULONG)strtoul(argv[2], NULL, 10);
        ok = DeviceIoControl(bus, IOCTL_TGBUS_UNPLUG, &serial, sizeof(serial), NULL, 0, &bytes, NULL);
        printf(ok ? "unplugged serial %lu\n" : "unplug failed for serial %lu", serial);
    }
    if (!ok) printf(", error %lu\n", GetLastError());
    CloseHandle(bus);
    return ok ? 0 : 1;
}
