/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Core/Embarc_Cli.h"
#ifdef EMBARC
#if defined(_WIN32) || defined(_WINDOWS)
    #include <direct.h>
    #include <fcntl.h>
    #include <io.h>
#else
    #include <unistd.h>
#endif
#include "Lib/Core/Embarc.h"
#include "Lib/Core/Input.h"
#include "Lib/Core/Metadata.h"
#include "Lib/Uncompressed/DPX/DPX.h"
#include "Lib/Utils/Errors/Errors.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include "Lib/Utils/Json/Json.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
namespace
{

//---------------------------------------------------------------------------
// Columns of embARC, in the order of the header
enum class t : uint8_t
{
    S,  // Text
    I,  // 32-bit integer
    H,  // 16-bit integer
    F,  // 32-bit float
    B,  // 8-bit integer
    IA, // Array of 32-bit integers
    HA, // Array of 16-bit integers
};

// Place and size of the columns: from the fields of the DPX parser
struct column_info
{
    const char*                 Name;           // In JSON files of embARC, nullptr for the place of the image elements
    const char*                 DisplayName;
    uint8_t                     Section;
    t                           Type;
    const char*                 Field;          // Field of the first value if the column has several fields, else nullptr (the field of Embarc_Column())
};

const column_info Columns_Info[] =
{
    { "MAGIC_NUMBER",                                    "Magic Number",                              0, t::S , nullptr },
    { "OFFSET_TO_IMAGE_DATA",                            "Offset to Image Data",                      0, t::I , nullptr },
    { "VERSION_NUMBER_OF_HEADER_FORMAT",                 "Version Number of Header Format",           0, t::S , nullptr },
    { "TOTAL_IMAGE_FILE_SIZE",                           "Total Image File Size",                     0, t::I , nullptr },
    { "DITTO_KEY",                                       "Ditto Key",                                 0, t::I , nullptr },
    { "GENERIC_SECTION_HEADER_LENGTH",                   "Generic Section Header Length",             0, t::I , nullptr },
    { "INDUSTRY_SPECIFIC_HEADER_LENGTH",                 "Industry Specific Header Length",           0, t::I , nullptr },
    { "USER_DEFINED_HEADER_LENGTH",                      "User Defined Header Length",                0, t::I , nullptr },
    { "IMAGE_FILE_NAME",                                 "Image Filename",                            0, t::S , nullptr },
    { "CREATION_DATETIME",                               "Creation Datetime",                         0, t::S , nullptr },
    { "CREATOR",                                         "Creator",                                   0, t::S , nullptr },
    { "PROJECT_NAME",                                    "Project Name",                              0, t::S , nullptr },
    { "COPYRIGHT_STATEMENT",                             "Copyright Statement",                       0, t::S , nullptr },
    { "ENCRYPTION_KEY",                                  "Encryption Key",                            0, t::I , nullptr },
    { "RESERVED_FILE_INFORMATION_HEADER",                "Reserved",                                  0, t::S , nullptr },
    { "IMAGE_ORIENTATION",                               "Image Orientation",                         1, t::H , nullptr },
    { "NUMBER_OF_IMAGE_ELEMENTS",                        "Number of Image Elements",                  1, t::H , nullptr },
    { "PIXELS_PER_LINE",                                 "Pixels Per Line",                           1, t::I , nullptr },
    { "LINES_PER_IMAGE_ELEMENT",                         "Lines per Image Element",                   1, t::I , nullptr },
    { nullptr,                                           nullptr,                                     1, t::S , nullptr },
    { "RESERVED_IMAGE_INFORMATION_HEADER",               "Reserved",                                  1, t::S , nullptr },
    { "X_OFFSET",                                        "X Offset",                                  2, t::I , nullptr },
    { "Y_OFFSET",                                        "Y Offset",                                  2, t::I , nullptr },
    { "X_CENTER",                                        "X Center",                                  2, t::F , nullptr },
    { "Y_CENTER",                                        "Y Center",                                  2, t::F , nullptr },
    { "X_ORIGINAL_SIZE",                                 "X Original Size",                           2, t::I , nullptr },
    { "Y_ORIGINAL_SIZE",                                 "Y Original Size",                           2, t::I , nullptr },
    { "SOURCE_IMAGE_FILENAME",                           "Source Image Filename",                     2, t::S , nullptr },
    { "SOURCE_IMAGE_DATETIME",                           "Source Image Date/Time",                    2, t::S , nullptr },
    { "INPUT_DEVICE_NAME",                               "Input Device Name",                         2, t::S , nullptr },
    { "INPUT_DEVICE_SERIAL_NUMBER",                      "Input Device Serial Number",                2, t::S , nullptr },
    { "BORDER_VALIDITY",                                 "Border Validity",                           2, t::HA, "Border validity XL" },
    { "PIXEL_ASPECT_RATIO",                              "Pixel Aspect Ratio",                        2, t::IA, "Pixel aspect ratio horizontal" },
    { "X_SCANNED_SIZE",                                  "X Scanned Size",                            2, t::F , nullptr },
    { "Y_SCANNED_SIZE",                                  "Y Scanned Size",                            2, t::F , nullptr },
    { "RESERVED_IMAGE_SOURCE_INFORMATION_HEADER",        "Reserved",                                  2, t::S , nullptr },
    { "FILM_MFG_ID_CODE",                                "Film mfg. ID code",                         3, t::S , nullptr },
    { "FILM_TYPE",                                       "Film Type",                                 3, t::S , nullptr },
    { "OFFSET_IN_PERFS",                                 "Offset in Perfs",                           3, t::S , nullptr },
    { "PREFIX",                                          "Prefix",                                    3, t::S , nullptr },
    { "COUNT",                                           "Count",                                     3, t::S , nullptr },
    { "FORMAT",                                          "Format",                                    3, t::S , nullptr },
    { "FRAME_POSITION_IN_SEQUENCE",                      "Frame Position in Sequence",                3, t::I , nullptr },
    { "SEQUENCE_LENGTH",                                 "Sequence Length",                           3, t::I , nullptr },
    { "HELD_COUNT",                                      "Held Count",                                3, t::I , nullptr },
    { "FRAME_RATE_OF_ORIGINAL",                          "Frame Rate of Original",                    3, t::F , nullptr },
    { "SHUTTER_ANGLE_OF_CAMERA",                         "Shutter Angle of Camera in Degrees",        3, t::F , nullptr },
    { "FRAME_IDENTIFICATION",                            "Frame Identification",                      3, t::S , nullptr },
    { "SLATE_IDENTIFICATION",                            "Slate Information",                         3, t::S , nullptr },
    { "RESERVED_MOTION_PICTURE_FILM_INFORMATION_HEADER", "Reserved",                                  3, t::S , nullptr },
    { "SMTPE_TIMECODE",                                  "SMPTE Timecode",                            4, t::I , nullptr },
    { "SMTPE_USERBITS",                                  "SMPTE Userbits",                            4, t::I , nullptr },
    { "INTERLACE",                                       "Interlace",                                 4, t::B , nullptr },
    { "FIELD_NUMBER",                                    "Field Number",                              4, t::B , nullptr },
    { "VIDEO_SIGNAL_STANDARD",                           "Video Signal Standard",                     4, t::B , nullptr },
    { "ZERO",                                            "Zero",                                      4, t::B , nullptr },
    { "HORIZONTAL_SAMPLING_RATE",                        "Horizontal Sampling Rate",                  4, t::F , nullptr },
    { "VERTICAL_SAMPLING_RATE",                          "Vertical Sampling Rate",                    4, t::F , nullptr },
    { "TEMPORAL_SAMPLING_RATE",                          "Temporal Sampling Rate or Frame Rate",      4, t::F , nullptr },
    { "TIME_OFFSET",                                     "Time Offset From Sync to First Pixel",      4, t::F , nullptr },
    { "GAMMA",                                           "Gamma",                                     4, t::F , nullptr },
    { "BLACK_LEVEL",                                     "Black Level Code Value",                    4, t::F , nullptr },
    { "BLACK_GAIN",                                      "Black Gain",                                4, t::F , nullptr },
    { "BREAKPOINT",                                      "Breakpoint",                                4, t::F , nullptr },
    { "REFERENCE_WHITE_LEVEL",                           "Reference White Level Code Value",          4, t::F , nullptr },
    { "INTEGRATION_TIME",                                "Integration Time",                          4, t::F , nullptr },
    { "RESERVED_TELEVISION_INFORMATION_HEADER",          "Reserved",                                  4, t::S , nullptr },
    { "USER_IDENTIFICATION",                             "User Identification",                       5, t::S , nullptr },
    { "USER_DEFINED_DATA",                               "User Defined Data",                         5, t::S , nullptr },
};

// Columns of an image element, their names are followed by _ and the number of the image element (1 to 8)
const column_info Columns_ImageElement[] =
{
    { "DATA_SIGN",                                       "Data Sign",                                 1, t::I , nullptr },
    { "REFERENCE_LOW_DATA_CODE",                         "Reference Low Data Code Value",             1, t::I , nullptr },
    { "REFERENCE_LOW_QUANTITY",                          "Reference Low Quantity Represented",        1, t::F , nullptr },
    { "REFERENCE_HIGH_DATA_CODE",                        "Reference High Data Code Value",            1, t::I , nullptr },
    { "REFERENCE_HIGH_QUANTITY",                         "Reference High Quantity Represented",       1, t::F , nullptr },
    { "DESCRIPTOR",                                      "Descriptor",                                1, t::B , nullptr },
    { "TRANSFER_CHARACTERISTIC",                         "Transfer Characteristic",                   1, t::B , nullptr },
    { "COLORIMETRIC_SPECIFICATION",                      "Colorimetric Specification",                1, t::B , nullptr },
    { "BIT_DEPTH",                                       "Bit Depth",                                 1, t::B , nullptr },
    { "PACKING",                                         "Packing",                                   1, t::H , nullptr },
    { "ENCODING",                                        "Encoding",                                  1, t::H , nullptr },
    { "OFFSET_TO_DATA",                                  "Offset to Data",                            1, t::I , nullptr },
    { "END_OF_LINE_PADDING",                             "End of Line Padding",                       1, t::I , nullptr },
    { "END_OF_IMAGE_PADDING",                            "End of Image Padding",                      1, t::I , nullptr },
    { "DESCRIPTION_OF_IMAGE_ELEMENT",                    "Description of Image Element",              1, t::S , nullptr },
};

struct column
{
    string                      Name;
    const char*                 DisplayName;
    uint8_t                     Section;
    uint8_t                     Element;        // Image element (1-8), 0 if none
    t                           Type;
    bool                        IsEditable;     // By embARC
    unsigned                    Offset;         // In the header
    unsigned                    Length;
};
vector<column> Columns;
size_t Columns_Size;

const char* const Sections[] =
{
    "File Information",
    "Image Information",
    "Image Source Information",
    "Motion Picture Film Information",
    "Television Information",
    "User Defined Information",
};

size_t Column_Find(const char* Name)
{
    for (size_t i = 0; i < Columns_Size; i++)
        if (Columns[i].Name == Name)
            return i;
    return (size_t)-1;
}

// Columns used by the code
size_t Col_Version, Col_TotalSize, Col_IndustryLength, Col_UserLength, Col_ImageFileName, Col_SourceFileName, Col_FramePosition, Col_IndustryBegin, Col_UserId, Col_UserData, Col_XCenter;
const unsigned UserData_MaxLength = 10000; // Of embARC, for the edits

void Columns_Init()
{
    const auto Add = [](const column_info& Info, const string& Name, uint8_t Element)
    {
        string FieldName;
        bool IsEditable;
        if (Embarc_Column(Name, FieldName, &IsEditable) != embarc_column::Field && Info.Field)
            FieldName = Info.Field;
        unsigned Offset = (unsigned)-1, Length = (unsigned)-1;
        if (dpx::Field_Location(FieldName, Offset, Length) && Info.Field)
            Length = (unsigned)-1; // Several fields
        Columns.push_back({ Name, Info.DisplayName, Info.Section, Element, Info.Type, IsEditable, Offset, Length });
    };
    for (const auto& Info : Columns_Info)
    {
        if (Info.Name)
            Add(Info, Info.Name, 0);
        else
            for (uint8_t Element = 1; Element <= 8; Element++)
                for (const auto& Item : Columns_ImageElement)
                    Add(Item, string(Item.Name) + '_' + (char)('0' + Element), Element);
    }
    Columns_Size = Columns.size();

    // Columns without field (reserved bytes) are after the previous column, columns without length up to the next column
    for (size_t i = 1; i < Columns_Size; i++)
        if (Columns[i].Offset == (unsigned)-1)
            Columns[i].Offset = Columns[i - 1].Offset + Columns[i - 1].Length;
    for (size_t i = 0; i + 1 < Columns_Size; i++)
        if (Columns[i].Length == (unsigned)-1)
            Columns[i].Length = Columns[i + 1].Offset - Columns[i].Offset;

    Col_Version = Column_Find("VERSION_NUMBER_OF_HEADER_FORMAT");
    Col_TotalSize = Column_Find("TOTAL_IMAGE_FILE_SIZE");
    Col_IndustryLength = Column_Find("INDUSTRY_SPECIFIC_HEADER_LENGTH");
    Col_UserLength = Column_Find("USER_DEFINED_HEADER_LENGTH");
    Col_ImageFileName = Column_Find("IMAGE_FILE_NAME");
    Col_SourceFileName = Column_Find("SOURCE_IMAGE_FILENAME");
    Col_FramePosition = Column_Find("FRAME_POSITION_IN_SEQUENCE");
    Col_IndustryBegin = Column_Find("FILM_MFG_ID_CODE");
    Col_UserId = Column_Find("USER_IDENTIFICATION");
    Col_UserData = Column_Find("USER_DEFINED_DATA");
    Col_XCenter = Column_Find("X_CENTER");
    Columns[Col_UserData].Length = UserData_MaxLength; // The size read is the one of the user defined header of the file
}

string Column_HeaderName(const column& Column)
{
    string Result;
    if (Column.Element)
    {
        Result += "Image Element ";
        Result += (char)('0' + Column.Element);
        Result += " - ";
    }
    Result += Column.DisplayName;
    return Result;
}

//---------------------------------------------------------------------------
// Errors of embARC which stop it, with the exception class it shows
struct java_exception
{
    string                      Class;
    string                      Message;
};

//---------------------------------------------------------------------------
// Console output, with the line ends of embARC (Java println: line separator of the system; format: "\n")
#if defined(_WIN32) || defined(_WINDOWS)
const char* const NL = "\r\n";
#else
const char* const NL = "\n";
#endif

void Out(const string& Text)
{
    fwrite(Text.data(), 1, Text.size(), stdout);
}

void Out_Line(const string& Text = string())
{
    Out(Text + NL);
}

string Pad(const string& Text, size_t Width)
{
    if (Text.size() >= Width)
        return Text;
    return Text + string(Width - Text.size(), ' ');
}

//---------------------------------------------------------------------------
// Number texts as Java
bool Java_ParseLong(const string& Text, int64_t& Value, int64_t Min, int64_t Max)
{
    size_t i = 0;
    bool IsNegative = false;
    if (i < Text.size() && (Text[i] == '+' || Text[i] == '-'))
    {
        IsNegative = Text[i] == '-';
        i++;
    }
    if (i >= Text.size())
        return false;
    uint64_t Result = 0;
    for (; i < Text.size(); i++)
    {
        if (Text[i] < '0' || Text[i] > '9')
            return false;
        Result = Result * 10 + (Text[i] - '0');
        if (Result > (uint64_t)INT64_MAX)
            return false;
    }
    int64_t Signed = IsNegative ? -(int64_t)Result : (int64_t)Result;
    if (Signed < Min || Signed > Max)
        return false;
    Value = Signed;
    return true;
}

bool Java_ParseInt(const string& Text, int32_t& Value)
{
    int64_t Result;
    if (!Java_ParseLong(Text, Result, INT32_MIN, INT32_MAX))
        return false;
    Value = (int32_t)Result;
    return true;
}

int32_t Java_ParseInt_OrThrow(const string& Text)
{
    int32_t Value;
    if (!Java_ParseInt(Text, Value))
        throw java_exception{ "java.lang.NumberFormatException", "For input string: \"" + Text + "\"" };
    return Value;
}

string Java_FloatToString(float Value)
{
    if (std::isnan(Value))
        return "NaN";
    if (std::isinf(Value))
        return Value < 0 ? "-Infinity" : "Infinity";
    if (Value == 0)
        return std::signbit(Value) ? "-0.0" : "0.0";

    // Shortest digits (at least 2) which give back the same value
    char Buffer[64];
    int Precision = 1;
    for (; Precision < 9; Precision++)
    {
        snprintf(Buffer, sizeof(Buffer), "%.*e", Precision, (double)Value);
        if (strtof(Buffer, nullptr) == Value)
            break;
    }
    string Text(Buffer);
    string Sign;
    if (Text[0] == '-')
    {
        Sign = "-";
        Text.erase(0, 1);
    }
    size_t E = Text.find('e');
    int Exponent = atoi(Text.c_str() + E + 1);
    string Digits;
    for (size_t i = 0; i < E; i++)
        if (Text[i] != '.')
            Digits += Text[i];
    while (Digits.size() > 1 && Digits.back() == '0')
        Digits.pop_back();

    float Abs = fabsf(Value);
    string Result;
    if (Abs >= 1e-3f && Abs < 1e7f)
    {
        if (Exponent >= 0)
        {
            string Int = Digits.substr(0, min((size_t)Exponent + 1, Digits.size()));
            while (Int.size() < (size_t)Exponent + 1)
                Int += '0';
            string Frac = Digits.size() > (size_t)Exponent + 1 ? Digits.substr(Exponent + 1) : "0";
            Result = Int + '.' + Frac;
        }
        else
            Result = "0." + string(-Exponent - 1, '0') + Digits;
    }
    else
    {
        Result = Digits.substr(0, 1) + '.' + (Digits.size() > 1 ? Digits.substr(1) : "0") + 'E' + to_string(Exponent);
    }
    return Sign + Result;
}

//---------------------------------------------------------------------------
// Values of a file
int Mode_AllHex = 0; // -mixedAsciiMode, for this run only

struct file
{
    string                      Name;
    string                      Path;
    uint64_t                    FileSize = 0;
    bool                        IsDpx = false;
    bool                        IsInterrupted = false;  // Half written file (rewrite in place by an edit interrupted or not undone): not a DPX file
    bool                        NotFound = false;
    bool                        IsBigEndian = true;
    bool                        HasIndustry = false;    // Industry specific header read
    uint64_t                    UserData_Size = 0;      // User defined data read, 0 if no user defined header is read
    vector<uint8_t>             Header;                 // As embARC reads it, without the bytes after the end of the file if the generic and industry specific headers are there
    size_t                      Header_Size = 0;        // Size of the header as embARC reads it: 0xFF after the end of the file
};

// Bytes of a column, {} if none (aggregate without default values: C++11)
struct bytes
{
    const uint8_t*              Data;
    size_t                      Size;

