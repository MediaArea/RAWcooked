/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Uncompressed/DPX/DPX.h"
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include "Lib/ThirdParty/endianness.h"
#include "Lib/Utils/CRC32/CRC32C.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <ios>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Errors

namespace dpx_issue {

namespace undecodable
{

static const char* MessageText[] =
{
    "file smaller than expected",
    "file header",
    "version number of header format",
    "offset to data",
    "expected data size is bigger than real file size",
    "file can not be written (edit)",
    "field after the header of the file (edit)",
    "value too long or not a number for the file (edit)",
    "value violating a rule for the file (edit)",
    "file not written again for the user defined data, refused (edit)",
    "temporary file (.rawcooked.tmp) can not be created (edit)",
    "image data not the same after the rewrite of the file, CRC-32C mismatch, original file kept (edit)",
    "file not written again, not a regular file or a symbolic link to it (edit)",
    "symbolic link not resolved (dangling link or loop), file not edited (edit)",
    "file not restored after a failed rewrite in place, it is half written; its content before the rewrite is in the .rawcooked.orig file next to it or to the target of the link: copy this content over the file, then delete the .rawcooked.orig file (edit)",
    "temporary file (.rawcooked.tmp) already there (e.g. from an edit which was interrupted before the file was changed), it is kept and the file is not edited: delete it, then edit again (edit)",
    "file whose rewrite in place was interrupted or not undone (edit): it is half written, not decoded and not edited; its content before the rewrite is in the .rawcooked.orig file next to one of the names of the file (or next to the target of a link): copy this content over the file, then delete the .rawcooked.orig file",
    "file changed by another program since its analysis, not edited (edit)",
    "file having several names already edited with another value through another name, not edited again (edit)",
    "backup file of the replace (.rawcooked.bak) already there, it is kept and the file is not edited (edit)",
    "file not replaced and now named with the .rawcooked.bak suffix, its name must be given back; the edited copy is the .rawcooked.tmp file (edit)",
    "backup of a previous rewrite in place (.rawcooked.orig) still there next to the file or to the target of the link, it is kept and the file is not edited; the file itself is complete: delete this backup, then edit again (edit)",
    "file having several names whose rewrite in place failed through another name in this run, the file is as before and it is not written again (edit)",
    "bytes between the user defined header and the image data, not declared in the header and not padding (all 0x00 or all 0xFF), would be overwritten or removed, file not edited (edit)",
    "new Creator or Input device name changing how the image data is decoded (10-bit packing chosen from this text by RAWcooked or FFmpeg), file not edited (edit)",
};

enum code : uint8_t
{
    BufferOverflow,
    Header,
    VersionNumber,
    OffsetToData,
    DataSize,
    Write,
    EditNotInHeader,
    EditValue,
    EditRule,
    EditRewrite,
    EditTemp,
    EditChecksum,
    EditLink,
    EditLinkTarget,
    EditBackup,
    EditTempThere,
    EditInterrupted,
    EditChanged,
    EditLinkValue,
    EditBak,
    EditInBak,
    EditOrigThere,
    EditLinkFailed,
    EditUndeclared,
    EditDecoding,
    Max
};

} // unparsable

namespace unsupported
{

static const char* MessageText[] =
{
    // Unsupported
    "offset to image data in bytes",
    "encryption key",
    "image orientation",
    "number of image elements",
    "data sign",
    "encoding",
    "end-of-line padding",
    "\"Frame rate of original (frames/s)\" not same as \"Temporal sampling rate or frame rate (Hz)\"",
    "\"Frame rate of original (frames/s)\" or \"Temporal sampling rate or frame rate (Hz)\" not present",
    "flavor (Descriptor / BitDepth / Packing / Endianness combination)",
    "line not ending on a block boundary",
    "internal error",
    "(non conforming) alternate end of line non padding",
    "offset to data of the image element not same as offset to image data (accepted with --check)",
};

enum code : uint8_t
{
    OffsetToImageData,
    Encryption,
    Orientation,
    NumberOfElements,
    DataSign,
    Encoding,
    EolPadding,
    FrameRate_Incoherent,
    FrameRate_Unavailable,
    Flavor,
    PixelBoundaries,
    InternalError,
    Altern,
    OffsetToData_Incoherent,
    Max
};

namespace undecodable { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // unsupported

namespace invalid
{

static const char* MessageText[] =
{
    "offset to image data in bytes",
    "total image file size",
    "version number of header format",
    "ditto key",
    "ditto key is set to \"same as the previous frame\" but header data differs",
    "number of image elements",
    "packing field value",
    "offset to data of the image element, not set",
};

enum code : uint8_t
{
    OffsetToImageData,
    TotalImageFileSize,
    VersionNumber,
    DittoKey,
    DittoKey_NotSame,
    NumberOfElements,
    Packing,
    OffsetToData,
    Max
};

namespace undecodable { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // invalid

const char** ErrorTexts[] =
{
    undecodable::MessageText,
    unsupported::MessageText,
    nullptr,
    invalid::MessageText,
};

static_assert(error::type_Max == sizeof(ErrorTexts) / sizeof(const char**), IncoherencyMessage);

} // dpx_issue

using namespace dpx_issue;

//---------------------------------------------------------------------------
// Enums
enum class packing : uint8_t
{
    Packed,
    FilledA,
    FilledB,
    Pack3,
};
enum flags : uint8_t
{
    None = 0,
    IncompleteBlock = 1 << 0, // Line with an incomplete last block
    VFlip = 1 << 1,
    Altern = 1 << 2,
};

//---------------------------------------------------------------------------
// Tested cases
struct dpx_tested
{
    colorspace                  ColorSpace;
    bitdepth                    BitDepth;
    endianness                  Endianness;
    packing                     Packing;

