#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
# Adapted from LOOM-8 tools/sampleio.py (MPL-2.0; Copyright (C) 2026 Charles Vestal).
# MATHS-specific fixed-slot bank builder; no device upload or flash writes in this stage.
"""Build and inspect MATHS's fixed 32-slot mono IMA-ADPCM sample bank.

Build:   python tools/maths_sample_bank.py build bank.bin 0=kick.wav 1=snare.wav
Inspect: python tools/maths_sample_bank.py inspect bank.bin

Slots are permanent identities (0..31); omitted slots stay empty. WAV input
may be uncompressed integer PCM (8/16/24/32-bit, mono or multichannel) or native
mono Microsoft IMA ADPCM WAV. Native IMA blocks are copied unchanged; PCM input
uses the existing encoder. Sample rate is retained (4000..48000 Hz). Output is
a compact v2 virtual-bank image (header plus used data).
"""

import argparse
import struct
import sys
import wave
import zlib
from pathlib import Path

BANK_MAGIC = 0x504D534D             # "MSMP"
BANK_VERSION = 2
BANK_VERSION_LEGACY = 1
ENTRY_FLAG_NATIVE_IMA_WAV = 0x01
BANK_SIZE = 100 * 1024
HEADER_SIZE = 2048
TABLE_OFFSET = 64
ENTRY_SIZE = 40
SLOT_COUNT = 32
REGIONS = ((0x93000, 0x4000), (0xE7000, 0x15000))
REGION0_SIZE = REGIONS[0][1]
SECTOR_SIZE = 0x1000
UPDATE_MARK_OFFSET = 0xF06
PAGE_SIZE = 256
CHECKPOINT_INTERVAL = 128
RATE_MIN, RATE_MAX = 4000, 48000
NAME_BYTES = 12

IMA_STEP = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707,
    1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635,
    13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
)
IMA_INDEX = (-1, -1, -1, -1, 2, 4, 6, 8)


def _ima_next(predictor, index, code):
    step = IMA_STEP[index]
    delta = step >> 3
    if code & 4:
        delta += step
    if code & 2:
        delta += step >> 1
    if code & 1:
        delta += step >> 2
    if code & 8:
        predictor -= delta
    else:
        predictor += delta
    predictor = max(-32768, min(32767, predictor))
    index = max(0, min(88, index + IMA_INDEX[code & 7]))
    return predictor, index


def ima_encode(samples):
    """Return (checkpoint bytes, low-nibble-first ADPCM bytes)."""
    predictor = 0
    index = 0
    codes = []
    checkpoints = []
    for number, sample in enumerate(samples):
        if number % CHECKPOINT_INTERVAL == 0:
            checkpoints.append((predictor & 0xFFFF) | (index << 16))
        step = IMA_STEP[index]
        residual = abs(int(sample) - predictor)
        code = 8 if sample < predictor else 0
        for bit, shift in ((4, 0), (2, 1), (1, 2)):
            threshold = step >> shift
            if residual >= threshold:
                code |= bit
                residual -= threshold
        codes.append(code)
        predictor, index = _ima_next(predictor, index, code)
    if len(codes) & 1:
        codes.append(0)
    adpcm = bytearray()
    for pos in range(0, len(codes), 2):
        adpcm.append(codes[pos] | (codes[pos + 1] << 4))
    checkpoint_bytes = b''.join(struct.pack('<I', value) for value in checkpoints)
    return checkpoint_bytes, bytes(adpcm)


def _pcm_to_int16(raw, width):
    if width == 1:
        return [(value - 128) << 8 for value in raw]
    if width == 2:
        count = len(raw) // 2
        return list(struct.unpack('<%dh' % count, raw)) if count else []
    if width == 3:
        out = []
        for pos in range(0, len(raw) - 2, 3):
            value = raw[pos] | (raw[pos + 1] << 8) | (raw[pos + 2] << 16)
            if value & 0x800000:
                value -= 0x1000000
            out.append(max(-32768, min(32767, value >> 8)))
        return out
    if width == 4:
        count = len(raw) // 4
        values = struct.unpack('<%di' % count, raw) if count else ()
        return [max(-32768, min(32767, value >> 16)) for value in values]
    raise ValueError('WAV must use 8-, 16-, 24- or 32-bit integer PCM')


