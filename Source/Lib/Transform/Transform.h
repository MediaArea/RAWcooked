/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef TransformH
#define TransformH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Common/Common.h"
using namespace std;
class raw_frame;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
class transform_base
{
public:
    virtual ~transform_base() {}
    virtual void From(pixel_t* P1, pixel_t* P2 = nullptr, pixel_t* P3 = nullptr, pixel_t* P4 = nullptr) = 0;
};

//---------------------------------------------------------------------------
enum class pix_style
{
    RGBA,
    YUVA,
};

//---------------------------------------------------------------------------
// Coded format of a stream
struct coded_format
{
    pix_style                   PixStyle = pix_style::RGBA;
    size_t                      Bits = 0;
    bool                        HasAlpha = false;
    bool                        HasChroma = false; // YUVA only, else luma only
    size_t                      Chroma_Shift_h = 0; // YUVA with chroma only, log2 of the horizontal and vertical subsampling
    size_t                      Chroma_Shift_v = 0;
};
string Transform_FormatName(const coded_format& Format); // E.g. "16-bit RGB", "10-bit YUV 4:2:2"

//---------------------------------------------------------------------------
// Coded format which the transform of the flavor of the frame expects, returns false if there is no transform for this flavor
// IsAccepted: the transform gives the source content back from this coded format, else it would give another content (or write out of the frame)
bool Transform_Format(const raw_frame* RawFrame, coded_format& Format);
bool Transform_Format_IsAccepted(const coded_format& Expected, const coded_format& Format);

//---------------------------------------------------------------------------
transform_base* Transform_Init(raw_frame* RawFrame, pix_style PixStyle, size_t Bits, size_t x_offset, size_t y_offset, size_t w, size_t h);

//---------------------------------------------------------------------------
// Direct transform of a line of planar R, G, B, (A) samples (not JPEG2000-RCT coded, e.g. from FFmpeg) to a line of the frame, for some flavors only
// Src: R, G, B, (A) lines, 8-bit samples if Bits is 8 else native endian 16-bit samples
typedef void (*transform_direct)(uint8_t* Dest, const uint8_t* const* Src, size_t w);
transform_direct Transform_Direct_Init(const raw_frame* RawFrame, size_t Bits, bool HasAlpha); // nullptr if not supported

//---------------------------------------------------------------------------
#endif