    bool operator == (const dpx_tested &Value) const
    {
        return ColorSpace == Value.ColorSpace
            && BitDepth == Value.BitDepth
            && Endianness == Value.Endianness
            && Packing == Value.Packing
            ;
    }
};
struct dpx_info
{
    uint8_t                     PixelsPerBlock;
    uint8_t                     BytesPerBlock;
    uint8_t                     Flags;
};
struct dpx_tested_info
{
    dpx_tested                  Test;
    dpx_info                    Info;
};
struct dpx_also
{
    dpx_tested                  Test;
    dpx::flavor                 Flavor;
};

struct dpx_tested_info DPX_Tested[] =
{
    { { colorspace::RGB     ,  8, endianness::LE, packing::Packed }, { 1,  3, None } },                                         // 1x3x 8-bit in 1x24-bit
    { { colorspace::RGB     , 10, endianness::LE, packing::FilledA}, { 1,  4, None } },                                         // 1x3x10-bit in 1x32-bit including 1x2-bit padding
    { { colorspace::RGB     , 10, endianness::BE, packing::FilledA}, { 1,  4, None } },                                         // 1x3x10-bit in 1x32-bit including 1x2-bit padding
    { { colorspace::RGB     , 12, endianness::LE, packing::FilledA}, { 1,  6, None } },                                         // 1x3x12-bit in 3x16-bit including 3x4-bit padding
    { { colorspace::RGB     , 12, endianness::BE, packing::Packed }, { 8, 36, IncompleteBlock | VFlip } },                      // 8x3x12-bit in 9x32-bit
    { { colorspace::RGB     , 12, endianness::BE, packing::FilledA}, { 1,  6, None } },                                         // 1x3x12-bit in 3x16-bit including 3x4-bit padding
    { { colorspace::RGB     , 16, endianness::LE, packing::Packed }, { 1,  6, None } },                                         // 1x3x16-bit in 3x16-bit
    { { colorspace::RGB     , 16, endianness::BE, packing::Packed }, { 1,  6, None } },                                         // 1x3x16-bit in 3x16-bit
    { { colorspace::RGBA    ,  8, endianness::LE, packing::Packed }, { 1,  4, None } },                                         // 1x4x 8-bit in 1x32-bit
    { { colorspace::RGBA    , 10, endianness::LE, packing::FilledA}, { 3, 16, None } },                                         // 3x4x10-bit in 3x40-bit including 4x2-bit padding
    { { colorspace::RGBA    , 10, endianness::BE, packing::FilledA}, { 3, 16, None } },                                         // 3x4x10-bit in 3x40-bit including 4x2-bit padding
    { { colorspace::RGBA    , 12, endianness::LE, packing::FilledA}, { 1,  8, None } },                                         // 1x4x12-bit in 4x16-bit including 4x4-bit padding
    { { colorspace::RGBA    , 12, endianness::BE, packing::Packed }, { 2, 12, None } },                                         // 2x4x12-bit in 2x48-bit including 2x4-bit padding
    { { colorspace::RGBA    , 12, endianness::BE, packing::FilledA}, { 1,  8, None } },                                         // 1x4x12-bit in 4x16-bit including 4x4-bit padding
    { { colorspace::RGBA    , 16, endianness::LE, packing::Packed }, { 1,  8, None } },                                         // 1x4x16-bit in 4x16-bit
    { { colorspace::RGBA    , 16, endianness::BE, packing::Packed }, { 1,  8, None } },                                         // 1x4x16-bit in 4x16-bit
    { { colorspace::Y       ,  8, endianness::LE, packing::Packed }, { 1,  1, None } },                                         // 1x1x 8-bit in 1x 8-bit
    { { colorspace::Y       , 10, endianness::BE, packing::FilledA}, { 3,  4, IncompleteBlock | Altern } },                     // 1x3x10-bit in 1x32-bit including 1x2-bit padding
    { { colorspace::Y       , 10, endianness::BE, packing::FilledB}, { 3,  4, IncompleteBlock | Altern } },                     // 1x3x10-bit in 1x32-bit including 1x2-bit padding
    { { colorspace::Y       , 12, endianness::BE, packing::Packed }, { 8, 12, IncompleteBlock | VFlip } },                      // 8x1x12-bit in 3x32-bit
    { { colorspace::Y       , 16, endianness::LE, packing::Packed }, { 1,  2, None } },                                         // 1x1x16-bit in 1x16-bit
    { { colorspace::Y       , 16, endianness::BE, packing::Packed }, { 1,  2, None } },                                         // 1x1x16-bit in 1x16-bit
};
static_assert(dpx::flavor_Max == sizeof(DPX_Tested) / sizeof(dpx_tested_info), IncoherencyMessage);

struct dpx_also DPX_Also[] =
{
    { { colorspace::RGB      ,  8, endianness::LE, packing::FilledA }, dpx::flavor::Raw_RGB_8                 },
    { { colorspace::RGB      ,  8, endianness::BE, packing::Packed  }, dpx::flavor::Raw_RGB_8                 },
    { { colorspace::RGB      ,  8, endianness::BE, packing::FilledA }, dpx::flavor::Raw_RGB_8                 },
    { { colorspace::RGB      , 16, endianness::LE, packing::FilledA }, dpx::flavor::Raw_RGB_16_LE             },
    { { colorspace::RGB      , 16, endianness::BE, packing::FilledA }, dpx::flavor::Raw_RGB_16_BE             },
    { { colorspace::RGBA     ,  8, endianness::LE, packing::FilledA }, dpx::flavor::Raw_RGBA_8                },
    { { colorspace::RGBA     ,  8, endianness::BE, packing::Packed  }, dpx::flavor::Raw_RGBA_8                },
    { { colorspace::RGBA     ,  8, endianness::BE, packing::FilledA }, dpx::flavor::Raw_RGBA_8                },
    { { colorspace::RGBA     , 16, endianness::LE, packing::FilledA }, dpx::flavor::Raw_RGBA_16_LE            },
    { { colorspace::RGBA     , 16, endianness::BE, packing::FilledA }, dpx::flavor::Raw_RGBA_16_BE            },
    { { colorspace::Y        ,  8, endianness::LE, packing::Packed  }, dpx::flavor::Raw_Y_8                   },
    { { colorspace::Y        ,  8, endianness::LE, packing::FilledA }, dpx::flavor::Raw_Y_8                   },
    { { colorspace::Y        ,  8, endianness::BE, packing::Packed  }, dpx::flavor::Raw_Y_8                   },
    { { colorspace::Y        ,  8, endianness::BE, packing::FilledA }, dpx::flavor::Raw_Y_8                   },
    { { colorspace::Y        , 16, endianness::LE, packing::FilledA }, dpx::flavor::Raw_Y_16_LE               },
    { { colorspace::Y        , 16, endianness::BE, packing::FilledA }, dpx::flavor::Raw_Y_16_BE               },
    { { colorspace::Y        , 16, endianness::LE, packing::Pack3   }, dpx::flavor::Raw_Y_16_LE               },
    { { colorspace::Y        , 16, endianness::BE, packing::Pack3   }, dpx::flavor::Raw_Y_16_BE               },
};

//***************************************************************************
// DPX
//***************************************************************************

//---------------------------------------------------------------------------
dpx::dpx(errors* Errors_Source) :
    input_base_uncompressed_video(Errors_Source, Parser_DPX, true)
{
}

//---------------------------------------------------------------------------
dpx::~dpx()
{
    delete[] HeaderCopy;
}

//---------------------------------------------------------------------------
void dpx::CopyCommonParser(const input_base_uncompressed& Parser)
{
    const dpx& DPX = (const dpx&)Parser;

    // Comparison
    if (DPX.HeaderCopy) {
        HeaderCopy_Info = DPX.HeaderCopy_Info;
        size_t HeaderCopy_Size = (HeaderCopy_Info & 0xFFF) + 1;
        HeaderCopy = new uint8_t[HeaderCopy_Size];
        memcpy(HeaderCopy, DPX.HeaderCopy, HeaderCopy_Size);
    }

    // Edits
    Edits = DPX.Edits;
    Edits_Variable = DPX.Edits_Variable;
    Edits_IsBigEndian = DPX.Edits_IsBigEndian;
    Edits_UserDefined = DPX.Edits_UserDefined;

    // Temp
    In = DPX.In;
    In_FirstNonZero = DPX.In_FirstNonZero;
}

enum edit_type : uint8_t
{
    Edit_S,
    Edit_U,
    Edit_F,
    Edit_T, // Time code, HH:MM:SS:FF as 4 bytes in BCD in a 32-bit unsigned integer
    Edit_D, // User defined data, text or binary data up to the end of the user defined header (the size in the list is 0)
};

struct edit_list {
    unsigned    Offset;
    unsigned    Size;
    edit_type   Type;
    const char* Name;
    const char* Description;
};
// Fields of an image element, without prefix for the first one (the names it had when it was the only one in the list are keys of edits)
#define IMAGE_ELEMENT(_OFFSET, _PREFIX) \
    { _OFFSET +  0,    4, Edit_U,   _PREFIX "Data sign", "0 = unsigned; 1 = signed" }, \
    { _OFFSET +  4,    4, Edit_U,   _PREFIX "Reference low data code value", nullptr }, \
    { _OFFSET +  8,    4, Edit_F,   _PREFIX "Reference low quantity represented", nullptr }, \
    { _OFFSET + 12,    4, Edit_U,   _PREFIX "Reference high data code value", nullptr }, \
    { _OFFSET + 16,    4, Edit_F,   _PREFIX "Reference high quantity represented", nullptr }, \
    { _OFFSET + 20,    1, Edit_U,   _PREFIX "Descriptor", nullptr }, \
    { _OFFSET + 21,    1, Edit_U,   _PREFIX "Transfer characteristic", nullptr }, \
    { _OFFSET + 22,    1, Edit_U,   _PREFIX "Colorimetric specification", nullptr }, \
    { _OFFSET + 23,    1, Edit_U,   _PREFIX "Bit depth", nullptr }, \
    { _OFFSET + 24,    2, Edit_U,   _PREFIX "Packing", nullptr }, \
    { _OFFSET + 26,    2, Edit_U,   _PREFIX "Encoding", nullptr }, \
    { _OFFSET + 28,    4, Edit_U,   _PREFIX "Offset to data", nullptr }, \
    { _OFFSET + 32,    4, Edit_U,   _PREFIX "End-of-line padding", nullptr }, \
    { _OFFSET + 36,    4, Edit_U,   _PREFIX "End-of-image padding", nullptr }, \
    { _OFFSET + 40,   32, Edit_S,   _PREFIX "Description of image element", nullptr },
static const unsigned ImageElement_Offset = 780; // Of the first image element
static const unsigned ImageElement_Size = 72;
static const unsigned ImageElement_Max = 8;
static const unsigned Generic_Size = 1664; // Generic header, before the industry specific header
static const unsigned UserDefined_Offset = 2048; // After the generic and industry specific headers
static const unsigned UserDefined_Id_Size = 32; // User identification, before the user defined data
static const unsigned UserDefined_Data_MaxSize = 0x100000; // Maximum of the standard, bigger user defined data is not read

static edit_list EditList[] = {
    // 5.1 File Information Header
    {    0,    4, Edit_S,   "Magic number", "SDPX = big endian; XPDS = little endian" },
    {    4,    4, Edit_U,   "Offset to image data", "bytes" },
    {    8,    8, Edit_S,   "Version number", nullptr },
    {   16,    4, Edit_U,   "Total image file size", nullptr },
    {   20,    4, Edit_U,   "Ditto key", "0 = same as previous frame; 1 = new"},
    {   24,    4, Edit_U,   "Generic section header length", nullptr },
    {   28,    4, Edit_U,   "Industry specific header length", nullptr },
    {   32,    4, Edit_U,   "User-defined header length", nullptr },
    {   36,  100, Edit_S,   "Image filename", nullptr },
    {  136,   24, Edit_S,   "Creation date/time", "yyyy:mm:dd:hh:mm:ssLTZ" },
    {  160,  100, Edit_S,   "Creator", nullptr },
    {  260,  200, Edit_S,   "Project name", nullptr },
    {  460,  200, Edit_S,   "Copyright", nullptr },
    {  660,    4, Edit_U,   "Encryption key", "0xFFFFFFFF means unencrypted"},
    //{  664,  104,    TBD,   "File Information Header Reserved", nullptr },

    // Image Information Header
    {  768,    2, Edit_U,   "Image orientation", nullptr },
    {  770,    2, Edit_U,   "Number of image elements", nullptr },
    {  772,    4, Edit_U,   "Pixels per line", nullptr },
    {  776,    4, Edit_U,   "Lines per image element", nullptr },

    // Image elements 1-8
    IMAGE_ELEMENT( 780, "")
    IMAGE_ELEMENT( 852, "Image element 2 - ")
    IMAGE_ELEMENT( 924, "Image element 3 - ")
    IMAGE_ELEMENT( 996, "Image element 4 - ")
    IMAGE_ELEMENT(1068, "Image element 5 - ")
    IMAGE_ELEMENT(1140, "Image element 6 - ")
    IMAGE_ELEMENT(1212, "Image element 7 - ")
    IMAGE_ELEMENT(1284, "Image element 8 - ")
    // { 1356,   52,    TBD,   "Reserved for future use", nullptr },

    // Image Source Information Header
    { 1408,    4, Edit_U,   "X offset", nullptr },
    { 1412,    4, Edit_U,   "Y offset", nullptr },
    { 1416,    4, Edit_F,   "X center", nullptr },
    { 1420,    4, Edit_F,   "Y center", nullptr },
    { 1424,    4, Edit_U,   "X original size", nullptr },
    { 1428,    4, Edit_U,   "Y original size", nullptr },
    { 1432,  100, Edit_S,   "Source image filename", nullptr },
    { 1532,   24, Edit_S,   "Source image date/time", "yyyy:mm:dd:hh:mm:ssLTZ" },
    { 1556,   32, Edit_S,   "Input device name", nullptr },
    { 1588,   32, Edit_S,   "Input device serial number", nullptr },
    { 1620,    2, Edit_U,   "Border validity XL", nullptr },
    { 1622,    2, Edit_U,   "Border validity XR", nullptr },
    { 1624,    2, Edit_U,   "Border validity YT", nullptr },
    { 1626,    2, Edit_U,   "Border validity YB", nullptr },
    { 1628,    4, Edit_U,   "Pixel aspect ratio horizontal", nullptr },
    { 1632,    4, Edit_U,   "Pixel aspect ratio vertical", nullptr },
    { 1636,    4, Edit_F,   "X scanned size", nullptr },
    { 1640,    4, Edit_F,   "Y scanned size", nullptr },
    // { 1644,   20,    TBD,   "Image Source Information Header Reserved", nullptr },

    // Motion-Picture Film Information Header
    { 1664,    2, Edit_S,   "Film manufacturing ID code", "2 digits from film edge code"},
    { 1666,    2, Edit_S,   "Film type", "2 digits from film edge code" },
    { 1668,    2, Edit_S,   "Offset in perfs", "2 digits from film edge code" },
    { 1670,    6, Edit_S,   "Prefix", "6 digits from film edge code" },
    { 1676,    4, Edit_S,   "Count", "4 digits from film edge code" },
    { 1680,   32, Edit_S,   "Format", "e.g. Academy"},
    { 1712,    4, Edit_U,   "Frame position in sequence", nullptr },
    { 1716,    4, Edit_U,   "Sequence length", "frames"},
    { 1720,    4, Edit_U,   "Held count", "1 = default"},
    { 1724,    4, Edit_F,   "Frame rate of original", nullptr },
    { 1728,    4, Edit_F,   "Shutter angle of camera in degrees", nullptr },
    { 1732,   32, Edit_S,   "Frame identification", nullptr },
    { 1764,  100, Edit_S,   "Slate information", nullptr },
    // { 1864,   56,    TBD,   "Motion-Picture Film Information Header Reserved", nullptr },

    // 6.2 Television Information Header
    { 1920,    4, Edit_T,   "SMPTE time code", "HH:MM:SS:FF" },
    { 1924,    4, Edit_U,   "SMPTE user bits", nullptr },
    { 1928,    1, Edit_U,   "Interlace", "0 = noninterlaced; 1 = 2:1 interlace"},
    { 1929,    1, Edit_U,   "Field number", nullptr },
    { 1930,    1, Edit_U,   "Video signal standard", nullptr },
    // { 1931,    1, Edit_U,   "Zero", nullptr },
    { 1932,    4, Edit_F,   "Horizontal sampling rate", "Hz"},
    { 1936,    4, Edit_F,   "Vertical sampling rate", "Hz" },
    { 1940,    4, Edit_F,   "Temporal sampling rate or frame rate", "Hz" },
    { 1944,    4, Edit_F,   "Time offset from sync to first pixel", "microseconds" },
    { 1948,    4, Edit_F,   "Gamma", nullptr },
    { 1952,    4, Edit_F,   "Black level code value", nullptr },
    { 1956,    4, Edit_F,   "Black gain", nullptr },
    { 1960,    4, Edit_F,   "Breakpoint", nullptr },
    { 1964,    4, Edit_F,   "Reference white level code value", nullptr },
    { 1968,    4, Edit_F,   "Integration time", "s" },
    // { 1972,   76,    TBD,   "Reserved for future use", nullptr },

    // 7 User defined data
    { 2048,   32, Edit_S,   "User identification", nullptr },
    { 2080,    0, Edit_D,   "User defined data", "text, with \\n \\r \\t \\\\ for line feed, carriage return, tab, backslash; the file is rewritten if it has no room for the value" },
};

//---------------------------------------------------------------------------
// Field which is read and not edited
static bool EditList_IsReadOnly(unsigned Offset)
{
    return Offset < 8; // Magic number, Offset to image data
}

//---------------------------------------------------------------------------
// Text which is read back as it is: no byte reserved for a field which is not set, no control character but the ones of lines
static bool UserDefined_IsText(const string& Text)
{
    for (const auto Char : Text)
    {
        const auto Byte = (uint8_t)Char;
        if ((Byte < 0x20 && Byte != '\r' && Byte != '\n' && Byte != '\t') || Byte == 0x7F || Byte == 0xFF)
            return false;
    }
    return true;
}

//---------------------------------------------------------------------------
// Image element having the field (first one is 1), 0 if the field is not in an image element
static unsigned EditList_ImageElement(unsigned Offset)
{
    if (Offset < ImageElement_Offset || Offset >= ImageElement_Offset + ImageElement_Size * ImageElement_Max)
        return 0;
    return 1 + (Offset - ImageElement_Offset) / ImageElement_Size;
}

//---------------------------------------------------------------------------
// Count of image elements whose fields are used, from the value of the number of image elements (at least the first one, not more than the header can have)
static unsigned ImageElement_Count(uint64_t NumberOfElements)
{
    if (!NumberOfElements || NumberOfElements == 0xFFFF) // Not set
        return 1;
    return NumberOfElements > ImageElement_Max ? ImageElement_Max : (unsigned)NumberOfElements;
}

//---------------------------------------------------------------------------
// Unsigned integer of an edit, false if the text is not only a decimal number which fits in Size bytes
// (stoull accepts a text after the number and negates a number with a minus sign)
static bool Edit_Unsigned(const string& Text, unsigned Size, uint64_t& Value)
{
    Value = 0;
    try {
        size_t End;
        Value = stoull(Text, &End);
        if (End != Text.size() || Text.find('-') != string::npos)
            return false;
    } catch (const exception&) {
        return false;
    }
    return Size >= 8 || !(Value >> (8 * Size));
}

//---------------------------------------------------------------------------
// Float of an edit (float if Size is 4, else double), false if the text is not only a number which fits in this float
// (stof and stod accept a text after the number)
static bool Edit_Float(const string& Text, unsigned Size, double& Value)
{
    Value = 0;
    try {
        size_t End;
        Value = Size == 4 ? stof(Text, &End) : stod(Text, &End);
        if (End != Text.size())
            return false;
    } catch (const exception&) {
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
void dpx::AddEditsParser(map<string, string>& Edits)
{
    Edits_IsBigEndian = IsBigEndian; // Numbers are in the endianness of the first file
    for (auto it = Edits.begin(); it != Edits.end(); ) {
        bool Found = false;
        bool NameFound = false;
        string key_lower = it->first;
        transform(key_lower.begin(), key_lower.end(), key_lower.begin(), ::tolower);
        for (auto& EditInfo : EditList) {
            string name_lower = EditInfo.Name;
            transform(name_lower.begin(), name_lower.end(), name_lower.begin(), ::tolower);
            if (key_lower == name_lower) {
                NameFound = true;
                if (EditList_IsReadOnly(EditInfo.Offset)) {
                    it->second = "can not be edited (read only field)";
                    break;
                }
                if (EditInfo.Offset >= UserDefined_Offset) {
                    // The content of the user defined header is created for each file, its size may change
                    auto Value = it->second;
                    const auto Size_Max = EditInfo.Type == Edit_D ? UserDefined_Data_MaxSize : EditInfo.Size;
                    if (EditInfo.Type == Edit_D && !Edit_Unescape(Value))
                        it->second = "invalid text value (\\ is for \\n, \\r, \\t and \\\\ only)";
                    else if (!UserDefined_IsText(Value))
                        it->second = "invalid text value (control character or byte 0xFF)";
                    else if (!Edit_HasVariable(Value) && Value.size() > Size_Max)
                        it->second = "value is too long, max is " + to_string(Size_Max);
                    else {
                        Edits_UserDefined[EditInfo.Offset] = Value;
                        it = Edits.erase(it);
                        Found = true;
                    }
                    break;
                }
                if (Edit_HasVariable(it->second) && (EditInfo.Type == Edit_S || EditInfo.Type == Edit_U)) {
                    // The content of the field is created for each file, a number has only digits around the variables
                    if (EditInfo.Type == Edit_U && Edit_Variables(it->second, "1", 1, 1).find_first_not_of("0123456789") != string::npos) {
                        it->second = "invalid unsigned integer value";
                        break;
                    }
                    Edits_Variable[EditInfo.Offset] = it->second;
                    it = Edits.erase(it);
                    Found = true;
                    break;
                }
                if (it->second.empty() && EditInfo.Type != Edit_S) {
                    // No value: the field is not set (all bits set), which is shown as no value
                    auto& EditBuffer = this->Edits[EditInfo.Offset];
                    EditBuffer.Resize(EditInfo.Size);
                    memset(EditBuffer.Data(), 0xFF, EditInfo.Size);
                    it = Edits.erase(it);
                    Found = true;
                    break;
                }
                switch (EditInfo.Type) {
                case Edit_S:
                {
                    if (it->second.size() > EditInfo.Size)
                        it->second = "value is too long, max is " + to_string(EditInfo.Size);
                    else if (it->second.find('\xFF') != string::npos)
                        it->second = "invalid text value (byte 0xFF)"; // Read as the end of the text, the value could not be read back
                    else {
                        auto& EditBuffer = this->Edits[EditInfo.Offset];
                        EditBuffer.Resize(EditInfo.Size);
                        memcpy(EditBuffer.Data(), it->second.c_str(), it->second.size());
                        memset(EditBuffer.Data() + it->second.size(), 0, EditInfo.Size - it->second.size());
                        it = Edits.erase(it);
                        Found = true;
                    }
                    break;
                }
                case Edit_U:
                {
                    uint64_t Value;
                    if (!Edit_Unsigned(it->second, EditInfo.Size, Value)) {
                        it->second = "invalid unsigned integer value";
                        break;
                    }

                    auto& EditBuffer = this->Edits[EditInfo.Offset];
                    EditBuffer.Resize(EditInfo.Size);
                    uint8_t* BufferPtr = EditBuffer.Data();

                    if (EditInfo.Size == 1) {
                        *BufferPtr = (uint8_t)Value;
                    } else if (EditInfo.Size == 2) {
                        uint16_t Value16 = (uint16_t)Value;
                        Value16 = IsBigEndian ? htob16(Value16) : htol16(Value16);
                        memcpy(BufferPtr, &Value16, 2);
                    } else if (EditInfo.Size == 4) {
                        uint32_t Value32 = (uint32_t)Value;
                        Value32 = IsBigEndian ? htob32(Value32) : htol32(Value32);
                        memcpy(BufferPtr, &Value32, 4);
                    } else if (EditInfo.Size == 8) {
                        uint64_t Value64 = Value;
                        Value64 = IsBigEndian ? htob64(Value64) : htol64(Value64);
                        memcpy(BufferPtr, &Value64, 8);
                    } else {
                        it->second = "unsupported size: " + to_string(EditInfo.Size);
                        break;
                    }
                    it = Edits.erase(it);
                    Found = true;
                    break;
                }
                case Edit_F:
                {
                    double Value;
                    if (!Edit_Float(it->second, EditInfo.Size, Value)) {
                        it->second = "invalid float value";
                        break;
                    }

                    auto& EditBuffer = this->Edits[EditInfo.Offset];
                    EditBuffer.Resize(EditInfo.Size);
                    uint8_t* BufferPtr = EditBuffer.Data();

                    if (EditInfo.Size == 4) {
                        float Value32 = (float)Value;
                        Value32 = IsBigEndian ? htobf(Value32) : htolf(Value32);
                        memcpy(BufferPtr, &Value32, 4);
                    } else if (EditInfo.Size == 8) {
                        double Value64 = Value;
                        Value64 = IsBigEndian ? htobd(Value64) : htold(Value64);
                        memcpy(BufferPtr, &Value64, 8);
                    } else {
                        it->second = "unsupported size: " + to_string(EditInfo.Size);
                        break;
                    }
                    it = Edits.erase(it);
                    Found = true;
                    break;
                }
                case Edit_T:
                {
                    // HH:MM:SS:FF (2 BCD digits per part), else a decimal number as for an unsigned integer (but nothing after the number, e.g. not other separators)
                    const auto& Text = it->second;
                    uint32_t Value32 = 0;
                    bool IsValid = Text.size() == 11;
                    for (size_t i = 0; IsValid && i < 11; i++) {
                        if (i % 3 == 2)
                            IsValid = Text[i] == ':';
                        else if (Text[i] >= '0' && Text[i] <= '9')
                            Value32 = (Value32 << 4) | (uint32_t)(Text[i] - '0');
                        else
                            IsValid = false;
                    }
                    if (!IsValid) {
                        uint64_t Value;
                        IsValid = Edit_Unsigned(Text, 4, Value);
                        Value32 = (uint32_t)Value;
                    }
                    if (!IsValid) {
                        it->second = "invalid time code value";
                        break;
                    }

                    auto& EditBuffer = this->Edits[EditInfo.Offset];
                    EditBuffer.Resize(4);
                    Value32 = IsBigEndian ? htob32(Value32) : htol32(Value32);
                    memcpy(EditBuffer.Data(), &Value32, 4);
                    it = Edits.erase(it);
                    Found = true;
                    break;
                }
                case Edit_D:; // Read only
                }
                break;
            }
        }
        if (!Found) {
            if (!NameFound)
                it->second.clear(); // Unknown name
            ++it;
        }
    }
}

//---------------------------------------------------------------------------
string dpx::ListEditsParser()
{
    string Result = "DPX:\n";
    for (auto& EditInfo : EditList) {
        if (EditList_IsReadOnly(EditInfo.Offset))
            continue;
        Result += "  " + string(EditInfo.Name);
        if (EditInfo.Description)
            Result += " (" + string(EditInfo.Description) + ")";
        Result += "\n";
    }
    return Result;
}

//---------------------------------------------------------------------------
// Part of the header having the field
static const char* EditList_Group(unsigned Offset)
{
    if (Offset < 768)
        return "File information";
    if (Offset < 780)
        return "Image information";
    if (Offset < 1408)
    {
        static const char* const Groups[ImageElement_Max] = { "Image element", "Image element 2", "Image element 3", "Image element 4", "Image element 5", "Image element 6", "Image element 7", "Image element 8" };
        const auto Element = EditList_ImageElement(Offset);
        return Groups[Element ? Element - 1 : 0];
    }
    if (Offset < 1664)
        return "Image source information";
    if (Offset < 1920)
        return "Motion-picture film information";
    if (Offset < UserDefined_Offset)
        return "Television information";
    return "User defined information";
}

//---------------------------------------------------------------------------
// Flags of the field (metadata_field::flag), in addition to Editable
static uint8_t EditList_Flags(unsigned Offset)
{
    if (EditList_ImageElement(Offset))
        Offset = ImageElement_Offset + (Offset - ImageElement_Offset) % ImageElement_Size; // As the field of the first image element
    switch (Offset)
    {
    case    0: // Magic number
    case    4: // Offset to image data
    case    8: // Version number
    case   16: // Total image file size
    case   24: // Generic section header length
    case   28: // Industry specific header length
    case   32: // User-defined header length
    case  660: // Encryption key
    case  768: // Image orientation
    case  770: // Number of image elements
    case  772: // Pixels per line
    case  776: // Lines per image element
    case  780: // Data sign
    case  800: // Descriptor
    case  803: // Bit depth
    case  804: // Packing
    case  806: // Encoding
    case  808: // Offset to data
    case  812: // End-of-line padding
    case  816: // End-of-image padding
        return metadata_field::Structural;
    case 2048: // User identification
        return metadata_field::Addable;
    case 2080: // User defined data
        return metadata_field::Addable | metadata_field::Escaped;
    default:
        return 0;
    }
}

//---------------------------------------------------------------------------
void dpx::ListMetadataParser(vector<metadata_field>& Fields)
{
    for (const auto& EditInfo : EditList)
    {
        metadata_field::type Type;
        switch (EditInfo.Type)
        {
        case Edit_S:
        case Edit_D: Type = metadata_field::Text; break; // Else different texts would be compared as numbers
        case Edit_F: Type = metadata_field::Float; break;
        case Edit_T: Type = metadata_field::TimeCode; break;
        default: Type = metadata_field::Unsigned;
        }
        Fields.push_back({ EditList_Group(EditInfo.Offset), EditInfo.Name, EditInfo.Description, Type, (uint8_t)((EditList_IsReadOnly(EditInfo.Offset) ? 0 : metadata_field::Editable) | EditList_Flags(EditInfo.Offset)), (uint16_t)EditInfo.Size });
    }
}

//---------------------------------------------------------------------------
bool dpx::Field_Location(const string& Name, unsigned& Offset, unsigned& Size)
{
    for (const auto& EditInfo : EditList)
        if (Name == EditInfo.Name)
        {
            Offset = EditInfo.Offset;
            Size = EditInfo.Size;
            return true;
        }
    return false;
}

//---------------------------------------------------------------------------
// Unsigned integer of Size bytes (8 max)
static uint64_t Metadata_Unsigned(const uint8_t* Data, unsigned Size, bool IsBigEndian)
{
    uint64_t Value = 0;
    for (unsigned i = 0; i < Size; i++)
        Value |= (uint64_t)Data[i] << (8 * (IsBigEndian ? Size - 1 - i : i));
    return Value;
}

//---------------------------------------------------------------------------
// Start of the image data: the lowest plausible value among the offset to image data of the file and the offsets to data of the image elements which are used
// A value is plausible from the end of the generic header to the end of the file; 0 if no value is plausible (the bytes after the generic header may be image data)
// Data has at least the generic header
static uint32_t Data_Start(const uint8_t* Data, uint64_t FileSize, bool IsBigEndian)
{
    uint32_t Start = 0;
    const auto Add = [&](unsigned Offset) {
        const auto Value = (uint32_t)Metadata_Unsigned(Data + Offset, 4, IsBigEndian);
        if (Value >= Generic_Size && Value != (uint32_t)-1 && Value <= FileSize && (!Start || Value < Start))
            Start = Value;
    };
    Add(4);
    const auto ElementCount = ImageElement_Count(Metadata_Unsigned(Data + 770, 2, IsBigEndian));
    for (unsigned i = 0; i < ElementCount; i++)
        Add(ImageElement_Offset + ImageElement_Size * i + 28);
    return Start;
}

//---------------------------------------------------------------------------
bool dpx::IsRewriteBackup(const uint8_t* Data, size_t Size, uint64_t FileSize)
{
    if (Size < 8 || (memcmp(Data, "SDPX", 4) && memcmp(Data, "XPDS", 4)))
        return false;
    const auto OffsetToImageData = Metadata_Unsigned(Data + 4, 4, !memcmp(Data, "SDPX", 4));
    return OffsetToImageData >= Generic_Size && OffsetToImageData != (uint32_t)-1 && OffsetToImageData <= FileSize; // Plausible, see Data_Start()
}

//---------------------------------------------------------------------------
// Decimal text giving back the same value, with 6 significant digits and more only if needed (the shortest one for usual values)
// The decimal separator is the one of the numeric locale of the C library, as when the value of an edit is read: user interfaces must keep the "C" numeric locale
static string Metadata_Float(float Value)
{
    char Text[32];
    for (int Precision = 6; Precision <= 9; Precision++)
    {
        snprintf(Text, sizeof(Text), "%.*g", Precision, Value);
        if (strtof(Text, nullptr) == Value)
            break;
    }
    return Text;
}

//---------------------------------------------------------------------------
// Value of user defined data which is not a text: the count of bytes
static string Metadata_BinaryData(size_t Size)
{
    return "(binary data, " + to_string(Size) + " bytes)";
}

//---------------------------------------------------------------------------
// Value of the user defined data: the text without its trailing NUL bytes, the count of bytes if it is not a text (IsBinary is then set), nothing if not set (all bits set)
static string Metadata_UserDefinedData(const uint8_t* Data, size_t Size, bool& IsBinary)
{
    auto Text_Size = Size;
    while (Text_Size && !Data[Text_Size - 1])
        Text_Size--;
    size_t NotSet_Size = 0;
    auto IsText = true;
    for (size_t i = 0; i < Text_Size; i++)
    {
        const auto Byte = Data[i];
        if (Byte == 0xFF)
            NotSet_Size++;
        if ((Byte < 0x20 && Byte != '\r' && Byte != '\n' && Byte != '\t') || Byte == 0x7F || Byte == 0xFF)
            IsText = false;
    }
    if (NotSet_Size == Size)
        return string();
    if (!IsText)
    {
        IsBinary = true;
        return Metadata_BinaryData(Size);
    }
    return string((const char*)Data, Text_Size);
}

//---------------------------------------------------------------------------
void dpx::GetMetadataParser(vector<string>& Values, vector<bool>* Missing, vector<bool>* Described)
{
    // Header in the buffer: not after the end of the file or of what is read from it, nor in the image data (as for an edit, see Data_Start())
    // Endianness and offsets to the image data are read from the buffer, not from what the parsing kept (the file may be rejected, or edited after its parsing)
    auto Data = Buffer.Data();
    size_t End = Buffer.Size();
    if (End && FileMap)
        End = min(End, FileMap->Readable_End());
    bool File_IsBigEndian = false;
    if (End >= 8 && !memcmp(Data, "SDPX", 4))
        File_IsBigEndian = true;
    else if (End < 8 || memcmp(Data, "XPDS", 4))
        End = 0; // Not a DPX file
    size_t UserDefined_End = 0; // 0 if no user defined data
    auto UserDefined_IsTooBig = false; // Only its size is given
    if (End)
    {
        auto OffsetToData = End >= Generic_Size ? Data_Start(Data, Buffer.Size(), File_IsBigEndian) : 0;
        if (!OffsetToData) // Not known, only the generic header is surely header
            OffsetToData = Generic_Size;

        // User defined data: its length is set, with at least the user identification, and it is before the image data and the end of the file
        // Only the generic and industry specific headers may be in the buffer, the user defined data is then read from the file
        const auto UserDefined_Size = End >= 36 ? (uint32_t)Metadata_Unsigned(Data + 32, 4, File_IsBigEndian) : (uint32_t)-1;
        if (UserDefined_Size != (uint32_t)-1 && UserDefined_Size >= UserDefined_Id_Size && (uint64_t)UserDefined_Offset + UserDefined_Size <= min((uint64_t)OffsetToData, (uint64_t)Buffer.Size()))
        {
            UserDefined_End = UserDefined_Offset + (size_t)UserDefined_Size;
            UserDefined_IsTooBig = UserDefined_Size - UserDefined_Id_Size > UserDefined_Data_MaxSize;
            const auto Read_End = UserDefined_IsTooBig ? (size_t)(UserDefined_Offset + UserDefined_Id_Size) : UserDefined_End;
            if (Read_End > End && FileMap)
            {
                FileMap->Header_Extend(Read_End);
                Buffer = *FileMap; // The content may be in another buffer, the previous one is no more used whatever the result
                Data = Buffer.Data();
                End = min(Buffer.Size(), FileMap->Readable_End());
            }
            if (Read_End > End)
                UserDefined_End = 0; // Not readable
        }

        End = min(End, (size_t)OffsetToData);
    }
    const auto ElementCount = End >= 772 ? ImageElement_Count(Metadata_Unsigned(Data + 770, 2, File_IsBigEndian)) : 1;

    // A value per field, empty if not in the header or not set
    // Fields of the image elements which are not used and user defined data which is not in the file: no place for them in the file, as after the end of the header
    Values.reserve(Values.size() + sizeof(EditList) / sizeof(EditList[0]));
    for (const auto& EditInfo : EditList)
    {
        string Value;
        auto Field_Size = EditInfo.Size;
        if (EditInfo.Type == Edit_D)
            Field_Size = UserDefined_End > EditInfo.Offset ? (unsigned)(UserDefined_End - EditInfo.Offset) : 0;
        const auto IsNotRead = EditInfo.Type == Edit_D && UserDefined_IsTooBig;
        const auto IsInHeader = (IsNotRead || EditInfo.Offset + Field_Size <= End)
            && EditList_ImageElement(EditInfo.Offset) <= ElementCount
            && (EditInfo.Offset < UserDefined_Offset || UserDefined_End);
        if (Missing)
            Missing->push_back(!IsInHeader);
        auto IsBinary = IsInHeader && IsNotRead;
        if (IsInHeader)
        {
            const auto Field = Data + EditInfo.Offset;
            switch (EditInfo.Type)
            {
            case Edit_D:
                Value = IsNotRead ? Metadata_BinaryData(Field_Size) : Metadata_UserDefinedData(Field, Field_Size, IsBinary);
                break;
            case Edit_S:
            {
                // Up to the first NUL byte, or 0xFF byte (not set)
                size_t Size = 0;
                while (Size < EditInfo.Size && Field[Size] && Field[Size] != 0xFF)
                    Size++;
                Value.assign((const char*)Field, Size);
                break;
            }
            case Edit_U:
            {
                // Not set if all bits are set
                auto Number = Metadata_Unsigned(Field, EditInfo.Size, File_IsBigEndian);
                if (Number != (EditInfo.Size >= 8 ? (uint64_t)-1 : (((uint64_t)1 << (8 * EditInfo.Size)) - 1)))
                    Value = to_string(Number);
                break;
            }
            case Edit_F:
            {
                // Not set if all bits are set, which is not a number
                if (EditInfo.Size != 4)
                    break;
                auto Bits = (uint32_t)Metadata_Unsigned(Field, 4, File_IsBigEndian);
                float Number;
                memcpy(&Number, &Bits, 4);
                if (std::isfinite(Number))
                    Value = Metadata_Float(Number);
                break;
            }
            case Edit_T:
            {
                // The 4 bytes from the most significant one (2 BCD digits each), not set if all bits are set
                if (EditInfo.Size != 4)
                    break;
                auto Bits = (uint32_t)Metadata_Unsigned(Field, 4, File_IsBigEndian);
                if (Bits != (uint32_t)-1)
                {
                    char Text[12];
                    snprintf(Text, sizeof(Text), "%02X:%02X:%02X:%02X", (unsigned)(Bits >> 24), (unsigned)((Bits >> 16) & 0xFF), (unsigned)((Bits >> 8) & 0xFF), (unsigned)(Bits & 0xFF));
                    Value = Text;
                }
                break;
            }
            }
        }
        Values.push_back(move(Value));
        if (Described)
            Described->push_back(IsBinary);
    }
}

//---------------------------------------------------------------------------
// Checks common to the conformance check and to the rules
static bool NumberOfElements_IsValid(uint64_t Value)
{
    return Value && Value <= ImageElement_Max;
}
static bool Packing_IsValid(uint64_t Value)
{
    return Value <= (uint64_t)packing::FilledB;
}
static bool TotalImageFileSize_IsValid(uint64_t Value, uint64_t FileSize)
{
    return Value == FileSize;
}

//---------------------------------------------------------------------------
// Rules
enum rule_kind : uint8_t
{
    Rule_Magic,             // SDPX or XPDS
    Rule_Set,               // Number which is set
    Rule_Range,             // Number from Min to Max
    Rule_NumberOfElements,
    Rule_BitDepth,
    Rule_Packing,
    Rule_Version,           // V or v, a digit from 1 to 9, a dot, a digit
    Rule_FileSize,          // Size of the file, if the size is known and the field is set
    Rule_FileName,          // Name of the file, if the name is known
    Rule_Ascii,             // No byte after 127
    Rule_Required,          // Not empty without its spaces
    Rule_DateTime,          // ISO 8601
    Rule_Creator,           // Letters, a comma, a space, then anything
    Rule_ProjectName,       // An identifier, or items "identifier, type, comment" separated by "; ", if not empty
    Rule_UserId,            // With "FADGI process history", whatever the case
    Rule_UserData,          // Not empty, each line which is not empty starts with "O="
};

struct rule_list {
    unsigned    Offset;     // Of the field in EditList, a rule about a field of the first image element is for each image element of the file
    rule_set    RuleSet;
    rule_kind   Kind;
    unsigned    Min;
    unsigned    Max;
    const char* Message;    // What is expected
};
static const char* const Rule_Message_Value = "value expected";
static const char* const Rule_Message_Ascii = "ASCII characters expected";
static const char* const Rule_Message_DateTime = "ISO 8601 date and time expected (e.g. 2001-12-31T23:59:59Z)";
static const rule_list RuleList[] = {
    // SMPTE-C
    {    0, RuleSet_SMPTE_C,  Rule_Magic,            0,   0, "SDPX or XPDS expected" },
    {    4, RuleSet_SMPTE_C,  Rule_Set,              0,   0, Rule_Message_Value },
    {    8, RuleSet_SMPTE_C,  Rule_Version,          0,   0, "V1.0 or V2.0 expected" },
    {   16, RuleSet_SMPTE_C,  Rule_Set,              0,   0, Rule_Message_Value },
    {   16, RuleSet_SMPTE_C,  Rule_FileSize,         0,   0, "size of the file expected" },
    {  768, RuleSet_SMPTE_C,  Rule_Range,            0,   7, "0 to 7 expected" },
    {  770, RuleSet_SMPTE_C,  Rule_NumberOfElements, 0,   0, "1 to 8 expected" },
    {  772, RuleSet_SMPTE_C,  Rule_Set,              0,   0, Rule_Message_Value },
    {  776, RuleSet_SMPTE_C,  Rule_Set,              0,   0, Rule_Message_Value },
    {  780, RuleSet_SMPTE_C,  Rule_Range,            0,   1, "0 or 1 expected" },
    {  800, RuleSet_SMPTE_C,  Rule_Range,            0, 156, "0 to 156 expected" },
    {  801, RuleSet_SMPTE_C,  Rule_Range,            0,  13, "0 to 13 expected" },
    {  802, RuleSet_SMPTE_C,  Rule_Range,            0,  13, "0 to 13 expected" },
    {  803, RuleSet_SMPTE_C,  Rule_BitDepth,         0,   0, "1, 8, 10, 12, 16, 32 or 64 expected" },
    {  804, RuleSet_SMPTE_C,  Rule_Packing,          0,   0, "0, 1 or 2 expected" },
    {  806, RuleSet_SMPTE_C,  Rule_Range,            0,   1, "0 or 1 expected" },
    {  808, RuleSet_SMPTE_C,  Rule_Set,              0,   0, Rule_Message_Value },

    // FADGI-SR
    {   36, RuleSet_FADGI_SR, Rule_Ascii,            0,   0, Rule_Message_Ascii },
    {   36, RuleSet_FADGI_SR, Rule_FileName,         0,   0, "name of the file expected" },
    {  136, RuleSet_FADGI_SR, Rule_DateTime,         0,   0, Rule_Message_DateTime },
    {  160, RuleSet_FADGI_SR, Rule_Creator,          0,   0, "country code, comma, space and name of the entity expected (e.g. US, Library of Congress)" },
    {  260, RuleSet_FADGI_SR, Rule_Required,         0,   0, Rule_Message_Value },
    {  260, RuleSet_FADGI_SR, Rule_Ascii,            0,   0, Rule_Message_Ascii },
    {  260, RuleSet_FADGI_SR, Rule_ProjectName,      0,   0, "an identifier, or \"identifier, type, comment\" items separated by \"; \", expected" },

    // FADGI-R
    {  460, RuleSet_FADGI_R,  Rule_Required,         0,   0, Rule_Message_Value },
    {  460, RuleSet_FADGI_R,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 1532, RuleSet_FADGI_R,  Rule_DateTime,         0,   0, Rule_Message_DateTime },
    { 1556, RuleSet_FADGI_R,  Rule_Required,         0,   0, Rule_Message_Value },
    { 1556, RuleSet_FADGI_R,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 1588, RuleSet_FADGI_R,  Rule_Required,         0,   0, Rule_Message_Value },
    { 1588, RuleSet_FADGI_R,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 1712, RuleSet_FADGI_R,  Rule_Set,              0,   0, Rule_Message_Value },
    { 1716, RuleSet_FADGI_R,  Rule_Set,              0,   0, Rule_Message_Value },

    // FADGI-O
    {   32, RuleSet_FADGI_O,  Rule_Set,              0,   0, Rule_Message_Value },
    { 1664, RuleSet_FADGI_O,  Rule_Required,         0,   0, Rule_Message_Value },
    { 1664, RuleSet_FADGI_O,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 1666, RuleSet_FADGI_O,  Rule_Required,         0,   0, Rule_Message_Value },
    { 1666, RuleSet_FADGI_O,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 2048, RuleSet_FADGI_O,  Rule_Ascii,            0,   0, Rule_Message_Ascii },
    { 2048, RuleSet_FADGI_O,  Rule_UserId,           0,   0, "\"FADGI process history\" expected" },
    { 2080, RuleSet_FADGI_O,  Rule_UserData,         0,   0, "lines starting with \"O=\" expected" },
};

//---------------------------------------------------------------------------
// Rules per field of EditList, sorted by rule set then by field (a rule about a field of the first image element is there for each image element)
struct rule_item
{
    uint16_t            Field;      // Position in EditList
    uint8_t             Element;    // Image element having the field, 0 if none
    const rule_list*    Info;
};
struct rule_items
{
    vector<rule_item>   Items;
    size_t              NumberOfElements_Field = 0; // Position in EditList

    rule_items()
    {
        for (uint8_t RuleSet = 0; RuleSet < RuleSet_Max; RuleSet++)
            for (size_t Field = 0; Field < sizeof(EditList) / sizeof(EditList[0]); Field++)
            {
                auto Offset = EditList[Field].Offset;
                const auto Element = EditList_ImageElement(Offset);
                if (Element)
                    Offset = ImageElement_Offset + (Offset - ImageElement_Offset) % ImageElement_Size; // As the field of the first image element
                for (const auto& Rule : RuleList)
                    if (Rule.RuleSet == RuleSet && Rule.Offset == Offset)
                        Items.push_back({ (uint16_t)Field, (uint8_t)Element, &Rule });
            }
        for (size_t Field = 0; Field < sizeof(EditList) / sizeof(EditList[0]); Field++)
            if (EditList[Field].Offset == 770)
                NumberOfElements_Field = Field;
    }
};
static const rule_items& Rules()
{
    static const rule_items Items;
    return Items;
}

//---------------------------------------------------------------------------
// Number of Count digits at Pos of the text, from Min to Max; Pos is then after the number
static bool Rule_Number(const string& Text, size_t& Pos, size_t Count, unsigned Min, unsigned Max)
{
    if (Pos > Text.size() || Count > Text.size() - Pos)
        return false;
    unsigned Value = 0;
    for (size_t i = 0; i < Count; i++)
    {
        const auto Char = Text[Pos + i];
        if (Char < '0' || Char > '9')
            return false;
        Value = Value * 10 + (unsigned)(Char - '0');
    }
    Pos += Count;
    return Value >= Min && Value <= Max;
}

//---------------------------------------------------------------------------
// ISO 8601 date and time: YYYY, YYYY-MM, YYYY-MM-DD, YYYY-MM-DDThh:mm, YYYY-MM-DDThh:mm:ss (and a fraction), the time may be followed by Z or by a time zone (+hh:mm, +hhmm, +hh, or with -)
static bool Rule_IsDateTime(const string& Text)
{
    size_t Pos = 0;
    if (!Rule_Number(Text, Pos, 4, 0, 9999))
        return false;
    if (Pos == Text.size())
        return true;
    if (Text[Pos++] != '-' || !Rule_Number(Text, Pos, 2, 1, 12))
        return false;
    if (Pos == Text.size())
        return true;
    if (Text[Pos++] != '-' || !Rule_Number(Text, Pos, 2, 1, 31))
        return false;
    if (Pos == Text.size())
        return true;
    if (Text[Pos++] != 'T' || !Rule_Number(Text, Pos, 2, 0, 23) || Pos == Text.size() || Text[Pos++] != ':' || !Rule_Number(Text, Pos, 2, 0, 59))
        return false;
    if (Pos < Text.size() && Text[Pos] == ':')
    {
        Pos++;
        if (!Rule_Number(Text, Pos, 2, 0, 60))
            return false;
        if (Pos < Text.size() && (Text[Pos] == '.' || Text[Pos] == ','))
        {
            Pos++;
            if (!Rule_Number(Text, Pos, 1, 0, 9))
                return false;
            while (Pos < Text.size() && Text[Pos] >= '0' && Text[Pos] <= '9')
                Pos++;
        }
    }
    if (Pos == Text.size())
        return true;
    if (Text[Pos] == 'Z')
        return Pos + 1 == Text.size();
    if (Text[Pos] != '+' && Text[Pos] != '-')
        return false;
    Pos++;
    if (!Rule_Number(Text, Pos, 2, 0, 23))
        return false;
    if (Pos == Text.size())
        return true;
    if (Text[Pos] == ':')
        Pos++;
    return Rule_Number(Text, Pos, 2, 0, 59) && Pos == Text.size();
}

//---------------------------------------------------------------------------
// Date and time of the format: yyyy:mm:dd:hh:mm:ss, which may be followed by the time zone (with or without : before it): Z, a difference with UTC (+hh, +hhmm, +hh:mm, or with -) or letters
static bool Rule_IsSmpteDateTime(const string& Text)
{
    size_t Pos = 0;
    if (!Rule_Number(Text, Pos, 4, 0, 9999) || Pos == Text.size() || Text[Pos++] != ':'
     || !Rule_Number(Text, Pos, 2, 1, 12) || Pos == Text.size() || Text[Pos++] != ':'
     || !Rule_Number(Text, Pos, 2, 1, 31) || Pos == Text.size() || Text[Pos++] != ':'
     || !Rule_Number(Text, Pos, 2, 0, 23) || Pos == Text.size() || Text[Pos++] != ':'
     || !Rule_Number(Text, Pos, 2, 0, 59) || Pos == Text.size() || Text[Pos++] != ':'
     || !Rule_Number(Text, Pos, 2, 0, 60))
        return false;
    if (Pos == Text.size())
        return true;
    if (Text[Pos] == ':' && ++Pos == Text.size())
        return false;
    if (Text[Pos] == '+' || Text[Pos] == '-')
    {
        Pos++;
        if (!Rule_Number(Text, Pos, 2, 0, 23))
            return false;
        if (Pos == Text.size())
            return true;
        if (Text[Pos] == ':')
            Pos++;
        return Rule_Number(Text, Pos, 2, 0, 59) && Pos == Text.size();
    }
    for (; Pos < Text.size(); Pos++)
        if ((Text[Pos] < 'A' || Text[Pos] > 'Z') && (Text[Pos] < 'a' || Text[Pos] > 'z'))
            return false;
    return true;
}

//---------------------------------------------------------------------------
// An identifier, or items "identifier, type, comment" (the comment may have other commas or be empty) separated by "; "
static bool Rule_IsProjectName(const string& Text)
{
    if (Text.find("; ") == string::npos && Text.find(", ") == string::npos)
        return true; // An identifier
    size_t Begin = 0;
    for (;;)
    {
        auto End = Text.find("; ", Begin);
        if (End == string::npos)
            End = Text.size();
        const auto Type = Text.find(", ", Begin);
        if (Type == string::npos || Type >= End || Type == Begin)
            return false; // No identifier or no type
        const auto Comment = Text.find(", ", Type + 2);
        if (Comment == string::npos || Comment >= End || Comment == Type + 2)
            return false; // No type or no comment
        if (End == Text.size())
            return true;
        Begin = End + 2;
    }
}

//---------------------------------------------------------------------------
static bool Rule_IsSpace(char Char)
{
    return Char == ' ' || Char == '\t' || Char == '\r' || Char == '\n';
}

//---------------------------------------------------------------------------
// True if the value of a field (as in the metadata, empty if the field is not set) violates the rule
// Rules about the file are not violated if what they need about the file is not known
static bool Rule_IsViolated(const rule_list& Rule, const string& Value, const rule_file* File, rule_exceptions Exceptions)
{
    switch (Rule.Kind)
    {
    case Rule_Magic:
        return Value != "SDPX" && Value != "XPDS";
    case Rule_Set:
    case Rule_Range:
    case Rule_NumberOfElements:
    case Rule_BitDepth:
    case Rule_Packing:
    case Rule_FileSize:
    {
        if (Rule.Kind == Rule_FileSize && (!File || File->Size == (uint64_t)-1 || Value.empty()))
            return false; // The rule about the field being set reports the field which is not set
        uint64_t Number;
        if (!Edit_Unsigned(Value, 8, Number))
            return true;
        switch (Rule.Kind)
        {
        case Rule_Range: return Number < Rule.Min || Number > Rule.Max;
        case Rule_NumberOfElements: return !NumberOfElements_IsValid(Number);
        case Rule_BitDepth: return Number != 1 && Number != 8 && Number != 10 && Number != 12 && Number != 16 && Number != 32 && Number != 64;
        case Rule_Packing: return !Packing_IsValid(Number);
        case Rule_FileSize: return !TotalImageFileSize_IsValid(Number, File->Size);
        default: return false;
        }
    }
    case Rule_Version:
        return Value.size() != 4 || (Value[0] != 'V' && Value[0] != 'v') || Value[1] < '1' || Value[1] > '9' || Value[2] != '.' || Value[3] < '0' || Value[3] > '9';
    case Rule_FileName:
        return File && File->Name && Value != File->Name;
    case Rule_Ascii:
        for (const auto Char : Value)
            if ((unsigned char)Char > 127)
                return true;
        return false;
    case Rule_Required:
        for (const auto Char : Value)
            if (!Rule_IsSpace(Char))
                return false;
        return true;
    case Rule_DateTime:
        if ((Exceptions & (1 << (Rule.RuleSet == RuleSet_FADGI_SR ? RuleException_FADGI_SR_SmpteDate : RuleException_FADGI_R_SmpteDate))) && Rule_IsSmpteDateTime(Value))
            return false;
        return !Rule_IsDateTime(Value);
    case Rule_Creator:
    {
        size_t Pos = 0;
        while (Pos < Value.size() && ((Value[Pos] >= 'A' && Value[Pos] <= 'Z') || (Value[Pos] >= 'a' && Value[Pos] <= 'z')))
            Pos++;
        return Value.compare(Pos, 2, ", ") != 0;
    }
    case Rule_ProjectName:
        for (const auto Char : Value)
            if (!Rule_IsSpace(Char))
                return !Rule_IsProjectName(Value);
        return false; // The rule about the required value reports the empty value
    case Rule_UserId:
    {
        auto Lower = Value;
        transform(Lower.begin(), Lower.end(), Lower.begin(), ::tolower);
        return Lower.find("fadgi process history") == string::npos;
    }
    case Rule_UserData:
    {
        auto HasLine = false;
        for (size_t Pos = 0; Pos < Value.size();)
        {
            auto End = Value.find_first_of("\r\n", Pos);
            if (End == string::npos)
                End = Value.size();
            if (End > Pos)
            {
                if (Value.compare(Pos, 2, "O="))
                    return true;
                HasLine = true;
            }
            Pos = End + 1;
        }
        return !HasLine;
    }
    }
    return false;
}

//---------------------------------------------------------------------------
static uint8_t Rule_Flags(const rule_list& Rule)
{
    switch (Rule.Kind)
    {
    case Rule_FileName: return metadata_rule::NeedsFileName;
    case Rule_FileSize: return metadata_rule::NeedsFileSize;
    default: return 0;
    }
}

//---------------------------------------------------------------------------
void dpx::ListRulesParser(vector<metadata_rule>& List, size_t Fields_Offset)
{
    const auto& Items = Rules().Items;
    List.reserve(List.size() + Items.size());
    for (const auto& Item : Items)
        List.push_back({ Fields_Offset + Item.Field, Item.Info->RuleSet, Rule_Flags(*Item.Info), Item.Info->Message });
}

//---------------------------------------------------------------------------
void dpx::CheckRulesParser(const vector<string>& Values, size_t Fields_Offset, const rule_file& File, rule_sets RuleSets, vector<uint16_t>& Violations)
{
    const auto& Items = Rules();

    // Rules about image elements are for the image elements of the file
    unsigned ElementCount = 1;
    uint64_t NumberOfElements;
    if (Fields_Offset + Items.NumberOfElements_Field < Values.size() && Edit_Unsigned(Values[Fields_Offset + Items.NumberOfElements_Field], 8, NumberOfElements))
        ElementCount = ImageElement_Count(NumberOfElements);

    for (size_t i = 0; i < Items.Items.size(); i++)
    {
        const auto& Item = Items.Items[i];
        if (!(RuleSets & (1 << Item.Info->RuleSet)) || Item.Element > ElementCount || Fields_Offset + Item.Field >= Values.size())
            continue;
        if (Rule_IsViolated(*Item.Info, Values[Fields_Offset + Item.Field], &File, RuleExceptions))
            Violations.push_back((uint16_t)i);
    }
}

//---------------------------------------------------------------------------
bool dpx::CheckRuleParser(const string& Name, const string& Value, rule_sets RuleSets, size_t Fields_Offset, metadata_rule& Rule, const rule_file* File)
{
    // Field, as for an edit
    string key_lower = Name;
    transform(key_lower.begin(), key_lower.end(), key_lower.begin(), ::tolower);
    size_t Field = 0;
    for (; Field < sizeof(EditList) / sizeof(EditList[0]); Field++)
    {
        string name_lower = EditList[Field].Name;
        transform(name_lower.begin(), name_lower.end(), name_lower.begin(), ::tolower);
        if (key_lower == name_lower)
            break;
    }

    for (const auto& Item : Rules().Items)
        if (Item.Field == Field && (RuleSets & (1 << Item.Info->RuleSet)) && Rule_IsViolated(*Item.Info, Value, File, RuleExceptions))
        {
            Rule = { Fields_Offset + Item.Field, Item.Info->RuleSet, Rule_Flags(*Item.Info), Item.Info->Message };
            return true;
        }
    return false;
}

//---------------------------------------------------------------------------
string dpx::ListRulesParser_Help()
{
    string Result = "DPX:\n";
    auto RuleSet = RuleSet_Max;
    for (const auto& Item : Rules().Items)
    {
        if (Item.Element > 1)
            continue; // As the first image element
        if (Item.Info->RuleSet != RuleSet)
        {
            RuleSet = Item.Info->RuleSet;
            Result += "  " + string(RuleSet_Name(RuleSet)) + " (" + RuleSet_Option(RuleSet) + "):\n";
        }
        Result += "    " + string(EditList[Item.Field].Name);
        if (Item.Element)
            Result += " (each image element)";
        Result += ": " + string(Item.Info->Message) + "\n";
    }
    return Result;
}

//---------------------------------------------------------------------------
// Padding bits at the same position (Pos) in each group of Step bytes (Step dividing 8), tested and copied 8 bytes at a time
// Offsets are relative to the start of the data (a group boundary), Begin is a multiple of Step
// Pattern: mask of the padding bits of 8 bytes starting at a group boundary
static uint64_t Padding_Pattern(size_t Step, size_t Pos, uint8_t Mask)
{
    uint8_t Bytes[8] = {};
    for (auto b = Pos; b < 8; b += Step)
        Bytes[b] = Mask;
    uint64_t Pattern;
    memcpy(&Pattern, Bytes, 8);
    return Pattern;
}

// First byte from Begin to End having padding bits not zero, End if none
static size_t Padding_Find(const uint8_t* Data, size_t Begin, size_t End, size_t Step, size_t Pos, uint8_t Mask)
{
    auto Pattern = Padding_Pattern(Step, Pos, Mask);
    auto i = Begin;
    const size_t Block = 256; // Bytes tested together before a check (fewer branches)
    while (i + Block <= End)
    {
        uint64_t Acc = 0;
        for (size_t j = 0; j < Block; j += 8)
        {
            uint64_t Value;
            memcpy(&Value, Data + i + j, 8);
            Acc |= Value & Pattern;
        }
        if (Acc)
            break;
        i += Block;
    }
    for (i += Pos; i < End; i += Step)
        if (Data[i] & Mask)
            return i;
    return End;
}

// Padding bits from Begin to End copied to Out (other bits are zero)
static void Padding_Copy(uint8_t* Out, const uint8_t* Data, size_t Begin, size_t End, size_t Step, size_t Pos, uint8_t Mask)
{
    auto Pattern = Padding_Pattern(Step, Pos, Mask);
    auto i = Begin;
    for (; i + 8 <= End; i += 8)
    {
        uint64_t Value;
        memcpy(&Value, Data + i, 8);
        Value &= Pattern;
        memcpy(Out + i, &Value, 8);
    }
    for (; i < End; i++)
        Out[i] = i % Step == Pos ? (Data[i] & Mask) : 0;
}

//---------------------------------------------------------------------------
// Decoding of 10-bit image data chosen from texts of the header (files of some scanners): Creator (offset 160, 100 bytes) and Input device name (offset 1556, 32 bytes)
// RAWcooked: lines not padded (flavor with Altern) if not RGB; FFmpeg (libavcodec/dpx.c, unpadded_10bit): lines not padded, whatever the descriptor
enum decoding_texts : uint8_t
{
    Decoding_Altern = 1 << 0,
    Decoding_FFmpeg_Unpadded = 1 << 1,
};
static uint8_t Decoding_FromTexts(uint8_t Descriptor, uint8_t BitDepth, const uint8_t* Creator, const uint8_t* Device)
{
    if (BitDepth != 10)
        return 0;
    const auto IsLasergraphics = !memcmp(Creator, "Lasergraphics Inc.", 18);
    const auto IsScanity = !memcmp(Device, "Scanity", 7);
    uint8_t Value = 0;
    if (Descriptor != 50 // RGB
        && (IsLasergraphics
            || !memcmp(Creator, "Lasergraphics Director V", 24)
            || !memcmp(Creator, "Lasergraphics ScanStation V", 27)
            || !memcmp(Creator, "DIAMANT-Film", 12)
            || IsScanity))
        Value |= Decoding_Altern;
    if (IsLasergraphics || IsScanity)
        Value |= Decoding_FFmpeg_Unpadded;
    return Value;
}

//---------------------------------------------------------------------------
void dpx::ParseBuffer()
{
    dpx_tested Info;

    Buffer_Offset = 0;
    uint32_t MagicNumber = Get_B4();
    switch (MagicNumber)
    {
    case 0x58504453: // XPDS
        Info.Endianness = endianness::LE;
        IsBigEndian = false;
        break;
    case 0x53445058: // SDPX
        Info.Endianness = endianness::BE;
        IsBigEndian = true;
        break;
    default:
        if (File_IsRewriteMark(Buffer.Data(), Buffer.Size()) && File_IsRewriteName(FilePath ? *FilePath : FileName, ".dpx"))
        {
            // Rewrite in place by an edit interrupted or not undone: the file is half written, nothing of it is used and it is not edited (see Edit())
            // Only a file which may be a DPX file (its name or its backup says it): another file beginning with these bytes is not a DPX file
            SetDetected();
            IsBigEndian = true;
            Edit_IsPossible = true; // As another file which can not be edited: the other files of the track are edited
            Undecodable(undecodable::EditInterrupted);
            if (Errors)
                Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)undecodable::EditInterrupted, FilePath ? *FilePath : FileName);
            return;
        }
        Undecodable(undecodable::Header);
        return;
    }
    SetDetected();

    uint32_t OffsetToImageData = Get_X4();
    uint64_t VersionNumberBig = Get_B4();
    switch (VersionNumberBig)
    {
    case 0x00000000LL: // Not conform to spec but it exists and it does not hurt
    case 0x56312E30LL:
    case 0x56322E30LL:
    case 0x76312E30LL:
    case 0x76322E30LL:
        break;
    default:
        Undecodable(undecodable::VersionNumber);
        return;
    }

    Buffer_Offset = 28;
    uint32_t IndustryHeaderSize = Get_X4();
    if (IndustryHeaderSize == (uint32_t)-1)
        IndustryHeaderSize = 0;
    Buffer_Offset = 660;
    uint32_t Encryption = Get_X4();
    if (Encryption != (uint32_t)-1 && Encryption != 0) // One file found with Encryption of 0 but not encrypted, we accept it.
        Unsupported(unsupported::Encryption);
    Buffer_Offset = 768;
    uint16_t Orientation = Get_X2();
    FrameOrientation = Orientation;
    const auto NumberOfElements = Get_X2();
    if (NumberOfElements != 1)
        Unsupported(unsupported::NumberOfElements);
    uint32_t Width = Get_X4();
    uint32_t Height = Get_X4();
    FrameWidth = Width;
    FrameHeight = Height;
    Buffer_Offset = 780;
    if (Get_X4() != 0)
        Unsupported(unsupported::DataSign);
    Buffer_Offset = 800;
    uint8_t Descriptor = Get_X1();
    switch (Descriptor)
    {
    case  6: Info.ColorSpace = colorspace::Y; break;
    case 50: Info.ColorSpace = colorspace::RGB; break;
    case 51: Info.ColorSpace = colorspace::RGBA; break;
    default: Info.ColorSpace = (decltype(Info.ColorSpace))-1;
    }
    Buffer_Offset = 803;
    Info.BitDepth = Get_X1();
    FrameBitDepth = Info.BitDepth;
    Info.Packing = (packing)Get_X2();
    uint16_t Encoding = Get_X2();
    if (Encoding)
        Unsupported(unsupported::Encoding);
    // Image data which can not be decoded: an edit depends on the header only, so it is not an error if the files are only edited
    auto IsUndecodable = false;
    const auto Undecodable_Image = [&](undecodable::code Code) {
        if (Edits_Only)
            IsUndecodable = true;
        else
            Undecodable(Code);
    };
    uint32_t OffsetToData = Get_X4();
    OffsetToData_IsIncoherent = false;
    if (!OffsetToData || OffsetToData == (uint32_t)-1)
    {
        // Not set: with only 1 image element its data is at the offset to image data of the file (non-conforming, see ConformanceCheck), if this one is in the file after the generic header
        OffsetToData = OffsetToImageData;
        if (NumberOfElements != 1 || OffsetToData < 1664 || OffsetToData > Buffer.Size())
            Undecodable_Image(undecodable::OffsetToData);
    }
    else
    {
        // FFmpeg specific, it prioritizes OffsetToImageData over OffsetToData: same at the encoding only if the output is checked, and at the decoding. TODO: remove this limitation when future internal encoder is used
        if (OffsetToImageData != OffsetToData && (Actions[Action_Check] || Actions[Action_AcceptTruncated]))
        {
            OffsetToData = OffsetToImageData;
            OffsetToData_IsIncoherent = true;
        }
        if (OffsetToData < 1664 || OffsetToData > Buffer.Size())
            Undecodable_Image(undecodable::OffsetToData);
        if (OffsetToImageData != OffsetToData)
            Unsupported(unsupported::OffsetToData_Incoherent);
    }
    if (Get_X4() != 0)
        Unsupported(unsupported::EolPadding);
    bool IsAltern = (Decoding_FromTexts(Descriptor, Info.BitDepth, Buffer.Data() + 160, Buffer.Data() + 1556) & Decoding_Altern) != 0;

    if (IndustryHeaderSize && InputInfo && (!Edits_Only || Buffer.Size() >= 1944)) // A file ending before is not an error if the files are only edited
    {
        Buffer_Offset = 1724;
        double FrameRate_Film = Get_XF4(); // Frame rate of original (frames/s) 
        Buffer_Offset = 1940;
        double FrameRate_Television = Get_XF4(); // Temporal sampling rate or frame rate (Hz)

        // Coherency of frame rate
        if (FrameRate_Film && FrameRate_Television && FrameRate_Film != FrameRate_Television)
            Unsupported(unsupported::FrameRate_Incoherent);

        // Availability of frame rate
        // We have lot of DPX files without frame rate info, using FFmpeg default (25 at the moment of writing)
        //if (!FrameRate_Film && !FrameRate_Television)
        //    Unsupported(unsupported::FrameRate_Unavailable);

        InputInfo->FrameRate = FrameRate_Film ? FrameRate_Film : FrameRate_Television;
    }

    // Supported?
    for (const auto& DPX_Tested_Item : DPX_Tested)
    {
        if (DPX_Tested_Item.Test == Info)
        {
            Flavor = (decltype(Flavor))(&DPX_Tested_Item - DPX_Tested);
            break;
        }
    }
    if (Flavor == (decltype(Flavor))-1)
    {
        for (const auto& DPX_Also_Item : DPX_Also)
        {
            if (DPX_Also_Item.Test == Info)
            {
                Flavor = (decltype(Flavor))DPX_Also_Item.Flavor;
                break;
            }
        }
    }
    if (Flavor == (decltype(Flavor))-1)
        Unsupported(unsupported::Flavor);
    else
    {
        if (Orientation == 2 && !(DPX_Tested[Flavor].Info.Flags & VFlip))
            Unsupported(unsupported::Orientation);
        if (IsAltern && !(DPX_Tested[Flavor].Info.Flags & Altern))
            Unsupported(unsupported::Altern);
    }
    if (HasErrors() || IsUndecodable)
    {
        if (!HasBufferOverflow())
            Edit(); // The header is known
        return;
    }
    if (Flavor == (decltype(Flavor))-1)
    {
        // Not reported as unsupported if not encoding (e.g. --info), the size of the image data is not known
        if (Actions[Action_Conch])
            ConformanceCheck();
        Edit();
        return;
    }

    // Line ending inside a block, any slice count is suitable as the decoder merges the data of a DPX block in several slices
    size_t Slice_Multiplier = PixelsPerBlock((flavor)Flavor);
    if (Width % Slice_Multiplier && !(DPX_Tested[Flavor].Info.Flags & IncompleteBlock))
        Unsupported(unsupported::PixelBoundaries);

    // Computing OffsetAfterData
    size_t OffsetAfterData = OffsetToData;
    size_t ContentSize_Multiplier = BytesPerBlock((flavor)Flavor);
    if (MayHavePaddingBits((flavor)Flavor))
    {
        if (IsAltern)
        {
            auto BlockCountPerLine = (Width * Height + Slice_Multiplier - 1) / PixelsPerBlock((flavor)Flavor);
            OffsetAfterData += BlockCountPerLine * ContentSize_Multiplier;
        }
        else
        {
            auto BlockCountPerLine = (Width + Slice_Multiplier - 1) / PixelsPerBlock((flavor)Flavor);
            OffsetAfterData += BlockCountPerLine * ContentSize_Multiplier * Height;

            // Line not ending on a 32-bit boundary (RGB 12-bit FilledA with an odd width), only lines without padding are supported
            // FFmpeg expects padded lines if the file is big enough for them, whatever is the data after the lines
            auto LineRemaining = BlockCountPerLine * ContentSize_Multiplier % 4;
            if (LineRemaining && !Actions[Action_AcceptTruncated] && OffsetAfterData + (4 - LineRemaining) * Height <= Buffer.Size())
                Unsupported(unsupported::EolPadding);
        }
    }
    else
    {
        size_t BitsPerLine = Width * Colorspace2Count(DPX_Tested[(uint8_t)Flavor].Test.ColorSpace) * DPX_Tested[(uint8_t)Flavor].Test.BitDepth;
        auto WidthPadding = BitsPerLine % 32;
        if (WidthPadding)
            BitsPerLine += 32 - WidthPadding;
        OffsetAfterData += BitsPerLine / 8 * Height;
    }
    if (OffsetAfterData > Buffer.Size())
    {
        if (!Actions[Action_AcceptTruncated])
            Undecodable_Image(undecodable::DataSize);
    }

    // Can we compress?
    if (!HasErrors() && !IsUndecodable)
        SetSupported();

    // Addition settings
    if (Orientation == 2)
        Flavor |= (uint64_t)1 << (int)feature::VFlip;
    if (IsAltern)
        Flavor |= (uint64_t)1 << (int)feature::Altern;

    // Testing padding bits
    if (IsSupported() && !Actions[Action_AcceptTruncated] && Actions[Action_CheckPadding] && RAWcooked)
    {
        bool HasPaddingBitsNotZero = false;
        size_t i, EOL_i;
        size_t Step, EOL_Step;
        uint32_t Mask, EOL_Mask;
        if (DPX_Tested[(uint8_t)Flavor].Test.Packing == packing::Packed)
        {
            auto UsedBits = Width * Info.BitDepth * Colorspace2Count(Info.ColorSpace);
            size_t RemainingPaddingBits = UsedBits % 32;
            if (RemainingPaddingBits)
            {
                // End of line
                size_t BytesPerLineMinus4 = (UsedBits / 32) * 4;
                i = EOL_i = OffsetToData + BytesPerLineMinus4;
                Step = EOL_Step = BytesPerLineMinus4 + 4;
                if (Info.BitDepth % 8)
                    EOL_Mask = ((uint32_t)-1) << RemainingPaddingBits;
                else
                    EOL_Mask = ((uint32_t)-1) >> RemainingPaddingBits; // Components are in the order of the bytes, padding is the last bytes
            }
            else
                i = OffsetAfterData; // No padding
        }
        else // Filled
        {
            // End of 32-bit packets
            bool IsFilledB = Info.Packing == packing::FilledB;
            i = OffsetToData;
            Step = Info.BitDepth == 10 ? 4 : 2;
            if (IsBigEndian ^ IsFilledB)
                i += Step - 1;
            Mask = Info.BitDepth == 10 ? 0x3 : 0xF;
            if (IsFilledB)
                Mask <<= Info.BitDepth == 10 ? 6 : 4;

            // End of line
            if ((flavor)Flavor == flavor::Raw_Y_10_FilledA_BE || (flavor)Flavor == flavor::Raw_Y_10_FilledB_BE)
            {
                size_t EOL_RemainingPaddingBits;
                if (IsAltern)
                    EOL_RemainingPaddingBits = (Width * Height) % 3;
                else
                    EOL_RemainingPaddingBits = Width % 3;

                if (EOL_RemainingPaddingBits)
                {
                    if (IsAltern)
                    {
                        EOL_i = OffsetAfterData - 4;
                        EOL_Step = 4;
                    }
                    else
                    {
                        size_t BytesPerLineMinus4 = (Width / 3) * 4;
                        EOL_i = OffsetToData + BytesPerLineMinus4;
                        EOL_Step = BytesPerLineMinus4 + 4;
                    }
                    EOL_RemainingPaddingBits *= 10;
                    if ((flavor)Flavor == flavor::Raw_Y_10_FilledA_BE)
                        EOL_RemainingPaddingBits += 2;
                    EOL_Mask = ((uint32_t)-1) << EOL_RemainingPaddingBits;
                    if ((flavor)Flavor == flavor::Raw_Y_10_FilledA_BE)
                        EOL_Mask |= 0x3;
                }
                else
                    EOL_i = OffsetAfterData; // No end of line padding
            }
            else
                EOL_i = OffsetAfterData; // No end of line padding
        }

        // Test
        if (DPX_Tested[(uint8_t)Flavor].Test.Packing != packing::Packed && EOL_i >= OffsetAfterData)
        {
            // Padding bits at the same position in each group of Step bytes, tested and copied 8 bytes at a time
            auto Data = Buffer.Data() + OffsetToData;
            auto Size = OffsetAfterData - OffsetToData;
            auto Pos = i - OffsetToData;
            auto First = Padding_Find(Data, 0, Size, Step, Pos, (uint8_t)Mask);
            if (First < Size)
            {
                // Non-zero padding bit found, storing data
                HasPaddingBitsNotZero = true;
                if (Size > In.Size())  // Reuse old buffer if any and big enough
                {
                    In.Create(Size);
                    In_FirstNonZero = 0;
                }
                auto Begin = min(First, In_FirstNonZero) / Step * Step; // Bytes before In_FirstNonZero are zero
                Padding_Copy(In.Data(), Data, Begin, Size, Step, Pos, (uint8_t)Mask);
                In_FirstNonZero = First;
            }
            i = OffsetAfterData; // Done
        }
        for (; i < OffsetAfterData; i += Step)
        {
            if (i >= EOL_i)
            {
                if (ntoh(*((const uint32_t*)(Buffer.Data() + EOL_i))) & EOL_Mask)
                    break;
                EOL_i += EOL_Step;
            }
            else if (Buffer[i] & Mask)
                break;
        }
        if (i < OffsetAfterData)
        {
            // Non-zero padding bit found, storing data
            HasPaddingBitsNotZero = true;
            auto Temp_Size = OffsetAfterData - OffsetToData;
            if (Temp_Size > In.Size())  // Reuse old buffer if any and big enough
            {
                In.Create(Temp_Size);
                In_FirstNonZero = 0;
            }
            auto In_FirstNonZero_New = min(i, EOL_i);
            memset(In.Data() + In_FirstNonZero, 0x00, Temp_Size - In_FirstNonZero);
            In_FirstNonZero = In_FirstNonZero_New - OffsetToData;
            for (; i < OffsetAfterData; i += Step)
            {
                if (i >= EOL_i)
                {
                    *((uint32_t*)(In.Data() + EOL_i - OffsetToData)) = hton(ntoh(*((const uint32_t*)(Buffer.Data() + EOL_i))) & EOL_Mask);
                    EOL_i += EOL_Step;
                }
                else
                    In[i - OffsetToData] = Buffer[i] & Mask;
            }
        }
        if (!HasPaddingBitsNotZero)
            In.Clear();
    }

    // Write RAWcooked file
    if (RAWcooked)
    {
        parse_params Params;
        if (IsSupported())
        {
            Params.BeforeData = Buffer.Data();
            Params.BeforeData_Size = OffsetToData;
            Params.AfterData = Buffer.Data() + OffsetAfterData;
            Params.AfterData_Size = Buffer.Size() - OffsetAfterData;
            Params.InData = In.Data();
            Params.InData_Size = In.Size();
        }
        ParseRAWcooked(Params);
    }

    if (Actions[Action_Conch])
        ConformanceCheck();

    Edit();
}

//---------------------------------------------------------------------------
void dpx::BufferOverflow()
{
    Undecodable(undecodable::BufferOverflow);
}

//---------------------------------------------------------------------------
void dpx::ConformanceCheck()
{
    Buffer_Offset = 4;
    uint32_t OffsetToImageData = Get_X4();
    if (OffsetToImageData < 1664 || OffsetToImageData > Buffer.Size())
        Invalid(invalid::OffsetToImageData);
    uint64_t VersionNumberBig = Get_B4();
    switch (VersionNumberBig)
    {
    case 0x00000000LL:
    case 0x76312E30LL:
    case 0x76322E30LL:
        Invalid(invalid::VersionNumber);
    default:;
    }
    Buffer_Offset = 16;
    uint32_t TotalImageFileSize = Get_X4();
    if (!TotalImageFileSize_IsValid(TotalImageFileSize, FileSize))
        Invalid(invalid::TotalImageFileSize);
    uint32_t DittoKey = Get_X4();
    if (DittoKey > 1 && DittoKey != (uint32_t)-1)
        Invalid(invalid::DittoKey);
    Buffer_Offset = 770;
    uint16_t NumberOfElements = Get_X2();
    if (!NumberOfElements_IsValid(NumberOfElements))
    {
        Invalid(invalid::NumberOfElements);
        if (NumberOfElements)
            NumberOfElements = 8; // File has an issue, testing only the first 8 elements
    }
    if (Buffer_Offset + 72 * NumberOfElements > Buffer.Size())
        NumberOfElements = (uint16_t)((Buffer.Size() - Buffer_Offset) / 72); // File has an issue, testing element which can fit in file size
    Buffer_Offset = 804;
    bool HasEncoding = false;
    for (uint16_t i = 0; i < NumberOfElements; i++)
    {
        uint16_t Packing = Get_X2();
        if (!Packing_IsValid(Packing))
            Invalid(invalid::Packing);
        uint16_t Encoding = Get_X2();
        if (!HasEncoding && Encoding)
            HasEncoding = true;
        uint32_t OffsetToData = Get_X4();
        if (!i && (!OffsetToData || OffsetToData == (uint32_t)-1))
            Invalid(invalid::OffsetToData); // Not set, the offset to image data of the file is used if there is only 1 image element
        else if (OffsetToData < 1664 || OffsetToData > Buffer.Size())
        {
            if (i) // if EOL_i == 0, already signaled in the common parsing
                Undecodable(undecodable::OffsetToData);
        }
        else if (OffsetToData < OffsetToImageData)
            Invalid(invalid::OffsetToImageData);
        Buffer_Offset += 68; // Next element
    }

    // Handle "same as the previous frame" content
    if (HeaderCopy)
    {
        // Size
        size_t HeaderCopy_Size = HeaderCopy_Info & 0xFFF;
        HeaderCopy_Size++;

        // Adapt previous frame content from new frame content
        uint32_t* HeaderCopy32 = (uint32_t*)HeaderCopy;
        const uint32_t* Buffer32 = (const uint32_t*)Buffer.Data();
        memmove(HeaderCopy + 36, Buffer.Data() + 36, 160 - 36); // Image filename + Creation date/time: yyyy:mm:dd:hh:mm:ssLTZ
        memmove(HeaderCopy + 1432, Buffer.Data() + 1432, 1556 - 1432); // Source image filename + Source image date/time: yyyy:mm:dd:hh:mm:ssLTZ
        if (Buffer.Size() >= 2048)
        {
            HeaderCopy32[1676 / 4] = Buffer32[1676 / 4]; // Count
            HeaderCopy32[1712 / 4] = Buffer32[1712 / 4]; // Frame position in sequence
            HeaderCopy32[1920 / 4] = Buffer32[1920 / 4]; // SMPTE time code
            HeaderCopy[1929] = Buffer[1929]; // Field number
        }

        // Compare
        if (memcmp(HeaderCopy, Buffer.Data(), HeaderCopy_Size))
            Invalid(invalid::DittoKey_NotSame);
    }
    else if (DittoKey == 0 && Buffer.Size() >= 1664)
    {
        // Copy header content so we compare content in next frames
        HeaderCopy_Info = OffsetToImageData;
        if (HeaderCopy_Info < 1664)
            HeaderCopy_Info = 1664; // Do not trust OffsetToImageData
        if (HeaderCopy_Info > 2048)
            HeaderCopy_Info = 2048; // Do not compare user data
        HeaderCopy = new uint8_t[2048];
        memmove(HeaderCopy, Buffer.Data(), HeaderCopy_Info);
        HeaderCopy_Info--;
        HeaderCopy_Info |= (HasEncoding ? 1 : 0) << 12;
    }
}

//---------------------------------------------------------------------------
// End of the header in the buffer: not after the end of the file or of what is read from it, nor in the image data, 0 if it is not a DPX file
// Start of the image data not known (see Data_Start()): only the generic header is surely header
// Endianness and offsets to the image data are read from the buffer, not from what the parsing kept (the file may be rejected)
static size_t Header_End(const buffer_view& Buffer, filemap* FileMap)
{
    const auto Data = Buffer.Data();
    size_t End = Buffer.Size();
    if (End && FileMap)
        End = min(End, FileMap->Readable_End());
    bool File_IsBigEndian;
    if (End >= 8 && !memcmp(Data, "SDPX", 4))
        File_IsBigEndian = true;
    else if (End >= 8 && !memcmp(Data, "XPDS", 4))
        File_IsBigEndian = false;
    else
        return 0;
    if (End < Generic_Size)
        return End;
    const auto Start = Data_Start(Data, Buffer.Size(), File_IsBigEndian);
    return min(End, (size_t)(Start ? Start : Generic_Size));
}

//---------------------------------------------------------------------------
// Change of the user defined header of a file (user identification, then user defined data)
struct dpx_userdefined
{
    bool                        HasChange = false;
    bool                        Rewrite = false;        // The image data is moved: the file is written again, else the bytes are changed in place
    bool                        IsBigEndian = false;
    uint32_t                    Offset_Old = 0;         // Offset to image data
    uint32_t                    Offset_New = 0;
    uint32_t                    Size_New = 0;           // User-defined header length
    string                      Content;                // New content from the beginning of the user defined header, with its padding
    vector<uint8_t>             Head;                   // Bytes of the file the plan is computed from: generic and industry specific headers (what the file has of them), then the user defined header
    bool                        Extend = false;         // The header ends before the user defined header, the standard header (2048 bytes) is created
    vector<pair<unsigned, const buffer*>> Fields;       // Other edits, written in the new header if the file is written again
};

//---------------------------------------------------------------------------
static string UserDefined_SizeText(uint64_t Size)
{
    static const char* const Units[] = { "bytes", "KiB", "MiB", "GiB", "TiB" };
    size_t Unit = 0;
    auto Value = (double)Size;
    for (; Value >= 1024 && Unit < 4; Unit++)
        Value /= 1024;
    char Text[32];
    snprintf(Text, sizeof(Text), Unit ? "%.1f %s" : "%.0f %s", Value, Units[Unit]);
    return Text;
}

//---------------------------------------------------------------------------
bool dpx::Edit_UserDefined_Prepare(dpx_userdefined& Plan)
{
    if (Edits_UserDefined.empty() && !Plan.Extend)
        return false;
    const auto Fail = [&](undecodable::code Code) {
        Undecodable(Code);
        if (Errors)
            Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)Code, FileName); // Listed after the message, the files which are not edited
        return true;
    };