    const uint8_t*              begin() const { return Data; }
    const uint8_t*              end() const { return Data + Size; }
    size_t                      size() const { return Size; }
    uint8_t                     operator [] (size_t i) const { return Data[i]; }
};

uint32_t Get32(const bytes& V, size_t Pos, bool BE)
{
    if (BE)
        return ((uint32_t)V[Pos] << 24) | ((uint32_t)V[Pos + 1] << 16) | ((uint32_t)V[Pos + 2] << 8) | V[Pos + 3];
    return ((uint32_t)V[Pos + 3] << 24) | ((uint32_t)V[Pos + 2] << 16) | ((uint32_t)V[Pos + 1] << 8) | V[Pos];
}

uint16_t Get16(const bytes& V, size_t Pos, bool BE)
{
    if (BE)
        return (uint16_t)((V[Pos] << 8) | V[Pos + 1]);
    return (uint16_t)((V[Pos + 1] << 8) | V[Pos]);
}

float ToFloat(uint32_t Bits)
{
    float Value;
    memcpy(&Value, &Bits, 4);
    return Value;
}

bool IsNull(const bytes& V, t Type)
{
    uint8_t Search = Type == t::S ? 0x00 : 0xFF;
    for (auto Byte : V)
        if (Byte != Search)
            return false;
    return true;
}

string Hex(const bytes& V)
{
    static const char Digits[] = "0123456789ABCDEF";
    string Result("HEX: ");
    for (auto Byte : V)
    {
        Result += Digits[Byte >> 4];
        Result += Digits[Byte & 0xF];
    }
    return Result;
}

string Text_Value(const bytes& V)
{
    bool HasNonAscii = false;
    for (auto Byte : V)
        if (Byte && (Byte < 32 || Byte > 126))
        {
            HasNonAscii = true;
            break;
        }
    if (HasNonAscii && Mode_AllHex)
        return Hex(V);
    string Result;
    for (auto Byte : V)
    {
        if (!Byte)
            continue;
        if (Byte >= 32 && Byte <= 126)
            Result += (char)Byte;
        else
        {
            char Buffer[8];
            snprintf(Buffer, sizeof(Buffer), "[0x%02x]", Byte);
            Result += Buffer;
        }
    }
    return Result;
}

// Value text: Standardized for display and reports (else the raw value, for the conformance)
string Value_Text(const column& Column, const bytes& V, bool BE, bool Standardized)
{
    if (IsNull(V, Column.Type))
        return string();
    switch (Column.Type)
    {
        case t::S:
            if (Standardized && !IsUTF8((const char*)V.Data, V.Size))
                return Hex(V);
            return Text_Value(V);
        case t::I:
        {
            uint32_t Value = Get32(V, 0, BE);
            if (Standardized && Value > (uint32_t)INT32_MAX)
                return Hex(V);
            return to_string(Value);
        }
        case t::H:
        {
            uint16_t Value = Get16(V, 0, BE);
            if (Standardized && Value > (uint16_t)INT16_MAX)
                return Hex(V);
            return to_string(Value);
        }
        case t::B:
            return to_string((int)(int8_t)V[0]);
        case t::F:
        {
            float Value = ToFloat(Get32(V, 0, BE));
            if (Standardized && !(Value >= 0))
                return Hex(V);
            return Java_FloatToString(Value);
        }
        case t::IA:
        case t::HA:
        {
            const size_t Size = Column.Type == t::IA ? 4 : 2;
            string Result("[");
            for (size_t i = 0; i + Size <= V.size(); i += Size)
            {
                uint32_t Value = Size == 4 ? Get32(V, i, BE) : Get16(V, i, BE);
                if (Standardized && Value > (Size == 4 ? (uint32_t)INT32_MAX : (uint32_t)INT16_MAX))
                    return Hex(V);
                if (i)
                    Result += ',';
                Result += to_string(Value);
            }
            Result += ']';
            return Result;
        }
    }
    return string();
}

// Place of the user defined header when embARC reads it: after the image source information if the industry specific header is not read
size_t UserHeader_Offset(const file& File)
{
    return File.HasIndustry ? Columns[Col_UserId].Offset : Columns[Col_IndustryBegin].Offset;
}

bytes Value_Bytes(const file& File, size_t Col)
{
    const auto& Column = Columns[Col];
    size_t Offset = Column.Offset;
    size_t Size = Column.Length;
    if (Col >= Col_UserId)
    {
        if (!File.UserData_Size)
            return {};
        Offset += UserHeader_Offset(File) - Columns[Col_UserId].Offset;
        if (Col == Col_UserData)
            Size = (size_t)File.UserData_Size;
    }
    else if (Col >= Col_IndustryBegin && !File.HasIndustry)
        return {};
    if (Offset + Size > File.Header_Size)
        return {}; // Not read
    if (Offset + Size <= File.Header.size())
        return { File.Header.data() + Offset, Size };

    // With the bytes after the end of the file, not kept for each file; valid until the next call from this thread
    thread_local vector<uint8_t> Padded;
    Padded.assign(Size, 0xFF);
    if (Offset < File.Header.size())
        memcpy(Padded.data(), File.Header.data() + Offset, File.Header.size() - Offset);
    return { Padded.data(), Size };
}

string Std(const file& File, size_t Col)
{
    return Value_Text(Columns[Col], Value_Bytes(File, Col), File.IsBigEndian, true);
}

string Cur(const file& File, size_t Col)
{
    return Value_Text(Columns[Col], Value_Bytes(File, Col), File.IsBigEndian, false);
}

//---------------------------------------------------------------------------
// Paths as Java
bool IsPathSeparator(char c)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        return c == '\\' || c == '/';
    #else
        return c == '/';
    #endif
}

