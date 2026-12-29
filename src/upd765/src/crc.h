// SPDX-License-Identifier: GPL-3.0-or-later
// The disk CRC: x^16 + x^12 + x^5 + 1, preset FFFF (the CCITT CRC of the IBM
// track formats; none of the datasheet pages cited here prints it), over the
// three A1 of an address mark (MFM), the mark byte and the field.
#pragma once

#include <cstdint>

namespace upd765::detail {

inline std::uint16_t crc_byte(std::uint16_t crc, std::uint8_t value)
{
    crc = static_cast<std::uint16_t>(crc ^ (value << 8));
    for (int bit = 0; bit < 8; ++bit)
        crc = static_cast<std::uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    return crc;
}

// The CRC as it stands after the sync bytes: CDB4 in MFM, the preset in FM.
inline std::uint16_t crc_sync(bool mfm)
{
    std::uint16_t crc = 0xFFFF;
    for (int i = 0; mfm && i < 3; ++i)
        crc = crc_byte(crc, 0xA1);
    return crc;
}

}  // namespace upd765::detail