    // Values for this file
    string Values[2];
    bool HasValue[2] = { false, false };
    for (const auto& Edit : Edits_UserDefined) {
        const auto IsData = Edit.first != UserDefined_Offset;
        const auto HasVariable = Edit_HasVariable(Edit.second);
        auto Value = HasVariable ? Edit_Variables(Edit.second) : Edit.second;
        if (Value.size() > (IsData ? UserDefined_Data_MaxSize : UserDefined_Id_Size) || !UserDefined_IsText(Value))
            return Fail(undecodable::EditValue);
        if (HasVariable && Edits_RuleSets) {
            metadata_rule Rule;
            rule_file File;
            const auto Name_Pos = FileName.find_last_of("/\\");
            File.Name = FileName.c_str() + (Name_Pos == string::npos ? 0 : Name_Pos + 1); // Without directory
            if (FileMap)
                File.Size = FileMap->Size();
            if (CheckRule(IsData ? "User defined data" : "User identification", IsData ? Edit_Escape(Value) : Value, Edits_RuleSets, Rule, &File))
                return Fail(undecodable::EditRule);
        }
        Values[IsData] = std::move(Value);
        HasValue[IsData] = true;
    }

    // Header of the file: the user defined header is between the industry specific header and the image data
    if (!FileMap)
        return Fail(undecodable::Write);
    auto Data = Buffer.Data();
    auto End = min(Buffer.Size(), FileMap->Readable_End());
    if (End < Generic_Size || (memcmp(Data, "SDPX", 4) && memcmp(Data, "XPDS", 4)))
        return Fail(undecodable::EditNotInHeader);

