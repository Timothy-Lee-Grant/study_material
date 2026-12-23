# config.example.psd1 - copy to config.psd1 and fill in YOUR values. (config.psd1 is git-ignored:
# it holds a user name and an IP address.)
@{
    # The hypervisor's command line plays the lab's "remote power and re-flash".
    # VMware Fusion (Mac):
    Hypervisor = 'VMware'
    VmxPath    = '/path/to/Windows 11 ARM.vmwarevm/Windows 11 ARM.vmx'
    VmrunPath  = '/Applications/VMware Fusion.app/Contents/Library/vmrun'
    # ... or KVM/libvirt (Linux). Snapshots are then libvirt snapshot names (BIOS firmware only):
    # Hypervisor = 'Libvirt'
    # VmName     = 'lab002-win'           # the name in `virsh list --all`
    # LibvirtUri = 'qemu:///system'       # default

    # Known states to revert to before every scenario (create them in S0 / S2, see the lecture).
    Snapshots = @{
        Baseline = 'lab002-baseline'      # lab drivers installed, Driver Verifier OFF
        Verifier = 'lab002-verifier'      # same, plus: verifier /standard /driver tgsensor.sys
    }

    # How the controller reaches the device under test.
    SshTarget  = 'labuser@192.168.0.10'   # an administrator account on the VM
    SshOptions = @('-o', 'ConnectTimeout=5', '-o', 'BatchMode=yes', '-o', 'ServerAliveInterval=5', '-o', 'ServerAliveCountMax=2')

    # Where the lab lives on the VM: tools\, harness\dut\, symbols\, evidence\ underneath.
    DutLabRoot = 'C:\lab\002'

    SensorSerial   = 2                    # the sensor the harness plugs in and tests
    BootTimeoutSec = 300                  # how long to wait for the VM to come back after a crash
    KeepFullDumps  = $false               # $true copies MEMORY.DMP / live dumps back (hundreds of MB each)
    ResultsRoot    = './results'          # on the controller, relative to the harness folder
}
