/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "sample_bank.h"
#include "sample_config.h"

int main(void)
{
    uint32_t physical;
    unsigned sector;
    maths_sample_config_t config;

    assert(MATHS_SAMPLE_BANK_MAGIC == 0x504D534Du);
    assert(MATHS_SAMPLE_BANK_VERSION == 2u);
    assert(MATHS_SAMPLE_BANK_VERSION_LEGACY == 1u);
    assert(MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV == 1u);
    assert(MATHS_SAMPLE_BANK_SLOTS == 32u);
    assert(MATHS_SAMPLE_BANK_TABLE_END == 1344u);
    assert(MATHS_SAMPLE_BANK_HEADER_SIZE == 2048u);
    assert(MATHS_SAMPLE_REGION0_SIZE == 16u * 1024u);
    assert(MATHS_SAMPLE_REGION1_SIZE == 84u * 1024u);
    assert(MATHS_SAMPLE_BANK_SIZE == 100u * 1024u);
    assert(MATHS_SAMPLE_BANK_DATA_MAX == 100u * 1024u - 2048u);
    assert(MATHS_SAMPLE_UPDATE_MARK_SECTORS == 25u);

    assert(maths_sample_bank_physical(0u, &physical) && physical == 0x93000u);
    assert(maths_sample_bank_physical(0x3FFFu, &physical) && physical == 0x96FFFu);
    assert(maths_sample_bank_physical(0x4000u, &physical) && physical == 0xE7000u);
    assert(maths_sample_bank_physical(MATHS_SAMPLE_BANK_SIZE - 1u, &physical) && physical == 0xFBFFFu);
    assert(!maths_sample_bank_physical(MATHS_SAMPLE_BANK_SIZE, &physical));
    assert(!maths_sample_bank_physical(0u, 0));

    for (sector = 0u; sector < MATHS_SAMPLE_UPDATE_MARK_SECTORS; ++sector) {
        assert(maths_sample_bank_update_mark(sector, &physical));
        assert((physical & 0xFFFu) == MATHS_SAMPLE_UPDATE_MARK_OFFSET);
        if (sector < 4u)
            assert(physical == 0x93000u + sector * 0x1000u + 0xF06u);
        else
            assert(physical == 0xE7000u + (sector - 4u) * 0x1000u + 0xF06u);
    }
    assert(!maths_sample_bank_update_mark(MATHS_SAMPLE_UPDATE_MARK_SECTORS, &physical));

    assert(sizeof(maths_sample_lane_config_t) == 10u);
    assert(sizeof(maths_sample_config_t) == MATHS_SAMPLE_CONFIG_BYTES);
    assert(MATHS_SAMPLE_CONFIG_BYTES == 40u);
    maths_sample_config_defaults(&config);
    for (sector = 0u; sector < MATHS_SAMPLE_LANE_COUNT; ++sector) {
        assert(config.lane[sector].slot == 0xFFu);
        assert(config.lane[sector].level == 0u);
        assert(config.lane[sector].pitch_cents == 0);
        assert(config.lane[sector].low_cut == 0u);
        assert(config.lane[sector].high_cut == 0u);
        assert(config.lane[sector].start == 0u);
        assert(config.lane[sector].end == 0xFFFFu);
        assert(maths_sample_lane_config_valid(&config.lane[sector]));
    }
    config.lane[0].slot = 31u;
    config.lane[0].pitch_cents = -2400;
    assert(maths_sample_lane_config_valid(&config.lane[0]));
    config.lane[0].pitch_cents = 2401;
    assert(!maths_sample_lane_config_valid(&config.lane[0]));

    puts("MATHS sample bank/config contract: OK");
    return 0;
}