def _wav_chunks(raw):
    if len(raw) < 12 or raw[:4] != b'RIFF' or raw[8:12] != b'WAVE':
        raise ValueError('not a RIFF/WAVE file')
    declared = struct.unpack_from('<I', raw, 4)[0] + 8
    if declared > len(raw) or declared < 12:
        raise ValueError('invalid RIFF/WAVE length')
    pos = 12
    while pos + 8 <= declared:
        tag = raw[pos:pos + 4]
        size = struct.unpack_from('<I', raw, pos + 4)[0]
        start = pos + 8
        end = start + size
        if end > declared:
            raise ValueError('WAV chunk extends beyond RIFF boundary')
        yield tag, raw[start:end]
        pos = end + (size & 1)
    if pos != declared:
        raise ValueError('invalid trailing WAV chunk data')


def read_native_ima_wav(path):
    """Return (rate, samples, block_align, original blocks) for mono MS IMA WAV.

    Return None for non-IMA WAV files so the existing PCM reader can handle them.
    Compressed block bytes are returned verbatim; this function never re-encodes.
    """
    raw = Path(path).read_bytes()
    if len(raw) < 12 or raw[:4] != b'RIFF' or raw[8:12] != b'WAVE':
        return None
    fmt = None
    fact = None
    data_chunks = []
    for tag, payload in _wav_chunks(raw):
        if tag == b'fmt ':
            fmt = payload
        elif tag == b'fact':
            if len(payload) < 4:
                raise ValueError('%s: invalid IMA WAV fact chunk' % path)
            fact = struct.unpack_from('<I', payload, 0)[0]
        elif tag == b'data':
            data_chunks.append(payload)
    if fmt is None or len(fmt) < 2:
        return None
    format_tag = struct.unpack_from('<H', fmt, 0)[0]
    if format_tag != 0x0011:
        return None
    if len(fmt) < 20:
        raise ValueError('%s: truncated Microsoft IMA WAV format chunk' % path)
    tag, channels, rate, _avg_rate, block_align, bits, extra_size = struct.unpack_from('<HHIIHHH', fmt, 0)
    samples_per_block = struct.unpack_from('<H', fmt, 18)[0]
    if tag != 0x0011 or channels != 1 or bits != 4:
        raise ValueError('%s: only mono 4-bit Microsoft IMA ADPCM WAV is supported' % path)
    if (extra_size < 2 or extra_size > len(fmt) - 18 or block_align < 8 or
            block_align > 0x7FFF or samples_per_block != (block_align - 4) * 2 + 1):
        raise ValueError('%s: invalid Microsoft IMA WAV block geometry' % path)
    if not RATE_MIN <= rate <= RATE_MAX:
        raise ValueError('%s: sample rate %d is outside %d..%d Hz' %
                         (path, rate, RATE_MIN, RATE_MAX))
    if fact is None or fact < 1:
        raise ValueError('%s: Microsoft IMA WAV requires a valid fact sample count' % path)
    if len(data_chunks) != 1:
        raise ValueError('%s: Microsoft IMA WAV must contain exactly one data chunk' % path)
    compressed = data_chunks[0]
    if not compressed or len(compressed) % block_align:
        raise ValueError('%s: IMA WAV data is not a whole number of blocks' % path)
    block_count = len(compressed) // block_align
    if not (block_count - 1) * samples_per_block < fact <= block_count * samples_per_block:
        raise ValueError('%s: fact sample count does not match IMA WAV block count' % path)
    for block in range(block_count):
        at = block * block_align
        if compressed[at + 2] > 88 or compressed[at + 3] != 0:
            raise ValueError('%s: invalid IMA WAV block predictor/index header' % path)
    return rate, fact, block_align, compressed