    // From a copy of the header, each byte is read once: a file is not written again if another program changed these bytes meanwhile (see Edit_UserDefined_Apply())
    auto& Head = Plan.Head;
    Head.assign(Data, Data + min(End, (size_t)UserDefined_Offset));
    if (memcmp(Head.data(), "SDPX", 4) && memcmp(Head.data(), "XPDS", 4))
        return Fail(undecodable::EditNotInHeader);
    Plan.IsBigEndian = !memcmp(Head.data(), "SDPX", 4);
    const auto Get4 = [&](size_t Offset) {
        return (uint32_t)Metadata_Unsigned(Head.data() + Offset, 4, Plan.IsBigEndian);
    };
    const uint64_t File_Size = FileMap->Size();
    Plan.Offset_Old = Get4(4);
    const auto Start = Data_Start(Head.data(), File_Size, Plan.IsBigEndian);
    if (!Start || Start != Plan.Offset_Old)
        return Fail(undecodable::EditNotInHeader); // The offset to image data of the file is not plausible, or an image element has a plausible offset before it: the end of the header is not sure
    const auto IsNotBefore = [&](size_t Offset, unsigned Begin) {
        // Part of the header whose length is in the file, if it is set: it must end before the image data
        const auto Size = Get4(Offset);
        return Size && Size != (uint32_t)-1 && (uint64_t)Begin + Size > Plan.Offset_Old;
    };
    if (IsNotBefore(28, Generic_Size) || IsNotBefore(32, UserDefined_Offset))
        return Fail(undecodable::EditNotInHeader); // A part of the header would be handled as image data
    if (Plan.Offset_Old < UserDefined_Offset) {
        if (Plan.Offset_Old > End)
            return Fail(undecodable::EditNotInHeader);
        Plan.Extend = true; // No industry specific header or a part of it only, no user defined header
    }
    else
        Plan.Extend = false; // Room for the fields
    const auto Room = Plan.Extend ? 0 : Plan.Offset_Old - UserDefined_Offset;
    const auto Size_Field = Get4(32);
    const auto Size_Old = Size_Field != (uint32_t)-1 && Size_Field <= Room ? Size_Field : 0; // 0 if there is none
    if (!Plan.Extend && (size_t)UserDefined_Offset + Size_Old > End) {
        // Only the generic and industry specific headers may be in the buffer (nothing to read if the file has no user defined header, it may be smaller)
        FileMap->Header_Extend((size_t)UserDefined_Offset + Size_Old);
        Buffer = *FileMap; // The content may be in another buffer, the previous one is no more used whatever the result
        Data = Buffer.Data();
        End = min(Buffer.Size(), FileMap->Readable_End());
        if ((size_t)UserDefined_Offset + Size_Old > End)
            return Fail(undecodable::BufferOverflow);
    }
    if (!Plan.Extend) {
        if (Head.size() < UserDefined_Offset)
            return Fail(undecodable::BufferOverflow);
        Head.insert(Head.end(), Data + UserDefined_Offset, Data + UserDefined_Offset + Size_Old);
    }