string CurrentDir()
{
    char Buffer[4096];
    #if defined(_WIN32) || defined(_WINDOWS)
        if (!_getcwd(Buffer, sizeof(Buffer)))
            return string();
    #else
        if (!getcwd(Buffer, sizeof(Buffer)))
            return string();
    #endif
    return Buffer;
}

// Absolute path without resolving "." and "..", as Java Path.toAbsolutePath()
string AbsolutePath(const string& Name)
{
    string Path;
    bool IsAbsolute = !Name.empty() && IsPathSeparator(Name[0]);
    #if defined(_WIN32) || defined(_WINDOWS)
        if (Name.size() >= 2 && Name[1] == ':')
            IsAbsolute = true;
    #endif
    if (!IsAbsolute)
    {
        Path = CurrentDir();
        if (!Path.empty() && !IsPathSeparator(Path.back()))
            Path += PathSeparator;
    }
    for (char c : Name)
    {
        if (IsPathSeparator(c))
        {
            if (!Path.empty() && Path.back() == PathSeparator)
                continue;
            c = PathSeparator;
        }
        Path += c;
    }
    if (Path.size() > 1 && Path.back() == PathSeparator && !(Path.size() == 3 && Path[1] == ':'))
        Path.pop_back();
    return Path;
}

string FileName_Part(const string& Path)
{
    size_t i = Path.size();
    while (i && !IsPathSeparator(Path[i - 1]))
        i--;
    return Path.substr(i);
}

