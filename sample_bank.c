/* SPDX-License-Identifier: MPL-2.0 */
/* MATHS sample bank v1/v2: read-only flash discovery and access. */
#include "plat.h"
#include "sample_bank.h"

static uint8_t sample_bank_valid;
static uint8_t sample_bank_entries;
static uint32_t sample_bank_end;

/* Avoid libc headers: the firmware toolchain is freestanding. */
static void sample_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t length)
{
    while (length--)
        *dst++ = *src++;
}

static uint16_t sample_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

static uint32_t sample_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t sample_region_end(uint32_t virtual_offset)
{
    return virtual_offset < MATHS_SAMPLE_REGION0_SIZE ?
           MATHS_SAMPLE_REGION0_SIZE : MATHS_SAMPLE_BANK_SIZE;
}

static uint32_t sample_region_room(uint32_t virtual_offset)
{
    return sample_region_end(virtual_offset) - virtual_offset;
}

/* The nibble-wise CRC update is adapted from LOOM-8 app/dsp/sample.c
 * (MPL-2.0; Copyright (C) 2026 Charles Vestal). */
static uint32_t sample_crc32_more(uint32_t crc, const uint8_t *p, uint32_t n)
{
    static const uint32_t table[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 15u];
        crc = (crc >> 4) ^ table[crc & 15u];
    }
    return ~crc;
}

/* Read a virtual range, splitting exactly at the XDATA0/XDATA1 boundary. */
static int sample_read_raw(uint32_t virtual_offset, uint8_t *dst, uint32_t length)
{
    if ((!dst && length) || virtual_offset > MATHS_SAMPLE_BANK_SIZE ||
        length > MATHS_SAMPLE_BANK_SIZE - virtual_offset)
        return 0;
    while (length) {
        uint32_t physical, chunk = sample_region_room(virtual_offset);
        const uint8_t *src;
        if (chunk > length)
            chunk = length;
        if (!maths_sample_bank_physical(virtual_offset, &physical))
            return 0;
        src = plat_data(physical);
        if (!src)
            return 0;
        sample_copy_bytes(dst, src, chunk);
        dst += chunk;
        virtual_offset += chunk;
        length -= chunk;
    }
    return 1;
}

static int sample_flash_present(void)
{
    return plat_data(MATHS_SAMPLE_REGION0_BASE) != 0 &&
           plat_data(MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_REGION0_SIZE - 1u) != 0 &&
           plat_data(MATHS_SAMPLE_REGION1_BASE) != 0 &&
           plat_data(MATHS_SAMPLE_REGION1_BASE + MATHS_SAMPLE_REGION1_SIZE - 1u) != 0;
}

/* The loader reserves bytes 0xF06..0xF07 of every 4 KiB sector. Check all
 * 25 sectors, including unused tail sectors, before exposing the bank. */
static int sample_update_markers_clear(void)
{
    uint32_t sector;
    for (sector = 0; sector < MATHS_SAMPLE_UPDATE_MARK_SECTORS; ++sector) {
        uint32_t physical;
        const uint8_t *p;
        if (!maths_sample_bank_update_mark(sector, &physical))
            return 0;
        p = plat_data(physical);
        if (!p || (p[0] == (uint8_t)'A' && p[1] == (uint8_t)'T'))
            return 0;
    }
    return 1;
}

static int sample_data_crc(uint32_t length, uint32_t *out)
{
    uint32_t virtual_offset = MATHS_SAMPLE_BANK_HEADER_SIZE;
    uint32_t crc = 0u;
    if (!out || length > MATHS_SAMPLE_BANK_DATA_MAX)
        return 0;
    while (length) {
        uint32_t physical, chunk = sample_region_room(virtual_offset);
        const uint8_t *p;
        if (chunk > length)
            chunk = length;
        if (!maths_sample_bank_physical(virtual_offset, &physical))
            return 0;
        p = plat_data(physical);
        if (!p)
            return 0;
        crc = sample_crc32_more(crc, p, chunk);
        virtual_offset += chunk;
        length -= chunk;
    }
    *out = crc;
    return 1;
}

