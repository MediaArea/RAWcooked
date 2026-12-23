/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Transform/Transform.h"
#include "Lib/Uncompressed/DPX/DPX.h"
#include "Lib/Uncompressed/EXR/EXR.h"
#include "Lib/Uncompressed/TIFF/TIFF.h"
#include "Lib/Uncompressed/AVI/AVI.h"
#include "Lib/Utils/RawFrame/RawFrame.h"
#include "Lib/ThirdParty/endianness.h"
#include <vector>
//---------------------------------------------------------------------------

//***************************************************************************
// Common
//***************************************************************************

//---------------------------------------------------------------------------
class transform_null : public transform_base
{
public:
    void From(pixel_t*, pixel_t*, pixel_t*, pixel_t*) {}
};

//---------------------------------------------------------------------------
#define JPEG2000RCT(Offset) \
        pixel_t g = y[x]; \
        pixel_t b = u[x]; \
        pixel_t r = v[x]; \
        b -= Offset; \
        r -= Offset; \
        g -= (b + r) >> 2; \
        b += g; \
        r += g; \

//***************************************************************************
// SIMD helpers, selected at run time
//***************************************************************************

// 512-bit vectors are not used: transforms are limited by memory bandwidth, and on some CPUs (e.g. Skylake-SP/X) 512-bit instructions lower
// the frequency of the core, slowing down the decoding done by other threads on the same core (measured: slower than AVX2 and scalar code)
#if (defined(_M_X64) || defined(__x86_64__)) && (!defined(__GNUC__) || defined(__clang__) || __GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9)) // GCC 4.8 (e.g. RHEL 7) does not provide the intrinsics in the functions with a target attribute
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define TARGET_AVX2
#else
#define TARGET_AVX2 __attribute__((target("avx2")))
#endif
#define TRANSFORM_SIMD

//---------------------------------------------------------------------------
// 0: none, 1: AVX2
static int Transform_SimdLevel()
{
    static const int Level = []()
    {
        #if defined(_MSC_VER)
            int Info[4];
            __cpuid(Info, 0);
            auto MaxId = Info[0];
            __cpuid(Info, 1);
            if (MaxId < 7 || !(Info[2] & (1 << 27)) || !(Info[2] & (1 << 28))) // OSXSAVE, AVX
                return 0;
            auto XCR0 = _xgetbv(0);
            if ((XCR0 & 0x6) != 0x6) // XMM and YMM states
                return 0;
            __cpuidex(Info, 7, 0);
            if (!(Info[1] & (1 << 5))) // AVX2
                return 0;
            return 1;
        #else
            __builtin_cpu_init();
            return __builtin_cpu_supports("avx2") ? 1 : 0;
        #endif
    }();
    return Level;
}

//---------------------------------------------------------------------------
// Interleaving of R, G, B 16-bit samples, with byte swap if BE
// 16 pixels, 8 pixels per 128-bit lane, 3 output vectors per lane built with byte shuffles of the 3 sources
template<bool BE>
struct interleave_16_rgb_avx2
{
    alignas(32) uint8_t         Masks[3][3][32]; // Output, source

    interleave_16_rgb_avx2()
    {
        for (size_t o = 0; o < 3; o++)
            for (size_t c = 0; c < 3; c++)
                for (size_t j = 0; j < 8; j++)
                {
                    auto n = o * 8 + j; // Output sample index in the lane
                    auto p = n / 3; // Pixel
                    auto Match = n % 3 == c;
                    for (size_t Lane = 0; Lane < 2; Lane++)
                    {
                        Masks[o][c][Lane * 16 + j * 2    ] = Match ? (uint8_t)(p * 2 + (BE ? 1 : 0)) : 0x80;
                        Masks[o][c][Lane * 16 + j * 2 + 1] = Match ? (uint8_t)(p * 2 + (BE ? 0 : 1)) : 0x80;
                    }
                }
    }

    static const interleave_16_rgb_avx2& Get()
    {
        static const interleave_16_rgb_avx2 Value;
        return Value;
    }
};
#define INTERLEAVE_16_RGB_AVX2_INIT(BE) \
    __m256i M[3][3]; \
    { \
        const auto& Interleave = interleave_16_rgb_avx2<BE>::Get(); \
        for (size_t o = 0; o < 3; o++) \
            for (size_t c = 0; c < 3; c++) \
                M[o][c] = _mm256_load_si256((const __m256i*)Interleave.Masks[o][c]); \
    }
// Stream: non-temporal stores, Dest must be 32-byte aligned
template<bool Stream = false>
TARGET_AVX2 static inline void Interleave_16_RGB_AVX2(uint8_t* Dest, const __m256i* S, const __m256i M[3][3])
{
    __m256i O[3];
    for (size_t o = 0; o < 3; o++)
        O[o] = _mm256_or_si256(_mm256_or_si256(_mm256_shuffle_epi8(S[0], M[o][0]), _mm256_shuffle_epi8(S[1], M[o][1])), _mm256_shuffle_epi8(S[2], M[o][2]));
    auto D = (__m256i*)Dest;
    __m256i V[3] =
    {
        _mm256_permute2x128_si256(O[0], O[1], 0x20), // Pixels 0-7: O0, O1, O2 of 1st lane
        _mm256_permute2x128_si256(O[2], O[0], 0x30), // Then pixels 8-15: O0, O1, O2 of 2nd lane
        _mm256_permute2x128_si256(O[1], O[2], 0x31),
    };
    for (size_t i = 0; i < 3; i++)
    {
        if (Stream)
            _mm256_stream_si256(D + i, V[i]);
        else
            _mm256_storeu_si256(D + i, V[i]);
    }
}

//---------------------------------------------------------------------------
// JPEG2000-RCT to RGB, 16-bit containers, returns the count of pixels done (the caller does the remaining pixels)
template<bool BE>
TARGET_AVX2 static size_t RCT_16_RGB_AVX2(uint8_t* Dest, const pixel_t* y, const pixel_t* u, const pixel_t* v, size_t w)
{
    INTERLEAVE_16_RGB_AVX2_INIT(BE);
    const auto Offset = _mm256_set1_epi32(1 << 16);
    const auto Mask = _mm256_set1_epi32(0xFFFF); // Same as the truncation in scalar code
    size_t x = 0;
    for (; x + 16 <= w; x += 16)
    {
        __m256i C[3][2]; // R, G, B, 32-bit
        for (size_t h = 0; h < 2; h++)
        {
            auto Y = _mm256_loadu_si256((const __m256i*)(y + x + h * 8));
            auto B = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i*)(u + x + h * 8)), Offset);
            auto R = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i*)(v + x + h * 8)), Offset);
            auto G = _mm256_sub_epi32(Y, _mm256_srai_epi32(_mm256_add_epi32(B, R), 2));
            C[0][h] = _mm256_and_si256(_mm256_add_epi32(R, G), Mask);
            C[1][h] = _mm256_and_si256(G, Mask);
            C[2][h] = _mm256_and_si256(_mm256_add_epi32(B, G), Mask);
        }
        __m256i S[3];
        for (size_t c = 0; c < 3; c++)
            S[c] = _mm256_permute4x64_epi64(_mm256_packus_epi32(C[c][0], C[c][1]), 0xD8); // Packing is per 128-bit lane
        Interleave_16_RGB_AVX2(Dest + x * 6, S, M);
    }
    return x;
}
//---------------------------------------------------------------------------
// JPEG2000-RCT to RGB, 10-bit in 32-bit containers, method A, with g and b inverted (exception in specs), returns the count of pixels done
template<bool BE>
TARGET_AVX2 static size_t RCT_10_FilledA_RGB_AVX2(uint8_t* Dest, const pixel_t* y, const pixel_t* u, const pixel_t* v, size_t w)
{
    const auto Offset = _mm256_set1_epi32(1 << 10);
    const auto Swap = _mm256_set_epi8(
        12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3,
        12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    size_t x = 0;
    for (; x + 8 <= w; x += 8)
    {
        auto Y = _mm256_loadu_si256((const __m256i*)(y + x));
        auto B = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i*)(u + x)), Offset);
        auto R = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i*)(v + x)), Offset);
        auto G = _mm256_sub_epi32(Y, _mm256_srai_epi32(_mm256_add_epi32(B, R), 2));
        B = _mm256_add_epi32(B, G);
        R = _mm256_add_epi32(R, G);
        auto O = _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi32(R, 22), _mm256_slli_epi32(B, 12)), _mm256_slli_epi32(G, 2));
        if (BE)
            O = _mm256_shuffle_epi8(O, Swap);
        _mm256_storeu_si256((__m256i*)(Dest + x * 4), O);
    }
    return x;
}
// SIMD version if available, x is the count of pixels done
#define TRANSFORM_SIMD_CALL(NAME, BE, Dest) \
    if (Transform_SimdLevel()) \
        x = NAME##_AVX2<BE>(Dest, y, u, v, w);
#else
#define TRANSFORM_SIMD_CALL(NAME, BE, Dest)
#endif

//***************************************************************************
// DPX
//***************************************************************************

//---------------------------------------------------------------------------
class transform_dpx : public transform_base
{
public:
    transform_dpx(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t) :
        w(w)
    {
        const auto& Plane = RawFrame->Plane(0);
        FrameBuffer = Plane->Buffer().Data()
            + y_offset * (Plane->BitsPerLine() / 8)
            + x_offset * (Plane->BitsPerBlock() / 8) / Plane->PixelsPerBlock(); //TODO: check when not byte boundary

        NextLine_Offset = (Plane->BitsPerLine() / 8) - w * (Plane->BitsPerBlock() / 8) / Plane->PixelsPerBlock();
    }

    inline void Next()
    {
        FrameBuffer += NextLine_Offset;
    }

protected:
    uint8_t*    FrameBuffer;
    size_t      w;
    size_t      NextLine_Offset;
};

//---------------------------------------------------------------------------
// DPX flavors with blocks of several pixels: a 32-bit word may have the data of pixels of 2 or more slices
// The word is written by the slice with its last pixel, each slice before it puts its part in its slot, merged by transform_dpx_Finalize() when all slices are decoded

// Slot of the slice beginning at x_offset, for line y_offset
static uint8_t* transform_Slot(const raw_frame::plane* Plane, size_t x_offset, size_t y_offset, size_t Slot_Size = 4)
{
    auto Width = Plane->Width();
    auto Line_SliceCount = Plane->Line_SliceCount(); // Count of slices in a line (num_h_slices), not more than Width
    auto slice_x = (x_offset * Line_SliceCount + Width - 1) / Width; // Slice beginning is slice_x * Width / Line_SliceCount
    return Plane->Buffer_Extra().Data() + (Line_SliceCount * y_offset + slice_x) * Slot_Size;
}

