# Track B hardware: adding QEMU's `edu` device to a VM

Track B needs a **QEMU** virtual machine, because `edu` is a device QEMU emulates. VMware Fusion (the lab 001/002 VM) can't provide it, so Track A is the part that runs there.

## Option 1 (recommended): the Linux desktop, KVM + libvirt

Prerequisites: the setup in lab 002's `004-device_failure_triage_linux_host_setup.md` (SVM enabled in the BIOS, KVM working, a Windows 10 x64 VM named `lab002-win` or similar).

1. Check that this QEMU build includes the device:

   ```bash
   qemu-system-x86_64 -device help | grep -w edu        # expect: name "edu", bus PCI
   ```

2. Shut the VM down, then `virsh -c qemu:///system edit lab002-win` and make two changes. Put the QEMU namespace on the root element, and add the `qemu:commandline` block just before `</domain>`:

   ```xml
   <domain type='kvm' xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0'>
     ...
     <qemu:commandline>
       <qemu:arg value='-device'/>
       <qemu:arg value='edu'/>
     </qemu:commandline>
   </domain>
   ```

   This is the device's default: **28-bit DMA** (it can only reach the low 256 MB of guest memory). To give it 32 bits instead, use `<qemu:arg value='edu,dma_mask=0xffffffff'/>`.

3. Start the VM. Device Manager shows a new **PCI device** under *Other devices* with hardware ID `PCI\VEN_1234&DEV_11E8...`, and Code 28 until `tgedu.inf` is installed.

4. Where QEMU writes the device's own messages (for example `EDU: clamping DMA ...`, experiment B6): `/var/log/libvirt/qemu/lab002-win.log` on the Linux host.

Take a snapshot (BIOS firmware, VM shut down) once `tgedu` is installed and working: `virsh -c qemu:///system snapshot-create-as lab002-win lab003-edu`.

## Option 2: QEMU on the Mac (UTM)

UTM runs QEMU, and its VM settings take extra QEMU arguments (`-device edu`). A Windows 11 ARM64 guest under UTM would see the same PCI device, and `tgedu` builds for ARM64 like the other drivers. Expect it to be slow and memory-hungry on an 8 GB Mac. Option 1 is the practical choice.
