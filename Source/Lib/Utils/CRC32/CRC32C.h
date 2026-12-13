/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef CRC32CH
#define CRC32CH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <cstdint>
#include <cstddef>
//---------------------------------------------------------------------------

// CRC-32C (Castagnoli, as in iSCSI and in embARC), continued from CRC (0 for the first bytes)
// Hardware instructions where available
uint32_t CRC32C(const uint8_t* Buffer, size_t Size, uint32_t CRC = 0);

#endif
