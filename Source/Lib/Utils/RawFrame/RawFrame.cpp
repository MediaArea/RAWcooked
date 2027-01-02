/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <algorithm>
#include "Lib/Utils/RawFrame/RawFrame.h"
#include "Lib/Uncompressed/DPX/DPX.h"
#include "Lib/Uncompressed/TIFF/TIFF.h"
#include "Lib/Uncompressed/EXR/EXR.h"
#include "Lib/Uncompressed/AVI/AVI.h"
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
void raw_frame::Create(size_t width, size_t height, size_t info)
{
    if (!Planes_.empty())
    {
        // Reuse if same frame size and same line slices (slots indexed by slice) or 1 line slice (frames may be reused by decoders using different slice counts), other configuration items do not change during a stream
        const auto Plane0 = Planes_[0];
        auto line_slice_count = ((info >> 24) & 0xFF) + 1;
        auto Plane0_Height = Flavor == flavor::TIFF ? height * tiff::PlaneCount((tiff::flavor)Flavor_Private) : height; // TIFF planes are after each other in plane 0
        if (Plane0 && Plane0->Width() == width && Plane0->Height() == Plane0_Height && (!Plane0->Line_SliceCount() || Plane0->Line_SliceCount() == line_slice_count || line_slice_count == 1))
            return;
    }

    for (const auto& Plane : Planes_)
        delete Plane;
    Planes_.clear();

    auto colorspace_type = (info >> 16) & 0xFF;
    switch (Flavor)
    {
        case flavor::FFmpeg:
        {
            auto bits_per_raw_sample    = ((info >>  0) & 0x3F) + 1;
            auto chroma_planes          =  (info >>  6) & 0x01;
            auto alpha_plane            =  (info >>  7) & 0x01;
            auto h_chroma_subsample     =  (info >>  8) & 0x0F;
            auto v_chroma_subsample     =  (info >> 12) & 0x0F;
            FFmpeg_Create(colorspace_type, width, height, bits_per_raw_sample, chroma_planes, alpha_plane, h_chroma_subsample, v_chroma_subsample);
            break;
        }
        case flavor::DPX:
        {
            auto line_slice_count       = ((info >> 24) & 0xFF) + 1;
            DPX_Create(colorspace_type, width, height, line_slice_count);
            break;
        }
        case flavor::TIFF:
        {
            auto line_slice_count       = ((info >> 24) & 0xFF) + 1;
            TIFF_Create(colorspace_type, width, height, line_slice_count);
            break;
        }
        case flavor::EXR:
        {
            EXR_Create(colorspace_type, width, height); 
            break;
        }
        case flavor::AVI:
        {
            auto line_slice_count       = ((info >> 24) & 0xFF) + 1;
            AVI_Create(colorspace_type, width, height, line_slice_count);
            break;
        }
        case flavor::None:;
    }
}

//---------------------------------------------------------------------------
void raw_frame::FFmpeg_Create(size_t colorspace_type, size_t width, size_t height, size_t bits_per_raw_sample, bool chroma_planes, bool alpha_plane, size_t h_chroma_subsample, size_t v_chroma_subsample)
{
    switch (colorspace_type)
    {
        case 0: // YCbCr --> YA Packed if no chroma, alpha and <=8, else YUV Planar
                Planes_.push_back(new plane(width, height, (bits_per_raw_sample + 7) / 8 * ((bits_per_raw_sample <= 8 && !chroma_planes && alpha_plane) ? 2 : 1))); // Luma
                if (chroma_planes)
                {
                    size_t h_divisor = h_chroma_subsample;
                    size_t v_divisor = v_chroma_subsample;
                    for (size_t i = 0; i < 2; i++)
                        Planes_.push_back(new plane((width + h_divisor - 1) / h_divisor, (height + v_divisor - 1) / v_divisor, bits_per_raw_sample / 8 + ((bits_per_raw_sample % 8) ? 1 : 0))); //Chroma
                }
                if (alpha_plane && !(bits_per_raw_sample <= 8 && !chroma_planes))
                    Planes_.push_back(new plane(width, height, (bits_per_raw_sample + 7) / 8)); //Alpha
                break;
        case 1: // JPEG2000-RCT --> RGB Packed if <=8, else RGB planar
                if (bits_per_raw_sample <= 8)
                    Planes_.push_back(new plane(width, height, (bits_per_raw_sample + 7) / 8 * 4)); // 4 values are always stored, even if alpha does not exists 
                else
                    for (size_t i = 0; i < (alpha_plane ? 4 : 3); i++)
                        Planes_.push_back(new plane(width, height, (bits_per_raw_sample + 7) / 8)); // R, G, B, optionnaly A
                break;
        default: ; 
    }
}

