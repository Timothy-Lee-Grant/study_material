# scenarios.psd1 - the fault catalog as DATA, so the harness runs it without knowing any fault.
#
# A TEST is a workload with a pass condition (what a real test pass would run).
# A SCENARIO = a known starting state (snapshot) + setup steps (which may arm a fault) + one test.
# ExpectedShape is the answer key: the harness compares it with what it observed, and hides it
# in blind mode. Commands run on the device under test, in the lab's tools folder; {serial} is the
# sensor under test (config.SensorSerial). Serial 1 is the bus's boot-time sensor and stays plugged
# in, which also keeps tgsensor.sys loaded when the sensor under test is unplugged.
@{
    Tests = @{
        # Five reads, 200 ms apart. Pass: exit 0 and every value between MinC and MaxC (default 0-60 C).
        'read'        = @{ Command = '.\tgfault.exe read {serial} 5 200'; TimeoutSec = 30 }
        # 40 reads, one per second: gives faults in the 1-second sampling DPC time to fire.
        'soak'        = @{ Command = '.\tgfault.exe read {serial} 40 1000'; TimeoutSec = 90 }
        # Read, go idle long enough for the device to power down (5 s idle timeout), read again.
        'idle-read'   = @{ Command = '.\tgfault.exe read {serial} 1; Start-Sleep -Seconds 12; .\tgfault.exe read {serial} 3 200'; TimeoutSec = 60 }
        # Read, then pull the sensor out (surprise removal) and give teardown 10 s to go wrong.
        'unplug'      = @{ Command = '.\tgfault.exe read {serial} 2 200; .\tgplug.exe out {serial}; Start-Sleep -Seconds 10; .\tgfind.exe list'; TimeoutSec = 60 }
        # H2's test: same as 'read', but its pass condition is wrong (this sensor reads 22.00-22.40 C).
        'read-strict' = @{ Command = '.\tgfault.exe read {serial} 5 200'; TimeoutSec = 30; MaxC = 21.0 }
    }

    Scenarios = @(
        # ---- Sanity: with no fault, everything must pass. Run this first, always. -----------------
        @{ Id = 'BASE'; Fault = 'none'; Snapshot = 'Baseline'; ExpectedShape = 'PASS'; Test = 'soak'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3') }

        # ---- Not working (no crash) ------------------------------------------------------------------
        @{ Id = 'F01'; Fault = 'model no INF matches'; Snapshot = 'Baseline'; ExpectedShape = 'NOT_WORKING'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial} 2', 'Start-Sleep -Seconds 3') }
        @{ Id = 'F02'; Fault = 'start fails'; Snapshot = 'Baseline'; ExpectedShape = 'NOT_WORKING'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe start {serial} F02', '.\tgfault.exe restart {serial}', 'Start-Sleep -Seconds 3') }
        @{ Id = 'F03'; Fault = 'fails after start'; Snapshot = 'Baseline'; ExpectedShape = 'NOT_WORKING'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F03') }

        # ---- Crash -----------------------------------------------------------------------------------
        @{ Id = 'F04'; Fault = 'bad pointer'; Snapshot = 'Baseline'; ExpectedShape = 'CRASH'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F04') }
        @{ Id = 'F05'; Fault = 'request completed twice'; Snapshot = 'Verifier'; ExpectedShape = 'CRASH'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F05') }
        @{ Id = 'F06'; Fault = 'pageable code at DISPATCH_LEVEL'; Snapshot = 'Verifier'; ExpectedShape = 'CRASH'; Test = 'soak'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F06') }
        @{ Id = 'F07'; Fault = 'wait at DISPATCH_LEVEL'; Snapshot = 'Baseline'; ExpectedShape = 'CRASH'; Test = 'soak'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F07') }

        # ---- Watchdog --------------------------------------------------------------------------------
        @{ Id = 'F08'; Fault = '30-second DPC'; Snapshot = 'Baseline'; ExpectedShape = 'CRASH'; Test = 'soak'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F08') }

        # ---- Hang ------------------------------------------------------------------------------------
        @{ Id = 'F09'; Fault = 'request never completed'; Snapshot = 'Baseline'; ExpectedShape = 'HANG'; Test = 'read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F09') }
        @{ Id = 'F10'; Fault = 'power-down never finishes'; Snapshot = 'Baseline'; ExpectedShape = 'HANG'; Test = 'idle-read'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F10') }

        # ---- Corruption ------------------------------------------------------------------------------
        @{ Id = 'F11'; Fault = 'timer left running in freed memory'; Snapshot = 'Verifier'; ExpectedShape = 'CRASH'; Test = 'unplug'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F11') }

        # ---- Not product bugs: the harness has to tell these apart ------------------------------------
        @{ Id = 'H1'; Fault = 'lab: ssh service stopped'; Snapshot = 'Baseline'; ExpectedShape = 'INFRA'; Test = 'read'; BootTimeoutSec = 60
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', 'Stop-Service sshd -Force') }
        @{ Id = 'H2'; Fault = 'test: wrong pass condition'; Snapshot = 'Baseline'; ExpectedShape = 'FAIL'; Test = 'read-strict'
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3') }
        @{ Id = 'H3'; Fault = 'F04 at a 30% chance'; Snapshot = 'Baseline'; ExpectedShape = 'FLAKY'; Test = 'read'; Repeat = 5
           Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F04 30') }
    )

    # Named sets for -Set.
    Sets = @{
        Smoke = @('BASE', 'F02', 'F04', 'F09')            # one of each common shape: S5's first unattended run
        Core  = @('BASE', 'F01', 'F02', 'F03', 'F04', 'F05', 'F06', 'F07', 'F08', 'F09', 'F10', 'F11', 'H1', 'H2', 'H3')
        Blind = @('F01', 'F02', 'F03', 'F04', 'F05', 'F06', 'F07', 'F08', 'F09', 'F10', 'F11')
    }
}