static int sample_descriptor_valid(const uint8_t *e, uint32_t data_end,
                                   uint16_t version)
{
    uint32_t adpcm = sample_rd32(e + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET);
    uint32_t checkpoint = sample_rd32(e + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET);
    uint32_t samples = sample_rd32(e + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT);
    uint32_t checkpoint_count, checkpoint_bytes, adpcm_bytes;
    uint32_t rate = sample_rd16(e + MATHS_SAMPLE_ENTRY_RATE);
    uint16_t block_align = sample_rd16(e + MATHS_SAMPLE_ENTRY_RESERVED);
    uint8_t encoding = e[MATHS_SAMPLE_ENTRY_FLAGS];

    if (!samples || samples > 2u * MATHS_SAMPLE_BANK_DATA_MAX)
        return 0;
    checkpoint_count = (samples - 1u) / MATHS_SAMPLE_CHECKPOINT_INTERVAL + 1u;
    checkpoint_bytes = checkpoint_count * 4u;
    if (version == MATHS_SAMPLE_BANK_VERSION_LEGACY) {
        if (encoding != 0u || block_align != 0u)
            return 0;
        adpcm_bytes = samples / 2u + (samples & 1u);
    } else if (version == MATHS_SAMPLE_BANK_VERSION) {
        if (encoding == 0u && block_align == 0u) {
            adpcm_bytes = samples / 2u + (samples & 1u);
        } else if (encoding == MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV &&
                   block_align >= 8u && block_align <= 0x7FFFu) {
            uint32_t samples_per_block = ((uint32_t)block_align - 4u) * 2u + 1u;
            uint32_t block_count = (samples + samples_per_block - 1u) / samples_per_block;
            adpcm_bytes = block_count * block_align;
        } else {
            return 0;
        }
    } else {
        return 0;
    }

    if (checkpoint < MATHS_SAMPLE_BANK_HEADER_SIZE || checkpoint > data_end ||
        (checkpoint & 3u) || checkpoint_bytes > data_end - checkpoint ||
        checkpoint_bytes > sample_region_room(checkpoint) ||
        adpcm != checkpoint + checkpoint_bytes || adpcm > data_end ||
        adpcm_bytes > data_end - adpcm ||
        rate < MATHS_SAMPLE_RATE_MIN || rate > MATHS_SAMPLE_RATE_MAX ||
        e[MATHS_SAMPLE_ENTRY_ROOT_NOTE] != 60u ||
        e[MATHS_SAMPLE_ENTRY_BARS] != 0u ||
        e[MATHS_SAMPLE_ENTRY_SLICE_COUNT] != 0u ||
        sample_rd32(e + MATHS_SAMPLE_ENTRY_LOOP_START) != 0u ||
        sample_rd32(e + MATHS_SAMPLE_ENTRY_LOOP_END) != 0u)
        return 0;
    return 1;
}

void maths_sample_bank_invalidate(void)
{
    sample_bank_valid = 0;
    sample_bank_entries = 0;
    sample_bank_end = 0;
}

