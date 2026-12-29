/* SPDX-License-Identifier: MPL-2.0 */
/* MATHS sample bank: fixed 32-slot IMA ADPCM bank, stored across the two
 * XDATA windows. v2 adds native Microsoft IMA WAV block metadata; v1 remains
 * readable for banks already created. Virtual offsets span both regions. */
#ifndef MATHS_SAMPLE_BANK_H
#define MATHS_SAMPLE_BANK_H

#include <stdint.h>

#define MATHS_SAMPLE_BANK_MAGIC             0x504D534Du /* "MSMP" on flash */
#define MATHS_SAMPLE_BANK_VERSION            2u
#define MATHS_SAMPLE_BANK_VERSION_LEGACY     1u
#define MATHS_SAMPLE_BANK_HEADER_SIZE        2048u
#define MATHS_SAMPLE_BANK_HEADER_TABLE       64u
#define MATHS_SAMPLE_BANK_ENTRY_SIZE         40u
#define MATHS_SAMPLE_BANK_SLOTS              32u
#define MATHS_SAMPLE_BANK_TABLE_END          (MATHS_SAMPLE_BANK_HEADER_TABLE + MATHS_SAMPLE_BANK_ENTRY_SIZE * MATHS_SAMPLE_BANK_SLOTS)

/* The pinned fm1-base/Felucca layout: XDATA0, then XDATA1 after the 8 KiB
 * autosave/OTA staging range. Do not use 0xE5000..0xE6FFF. */
#define MATHS_SAMPLE_REGION0_BASE            0x93000u
#define MATHS_SAMPLE_REGION0_SIZE            0x04000u
#define MATHS_SAMPLE_REGION1_BASE            0xE7000u
#define MATHS_SAMPLE_REGION1_SIZE            0x15000u
#define MATHS_SAMPLE_BANK_SIZE               (MATHS_SAMPLE_REGION0_SIZE + MATHS_SAMPLE_REGION1_SIZE)
#define MATHS_SAMPLE_BANK_DATA_MAX           (MATHS_SAMPLE_BANK_SIZE - MATHS_SAMPLE_BANK_HEADER_SIZE)
#define MATHS_SAMPLE_FLASH_SECTOR_SIZE       0x1000u
#define MATHS_SAMPLE_UPDATE_MARK_OFFSET      0xF06u
#define MATHS_SAMPLE_UPDATE_MARK_BYTES       2u
#define MATHS_SAMPLE_UPDATE_MARK_SECTORS     (MATHS_SAMPLE_BANK_SIZE / MATHS_SAMPLE_FLASH_SECTOR_SIZE)
#define MATHS_SAMPLE_WRITE_PAGE_SIZE         256u

#define MATHS_SAMPLE_RATE_MIN                4000u
#define MATHS_SAMPLE_RATE_MAX                48000u
#define MATHS_SAMPLE_CHECKPOINT_INTERVAL     128u
#define MATHS_SAMPLE_DECODE_WINDOW            32u
#define MATHS_SAMPLE_NAME_BYTES               12u
#define MATHS_SAMPLE_SLOT_NONE                0xFFu

/* 40-byte descriptor, deliberately compatible with Loom's entry layout.
 * All multi-byte fields are little-endian. Descriptor index is the permanent
 * MATHS slot number; empty descriptors have sample_count == 0. */
#define MATHS_SAMPLE_ENTRY_NAME               0u   /* 12 bytes, NUL padded */
#define MATHS_SAMPLE_ENTRY_ADPCM_OFFSET       12u  /* u32, virtual bank offset */
#define MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET  16u  /* u32, virtual bank offset */
#define MATHS_SAMPLE_ENTRY_SAMPLE_COUNT       20u  /* u32, decoded mono samples */
#define MATHS_SAMPLE_ENTRY_LOOP_START         24u  /* u32, zero in v1 */
#define MATHS_SAMPLE_ENTRY_LOOP_END           28u  /* u32, zero in v1 */
#define MATHS_SAMPLE_ENTRY_ROOT_NOTE          32u  /* u8, 60 in v1 */
#define MATHS_SAMPLE_ENTRY_FLAGS              33u  /* u8: MATHS_SAMPLE_ENTRY_FLAG_* */
#define MATHS_SAMPLE_ENTRY_BARS               34u  /* u8, zero in v1 */
#define MATHS_SAMPLE_ENTRY_SLICE_COUNT        35u  /* u8, zero in v1 */
#define MATHS_SAMPLE_ENTRY_RATE               36u  /* u16, 4000..48000 Hz */
#define MATHS_SAMPLE_ENTRY_RESERVED           38u  /* u16: native IMA WAV block alignment */
#define MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV 0x01u