// Order of the entries of a directory, the same on every system: the one of NTFS (names compared in upper case), files with the same name are kept as on Windows
// Paths compared part by part from Begin: the entries of each directory in this order, a sub-directory at the place of its name
bool Path_Less(const string& A, const string& B, size_t Begin)
{
    size_t a = Begin, b = Begin;
    for (;;)
    {
        auto a_End = A.find(PathSeparator, a);
        auto b_End = B.find(PathSeparator, b);
        if (a_End == string::npos)
            a_End = A.size();
        if (b_End == string::npos)
            b_End = B.size();
        const auto a_Size = a_End - a;
        const auto b_Size = b_End - b;
        const auto Size = min(a_Size, b_Size);
        for (size_t i = 0; i < Size; i++)
        {
            const auto CA = (unsigned char)toupper((unsigned char)A[a + i]);
            const auto CB = (unsigned char)toupper((unsigned char)B[b + i]);
            if (CA != CB)
                return CA < CB;
        }
        if (a_Size != b_Size)
            return a_Size < b_Size;
        if (const auto Result = A.compare(a, a_Size, B, b, b_Size))
            return Result < 0;
        if (a_End == A.size() || b_End == B.size())
            return a_End == A.size() && b_End != B.size();
        a = a_End + 1;
        b = b_End + 1;
    }
}

//---------------------------------------------------------------------------
// Header as embARC reads it (one section after the other), from the file opened with the header access of the library
void File_Read(filemap& FileMap, file& File)
{
    const size_t Header_Size = Columns[Col_UserId].Offset; // Generic and industry specific headers
    if (FileMap.Open_HeaderMode(File.Path, Header_Size))
    {
        File.NotFound = true;
        return;
    }
    File.FileSize = FileMap.Size();
    const auto Copy = [&](size_t End)
    {
        // Never more than the file has, a length in a small file is not memory kept for each file
        const auto Size = min(End, min((size_t)FileMap.Size(), FileMap.Readable_End()));
        File.Header_Size = End;
        File.Header.assign(max(Header_Size, Size), 0xFF);
        if (Size)
            memcpy(File.Header.data(), FileMap.Data(), Size);
    };
    Copy(Header_Size);
    const auto Version = Columns[Col_Version].Offset;
    const auto& H = File.Header;
    const auto IsMagic = !memcmp(H.data(), "SDPX", 4) || !memcmp(H.data(), "XPDS", 4);
    const auto IsVersion = (H[Version] == 'v' || H[Version] == 'V') && H[Version + 1] >= '1' && H[Version + 1] <= '9' && H[Version + 2] == '.' && H[Version + 3] >= '0' && H[Version + 3] <= '9';
    File.IsDpx = IsMagic && IsVersion;
    File.IsInterrupted = File_IsRewriteMark(H.data(), H.size()) && File_IsRewriteName(File.Path, ".dpx");
    if (!File.IsDpx)
    {
        File.Header.clear();
        FileMap.Close();
        return;
    }
    File.IsBigEndian = memcmp(H.data(), "XPDS", 4) != 0;
    const auto Get = [&](size_t Col) { return (int32_t)Get32({ File.Header.data() + Columns[Col].Offset, 4 }, 0, File.IsBigEndian); };
    File.HasIndustry = Get(Col_IndustryLength) > 0;
    const auto UserData_Length = (int64_t)Get(Col_UserLength) - Columns[Col_UserId].Length;
    if (UserData_Length > 0)
    {
        // A length above the maximum of the standard is not a length: no more than the header (up to the image data) and this maximum
        const auto Begin = (uint64_t)UserHeader_Offset(File) + Columns[Col_UserId].Length;
        static const uint64_t Standard_Max = 0x100000;
        File.UserData_Size = (uint64_t)UserData_Length;
        if (File.UserData_Size > Standard_Max)
        {
            const uint64_t ImageOffset = Get32({ File.Header.data() + 4, 4 }, 0, File.IsBigEndian);
            File.UserData_Size = min(Standard_Max, ImageOffset > Begin ? ImageOffset - Begin : 0);
        }
        const auto End = (size_t)(Begin + File.UserData_Size);
        if (End > Header_Size)
        {
            FileMap.Header_Extend(End);
            Copy(End);
        }
    }
    FileMap.Close();
}

// Work(Next) from several threads, each thread takes the next index (Next++) until Count
// An exception in a thread (e.g. not enough memory) stops the work, it is thrown again when all threads are finished
void Threads_Run(size_t Count, const function<void(atomic<size_t>& Next)>& Work)
{
    atomic<size_t> Next{ 0 };
    const auto ThreadCount = min(max((size_t)thread::hardware_concurrency(), (size_t)1), Count);
    mutex Exception_Mutex;
    exception_ptr Exception;
    const auto Work_Thread = [&]()
    {
        try
        {
            Work(Next);
        }
        catch (...)
        {
            Next = Count; // Nothing more for the other threads
            lock_guard<mutex> Lock(Exception_Mutex);
            if (!Exception)
                Exception = current_exception();
        }
    };
    vector<thread> Threads;
    Threads.reserve(ThreadCount);
    try
    {
        for (size_t i = 1; i < ThreadCount; i++)
            Threads.emplace_back(Work_Thread);
    }
    catch (...)
    {
        // A thread which is not created (e.g. not enough resources): the work is done by the ones which are started and by this one
    }
    if (Count)
        Work_Thread();
    for (auto& Thread : Threads)
        Thread.join();
    if (Exception)
        rethrow_exception(Exception);
}

//---------------------------------------------------------------------------
// CSV as Super CSV (quotes only if needed, CRLF, also the line ends in a value)
string Csv_Line(const vector<string>& Values)
{
    string Result;
    for (size_t i = 0; i < Values.size(); i++)
    {
        if (i)
            Result += ',';
        Reports_Csv(Result, Values[i], true);
    }
    Result += "\r\n";
    return Result;
}

// JSON as org.json
string Json_Escape(const string& Value)
{
    string Result;
    Reports_Json(Result, Value, true);
    return Result;
}

// Output file, not in a missing directory (Java FileWriter)
bool File_Open(::file& File, const string& Name)
{
    return !File.Open_WriteMode(string(), Name, false, true, nullptr, false);
}

bool File_Write(const string& Name, const string& Content)
{
    ::file File;
    if (!File_Open(File, Name))
        return false;
    bool Ok = !File.Write((const uint8_t*)Content.data(), Content.size());
    Ok &= !File.Close();
    return Ok;
}

//---------------------------------------------------------------------------
// Command line, as Apache Commons CLI
struct option
{
    const char*                 Name;
    bool                        HasArg;
    const char*                 Description;
    bool                        Mxf;
};

const option Options[] =
{
    { "help",                   false,  "Print this list of options",                   false },
    { "print",                  false,  "Print all metadata",                           false },
    { "csv",                    true,   "DPX: CSV formatted output",                    false },
    { "json",                   true,   "DPX: JSON formatted output",                   false },
    { "conformanceInputJSON",   true,   "DPX: Input validation json file",              false },
    { "conformanceOutputCSV",   true,   "DPX: Output validation report csv file",       false },
    { "applyChangesFromJSON",   true,   "DPX: Apply metadata changes from JSON file",   false },
    { "downloadTDStream",       true,   "MXF: Select a text stream to download",        true  },
    { "downloadBDStream",       true,   "MXF: Select a binary stream to download",      true  },
    { "streamOutputPath",       true,   "MXF: Output directory for selected stream",    true  },
    { "mixedAsciiMode",         true,   "Toggle mixed ASCII/non-ASCII display mode",    false },
};
const size_t Options_Size = sizeof(Options) / sizeof(option);

