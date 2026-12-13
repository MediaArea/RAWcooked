/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Utils/CRC32/CRC32C.h"
#include <cstring>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#if (defined(_M_X64) || defined(__x86_64__)) && (!defined(__GNUC__) || defined(__clang__) || __GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9)) // GCC 4.8 does not provide the intrinsics in the functions with a target attribute
#include <nmmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define TARGET_SSE42
#else
#include <cpuid.h>
#define TARGET_SSE42 __attribute__((target("sse4.2")))
#endif
#define CRC32C_SSE42
#elif defined(__ARM_FEATURE_CRC32) && !defined(__ARM_BIG_ENDIAN) && !defined(_MSC_VER)
#include <arm_acle.h>
#define CRC32C_ARM
#endif

//---------------------------------------------------------------------------
// Tables for 8 bytes at a time (reflected polynomial 0x82F63B78)
namespace
{
struct crc32c_tables
{
    uint32_t                    Table[8][256];
    crc32c_tables()
    {
        for (uint32_t i = 0; i < 256; i++)
        {
            auto Value = i;
            for (int j = 0; j < 8; j++)
                Value = (Value >> 1) ^ (0x82F63B78 & (0 - (Value & 1)));
            Table[0][i] = Value;
        }
        for (uint32_t i = 0; i < 256; i++)
            for (int j = 1; j < 8; j++)
                Table[j][i] = (Table[j - 1][i] >> 8) ^ Table[0][Table[j - 1][i] & 0xFF];
    }
};
const crc32c_tables CRC32C_Tables;
}

//---------------------------------------------------------------------------
static uint32_t CRC32C_Portable(const uint8_t* Buffer, size_t Size, uint32_t Value)
{
    const auto& T = CRC32C_Tables.Table;
    while (Size >= 8)
    {
        const auto Low = Value ^ ((uint32_t)Buffer[0] | ((uint32_t)Buffer[1] << 8) | ((uint32_t)Buffer[2] << 16) | ((uint32_t)Buffer[3] << 24));
        Value = T[7][Low & 0xFF] ^ T[6][(Low >> 8) & 0xFF] ^ T[5][(Low >> 16) & 0xFF] ^ T[4][Low >> 24]
              ^ T[3][Buffer[4]] ^ T[2][Buffer[5]] ^ T[1][Buffer[6]] ^ T[0][Buffer[7]];
        Buffer += 8;
        Size -= 8;
    }
    while (Size--)
        Value = (Value >> 8) ^ T[0][(Value ^ *Buffer++) & 0xFF];
    return Value;
}

#if defined(CRC32C_SSE42)
//---------------------------------------------------------------------------
static bool CRC32C_HasSse42()
{
    static const bool Value = []()
    {
        #if defined(_MSC_VER)
            int Info[4];
            __cpuid(Info, 1);
            return (Info[2] & (1 << 20)) != 0;
        #else
            unsigned int a, b, c, d;
            if (!__get_cpuid(1, &a, &b, &c, &d))
                return false;
            return (c & (1 << 20)) != 0;
        #endif
    }();
    return Value;
}

//---------------------------------------------------------------------------
TARGET_SSE42 static uint32_t CRC32C_Sse42(const uint8_t* Buffer, size_t Size, uint32_t Value)
{
    uint64_t Value64 = Value;
    while (Size >= 8)
    {
        uint64_t Data;
        memcpy(&Data, Buffer, 8);
        Value64 = _mm_crc32_u64(Value64, Data);
        Buffer += 8;
        Size -= 8;
    }
    Value = (uint32_t)Value64;
    while (Size--)
        Value = _mm_crc32_u8(Value, *Buffer++);
    return Value;
}
#endif //defined(CRC32C_SSE42)

#if defined(CRC32C_ARM)
//---------------------------------------------------------------------------
static uint32_t CRC32C_Arm(const uint8_t* Buffer, size_t Size, uint32_t Value)
{
    while (Size >= 8)
    {
        uint64_t Data;
        memcpy(&Data, Buffer, 8);
        Value = __crc32cd(Value, Data);
        Buffer += 8;
        Size -= 8;
    }
    while (Size--)
        Value = __crc32cb(Value, *Buffer++);
    return Value;
}
#endif //defined(CRC32C_ARM)

//---------------------------------------------------------------------------
uint32_t CRC32C(const uint8_t* Buffer, size_t Size, uint32_t CRC)
{
    auto Value = ~CRC;
    #if defined(CRC32C_SSE42)
        if (CRC32C_HasSse42())
            return ~CRC32C_Sse42(Buffer, Size, Value);
    #elif defined(CRC32C_ARM)
        return ~CRC32C_Arm(Buffer, Size, Value);
    #endif
    return ~CRC32C_Portable(Buffer, Size, Value);
}