static void transform_dpx_Finalize(raw_frame* RawFrame, size_t num_h_slices, size_t /*num_v_slices*/)
{
    const auto& Plane = RawFrame->Plane(0);
    auto Slots = (const uint32_t*)Plane->Buffer_Extra().Data();
    if (!Slots)
        return;

    const auto Width = Plane->Width();
    const auto Height = Plane->Height();
    const auto Line_SliceCount = Plane->Line_SliceCount();
    const auto PixelsPerBlock = Plane->PixelsPerBlock();
    const auto Altern = dpx::IsAltern(RawFrame->Flavor_Private);
    if (Altern && (Width * Height) % PixelsPerBlock)
    {
        // Last frame block is never written by the transform, setting to 0
        auto FrameBuffer = Plane->Buffer().Data() + Plane->Buffer().Size() - 4;
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;
        *FrameBuffer_Temp_32 = 0;
    }

    // Slices ending inside a block, the last slice of a line writes its last word except if the data continues on the next line (Altern)
    vector<size_t> Slices_x;
    for (size_t slice_x = 0; slice_x < num_h_slices - (Altern ? 0 : 1); slice_x++)
        if (Altern || ((slice_x + 1) * Width / num_h_slices) % PixelsPerBlock)
            Slices_x.push_back(slice_x);
    if (Slices_x.empty())
        return;

    for (size_t y = 0; y < Height; y++)
    {
        for (const auto slice_x : Slices_x)
        {
            auto x2 = (slice_x + 1) * Width / num_h_slices;
            if (Altern && !((y * Width + x2) % PixelsPerBlock))
                continue;
            auto FrameBuffer_Temp_32 = (uint32_t*)Plane->Buffer_Data(x2, y, true);
            *FrameBuffer_Temp_32 |= Slots[slice_x];
        }
        Slots += Line_SliceCount;
    }
}

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_8 : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_8(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 8);
            *(FrameBuffer++) = (uint8_t)r;
            *(FrameBuffer++) = (uint8_t)g;
            *(FrameBuffer++) = (uint8_t)b;
        }

        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_10_FilledA_LE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_10_FilledA_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        size_t x = 0;
        TRANSFORM_SIMD_CALL(RCT_10_FilledA_RGB, false, FrameBuffer);
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer + x;

        for (; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 10);
            *(FrameBuffer_Temp_32++) = htol((uint32_t)((r << 22) | (b << 12) | (g << 2))); // Exception indicated in specs, g and b are inverted
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_10_FilledA_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_10_FilledA_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        size_t x = 0;
        TRANSFORM_SIMD_CALL(RCT_10_FilledA_RGB, true, FrameBuffer);
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer + x;

        for (; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 10);
            *(FrameBuffer_Temp_32++) = htob((uint32_t)((r << 22) | (b << 12) | (g << 2))); // Exception indicated in specs, g and b are inverted
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_12_Packed_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_12_Packed_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_dpx_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        auto Width = Plane->Width();
        auto PixelsPerBlock = dpx::PixelsPerBlock((dpx::flavor)RawFrame->Flavor_Private);
        auto HasBlockSpan = (x_offset % PixelsPerBlock) || ((x_offset + w) % PixelsPerBlock);
        bool VFlip = dpx::IsVFlip(RawFrame->Flavor_Private);

        if (!HasBlockSpan && !VFlip)
        {
            FrameBufferBefore = nullptr;
            Data_Temp_Pos_Begin = 0;
            return;
        }

        if (VFlip)
        {
            auto Height = Plane->Height();
            y_offset = Height - 1 - y_offset;
        }

        auto FullLineBitCount = Width * 36;
        auto FullLineBlockCount = FullLineBitCount / 32;
        if (FullLineBitCount % 32)
            FullLineBlockCount++;
        auto SliceBeginBitCount = x_offset * 36;
        auto SliceBeginBlockCount = SliceBeginBitCount / 32;
        auto SliceEndBitCount = (x_offset + w) * 36;
        auto SliceEndBlockCount = SliceEndBitCount / 32;

        FrameBuffer = Plane->Buffer_Data() + (y_offset * FullLineBlockCount + SliceBeginBlockCount) * 4;
        NextLine_Offset = SliceBeginBlockCount - SliceEndBlockCount; // -(SliceEndBlockCount - SliceBeginBlockCount)
        if (VFlip)
            NextLine_Offset -= FullLineBlockCount;
        else
            NextLine_Offset += FullLineBlockCount;
        NextLine_Offset *= 4;
        Data_Temp_Pos_Begin = x_offset % 8;

        if (HasBlockSpan && x_offset + w < Width)
        {
            FrameBufferBefore = transform_Slot(Plane, x_offset, y_offset);
            FrameBufferBefore_Offset = (uint32_t)(Plane->Line_SliceCount() * 4);
        }
        else
            FrameBufferBefore = nullptr; // Last block in a line is padded so should be written immediately
    }

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        uint32_t Data_Temp = 0;
        auto Data_Temp_Pos = Data_Temp_Pos_Begin;
        uint32_t* FrameBuffer_Temp_32;
        size_t x = 0;

        FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;

        for (; x < w; x++)
        {
            switch (Data_Temp_Pos)
            {
            case 0:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((b << 24) | (g << 12) | r));
                Data_Temp = (b >> 8);
                break;
            }
            case 1:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((b << 28) | (g << 16) | (r << 4) | Data_Temp));
                Data_Temp = (b >> 4);
                break;
            }
            case 2:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((g << 20) | (r << 8) | Data_Temp));
                Data_Temp = b;
                break;
            }
            case 3:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((g << 24) | (r << 12) | Data_Temp));
                Data_Temp = (b << 4) | (g >> 8);
                break;
            }
            case 4:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((g << 28) | (r << 16) | Data_Temp));
                Data_Temp = (b << 8) | (g >> 4);
                break;
            }
            case 5:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((r << 20) | Data_Temp));
                Data_Temp = (b << 12) | g;
                break;
            }
            case 6:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((r << 24) | Data_Temp));
                Data_Temp = (b << 16) | (g << 4) | (r >> 8);
                break;
            }
            default:
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                swap(b, g); // Exception indicated in specs, g and b are inverted
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((r << 28) | Data_Temp));
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((b << 20) | (g << 8) | (r >> 4)));
                break;
            }
            }
            Data_Temp_Pos = (Data_Temp_Pos + 1 ) % 8;
        }
        if (Data_Temp_Pos)
        {
            if (FrameBufferBefore)
            {
                auto FrameBufferBefore_Temp_32 = (uint32_t*)FrameBufferBefore;
                *FrameBufferBefore_Temp_32 = htob(Data_Temp);
                if ((intptr_t)NextLine_Offset < 0)
                    FrameBufferBefore -= FrameBufferBefore_Offset;
                else
                    FrameBufferBefore += FrameBufferBefore_Offset;
            }
            else
            {
                *FrameBuffer_Temp_32 = htob(Data_Temp);
            }
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }

protected:
    uint8_t*    FrameBufferBefore;
    uint32_t    Data_Temp_Pos_Begin;
    uint32_t    FrameBufferBefore_Offset;
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_12_FilledA_LE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_12_FilledA_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 12);
            swap(b, g); // Exception indicated in specs, g and b are inverted
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(r << 4));
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(g << 4));
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(b << 4));
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_12_FilledA_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_12_FilledA_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 12);
            swap(b, g); // Exception indicated in specs, g and b are inverted
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(r << 4));
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(g << 4));
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(b << 4));
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_16_LE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_16_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        size_t x = 0;
        TRANSFORM_SIMD_CALL(RCT_16_RGB, false, FrameBuffer);
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer + x * 3;

        for (; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 16);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)r);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)g);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)b);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGB_16_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGB_16_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        size_t x = 0;
        TRANSFORM_SIMD_CALL(RCT_16_RGB, true, FrameBuffer);
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer + x * 3;

        for (; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 16);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)r);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)g);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)b);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGBA_8 : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_8(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 8);
            *(FrameBuffer++) = (uint8_t)r;
            *(FrameBuffer++) = (uint8_t)g;
            *(FrameBuffer++) = (uint8_t)b;
            *(FrameBuffer++) = (uint8_t)a[x];
        }

        Next();
    }
};

//---------------------------------------------------------------------------
// 3 components per 32-bit word, 3 pixels in 4 words
template<bool BE> class transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_dpx_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        auto Width = Plane->Width();
        auto FullLineBlockCount = Plane->BitsPerLine() / 32;
        auto SliceBeginBlockCount = x_offset * 4 / 3;
        auto SliceEndBlockCount = (x_offset + w) * 4 / 3;

        FrameBuffer = Plane->Buffer_Data() + (y_offset * FullLineBlockCount + SliceBeginBlockCount) * 4;
        NextLine_Offset = (FullLineBlockCount - (SliceEndBlockCount - SliceBeginBlockCount)) * 4;
        Data_Temp_Pos_Begin = (uint32_t)(x_offset * 4 % 3);

        if ((x_offset + w) % 3 && x_offset + w < Width)
        {
            FrameBufferBefore = transform_Slot(Plane, x_offset, y_offset);
            FrameBufferBefore_Offset = (uint32_t)(Plane->Line_SliceCount() * 4);
        }
        else
            FrameBufferBefore = nullptr; // Last block in a line is padded so should be written immediately
    }

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        uint32_t Data_Temp = 0;
        auto Data_Temp_Pos = Data_Temp_Pos_Begin;
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;
        size_t x = 0;

        // Pixel by pixel when a block has pixels of 2 slices
        auto Component = [&](uint32_t Value)
        {
            Data_Temp |= Value << (22 - Data_Temp_Pos * 10);
            if (++Data_Temp_Pos == 3)
            {
                *(FrameBuffer_Temp_32++) = Swap(Data_Temp);
                Data_Temp = 0;
                Data_Temp_Pos = 0;
            }
        };
        auto Pixel = [&]()
        {
            JPEG2000RCT(((pixel_t)1) << 10);
            Component(r);
            Component(g);
            Component(b);
            Component(a[x]);
        };

        // Beginning of the slice inside a block
        for (; x < w && Data_Temp_Pos; x++)
            Pixel();

        // Complete blocks
        for (; x + 3 <= w; x++)
        {
            uint32_t Data_Temp_32;
            {
                JPEG2000RCT(((pixel_t)1) << 10);
                *(FrameBuffer_Temp_32++) = Swap((uint32_t)((r << 22) | (g << 12) | (b << 2)));
                Data_Temp_32 = (a[x] << 22);
            }
            x++;
            {
                JPEG2000RCT(((pixel_t)1) << 10);
                *(FrameBuffer_Temp_32++) = Swap((uint32_t)(Data_Temp_32 | (r << 12) | (g << 2)));
                Data_Temp_32 = (b << 22) | (a[x] << 12);
            }
            x++;
            {
                JPEG2000RCT(((pixel_t)1) << 10);
                *(FrameBuffer_Temp_32++) = Swap((uint32_t)(Data_Temp_32 | (r << 2)));
                *(FrameBuffer_Temp_32++) = Swap((uint32_t)((g << 22) | (b << 12) | (a[x] << 2)));
            }
        }

        // End of the slice inside a block
        for (; x < w; x++)
            Pixel();
        if (Data_Temp_Pos)
        {
            if (FrameBufferBefore)
            {
                auto FrameBufferBefore_Temp_32 = (uint32_t*)FrameBufferBefore;
                *FrameBufferBefore_Temp_32 = Swap(Data_Temp);
                FrameBufferBefore += FrameBufferBefore_Offset;
            }
            else
            {
                *FrameBuffer_Temp_32 = Swap(Data_Temp);
            }
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }

protected:
    uint8_t*    FrameBufferBefore;
    uint32_t    Data_Temp_Pos_Begin;
    uint32_t    FrameBufferBefore_Offset;

    static uint32_t Swap(uint32_t Value) { return BE ? htob(Value) : htol(Value); }
};

#define transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA_LE transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA<false>
#define transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA_BE transform_jpeg2000rct_dpx_Raw_RGBA_10_FilledA<true>