// Program named embarc: the whole command line of embARC, MXF options accepted (ignored on DPX files, as embARC)
bool Embarc_Name = false;

const option* Option_Find(const char* Arg)
{
    if (Arg[0] != '-' || Arg[1] == '-')
        return nullptr;
    for (size_t i = 0; i < Options_Size; i++)
        if ((Embarc_Name || !Options[i].Mxf) && !strcmp(Arg + 1, Options[i].Name))
            return &Options[i];
    return nullptr;
}

void Help()
{
    Out_Line("usage: embARC CLI");
    for (size_t i = 0; i < Options_Size; i++)
    {
        if (Options[i].Mxf && !Embarc_Name)
            continue;
        string Line = string(" -") + Options[i].Name + (Options[i].HasArg ? " <arg>" : "");
        Out_Line(Pad(Line, 31) + Options[i].Description);
        if (!strcmp(Options[i].Name, "mixedAsciiMode"))
            Out_Line(string(31, ' ') + "(0=preserve ASCII, 1=all hex)");
    }
}

struct command_line
{
    map<string, string>         Values; // First value of each option given
    vector<string>              Args;

    bool Has(const char* Name) const { return Values.find(Name) != Values.end(); }
    string Get(const char* Name) const { auto It = Values.find(Name); return It == Values.end() ? string() : It->second; }
};

