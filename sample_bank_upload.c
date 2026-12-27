/* SPDX-License-Identifier: MPL-2.0 */
/* MATHS sample-bank v1 upload protocol. Main-loop only through APP_SYSEX.
 * F0 7D 4D 53 framing (body below excludes F0/F7):
 *   INFO(1) -> ready, populated slots, bank size (3 x 7-bit groups)
 *   BEGIN(11) length(3) -> rc
 *   WRITE(12) offset(3) packed bytes -> next data offset(3), rc
 *   END(13) -> rc, populated slots
 *   ERASE(14) sector(1) -> sector, rc
 *   HEADER(16) offset(2) packed header bytes -> next header offset(2), rc
 *   ABORT(18) -> rc
 * Integers are low 7-bit groups first; packed bytes use one high-bit byte per 7 data bytes.
 * The host erases all 25 sectors, writes data, then header bytes 4..2047; magic is committed last.
 */
#include "plat.h"
#include "sample_bank.h"

#define SBX_HDR0 MATHS_SAMPLE_SYSEX_MANUFACTURER
#define SBX_HDR1 MATHS_SAMPLE_SYSEX_PRODUCT0
#define SBX_HDR2 MATHS_SAMPLE_SYSEX_PRODUCT1
#define SBX_REPLY_MAX 24u
#define SBX_RAW_MAX 224u
#define SBX_ALL_ERASED 0x01FFFFFFu

static struct {
    uint8_t active;
    uint32_t image_length;
    uint32_t data_next;
    uint32_t header_next;
    uint32_t erased;
    uint8_t next_sector;
    /* Remember only the most recent successful chunks; compare against flash on retry. */
    uint32_t last_data_offset;
    uint32_t last_data_length;
    uint32_t last_header_offset;
    uint32_t last_header_length;
    uint8_t last_data_valid;
    uint8_t last_header_valid;
} sbx;

static uint8_t sbx_reply[SBX_REPLY_MAX];

static uint32_t sbx_arg(const uint8_t *p, uint32_t groups)
{
    uint32_t v = 0;
    while (groups--)
        v = (v << 7) | p[groups];
    return v;
}

/* Decode Loom's 7-to-8 packing; reject malformed final groups and non-7-bit input. */
static uint32_t sbx_unpack(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap)
{
    uint32_t made = 0, g;
    for (g = 0; g < n; g += 8u) {
        uint32_t k, last = n - g < 8u ? n - g : 8u;
        if (last < 2u || in[g] > 0x7Fu)
            return 0;
        for (k = 1u; k < last; ++k) {
            if (in[g + k] > 0x7Fu || made >= cap)
                return 0;
            out[made++] = (uint8_t)(in[g + k] | ((in[g] >> (k - 1u)) & 1u) << 7);
        }
    }
    return made;
}

static void sbx_reply_start(uint8_t cmd)
{
    sbx_reply[0] = 0xF0u;
    sbx_reply[1] = SBX_HDR0;
    sbx_reply[2] = SBX_HDR1;
    sbx_reply[3] = SBX_HDR2;
    sbx_reply[4] = cmd;
    sbx_reply[5] = 0u;
    sbx_reply[6] = 0xF7u;
}

static void sbx_reply_byte(uint32_t at, uint32_t value)
{
    if (at < SBX_REPLY_MAX - 1u)
        sbx_reply[at] = (uint8_t)(value & 0x7Fu);
}

static void sbx_reply_num(uint32_t *at, uint32_t value, uint32_t groups)
{
    while (groups--) {
        sbx_reply_byte((*at)++, value);
        value >>= 7;
    }
}

static void sbx_reply_send(uint32_t n)
{
    if (n < SBX_REPLY_MAX)
        sbx_reply[n++] = 0xF7u;
    plat_sysex_send(sbx_reply, n);
}

static int sbx_flash_present(void)
{
    return plat_data(MATHS_SAMPLE_REGION0_BASE) != 0 &&
           plat_data(MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_REGION0_SIZE - 1u) != 0 &&
           plat_data(MATHS_SAMPLE_REGION1_BASE) != 0 &&
           plat_data(MATHS_SAMPLE_REGION1_BASE + MATHS_SAMPLE_REGION1_SIZE - 1u) != 0;
}

