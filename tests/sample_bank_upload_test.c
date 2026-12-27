/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "plat.h"
#include "sample_bank.h"

#define FLASH_BYTES MATHS_SAMPLE_BANK_SIZE
static uint8_t flash_image[FLASH_BYTES];
static uint8_t reply[32];
static uint32_t reply_n;

static int physical_to_virtual(uint32_t off, uint32_t *v)
{
    if (off >= MATHS_SAMPLE_REGION0_BASE && off < MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_REGION0_SIZE) {
        *v = off - MATHS_SAMPLE_REGION0_BASE;
        return 1;
    }
    if (off >= MATHS_SAMPLE_REGION1_BASE && off < MATHS_SAMPLE_REGION1_BASE + MATHS_SAMPLE_REGION1_SIZE) {
        *v = MATHS_SAMPLE_REGION0_SIZE + off - MATHS_SAMPLE_REGION1_BASE;
        return 1;
    }
    return 0;
}

const uint8_t *plat_data(uint32_t off)
{
    uint32_t v;
    return physical_to_virtual(off, &v) ? flash_image + v : 0;
}

int plat_data_erase(uint32_t off)
{
    uint32_t v;
    if ((off & 0xFFFu) || !physical_to_virtual(off, &v) || v + 0x1000u > FLASH_BYTES)
        return -1;
    memset(flash_image + v, 0xFF, 0x1000u);
    return 0;
}

int plat_data_write(uint32_t off, const void *src, uint32_t n)
{
    uint32_t v, i;
    const uint8_t *p = (const uint8_t *)src;
    if (!src || !n || n > 256u - (off & 255u) || !physical_to_virtual(off, &v) || v + n > FLASH_BYTES)
        return -1;
    for (i = 0; i < n; ++i) {
        if ((flash_image[v + i] & p[i]) != p[i])
            return -1;
    }
    for (i = 0; i < n; ++i)
        flash_image[v + i] &= p[i];
    return 0;
}

