// enumerator.c - THE SOFTWARE THAT FINDS DEVICES. Plays firmware / the OS's PCI bus driver.
//
// LAYER: software running on the CPU. On a PC, UEFI firmware runs this logic first;
// later the OS's PCI bus driver (pci.sys on Windows, drivers/pci on Linux) walks the
// same registers again and builds its own device list.
//
// Rule for this file: it may only use cfg_read32 / cfg_write32 / mmio_read32,
// exactly like real software. It has no pointer to any device.
//
// Build and run:   make && ./pci_sim
#include <stdio.h>
#include <string.h>
#include "sim.h"

// ---------------------------------------------------------------------------------------------
// The resources this enumerator may hand out. On a real PC the firmware's ACPI tables
// describe the root complex's memory window (the host bridge's _CRS); we just pick one.
// ---------------------------------------------------------------------------------------------
#define MMIO_WINDOW_START 0xC0000000u
static uint32_t next_mmio = MMIO_WINDOW_START;  // next free physical address in the window
static uint8_t  next_bus  = 1;                  // next unused bus number (bus 0 is fixed)

typedef struct found_device {                   // what software ends up knowing about one function
    uint8_t  bus, dev, fn;
    uint16_t vendor, device, subsys_vendor, subsys_id;
    uint8_t  cls, subcls, rev;
    int      is_bridge;
    uint32_t bar0_base, bar0_size;
    int      depth;
} found_device;

static found_device found[64];
static int found_count;

static uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// Ask a BAR how big it is, then give it an address. Returns the size (0 = BAR unused).
static uint32_t size_and_assign_bar(uint8_t bus, uint8_t dev, int bar, uint32_t *base_out, int depth)
{
    uint8_t off = PCI_BAR0 + 4 * bar;

    uint32_t original = cfg_read32(bus, dev, 0, off);
    cfg_write32(bus, dev, 0, off, 0xFFFFFFFFu);            // step 1: write all ones
    uint32_t readback = cfg_read32(bus, dev, 0, off);      // step 2: read back what stuck
    cfg_write32(bus, dev, 0, off, original);               // (restore while we think)
    if (readback == 0) return 0;                           // nothing stuck: no BAR here

    uint32_t mask = readback & ~0xFu;                      // step 3: drop the 4 type bits
    uint32_t size = ~mask + 1;                             // step 4: lowest set bit = size
    uint32_t base = align_up(next_mmio, size);             // step 5: naturally aligned slot
    cfg_write32(bus, dev, 0, off, base);                   // step 6: program the BAR
    next_mmio = base + size;

    printf("%*s  BAR%d: wrote FFFFFFFF, read back %08X -> size %u KB -> assigned %08X..%08X\n",
           depth * 4, "", bar, readback, size / 1024, base, base + size - 1);
    *base_out = base;
    return size;
}

static void scan_bus(uint8_t bus, int depth);

static void configure_bridge(uint8_t bus, uint8_t dev, int depth)
{
    uint8_t secondary = next_bus++;
    // Temporarily claim every bus number above `secondary`, so config accesses for
    // anything behind this bridge are forwarded while we explore.
    cfg_write32(bus, dev, 0, PCI_BRIDGE_BUSES, (0xFFu << 16) | ((uint32_t)secondary << 8) | bus);
    printf("%*s  bridge: secondary bus = %u, exploring behind it...\n", depth * 4, "", secondary);

    next_mmio = align_up(next_mmio, 1u << 20);             // bridge windows have 1 MB granularity
    uint32_t window_base = next_mmio;

    scan_bus(secondary, depth + 1);                        // depth-first: the tree below first

    uint8_t subordinate = next_bus - 1;                    // highest bus number found below
    cfg_write32(bus, dev, 0, PCI_BRIDGE_BUSES, ((uint32_t)subordinate << 16) | ((uint32_t)secondary << 8) | bus);

    next_mmio = align_up(next_mmio, 1u << 20);
    if (next_mmio == window_base) next_mmio += 1u << 20;   // keep a 1 MB window even if empty
    uint32_t window_limit = next_mmio - 1;
    cfg_write32(bus, dev, 0, PCI_BRIDGE_MEMWIN,
                ((window_limit >> 16) & 0xFFF0u) << 16 | ((window_base >> 16) & 0xFFF0u));
    printf("%*s  bridge: buses %u..%u, memory window %08X..%08X\n",
           depth * 4, "", secondary, subordinate, window_base, window_limit);
}