    // New content, a field which is not edited is kept
    // User defined header smaller than the user identification: its bytes are the beginning of the user identification, and it keeps its length if nothing is added
    auto& Content = Plan.Content;
    Content.assign(UserDefined_Id_Size, '\0');
    if (HasValue[0])
        memcpy(&Content[0], Values[0].data(), Values[0].size());
    else if (Size_Old)
        memcpy(&Content[0], Head.data() + UserDefined_Offset, min(Size_Old, UserDefined_Id_Size));
    if (HasValue[1])
        Content += Values[1];
    else if (Size_Old > UserDefined_Id_Size)
        Content.append((const char*)Head.data() + UserDefined_Offset + UserDefined_Id_Size, Size_Old - UserDefined_Id_Size);
    if (!HasValue[0] && Size_Old < UserDefined_Id_Size && Content.size() == UserDefined_Id_Size)
        Content.resize(Size_Old);
    if (Content.find_first_not_of(string("\0\xFF", 2)) == string::npos)
        Content.clear(); // No identification and no data: no user defined header

    // In place if there is room for it, else the image data is moved; a smaller or removed user defined header does not move the image data, the freed bytes are zeros
    Plan.Offset_New = Plan.Offset_Old;
    if (Content.empty() && !Plan.Extend) {
        Content.assign(Size_Old, '\0');
        Plan.Size_New = Size_Old ? 0 : Size_Field;
    }
    else if (!Plan.Extend && Content.size() <= Room) {
        Plan.Size_New = (uint32_t)Content.size();
        if (Content.size() < Size_Old)
            Content.resize(Size_Old);
    }
    else {
        // The image data stays on a boundary of the same order (e.g. a sector of the storage)
        uint32_t Alignment = Plan.Offset_Old & (~Plan.Offset_Old + 1);
        if (Alignment > 4096)
            Alignment = 4096;
        const auto Offset_New = ((uint64_t)UserDefined_Offset + Content.size() + Alignment - 1) / Alignment * Alignment;
        if (Offset_New >= (uint32_t)-1)
            return Fail(undecodable::EditValue); // Not a value of the offset to image data
        Plan.Rewrite = true;
        Plan.Offset_New = (uint32_t)Offset_New;
        Plan.Size_New = Content.empty() ? (Size_Field == (uint32_t)-1 ? Size_Field : 0) : (uint32_t)Content.size();
        Content.resize(Plan.Offset_New - UserDefined_Offset); // Padding, not in the size of the user defined header
    }