//---------------------------------------------------------------------------
// 12-bit components packed in 32-bit words, 2 pixels in 3 words
class transform_jpeg2000rct_dpx_Raw_RGBA_12_Packed_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_12_Packed_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_dpx_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        auto Width = Plane->Width();
        auto FullLineBlockCount = Plane->BitsPerLine() / 32;
        auto SliceBeginBlockCount = x_offset * 3 / 2;
        auto SliceEndBlockCount = (x_offset + w) * 3 / 2;

        FrameBuffer = Plane->Buffer_Data() + (y_offset * FullLineBlockCount + SliceBeginBlockCount) * 4;
        NextLine_Offset = (FullLineBlockCount - (SliceEndBlockCount - SliceBeginBlockCount)) * 4;
        Data_Temp_Pos_Begin = (uint32_t)(x_offset % 2 * 16); // Bit position in the word

        if ((x_offset + w) % 2 && x_offset + w < Width)
        {
            FrameBufferBefore = transform_Slot(Plane, x_offset, y_offset);
            FrameBufferBefore_Offset = (uint32_t)(Plane->Line_SliceCount() * 4);
        }
        else
            FrameBufferBefore = nullptr; // Last block in a line is padded so should be written immediately
    }

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        uint64_t Data_Temp = 0;
        auto Data_Temp_Pos = Data_Temp_Pos_Begin;
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;
        size_t x = 0;

        // Pixel by pixel when a block has pixels of 2 slices
        auto Component = [&](uint32_t Value)
        {
            Data_Temp |= ((uint64_t)Value) << Data_Temp_Pos;
            Data_Temp_Pos += 12;
            if (Data_Temp_Pos >= 32)
            {
                *(FrameBuffer_Temp_32++) = htob((uint32_t)Data_Temp);
                Data_Temp >>= 32;
                Data_Temp_Pos -= 32;
            }
        };
        auto Pixel = [&]()
        {
            JPEG2000RCT(((pixel_t)1) << 12);
            Component(r);
            Component(g);
            Component(b);
            Component(a[x]);
        };

        // Beginning of the slice inside a block
        for (; x < w && Data_Temp_Pos; x++)
            Pixel();

        // Complete blocks
        for (; x + 2 <= w; x++)
        {
            uint32_t Data_Temp_32;
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((b << 24) | (g << 12) | r));
                Data_Temp_32 = (a[x] << 4) | (b >> 8);
            }
            x++;
            {
                JPEG2000RCT(((pixel_t)1) << 12);
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((g << 28) | (r << 16) | (Data_Temp_32)));
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((a[x] << 20) | (b << 8) | (g >> 4)));
            }
        }

        // End of the slice inside a block
        for (; x < w; x++)
            Pixel();
        if (Data_Temp_Pos)
        {
            if (FrameBufferBefore)
            {
                auto FrameBufferBefore_Temp_32 = (uint32_t*)FrameBufferBefore;
                *FrameBufferBefore_Temp_32 = htob((uint32_t)Data_Temp);
                FrameBufferBefore += FrameBufferBefore_Offset;
            }
            else
            {
                *FrameBuffer_Temp_32 = htob((uint32_t)Data_Temp);
            }
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }

protected:
    uint8_t*    FrameBufferBefore;
    uint32_t    Data_Temp_Pos_Begin;
    uint32_t    FrameBufferBefore_Offset;
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGBA_12_FilledA_LE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_12_FilledA_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 12);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(r << 4));
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(g << 4));
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(b << 4));
            *(FrameBuffer_Temp_16++) = htol((uint16_t)(a[x] << 4));
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGBA_12_FilledA_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_12_FilledA_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 12);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(r << 4));
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(g << 4));
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(b << 4));
            *(FrameBuffer_Temp_16++) = htob((uint16_t)(a[x] << 4));
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGBA_16_LE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_16_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 16);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)r);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)g);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)b);
            *(FrameBuffer_Temp_16++) = htol((uint16_t)a[x]);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_dpx_Raw_RGBA_16_BE : public transform_dpx
{
public:
    transform_jpeg2000rct_dpx_Raw_RGBA_16_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 16);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)r);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)g);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)b);
            *(FrameBuffer_Temp_16++) = htob((uint16_t)a[x]);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_passthrough_dpx_Raw_Y_8 : public transform_dpx
{
public:
    transform_passthrough_dpx_Raw_Y_8(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        for (size_t x = 0; x < w; x++)
        {
            *(FrameBuffer++) = (int8_t)y[x];
        }

        Next();
    }
};

//---------------------------------------------------------------------------
template <int Offset> class transform_passthrough_dpx_Raw_Y_10_FilledX_BE : public transform_dpx
{
public:
    transform_passthrough_dpx_Raw_Y_10_FilledX_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_dpx_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        Width = Plane->Width();
        auto PixelsPerBlock = dpx::PixelsPerBlock((dpx::flavor)RawFrame->Flavor_Private);
        Altern = dpx::IsAltern(RawFrame->Flavor_Private);
        bool HasBlockSpan;
        if (Altern)
            HasBlockSpan = true;
        else
            HasBlockSpan = (x_offset % PixelsPerBlock) || ((x_offset + w) % PixelsPerBlock);

        if (!HasBlockSpan)
        {
            FrameBufferBefore = nullptr;
            Data_Temp_Pos_Begin = 0;
            return;
        }

        if (Altern)
        {
            auto PixelCountBefore = y_offset * Width + x_offset;
            auto SliceBeginBlockCount = PixelCountBefore / 3;

            FrameBuffer = Plane->Buffer_Data() + SliceBeginBlockCount * 4;
            Data_Temp_Pos_Begin = PixelCountBefore % 3;
        }
        else
        {
            auto FullLineBlockCount = Width / 3;
            if (Width % 3)
                FullLineBlockCount++;
            auto SliceBeginBlockCount = x_offset / 3;
            auto SliceEndBlockCount = (x_offset + w) / 3;

            NextLine_Offset = SliceBeginBlockCount - SliceEndBlockCount; // -(SliceEndBlockCount - SliceBeginBlockCount)
            NextLine_Offset += FullLineBlockCount;
            NextLine_Offset *= 4;

            FrameBuffer = Plane->Buffer_Data(x_offset, y_offset);
            Data_Temp_Pos_Begin = x_offset % 3;
        }

        if ((Altern || x_offset + w < Width))
        {
            FrameBufferBefore = transform_Slot(Plane, x_offset, y_offset);
            FrameBufferBefore_Offset = (uint32_t)(Plane->Line_SliceCount() * 4);
        }
        else
            FrameBufferBefore = nullptr; // Last block in a line is padded so should be written immediately
    };

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        uint32_t Data_Temp = 0;
        auto Data_Temp_Pos = Data_Temp_Pos_Begin;
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            Data_Temp |= ((uint32_t)y[x]) << (Data_Temp_Pos * 10 + Offset);
            if (Data_Temp_Pos == 2)
            {
                *(FrameBuffer_Temp_32++) = htob(Data_Temp);
                Data_Temp = 0;
                Data_Temp_Pos = 0;
                continue;
            }
            Data_Temp_Pos++;
        }
        if (FrameBufferBefore)
        {
            auto FrameBufferBefore_Temp_32 = (uint32_t*)FrameBufferBefore;
            *FrameBufferBefore_Temp_32 = htob(Data_Temp);
            if ((intptr_t)NextLine_Offset < 0)
                FrameBufferBefore -= FrameBufferBefore_Offset;
            else
                FrameBufferBefore += FrameBufferBefore_Offset;
        }
        else if (!Altern && Data_Temp_Pos)
        {
            *FrameBuffer_Temp_32 = htob(Data_Temp);
        }
        if (Altern)
        {
            auto NextPixelCountBefore = Data_Temp_Pos + Width - w;
            auto NextBlockOffset = NextPixelCountBefore / 3;
            Data_Temp_Pos_Begin = NextPixelCountBefore % 3;
            FrameBuffer_Temp_32 += NextBlockOffset;
        }
        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        if (!Altern)
            Next();
     }

protected:
    uint8_t*    FrameBufferBefore;
    uint32_t    Data_Temp_Pos_Begin;
    uint32_t    FrameBufferBefore_Offset;
    size_t      Width;
    bool        Altern;
};

#define transform_passthrough_dpx_Raw_Y_10_FilledA_BE transform_passthrough_dpx_Raw_Y_10_FilledX_BE<2>
#define transform_passthrough_dpx_Raw_Y_10_FilledB_BE transform_passthrough_dpx_Raw_Y_10_FilledX_BE<0>

//---------------------------------------------------------------------------
class transform_passthrough_dpx_Raw_Y_12_Packed_BE : public transform_dpx
{
public:
    transform_passthrough_dpx_Raw_Y_12_Packed_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_dpx_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        auto Width = Plane->Width();
        auto PixelsPerBlock = dpx::PixelsPerBlock((dpx::flavor)RawFrame->Flavor_Private);
        auto HasBlockSpan = (x_offset % PixelsPerBlock) || ((x_offset + w) % PixelsPerBlock);
        bool VFlip = dpx::IsVFlip(RawFrame->Flavor_Private);

        if (!HasBlockSpan && !VFlip)
        {
            FrameBufferBefore = nullptr;
            Data_Temp_Pos_Begin = 0;
            return;
        }

        if (VFlip)
        {
            auto Height = Plane->Height();
            y_offset = Height - 1 - y_offset;
        }

        auto FullLineBitCount = Width * 12;
        auto FullLineBlockCount = FullLineBitCount / 32;
        if (FullLineBitCount % 32)
            FullLineBlockCount++;
        auto SliceBeginBitCount = x_offset * 12;
        auto SliceBeginBlockCount = SliceBeginBitCount / 32;
        auto SliceEndBitCount = (x_offset + w) * 12;
        auto SliceEndBlockCount = SliceEndBitCount / 32;

        FrameBuffer = Plane->Buffer_Data() + (y_offset * FullLineBlockCount + SliceBeginBlockCount) * 4;
        NextLine_Offset = SliceBeginBlockCount - SliceEndBlockCount; // -(SliceEndBlockCount - SliceBeginBlockCount)
        if (VFlip)
            NextLine_Offset -= FullLineBlockCount;
        else
            NextLine_Offset += FullLineBlockCount;
        NextLine_Offset *= 4;
        Data_Temp_Pos_Begin = x_offset % 8;

        if (HasBlockSpan && x_offset + w < Width)
        {
            FrameBufferBefore = transform_Slot(Plane, x_offset, y_offset);
            FrameBufferBefore_Offset = (uint32_t)(Plane->Line_SliceCount() * 4);
        }
        else
            FrameBufferBefore = nullptr; // Last block in a line is padded so should be written immediately
    }

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        uint32_t Data_Temp = 0;
        auto Data_Temp_Pos = Data_Temp_Pos_Begin;
        uint32_t* FrameBuffer_Temp_32;
        size_t x = 0;

        FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;

        for (; x < w; x++)
        {
            switch (Data_Temp_Pos)
            {
            case 0:
            {
                Data_Temp  = y[x];
                break;
            }
            case 1:
            {
                Data_Temp |= y[x] << 12;
                break;
            }
            case 2:
            {
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((y[x] << 24) | Data_Temp));
                Data_Temp  = y[x] >> 8;
                break;
            }
            case 3:
            {
                Data_Temp |= y[x] << 4;
                break;
            }
            case 4:
            {
                Data_Temp |= y[x] << 16;
                break;
            }
            case 5:
            {
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((y[x] << 28) | Data_Temp));
                Data_Temp  = y[x] >>  4;
                break;
            }
            case 6:
            {
                Data_Temp |= y[x] <<  8;
                break;
            }
            default:
            {
                *(FrameBuffer_Temp_32++) = htob((uint32_t)((y[x] << 20) | Data_Temp));
                break;
            }
            }
            Data_Temp_Pos = (Data_Temp_Pos + 1 ) % 8;
        }
        if (Data_Temp_Pos)
        {
            if (FrameBufferBefore)
            {
                auto FrameBufferBefore_Temp_32 = (uint32_t*)FrameBufferBefore;
                *FrameBufferBefore_Temp_32 = htob(Data_Temp);
                if ((intptr_t)NextLine_Offset < 0)
                    FrameBufferBefore -= FrameBufferBefore_Offset;
                else
                    FrameBufferBefore += FrameBufferBefore_Offset;
            }
            else
            {
                *FrameBuffer_Temp_32 = htob(Data_Temp);
            }
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_32;
        Next();
    }

