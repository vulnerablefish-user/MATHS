/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "plat.h"
#include "sample_bank.h"

#define TEST_FLASH_SIZE 0xFC000u
static uint8_t flash_image[TEST_FLASH_SIZE];

const uint8_t *plat_data(uint32_t off)
{
    if (off >= MATHS_SAMPLE_REGION0_BASE &&
        off < MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_REGION0_SIZE)
        return flash_image + off;
    if (off >= MATHS_SAMPLE_REGION1_BASE &&
        off < MATHS_SAMPLE_REGION1_BASE + MATHS_SAMPLE_REGION1_SIZE)
        return flash_image + off;
    return 0;
}

static uint8_t *test_virtual_ptr(uint32_t virtual_offset)
{
    uint32_t physical;
    assert(maths_sample_bank_physical(virtual_offset, &physical));
    return flash_image + physical;
}

static void wr16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void wr32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint32_t crc32_test_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        unsigned bit;
        crc ^= p[i];
        for (bit = 0; bit < 8u; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc;
}

static uint32_t bank_crc_test(uint32_t length)
{
    uint32_t offset = MATHS_SAMPLE_BANK_HEADER_SIZE;
    uint32_t crc = 0xFFFFFFFFu;
    while (length) {
        uint32_t room = offset < MATHS_SAMPLE_REGION0_SIZE ?
                        MATHS_SAMPLE_REGION0_SIZE - offset : MATHS_SAMPLE_BANK_SIZE - offset;
        uint32_t physical, chunk = length < room ? length : room;
        assert(maths_sample_bank_physical(offset, &physical));
        crc = crc32_test_update(crc, flash_image + physical, chunk);
        offset += chunk;
        length -= chunk;
    }
    return crc ^ 0xFFFFFFFFu;
}

static void install_test_bank(void)
{
    uint8_t *header;
    uint8_t *entry;
    uint32_t data_length = 0x4014u - MATHS_SAMPLE_BANK_HEADER_SIZE;
    uint32_t i;

    memset(flash_image, 0xFF, sizeof flash_image);
    header = test_virtual_ptr(0u);
    memset(header, 0, MATHS_SAMPLE_BANK_HEADER_SIZE);
    wr32(header + MATHS_SAMPLE_HDR_MAGIC, MATHS_SAMPLE_BANK_MAGIC);
    wr16(header + MATHS_SAMPLE_HDR_VERSION, MATHS_SAMPLE_BANK_VERSION);
    header[MATHS_SAMPLE_HDR_COUNT] = 1u;
    header[MATHS_SAMPLE_HDR_FLAGS] = 0u;
    wr32(header + MATHS_SAMPLE_HDR_DATA_LENGTH, data_length);
    wr32(header + MATHS_SAMPLE_HDR_BANK_SIZE, MATHS_SAMPLE_BANK_SIZE);

    entry = header + MATHS_SAMPLE_BANK_HEADER_TABLE;
    memcpy(entry, "seam-test", 9u);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, 0x3FF4u);
    wr32(entry + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET, 0x3FF0u);
    wr32(entry + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT, 64u);
    wr32(entry + MATHS_SAMPLE_ENTRY_LOOP_START, 0u);
    wr32(entry + MATHS_SAMPLE_ENTRY_LOOP_END, 0u);
    entry[MATHS_SAMPLE_ENTRY_ROOT_NOTE] = 60u;
    entry[MATHS_SAMPLE_ENTRY_FLAGS] = 0u;
    entry[MATHS_SAMPLE_ENTRY_BARS] = 0u;
    entry[MATHS_SAMPLE_ENTRY_SLICE_COUNT] = 0u;
    wr16(entry + MATHS_SAMPLE_ENTRY_RATE, 22050u);
    wr16(entry + MATHS_SAMPLE_ENTRY_RESERVED, 0u);

    /* One checkpoint and 32 ADPCM bytes, with ADPCM crossing the XDATA seam. */
    wr32(test_virtual_ptr(0x3FF0u), 0x00000000u);
    for (i = 0; i < 32u; ++i)
        *test_virtual_ptr(0x3FF4u + i) = (uint8_t)(i * 3u + 1u);

    wr32(header + MATHS_SAMPLE_HDR_DATA_CRC32, bank_crc_test(data_length));
}