    // Bytes between the user defined header and the image data are not declared: overwritten (in place) or removed (image data moved) only if they are padding, all 0x00 or all 0xFF
    if (!Plan.Extend) {
        const size_t Gap_Begin = (size_t)UserDefined_Offset + Size_Old;
        const size_t Gap_End = Plan.Rewrite ? (size_t)Plan.Offset_Old : max(Gap_Begin, (size_t)UserDefined_Offset + Content.size());
        if (Gap_End > Gap_Begin) {
            if (Gap_End > End) {
                FileMap->Header_Extend(Gap_End);
                Buffer = *FileMap;
                Data = Buffer.Data();
                End = min(Buffer.Size(), FileMap->Readable_End());
                if (Gap_End > End)
                    return Fail(undecodable::BufferOverflow);
            }
            const auto Gap = Data + Gap_Begin;
            const auto Gap_Last = Data + Gap_End;
            if ((*Gap && *Gap != 0xFF) || find_if(Gap, Gap_Last, [&](uint8_t Value) { return Value != *Gap; }) != Gap_Last)
                return Fail(undecodable::EditUndeclared);
        }
    }

    if (!Plan.Rewrite) {
        // The part to change is in the buffer
        const auto Content_End = (size_t)UserDefined_Offset + Content.size();
        if (Content_End > End) {
            FileMap->Header_Extend(Content_End);
            Buffer = *FileMap;
            Data = Buffer.Data();
            End = min(Buffer.Size(), FileMap->Readable_End());
            if (Content_End > End)
                return Fail(undecodable::BufferOverflow);
        }
        Plan.HasChange = Plan.Size_New != Size_Field || memcmp(Data + UserDefined_Offset, Content.data(), Content.size());
        return false;
    }