protected:
    uint8_t*    FrameBufferBefore;
    uint32_t    Data_Temp_Pos_Begin;
    uint32_t    FrameBufferBefore_Offset;
};

//---------------------------------------------------------------------------
class transform_passthrough_dpx_Raw_Y_16_LE : public transform_dpx
{
public:
    transform_passthrough_dpx_Raw_Y_16_LE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            *(FrameBuffer_Temp_16++) = htol((uint16_t)y[x]);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//---------------------------------------------------------------------------
class transform_passthrough_dpx_Raw_Y_16_BE : public transform_dpx
{
public:
    transform_passthrough_dpx_Raw_Y_16_BE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_dpx(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            *(FrameBuffer_Temp_16++) = htob((uint16_t)y[x]);
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//***************************************************************************
// TIFF
//***************************************************************************

//---------------------------------------------------------------------------
#define SAMEAS(PIX, SOURCE, DEST) \
class transform_##PIX##_##SOURCE : public transform_##PIX##_##DEST \
{ \
public: \
    transform_##PIX##_##SOURCE(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) : \
        transform_##PIX##_##DEST(RawFrame, x_offset, y_offset, w, h) {}; \
}; \

//---------------------------------------------------------------------------
SAMEAS(jpeg2000rct, tiff_Raw_RGB_8_U       , dpx_Raw_RGB_8)
SAMEAS(jpeg2000rct, tiff_Raw_RGB_16_U_LE   , dpx_Raw_RGB_16_LE)
SAMEAS(jpeg2000rct, tiff_Raw_RGB_16_U_BE   , dpx_Raw_RGB_16_BE)
SAMEAS(jpeg2000rct, tiff_Raw_RGBA_8_U      , dpx_Raw_RGBA_8)
SAMEAS(jpeg2000rct, tiff_Raw_RGBA_16_U_LE  , dpx_Raw_RGBA_16_LE)
SAMEAS(passthrough, tiff_Raw_Y_8_U         , dpx_Raw_Y_8)
SAMEAS(passthrough, tiff_Raw_Y_16_U_LE     , dpx_Raw_Y_16_LE)
SAMEAS(passthrough, tiff_Raw_Y_16_U_BE     , dpx_Raw_Y_16_BE)

//---------------------------------------------------------------------------
// Packed samples: 12-bit RGB or Y (2 pixels in 9 or 3 bytes), 10-bit RGB or Y (4 pixels in 15 or 5 bytes), samples packed from the MSB, lines begin on a byte boundary
// A pixel may begin inside a byte, the byte is written by the slice beginning in it, the slice before it puts its part in its slot,
// merged by transform_tiff_packed_Finalize() when all slices are decoded (lines of all planes if planar)
static void transform_tiff_packed_Finalize(raw_frame* RawFrame, size_t num_h_slices, size_t /*num_v_slices*/)
{
    const auto& Plane = RawFrame->Plane(0);
    auto Slots = Plane->Buffer_Extra().Data();
    if (!Slots)
        return;

    const auto Width = Plane->Width();
    const auto Height = Plane->Height();
    const auto Line_SliceCount = Plane->Line_SliceCount();
    const auto LineSize = Plane->BitsPerLine() / 8;
    const auto BitsPerPixel = Plane->BitsPerBlock() / Plane->PixelsPerBlock();

    // Slices ending inside a byte
    vector<size_t> Slices_x;
    for (size_t slice_x = 0; slice_x < num_h_slices - 1; slice_x++)
        if (((slice_x + 1) * Width / num_h_slices) * BitsPerPixel % 8)
            Slices_x.push_back(slice_x);
    if (Slices_x.empty())
        return;

    auto FrameBuffer = Plane->Buffer().Data();
    for (size_t y = 0; y < Height; y++)
    {
        for (const auto slice_x : Slices_x)
        {
            auto x2 = (slice_x + 1) * Width / num_h_slices;
            FrameBuffer[x2 * BitsPerPixel / 8] |= Slots[slice_x];
        }
        FrameBuffer += LineSize;
        Slots += Line_SliceCount;
    }
}

// 2 pixels
static inline void Pack_12_RGB(uint8_t* Dest, uint32_t r0, uint32_t g0, uint32_t b0, uint32_t r1, uint32_t g1, uint32_t b1)
{
    auto Value = htob((uint64_t)
        ( ((uint64_t)(r0 & 0xFFF) << 52)
        | ((uint64_t)(g0 & 0xFFF) << 40)
        | ((uint64_t)(b0 & 0xFFF) << 28)
        | ((uint64_t)(r1 & 0xFFF) << 16)
        | ((uint64_t)(g1 & 0xFFF) <<  4)
        | ((uint64_t)(b1 & 0xFFF) >>  8)));
    memcpy(Dest, &Value, 8);
    Dest[8] = (uint8_t)b1;
}

// 1 pixel at an even x, returns the last byte (its low half is not from this pixel)
static inline uint8_t Pack_12_RGB_First(uint8_t* Dest, uint32_t r, uint32_t g, uint32_t b)
{
    r &= 0xFFF;
    g &= 0xFFF;
    b &= 0xFFF;
    Dest[0] = (uint8_t)(r >> 4);
    Dest[1] = (uint8_t)((r << 4) | (g >> 8));
    Dest[2] = (uint8_t)g;
    Dest[3] = (uint8_t)(b >> 4);
    return (uint8_t)(b << 4);
}

// 1 pixel at an odd x, the high half of the first byte is not from this pixel
static inline void Pack_12_RGB_Second(uint8_t* Dest, uint32_t r, uint32_t g, uint32_t b)
{
    r &= 0xFFF;
    g &= 0xFFF;
    b &= 0xFFF;
    Dest[0] = (uint8_t)(r >> 8);
    Dest[1] = (uint8_t)r;
    Dest[2] = (uint8_t)(g >> 4);
    Dest[3] = (uint8_t)((g << 4) | (b >> 8));
    Dest[4] = (uint8_t)b;
}

// 2 pixels of 10-bit RGB in the low 60 bits
static inline uint64_t Bits_10_RGB(uint32_t r0, uint32_t g0, uint32_t b0, uint32_t r1, uint32_t g1, uint32_t b1)
{
    return ((uint64_t)(r0 & 0x3FF) << 50)
         | ((uint64_t)(g0 & 0x3FF) << 40)
         | ((uint64_t)(b0 & 0x3FF) << 30)
         | ((uint64_t)(r1 & 0x3FF) << 20)
         | ((uint64_t)(g1 & 0x3FF) << 10)
         |  (uint64_t)(b1 & 0x3FF);
}

// 4 pixels of 10-bit RGB in 15 bytes
static inline void Pack_10_RGB(uint8_t* Dest, uint64_t Bits01, uint64_t Bits23)
{
    auto Value = htob((Bits01 << 4) | (Bits23 >> 56));
    memcpy(Dest, &Value, 8);
    Value = htob(Bits23 << 8);
    memcpy(Dest + 8, &Value, 7);
}

// 1 sample, writes the complete bytes
static inline void Pack_Bits(uint8_t*& Dest, uint32_t& Bits, size_t& Bits_Count, uint32_t Value, size_t Value_Bits)
{
    Bits = (Bits << Value_Bits) | (Value & ((1 << Value_Bits) - 1));
    Bits_Count += Value_Bits;
    while (Bits_Count >= 8)
    {
        Bits_Count -= 8;
        *(Dest++) = (uint8_t)(Bits >> Bits_Count);
    }
}

// JPEG2000-RCT to RGB, 10-bit or 12-bit
template<int Bits>
static inline void RCT_Packed(const pixel_t* y, const pixel_t* u, const pixel_t* v, size_t x, uint32_t& R, uint32_t& G, uint32_t& B)
{
    JPEG2000RCT(((pixel_t)1) << Bits);
    R = (uint32_t)r;
    G = (uint32_t)b; // Exception indicated in specs, g and b are inverted
    B = (uint32_t)g;
}

class transform_tiff_packed : public transform_base
{
public:
    transform_tiff_packed(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t) :
        w(w)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_tiff_packed_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        const auto BitsPerPixel = Plane->BitsPerBlock() / Plane->PixelsPerBlock();
        NextLine_Offset = Plane->BitsPerLine() / 8;
        FrameBuffer = Plane->Buffer().Data() + y_offset * NextLine_Offset + x_offset * BitsPerPixel / 8;
        Begin_Bits = x_offset * BitsPerPixel % 8;
        auto x_End = x_offset + w;
        if (x_End * BitsPerPixel % 8 && x_End < Plane->Width())
        {
            Slot = transform_Slot(Plane, x_offset, y_offset, 1);
            Slot_Offset = Plane->Line_SliceCount();
        }
        else
            Slot = nullptr;
    }

protected:
    // Byte with the end of the last pixel in its high bits
    inline void Last(uint8_t* Dest, uint8_t Value)
    {
        if (Slot)
        {
            *Slot = Value;
            Slot += Slot_Offset;
        }
        else
            *Dest = Value; // End of line, the low bits are padding
    }

    inline void Next()
    {
        FrameBuffer += NextLine_Offset;
    }

    uint8_t*    FrameBuffer;
    size_t      w;
    size_t      NextLine_Offset;
    size_t      Begin_Bits; // High bits of the first byte, from the slice before
    uint8_t*    Slot;
    size_t      Slot_Offset;
};

class transform_jpeg2000rct_tiff_Raw_RGB_12_U : public transform_tiff_packed
{
public:
    transform_jpeg2000rct_tiff_Raw_RGB_12_U(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_tiff_packed(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        auto Dest = FrameBuffer;
        uint32_t r0, g0, b0, r1, g1, b1;
        size_t x = 0;
        if (Begin_Bits)
        {
            RCT_Packed<12>(y, u, v, x, r0, g0, b0);
            Pack_12_RGB_Second(Dest, r0, g0, b0);
            Dest += 5;
            x++;
        }
        for (; x + 2 <= w; x += 2)
        {
            RCT_Packed<12>(y, u, v, x, r0, g0, b0);
            RCT_Packed<12>(y, u, v, x + 1, r1, g1, b1);
            Pack_12_RGB(Dest, r0, g0, b0, r1, g1, b1);
            Dest += 9;
        }
        if (x < w)
        {
            RCT_Packed<12>(y, u, v, x, r0, g0, b0);
            Last(Dest + 4, Pack_12_RGB_First(Dest, r0, g0, b0));
        }

        Next();
    }
};

class transform_passthrough_tiff_Raw_Y_12_U : public transform_tiff_packed
{
public:
    transform_passthrough_tiff_Raw_Y_12_U(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_tiff_packed(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        auto Dest = FrameBuffer;
        size_t x = 0;
        if (Begin_Bits)
        {
            auto y0 = (uint32_t)y[0] & 0xFFF;
            Dest[0] = (uint8_t)(y0 >> 8);
            Dest[1] = (uint8_t)y0;
            Dest += 2;
            x++;
        }
        for (; x + 2 <= w; x += 2)
        {
            auto y0 = (uint32_t)y[x] & 0xFFF;
            auto y1 = (uint32_t)y[x + 1] & 0xFFF;
            Dest[0] = (uint8_t)(y0 >> 4);
            Dest[1] = (uint8_t)((y0 << 4) | (y1 >> 8));
            Dest[2] = (uint8_t)y1;
            Dest += 3;
        }
        if (x < w)
        {
            auto y0 = (uint32_t)y[x] & 0xFFF;
            Dest[0] = (uint8_t)(y0 >> 4);
            Last(Dest + 1, (uint8_t)(y0 << 4));
        }

        Next();
    }
};

class transform_passthrough_tiff_Raw_Y_10_U : public transform_tiff_packed
{
public:
    transform_passthrough_tiff_Raw_Y_10_U(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_tiff_packed(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        auto Dest = FrameBuffer;
        size_t x = 0;
        uint32_t Bits = 0; // High bits of the first byte are 0 here, from the slice before
        size_t Bits_Count = Begin_Bits;
        for (; Bits_Count && x < w; x++)
            Pack_Bits(Dest, Bits, Bits_Count, (uint32_t)y[x], 10);
        for (; x + 4 <= w; x += 4)
        {
            auto y0 = (uint32_t)y[x] & 0x3FF;
            auto y1 = (uint32_t)y[x + 1] & 0x3FF;
            auto y2 = (uint32_t)y[x + 2] & 0x3FF;
            auto y3 = (uint32_t)y[x + 3] & 0x3FF;
            Dest[0] = (uint8_t)(y0 >> 2);
            Dest[1] = (uint8_t)((y0 << 6) | (y1 >> 4));
            Dest[2] = (uint8_t)((y1 << 4) | (y2 >> 6));
            Dest[3] = (uint8_t)((y2 << 2) | (y3 >> 8));
            Dest[4] = (uint8_t)y3;
            Dest += 5;
        }
        for (; x < w; x++)
            Pack_Bits(Dest, Bits, Bits_Count, (uint32_t)y[x], 10);
        if (Bits_Count)
            Last(Dest, (uint8_t)(Bits << (8 - Bits_Count)));

        Next();
    }
};

class transform_jpeg2000rct_tiff_Raw_RGB_10_U : public transform_tiff_packed
{
public:
    transform_jpeg2000rct_tiff_Raw_RGB_10_U(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_tiff_packed(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        auto Dest = FrameBuffer;
        uint32_t r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3;
        size_t x = 0;
        uint32_t Bits = 0; // High bits of the first byte are 0 here, from the slice before
        size_t Bits_Count = Begin_Bits;
        for (; Bits_Count && x < w; x++)
            Pixel(Dest, Bits, Bits_Count, y, u, v, x);
        for (; x + 4 <= w; x += 4)
        {
            RCT_Packed<10>(y, u, v, x, r0, g0, b0);
            RCT_Packed<10>(y, u, v, x + 1, r1, g1, b1);
            RCT_Packed<10>(y, u, v, x + 2, r2, g2, b2);
            RCT_Packed<10>(y, u, v, x + 3, r3, g3, b3);
            Pack_10_RGB(Dest, Bits_10_RGB(r0, g0, b0, r1, g1, b1), Bits_10_RGB(r2, g2, b2, r3, g3, b3));
            Dest += 15;
        }
        for (; x < w; x++)
            Pixel(Dest, Bits, Bits_Count, y, u, v, x);
        if (Bits_Count)
            Last(Dest, (uint8_t)(Bits << (8 - Bits_Count)));

        Next();
    }

private:
    static inline void Pixel(uint8_t*& Dest, uint32_t& Bits, size_t& Bits_Count, const pixel_t* y, const pixel_t* u, const pixel_t* v, size_t x)
    {
        uint32_t r, g, b;
        RCT_Packed<10>(y, u, v, x, r, g, b);
        Pack_Bits(Dest, Bits, Bits_Count, r, 10);
        Pack_Bits(Dest, Bits, Bits_Count, g, 10);
        Pack_Bits(Dest, Bits, Bits_Count, b, 10);
    }
};

//---------------------------------------------------------------------------
// Other flavors: samples of a line computed first, then written packed from the MSB with any bit depth (or 16-bit little endian),
// with the components of a pixel after each other or in planes after each other (lines of all planes in the plane of the raw frame)
class transform_tiff_generic : public transform_base
{
public:
    transform_tiff_generic(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t Components, size_t Bits, bool Planar, bool LE) :
        w(w),
        Components_(Components),
        Bits_(Bits),
        LE_(LE),
        Lines_(Planar ? Components : 1)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_tiff_packed_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        const auto BitsPerPixel = Plane->BitsPerBlock() / Plane->PixelsPerBlock(); // Of a line
        const auto Height = Plane->Height() / Lines_;
        NextLine_Offset = Plane->BitsPerLine() / 8;
        Begin_Bits = x_offset * BitsPerPixel % 8;
        auto x_End = x_offset + w;
        auto HasSlot = x_End * BitsPerPixel % 8 && x_End < Plane->Width();
        Slot_Offset = Plane->Line_SliceCount();
        for (size_t l = 0; l < Lines_; l++)
        {
            FrameBuffer[l] = Plane->Buffer().Data() + (l * Height + y_offset) * NextLine_Offset + x_offset * BitsPerPixel / 8;
            Slot[l] = HasSlot ? transform_Slot(Plane, x_offset, l * Height + y_offset, 1) : nullptr;
        }
        Samples.resize(Components_ * w);
    }

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t* a)
    {
        Get(y, u, v, a);
        if (Lines_ == 1)
            Write(0, Samples.data(), Components_);
        else
            for (size_t l = 0; l < Lines_; l++)
                Write(l, Samples.data() + l * w, 1);
    }

protected:
    // Sample of component c of pixel x in Samples[c * w + x]
    virtual void Get(const pixel_t* y, const pixel_t* u, const pixel_t* v, const pixel_t* a) = 0;