/* Source is a four-byte-aligned main-stack buffer. Split at every 256-byte page. */
static int sbx_write_physical(uint32_t off, const uint8_t *src, uint32_t n)
{
    while (n) {
        uint32_t k = 256u - (off & 255u);
        if (k > n)
            k = n;
        if (plat_data_write(off, src, k))
            return 0;
        off += k;
        src += k;
        n -= k;
    }
    return 1;
}

static int sbx_write_virtual(uint32_t off, const uint8_t *src, uint32_t n)
{
    while (n) {
        uint32_t physical, room, k;
        if (!maths_sample_bank_physical(off, &physical))
            return 0;
        room = off < MATHS_SAMPLE_REGION0_SIZE ?
               MATHS_SAMPLE_REGION0_SIZE - off : MATHS_SAMPLE_BANK_SIZE - off;
        k = n < room ? n : room;
        if (!sbx_write_physical(physical, src, k))
            return 0;
        off += k;
        src += k;
        n -= k;
    }
    return 1;
}

/* Compare an already-programmed physical flash range without allocating a cache. */
static int sbx_matches_physical(uint32_t off, const uint8_t *src, uint32_t n)
{
    const uint8_t *flash = plat_data(off);
    if (!flash)
        return 0;
    while (n--) {
        if (*flash++ != *src++)
            return 0;
    }
    return 1;
}

/* Compare a virtual bank range, splitting at the XDATA0/XDATA1 seam. */
static int sbx_matches_virtual(uint32_t off, const uint8_t *src, uint32_t n)
{
    while (n) {
        uint32_t physical, room, k;
        if (!maths_sample_bank_physical(off, &physical))
            return 0;
        room = off < MATHS_SAMPLE_REGION0_SIZE ?
               MATHS_SAMPLE_REGION0_SIZE - off : MATHS_SAMPLE_BANK_SIZE - off;
        k = n < room ? n : room;
        if (!sbx_matches_physical(physical, src, k))
            return 0;
        off += k;
        src += k;
        n -= k;
    }
    return 1;
}

