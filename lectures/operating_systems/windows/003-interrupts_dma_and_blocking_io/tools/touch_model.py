"""touch_model.py - Track A without a VM: a model of tgbus.sys's touch controller + tgtouch.sys.

It follows the drivers' logic step for step (same burst contents, 64-byte FIFO, 16-byte bus
transfers, level/edge line rules, latched pending edge, initial drain at connect, faults T1-T3),
with time reduced to "one burst every 2 seconds" and the work item running instantly.
Use it to predict what `tgtouch watch` and `tgtouch stats` will show, or to experiment.

    python3 touch_model.py                     # every scenario, 20 simulated seconds each
    python3 touch_model.py edge T1 30          # one scenario: line mode, fault, seconds

What it does NOT model: timing inside a burst, real concurrency, T4 (a crash), Windows itself.
"""
import sys
from serial_packet_parser import PacketParser, State

FIFO_BYTES, READ_CHUNK, ONE_PACKET, BURST_SECONDS = 64, 16, 7, 2
STORM_LIMIT = 10_000          # deliveries in one burst period before we call it a storm


class Chip:
    """tgbus.sys: TgTouchBurstTimer, the FIFO, and the line (Decide / Complete / Connect)."""

    def __init__(self, mode):
        self.mode, self.fifo, self.bursts = mode, [], 0
        self.connected = self.in_service = self.pending_edge = False
        self.produced = self.overflow = self.edges = self.deliveries = 0

    def burst(self):
        self.bursts += 1
        data = [0x00] if self.bursts % 3 == 0 else []          # line noise
        for i in range(3):
            x = 100 + (self.bursts * 13 + i * 7) % 900
            y = 100 + (self.bursts * 29 + i * 11) % 500
            d = [x & 0xFF, x >> 8, y & 0xFF, y >> 8]
            data += [0xAA, 4, *d, (4 + sum(d)) & 0xFF]
        was_empty = not self.fifo
        for b in data:
            self.produced += 1
            if len(self.fifo) < FIFO_BYTES:
                self.fifo.append(b)
            else:
                self.overflow += 1
        edge = was_empty and bool(self.fifo)
        self.edges += edge
        return self.decide(edge)

    def decide(self, new_edge):
        if not self.connected:
            return False
        if self.mode == "level":
            if self.fifo and not self.in_service:
                self.in_service = True
                self.deliveries += 1
                return True
            return False
        if new_edge:
            if not self.in_service:
                self.in_service = True
                self.deliveries += 1
                return True
            self.pending_edge = True
        return False

    def read(self, n):
        out, self.fifo = self.fifo[:n], self.fifo[n:]
        return out

    def complete(self):
        self.in_service = False
        if self.mode == "level":
            return self.decide(False)
        if self.pending_edge and self.connected:
            self.pending_edge, self.in_service = False, True
            self.deliveries += 1
            return True
        return False


class Driver:
    """tgtouch.sys: TgTouchIsr (the drain loop + parser) and its counters."""

    def __init__(self, chip, fault):
        self.chip, self.fault, self.parser = chip, fault, PacketParser()
        self.interrupts = self.isr_runs = self.reads = 0

    def isr(self):
        self.isr_runs += 1
        if self.fault != "T2":
            while True:
                chunk = self.chip.read(ONE_PACKET if self.fault == "T1" else READ_CHUNK)
                self.reads += 1
                if not chunk:
                    break
                if self.fault == "T3":
                    self.parser.state = State.HEADER
                self.parser.feed(chunk)
                if self.fault == "T1":
                    break
        return self.chip.complete()        # True = the line fires again right away


def run(mode, fault, seconds, quiet=False):
    chip = Chip(mode)
    drv = Driver(chip, fault)
    chip.connected = True
    pending = drv.isr()                    # D0Entry: connect, then the initial look
    if chip.decide(False):                 # a level line that's already asserted fires on connect
        pending = True
    rows = []
    for t in range(BURST_SECONDS, seconds + 1, BURST_SECONDS):
        before = (drv.interrupts, drv.parser.stats.packets_ok)
        fire = chip.burst() or pending
        pending, n = False, 0
        while fire and n < STORM_LIMIT:     # each delivery runs the ISR; Complete may re-fire
            drv.interrupts += 1
            n += 1
            fire = drv.isr()
        storm = n >= STORM_LIMIT
        rows.append((t, "storm" if storm else drv.interrupts - before[0],
                     drv.parser.stats.packets_ok - before[1], len(chip.fifo), bool(chip.fifo), chip.overflow))
        if storm:
            pending = True
    if not quiet:
        print(f"\n=== line {mode.upper()}, fault {fault} ===")
        print("  t(s)  interrupts  packets  fifo  asserted  overflow")
        for t, i, p, f, a, o in rows:
            print(f"  {t:4d}  {str(i):>10}  {p:7d}  {f:4d}  {'YES' if a else 'no':>8}  {o:8d}")
        s = drv.parser.stats
        print(f"  total: packets ok {s.packets_ok}, checksum errors {s.checksum_errors}, "
              f"bytes skipped {s.bytes_skipped}, produced {chip.produced}, overflow {chip.overflow}")
    return drv, chip


if __name__ == "__main__":
    if len(sys.argv) >= 3:
        run(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 20)
    else:
        for mode in ("level", "edge"):
            for fault in ("none", "T1", "T2", "T3"):
                run(mode, fault, 20)