/* Bank header fields. CRC-32 covers [HEADER_SIZE, HEADER_SIZE + data_length). */
#define MATHS_SAMPLE_HDR_MAGIC                0u   /* u32 */
#define MATHS_SAMPLE_HDR_VERSION              4u   /* u16 */
#define MATHS_SAMPLE_HDR_COUNT                6u   /* u8: populated slots, 0..32 */
#define MATHS_SAMPLE_HDR_FLAGS                7u   /* u8: zero */
#define MATHS_SAMPLE_HDR_DATA_LENGTH          8u   /* u32 */
#define MATHS_SAMPLE_HDR_DATA_CRC32           12u  /* u32 */
#define MATHS_SAMPLE_HDR_BANK_SIZE            16u  /* u32: must equal BANK_SIZE */

/* MATHS-specific USB-MIDI SysEx namespace: F0 7D 4D 53 command ... F7. */
#define MATHS_SAMPLE_SYSEX_MANUFACTURER        0x7Du
#define MATHS_SAMPLE_SYSEX_PRODUCT0            0x4Du /* M */
#define MATHS_SAMPLE_SYSEX_PRODUCT1            0x53u /* S */
enum {
    MATHS_SAMPLE_CMD_INFO = 1,
    MATHS_SAMPLE_CMD_BEGIN = 11,
    MATHS_SAMPLE_CMD_WRITE = 12,
    MATHS_SAMPLE_CMD_END = 13,
    MATHS_SAMPLE_CMD_ERASE = 14,
    MATHS_SAMPLE_CMD_SLOT_INFO = 15,
    MATHS_SAMPLE_CMD_HEADER = 16,
    MATHS_SAMPLE_CMD_READ = 17,
    MATHS_SAMPLE_CMD_ABORT = 18,
    MATHS_SAMPLE_CMD_PING = 25
};

static inline int maths_sample_bank_physical(uint32_t virtual_offset, uint32_t *physical_offset)
{
    if (!physical_offset || virtual_offset >= MATHS_SAMPLE_BANK_SIZE)
        return 0;
    if (virtual_offset < MATHS_SAMPLE_REGION0_SIZE)
        *physical_offset = MATHS_SAMPLE_REGION0_BASE + virtual_offset;
    else
        *physical_offset = MATHS_SAMPLE_REGION1_BASE + (virtual_offset - MATHS_SAMPLE_REGION0_SIZE);
    return 1;
}

static inline int maths_sample_bank_update_mark(uint32_t sector, uint32_t *physical_offset)
{
    uint32_t virtual_offset;
    if (sector >= MATHS_SAMPLE_UPDATE_MARK_SECTORS)
        return 0;
    virtual_offset = sector * MATHS_SAMPLE_FLASH_SECTOR_SIZE + MATHS_SAMPLE_UPDATE_MARK_OFFSET;
    return maths_sample_bank_physical(virtual_offset, physical_offset);
}

/* Firmware read-only interface. The bank is validated once during app_init;
 * no flash erase/write or USB protocol is part of this stage. */
typedef struct {
    uint8_t name[MATHS_SAMPLE_NAME_BYTES];
    uint32_t adpcm_offset;       /* virtual bank offset */
    uint32_t checkpoint_offset; /* virtual bank offset */
    uint32_t sample_count;
    uint16_t sample_rate;
    uint16_t block_align;          /* nonzero for native Microsoft IMA WAV */
    uint8_t root_note;
    uint8_t encoding;              /* zero: legacy stream; FLAG_NATIVE_IMA_WAV */
} maths_sample_entry_t;

void maths_sample_bank_invalidate(void);
int maths_sample_bank_init(void); /* 1: valid bank present, 0: absent or invalid */
int maths_sample_bank_ready(void);
uint8_t maths_sample_bank_count(void);
int maths_sample_bank_get(uint8_t slot, maths_sample_entry_t *entry);
int maths_sample_bank_read(uint32_t virtual_offset, uint8_t *dst, uint32_t length);
int maths_sample_bank_sysex(const uint8_t *p, uint32_t n);

#endif