static uint32_t sbx_data_length_from_header(void)
{
    const uint8_t *p = plat_data(MATHS_SAMPLE_REGION0_BASE + MATHS_SAMPLE_HDR_DATA_LENGTH);
    if (!p)
        return 0xFFFFFFFFu;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t sbx_begin(const uint8_t *a, uint32_t na)
{
    uint32_t length;
    if (na != 3u || sbx.active)
        return 1u;
    length = sbx_arg(a, 3u);
    if (length <= MATHS_SAMPLE_BANK_HEADER_SIZE || length > MATHS_SAMPLE_BANK_SIZE ||
        !sbx_flash_present())
        return 1u;
    maths_sample_bank_invalidate();
    sbx.active = 1u;
    sbx.image_length = length;
    sbx.data_next = MATHS_SAMPLE_BANK_HEADER_SIZE;
    sbx.header_next = 4u; /* the four-byte magic is deliberately programmed last */
    sbx.erased = 0u;
    sbx.next_sector = 0u;
    sbx.last_data_valid = 0u;
    sbx.last_header_valid = 0u;
    return 0u;
}

static uint32_t sbx_erase(const uint8_t *a, uint32_t na)
{
    uint32_t sector, physical;
    if (!sbx.active || na != 1u)
        return 4u;
    if (sbx.data_next != MATHS_SAMPLE_BANK_HEADER_SIZE || sbx.header_next != 4u)
        return 1u;
    sector = a[0];
    if (sector >= MATHS_SAMPLE_UPDATE_MARK_SECTORS ||
        sector != sbx.next_sector || (sbx.erased & (1u << sector)))
        return 1u;
    if (!maths_sample_bank_physical(sector * MATHS_SAMPLE_FLASH_SECTOR_SIZE, &physical) ||
        plat_data_erase(physical))
        return 2u;
    sbx.erased |= 1u << sector;
    ++sbx.next_sector;
    return 0u;
}

static uint32_t sbx_write_data(const uint8_t *a, uint32_t na)
{
    uint8_t decoded[SBX_RAW_MAX] __attribute__((aligned(4)));
    uint32_t off, n;
    if (!sbx.active)
        return 4u;
    if (sbx.erased != SBX_ALL_ERASED || na < 4u || na > 3u + 256u)
        return 1u;
    off = sbx_arg(a, 3u);
    n = sbx_unpack(a + 3u, na - 3u, decoded, sizeof decoded);
    if (!n || off < MATHS_SAMPLE_BANK_HEADER_SIZE ||
        off > sbx.image_length || n > sbx.image_length - off)
        return 1u;

    /* A timed-out ACK may cause the host to resend the last successful chunk.
     * Accept only an exact byte-for-byte match already present in flash. */
    if (sbx.last_data_valid && off == sbx.last_data_offset &&
        n == sbx.last_data_length)
        return sbx_matches_virtual(off, decoded, n) ? 0u : 1u;

    if (off != sbx.data_next)
        return 1u;
    if (!sbx_write_virtual(off, decoded, n))
        return 3u;
    sbx.last_data_offset = off;
    sbx.last_data_length = n;
    sbx.last_data_valid = 1u;
    sbx.data_next += n;
    return 0u;
}

static uint32_t sbx_write_header(const uint8_t *a, uint32_t na)
{
    uint8_t decoded[SBX_RAW_MAX] __attribute__((aligned(4)));
    uint32_t off, n;
    if (!sbx.active)
        return 4u;
    if (sbx.erased != SBX_ALL_ERASED || sbx.data_next != sbx.image_length || na < 3u || na > 2u + 256u)
        return 1u;
    off = sbx_arg(a, 2u);
    n = sbx_unpack(a + 2u, na - 2u, decoded, sizeof decoded);
    if (!n || off < 4u || off > MATHS_SAMPLE_BANK_HEADER_SIZE ||
        n > MATHS_SAMPLE_BANK_HEADER_SIZE - off)
        return 1u;

    /* Apply the same lost-ACK protection to header chunks. */
    if (sbx.last_header_valid && off == sbx.last_header_offset &&
        n == sbx.last_header_length)
        return sbx_matches_physical(MATHS_SAMPLE_REGION0_BASE + off, decoded, n) ? 0u : 1u;

    if (off != sbx.header_next)
        return 1u;
    if (!sbx_write_physical(MATHS_SAMPLE_REGION0_BASE + off, decoded, n))
        return 3u;
    sbx.last_header_offset = off;
    sbx.last_header_length = n;
    sbx.last_header_valid = 1u;
    sbx.header_next += n;
    return 0u;
}

static uint32_t sbx_end(void)
{
    uint8_t magic[4] __attribute__((aligned(4)));
    uint32_t rc;
    magic[0] = (uint8_t)MATHS_SAMPLE_BANK_MAGIC;
    magic[1] = (uint8_t)(MATHS_SAMPLE_BANK_MAGIC >> 8);
    magic[2] = (uint8_t)(MATHS_SAMPLE_BANK_MAGIC >> 16);
    magic[3] = (uint8_t)(MATHS_SAMPLE_BANK_MAGIC >> 24);
    if (!sbx.active)
        return 4u;
    if (sbx.erased != SBX_ALL_ERASED || sbx.data_next != sbx.image_length ||
        sbx.header_next != MATHS_SAMPLE_BANK_HEADER_SIZE ||
        sbx_data_length_from_header() != sbx.image_length - MATHS_SAMPLE_BANK_HEADER_SIZE)
        return 1u;

    /* Commit point: until this exact write, the bank magic remains erased. */
    if (!sbx_write_physical(MATHS_SAMPLE_REGION0_BASE, magic, sizeof magic)) {
        (void)plat_data_erase(MATHS_SAMPLE_REGION0_BASE);
        sbx.active = 0u;
        sbx.image_length = 0u;
        sbx.erased = 0u;
        sbx.next_sector = 0u;
        maths_sample_bank_invalidate();
        return 3u;
    }
    if (maths_sample_bank_init()) {
        /* A committed bank is ready; release the transaction for the next upload. */
        sbx.active = 0u;
        sbx.image_length = 0u;
        sbx.data_next = MATHS_SAMPLE_BANK_HEADER_SIZE;
        sbx.header_next = 4u;
        sbx.erased = 0u;
        sbx.next_sector = 0u;
        sbx.last_data_valid = 0u;
        sbx.last_header_valid = 0u;
        return 0u;
    }

    /* Validation failed after the magic write: erase only the header sector so a bad bank cannot be accepted. */
    (void)plat_data_erase(MATHS_SAMPLE_REGION0_BASE);
    maths_sample_bank_invalidate();
    sbx.active = 0u;
    sbx.image_length = 0u;
    sbx.erased = 0u;
    sbx.next_sector = 0u;
    sbx.last_data_valid = 0u;
    sbx.last_header_valid = 0u;
    rc = 5u;
    return rc;
}

/* p is the decoded frame body between F0 and F7. Return 1 only for this namespace. */
int maths_sample_bank_sysex(const uint8_t *p, uint32_t n)
{
    uint32_t cmd, na, rc = 0u, out = 5u;
    const uint8_t *a;
    if (!p || n < 4u || p[0] != SBX_HDR0 || p[1] != SBX_HDR1 || p[2] != SBX_HDR2)
        return 0;
    cmd = p[3];
    a = p + 4u;
    na = n - 4u;
    sbx_reply_start((uint8_t)cmd);

    switch (cmd) {
    case MATHS_SAMPLE_CMD_INFO:
        sbx_reply_byte(5u, maths_sample_bank_ready() ? 1u : 0u);
        sbx_reply_byte(6u, maths_sample_bank_count());
        out = 7u;
        sbx_reply_num(&out, MATHS_SAMPLE_BANK_SIZE, 3u);
        break;
    case MATHS_SAMPLE_CMD_PING:
        sbx_reply_byte(5u, 0u);
        out = 6u;
        break;
    case MATHS_SAMPLE_CMD_BEGIN:
        rc = sbx_begin(a, na);
        sbx_reply_byte(5u, rc);
        out = 6u;
        break;
    case MATHS_SAMPLE_CMD_ERASE:
        rc = sbx_erase(a, na);
        sbx_reply_byte(5u, na ? a[0] : 0u);
        sbx_reply_byte(6u, rc);
        out = 7u;
        break;
    case MATHS_SAMPLE_CMD_WRITE:
        rc = sbx_write_data(a, na);
        sbx_reply_num(&out, sbx.data_next, 3u);
        sbx_reply_byte(out++, rc);
        break;
    case MATHS_SAMPLE_CMD_HEADER:
        rc = sbx_write_header(a, na);
        sbx_reply_num(&out, sbx.header_next, 2u);
        sbx_reply_byte(out++, rc);
        break;
    case MATHS_SAMPLE_CMD_END:
        rc = sbx_end();
        sbx_reply_byte(5u, rc);
        sbx_reply_byte(6u, maths_sample_bank_count());
        out = 7u;
        break;
    case MATHS_SAMPLE_CMD_ABORT:
        if (na || !sbx.active)
            rc = 4u;
        else {
            sbx.active = 0u;
            sbx.image_length = 0u;
            sbx.data_next = MATHS_SAMPLE_BANK_HEADER_SIZE;
            sbx.header_next = 4u;
            sbx.erased = 0u;
            sbx.next_sector = 0u;
            sbx.last_data_valid = 0u;
            sbx.last_header_valid = 0u;
            maths_sample_bank_invalidate();
        }
        sbx_reply_byte(5u, rc);
        out = 6u;
        break;
    default:
        return 0;
    }
    sbx_reply_send(out);
    return 1;
}

int app_sysex(const uint8_t *p, uint32_t n)
{
    return maths_sample_bank_sysex(p, n);
}