void plat_sysex_send(const uint8_t *frame, uint32_t n)
{
    assert(n <= sizeof reply);
    memcpy(reply, frame, n);
    reply_n = n;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t crc32_test(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFu, i;
    for (i = 0; i < n; ++i) {
        unsigned b;
        crc ^= p[i];
        for (b = 0; b < 8u; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t pack7(const uint8_t *src, uint32_t n, uint8_t *dst)
{
    uint32_t g, made = 0;
    for (g = 0; g < n; g += 7u) {
        uint32_t k, last = n - g < 7u ? n - g : 7u;
        uint8_t high = 0;
        for (k = 0; k < last; ++k)
            high |= (uint8_t)((src[g + k] >> 7) << k);
        dst[made++] = high;
        for (k = 0; k < last; ++k)
            dst[made++] = (uint8_t)(src[g + k] & 0x7Fu);
    }
    return made;
}

static void send_frame(uint8_t cmd, const uint8_t *args, uint32_t n)
{
    uint8_t frame[300];
    assert(n + 4u <= sizeof frame);
    frame[0] = MATHS_SAMPLE_SYSEX_MANUFACTURER;
    frame[1] = MATHS_SAMPLE_SYSEX_PRODUCT0;
    frame[2] = MATHS_SAMPLE_SYSEX_PRODUCT1;
    frame[3] = cmd;
    if (n)
        memcpy(frame + 4u, args, n);
    reply_n = 0;
    assert(maths_sample_bank_sysex(frame, n + 4u));
    assert(reply_n >= 7u && reply[0] == 0xF0u && reply[reply_n - 1u] == 0xF7u);
    assert(reply[4] == cmd);
}

static uint32_t response_rc(void)
{
    return reply[5];
}

static void send_number(uint8_t *dst, uint32_t v, uint32_t groups)
{
    uint32_t i;
    for (i = 0; i < groups; ++i) {
        dst[i] = (uint8_t)(v & 0x7Fu);
        v >>= 7;
    }
}

static void upload_valid_bank(int corrupt_crc)
{
    uint8_t image[MATHS_SAMPLE_BANK_HEADER_SIZE + 5u];
    uint8_t args[300];
    uint32_t off, n, k;
    uint8_t *entry;

    memset(image, 0, sizeof image);
    /* One mono sample: one 4-byte decoder checkpoint and one ADPCM byte. */
    wr16(image + MATHS_SAMPLE_HDR_VERSION, MATHS_SAMPLE_BANK_VERSION);
    image[MATHS_SAMPLE_HDR_COUNT] = 1u;
    wr32(image + MATHS_SAMPLE_HDR_DATA_LENGTH, 5u);
    wr32(image + MATHS_SAMPLE_HDR_BANK_SIZE, MATHS_SAMPLE_BANK_SIZE);
    entry = image + MATHS_SAMPLE_BANK_HEADER_TABLE;
    memcpy(entry, "test", 4u);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, MATHS_SAMPLE_BANK_HEADER_SIZE + 4u);
    wr32(entry + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET, MATHS_SAMPLE_BANK_HEADER_SIZE);
    wr32(entry + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT, 1u);
    entry[MATHS_SAMPLE_ENTRY_ROOT_NOTE] = 60u;
    wr16(entry + MATHS_SAMPLE_ENTRY_RATE, 22050u);
    wr32(image + MATHS_SAMPLE_BANK_HEADER_SIZE, 0u);
    image[MATHS_SAMPLE_BANK_HEADER_SIZE + 4u] = 0x7Fu;
    wr32(image + MATHS_SAMPLE_HDR_DATA_CRC32,
         crc32_test(image + MATHS_SAMPLE_BANK_HEADER_SIZE, 5u) ^ (corrupt_crc ? 1u : 0u));

    send_number(args, sizeof image, 3u);
    send_frame(MATHS_SAMPLE_CMD_BEGIN, args, 3u);
    assert(response_rc() == 0u);

    for (k = 0; k < MATHS_SAMPLE_UPDATE_MARK_SECTORS; ++k) {
        args[0] = (uint8_t)k;
        send_frame(MATHS_SAMPLE_CMD_ERASE, args, 1u);
        assert(reply[6] == 0u);
    }

    send_number(args, MATHS_SAMPLE_BANK_HEADER_SIZE, 3u);
    n = pack7(image + MATHS_SAMPLE_BANK_HEADER_SIZE, 5u, args + 3u);
    send_frame(MATHS_SAMPLE_CMD_WRITE, args, 3u + n);
    assert(reply[8] == 0u);
    assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) +
           ((uint32_t)reply[7] << 14) == MATHS_SAMPLE_BANK_HEADER_SIZE + 5u);

    /* A byte-identical retry is acknowledged without advancing the offset. */
    send_frame(MATHS_SAMPLE_CMD_WRITE, args, 3u + n);
    assert(reply[8] == 0u);
    assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) +
           ((uint32_t)reply[7] << 14) == MATHS_SAMPLE_BANK_HEADER_SIZE + 5u);

    /* A different payload at the same old offset must be rejected. */
    {
        uint8_t altered[5];
        memcpy(altered, image + MATHS_SAMPLE_BANK_HEADER_SIZE, sizeof altered);
        altered[0] ^= 1u;
        send_number(args, MATHS_SAMPLE_BANK_HEADER_SIZE, 3u);
        n = pack7(altered, sizeof altered, args + 3u);
        send_frame(MATHS_SAMPLE_CMD_WRITE, args, 3u + n);
        assert(reply[8] == 1u);
        assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) +
               ((uint32_t)reply[7] << 14) == MATHS_SAMPLE_BANK_HEADER_SIZE + 5u);
        assert(memcmp(plat_data(MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_BANK_HEADER_SIZE),
                      image + MATHS_SAMPLE_BANK_HEADER_SIZE, 5u) == 0);
    }

    for (off = 4u; off < MATHS_SAMPLE_BANK_HEADER_SIZE; off += 224u) {
        uint32_t chunk = MATHS_SAMPLE_BANK_HEADER_SIZE - off;
        if (chunk > 224u)
            chunk = 224u;
        send_number(args, off, 2u);
        n = pack7(image + off, chunk, args + 2u);
        send_frame(MATHS_SAMPLE_CMD_HEADER, args, 2u + n);
        assert(reply[7] == 0u);
        if (off == 4u) {
            uint8_t altered[224];
            uint32_t expected = off + chunk;
            assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) == expected);

            /* The same header chunk may also be safely retried. */
            send_frame(MATHS_SAMPLE_CMD_HEADER, args, 2u + n);
            assert(reply[7] == 0u);
            assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) == expected);

            /* Altered duplicate header data is rejected without changing flash. */
            memcpy(altered, image + off, chunk);
            altered[0] ^= 1u;
            send_number(args, off, 2u);
            n = pack7(altered, chunk, args + 2u);
            send_frame(MATHS_SAMPLE_CMD_HEADER, args, 2u + n);
            assert(reply[7] == 1u);
            assert((uint32_t)reply[5] + ((uint32_t)reply[6] << 7) == expected);
            assert(memcmp(plat_data(MATHS_SAMPLE_REGION0_BASE + off),
                          image + off, chunk) == 0);
        }
    }

    /* Until END commits the four-byte magic, the partially written image is not discoverable. */
    assert(flash_image[0] == 0xFFu && flash_image[1] == 0xFFu &&
           flash_image[2] == 0xFFu && flash_image[3] == 0xFFu);
    assert(!maths_sample_bank_ready());
    send_frame(MATHS_SAMPLE_CMD_END, 0, 0u);
    assert(response_rc() == (corrupt_crc ? 5u : 0u));
}