static void install_native_ima_wav_bank(void)
{
    uint8_t *header;
    uint8_t *entry;
    uint32_t data_length = 0x3100u - MATHS_SAMPLE_BANK_HEADER_SIZE;
    uint32_t i;

    memset(flash_image, 0xFF, sizeof flash_image);
    header = test_virtual_ptr(0u);
    memset(header, 0, MATHS_SAMPLE_BANK_HEADER_SIZE);
    wr32(header + MATHS_SAMPLE_HDR_MAGIC, MATHS_SAMPLE_BANK_MAGIC);
    wr16(header + MATHS_SAMPLE_HDR_VERSION, MATHS_SAMPLE_BANK_VERSION);
    header[MATHS_SAMPLE_HDR_COUNT] = 1u;
    header[MATHS_SAMPLE_HDR_FLAGS] = 0u;
    wr32(header + MATHS_SAMPLE_HDR_DATA_LENGTH, data_length);
    wr32(header + MATHS_SAMPLE_HDR_BANK_SIZE, MATHS_SAMPLE_BANK_SIZE);

    entry = header + MATHS_SAMPLE_BANK_HEADER_TABLE;
    memcpy(entry, "kick-native", 11u);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, 0x2100u);
    wr32(entry + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET, 0x2000u);
    wr32(entry + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT, 8178u);
    entry[MATHS_SAMPLE_ENTRY_ROOT_NOTE] = 60u;
    entry[MATHS_SAMPLE_ENTRY_FLAGS] = MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV;
    wr16(entry + MATHS_SAMPLE_ENTRY_RATE, 44100u);
    wr16(entry + MATHS_SAMPLE_ENTRY_RESERVED, 2048u);

    /* 64 seek checkpoints followed by two untouched 2048-byte WAV blocks. */
    for (i = 0u; i < 256u; ++i)
        *test_virtual_ptr(0x2000u + i) = (uint8_t)(i * 13u);
    for (i = 0u; i < 4096u; ++i)
        *test_virtual_ptr(0x2100u + i) = (uint8_t)(i * 7u + 3u);
    wr32(header + MATHS_SAMPLE_HDR_DATA_CRC32, bank_crc_test(data_length));
}

static void test_native_ima_wav_descriptor(void)
{
    maths_sample_entry_t entry;
    install_native_ima_wav_bank();
    assert(maths_sample_bank_init());
    assert(maths_sample_bank_get(0u, &entry));
    assert(entry.sample_count == 8178u);
    assert(entry.sample_rate == 44100u);
    assert(entry.encoding == MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV);
    assert(entry.block_align == 2048u);

    /* Unknown encodings and impossible block geometry must fail validation. */
    *test_virtual_ptr(MATHS_SAMPLE_BANK_HEADER_TABLE + MATHS_SAMPLE_ENTRY_FLAGS) = 2u;
    assert(!maths_sample_bank_init());
    install_native_ima_wav_bank();
    wr16(test_virtual_ptr(MATHS_SAMPLE_BANK_HEADER_TABLE + MATHS_SAMPLE_ENTRY_RESERVED), 3u);
    assert(!maths_sample_bank_init());
    install_native_ima_wav_bank();
    wr16(test_virtual_ptr(MATHS_SAMPLE_BANK_HEADER_TABLE + MATHS_SAMPLE_ENTRY_RESERVED), 0x8000u);
    assert(!maths_sample_bank_init());

    /* v1 banks remain readable and retain the legacy continuous-stream mode. */
    install_test_bank();
    wr16(test_virtual_ptr(MATHS_SAMPLE_HDR_VERSION), MATHS_SAMPLE_BANK_VERSION_LEGACY);
    wr32(test_virtual_ptr(MATHS_SAMPLE_HDR_DATA_CRC32), bank_crc_test(0x3814u));
    assert(maths_sample_bank_init());
    assert(maths_sample_bank_get(0u, &entry));
    assert(entry.encoding == 0u && entry.block_align == 0u);
}

static void test_crc_vector(void)
{
    static const uint8_t vector[] = "123456789";
    assert((crc32_test_update(0xFFFFFFFFu, vector, 9u) ^ 0xFFFFFFFFu) == 0xCBF43926u);
}