static void scan_bus(uint8_t bus, int depth)
{
    for (uint8_t dev = 0; dev < 32; dev++) {
        uint32_t id = cfg_read32(bus, dev, 0, PCI_ID);
        if ((id & 0xFFFF) == 0xFFFF) continue;             // all ones = nobody home

        found_device *f = &found[found_count++];
        memset(f, 0, sizeof *f);
        f->bus = bus; f->dev = dev; f->fn = 0; f->depth = depth;
        f->vendor = id & 0xFFFF;
        f->device = id >> 16;
        uint32_t cr = cfg_read32(bus, dev, 0, PCI_CLASS_REV);
        f->cls = cr >> 24; f->subcls = (cr >> 16) & 0xFF; f->rev = cr & 0xFF;
        uint8_t layout = (cfg_read32(bus, dev, 0, PCI_HEADER) >> 16) & 0x7F;
        f->is_bridge = (layout == PCI_HEADER_BRIDGE);

        printf("%*s%02X:%02X.0  vendor %04X device %04X class %02X.%02X  %s\n",
               depth * 4, "", bus, dev, f->vendor, f->device, f->cls, f->subcls,
               f->is_bridge ? "(bridge)" : "");

        if (f->is_bridge) {
            configure_bridge(bus, dev, depth);
        } else {
            uint32_t ss = cfg_read32(bus, dev, 0, PCI_SUBSYSTEM);
            f->subsys_vendor = ss & 0xFFFF; f->subsys_id = ss >> 16;
            for (int bar = 0; bar < PCI_NUM_BARS; bar++) {
                uint32_t base = 0;
                uint32_t size = size_and_assign_bar(bus, dev, bar, &base, depth);
                if (bar == 0 && size) { f->bar0_base = base; f->bar0_size = size; }
            }
        }
        // Finally: allow the function to respond to its memory range(s).
        uint32_t cmd = cfg_read32(bus, dev, 0, PCI_COMMAND_STATUS);
        cfg_write32(bus, dev, 0, PCI_COMMAND_STATUS, cmd | PCI_CMD_MEMORY);
    }
}

// ---------------------------------------------------------------------------------------------
// After enumeration: what an OS does with the list.
// ---------------------------------------------------------------------------------------------
typedef struct driver_match { uint16_t vendor, device; const char *driver; } driver_match;
static const driver_match match_table[] = {         // like INF files (Windows) or modalias tables (Linux)
    { 0x8086, 0x100E, "e1000 network driver" },
    { 0x7467, 0x0001, "tgsensor driver" },
};

static const char *find_driver(const found_device *f)
{
    for (size_t i = 0; i < sizeof match_table / sizeof match_table[0]; i++)
        if (match_table[i].vendor == f->vendor && match_table[i].device == f->device)
            return match_table[i].driver;
    return f->is_bridge || f->cls == PCI_CLASS_BRIDGE ? "(bus driver handles it)" : "NO DRIVER FOUND";
}

int main(void)
{
    // ---- Build the machine (this is the "motherboard", not software) ----
    static pci_bus bus0, behind_bridge;
    pci_device *sensor = make_tg_sensor(1001);
    bus0.slot[0] = make_host_bridge();
    bus0.slot[2] = make_nic();
    bus0.slot[3] = make_pci_bridge(&behind_bridge);
    behind_bridge.slot[0] = sensor;
    bus_attach_root(&bus0);
    (void)sensor;                       // from here on, software never touches these pointers

    printf("=== Before enumeration ===\n");
    printf("config read 00:03.0 vendor/device = %08X  (the bridge answers; config needs no address)\n",
           cfg_read32(0, 3, 0, PCI_ID));
    printf("config read 01:00.0 vendor/device = %08X  (bus 1 does not exist yet: no bridge forwards it)\n",
           cfg_read32(1, 0, 0, PCI_ID));
    printf("memory read at C0100000          = %08X  (nobody decodes this address yet)\n\n",
           mmio_read32(0xC0100000u));

    printf("=== Enumeration: depth-first scan from bus 0 ===\n");
    scan_bus(0, 0);

    printf("\n=== What software now knows (and how each OS names it) ===\n");
    for (int i = 0; i < found_count; i++) {
        found_device *f = &found[i];
        char winid[96];
        if (f->is_bridge)
            snprintf(winid, sizeof winid, "PCI\\VEN_%04X&DEV_%04X&REV_%02X", f->vendor, f->device, f->rev);
        else
            snprintf(winid, sizeof winid, "PCI\\VEN_%04X&DEV_%04X&SUBSYS_%04X%04X&REV_%02X",
                     f->vendor, f->device, f->subsys_id, f->subsys_vendor, f->rev);
        printf("  Linux 0000:%02x:%02x.%x   Windows %-48s -> %s\n",
               f->bus, f->dev, f->fn, winid, find_driver(f));
        if (f->bar0_size)
            printf("                         BAR0 = %08X (%u KB)\n", f->bar0_base, f->bar0_size / 1024);
    }

    printf("\n=== A driver uses the address it was given ===\n");
    for (int i = 0; i < found_count; i++) {
        found_device *f = &found[i];
        if (f->vendor != 0x7467) continue;
        uint32_t base = f->bar0_base;
        uint32_t idreg = mmio_read32(base + 0x00);
        char tag[5] = { (char)idreg, (char)(idreg >> 8), (char)(idreg >> 16), (char)(idreg >> 24), 0 };
        printf("tgsensor: BAR0 at %08X\n", base);
        printf("  read %08X (ID register)     = %08X '%s'\n", base + 0x00, idreg, tag);
        printf("  read %08X (serial register) = %u\n", base + 0x04, mmio_read32(base + 0x04));
        for (int k = 0; k < 3; k++) {
            uint32_t t = mmio_read32(base + 0x08);
            printf("  read %08X (temperature)     = %u -> %u.%02u C\n", base + 0x08, t, t / 100, t % 100);
        }
        printf("  read %08X (past the BAR)    = %08X (still unclaimed)\n", base + 0x2000, mmio_read32(base + 0x2000));
    }
    return 0;
}
