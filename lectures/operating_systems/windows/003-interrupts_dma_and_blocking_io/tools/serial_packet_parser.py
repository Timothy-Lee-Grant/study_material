"""serial_packet_parser.py - the packet parser from tgtouch.sys, in Python, with tests.

The byte stream (from a FIFO, a UART, an I2C read...) carries packets:

    [0xAA] [len] [len data bytes] [checksum]      checksum = (len + sum(data)) & 0xFF

Bytes arrive in arbitrary chunks: a packet can start in one chunk and end in the next, and stray
bytes (noise) can appear between packets. So the parser is a STATE MACHINE that keeps its state
between calls to feed(), and that drops bytes until it sees a header again.

Run the tests:   python3 serial_packet_parser.py
"""
from dataclasses import dataclass, field
from enum import Enum, auto

HEADER = 0xAA
MAX_DATA = 8


class State(Enum):
    HEADER = auto()      # looking for 0xAA; anything else is skipped
    LENGTH = auto()      # the next byte is the data length
    DATA = auto()        # collecting `length` data bytes
    CHECKSUM = auto()    # the next byte must equal the running sum


@dataclass
class Stats:
    packets_ok: int = 0
    checksum_errors: int = 0   # also counts impossible lengths
    bytes_skipped: int = 0     # dropped while looking for a header


@dataclass
class PacketParser:
    state: State = State.HEADER
    length: int = 0
    data: list = field(default_factory=list)
    running_sum: int = 0
    stats: Stats = field(default_factory=Stats)

    def feed(self, chunk):
        """Feed any number of bytes; return the list of complete, valid packets (as bytes)."""
        packets = []
        for b in chunk:
            packet = self._step(b)
            if packet is not None:
                packets.append(packet)
        return packets

    def _step(self, b):
        if self.state is State.HEADER:
            if b == HEADER:
                self.state = State.LENGTH
            else:
                self.stats.bytes_skipped += 1
            return None
        if self.state is State.LENGTH:
            if b == 0 or b > MAX_DATA:               # impossible: we were not really at a header
                self.stats.checksum_errors += 1
                self.state = State.HEADER
                return None
            self.length, self.data, self.running_sum = b, [], b
            self.state = State.DATA
            return None
        if self.state is State.DATA:
            self.data.append(b)
            self.running_sum = (self.running_sum + b) & 0xFF
            if len(self.data) == self.length:
                self.state = State.CHECKSUM
            return None
        # State.CHECKSUM
        self.state = State.HEADER
        if b != self.running_sum:
            self.stats.checksum_errors += 1
            return None
        self.stats.packets_ok += 1
        return bytes(self.data)


def make_packet(data):
    """Build one packet around `data` (1..8 bytes)."""
    return bytes([HEADER, len(data), *data, (len(data) + sum(data)) & 0xFF])


# ------------------------------------------------------------------------------------------------
# Tests: each one is a situation the parser must survive.
# ------------------------------------------------------------------------------------------------
def test_one_packet():
    p = PacketParser()
    assert p.feed(make_packet([1, 2, 3, 4])) == [bytes([1, 2, 3, 4])]


def test_noise_before_header():
    # A stray 0x00 in front of the header, like [0x00, 0xAA, ...]: skipped, then the packet parses.
    p = PacketParser()
    assert p.feed(bytes([0x00]) + make_packet([9, 9])) == [bytes([9, 9])]
    assert p.stats.bytes_skipped == 1


def test_packet_split_across_chunks():
    # The state survives between feed() calls: this is what fault T3 breaks.
    stream = make_packet([10, 20, 30, 40]) + make_packet([50, 60])
    p = PacketParser()
    got = []
    for i in range(0, len(stream), 3):            # arrive 3 bytes at a time
        got += p.feed(stream[i:i + 3])
    assert got == [bytes([10, 20, 30, 40]), bytes([50, 60])]


def test_bad_checksum_is_dropped_and_parser_recovers():
    bad = bytearray(make_packet([1, 2, 3]))
    bad[-1] ^= 0xFF                               # corrupt the checksum
    p = PacketParser()
    assert p.feed(bytes(bad) + make_packet([7])) == [bytes([7])]
    assert p.stats.checksum_errors == 1


def test_impossible_length_resyncs():
    p = PacketParser()
    assert p.feed(bytes([HEADER, 200]) + make_packet([5])) == [bytes([5])]
    assert p.stats.checksum_errors == 1


def test_parser_that_forgets_state_loses_split_packets():
    # Fault T3 in tgtouch.sys: reset the state at the start of every chunk.
    stream = b"".join(make_packet([i, i + 1, i + 2, i + 3]) for i in range(0, 30, 10))
    good, forgetful = PacketParser(), PacketParser()
    got_good, got_forgetful = [], []
    for i in range(0, len(stream), 16):            # 16-byte bus transfers, as in the driver
        got_good += good.feed(stream[i:i + 16])
        forgetful.state = State.HEADER             # <- the bug
        got_forgetful += forgetful.feed(stream[i:i + 16])
    assert len(got_good) == 3
    assert len(got_forgetful) < 3


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_")]
    for t in tests:
        t()
        print(f"  ok  {t.__name__}")
    print(f"{len(tests)} tests passed")