static void test_empty_flash(void)
{
    memset(flash_image, 0xFF, sizeof flash_image);
    assert(!maths_sample_bank_init());
    assert(!maths_sample_bank_ready());
    assert(maths_sample_bank_count() == 0u);
}

static void test_valid_bank_and_seam_read(void)
{
    maths_sample_entry_t entry;
    uint8_t bytes[32];
    uint32_t i;
    install_test_bank();
    assert(maths_sample_bank_init());
    assert(maths_sample_bank_ready());
    assert(maths_sample_bank_count() == 1u);
    assert(maths_sample_bank_get(0u, &entry));
    assert(memcmp(entry.name, "seam-test", 9u) == 0);
    assert(entry.sample_count == 64u);
    assert(entry.sample_rate == 22050u);
    assert(entry.root_note == 60u);
    assert(entry.checkpoint_offset == 0x3FF0u);
    assert(entry.adpcm_offset == 0x3FF4u);
    assert(!maths_sample_bank_get(1u, &entry));
    assert(!maths_sample_bank_get(32u, &entry));
    assert(maths_sample_bank_read(0x3FF4u, bytes, sizeof bytes));
    for (i = 0; i < sizeof bytes; ++i)
        assert(bytes[i] == (uint8_t)(i * 3u + 1u));
    assert(!maths_sample_bank_read(0x4014u, bytes, 1u));
    assert(!maths_sample_bank_read(0x3FF4u, 0, 1u));
}

static void test_crc_corruption_rejected(void)
{
    install_test_bank();
    *test_virtual_ptr(0x3FF4u) ^= 0x01u;
    assert(!maths_sample_bank_init());
    assert(!maths_sample_bank_ready());
}

static void test_marker_in_unused_tail_rejected(void)
{
    uint32_t marker;
    install_test_bank();
    assert(maths_sample_bank_update_mark(24u, &marker));
    flash_image[marker] = (uint8_t)'A';
    flash_image[marker + 1u] = (uint8_t)'T';
    assert(!maths_sample_bank_init());
}

static void test_invalid_descriptor_rejected(void)
{
    uint8_t *entry;
    install_test_bank();
    entry = test_virtual_ptr(MATHS_SAMPLE_BANK_HEADER_TABLE);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, 0x3FF8u);
    /* The descriptor no longer places ADPCM immediately after its checkpoint. */
    wr32(test_virtual_ptr(0u) + MATHS_SAMPLE_HDR_DATA_CRC32,
         bank_crc_test(0x4014u - MATHS_SAMPLE_BANK_HEADER_SIZE));
    assert(!maths_sample_bank_init());
}

static void test_checkpoint_block_must_not_cross_window(void)
{
    uint8_t *header;
    uint8_t *entry;
    uint32_t data_length = 0x4045u - MATHS_SAMPLE_BANK_HEADER_SIZE;
    uint32_t i;
    install_test_bank();
    header = test_virtual_ptr(0u);
    entry = header + MATHS_SAMPLE_BANK_HEADER_TABLE;
    wr32(entry + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET, 0x3FFCu);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, 0x4004u);
    wr32(entry + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT, 129u);
    wr32(header + MATHS_SAMPLE_HDR_DATA_LENGTH, data_length);
    for (i = 0; i < 8u; ++i)
        *test_virtual_ptr(0x3FFCu + i) = (uint8_t)i;
    for (i = 0; i < 65u; ++i)
        *test_virtual_ptr(0x4004u + i) = (uint8_t)(i + 1u);
    wr32(header + MATHS_SAMPLE_HDR_DATA_CRC32, bank_crc_test(data_length));
    assert(!maths_sample_bank_init());
}

int main(void)
{
    test_crc_vector();
    test_empty_flash();
    test_valid_bank_and_seam_read();
    test_native_ima_wav_descriptor();
    test_crc_corruption_rejected();
    test_marker_in_unused_tail_rejected();
    test_invalid_descriptor_rejected();
    test_checkpoint_block_must_not_cross_window();
    puts("MATHS sample-bank firmware access: OK");
    return 0;
}