int maths_sample_bank_init(void)
{
    const uint8_t *header;
    uint32_t data_length, data_end, expected_crc, actual_crc;
    uint32_t slot, populated = 0;
    uint16_t version;

    sample_bank_valid = 0;
    sample_bank_entries = 0;
    sample_bank_end = 0;
    if (!sample_flash_present())
        return 0;
    header = plat_data(MATHS_SAMPLE_REGION0_BASE);
    version = header ? sample_rd16(header + MATHS_SAMPLE_HDR_VERSION) : 0u;
    if (!header || sample_rd32(header + MATHS_SAMPLE_HDR_MAGIC) != MATHS_SAMPLE_BANK_MAGIC ||
        (version != MATHS_SAMPLE_BANK_VERSION && version != MATHS_SAMPLE_BANK_VERSION_LEGACY) ||
        header[MATHS_SAMPLE_HDR_FLAGS] != 0u ||
        sample_rd32(header + MATHS_SAMPLE_HDR_BANK_SIZE) != MATHS_SAMPLE_BANK_SIZE)
        return 0;

    sample_bank_entries = header[MATHS_SAMPLE_HDR_COUNT];
    data_length = sample_rd32(header + MATHS_SAMPLE_HDR_DATA_LENGTH);
    expected_crc = sample_rd32(header + MATHS_SAMPLE_HDR_DATA_CRC32);
    if (!sample_bank_entries || sample_bank_entries > MATHS_SAMPLE_BANK_SLOTS ||
        !data_length || data_length > MATHS_SAMPLE_BANK_DATA_MAX)
        goto invalid;
    data_end = MATHS_SAMPLE_BANK_HEADER_SIZE + data_length;

    if (!sample_data_crc(data_length, &actual_crc) || actual_crc != expected_crc ||
        !sample_update_markers_clear())
        goto invalid;

    for (slot = 0; slot < MATHS_SAMPLE_BANK_SLOTS; ++slot) {
        const uint8_t *e = header + MATHS_SAMPLE_BANK_HEADER_TABLE + slot * MATHS_SAMPLE_BANK_ENTRY_SIZE;
        uint32_t samples = sample_rd32(e + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT);
        uint32_t j;
        if (!samples) {
            for (j = 0; j < MATHS_SAMPLE_BANK_ENTRY_SIZE; ++j)
                if (e[j])
                    goto invalid;
            continue;
        }
        if (!sample_descriptor_valid(e, data_end, version))
            goto invalid;
        ++populated;
    }
    if (populated != sample_bank_entries)
        goto invalid;

    sample_bank_end = data_end;
    sample_bank_valid = 1;
    return 1;

invalid:
    sample_bank_entries = 0;
    sample_bank_end = 0;
    return 0;
}

int maths_sample_bank_ready(void)
{
    return sample_bank_valid != 0;
}

uint8_t maths_sample_bank_count(void)
{
    return sample_bank_valid ? sample_bank_entries : 0u;
}

int maths_sample_bank_get(uint8_t slot, maths_sample_entry_t *entry)
{
    const uint8_t *e;
    uint32_t samples;
    if (!sample_bank_valid || !entry || slot >= MATHS_SAMPLE_BANK_SLOTS)
        return 0;
    e = plat_data(MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_BANK_HEADER_TABLE +
                  (uint32_t)slot * MATHS_SAMPLE_BANK_ENTRY_SIZE);
    if (!e)
        return 0;
    samples = sample_rd32(e + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT);
    if (!samples)
        return 0;
    sample_copy_bytes(entry->name, e + MATHS_SAMPLE_ENTRY_NAME, MATHS_SAMPLE_NAME_BYTES);
    entry->adpcm_offset = sample_rd32(e + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET);
    entry->checkpoint_offset = sample_rd32(e + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET);
    entry->sample_count = samples;
    entry->sample_rate = sample_rd16(e + MATHS_SAMPLE_ENTRY_RATE);
    entry->root_note = e[MATHS_SAMPLE_ENTRY_ROOT_NOTE];
    entry->encoding = e[MATHS_SAMPLE_ENTRY_FLAGS];
    entry->block_align = sample_rd16(e + MATHS_SAMPLE_ENTRY_RESERVED);
    return 1;
}

int maths_sample_bank_read(uint32_t virtual_offset, uint8_t *dst, uint32_t length)
{
    if (!sample_bank_valid || virtual_offset > sample_bank_end ||
        length > sample_bank_end - virtual_offset)
        return 0;
    return sample_read_raw(virtual_offset, dst, length);
}