bool CommandLine_Parse(int argc, const char* argv[], command_line& Line, string& Error)
{
    const option* Pending = nullptr;
    bool OnlyArgs = false;
    for (int i = 1; i < argc; i++)
    {
        const char* Arg = argv[i];
        if (OnlyArgs)
        {
            Line.Args.push_back(Arg);
            continue;
        }
        const option* Option = Option_Find(Arg);
        if (Pending)
        {
            if (!Option)
            {
                Line.Values.emplace(Pending->Name, Arg);
                Pending = nullptr;
                continue;
            }
            Error = string("Missing argument for option: ") + Pending->Name;
            return false;
        }
        if (!strcmp(Arg, "--"))
            OnlyArgs = true;
        else if (Arg[0] == '-' && Arg[1])
        {
            if (!Option)
            {
                Error = string("Unrecognized option: ") + Arg;
                return false;
            }
            if (Option->HasArg)
                Pending = Option;
            else
                Line.Values.emplace(Option->Name, string());
        }
        else
            Line.Args.push_back(Arg);
    }
    if (Pending)
    {
        Error = string("Missing argument for option: ") + Pending->Name;
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
// Sequence analysis
string SequenceNumber(const string& Name)
{
    // Text before the first "?dpx" (any character then "dpx"), then its last digits
    string F = Name;
    for (size_t i = 0; i + 4 <= Name.size(); i++)
        if (!Name.compare(i + 1, 3, "dpx"))
        {
            F = Name.substr(0, i);
            break;
        }
    size_t i = F.size();
    while (i && F[i - 1] >= '0' && F[i - 1] <= '9')
        i--;
    return F.substr(i);
}

bool IsSequential(const string& A, const string& B, bool First)
{
    if (First)
        return true;
    int32_t a, b;
    if (!Java_ParseInt(A, a) || !Java_ParseInt(B, b))
        return false;
    return (int32_t)((uint32_t)a + 1) == b;
}

bool IsUnique(const string& A, const string& B, bool First)
{
    if (First || A.empty() || B.empty())
        return true;
    int32_t a, b;
    if (!Java_ParseInt(A, a) || !Java_ParseInt(B, b))
        return true;
    return a != b;
}

void Batch(const map<string, file>& Files)
{
    static const char* Names[] = { "Filename", "Image Filename Metadata", "Source Image Filename Metadata", "Frame Position In Sequence Metadata" };
    string Breaks[4], Duplicates[4], Previous[4];
    bool First = true;
    for (const auto& Item : Files)
    {
        const file& File = Item.second;
        string Current[4] =
        {
            SequenceNumber(File.Name),
            SequenceNumber(Std(File, Col_ImageFileName)),
            SequenceNumber(Std(File, Col_SourceFileName)),
            Std(File, Col_FramePosition),
        };
        for (int i = 0; i < 4; i++)
        {
            if (!Breaks[i].empty())
                continue;
            if (!IsSequential(Previous[i], Current[i], First))
                Breaks[i] = "Break In Sequence";
            if (!IsUnique(Previous[i], Current[i], First))
                Duplicates[i] = "Duplicates In Sequence";
            Previous[i] = Current[i];
        }
        First = false;
    }
    for (int i = 0; i < 4; i++)
    {
        string Name(Names[i]);
        Out_Line(Name + (i == 3 ? " Analysis: " : " Sequence Analysis: ") + (Breaks[i].empty() ? "No Break In Sequence" : Breaks[i]) + "\n");
        Out_Line(Name + (i == 3 ? " Duplication Analysis: " : " Sequence Duplication Analysis: ") + (Duplicates[i].empty() ? "No Duplicates In Sequence" : Duplicates[i]) + "\n");
    }

    // File sizes
    vector<string> Issues;
    for (const auto& Item : Files)
    {
        const file& File = Item.second;
        int64_t TotalSize;
        string Text = Std(File, Col_TotalSize);
        if (!Java_ParseLong(Text, TotalSize, INT64_MIN, INT64_MAX))
            throw java_exception{ "java.lang.NumberFormatException", "For input string: \"" + Text + "\"" };
        if ((int64_t)File.FileSize < TotalSize)
            Issues.push_back("  " + Pad(File.Name, 4) + ": " + Pad("Truncated", 10));
        else if ((int64_t)File.FileSize > TotalSize)
            Issues.push_back("  " + Pad(File.Name, 4) + ": " + Pad("Inflated", 10));
    }
    if (!Issues.empty())
    {
        Out_Line("File Size Analysis: " + to_string(Issues.size()) + " issues detected");
        for (const auto& Issue : Issues)
            Out_Line(Issue);
    }
    else
        Out_Line("File Size Analysis: No Issues Detected");

    // Metadata
    Out_Line(string("\n- Sequence Metadata Analysis -"));
    vector<string> Summary(Columns_Size);
    First = true;
    for (const auto& Item : Files)
    {
        for (size_t i = 0; i < Columns_Size; i++)
        {
            string Value = Std(Item.second, i);
            if (First)
                Summary[i] = Value;
            else if (Summary[i] != Value)
                Summary[i] = "{multiple values}";
        }
        First = false;
    }
    int Section = -1, Element = 0;
    for (size_t i = 0; i < Columns_Size; i++)
    {
        if (Section != Columns[i].Section)
        {
            Section = Columns[i].Section;
            Out_Line(string("\n") + Sections[Section]);
            Out_Line(string(80, '-'));
        }
        if (Columns[i].Element && Columns[i].Element != Element)
        {
            Element = Columns[i].Element;
            Out_Line("  --- Image Element " + to_string(Element) + " ---");
        }
        Out_Line("  " + Pad(Columns[i].DisplayName, 40) + Pad(Summary[i], 1));
    }
    Out_Line();
}

//---------------------------------------------------------------------------
void Print(const file& File)
{
    // One write per file
    string Text = "\n" + File.Name + NL;
    int Section = -1, Element = 0;
    for (size_t i = 0; i < Columns_Size; i++)
    {
        if (Section != Columns[i].Section)
        {
            Section = Columns[i].Section;
            Text += string("\n") + Sections[Section] + NL + string(80, '-') + NL;
        }
        if (Columns[i].Element && Columns[i].Element != Element)
        {
            Element = Columns[i].Element;
            Text += "  --- Image Element " + to_string(Element) + " ---" + NL;
        }
        Text += "  " + Pad(to_string(Columns[i].Offset), 8) + Pad(Columns[i].DisplayName, 40) + Pad(Std(File, i), 1) + "\n";
    }
    Out(Text);
}

//---------------------------------------------------------------------------
void Csv(const string& FileName, const map<string, file>& Files)
{
    vector<string> Header{ "FileName", "FilePath", "FileSize" };
    for (size_t i = 0; i < Columns_Size; i++)
        Header.push_back(Column_HeaderName(Columns[i]));
    string Content = Csv_Line(Header);
    for (const auto& Item : Files)
    {
        const file& File = Item.second;
        Out_Line("\n" + File.Name);
        vector<string> Values{ File.Name, File.Path, to_string(File.FileSize) };
        for (size_t i = 0; i < Columns_Size; i++)
            Values.push_back(Std(File, i));
        Content += Csv_Line(Values);
    }
    if (!File_Write(FileName, Content))
        throw java_exception{ "java.io.FileNotFoundException", FileName };
}

void Json(const string& FileName, const map<string, file>& Files)
{
    string Content("{\"Files\":[");
    bool FirstFile = true;
    for (const auto& Item : Files)
    {
        const file& File = Item.second;
        if (!FirstFile)
            Content += ',';
        FirstFile = false;
        Content += "{\"General\":{\"FileName\":" + Json_Escape(File.Name) + ",\"FilePath\":" + Json_Escape(File.Path) + ",\"FileSize\":" + Json_Escape(to_string(File.FileSize)) + '}';
        int Section = -1;
        for (size_t i = 0; i < Columns_Size; i++)
        {
            if (Section != Columns[i].Section)
            {
                if (Section != -1)
                    Content += '}';
                Section = Columns[i].Section;
                Content += ',' + Json_Escape(Sections[Section]) + ":{";
            }
            else
                Content += ',';
            Content += Json_Escape(Column_HeaderName(Columns[i])) + ':' + Json_Escape(Std(File, i));
        }
        Content += "}}";
    }
    Content += "]}";
    if (!File_Write(FileName, Content))
        throw java_exception{ "java.io.FileNotFoundException", FileName };
}

//---------------------------------------------------------------------------
// Conformance
enum class op : uint8_t { MIN, MAX, EQUALS, CONTAINS, NOT_EQUALS, STARTS_WITH, ENDS_WITH, NOT_EMPTY, Unknown };
const char* const Op_Names[] = { "MIN", "MAX", "EQUALS", "CONTAINS", "NOT_EQUALS", "STARTS_WITH", "ENDS_WITH", "NOT_EMPTY" };

struct rule
{
    size_t                      Column;
    op                          Op;
    string                      Value;
    int32_t                     Int = 0;
};

string Json_GetString(const json_value& Object, const char* Name)
{
    const json_value* Value = Object.Find(Name);
    if (!Value)
        throw java_exception{ "org.json.JSONException", string("JSONObject[\"") + Name + "\"] not found." };
    if (Value->Type != json_value::String)
        throw java_exception{ "org.json.JSONException", string("JSONObject[\"") + Name + "\"] is not a string." };
    return Value->Text;
}

bool Json_Load(const string& FileName, json_value& Value)
{
    filemap FileMap;
    if (FileMap.Open_ReadMode(FileName))
        return false;
    string Error;
    if (!Json_Parse((const char*)FileMap.Data(), FileMap.Size(), Value, Error))
        throw java_exception{ "org.json.JSONException", Error };
    if (Value.Type != json_value::Object)
        throw java_exception{ "org.json.JSONException", "A JSONObject text must begin with '{'" };
    return true;
}

bool IsIntValid(const string& Actual, int32_t& Value)
{
    if (!Java_ParseInt(Actual, Value))
        throw java_exception{ "java.lang.NumberFormatException", "For input string: \"" + Actual + "\"" };
    return true;
}

void Conformance(const string& Input, string Output, const map<string, file>& Files)
{
    json_value Root;
    if (!Json_Load(Input, Root))
    {
        Out_Line("File not found: Rule set");
        return;
    }
    const json_value* Rules = Root.Find("Rules");
    if (!Rules)
        throw java_exception{ "org.json.JSONException", "JSONObject[\"Rules\"] not found." };
    if (Rules->Type != json_value::Array)
        throw java_exception{ "org.json.JSONException", "JSONObject[\"Rules\"] is not a JSONArray." };
    vector<rule> List;
    for (const auto& Item : Rules->Items)
    {
        if (Item.Type != json_value::Object)
            throw java_exception{ "org.json.JSONException", "JSONArray[0] is not a JSONObject." };
        rule Rule;
        string Column = Json_GetString(Item, "Column");
        string Operator = Json_GetString(Item, "Operator");
        Rule.Value = Json_GetString(Item, "Value");
        Rule.Column = Column_Find(Column.c_str());
        if (Rule.Column == Col_XCenter)
            Rule.Column = (size_t)-1; // Not in the list of embARC
        Rule.Op = op::Unknown;
        for (size_t i = 0; i < sizeof(Op_Names) / sizeof(const char*); i++)
            if (Operator == Op_Names[i])
                Rule.Op = (op)i;
        if (Rule.Op == op::MIN || Rule.Op == op::MAX)
        {
            Rule.Int = Java_ParseInt_OrThrow(Rule.Value);
            Rule.Value = to_string(Rule.Int);
        }
        List.push_back(Rule);
    }
    Out_Line("-- CONFORMANCE SUMMARY --\n");
    if (Output.empty())
    {
        time_t Now = time(nullptr);
        struct tm Local;
        #if defined(_WIN32) || defined(_WINDOWS)
            localtime_s(&Local, &Now);
        #else
            localtime_r(&Now, &Local);
        #endif
        char Date[16];
        strftime(Date, sizeof(Date), "%Y-%m-%d", &Local);
        size_t Path_End = Input.size();
        while (Path_End && Input[Path_End - 1] != '/' && Input[Path_End - 1] != '\\')
            Path_End--;
        Output = Input.substr(0, Path_End) + "embarc_cli_conformance_report_" + Date + ".csv";
    }
    ::file F;
    if (!File_Open(F, Output))
    {
        Out_Line("IO Exception in conformance report");
        return;
    }
    string Content = Csv_Line({ "Filename", "Field", "Operator", "Expected Value", "Actual Value", "Result" });
    size_t Count = 0;
    vector<string> Failed;
    try
    {
        for (const auto& Item : Files)
        {
            const file& File = Item.second;
            Count++;
            for (const auto& Rule : List)
            {
                if (Rule.Column == (size_t)-1 || Rule.Op == op::Unknown)
                    throw java_exception{ "java.lang.NullPointerException", string() };
                const column& Column = Columns[Rule.Column];
                string Actual = Cur(File, Rule.Column);
                bool Pass = false;
                int32_t Value, Expected;
                switch (Rule.Op)
                {
                    case op::MIN: IsIntValid(Actual, Value); Pass = Value >= Rule.Int; break;
                    case op::MAX: IsIntValid(Actual, Value); Pass = Value <= Rule.Int; break;
                    case op::EQUALS:
                    case op::NOT_EQUALS:
                        if (Column.Type == t::I)
                        {
                            IsIntValid(Actual, Value);
                            IsIntValid(Rule.Value, Expected);
                            Pass = Value == Expected;
                        }
                        else
                            Pass = Actual == Rule.Value;
                        if (Rule.Op == op::NOT_EQUALS)
                            Pass = !Pass;
                        break;
                    case op::CONTAINS: Pass = Actual.find(Rule.Value) != string::npos; break;
                    case op::STARTS_WITH: Pass = !Actual.compare(0, Rule.Value.size(), Rule.Value); break;
                    case op::ENDS_WITH: Pass = Actual.size() >= Rule.Value.size() && !Actual.compare(Actual.size() - Rule.Value.size(), Rule.Value.size(), Rule.Value); break;
                    case op::NOT_EMPTY: Pass = !Actual.empty(); break;
                    default:;
                }
                if (!Pass && find(Failed.begin(), Failed.end(), File.Name) == Failed.end())
                    Failed.push_back(File.Name);
                Content += Csv_Line({ File.Name, Column.DisplayName, Op_Names[(size_t)Rule.Op], Rule.Value, Actual, Pass ? "Pass" : "Fail" });
            }
        }
    }
    catch (...)
    {
        F.Write((const uint8_t*)Content.data(), Content.size());
        throw;
    }
    F.Write((const uint8_t*)Content.data(), Content.size());
    F.Close();
    Out_Line("Number of Files Tested: " + to_string(Count));
    Out_Line("Number of Failed Files: " + to_string(Failed.size()));
    Out_Line("\n-- Failed Files --\n");
    for (const auto& Name : Failed)
        Out_Line(Name);
    Out_Line("\nConformance report location: " + AbsolutePath(Output));
}

//---------------------------------------------------------------------------
// Changes
size_t Utf16_Length(const string& Value)
{
    size_t Length = 0;
    for (unsigned char c : Value)
    {
        if ((c & 0xC0) != 0x80)
            Length++;
        if ((c & 0xF8) == 0xF0)
            Length++; // Surrogate pair
    }
    return Length;
}

// Edit of the files with the native edit path: in place, only the bytes of the edited fields are written
// Files written again by the native edit (header without room for the new content): nobody to answer in embARC mode, accepted as with -y
bool Rewrite_IsAccepted(const string& /*Question*/)
{
    return true;
}

struct edit_result
{
    bool                        IsEdited = false;
    input_base_uncompressed::edit_moved Moved;
    string                      Message;        // Why the file is not edited
};

// First line of the native message, without the file names
string Native_Message(errors& Errors)
{
    const auto Text = Errors.ErrorMessage();
    size_t Begin = Text.find_first_not_of("\r\n");
    if (Begin == string::npos)
        return string();
    size_t End = Text.find_first_of("\r\n", Begin);
    auto Line = Text.substr(Begin, End == string::npos ? string::npos : End - Begin);
    if (!Line.compare(0, 7, "Error: "))
        Line.erase(0, 7);
    if (!Line.empty() && Line.back() == '.')
        Line.pop_back();
    if (!Line.empty())
        Line[0] = (char)toupper((unsigned char)Line[0]);
    return Line;
}

void Edit_File(input_base_uncompressed& Parser, errors& Errors, const file& File, edit_result& Result)
{
    Errors.ClearErrors();
    if (File_IsLeftover(File.Path))
    {
        Result.Message = "Temporary or backup file left by an edit, file not edited: " + File.Path;
        return;
    }
    filemap FileMap;
    // Only the header is read and written, as the native edit (memory map on Windows)
    #if defined(_WIN32) || defined(_WINDOWS)
        const size_t HeaderSize = 0;
    #else
        const size_t HeaderSize = Parser.HeaderSize();
    #endif
    if (input::OpenInput(FileMap, File.Path, File.FileSize, &Errors, true, HeaderSize))
    {
        Result.Message = "File can not be opened, file not edited: " + File.Path;
        return;
    }
    Parser.FileName = File.Name;
    Parser.FilePath = &File.Path;
    Parser.Edit_Moved = {};
    Parser.Edit_IsDone = false;
    Parser.ClearErrorState();
    Parser.Parse(FileMap);
    Result.Moved = Parser.Edit_Moved;
    if (!Parser.Edit_IsDone) // A file whose image data is not decodable is edited too, as embARC does
    {
        auto Message = Native_Message(Errors);
        if (Message.empty())
            Message = "Error";
        Result.Message = Message + ", file not edited: " + File.Path;
        return;
    }
    Result.IsEdited = true;
}

string Hash_Text(uint32_t Hash)
{
    char Buffer[16];
    snprintf(Buffer, sizeof(Buffer), "%02x", Hash);
    return Buffer;
}

void ApplyChanges(const string& Input, const map<string, file>& Files)
{
    Out_Line("\n-- APPLYING CHANGES FROM INPUT JSON --\n");
    json_value Root;
    if (!Json_Load(Input, Root))
    {
        Out_Line("File not found: input JSON");
        Out_Line("Empty JSON supplied. Exiting.");
        throw java_exception{ "java.lang.NullPointerException", string() };
    }
    vector<pair<size_t, string>> Edits;
    vector<pair<string, string>> Invalid;
    for (const auto& Member : Root.Members)
    {
        if (Member.second.Type != json_value::String)
            throw java_exception{ "org.json.JSONException", "JSONObject[\"" + Member.first + "\"] is not a string." };
        const string& Value = Member.second.Text;
        size_t Col = Column_Find(Member.first.c_str());
        if (Col == Col_XCenter)
            Col = (size_t)-1;
        if (Col == (size_t)-1)
            Invalid.emplace_back(Member.first, "not a valid DPX field");
        else if (!Columns[Col].IsEditable)
            Invalid.emplace_back(Member.first, "not an editable DPX field");
        else if (Utf16_Length(Value) > Columns[Col].Length)
            Invalid.emplace_back(Member.first, "value length exceeds limit");
        else
            Edits.emplace_back(Col, Value);
    }

    // Native edits, the values are checked by the native parser
    map<string, string> Native;
    map<string, size_t> Native_Columns;
    if (Invalid.empty())
    {
        for (const auto& Edit : Edits)
        {
            string FieldName;
            if (Embarc_Column(Columns[Edit.first].Name, FieldName) != embarc_column::Field)
            {
                Invalid.emplace_back(Columns[Edit.first].Name, "not an editable DPX field");
                continue;
            }
            Native[FieldName] = Edit.first == Col_UserData ? input_base_uncompressed::Edit_Escape(Edit.second) : Edit.second;
            Native_Columns[FieldName] = Edit.first;
        }
    }
    unique_ptr<dpx> First;
    errors First_Errors;
    filemap First_FileMap;
    if (Invalid.empty() && !Edits.empty() && !Files.empty())
    {
        // The parser needs a file (endianness of the numbers), opened for reading only: nothing is written
        First.reset(new dpx(&First_Errors));
        First->Edits_Only = true;
        const auto& File = Files.begin()->second;
        if (!input::OpenInput(First_FileMap, File.Path, File.FileSize, nullptr))
            First->Parse(First_FileMap);
        else
            First->Parse(buffer_view());
        First->Edits_Rewrite = make_shared<input_base_uncompressed::edits_rewrite>();
        First->Edits_Rewrite->Question = Rewrite_IsAccepted;
        First->Edits_Rewrite->Run = File_Run_New();
        First->Track_FileCount = Files.size();
        stringstream Messages; // Refused values, one line per edit
        auto Cerr = cerr.rdbuf(Messages.rdbuf());
        const auto IsRefused = First->AddEdits(Native);
        cerr.rdbuf(Cerr);
        First_FileMap.Close(); // Else the file can not be written
        if (IsRefused)
        {
            string Line;
            while (getline(Messages, Line))
            {
                // Edit "name" message.
                if (Line.compare(0, 6, "Edit \""))
                    continue;
                const auto Name_End = Line.find('"', 6);
                if (Name_End == string::npos)
                    continue;
                const auto Name = Line.substr(6, Name_End - 6);
                auto Message = Line.substr(min(Name_End + 2, Line.size()));
                if (!Message.empty() && Message.back() == '.')
                    Message.pop_back();
                const auto Column = Native_Columns.find(Name);
                Invalid.emplace_back(Column == Native_Columns.end() ? Name : string(Columns[Column->second].Name), Message);
            }
            if (Invalid.empty())
                Invalid.emplace_back(string(), "not accepted");
        }
    }
    if (!Invalid.empty())
    {
        Out_Line("Invalid entries in supplied JSON template:");
        for (const auto& Item : Invalid)
            Out("  " + Pad(Item.first + ": " + Item.second, 8) + "\n");
        Out_Line("\nFix invalid JSON entries and try again. Exiting.");
        return;
    }
    if (Edits.empty())
    {
        Out_Line("No valid entries in supplied JSON template. Exiting.");
        return;
    }
    Out_Line("Applying the following edits:");
    for (const auto& Edit : Edits)
        Out("  " + Pad(string(Columns[Edit.first].DisplayName) + ": " + Edit.second, 8) + "\n");

    // Files edited from several threads, results shown in the order of the files
    vector<const file*> List;
    List.reserve(Files.size());
    for (const auto& Item : Files)
        List.push_back(&Item.second);
    vector<edit_result> Results(List.size());
    Threads_Run(List.size(), [&](atomic<size_t>& Next)
    {
        errors Errors;
        unique_ptr<input_base_uncompressed> Parser(new dpx(&Errors));
        Parser->CopyCommon(*First);
        for (size_t i; (i = Next++) < List.size();)
            Edit_File(*Parser, Errors, *List[i], Results[i]);
    });

    // Hashes: the image data is not read when it is not moved (in place edit)
    size_t Success = 0;
    vector<string> Mismatches;
    for (size_t i = 0; i < List.size(); i++)
    {
        const auto& Result = Results[i];
        if (Result.Moved.IsChecked && Result.Moved.Crc_Before != Result.Moved.Crc_After)
            Mismatches.push_back(List[i]->Name + " - Original: " + Hash_Text(Result.Moved.Crc_Before) + " New: " + Hash_Text(Result.Moved.Crc_After));
        if (!Result.Moved.BackupLeft.empty())
            Out_Line("Backup file of an edit which could not be deleted, the file itself is complete: delete this backup file: " + Result.Moved.BackupLeft);
        if (!Result.IsEdited)
        {
            Out_Line(Result.Message);
            Out_Line("Error writing file: " + List[i]->Path);
            continue;
        }
        Success++;
    }
    Out("\n" + Pad("Total DPX files processed:", 35) + to_string(Files.size()) + "\n");
    Out(Pad("Successful edit count:", 35) + to_string(Success) + "\n");
    Out(Pad("Hash before/after match count:", 35) + to_string(Files.size() - Mismatches.size()) + "\n");
    Out(Pad("Hash before/after mismatch count:", 35) + to_string(Mismatches.size()) + "\n");
    if (!Mismatches.empty())
    {
        Out_Line("\nMismatched hashes:");
        for (const auto& Mismatch : Mismatches)
            Out("  " + Pad(Mismatch, 8) + "\n");
    }
}

//---------------------------------------------------------------------------
// Files of the input, as the listing of embARC: hidden files skipped, links followed, no error
void Input_List(const string& Path, vector<file>& List)
{
    vector<FileEntry> Entries;
    if (IsDir(Path.c_str()))
    {
        Directory_List(Path.c_str(), Entries, nullptr, DirectoryList_SkipHidden | DirectoryList_AllFiles | DirectoryList_FollowLinks | DirectoryList_Quiet);
        const auto Begin = Path.size() + !IsPathSeparator(Path.back()); // After the path separator added by the listing
        sort(Entries.begin(), Entries.end(), [Begin](const FileEntry& A, const FileEntry& B) { return Path_Less(A.FileName, B.FileName, Begin); });
    }
    else
        Entries.push_back({ Path, 0 });
    List.resize(Entries.size());
    for (size_t i = 0; i < Entries.size(); i++)
    {
        List[i].Path = std::move(Entries[i].FileName);
        List[i].Name = FileName_Part(List[i].Path);
    }
}

int Run(int argc, const char* argv[])
{
    command_line Line;
    string Error;
    if (!CommandLine_Parse(argc, argv, Line, Error))
    {
        Out_Line("Unexpected exception:" + Error);
        return 0;
    }
    if (Line.Has("help"))
    {
        Help();
        return 0;
    }
    if (Line.Has("mixedAsciiMode"))
    {
        int32_t Mode;
        if (Java_ParseInt(Line.Get("mixedAsciiMode"), Mode) && (Mode == 0 || Mode == 1))
        {
            Mode_AllHex = Mode;
            Out_Line(string("\nMixed ASCII display mode set to: ") + (Mode ? "all hex (1)" : "preserve ASCII (0)"));
        }
        else
            Out_Line("\nInvalid mode value. Use 0 for preserve ASCII or 1 for all hex.");
    }
    if (Line.Args.size() > 1)
    {
        Out_Line("\nToo many arguments\n");
        return 0;
    }
    if (Line.Args.empty())
    {
        Out_Line("\nInput path is missing\n");
        return 0;
    }
    const string& Input = Line.Args[0];
    Out_Line("\nInput Path: " + Input);

    // Headers read from several threads, used in the order of the files
    vector<file> List;
    Input_List(AbsolutePath(Input), List);
    Threads_Run(List.size(), [&](atomic<size_t>& Next)
    {
        filemap FileMap; // Its buffer is kept for the next files
        for (size_t i; (i = Next++) < List.size();)
            File_Read(FileMap, List[i]);
    });
    size_t Valid = 0;
    map<string, file> Files; // A name replaces the previous file having this name
    for (auto& File : List)
    {
        if (File.NotFound)
            Out_Line("File not found checking is dpx");
        if (File.IsInterrupted)
            Out_Line("File whose rewrite in place was interrupted or not undone (edit): it is half written, not read and not edited; its content before the rewrite is in the .rawcooked.orig file next to one of the names of the file (or next to the target of a link): copy this content over the file, then delete the .rawcooked.orig file: " + File.Path);
        if (!File.IsDpx)
            continue;
        Valid++;
        Files[File.Name] = std::move(File);
    }
    const auto Invalid = List.size() - Valid;
    List.clear();
    if (!Valid)
    {
        Out_Line("\nNo valid DPX or MXF files were found.");
        Out_Line("\n-- END --\n");
        return 0;
    }

    bool HasOption = false;
    string CsvPath, JsonPath;
    if (Line.Has("csv"))
    {
        HasOption = true;
        CsvPath = Line.Get("csv");
        Out_Line("\nCSV Output Path: " + CsvPath);
    }
    if (Line.Has("json"))
    {
        HasOption = true;
        JsonPath = Line.Get("json");
        Out_Line("\nJSON Output Path: " + JsonPath);
    }
    if (Files.size() > 1)
    {
        Out_Line("\n-- SEQUENCE SUMMARY --");
        Out(Pad("\nTotal files: ", 18) + to_string(Valid + Invalid));
        Out(Pad("\nDPX files: ", 18) + to_string(Valid));
        Out(Pad("\nNon-DPX files: ", 18) + to_string(Invalid));
        Out_Line("\n");
        Batch(Files);
    }
    if (!CsvPath.empty())
        Csv(CsvPath, Files);
    if (!JsonPath.empty())
        Json(JsonPath, Files);
    if (Line.Has("print"))
    {
        HasOption = true;
        Out_Line("\n-- DPX FILE METADATA --");
        for (const auto& Item : Files)
            Print(Item.second);
    }
    if (Line.Has("conformanceInputJSON"))
    {
        HasOption = true;
        Conformance(Line.Get("conformanceInputJSON"), Line.Get("conformanceOutputCSV"), Files);
    }
    if (Line.Has("applyChangesFromJSON"))
    {
        HasOption = true;
        ApplyChanges(Line.Get("applyChangesFromJSON"), Files);
    }
    if (!HasOption)
    {
        Out_Line("\nNo options specified. Please include at least one option.\n");
        Help();
    }
    Out_Line("\n-- END --\n");
    return 0;
}

bool IsEmbarcName(int argc, const char* argv[])
{
    // Base name, without ".exe", is "embarc" in any case
    if (argc < 1 || !argv[0])
        return false;
    string Name(argv[0]);
    size_t i = Name.size();
    while (i && !IsPathSeparator(Name[i - 1]))
        i--;
    Name.erase(0, i);
    for (auto& c : Name)
        c = (char)tolower((unsigned char)c);
    if (Name.size() > 4 && !Name.compare(Name.size() - 4, 4, ".exe"))
        Name.resize(Name.size() - 4);
    return Name == "embarc";
}

} // namespace

//---------------------------------------------------------------------------
bool Embarc_Cli_IsCommandLine(int argc, const char* argv[])
{
    if (IsEmbarcName(argc, argv))
        return true;

    // Not if a native option is there (an embARC option name may be the value of a native option)
    static const char* const Natives[] =
    {
        "-b", "-c:a", "-c:v", "-coder", "-context", "-d", "-f", "-framerate", "-g", "-h", "-i", "-level", "-loglevel",
        "-map", "-n", "-o", "-r", "-s", "-slicecrc", "-slices", "-threads", "-v", "-y",
    };
    bool HasOption = false;
    for (int i = 1; i < argc; i++)
    {
        const char* Arg = argv[i];
        if (Arg[0] == '-' && Arg[1] == '-')
            return false;
        for (const auto Native : Natives)
            if (!strcmp(Arg, Native))
                return false;
        if (const option* Option = Option_Find(Arg))
        {
            HasOption = true;
            if (Option->HasArg)
                i++; // The value may look like an option
        }
    }
    return HasOption;
}

//---------------------------------------------------------------------------
int Embarc_Cli_Main(int argc, const char* argv[])
{
    #if defined(_WIN32) || defined(_WINDOWS)
        _setmode(_fileno(stdout), _O_BINARY); // Line ends are written as embARC does
    #endif
    Embarc_Name = IsEmbarcName(argc, argv);
    Columns_Init();
    try
    {
        int Result = Run(argc, argv);
        fflush(stdout);
        return Result;
    }
    catch (const java_exception& Exception)
    {
        // embARC stops with the exception
        fflush(stdout);
        string Text = "Exception in thread \"main\" " + Exception.Class + (Exception.Message.empty() ? string() : (": " + Exception.Message)) + NL;
        fwrite(Text.data(), 1, Text.size(), stderr);
        return 1;
    }
    catch (const bad_alloc&)
    {
        // Nothing is allocated here
        fflush(stdout);
        fputs("Error: not enough memory.\n", stderr);
        return 1;
    }
    catch (const exception& Exception)
    {
        fflush(stdout);
        fputs("Error: ", stderr);
        fputs(Exception.what(), stderr);
        fputs(".\n", stderr);
        return 1;
    }
}

#endif