    // The files are written again: it may be long, the user decides
    if (!FilePath)
        return Fail(undecodable::Write);
    if (Edits_Rewrite) {
        // One question for all files, from the first file which needs it
        lock_guard<mutex> Lock(Edits_Rewrite->Mutex);
        if (!Edits_Rewrite->Answer) {
            Edits_Rewrite->Answer = 1;
            if (Edits_Rewrite->Question) {
                string Question = Edits_UserDefined.empty() ? "Edit: " : "User defined data: ";
                if (Track_FileCount > 1)
                    Question += "the header of the files has no room for it, up to " + to_string(Track_FileCount) + " files are written again with their image data (about " + UserDefined_SizeText(File_Size * Track_FileCount) + ")";
                else
                    Question += "the header of the file has no room for it, the file is written again with its image data (" + UserDefined_SizeText(File_Size) + ")";
                Question += ". Continue?";
                if (!Edits_Rewrite->Question(Question))
                    Edits_Rewrite->Answer = 2;
            }
        }
        if (Edits_Rewrite->Answer == 2)
            return Fail(undecodable::EditRewrite);
    }
    Plan.HasChange = true;
    return false;
}

//---------------------------------------------------------------------------
bool dpx::Edit_UserDefined_Apply(const dpx_userdefined& Plan)
{
    if (!Plan.HasChange)
        return false;
    const auto Put4 = [&](uint8_t* Data, uint32_t Value) {
        for (unsigned i = 0; i < 4; i++)
            Data[Plan.IsBigEndian ? 3 - i : i] = (uint8_t)(Value >> (8 * i));
    };

    if (!Plan.Rewrite) {
        // In place, the user defined header is not bigger than the room for it
        // The length after the content, and one write for both (with the bytes between them, as they are in the file): not a length without its content if a write fails
        const auto Data = const_cast<uint8_t*>(Buffer.Data());
        memcpy(Data + UserDefined_Offset, Plan.Content.data(), Plan.Content.size());
        Put4(Data + 32, Plan.Size_New);
        if (FileMap->Write(32, Plan.Content.empty() ? 36 : UserDefined_Offset + Plan.Content.size())) {
            Undecodable(undecodable::Write);
            return false;
        }
        return true;
    }

    // New file next to the file: the header with the new user defined header, then the image data as it is
    // What must be known about a file (e.g. it is not restored) is said also when the program is terminated at the end of its write (termination asked by the user)
    file_critical_hold Hold;
    const auto Fail_Code = [&](undecodable::code Code) {
        Undecodable(Code);
        if (Errors)
            Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)Code, FileName); // Listed after the message, the files which are not edited
        Hold.Message(string("\nError: undecodable ") + ParserName(ParserCode) + ' ' + undecodable::MessageText[Code] + ".\n       " + *FilePath + '\n');
        return false;
    };
    const auto Fail = [&]() {
        return Fail_Code(undecodable::Write);
    };
    const auto IsStopped = [&]() {
        // Stop requested: a file which is not yet changed is left as it is
        if (!Edits_Rewrite || !Edits_Rewrite->IsStopped || !Edits_Rewrite->IsStopped())
            return false;
        Edit_IsStopped = true;
        return true;
    };
    const auto BackupLeft = [&](const string& Name) {
        // The file is complete: only a warning
        Edit_Moved.BackupLeft = Name;
        if (Edits_Rewrite && Edits_Rewrite->BackupLeft)
            Edits_Rewrite->BackupLeft(Name);
        Hold.Message("\nWarning: backup file of an edit which could not be deleted, the file itself is complete: delete this backup file.\n       " + Name + '\n');
    };

    // The file is not written if another program changed it since it was read: size and modification time (read before the image data), and bytes of the header
    auto State = FileMap->State();
    const size_t File_Size = FileMap->Size();
    const auto Image_Size = File_Size - Plan.Offset_Old;
    const auto Delta = (int64_t)Plan.Offset_New - (int64_t)Plan.Offset_Old;
    vector<uint8_t> Header(Plan.Offset_New);
    const auto Length = [&](size_t Offset, size_t Size_Min, uint32_t Value) {
        const auto Old = (uint32_t)Metadata_Unsigned(Header.data() + Offset, 4, Plan.IsBigEndian);
        if (Old == (uint32_t)-1 || Old < Size_Min)
            Put4(Header.data() + Offset, Value);
    };
    if (Plan.Extend) {
        // Standard header: the missing part has the values "not set" of the standard
        memcpy(Header.data(), Plan.Head.data(), Plan.Offset_Old);
        memset(Header.data() + Plan.Offset_Old, 0xFF, UserDefined_Offset - Plan.Offset_Old);
        Length(24, Generic_Size, Generic_Size);
        Length(28, UserDefined_Offset - Generic_Size, UserDefined_Offset - Generic_Size);
    }
    else
        memcpy(Header.data(), Plan.Head.data(), UserDefined_Offset);
    size_t Industry_End = 0; // End of the edited fields of the industry specific header, its length covers them as when the fields are written in the file
    for (const auto& Field : Plan.Fields) {
        memcpy(Header.data() + Field.first, Field.second->Data(), Field.second->Size());
        if (Field.first >= Generic_Size)
            Industry_End = max(Industry_End, Field.first + Field.second->Size());
    }
    if (Industry_End)
        Length(28, Industry_End - Generic_Size, UserDefined_Offset - Generic_Size);
    if (!Plan.Content.empty())
        memcpy(Header.data() + UserDefined_Offset, Plan.Content.data(), Plan.Content.size());
    const auto Shift4 = [&](size_t Offset) {
        // Size of the file and offsets to data of the image elements: moved as the image data, 0 if the new value does not fit in the field (all bits set may be read as a value)
        // Kept if not set or before the image data (not a place in the image data, the value is wrong)
        const auto Value = (uint32_t)Metadata_Unsigned(Header.data() + Offset, 4, Plan.IsBigEndian);
        if (Value == (uint32_t)-1 || Value < Plan.Offset_Old)
            return;
        const auto Value_New = (int64_t)Value + Delta;
        Put4(Header.data() + Offset, Value_New < (int64_t)(uint32_t)-1 ? (uint32_t)Value_New : 0);
    };
    Put4(Header.data() + 4, Plan.Offset_New);
    Shift4(16);
    Put4(Header.data() + 32, Plan.Size_New);
    const auto ElementCount = ImageElement_Count(Metadata_Unsigned(Header.data() + 770, 2, Plan.IsBigEndian));
    for (unsigned i = 0; i < ElementCount; i++)
        Shift4(ImageElement_Offset + ImageElement_Size * i + 28);

    // Header of the file as it must still be when the file is written: the bytes the new header is built from, then the rest up to the image data (not kept)
    vector<uint8_t> Head_Old(Plan.Head.begin(), Plan.Head.begin() + min(Plan.Head.size(), (size_t)Plan.Offset_Old));
    if (Head_Old.size() < Plan.Offset_Old) {
        FileMap->Header_Extend(Plan.Offset_Old);
        Buffer = *FileMap;
        const auto End = min(min(Buffer.Size(), FileMap->Readable_End()), (size_t)Plan.Offset_Old);
        if (End > Head_Old.size())
            Head_Old.insert(Head_Old.end(), Buffer.Data() + Head_Old.size(), Buffer.Data() + End);
    }
    State.Bytes = Head_Old.data();
    State.Bytes_Size = Head_Old.size();

    // A symbolic link is resolved: the file it points to is written again, the link is kept
    string Target;
    auto IsInPlace = false;
    switch (File_Replace_Check(*FilePath, &Target)) {
        case 0:
            break;
        case 1:
            return Fail_Code(undecodable::EditLink);
        case 2: // A replace would split the file from its other names
            IsInPlace = true;
            break;
        case 4:
            return Fail_Code(undecodable::EditLinkTarget);
        default:
            return Fail();
    }
    const auto Temp = Target + File_Suffix_Temp;
    const auto Original = Target + File_Suffix_Original;
    const auto InUse = Edits_Rewrite ? Edits_Rewrite->InUse : file_inuse(); // File used by another program: it may be tried again
    const auto Reopen = [&]() {
        // The new file is the parsed file
        if (FileMap->Open_ReadMode(*FilePath, 0, {}, {}, {}, true))
            FileMap->Open_ReadMode(*FilePath);
        Buffer = *FileMap;
        FileSize = Buffer.Size();
    };

    if (IsInPlace) {
        // Several names: the file is written again in place, once for all its names, after it is closed (it is not written while it is open, whatever the name)
        // Its backup (first the temporary file) restores it if something fails, it is kept if even this fails
        rewrite_file Content;
        Content.Head = Header.data();
        Content.Head_Size = Header.size();
        Content.Tail_Offset = Plan.Offset_Old;
        Content.File_Size = File_Size;
        Content.State = State;
        Content.Rewrites = FileMap->Rewrites();
        Content.Run = Edits_Rewrite ? Edits_Rewrite->Run : 0;
        if (Edits_Rewrite)
            Content.IsStopped = Edits_Rewrite->IsStopped;
        FileMap->Close();
        Buffer = *FileMap;
        rewrite_info Info;
        const auto Result = File_Rewrite(Target, Temp, Original, Content, Info, InUse, &Hold);
        Edit_Moved.IsChecked = Info.IsChecked;
        Edit_Moved.Crc_Before = Info.Crc_Before;
        Edit_Moved.Crc_After = Info.Crc_After;
        Edit_Moved.IsMoved = Result == rewrite::Done || Result == rewrite::Same; // Same: already done through another name
        if (Info.IsBackupLeft)
            BackupLeft(Original);
        Reopen();
        switch (Result) {
            case rewrite::Done:
            case rewrite::Same:
                return false;
            case rewrite::Stopped:
                Edit_IsStopped = true;
                return false;
            case rewrite::OtherValue:
                return Fail_Code(undecodable::EditLinkValue);
            case rewrite::Changed:
                return Fail_Code(undecodable::EditChanged);
            case rewrite::Interrupted:
                return Fail_Code(undecodable::EditInterrupted); // The file map is the one of the half written file
            case rewrite::BackupThere:
                return Fail_Code(undecodable::EditOrigThere); // Also for the target of a link
            case rewrite::TempThere:
                return Fail_Code(undecodable::EditTempThere); // Not from this run, it is kept
            case rewrite::NoBackup:
                return Fail_Code(undecodable::EditTemp);
            case rewrite::Checksum:
                return Fail_Code(undecodable::EditChecksum);
            case rewrite::NotRestored:
                return Fail_Code(undecodable::EditBackup);
            case rewrite::Failed:
                return Fail_Code(undecodable::EditLinkFailed);
            default:
                return Fail();
        }
    }

    // Image data from the memory map of the file if there is one, else from another one
    filemap Source;
    const uint8_t* Image = nullptr;
    if (Buffer.Size() >= File_Size && FileMap->Readable_End() >= File_Size)
        Image = Buffer.Data() + Plan.Offset_Old;
    else if (!Source.Open_ReadMode(*FilePath) && Source.Size() == File_Size)
        Image = Source.Data() + Plan.Offset_Old;
    if (!Image)
        return Fail();
    static const size_t Chunk = 16 * 1024 * 1024;
    auto IsWritten = false;
    if (IsStopped())
        return false;
    {
        file Out;
        const auto Out_Result = Out.Open_WriteMode(string(), Temp, true, false, nullptr, true, true); // Its permissions are the ones of the file only when it replaces it
        if (Out_Result)
            return Fail_Code(Out_Result == file::Error_FileAlreadyExists ? undecodable::EditTempThere : undecodable::EditTemp); // A file with this name is not from this run, it is kept
        IsWritten = !Out.Write(Header.data(), Header.size());
        for (size_t Pos = 0; IsWritten && Pos < Image_Size && !IsStopped(); Pos += Chunk)
            IsWritten = !Out.Write(Image + Pos, min(Chunk, Image_Size - Pos));
        if (IsWritten && !Edit_IsStopped && Out.Flush()) // On the disk before it replaces the file
            IsWritten = false;
        if (Out.Close())
            IsWritten = false;
    }
    if (Edit_IsStopped || IsStopped()) {
        File_Delete(Temp); // The file itself is not changed
        return false;
    }

    // What is written is read back before it replaces the file: the header as it was built and the same image data (CRC-32C before and after)
    auto IsSameImage = true;
    if (IsWritten) {
        filemap Check;
        IsWritten = !Check.Open_ReadMode(Temp) && Check.Size() == Header.size() + Image_Size && !memcmp(Check.Data(), Header.data(), Header.size());
        if (IsWritten) {
            Edit_Moved.IsChecked = true;
            Edit_Moved.Crc_Before = CRC32C(Image, Image_Size);
            Edit_Moved.Crc_After = CRC32C(Check.Data() + Header.size(), Image_Size);
            IsSameImage = Edit_Moved.Crc_Before == Edit_Moved.Crc_After;
        }
    }
    if (!IsWritten || !IsSameImage) {
        File_Delete(Temp);
        if (IsSameImage)
            return Fail();
        return Fail_Code(undecodable::EditChecksum);
    }