    vector<uint32_t> Samples;
    size_t      w;

private:
    // Count components of a pixel after each other, component c of pixel x in Src[c * w + x]
    void Write(size_t l, const uint32_t* Src, size_t Count)
    {
        auto Dest = FrameBuffer[l];
        if (LE_)
        {
            for (size_t x = 0; x < w; x++)
                for (size_t c = 0; c < Count; c++)
                {
                    auto Value = Src[c * w + x];
                    *(Dest++) = (uint8_t)Value;
                    *(Dest++) = (uint8_t)(Value >> 8);
                }
        }
        else
        {
            uint32_t Value = 0; // High bits of the first byte are 0 here, from the slice before
            size_t Value_Count = Begin_Bits;
            for (size_t x = 0; x < w; x++)
                for (size_t c = 0; c < Count; c++)
                    Pack_Bits(Dest, Value, Value_Count, Src[c * w + x], Bits_);
            if (Value_Count)
            {
                // Byte with the end of the last pixel in its high bits
                if (Slot[l])
                {
                    *Slot[l] = (uint8_t)(Value << (8 - Value_Count));
                    Slot[l] += Slot_Offset;
                }
                else
                    *Dest = (uint8_t)(Value << (8 - Value_Count)); // End of line, the low bits are padding
            }
        }
        FrameBuffer[l] += NextLine_Offset;
    }

