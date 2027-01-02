// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Qualcomm TSENS v2.6 GPU thermal sensor reader.
// Pure-integer, zero floating-point, no WDK/kernel headers, host-testable.
//
// Strictly read-only status register access (AOSS always-on TSENS bank).
// Hardware contract matches spacewar-port/src/core/tsens.hxx (SM7325 Bank 1):
//   SROT + 0x04: CTRL  (bit 0 = controller enabled, bits 3..18 = per-sensor enable)
//   TM   + 0xE4: TRDY  (bit 3 = all enabled sensors sampled at least once)
//   TM   + 0xA0 + 4*i: STATUS_i (bit 21 = valid, bits 0..11 = signed 12-bit deci-Celsius)
#pragma once

#define EPI_TSENS_SROT_CTRL    0x04u
#define EPI_TSENS_TM_STATUS    0xA0u
#define EPI_TSENS_TM_TRDY      0xE4u
#define EPI_TSENS_STATUS_VALID (1u << 21)
#define EPI_TSENS_MAX_SENSORS  16u

static inline int EpiTsensSignExtend12(unsigned int raw)
{
    const unsigned int low = raw & 0xFFFu;
    return static_cast<int>(low) - ((low & 0x800u) != 0u ? 0x1000 : 0);
}

// Io must provide strictly read-only 32-bit register accessors:
//   unsigned int ReadSrot(unsigned int offset) const;
//   unsigned int ReadTm(unsigned int offset) const;
// Returns the hottest valid masked channel in deci-Celsius (1 = 0.1 C), or 0 if unavailable
// or non-positive (matching DXGK_ADAPTER_PERFDATA.Temperature ULONG semantics).
template <class Io>
static inline unsigned int EpiTsensReadMaxDeciC(Io& io,
                                                unsigned int sensorCount,
                                                unsigned int sensorMask,
                                                int minDeciC,
                                                int maxDeciC)
{
    if (sensorCount == 0u || sensorMask == 0u || minDeciC > maxDeciC)
    {
        return 0u;
    }

    const unsigned int ctrl = io.ReadSrot(EPI_TSENS_SROT_CTRL);
    const unsigned int trdy = io.ReadTm(EPI_TSENS_TM_TRDY);
    if (ctrl == 0xFFFFFFFFu || trdy == 0xFFFFFFFFu || (ctrl & 1u) == 0u || (trdy & 8u) == 0u)
    {
        return 0u;
    }

    const unsigned int limit = (sensorCount > EPI_TSENS_MAX_SENSORS) ? EPI_TSENS_MAX_SENSORS : sensorCount;
    int haveValid = 0;
    int bestDeciC = 0;

    for (unsigned int i = 0u; i < limit; ++i)
    {
        if ((sensorMask & (1u << i)) == 0u)
        {
            continue;
        }
        if (((ctrl >> (3u + i)) & 1u) == 0u)
        {
            continue;
        }

        unsigned int raw = 0u;
        const unsigned int offset = EPI_TSENS_TM_STATUS + 4u * i;
        // Hardware briefly clears bit 21 during a sensor update; retry up to 3 reads.
        for (unsigned int tries = 0u; tries < 3u && (raw & EPI_TSENS_STATUS_VALID) == 0u; ++tries)
        {
            raw = io.ReadTm(offset);
        }

        if (raw == 0xFFFFFFFFu || (raw & EPI_TSENS_STATUS_VALID) == 0u)
        {
            continue;
        }

        const int deciC = EpiTsensSignExtend12(raw);
        if (deciC < minDeciC || deciC > maxDeciC)
        {
            continue;
        }

        if (!haveValid || deciC > bestDeciC)
        {
            bestDeciC = deciC;
            haveValid = 1;
        }
    }

    return (haveValid && bestDeciC > 0) ? static_cast<unsigned int>(bestDeciC) : 0u;
}