    // The file is replaced in one step, after it is closed (a file which is open can not be replaced on Windows)
    Source.Close();
    FileMap->Close();
    Buffer = *FileMap;
    const auto Replace_Result = File_Replace(Temp, Target, State, InUse, &Hold, Edits_Rewrite ? Edits_Rewrite->IsStopped : function<bool()>());
    Edit_Moved.IsMoved = Replace_Result == file_replace::Done || Replace_Result == file_replace::DoneBackupLeft;
    if (!Edit_Moved.IsMoved && Replace_Result != file_replace::InBackup) // The file with the backup name: the edited copy is kept too
        File_Delete(Temp);
    if (Replace_Result == file_replace::DoneBackupLeft)
        BackupLeft(Target + File_Suffix_Backup);
    Reopen();
    switch (Replace_Result) {
        case file_replace::Done:
        case file_replace::DoneBackupLeft:
            return false;
        case file_replace::Stopped:
            Edit_IsStopped = true;
            return false;
        case file_replace::Changed:
            return Fail_Code(undecodable::EditChanged);
        case file_replace::BackupThere:
            return Fail_Code(undecodable::EditBak); // Not from this run, it is kept
        case file_replace::InBackup:
            return Fail_Code(undecodable::EditInBak);
        default:
            return Fail();
    }
}

//---------------------------------------------------------------------------
void dpx::Edit()
{
    Edit_Moved = {};
    Edit_IsDone = false;
    Edit_IsStopped = false;
    Edit_IsPossible = true;
    if (File_IsRewriteMark(Buffer.Data(), Buffer.Size()))
        return; // Half written file (see the parsing, the error is set there): nothing more is written in it, whatever the edit
    if (Edits.empty() && Edits_Variable.empty() && Edits_UserDefined.empty())
        return;
    if (Edits_Rewrite && Edits_Rewrite->IsStopped && Edits_Rewrite->IsStopped()) {
        Edit_IsStopped = true; // Stop requested: the edit of the file is not begun
        return;
    }

    // The errors of the edit apart from the ones of the parsing
    struct edit_errors {
        dpx& Parser;
        const bool HadErrors;
        edit_errors(dpx& Parser_) : Parser(Parser_), HadErrors(Parser_.HasErrors()) { Parser.Info.reset(Info_HasErrors); }
        ~edit_errors() {
            Parser.Edit_IsDone = !Parser.HasErrors() && !Parser.Edit_IsStopped;
            if (Parser.Edit_IsDone && Parser.Edits_Rewrite && Parser.Edits_Rewrite->Done)
                ++*Parser.Edits_Rewrite->Done;
            if (HadErrors)
                Parser.SetErrors();
        }
    } Edit_Errors(*this);
    const auto Fail = [&](undecodable::code Code) {
        Undecodable(Code);
        if (Errors)
            Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)Code, FileName); // Listed after the message, the files which are not edited
    };
    if (FileMap && !FileMap->IsWritable()) // Opened only for reading, it can not be written
        return Fail(undecodable::Write);

    // File having several names: one edit at a time whatever the name used, from the comparison of its content with the wanted content to the writes
    struct links_edit {
        filemap* const FileMap;
        const uint64_t Run;
        bool IsBegun;
        bool IsChanged;
        ~links_edit() { End(); }
        void End() { if (IsBegun) FileMap->Edit_End(Run, IsChanged); IsBegun = false; }
    } Links_Edit{ FileMap, Edits_Rewrite ? Edits_Rewrite->Run : 0, false, false };
    if (FileMap) {
        if (!FileMap->Edit_Begin())
            return Fail(undecodable::Write);
        Links_Edit.IsBegun = true;
    }

    // Numbers in the endianness of this file, the edits for the other endianness are created only when a file needs them (a sequence has usually one endianness)
    if (IsBigEndian != Edits_IsBigEndian && Edits_OtherEndianness.empty()) {
        Edits_OtherEndianness = Edits;
        for (auto& Edit : Edits_OtherEndianness) {
            for (const auto& EditInfo : EditList) {
                if (EditInfo.Offset == Edit.first) {
                    if (EditInfo.Type != Edit_S)
                        reverse(Edit.second.Data(), Edit.second.Data() + Edit.second.Size()); // Bytes of the number in reverse order
                    break;
                }
            }
        }
    }
    const auto& Edits_File = IsBigEndian == Edits_IsBigEndian ? Edits : Edits_OtherEndianness;

    // Values with variables: content of the fields for this file, nothing is written in the file if a value is not valid for it
    map<unsigned, buffer> Edits_PerFile;
    for (const auto& Edit : Edits_Variable) {
        const edit_list* EditInfo = nullptr;
        for (const auto& Item : EditList)
            if (Item.Offset == Edit.first)
                EditInfo = &Item;
        if (!EditInfo)
            continue;
        const auto Value = Edit_Variables(Edit.second);
        auto& EditBuffer = Edits_PerFile[Edit.first];
        EditBuffer.Resize(EditInfo->Size);
        uint64_t Number = 0;
        auto IsValid = EditInfo->Type == Edit_S ? (Value.size() <= EditInfo->Size && Value.find('\xFF') == string::npos) : Edit_Unsigned(Value, EditInfo->Size, Number);
        auto Code = undecodable::EditValue;
        if (IsValid && Edits_RuleSets) {
            metadata_rule Rule;
            rule_file File;
            const auto Name_Pos = FileName.find_last_of("/\\");
            File.Name = FileName.c_str() + (Name_Pos == string::npos ? 0 : Name_Pos + 1); // Without directory
            if (FileMap)
                File.Size = FileMap->Size();
            if (CheckRule(EditInfo->Name, Value, Edits_RuleSets, Rule, &File)) {
                IsValid = false;
                Code = undecodable::EditRule;
            }
        }
        if (!IsValid) {
            Undecodable(Code);
            if (Errors)
                Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)Code, FileName); // Listed after the message, the files which are not edited
            return;
        }
        if (EditInfo->Type == Edit_S) {
            memcpy(EditBuffer.Data(), Value.c_str(), Value.size());
            memset(EditBuffer.Data() + Value.size(), 0, EditInfo->Size - Value.size());
        }
        else {
            // Number in the endianness of this file
            for (unsigned i = 0; i < EditInfo->Size; i++)
                EditBuffer.Data()[IsBigEndian ? EditInfo->Size - 1 - i : i] = (uint8_t)(Number >> (8 * i));
        }
    }

    // Texts from which the decoding of the image data is chosen: not changed if the decoding would change (other fields as after the edit)
    {
        const auto Readable = FileMap ? min(Buffer.Size(), FileMap->Readable_End()) : Buffer.Size();
        const auto Field_Get = [&](unsigned Offset, size_t Size, uint8_t* Out, bool WithEdits) {
            memset(Out, 0, Size); // Not in the file: as an empty text
            if (Offset < Readable)
                memcpy(Out, Buffer.Data() + Offset, min(Size, Readable - Offset));
            if (WithEdits)
                for (const auto List : { &Edits_File, (const map<unsigned, buffer>*)&Edits_PerFile }) {
                    const auto Edit = List->find(Offset);
                    if (Edit != List->end())
                        memcpy(Out, Edit->second.Data(), min(Size, Edit->second.Size()));
                }
        };
        uint8_t Creator[2][100];
        uint8_t Device[2][32];
        uint8_t Descriptor, BitDepth;
        for (int i = 0; i < 2; i++) {
            Field_Get(160, sizeof(Creator[i]), Creator[i], i != 0);
            Field_Get(1556, sizeof(Device[i]), Device[i], i != 0);
        }
        Field_Get(800, 1, &Descriptor, true);
        Field_Get(803, 1, &BitDepth, true);
        uint8_t Width_Bytes[4];
        Field_Get(772, 4, Width_Bytes, true);
        uint64_t Width = 0;
        for (int i = 0; i < 4; i++)
            Width |= (uint64_t)Width_Bytes[IsBigEndian ? 3 - i : i] << (8 * i);
        uint64_t Components; // As FFmpeg, 0 if unknown
        switch (Descriptor) {
            case 1: case 2: case 3: case 4: case 6: Components = 1; break;
            case 100: Components = 2; break;
            case 50: case 102: Components = 3; break;
            case 51: case 103: Components = 4; break;
            default: Components = 0;
        }
        const auto IsLineAligned = Components && !(Width * Components % 3); // Lines ending at a 32-bit boundary (3 samples per 32 bits): same image data whether lines are padded or not
        if (!IsLineAligned && Decoding_FromTexts(Descriptor, BitDepth, Creator[0], Device[0]) != Decoding_FromTexts(Descriptor, BitDepth, Creator[1], Device[1]))
            return Fail(undecodable::EditDecoding);
    }

    // All fields must be in the header of this file (a field after a shorter header would be written in the image data), else nothing is written in the file
    // A field after a header ending before the user defined header: the standard header is created (the file is written again)
    dpx_userdefined UserDefined;
    const auto Header_Size = Header_End(Buffer, FileMap);
    size_t Industry_End = 0; // End of the edited fields of the industry specific header
    auto IsBeyond = false;
    for (const auto List : { &Edits_File, (const map<unsigned, buffer>*)&Edits_PerFile }) {
        for (const auto& Edit : *List) {
            auto Edit_End = Edit.first + Edit.second.Size();
            if (Edit.first >= Generic_Size)
                Industry_End = max(Industry_End, Edit_End);
            if (Edit_End > Header_Size && Header_Size >= Generic_Size && Edit_End <= UserDefined_Offset) {
                UserDefined.Extend = true;
                IsBeyond = true;
                continue;
            }
            if (Edit_End > Buffer.Size() || (FileMap && Edit_End > FileMap->Readable_End())) {
                Undecodable(undecodable::BufferOverflow);
                return;
            }
            if (Edit_End > Header_Size) {
                Undecodable(undecodable::EditNotInHeader);
                if (Errors)
                    Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)undecodable::EditNotInHeader, FileName); // Listed after the message, the files which are not edited
                return;
            }
        }
    }

    // User identification and user defined data, and creation of the standard header: checked before something is written
    if (Edit_UserDefined_Prepare(UserDefined))
        return;
    if (UserDefined.Rewrite) {
        // All edits are in the new header, nothing is written in the file
        for (const auto List : { &Edits_File, (const map<unsigned, buffer>*)&Edits_PerFile })
            for (const auto& Edit : *List)
                UserDefined.Fields.emplace_back(Edit.first, &Edit.second);
        Links_Edit.End(); // The file is closed then written again, its other names are handled there
        Edit_UserDefined_Apply(UserDefined);
        return;
    }
    if (IsBeyond) {
        Undecodable(undecodable::EditNotInHeader);
        if (Errors)
            Errors->Error(ParserCode, error::type::Undecodable, (error::generic::code)undecodable::EditNotInHeader, FileName);
        return;
    }

    // Fields of the industry specific header: its length covers them
    map<unsigned, buffer> Lengths;
    if (Industry_End && Buffer.Size() >= 32) {
        uint32_t Length;
        memcpy(&Length, Buffer.Data() + 28, 4);
        Length = IsBigEndian ? btoh32(Length) : ltoh32(Length);
        if (Length == (uint32_t)-1 || Length < Industry_End - Generic_Size) {
            auto& Value = Lengths[28];
            Value.Resize(4);
            const uint32_t New = UserDefined_Offset - Generic_Size;
            for (unsigned i = 0; i < 4; i++)
                Value.Data()[IsBigEndian ? 3 - i : i] = (uint8_t)(New >> (8 * i));
        }
    }

    // File having several names, already changed in this run through another of its names: another content is not written (e.g. a value depending on the name)
    auto HasChange = UserDefined.HasChange;
    for (const auto List : { &Edits_File, (const map<unsigned, buffer>*)&Edits_PerFile, (const map<unsigned, buffer>*)&Lengths })
        for (const auto& Edit : *List)
            if (memcmp((const void*)(Buffer.Data() + Edit.first), Edit.second.Data(), Edit.second.Size()))
                HasChange = true;
    if (HasChange && FileMap && FileMap->Edit_IsDone(Links_Edit.Run))
        return Fail(undecodable::EditLinkValue);

    // From the first write in the file to the last one, with its modification time: not cut by the termination of the program asked by the user, not begun during it
    struct write_guard {
        filemap* FileMap;
        ~write_guard() { if (FileMap) FileMap->Write_End(); }
    } Write_Guard{ nullptr };
    if (HasChange && FileMap) {
        if (!FileMap->Write_Begin(FilePath ? *FilePath : FileName)) {
            Edit_IsStopped = true;
            return;
        }
        Write_Guard.FileMap = FileMap;
    }

    size_t Changed_Begin = (size_t)-1;
    size_t Changed_End = 0;
    for (const auto List : { &Edits_File, (const map<unsigned, buffer>*)&Edits_PerFile, (const map<unsigned, buffer>*)&Lengths }) {
        for (const auto& Edit : *List) {
            auto Edit_End = Edit.first + Edit.second.Size();
            if (memcmp((const void*)(Buffer.Data() + Edit.first), Edit.second.Data(), Edit.second.Size())) {
                memcpy(const_cast<uint8_t*>(Buffer.Data() + Edit.first), Edit.second.Data(), Edit.second.Size());
                Changed_Begin = min(Changed_Begin, (size_t)Edit.first);
                Changed_End = max(Changed_End, Edit_End);
            }
        }
    }

    // Only the header is in memory if the file is not memory mapped, one write for all edits
    // The change of a file having several names is registered only when something is written
    if (Changed_End && FileMap) {
        if (FileMap->Write(Changed_Begin, Changed_End)) {
            Undecodable(undecodable::Write);
            return;
        }
        Links_Edit.IsChanged = true;
    }

    if (Edit_UserDefined_Apply(UserDefined))
        Links_Edit.IsChanged = true;
}

//---------------------------------------------------------------------------
bool dpx::Edit_IsEscapedParser(const string& Name)
{
    static const char* const Escaped = "user defined data";
    if (Name.size() != strlen(Escaped))
        return false;
    for (size_t i = 0; i < Name.size(); i++)
        if (tolower((unsigned char)Name[i]) != Escaped[i])
            return false;
    return true;
}

//---------------------------------------------------------------------------
string dpx::Flavor_String()
{
    return DPX_Flavor_String((uint8_t)Flavor);
}

//---------------------------------------------------------------------------
size_t dpx::BytesPerBlock(dpx::flavor Flavor)
{
    return DPX_Tested[(uint8_t)Flavor].Info.BytesPerBlock;
}

//---------------------------------------------------------------------------
size_t dpx::PixelsPerBlock(dpx::flavor Flavor)
{
    return DPX_Tested[(uint8_t)Flavor].Info.PixelsPerBlock;
}

//---------------------------------------------------------------------------
size_t dpx::LinePadding(uint64_t Flavor, size_t Width)
{
    if ((flavor)Flavor == (flavor)-1 || Flavor & ((uint64_t)1 << (int)feature::NoLinePadding) || DPX_Tested[(uint8_t)Flavor].Test.BitDepth % 8)
        return 0;

    auto Remaining = Width * BytesPerBlock((flavor)Flavor) % 4; // 1 pixel per block
    return Remaining ? 4 - Remaining : 0;
}

//---------------------------------------------------------------------------
bool dpx::MayHavePaddingBits(dpx::flavor Flavor)
{
    if ((flavor)Flavor == (flavor)-1)
        return false;

    const auto& Info = DPX_Tested[(uint8_t)Flavor].Test;
    switch (Info.Packing)
    {
    case packing::FilledA:
    case packing::FilledB:
        break;
    default:
        return false;
    }

    return Info.BitDepth % 8;
}

//---------------------------------------------------------------------------
static const char* Packing_String(packing Packing)
{
    switch (Packing)
    {
    case packing::Packed : return "Packed";
    case packing::FilledA: return "FilledA";
    case packing::FilledB: return "FilledB";
    default: return nullptr;
    }
}

//---------------------------------------------------------------------------
string DPX_Flavor_String(uint8_t Flavor)
{
    const auto& Info = DPX_Tested[(uint8_t)Flavor].Test;
    string ToReturn("DPX/");
    ToReturn += Raw_Flavor_String(Info.BitDepth, sign::U, Info.Endianness, Info.ColorSpace);
    if (Info.BitDepth % 8)
    {
        const char* Value = Packing_String(Info.Packing);
        if (Value)
        {
            ToReturn += '/';
            ToReturn += Value;
        }
    }
    return ToReturn;
}