    static const size_t Lines_Max = 3;
    size_t      Components_;
    size_t      Bits_;
    bool        LE_;
    size_t      Lines_;
    uint8_t*    FrameBuffer[Lines_Max];
    uint8_t*    Slot[Lines_Max];
    size_t      Slot_Offset;
    size_t      NextLine_Offset;
    size_t      Begin_Bits; // High bits of the first byte, from the slice before
};

// From JPEG2000-RCT with Coded bits, samples with Bits bits (less bits are from samples scaled to 8 bits)
// 1 component is gray coded as RGB (e.g. from FFmpeg palette)
template<size_t Coded, size_t Bits, size_t Components, bool Planar = false, bool LE = false>
class transform_jpeg2000rct_tiff_generic : public transform_tiff_generic
{
public:
    transform_jpeg2000rct_tiff_generic(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t) :
        transform_tiff_generic(RawFrame, x_offset, y_offset, w, Components, Bits, Planar, LE) {};

private:
    void Get(const pixel_t* y, const pixel_t* u, const pixel_t* v, const pixel_t* a)
    {
        const size_t Shift = Coded - Bits;
        const bool Inverted = Coded > 8 && Coded < 16; // Exception indicated in specs, g and b are inverted if 9-15 bits
        auto S = Samples.data();
        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << Coded);
            if (Inverted)
                swap(g, b);
            if (Components == 1)
            {
                S[x] = (uint32_t)g >> Shift;
                continue;
            }
            S[x] = (uint32_t)r >> Shift;
            S[w + x] = (uint32_t)g >> Shift;
            S[2 * w + x] = (uint32_t)b >> Shift;
        }
    }
};

// From Y with Coded bits, samples with Bits bits (less bits are from samples scaled to 8 bits)
template<size_t Coded, size_t Bits>
class transform_passthrough_tiff_generic : public transform_tiff_generic
{
public:
    transform_passthrough_tiff_generic(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t) :
        transform_tiff_generic(RawFrame, x_offset, y_offset, w, 1, Bits, false, false) {};

private:
    void Get(const pixel_t* y, const pixel_t*, const pixel_t*, const pixel_t*)
    {
        const size_t Shift = Coded - Bits;
        auto S = Samples.data();
        for (size_t x = 0; x < w; x++)
            S[x] = (uint32_t)y[x] >> Shift;
    }
};

#define transform_passthrough_tiff_Raw_Y_14_U               transform_passthrough_tiff_generic<14, 14>
#define transform_passthrough_tiff_Raw_Y_6_U                transform_passthrough_tiff_generic< 8,  6>
#define transform_jpeg2000rct_tiff_Raw_Y_2_U                transform_jpeg2000rct_tiff_generic< 8,  2, 1>
#define transform_jpeg2000rct_tiff_Raw_Y_4_U                transform_jpeg2000rct_tiff_generic< 8,  4, 1>
#define transform_jpeg2000rct_tiff_Raw_RGB_14_U             transform_jpeg2000rct_tiff_generic<14, 14, 3>
#define transform_jpeg2000rct_tiff_Raw_RGB_2_U              transform_jpeg2000rct_tiff_generic< 8,  2, 3>
#define transform_jpeg2000rct_tiff_Raw_RGB_4_U              transform_jpeg2000rct_tiff_generic< 8,  4, 3>
#define transform_jpeg2000rct_tiff_Raw_RGB_6_U              transform_jpeg2000rct_tiff_generic< 8,  6, 3>
#define transform_jpeg2000rct_tiff_Raw_RGB_8_U_Planar       transform_jpeg2000rct_tiff_generic< 8,  8, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_16_U_LE_Planar   transform_jpeg2000rct_tiff_generic<16, 16, 3, true, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_16_U_BE_Planar   transform_jpeg2000rct_tiff_generic<16, 16, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_10_U_Planar      transform_jpeg2000rct_tiff_generic<10, 10, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_12_U_Planar      transform_jpeg2000rct_tiff_generic<12, 12, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_14_U_Planar      transform_jpeg2000rct_tiff_generic<14, 14, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_2_U_Planar       transform_jpeg2000rct_tiff_generic< 8,  2, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_4_U_Planar       transform_jpeg2000rct_tiff_generic< 8,  4, 3, true>
#define transform_jpeg2000rct_tiff_Raw_RGB_6_U_Planar       transform_jpeg2000rct_tiff_generic< 8,  6, 3, true>

//***************************************************************************
// EXR
//***************************************************************************

//---------------------------------------------------------------------------
class transform_exr : public transform_base
{
public:
    static const size_t Plane_Count = 3; // TODO: handle when not 3 components
    transform_exr(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        w(w)
    {
        const auto& Plane = RawFrame->Plane(0);
        FrameBuffer = Plane->Buffer_Data(0, y_offset); // x_offset span is not supported
        if (x_offset)
        {
            FrameBuffer += x_offset * (Plane->BitsPerBlock() / 8) / Plane->PixelsPerBlock() / Plane_Count;
        }
        else
        {
            auto FrameBuffer_Temp2 = FrameBuffer;
            for (size_t y = 0; y < h; ++y)
            {
                auto* FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer_Temp2;
                FrameBuffer_Temp_32[0] = htol((uint32_t)(y_offset + y));
                FrameBuffer_Temp_32[1] = htol((uint32_t)(Plane->ValidBitsPerLine() / 8));
                FrameBuffer_Temp2 += (Plane->BitsPerLine() / 8);
            }
        }

        FrameBuffer += 8;
        FrameWidth = Plane->Width();
        NextLine_Offset = (Plane->BitsPerLine() / 8) - w * (Plane->BitsPerBlock() / 8) / Plane->PixelsPerBlock() / Plane_Count;
    }

    inline void Next()
    {
        FrameBuffer += NextLine_Offset;
    }

protected:
    uint8_t*    FrameBuffer;
    size_t      w;
    size_t      FrameWidth;
    size_t      NextLine_Offset;
};

//---------------------------------------------------------------------------
class transform_jpeg2000rct_exr_Raw_RGB_16 : public transform_exr
{
public:
    transform_jpeg2000rct_exr_Raw_RGB_16(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_exr(RawFrame, x_offset, y_offset, w, h) {};

    void From(pixel_t* y, pixel_t* u, pixel_t* v, pixel_t*)
    {
        auto FrameBuffer_Temp_16 = (uint16_t*)FrameBuffer;

        for (size_t x = 0; x < w; x++)
        {
            JPEG2000RCT(((pixel_t)1) << 16);
            FrameBuffer_Temp_16[0] = htol((uint16_t)b);
            FrameBuffer_Temp_16[FrameWidth] = htol((uint16_t)g);
            FrameBuffer_Temp_16[FrameWidth * 2] = htol((uint16_t)r);
            FrameBuffer_Temp_16++;
        }

        FrameBuffer = (uint8_t*)FrameBuffer_Temp_16;
        Next();
    }
};

//***************************************************************************
// v210
//***************************************************************************

//---------------------------------------------------------------------------
// 6 pixels in 4 32-bit words, Cb Y Cr / Y Cb Y / Cr Y Cb / Y Cr Y
// A slice beginning inside a block writes the words from its first component, the slice before it puts its components in these words (up to 2) in its slot,
// merged by transform_v210_Finalize() when all slices are decoded
// Chroma of a slice is from x_offset / 2, ceil(w / 2) samples, so a pair split by a slice boundary may be in both slices
static const uint8_t transform_v210_FirstWord[6] = { 0, 0, 1, 1, 2, 2 }; // First word of a slice beginning at this pixel of a block (luma or chroma)
static const size_t transform_v210_Slot_Size = 8; // 2 words

static void transform_v210_Finalize(raw_frame* RawFrame, size_t num_h_slices, size_t /*num_v_slices*/)
{
    const auto& Plane = RawFrame->Plane(0);
    auto Slots = Plane->Buffer_Extra().Data();
    if (!Slots)
        return;

    const auto Width = Plane->Width();
    const auto Height = Plane->Height();
    const auto Line_SliceCount = Plane->Line_SliceCount();
    const auto LineSize = Plane->BitsPerLine() / 8;

    // Slices ending inside a block
    vector<size_t> Slices_x;
    for (size_t slice_x = 0; slice_x < num_h_slices - 1; slice_x++)
        if (((slice_x + 1) * Width / num_h_slices) % 6)
            Slices_x.push_back(slice_x);
    if (Slices_x.empty())
        return;

    for (size_t y = 0; y < Height; y++)
    {
        auto FrameBuffer_Temp_32 = (uint32_t*)(Plane->Buffer().Data() + y * LineSize);
        for (const auto slice_x : Slices_x)
        {
            auto x2 = (slice_x + 1) * Width / num_h_slices;
            auto Word = x2 / 6 * 4 + transform_v210_FirstWord[x2 % 6];
            auto Slot_Temp_32 = (const uint32_t*)(Slots + slice_x * transform_v210_Slot_Size);
            FrameBuffer_Temp_32[Word] |= Slot_Temp_32[0];
            FrameBuffer_Temp_32[Word + 1] |= Slot_Temp_32[1];
        }
        Slots += Line_SliceCount * transform_v210_Slot_Size;
    }
}

class transform_v210 : public transform_base
{
public:
    transform_v210(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        w(w),
        h(h)
    {
        if (!x_offset && !y_offset)
            RawFrame->Finalize_Function = transform_v210_Finalize;

        const auto& Plane = RawFrame->Plane(0);
        NextLine_Offset = Plane->Width() * 8 / 3;
        Line = h;
        Pass = 0;

        auto x_End = x_offset + w;
        HasBlockSpan = (x_offset % 6) || (x_End % 6);
        if (!HasBlockSpan)
        {
            FrameBuffer = Plane->Buffer().Data()
                + y_offset * (Plane->BitsPerLine() / 8)
                + x_offset * (Plane->BitsPerBlock() / 8) / Plane->PixelsPerBlock();
            return;
        }

        // Words of the slice up to the first word of the next slice, components after them are in the slot
        FrameBuffer = Plane->Buffer().Data() + y_offset * NextLine_Offset;
        x_Begin = x_offset;
        Word_Begin = x_offset / 6 * 4 + transform_v210_FirstWord[x_offset % 6];
        Word_End = x_End / 6 * 4 + transform_v210_FirstWord[x_End % 6];
        if (x_End % 6 && x_End < Plane->Width())
        {
            Slot = transform_Slot(Plane, x_offset, y_offset, transform_v210_Slot_Size);
            Slot_Offset = Plane->Line_SliceCount() * transform_v210_Slot_Size;
        }
        else
            Slot = nullptr;
    }

    inline void Next()
    {
        FrameBuffer += NextLine_Offset;
        if (HasBlockSpan && Slot)
            Slot += Slot_Offset;
    }

    void From(pixel_t* y, pixel_t*, pixel_t*, pixel_t*)
    {
        if (HasBlockSpan)
            From_BlockSpan(y);
        else
            From_Blocks(y);

        Next();
        Line--;
        if (!Line)
        {
            FrameBuffer -= h * NextLine_Offset;
            if (HasBlockSpan && Slot)
                Slot -= h * Slot_Offset;
            Line = h;
            if (!Pass)
                w = (w + 1) / 2;
            Pass++;
        }
    }

private:
    // Component by component, with the position of each component (word in the block, shift) per plane
    void From_BlockSpan(pixel_t* y)
    {
        static const uint8_t Positions[3][6][2] =
        {
            { { 0, 10 }, { 1,  0 }, { 1, 20 }, { 2, 10 }, { 3,  0 }, { 3, 20 } }, // Y
            { { 0,  0 }, { 1, 10 }, { 2, 20 }, { 0,  0 }, { 0,  0 }, { 0,  0 } }, // Cb
            { { 0, 20 }, { 2,  0 }, { 3, 10 }, { 0,  0 }, { 0,  0 }, { 0,  0 } }, // Cr
        };
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;
        auto Slot_Temp_32 = (uint32_t*)Slot;
        size_t PerBlock, x_Begin_Plane;
        if (!Pass)
        {
            // Words of the slice are initialized with the luma, including words shared with the previous slice
            for (auto i = Word_Begin; i < Word_End; i++)
                FrameBuffer_Temp_32[i] = 0;
            if (Slot_Temp_32)
            {
                Slot_Temp_32[0] = 0;
                Slot_Temp_32[1] = 0;
            }
            PerBlock = 6;
            x_Begin_Plane = x_Begin;
        }
        else
        {
            PerBlock = 3;
            x_Begin_Plane = x_Begin / 2;
        }
        const auto& Plane_Positions = Positions[Pass];
        for (size_t x = 0; x < w; x++)
        {
            auto x_Plane = x_Begin_Plane + x;
            const auto& Position = Plane_Positions[x_Plane % PerBlock];
            auto Word = x_Plane / PerBlock * 4 + Position[0];
            auto Value = htol((uint32_t)y[x] << Position[1]);
            if (Word < Word_End)
                FrameBuffer_Temp_32[Word] |= Value;
            else if (Slot_Temp_32 && Word - Word_End < transform_v210_Slot_Size / 4)
                Slot_Temp_32[Word - Word_End] |= Value;
        }
    }

    void From_Blocks(pixel_t* y)
    {
        auto FrameBuffer_Temp_32 = (uint32_t*)FrameBuffer;

        switch (Pass)
        {
        case 0:
            for (size_t x = 0; x < w; x += 3)
            {
                *(FrameBuffer_Temp_32++) = htol(((uint32_t)y[x    ] << 10)                             );
                *(FrameBuffer_Temp_32++) = htol(((uint32_t)y[x + 1]      ) | ((uint32_t)y[x + 2] << 20));
            }
            break;
        case 1:
           for (size_t x = 0; x < w; x += 3)
           {
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x    ]      ));
               FrameBuffer_Temp_32++;
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x + 1] << 10));
               FrameBuffer_Temp_32++;
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x + 2] << 20));
               FrameBuffer_Temp_32++;
               FrameBuffer_Temp_32++;
           }
            break;
        case 2:
           for (size_t x = 0; x < w; x += 3)
           {
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x    ] << 20));
               FrameBuffer_Temp_32++;
               FrameBuffer_Temp_32++;
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x + 1]      ));
               FrameBuffer_Temp_32++;
               *FrameBuffer_Temp_32 = htol(ltoh(*FrameBuffer_Temp_32) | ((uint32_t)y[x + 2] << 10));
               FrameBuffer_Temp_32++;
           }
            break;
        }
    }

protected:
    uint8_t*    FrameBuffer;
    size_t      w;
    size_t      h;
    size_t      NextLine_Offset;
    size_t      Line;
    size_t      Pass;
    bool        HasBlockSpan;
    size_t      x_Begin;
    size_t      Word_Begin;
    size_t      Word_End;
    uint8_t*    Slot;
    size_t      Slot_Offset;
};

//***************************************************************************
// AVI
//***************************************************************************

//---------------------------------------------------------------------------
class transform_passthrough_avi_v210 : public transform_v210
{
public:
    transform_passthrough_avi_v210(raw_frame* RawFrame, size_t x_offset, size_t y_offset, size_t w, size_t h) :
        transform_v210(RawFrame, x_offset, y_offset, w, h) {};
};

//***************************************************************************
// List
//***************************************************************************

//---------------------------------------------------------------------------
#define TRANSFORM_PIX_BEGIN(PIXSTYLE) \
case (pix_style::PIXSTYLE) : \
    switch (RawFrame->Flavor) \
    { \

#define TRANSFORM_PIX_END() \
    default: \
        return new transform_null; \
    } \

#define TRANSFORM_FLAVOR_BEGIN(FORMAT1, FORMAT2) \
case raw_frame::flavor::FORMAT2: \
    switch ((FORMAT1::flavor)RawFrame->Flavor_Private) \
    { \

#define TRANSFORM_FLAVOR_END() \
    default: \
        return new transform_null; \
    } \

#define TRANSFORM_CASE(TRANSFORMSTYLE, FORMAT, FLAVOR) \
case FORMAT::flavor::FLAVOR: \
    return new transform_##TRANSFORMSTYLE##_##FORMAT##_##FLAVOR(RawFrame, x_offset, y_offset, w, h); \