//---------------------------------------------------------------------------
void raw_frame::DPX_Create(size_t colorspace_type, size_t width, size_t height, size_t line_slice_count)
{
    switch (colorspace_type)
    {
        case 0: // YUV
        case 1: // JPEG2000-RCT --> RGB
        {
            if (dpx::PixelsPerBlock((dpx::flavor)Flavor_Private) == 1)
                line_slice_count = 0;
            size_t WidthPadding;
            if (dpx::IsAltern(Flavor_Private))
            {
                size_t width_Remaining = width % 3;
                if (width_Remaining)
                    WidthPadding = width_Remaining * 10 - 32;
                else
                    WidthPadding = 0;
            }
            else
                WidthPadding = dpx::LinePadding(Flavor_Private, width) * 8;
            const auto DPX_Flavor = (dpx::flavor)(uint8_t)Flavor_Private;
            const size_t Alignment = (DPX_Flavor == dpx::flavor::Raw_RGB_12_FilledA_LE || DPX_Flavor == dpx::flavor::Raw_RGB_12_FilledA_BE) ? 16 : 32; // Lines are not padded, the content may end on a 16-bit boundary
            Planes_.push_back(new plane(width, height, dpx::BytesPerBlock((dpx::flavor)Flavor_Private) * 8, dpx::PixelsPerBlock((dpx::flavor)Flavor_Private), 0, WidthPadding, Alignment, line_slice_count));
        }
        default:;
    }
}

//---------------------------------------------------------------------------
void raw_frame::TIFF_Create(size_t colorspace_type, size_t width, size_t height, size_t line_slice_count)
{
    switch (colorspace_type)
    {
        case 0: // YUV
        case 1: // JPEG2000-RCT --> RGB
                if (tiff::PixelsPerBlock((tiff::flavor)Flavor_Private) == 1)
                    line_slice_count = 0;
                Planes_.push_back(new plane(width, height * tiff::PlaneCount((tiff::flavor)Flavor_Private), tiff::BytesPerBlock((tiff::flavor)Flavor_Private) * 8, tiff::PixelsPerBlock((tiff::flavor)Flavor_Private), 0, 0, 8, line_slice_count)); // Lines begin on a byte boundary, 1-byte slots, lines of the planes after each other if planar
        default: ;
    }
}

//---------------------------------------------------------------------------
void raw_frame::EXR_Create(size_t colorspace_type, size_t width, size_t height)
{
    switch (colorspace_type)
    {
        case 0: // YUV
        case 1: // JPEG2000-RCT --> RGB
                Planes_.push_back(new plane(width, height, exr::BytesPerBlock((exr::flavor)Flavor_Private) * 8, exr::PixelsPerBlock((exr::flavor)Flavor_Private), 0, 8 * 8));
        default: ;
    }
}

//---------------------------------------------------------------------------
void raw_frame::AVI_Create(size_t colorspace_type, size_t width, size_t height, size_t line_slice_count)
{
    switch (colorspace_type)
    {
    case 0: // YUV
    case 1: // JPEG2000-RCT --> RGB
        Planes_.push_back(new plane(width, height, avi::BytesPerBlock((avi::flavor)Flavor_Private) * 8, avi::PixelsPerBlock((avi::flavor)Flavor_Private), 0, 0, 64, line_slice_count)); // 64-bit alignment for slots of 2 32-bit words, lines are 128-bit blocks
    default:;
    }
}

//---------------------------------------------------------------------------
size_t raw_frame::FrameSize() const
{
    auto FrameSize = Buffer_.Size();

    for (const auto& Plane : Planes_)
        FrameSize += Plane->Buffer().Size();

    return FrameSize;
}

//---------------------------------------------------------------------------
size_t raw_frame::TotalSize() const
{
    return Pre_.Size() + max(In_.Size(), FrameSize()) + Post_.Size();
}

//---------------------------------------------------------------------------
bool raw_frame::Process()
{
    MergeIn();
    In_.Clear();
    ProcessedSize += FrameSize();

    if (FrameProcess)
        FrameProcess->FrameCall(this);

    Pre_.Clear();
    Post_.Clear();

    return false;
}

//---------------------------------------------------------------------------
void raw_frame::MergeIn()
{
    auto Buffer_Size = Buffer_.Size();
    if (Buffer_Size && Buffer_Size == In_.Size())
    {
        auto Buffer_Data = Buffer_.DataForModification();
        auto In_Data = In_.Data();
        for (size_t i = 0; i < Buffer_Size; i++)
            Buffer_Data[i] ^= In_Data[i];
    }

    if (Planes_.size() == 1 && Planes_[0])
    {
        const auto LinePadding = Flavor == flavor::DPX ? dpx::LinePadding(Flavor_Private, Planes_[0]->Width()) : 0;
        if (LinePadding)
        {
            // Not written by the transforms, and the only bytes to use: in files made by previous versions, the other bytes may be a part of the image
            const auto LineSize = Planes_[0]->BitsPerLine() / 8;
            const auto HasIn = In_.Size() == Planes_[0]->Buffer().Size();
            for (size_t i = LineSize - LinePadding; i < Planes_[0]->Buffer().Size(); i += LineSize)
            {
                if (HasIn)
                    memcpy(Planes_[0]->Buffer().Data() + i, In_.Data() + i, LinePadding);
                else
                    memset(Planes_[0]->Buffer().Data() + i, 0x00, LinePadding);
            }
            return;
        }

        auto Buffer_Size = Planes_[0]->Buffer().Size();
        if (Buffer_Size && Buffer_Size == In_.Size())
        {
            auto Buffer_Data = Planes_[0]->Buffer().Data();
            auto In_Data = In_.Data();
            for (size_t i = 0; i < Buffer_Size; i++)
                Buffer_Data[i] ^= In_Data[i];
        }
    }
}
