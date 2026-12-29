# SPDX-License-Identifier: MPL-2.0
import struct
import tempfile
import unittest
import zlib
import wave
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import maths_sample_bank as bank


class SampleBankBuilderTests(unittest.TestCase):
    def make_wav(self, path, samples, rate=22050, channels=1, width=2):
        if width == 2:
            frames = b''.join(struct.pack('<h', value) for value in samples)
        elif width == 1:
            frames = bytes(max(0, min(255, (value >> 8) + 128)) for value in samples)
        else:
            raise AssertionError('test helper supports 8/16-bit PCM')
        with wave.open(str(path), 'wb') as wav:
            wav.setnchannels(channels)
            wav.setsampwidth(width)
            wav.setframerate(rate)
            wav.writeframes(frames)

    def make_ima_wav(self, path, block_align=64, block_count=2, rate=44100):
        samples_per_block = (block_align - 4) * 2 + 1
        blocks = bytearray()
        for block in range(block_count):
            predictor = -9000 + block * 7000
            index = 15 + block * 9
            blocks.extend(struct.pack('<hBB', predictor, index, 0))
            blocks.extend(bytes((i * 37 + block * 53 + 0x96) & 0xFF
                                for i in range(block_align - 4)))
        sample_count = samples_per_block * block_count
        fmt = struct.pack('<HHIIHHH', 0x11, 1, rate,
                          rate * block_align // samples_per_block,
                          block_align, 4, 2) + struct.pack('<H', samples_per_block)
        chunks = []
        for tag, payload in ((b'fmt ', fmt), (b'fact', struct.pack('<I', sample_count)),
                             (b'data', bytes(blocks))):
            chunks.append(tag + struct.pack('<I', len(payload)) + payload +
                          (b'\0' if len(payload) & 1 else b''))
        body = b'WAVE' + b''.join(chunks)
        path.write_bytes(b'RIFF' + struct.pack('<I', len(body)) + body)
        return bytes(blocks), sample_count

    def test_ima_checkpoints_and_packed_bytes(self):
        checkpoints, adpcm = bank.ima_encode([0, 1000, -1000])
        self.assertEqual(len(checkpoints), 4)
        self.assertEqual(len(adpcm), 2)
        self.assertEqual(struct.unpack('<I', checkpoints)[0], 0)
        self.assertEqual(adpcm[1] >> 4, 0)  # odd sample count pads the high nibble

    def test_pcm_builder_emits_v2_legacy_stream_metadata(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'pcm.wav'
            self.make_wav(path, [0, 1000, -1000, 2000] * 40)
            image = bank.build_bank({0: path})
            self.assertEqual(struct.unpack_from('<H', image, 4)[0], bank.BANK_VERSION)
            at = bank.TABLE_OFFSET
            self.assertEqual(image[at + 33], 0)
            self.assertEqual(struct.unpack_from('<H', image, at + 38)[0], 0)
            bank.inspect_bank(image)

    def test_inspect_keeps_v1_bank_compatibility(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'legacy.wav'
            self.make_wav(path, [1000, -1000] * 40)
            image = bytearray(bank.build_bank({0: path}))
            struct.pack_into('<H', image, 4, bank.BANK_VERSION_LEGACY)
            populated, _, _ = bank.inspect_bank(bytes(image))
            self.assertEqual([item[0] for item in populated], [0])

    def test_native_ima_wav_blocks_are_preserved_and_checkpoints_generated(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'native.wav'
            original, sample_count = self.make_ima_wav(path, block_align=64, block_count=3)
            image = bank.build_bank({5: path})
            populated, _, _ = bank.inspect_bank(image)
            slot, _name, samples, rate, checkpoint_offset, adpcm_offset = populated[0]
            self.assertEqual(slot, 5)
            self.assertEqual(samples, sample_count)
            self.assertEqual(rate, 44100)
            descriptor = bank.TABLE_OFFSET + slot * bank.ENTRY_SIZE
            self.assertEqual(image[descriptor + 33], bank.ENTRY_FLAG_NATIVE_IMA_WAV)
            self.assertEqual(struct.unpack_from('<H', image, descriptor + 38)[0], 64)
            self.assertEqual(image[adpcm_offset:adpcm_offset + len(original)], original)
            expected = bank.ima_native_checkpoints(original, sample_count, 64)
            self.assertEqual(image[checkpoint_offset:checkpoint_offset + len(expected)], expected)
            invalid = bytearray(image)
            struct.pack_into('<H', invalid, descriptor + 38, 0x8000)
            with self.assertRaisesRegex(ValueError, 'invalid encoding'):
                bank.inspect_bank(bytes(invalid))

    def test_build_keeps_fixed_slot_ids_and_crc(self):
        with tempfile.TemporaryDirectory() as temp:
            wav0 = Path(temp) / 'kick.wav'
            wav7 = Path(temp) / 'hat.wav'
            self.make_wav(wav0, [0, 1000, -1000, 2000] * 100)
            self.make_wav(wav7, [500, -500, 1000, -1000] * 80, rate=16000)
            image = bank.build_bank({0: wav0, 7: wav7})
            populated, used, _ = bank.inspect_bank(image)
            self.assertEqual([item[0] for item in populated], [0, 7])
            self.assertGreater(used, 0)
            self.assertEqual(struct.unpack_from('<I', image, 16)[0], bank.BANK_SIZE)
            slot1 = bank.TABLE_OFFSET + bank.ENTRY_SIZE
            self.assertEqual(image[slot1:slot1 + bank.ENTRY_SIZE], bytes(bank.ENTRY_SIZE))
            self.assertEqual(image[bank.TABLE_OFFSET + 7 * bank.ENTRY_SIZE:
                                   bank.TABLE_OFFSET + 8 * bank.ENTRY_SIZE][32], 60)

    def test_24_and_32_bit_pcm_are_reduced_to_int16_correctly(self):
        raw24 = b''.join((value & 0xFFFFFF).to_bytes(3, 'little')
                         for value in (0x7FFFFF, -0x800000, -1, 0x123456))
        self.assertEqual(bank._pcm_to_int16(raw24, 3), [32767, -32768, -1, 0x1234])
        raw32 = struct.pack('<iiii', 0x7FFFFFFF, -0x80000000, -1, 0x12345678)
        self.assertEqual(bank._pcm_to_int16(raw32, 4), [32767, -32768, -1, 0x1234])

    def test_multichannel_pcm_is_mixed_to_mono(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'stereo.wav'
            self.make_wav(path, [12000, -12000, 8000, 4000], channels=2)
            rate, mono = bank.read_wav(path)
            self.assertEqual(rate, 22050)
            self.assertEqual(mono, [0, 6000])

    def test_map_and_all_25_marker_offsets(self):
        self.assertEqual(bank.virtual_to_physical(0), 0x93000)
        self.assertEqual(bank.virtual_to_physical(0x3FFF), 0x96FFF)
        self.assertEqual(bank.virtual_to_physical(0x4000), 0xE7000)
        self.assertEqual(bank.virtual_to_physical(bank.BANK_SIZE - 1), 0xFBFFF)
        markers = bank.update_mark_offsets()
        self.assertEqual(len(markers), 25)
        for marker in markers:
            self.assertEqual(bank.virtual_to_physical(marker) & 0xFFF, bank.UPDATE_MARK_OFFSET)

    def test_builder_moves_payload_away_from_update_marker(self):
        checkpoint_data = bytes(160)
        adpcm_data = bytearray(2560)
        conflict_at = bank.update_mark_offsets()[0] - (bank.HEADER_SIZE + len(checkpoint_data))
        adpcm_data[conflict_at:conflict_at + 2] = b'AT'
        entries = {2: ('marker-test', 22050, 5120, checkpoint_data, bytes(adpcm_data))}
        image = bank._assemble(entries)
        marker = bank.update_mark_offsets()[0]
        self.assertNotEqual(image[marker:marker + 2], b'AT')
        bank.inspect_bank(image)

    def test_adpcm_payload_can_cross_the_two_window_seam(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'seam.wav'
            self.make_wav(path, [1000, -1000] * 20000)
            image = bank.build_bank({4: path})
            populated, _, _ = bank.inspect_bank(image)
            item = populated[0]
            adpcm_offset = item[5]
            adpcm_end = adpcm_offset + (item[2] + 1) // 2
            self.assertLess(adpcm_offset, bank.REGION0_SIZE)
            self.assertGreater(adpcm_end, bank.REGION0_SIZE)
            self.assertLessEqual(adpcm_end, bank.BANK_SIZE)

    def test_crc_corruption_is_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'one.wav'
            self.make_wav(path, [1000, -1000] * 100)
            image = bytearray(bank.build_bank({3: path}))
            image[-1] ^= 1
            with self.assertRaisesRegex(ValueError, 'CRC-32'):
                bank.inspect_bank(bytes(image))

    def test_marker_collision_is_rejected_by_validator(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'long.wav'
            self.make_wav(path, [1000, -1000] * 6000)
            image = bytearray(bank.build_bank({0: path}))
            marker = bank.update_mark_offsets()[0]
            if marker + 2 <= len(image):
                image[marker:marker + 2] = b'AT'
                # Refresh CRC so the marker check, not CRC, is what rejects it.
                struct.pack_into('<I', image, 12,
                                 zlib.crc32(image[bank.HEADER_SIZE:]) & 0xFFFFFFFF)
                with self.assertRaisesRegex(ValueError, 'marker collision'):
                    bank.inspect_bank(bytes(image))


if __name__ == '__main__':
    unittest.main()