//---------------------------------------------------------------------------
transform_base* Transform_Init(raw_frame* RawFrame, pix_style PixStyle, size_t /*Bits*/, size_t x_offset, size_t y_offset, size_t w, size_t h)
{
    switch (PixStyle)
    {
    TRANSFORM_PIX_BEGIN(RGBA)
        TRANSFORM_FLAVOR_BEGIN(dpx, DPX)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_8)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_10_FilledA_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_10_FilledA_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_12_Packed_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_12_FilledA_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_12_FilledA_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_16_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGB_16_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_8)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_10_FilledA_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_10_FilledA_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_12_Packed_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_12_FilledA_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_12_FilledA_BE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_16_LE)
            TRANSFORM_CASE(jpeg2000rct, dpx, Raw_RGBA_16_BE)
        TRANSFORM_FLAVOR_END()
        TRANSFORM_FLAVOR_BEGIN(tiff, TIFF)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_8_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_16_U_LE)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_16_U_BE)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGBA_8_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGBA_16_U_LE)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_12_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_10_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_Y_2_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_Y_4_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_14_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_2_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_4_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_6_U)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_8_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_16_U_LE_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_16_U_BE_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_10_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_12_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_14_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_2_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_4_U_Planar)
            TRANSFORM_CASE(jpeg2000rct, tiff, Raw_RGB_6_U_Planar)
        TRANSFORM_FLAVOR_END()
        TRANSFORM_FLAVOR_BEGIN(exr, EXR)
            TRANSFORM_CASE(jpeg2000rct, exr, Raw_RGB_16)
        TRANSFORM_FLAVOR_END()
    TRANSFORM_PIX_END()
    TRANSFORM_PIX_BEGIN(YUVA)
        TRANSFORM_FLAVOR_BEGIN(dpx, DPX)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_8)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_10_FilledA_BE)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_10_FilledB_BE)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_12_Packed_BE)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_16_LE)
            TRANSFORM_CASE(passthrough, dpx, Raw_Y_16_BE)
        TRANSFORM_FLAVOR_END()
        TRANSFORM_FLAVOR_BEGIN(tiff, TIFF)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_8_U)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_16_U_LE)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_16_U_BE)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_12_U)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_10_U)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_14_U)
            TRANSFORM_CASE(passthrough, tiff, Raw_Y_6_U)
        TRANSFORM_FLAVOR_END()
        TRANSFORM_FLAVOR_BEGIN(avi, AVI)
            TRANSFORM_CASE(passthrough, avi, v210)
        TRANSFORM_FLAVOR_END()
    TRANSFORM_PIX_END()
    default:
        return new transform_null;
    }
}

//***************************************************************************
// Coded formats
//***************************************************************************

//---------------------------------------------------------------------------
// Same list as in Transform_Init(): a flavor added there must also be here
// Bits: of the coded samples, 8 for the samples with less bits (scaled to 8 bits)
bool Transform_Format(const raw_frame* RawFrame, coded_format& Format)
{
    Format = coded_format();
    auto Set = [&](pix_style PixStyle, size_t Bits, bool HasAlpha = false)
    {
        Format.PixStyle = PixStyle;
        Format.Bits = Bits;
        Format.HasAlpha = HasAlpha;
        return true;
    };
    switch (RawFrame->Flavor)
    {
    case raw_frame::flavor::DPX:
        switch ((dpx::flavor)RawFrame->Flavor_Private)
        {
        case dpx::flavor::Raw_RGB_8:                return Set(pix_style::RGBA,  8);
        case dpx::flavor::Raw_RGB_10_FilledA_LE:
        case dpx::flavor::Raw_RGB_10_FilledA_BE:    return Set(pix_style::RGBA, 10);
        case dpx::flavor::Raw_RGB_12_Packed_BE:
        case dpx::flavor::Raw_RGB_12_FilledA_LE:
        case dpx::flavor::Raw_RGB_12_FilledA_BE:    return Set(pix_style::RGBA, 12);
        case dpx::flavor::Raw_RGB_16_LE:
        case dpx::flavor::Raw_RGB_16_BE:            return Set(pix_style::RGBA, 16);
        case dpx::flavor::Raw_RGBA_8:               return Set(pix_style::RGBA,  8, true);
        case dpx::flavor::Raw_RGBA_10_FilledA_LE:
        case dpx::flavor::Raw_RGBA_10_FilledA_BE:   return Set(pix_style::RGBA, 10, true);
        case dpx::flavor::Raw_RGBA_12_Packed_BE:
        case dpx::flavor::Raw_RGBA_12_FilledA_LE:
        case dpx::flavor::Raw_RGBA_12_FilledA_BE:   return Set(pix_style::RGBA, 12, true);
        case dpx::flavor::Raw_RGBA_16_LE:
        case dpx::flavor::Raw_RGBA_16_BE:           return Set(pix_style::RGBA, 16, true);
        case dpx::flavor::Raw_Y_8:                  return Set(pix_style::YUVA,  8);
        case dpx::flavor::Raw_Y_10_FilledA_BE:
        case dpx::flavor::Raw_Y_10_FilledB_BE:      return Set(pix_style::YUVA, 10);
        case dpx::flavor::Raw_Y_12_Packed_BE:       return Set(pix_style::YUVA, 12);
        case dpx::flavor::Raw_Y_16_LE:
        case dpx::flavor::Raw_Y_16_BE:              return Set(pix_style::YUVA, 16);
        default:                                    return false;
        }
    case raw_frame::flavor::TIFF:
        switch ((tiff::flavor)RawFrame->Flavor_Private)
        {
        case tiff::flavor::Raw_Y_2_U: // Decoded as RGB by FFmpeg
        case tiff::flavor::Raw_Y_4_U:
        case tiff::flavor::Raw_RGB_2_U:
        case tiff::flavor::Raw_RGB_2_U_Planar:
        case tiff::flavor::Raw_RGB_4_U:
        case tiff::flavor::Raw_RGB_4_U_Planar:
        case tiff::flavor::Raw_RGB_6_U:
        case tiff::flavor::Raw_RGB_6_U_Planar:
        case tiff::flavor::Raw_RGB_8_U:
        case tiff::flavor::Raw_RGB_8_U_Planar:      return Set(pix_style::RGBA,  8);
        case tiff::flavor::Raw_RGB_10_U:
        case tiff::flavor::Raw_RGB_10_U_Planar:     return Set(pix_style::RGBA, 10);
        case tiff::flavor::Raw_RGB_12_U:
        case tiff::flavor::Raw_RGB_12_U_Planar:     return Set(pix_style::RGBA, 12);
        case tiff::flavor::Raw_RGB_14_U:
        case tiff::flavor::Raw_RGB_14_U_Planar:     return Set(pix_style::RGBA, 14);
        case tiff::flavor::Raw_RGB_16_U_LE:
        case tiff::flavor::Raw_RGB_16_U_BE:
        case tiff::flavor::Raw_RGB_16_U_LE_Planar:
        case tiff::flavor::Raw_RGB_16_U_BE_Planar:  return Set(pix_style::RGBA, 16);
        case tiff::flavor::Raw_RGBA_8_U:            return Set(pix_style::RGBA,  8, true);
        case tiff::flavor::Raw_RGBA_16_U_LE:        return Set(pix_style::RGBA, 16, true);
        case tiff::flavor::Raw_Y_6_U:
        case tiff::flavor::Raw_Y_8_U:               return Set(pix_style::YUVA,  8);
        case tiff::flavor::Raw_Y_10_U:              return Set(pix_style::YUVA, 10);
        case tiff::flavor::Raw_Y_12_U:              return Set(pix_style::YUVA, 12);
        case tiff::flavor::Raw_Y_14_U:              return Set(pix_style::YUVA, 14);
        case tiff::flavor::Raw_Y_16_U_LE:
        case tiff::flavor::Raw_Y_16_U_BE:           return Set(pix_style::YUVA, 16);
        default:                                    return false;
        }
    case raw_frame::flavor::EXR:
        switch ((exr::flavor)RawFrame->Flavor_Private)
        {
        case exr::flavor::Raw_RGB_16:               return Set(pix_style::RGBA, 16);
        default:                                    return false;
        }
    case raw_frame::flavor::AVI:
        switch ((avi::flavor)RawFrame->Flavor_Private)
        {
        case avi::flavor::v210:
            Format.HasChroma = true;
            Format.Chroma_Shift_h = 1;
            return Set(pix_style::YUVA, 10);
        default:                                    return false;
        }
    default:                                        return false;
    }
}

//---------------------------------------------------------------------------
bool Transform_Format_IsAccepted(const coded_format& Expected, const coded_format& Format)
{
    if (Format.PixStyle != Expected.PixStyle)
        return false;
    if (Format.Bits != Expected.Bits && !(Format.PixStyle == pix_style::YUVA && !Expected.HasChroma && Expected.Bits == 8 && Format.Bits == 16)) // 8-bit gray scaled to 16 bits by FFmpeg (x257): transforms keep the low byte, which is the source sample
        return false;
    if (Format.PixStyle == pix_style::RGBA)
        return Format.HasAlpha == Expected.HasAlpha
            || (Format.HasAlpha && (Format.Bits <= 8 || Format.Bits >= 16)); // The added alpha is ignored; g and b are not inverted in the stream if 9-15 bits with alpha, the transforms without alpha expect them inverted
    return Format.HasAlpha == Expected.HasAlpha && Format.HasChroma == Expected.HasChroma // Transforms receive the lines of all the planes one after the other
        && (!Format.HasChroma || (Format.Chroma_Shift_h == Expected.Chroma_Shift_h && Format.Chroma_Shift_v == Expected.Chroma_Shift_v));
}

//---------------------------------------------------------------------------
string Transform_FormatName(const coded_format& Format)
{
    auto Name = to_string(Format.Bits) + "-bit ";
    if (Format.PixStyle == pix_style::RGBA)
        return Name + (Format.HasAlpha ? "RGBA" : "RGB");
    if (!Format.HasChroma)
        Name += "gray";
    else
    {
        static const char* const Names[3][3] = // Horizontal, vertical
        {
            { "4:4:4", "4:4:0", nullptr },
            { "4:2:2", "4:2:0", nullptr },
            { "4:1:1", nullptr, "4:1:0" },
        };
        auto Subsampling = Format.Chroma_Shift_h < 3 && Format.Chroma_Shift_v < 3 ? Names[Format.Chroma_Shift_h][Format.Chroma_Shift_v] : nullptr;
        Name += "YUV";
        if (Subsampling)
            Name += string(1, ' ') + Subsampling;
    }
    if (Format.HasAlpha)
        Name += " with alpha";
    return Name;
}

//***************************************************************************
// Direct (planar R, G, B, A lines to interleaved line, no JPEG2000-RCT)
//***************************************************************************

//---------------------------------------------------------------------------
// 16-bit containers, Components interleaved, samples of Bits bits shifted to the MSB if Shift
template<size_t Components, size_t Bits, size_t Shift, bool BE>
static void Direct_16(uint8_t* Dest, const uint8_t* const* Src, size_t w, size_t x_Begin)
{
    const uint16_t Mask = (uint16_t)((1 << Bits) - 1);
    auto D = (uint16_t*)Dest + x_Begin * Components;
    for (size_t x = x_Begin; x < w; x++)
        for (size_t c = 0; c < Components; c++)
        {
            auto Value = (uint16_t)((((const uint16_t*)Src[c])[x] & Mask) << Shift);
            *(D++) = BE ? htob(Value) : htol(Value);
        }
}

//---------------------------------------------------------------------------
// 8-bit containers, Components interleaved
template<size_t Components>
static void Direct_8(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    for (size_t x = 0; x < w; x++)
        for (size_t c = 0; c < Components; c++)
            *(Dest++) = Src[c][x];
}

//---------------------------------------------------------------------------
// 10-bit RGB in 32-bit containers, method A (2 padding bits at LSB)
template<bool BE>
static void Direct_10_FilledA(uint8_t* Dest, const uint8_t* const* Src, size_t w, size_t x_Begin)
{
    auto R = (const uint16_t*)Src[0];
    auto G = (const uint16_t*)Src[1];
    auto B = (const uint16_t*)Src[2];
    auto D = (uint32_t*)Dest;
    for (size_t x = x_Begin; x < w; x++)
    {
        auto Value = ((uint32_t)(R[x] & 0x3FF) << 22) | ((uint32_t)(G[x] & 0x3FF) << 12) | ((uint32_t)(B[x] & 0x3FF) << 2);
        D[x] = BE ? htob(Value) : htol(Value);
    }
}