static void test_valid_upload(void)
{
    maths_sample_entry_t entry;
    memset(flash_image, 0xFF, sizeof flash_image);
    upload_valid_bank(0);
    assert(maths_sample_bank_ready());
    /* A second complete upload must be accepted without rebooting. */
    upload_valid_bank(0);
    assert(maths_sample_bank_ready());
    assert(maths_sample_bank_count() == 1u);
    assert(maths_sample_bank_get(0u, &entry));
    assert(entry.sample_count == 1u && entry.sample_rate == 22050u);
}

static void test_upload_crosses_flash_window(void)
{
    enum {
        SAMPLE_COUNT = 22000u,
        CHECKPOINT_COUNT = (SAMPLE_COUNT + 127u) / 128u,
        CHECKPOINT_BYTES = CHECKPOINT_COUNT * 4u,
        CHECKPOINT_OFFSET = 0x3D00u,
        ADPCM_OFFSET = CHECKPOINT_OFFSET + CHECKPOINT_BYTES,
        ADPCM_BYTES = (SAMPLE_COUNT + 1u) / 2u,
        IMAGE_LENGTH = ADPCM_OFFSET + ADPCM_BYTES
    };
    static uint8_t image[IMAGE_LENGTH];
    uint8_t args[300], readback[32];
    uint32_t i, off, n;
    uint8_t *entry;

    memset(flash_image, 0xFF, sizeof flash_image);
    memset(image, 0, sizeof image);
    memset(image + MATHS_SAMPLE_BANK_HEADER_SIZE, 0xFF,
           IMAGE_LENGTH - MATHS_SAMPLE_BANK_HEADER_SIZE);
    wr16(image + MATHS_SAMPLE_HDR_VERSION, MATHS_SAMPLE_BANK_VERSION);
    image[MATHS_SAMPLE_HDR_COUNT] = 1u;
    wr32(image + MATHS_SAMPLE_HDR_DATA_LENGTH, IMAGE_LENGTH - MATHS_SAMPLE_BANK_HEADER_SIZE);
    wr32(image + MATHS_SAMPLE_HDR_BANK_SIZE, MATHS_SAMPLE_BANK_SIZE);
    entry = image + MATHS_SAMPLE_BANK_HEADER_TABLE;
    memcpy(entry, "seam", 4u);
    wr32(entry + MATHS_SAMPLE_ENTRY_ADPCM_OFFSET, ADPCM_OFFSET);
    wr32(entry + MATHS_SAMPLE_ENTRY_CHECKPOINT_OFFSET, CHECKPOINT_OFFSET);
    wr32(entry + MATHS_SAMPLE_ENTRY_SAMPLE_COUNT, SAMPLE_COUNT);
    entry[MATHS_SAMPLE_ENTRY_ROOT_NOTE] = 60u;
    wr16(entry + MATHS_SAMPLE_ENTRY_RATE, 22050u);
    memset(image + CHECKPOINT_OFFSET, 0, CHECKPOINT_BYTES);
    memset(image + ADPCM_OFFSET, 0x55, ADPCM_BYTES);
    wr32(image + MATHS_SAMPLE_HDR_DATA_CRC32,
         crc32_test(image + MATHS_SAMPLE_BANK_HEADER_SIZE,
                    IMAGE_LENGTH - MATHS_SAMPLE_BANK_HEADER_SIZE));

    send_number(args, IMAGE_LENGTH, 3u);
    send_frame(MATHS_SAMPLE_CMD_BEGIN, args, 3u);
    assert(response_rc() == 0u);
    for (i = 0; i < MATHS_SAMPLE_UPDATE_MARK_SECTORS; ++i) {
        args[0] = (uint8_t)i;
        send_frame(MATHS_SAMPLE_CMD_ERASE, args, 1u);
        assert(reply[6] == 0u);
    }
    for (off = MATHS_SAMPLE_BANK_HEADER_SIZE; off < IMAGE_LENGTH; off += 224u) {
        uint32_t chunk = IMAGE_LENGTH - off;
        if (chunk > 224u)
            chunk = 224u;
        send_number(args, off, 3u);
        n = pack7(image + off, chunk, args + 3u);
        send_frame(MATHS_SAMPLE_CMD_WRITE, args, 3u + n);
        assert(reply[8] == 0u);
    }
    for (off = 4u; off < MATHS_SAMPLE_BANK_HEADER_SIZE; off += 224u) {
        uint32_t chunk = MATHS_SAMPLE_BANK_HEADER_SIZE - off;
        if (chunk > 224u)
            chunk = 224u;
        send_number(args, off, 2u);
        n = pack7(image + off, chunk, args + 2u);
        send_frame(MATHS_SAMPLE_CMD_HEADER, args, 2u + n);
        assert(reply[7] == 0u);
    }
    assert(flash_image[0] == 0xFFu && !maths_sample_bank_ready());
    send_frame(MATHS_SAMPLE_CMD_END, 0, 0u);
    assert(response_rc() == 0u);
    assert(maths_sample_bank_ready());
    assert(maths_sample_bank_read(0x3FF0u, readback, sizeof readback));
    for (i = 0; i < sizeof readback; ++i)
        assert(readback[i] == 0x55u);
}