def ima_native_checkpoints(compressed, sample_count, block_align):
    """Build seek states without changing the source Microsoft IMA blocks."""
    samples_per_block = (block_align - 4) * 2 + 1
    predictor = 0
    index = 0
    checkpoints = []
    for number in range(sample_count):
        block = number // samples_per_block
        local = number - block * samples_per_block
        if local == 0:
            at = block * block_align
            predictor = struct.unpack_from('<h', compressed, at)[0]
            index = compressed[at + 2]
        if number % CHECKPOINT_INTERVAL == 0:
            checkpoints.append((predictor & 0xFFFF) | (index << 16))
        if local:
            nibble = local - 1
            packed = compressed[block * block_align + 4 + nibble // 2]
            code = (packed >> ((nibble & 1) * 4)) & 15
            predictor, index = _ima_next(predictor, index, code)
    return b''.join(struct.pack('<I', value) for value in checkpoints)


def read_wav(path):
    """Read integer PCM WAV and mix channels to mono without changing sample rate."""
    try:
        with wave.open(str(path), 'rb') as wav:
            if wav.getcomptype() != 'NONE':
                raise ValueError('compressed WAV is not supported; use uncompressed PCM')
            channels = wav.getnchannels()
            width = wav.getsampwidth()
            rate = wav.getframerate()
            frames = wav.getnframes()
            raw = wav.readframes(frames)
    except (wave.Error, EOFError) as exc:
        raise ValueError('%s: invalid or unsupported WAV (%s)' % (path, exc))
    if channels < 1 or frames < 1:
        raise ValueError('%s: WAV contains no audio' % path)
    if not RATE_MIN <= rate <= RATE_MAX:
        raise ValueError('%s: sample rate %d is outside %d..%d Hz' %
                         (path, rate, RATE_MIN, RATE_MAX))
    if width not in (1, 2, 3, 4):
        raise ValueError('%s: unsupported PCM width %d bytes' % (path, width))
    values = _pcm_to_int16(raw, width)
    frame_count = len(values) // channels
    mono = []
    for frame in range(frame_count):
        start = frame * channels
        mono.append(max(-32768, min(32767,
                    int(round(sum(values[start:start + channels]) / float(channels))))))
    if not mono:
        raise ValueError('%s: WAV contains no complete audio frames' % path)
    return rate, mono


def clean_name(name):
    allowed = ''.join(ch if ch.isalnum() or ch in ' _.-' else '_' for ch in name.lower())
    return (allowed.strip() or 'sample')[:NAME_BYTES - 1]


def _region_starts():
    return (0, REGION0_SIZE, BANK_SIZE)


def _region_of(offset):
    if 0 <= offset < REGION0_SIZE:
        return 0
    if REGION0_SIZE <= offset < BANK_SIZE:
        return 1
    return 2


def virtual_to_physical(offset):
    if not 0 <= offset < BANK_SIZE:
        raise ValueError('virtual bank offset outside 100 KiB map')
    if offset < REGION0_SIZE:
        return REGIONS[0][0] + offset
    return REGIONS[1][0] + offset - REGION0_SIZE


def update_mark_offsets():
    """All 25 sector marker offsets, in the concatenated virtual address space."""
    out = []
    for region_index, (_, size) in enumerate(REGIONS):
        start = 0 if region_index == 0 else REGION0_SIZE
        for sector_offset in range(0, size, SECTOR_SIZE):
            out.append(start + sector_offset + UPDATE_MARK_OFFSET)
    return out


def _place(blobs, padding):
    """Place each checkpoint block wholly in one window; ADPCM may cross the seam once."""
    starts = _region_starts()
    virtual = HEADER_SIZE
    locations = []
    for index, (checkpoint_data, adpcm_data) in enumerate(blobs):
        virtual = (virtual + padding[index] + 3) & ~3
        while True:
            region = _region_of(virtual)
            if region >= 2:
                raise ValueError('sample bank is full')
            region_end = starts[region + 1]
            if virtual + len(checkpoint_data) > region_end:
                if region == 1:
                    raise ValueError('sample bank is full')
                virtual = starts[region + 1]
                continue
            adpcm_offset = virtual + len(checkpoint_data)
            adpcm_region = _region_of(adpcm_offset) if adpcm_offset < BANK_SIZE else 2
            if adpcm_region >= 2:
                raise ValueError('sample bank is full')
            adpcm_limit = starts[min(adpcm_region + 2, 2)]
            if adpcm_offset + len(adpcm_data) > adpcm_limit:
                if adpcm_region == 1:
                    raise ValueError('sample bank is full')
                virtual = starts[1]
                continue
            break
        locations.append((virtual, adpcm_offset))
        virtual = adpcm_offset + len(adpcm_data)
    if virtual > BANK_SIZE:
        raise ValueError('sample bank is full')
    return locations, virtual


def _assemble(entries):
    """entries: slot -> (name, rate, sample_count, checkpoint_bytes, adpcm_bytes)."""
    slots = sorted(entries)
    if len(slots) > SLOT_COUNT or any(slot < 0 or slot >= SLOT_COUNT for slot in slots):
        raise ValueError('sample slots must be unique values in 0..31')
    normalized = {}
    for slot in slots:
        item = entries[slot]
        if len(item) == 5:
            normalized[slot] = item + (0, 0)
        elif len(item) == 7:
            normalized[slot] = item
        else:
            raise ValueError('invalid internal sample entry')
    blobs = [(normalized[slot][3], normalized[slot][4]) for slot in slots]
    padding = [0] * len(blobs)
    for _ in range(4096):
        try:
            locations, end = _place(blobs, padding)
        except ValueError as exc:
            raise ValueError('sample bank is full or a sample cannot fit: %s' % exc)
        image = bytearray(b'\xFF' * end)
        for (ck_data, adpcm_data), (ck_offset, adpcm_offset) in zip(blobs, locations):
            image[ck_offset:ck_offset + len(ck_data)] = ck_data
            image[adpcm_offset:adpcm_offset + len(adpcm_data)] = adpcm_data
        conflict = None
        for marker in update_mark_offsets():
            if marker + 2 <= end and image[marker:marker + 2] == b'AT':
                conflict = marker
                break
        if conflict is None:
            break
        for index, (ck_offset, adpcm_offset) in enumerate(locations):
            data_end = adpcm_offset + len(blobs[index][1])
            if ck_offset <= conflict < data_end:
                padding[index] += 4
                break
        else:
            raise ValueError('update marker conflict was not inside a sample payload')
    else:
        raise ValueError('could not avoid update-record marker bytes in all 25 sectors')

    descriptors = bytearray(ENTRY_SIZE * SLOT_COUNT)
    for slot in slots:
        name, rate, sample_count, ck_data, adpcm_data, encoding, block_align = normalized[slot]
        position = slots.index(slot)
        ck_offset, adpcm_offset = locations[position]
        name_bytes = clean_name(name).encode('ascii', 'replace')[:NAME_BYTES - 1]
        name_field = name_bytes.ljust(NAME_BYTES, b'\0')
        descriptor = struct.pack('<12sIIIIIBBBBHH', name_field, adpcm_offset, ck_offset,
                                 sample_count, 0, 0, 60, encoding, 0, 0, rate, block_align)
        at = slot * ENTRY_SIZE
        descriptors[at:at + ENTRY_SIZE] = descriptor

    data = bytes(image[HEADER_SIZE:])
    header = struct.pack('<IHBBIII', BANK_MAGIC, BANK_VERSION, len(slots), 0,
                         len(data), zlib.crc32(data) & 0xFFFFFFFF, BANK_SIZE)
    header = header.ljust(TABLE_OFFSET, b'\0') + bytes(descriptors)
    header = header.ljust(HEADER_SIZE, b'\0')
    return header + data


def build_bank(slot_files):
    """Build from {slot: WAV path}; slot numbers never move or get compacted."""
    entries = {}
    for slot in sorted(slot_files):
        if not isinstance(slot, int) or not 0 <= slot < SLOT_COUNT:
            raise ValueError('slot must be in 0..31')
        path = Path(slot_files[slot])
        native = read_native_ima_wav(path)
        if native is not None:
            rate, sample_count, block_align, adpcm = native
            checkpoints = ima_native_checkpoints(adpcm, sample_count, block_align)
            entries[slot] = (path.stem, rate, sample_count, checkpoints, adpcm,
                             ENTRY_FLAG_NATIVE_IMA_WAV, block_align)
        else:
            rate, samples = read_wav(path)
            checkpoints, adpcm = ima_encode(samples)
            entries[slot] = (path.stem, rate, len(samples), checkpoints, adpcm, 0, 0)
    if not entries:
        raise ValueError('provide at least one slot=WAV input')
    return _assemble(entries)


def inspect_bank(image):
    if len(image) < HEADER_SIZE:
        raise ValueError('bank image is shorter than its 2048-byte header')
    magic, version, count, flags, data_length, crc, bank_size = struct.unpack_from('<IHBBIII', image, 0)
    if magic != BANK_MAGIC or version not in (BANK_VERSION, BANK_VERSION_LEGACY):
        raise ValueError('not a supported MATHS sample bank (magic/version mismatch)')
    if bank_size != BANK_SIZE or count > SLOT_COUNT or flags != 0:
        raise ValueError('invalid bank header fields')
    if data_length != len(image) - HEADER_SIZE or data_length > BANK_SIZE - HEADER_SIZE:
        raise ValueError('bank data length does not match image size')
    if (zlib.crc32(image[HEADER_SIZE:]) & 0xFFFFFFFF) != crc:
        raise ValueError('bank data CRC-32 mismatch')
    populated = []
    for slot in range(SLOT_COUNT):
        at = TABLE_OFFSET + slot * ENTRY_SIZE
        name, adpcm_offset, checkpoint_offset, samples, loop_start, loop_end, root, flags, bars, slices, rate, reserved = \
            struct.unpack_from('<12sIIIIIBBBBHH', image, at)
        if samples:
            checkpoint_bytes = ((samples + CHECKPOINT_INTERVAL - 1) // CHECKPOINT_INTERVAL) * 4
            if version == BANK_VERSION_LEGACY:
                if flags != 0 or reserved != 0:
                    raise ValueError('invalid legacy descriptor in slot %d' % slot)
                adpcm_bytes = (samples + 1) // 2
            elif flags == 0 and reserved == 0:
                adpcm_bytes = (samples + 1) // 2
            elif flags == ENTRY_FLAG_NATIVE_IMA_WAV and 8 <= reserved <= 0x7FFF:
                samples_per_block = (reserved - 4) * 2 + 1
                adpcm_bytes = ((samples + samples_per_block - 1) // samples_per_block) * reserved
            else:
                raise ValueError('invalid encoding in slot %d' % slot)
            checkpoint_region = _region_of(checkpoint_offset)
            if not (HEADER_SIZE <= checkpoint_offset < BANK_SIZE and
                    adpcm_offset == checkpoint_offset + checkpoint_bytes and
                    checkpoint_region < 2 and
                    checkpoint_offset + checkpoint_bytes <= _region_starts()[checkpoint_region + 1] and
                    adpcm_offset + adpcm_bytes <= BANK_SIZE and
                    adpcm_offset + adpcm_bytes <= len(image) and
                    RATE_MIN <= rate <= RATE_MAX and root == 60 and
                    bars == 0 and slices == 0 and
                    loop_start == 0 and loop_end == 0):
                raise ValueError('invalid descriptor in slot %d' % slot)
            populated.append((slot, name.split(b'\0', 1)[0].decode('ascii', 'replace'),
                              samples, rate, checkpoint_offset, adpcm_offset))
        elif any(image[at:at + ENTRY_SIZE]):
            raise ValueError('empty slot %d has a nonzero descriptor' % slot)
    if len(populated) != count:
        raise ValueError('header sample count does not match populated descriptors')
    for marker in update_mark_offsets():
        if marker + 2 <= len(image) and image[marker:marker + 2] == b'AT':
            raise ValueError('update-record marker collision at virtual offset 0x%X' % marker)
    return populated, data_length, crc


def _parse_slot_spec(spec):
    if '=' not in spec:
        raise argparse.ArgumentTypeError('expected SLOT=FILE.wav, e.g. 0=kick.wav')
    slot_text, filename = spec.split('=', 1)
    try:
        slot = int(slot_text, 10)
    except ValueError:
        raise argparse.ArgumentTypeError('slot must be an integer in 0..31')
    if not 0 <= slot < SLOT_COUNT or not filename:
        raise argparse.ArgumentTypeError('expected SLOT=FILE.wav with slot 0..31')
    return slot, filename


def main(argv=None):
    parser = argparse.ArgumentParser(description='MATHS fixed-slot sample-bank builder')
    sub = parser.add_subparsers(dest='command')
    build_parser = sub.add_parser('build', help='build a bank from SLOT=FILE.wav inputs')
    build_parser.add_argument('output')
    build_parser.add_argument('samples', nargs='+', type=_parse_slot_spec)
    inspect_parser = sub.add_parser('inspect', help='verify and list a bank image')
    inspect_parser.add_argument('image')
    args = parser.parse_args(argv)
    try:
        if args.command == 'build':
            slot_files = {}
            for slot, filename in args.samples:
                if slot in slot_files:
                    raise ValueError('slot %d was specified more than once' % slot)
                slot_files[slot] = filename
            image = build_bank(slot_files)
            populated, used, _ = inspect_bank(image)
            Path(args.output).write_bytes(image)
            print('%s: %d fixed slots populated; %d / %d data bytes used' %
                  (args.output, len(populated), used, BANK_SIZE - HEADER_SIZE))
            for slot, name, samples, rate, _, _ in populated:
                print('  slot %02d  %-11s  %d samples  %d Hz  %.2f s' %
                      (slot, name, samples, rate, samples / float(rate)))
        elif args.command == 'inspect':
            image = Path(args.image).read_bytes()
            populated, used, _ = inspect_bank(image)
            print('%s: valid MATHS bank v%d; %d slots; %d / %d data bytes used' %
                  (args.image, BANK_VERSION, len(populated), used, BANK_SIZE - HEADER_SIZE))
            for slot, name, samples, rate, _, _ in populated:
                print('  slot %02d  %-11s  %d samples  %d Hz  %.2f s' %
                      (slot, name, samples, rate, samples / float(rate)))
        else:
            parser.print_help()
            return 2
    except (OSError, ValueError, wave.Error) as exc:
        print('sample bank error: %s' % exc, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