//---------------------------------------------------------------------------
// 12-bit RGB, 2 pixels in 9 bytes, samples packed from the MSB
static void Direct_12_Packed_RGB(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    auto R = (const uint16_t*)Src[0];
    auto G = (const uint16_t*)Src[1];
    auto B = (const uint16_t*)Src[2];
    size_t x = 0;
    for (; x + 2 <= w; x += 2)
    {
        Pack_12_RGB(Dest, R[x], G[x], B[x], R[x + 1], G[x + 1], B[x + 1]);
        Dest += 9;
    }
    if (x < w)
        Dest[4] = Pack_12_RGB_First(Dest, R[x], G[x], B[x]); // The low half of the last byte is padding
}

//---------------------------------------------------------------------------
// 10-bit RGB, 4 pixels in 15 bytes, samples packed from the MSB
static void Direct_10_Packed_RGB(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    auto R = (const uint16_t*)Src[0];
    auto G = (const uint16_t*)Src[1];
    auto B = (const uint16_t*)Src[2];
    size_t x = 0;
    for (; x + 4 <= w; x += 4)
    {
        Pack_10_RGB(Dest, Bits_10_RGB(R[x], G[x], B[x], R[x + 1], G[x + 1], B[x + 1]), Bits_10_RGB(R[x + 2], G[x + 2], B[x + 2], R[x + 3], G[x + 3], B[x + 3]));
        Dest += 15;
    }
    uint32_t Bits = 0;
    size_t Bits_Count = 0;
    for (; x < w; x++)
    {
        Pack_Bits(Dest, Bits, Bits_Count, R[x], 10);
        Pack_Bits(Dest, Bits, Bits_Count, G[x], 10);
        Pack_Bits(Dest, Bits, Bits_Count, B[x], 10);
    }
    if (Bits_Count)
        *Dest = (uint8_t)(Bits << (8 - Bits_Count)); // The low bits of the last byte are padding
}

#ifdef TRANSFORM_SIMD
//---------------------------------------------------------------------------
// Count of pixels before a 32-byte aligned destination for non-temporal stores, w if not possible
static size_t Stream_Head(const uint8_t* Dest, size_t w, size_t PixelSize)
{
    auto Step = PixelSize & (0 - PixelSize); // Alignment of the pixels (lowest set bit of the pixel size)
    if ((uintptr_t)Dest & (Step - 1))
        return w;
    size_t x = 0;
    while (x < w && ((uintptr_t)(Dest + x * PixelSize) & 31))
        x++;
    return x;
}

//---------------------------------------------------------------------------
// RGB 16-bit containers, 16 pixels per iteration from x, returns the count of pixels done
template<size_t Bits, size_t Shift, bool BE, bool Stream>
TARGET_AVX2 static size_t Direct_16_RGB_AVX2_Run(uint8_t* Dest, const uint8_t* const* Src, size_t w, size_t x)
{
    INTERLEAVE_16_RGB_AVX2_INIT(BE);
    const auto Mask = _mm256_set1_epi16((short)((1 << Bits) - 1));

    for (; x + 16 <= w; x += 16)
    {
        __m256i S[3];
        for (size_t c = 0; c < 3; c++)
        {
            S[c] = _mm256_loadu_si256((const __m256i*)(((const uint16_t*)Src[c]) + x));
            if (Bits < 16)
                S[c] = _mm256_and_si256(S[c], Mask);
            if (Shift)
                S[c] = _mm256_slli_epi16(S[c], Shift);
        }
        Interleave_16_RGB_AVX2<Stream>(Dest + x * 6, S, M);
    }
    return x;
}

//---------------------------------------------------------------------------
// Stream: non-temporal stores (the destination is not read in the cache before being written), for frames bigger than the cache
template<size_t Bits, size_t Shift, bool BE, bool Stream>
TARGET_AVX2 static void Direct_16_RGB_AVX2(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    size_t x = 0;
    if (Stream && (x = Stream_Head(Dest, w, 6)) < w)
    {
        Direct_16<3, Bits, Shift, BE>(Dest, Src, x, 0);
        x = Direct_16_RGB_AVX2_Run<Bits, Shift, BE, true>(Dest, Src, w, x);
        _mm_sfence(); // Before the signaling of the end of the transform to other threads
    }
    else
        x = Direct_16_RGB_AVX2_Run<Bits, Shift, BE, false>(Dest, Src, w, 0);
    Direct_16<3, Bits, Shift, BE>(Dest, Src, w, x);
}

//---------------------------------------------------------------------------
template<bool BE, bool Stream>
TARGET_AVX2 static size_t Direct_10_FilledA_AVX2_Run(uint8_t* Dest, const uint8_t* const* Src, size_t w, size_t x)
{
    const auto Swap = _mm256_set_epi8(
        12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3,
        12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const auto Mask = _mm256_set1_epi32(0x3FF);
    for (; x + 8 <= w; x += 8)
    {
        auto R = _mm256_and_si256(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)(((const uint16_t*)Src[0]) + x))), Mask);
        auto G = _mm256_and_si256(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)(((const uint16_t*)Src[1]) + x))), Mask);
        auto B = _mm256_and_si256(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)(((const uint16_t*)Src[2]) + x))), Mask);
        auto O = _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi32(R, 22), _mm256_slli_epi32(G, 12)), _mm256_slli_epi32(B, 2));
        if (BE)
            O = _mm256_shuffle_epi8(O, Swap);
        if (Stream)
            _mm256_stream_si256((__m256i*)(Dest + x * 4), O);
        else
            _mm256_storeu_si256((__m256i*)(Dest + x * 4), O);
    }
    return x;
}

//---------------------------------------------------------------------------
template<bool BE, bool Stream>
TARGET_AVX2 static void Direct_10_FilledA_AVX2(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    size_t x = 0;
    if (Stream && (x = Stream_Head(Dest, w, 4)) < w)
    {
        Direct_10_FilledA<BE>(Dest, Src, x, 0);
        x = Direct_10_FilledA_AVX2_Run<BE, true>(Dest, Src, w, x);
        _mm_sfence(); // Before the signaling of the end of the transform to other threads
    }
    else
        x = Direct_10_FilledA_AVX2_Run<BE, false>(Dest, Src, w, 0);
    Direct_10_FilledA<BE>(Dest, Src, w, x);
}

#endif //TRANSFORM_SIMD

//---------------------------------------------------------------------------
template<size_t Components, size_t Bits, size_t Shift, bool BE>
static void Direct_16_Line(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    Direct_16<Components, Bits, Shift, BE>(Dest, Src, w, 0);
}
template<bool BE>
static void Direct_10_FilledA_Line(uint8_t* Dest, const uint8_t* const* Src, size_t w)
{
    Direct_10_FilledA<BE>(Dest, Src, w, 0);
}

//---------------------------------------------------------------------------
template<size_t Bits, size_t Shift, bool BE>
static transform_direct Direct_16_RGB(bool Stream)
{
    #ifdef TRANSFORM_SIMD
        if (Transform_SimdLevel())
            return Stream ? Direct_16_RGB_AVX2<Bits, Shift, BE, true> : Direct_16_RGB_AVX2<Bits, Shift, BE, false>;
    #else
        (void)Stream;
    #endif
    return Direct_16_Line<3, Bits, Shift, BE>;
}

//---------------------------------------------------------------------------
template<bool BE>
static transform_direct Direct_10_FilledA_RGB(bool Stream)
{
    #ifdef TRANSFORM_SIMD
        if (Transform_SimdLevel())
            return Stream ? Direct_10_FilledA_AVX2<BE, true> : Direct_10_FilledA_AVX2<BE, false>;
    #else
        (void)Stream;
    #endif
    return Direct_10_FilledA_Line<BE>;
}

//---------------------------------------------------------------------------
transform_direct Transform_Direct_Init(const raw_frame* RawFrame, size_t Bits, bool HasAlpha)
{
    // Non-temporal stores if the frame is bigger than the cache (the frame would be read again from memory anyway), so the destination is not read before being written
    auto Stream = RawFrame->Plane(0)->Buffer().Size() >= 32 * 1024 * 1024;
    #define DIRECT_CASE(_FLAVOR, _BITS, _ALPHA, _FUNCTION) case _FLAVOR: if (Bits != _BITS || HasAlpha != _ALPHA) return nullptr; return _FUNCTION;
    switch (RawFrame->Flavor)
    {
    case raw_frame::flavor::DPX:
        switch ((dpx::flavor)(uint8_t)RawFrame->Flavor_Private)
        {
        DIRECT_CASE(dpx::flavor::Raw_RGB_8,                8, false, Direct_8<3>);
        DIRECT_CASE(dpx::flavor::Raw_RGB_10_FilledA_LE,   10, false, Direct_10_FilledA_RGB<false>(Stream));
        DIRECT_CASE(dpx::flavor::Raw_RGB_10_FilledA_BE,   10, false, Direct_10_FilledA_RGB<true>(Stream));
        DIRECT_CASE(dpx::flavor::Raw_RGB_12_FilledA_LE,   12, false, (Direct_16_RGB<12, 4, false>(Stream)));
        DIRECT_CASE(dpx::flavor::Raw_RGB_12_FilledA_BE,   12, false, (Direct_16_RGB<12, 4, true>(Stream)));
        DIRECT_CASE(dpx::flavor::Raw_RGB_16_LE,           16, false, (Direct_16_RGB<16, 0, false>(Stream)));
        DIRECT_CASE(dpx::flavor::Raw_RGB_16_BE,           16, false, (Direct_16_RGB<16, 0, true>(Stream)));
        DIRECT_CASE(dpx::flavor::Raw_RGBA_8,               8, true , Direct_8<4>);
        DIRECT_CASE(dpx::flavor::Raw_RGBA_12_FilledA_LE,  12, true , (Direct_16_Line<4, 12, 4, false>));
        DIRECT_CASE(dpx::flavor::Raw_RGBA_12_FilledA_BE,  12, true , (Direct_16_Line<4, 12, 4, true>));
        DIRECT_CASE(dpx::flavor::Raw_RGBA_16_LE,          16, true , (Direct_16_Line<4, 16, 0, false>));
        DIRECT_CASE(dpx::flavor::Raw_RGBA_16_BE,          16, true , (Direct_16_Line<4, 16, 0, true>));
        default: return nullptr;
        }
    case raw_frame::flavor::TIFF:
        switch ((tiff::flavor)(uint8_t)RawFrame->Flavor_Private)
        {
        DIRECT_CASE(tiff::flavor::Raw_RGB_8_U,             8, false, Direct_8<3>);
        DIRECT_CASE(tiff::flavor::Raw_RGB_16_U_LE,        16, false, (Direct_16_RGB<16, 0, false>(Stream)));
        DIRECT_CASE(tiff::flavor::Raw_RGB_16_U_BE,        16, false, (Direct_16_RGB<16, 0, true>(Stream)));
        DIRECT_CASE(tiff::flavor::Raw_RGBA_8_U,            8, true , Direct_8<4>);
        DIRECT_CASE(tiff::flavor::Raw_RGBA_16_U_LE,       16, true , (Direct_16_Line<4, 16, 0, false>));
        DIRECT_CASE(tiff::flavor::Raw_RGB_12_U,           12, false, Direct_12_Packed_RGB);
        DIRECT_CASE(tiff::flavor::Raw_RGB_10_U,           10, false, Direct_10_Packed_RGB);
        default: return nullptr;
        }
    default: return nullptr;
    }
    #undef DIRECT_CASE
}