static void test_bad_crc_never_commits(void)
{
    memset(flash_image, 0xFF, sizeof flash_image);
    upload_valid_bank(1);
    assert(!maths_sample_bank_ready());
    assert(plat_data(MATHS_SAMPLE_REGION0_BASE)[0] == 0xFFu);
}

static void test_requires_all_sectors_erased(void)
{
    uint8_t args[8];
    memset(flash_image, 0xFF, sizeof flash_image);
    send_number(args, MATHS_SAMPLE_BANK_HEADER_SIZE + 5u, 3u);
    send_frame(MATHS_SAMPLE_CMD_BEGIN, args, 3u);
    assert(response_rc() == 0u);
    send_number(args, MATHS_SAMPLE_BANK_HEADER_SIZE, 3u);
    args[3] = 0u;
    args[4] = 0u;
    send_frame(MATHS_SAMPLE_CMD_WRITE, args, 5u);
    assert(reply[8] == 1u);
    send_frame(MATHS_SAMPLE_CMD_ABORT, 0, 0u);
    assert(response_rc() == 0u);
    assert(!maths_sample_bank_ready());
}

int main(void)
{
    test_valid_upload();
    test_upload_crosses_flash_window();
    test_bad_crc_never_commits();
    test_requires_all_sectors_erased();
    puts("MATHS sample-bank upload protocol: OK");
    return 0;
}
