/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Core/Embarc.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include "Lib/Utils/FileIO/Input_Base.h"
#include "Lib/Utils/Json/Json.h"
#include <cctype>
#include <cstring>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
namespace
{

struct column
{
    const char*                 Column;         // Of embARC
    const char*                 Field;          // nullptr if none
    bool                        IsEditable;     // By embARC
};

// Columns of the header, without the image elements
const column Columns[] =
{
    { "MAGIC_NUMBER",                           "Magic number",                             false },
    { "OFFSET_TO_IMAGE_DATA",                   "Offset to image data",                     false },
    { "VERSION_NUMBER_OF_HEADER_FORMAT",        "Version number",                           false },
    { "TOTAL_IMAGE_FILE_SIZE",                  "Total image file size",                    false },
    { "DITTO_KEY",                              "Ditto key",                                false },
    { "GENERIC_SECTION_HEADER_LENGTH",          "Generic section header length",            false },
    { "INDUSTRY_SPECIFIC_HEADER_LENGTH",        "Industry specific header length",          false },
    { "USER_DEFINED_HEADER_LENGTH",             "User-defined header length",               false },
    { "IMAGE_FILE_NAME",                        "Image filename",                           true },
    { "CREATION_DATETIME",                      "Creation date/time",                       true },
    { "CREATOR",                                "Creator",                                  true },
    { "PROJECT_NAME",                           "Project name",                             true },
    { "COPYRIGHT_STATEMENT",                    "Copyright",                                true },
    { "ENCRYPTION_KEY",                         "Encryption key",                           false },
    { "RESERVED_FILE_INFORMATION_HEADER",       nullptr,                                    false },
    { "IMAGE_ORIENTATION",                      "Image orientation",                        false },
    { "NUMBER_OF_IMAGE_ELEMENTS",               "Number of image elements",                 false },
    { "PIXELS_PER_LINE",                        "Pixels per line",                          false },
    { "LINES_PER_IMAGE_ELEMENT",                "Lines per image element",                  false },
    { "RESERVED_IMAGE_INFORMATION_HEADER",      nullptr,                                    false },
    { "X_OFFSET",                               "X offset",                                 false },
    { "Y_OFFSET",                               "Y offset",                                 false },
    { "X_CENTER",                               "X center",                                 false },
    { "Y_CENTER",                               "Y center",                                 false },
    { "X_ORIGINAL_SIZE",                        "X original size",                          false },
    { "Y_ORIGINAL_SIZE",                        "Y original size",                          false },
    { "SOURCE_IMAGE_FILENAME",                  "Source image filename",                    true },
    { "SOURCE_IMAGE_DATETIME",                  "Source image date/time",                   true },
    { "INPUT_DEVICE_NAME",                      "Input device name",                        true },
    { "INPUT_DEVICE_SERIAL_NUMBER",             "Input device serial number",               true },
    { "BORDER_VALIDITY",                        nullptr,                                    false }, // 4 fields
    { "PIXEL_ASPECT_RATIO",                     nullptr,                                    false }, // 2 fields
    { "X_SCANNED_SIZE",                         "X scanned size",                           false },
    { "Y_SCANNED_SIZE",                         "Y scanned size",                           false },
    { "RESERVED_IMAGE_SOURCE_INFORMATION_HEADER", nullptr,                                  false },
    { "FILM_MFG_ID_CODE",                       "Film manufacturing ID code",               true },
    { "FILM_TYPE",                              "Film type",                                true },
    { "OFFSET_IN_PERFS",                        "Offset in perfs",                          true },
    { "PREFIX",                                 "Prefix",                                   true },
    { "COUNT",                                  "Count",                                    true },
    { "FORMAT",                                 "Format",                                   true },
    { "FRAME_POSITION_IN_SEQUENCE",             "Frame position in sequence",               true },
    { "SEQUENCE_LENGTH",                        "Sequence length",                          true },
    { "HELD_COUNT",                             "Held count",                               true },
    { "FRAME_RATE_OF_ORIGINAL",                 "Frame rate of original",                   true },
    { "SHUTTER_ANGLE_OF_CAMERA",                "Shutter angle of camera in degrees",       true },
    { "FRAME_IDENTIFICATION",                   "Frame identification",                     true },
    { "SLATE_IDENTIFICATION",                   "Slate information",                        true },
    { "RESERVED_MOTION_PICTURE_FILM_INFORMATION_HEADER", nullptr,                           false },
    { "SMTPE_TIMECODE",                         "SMPTE time code",                          false }, // Names as in embARC
    { "SMTPE_USERBITS",                         "SMPTE user bits",                          false },
    { "INTERLACE",                              "Interlace",                                false },
    { "FIELD_NUMBER",                           "Field number",                             false },
    { "VIDEO_SIGNAL_STANDARD",                  "Video signal standard",                    false },
    { "ZERO",                                   nullptr,                                    false },
    { "HORIZONTAL_SAMPLING_RATE",               "Horizontal sampling rate",                 false },
    { "VERTICAL_SAMPLING_RATE",                 "Vertical sampling rate",                   false },
    { "TEMPORAL_SAMPLING_RATE",                 "Temporal sampling rate or frame rate",     false },
    { "TIME_OFFSET",                            "Time offset from sync to first pixel",     false },
    { "GAMMA",                                  "Gamma",                                    false },
    { "BLACK_LEVEL",                            "Black level code value",                   false },
    { "BLACK_GAIN",                             "Black gain",                               false },
    { "BREAKPOINT",                             "Breakpoint",                               false },
    { "REFERENCE_WHITE_LEVEL",                  "Reference white level code value",         false },
    { "INTEGRATION_TIME",                       "Integration time",                         false },
    { "RESERVED_TELEVISION_INFORMATION_HEADER", nullptr,                                    false },
    { "USER_IDENTIFICATION",                    "User identification",                      true },
    { "USER_DEFINED_DATA",                      "User defined data",                        true },
};

// Columns of an image element, their names are followed by _ and the number of the image element (1 to 8)
const column Columns_ImageElement[] =
{
    { "DATA_SIGN",                              "Data sign",                                false },
    { "REFERENCE_LOW_DATA_CODE",                "Reference low data code value",            false },
    { "REFERENCE_LOW_QUANTITY",                 "Reference low quantity represented",       false },
    { "REFERENCE_HIGH_DATA_CODE",               "Reference high data code value",           false },
    { "REFERENCE_HIGH_QUANTITY",                "Reference high quantity represented",      false },
    { "DESCRIPTOR",                             "Descriptor",                               false },
    { "TRANSFER_CHARACTERISTIC",                "Transfer characteristic",                  false },
    { "COLORIMETRIC_SPECIFICATION",             "Colorimetric specification",               false },
    { "BIT_DEPTH",                              "Bit depth",                                false },
    { "PACKING",                                "Packing",                                  false },
    { "ENCODING",                               "Encoding",                                 false },
    { "OFFSET_TO_DATA",                         "Offset to data",                           false },
    { "END_OF_LINE_PADDING",                    "End-of-line padding",                      false },
    { "END_OF_IMAGE_PADDING",                   "End-of-image padding",                     false },
    { "DESCRIPTION_OF_IMAGE_ELEMENT",           "Description of image element",             true },
};

}

//---------------------------------------------------------------------------
embarc_column Embarc_Column(const string& Column, string& FieldName, bool* IsEditable)
{
    FieldName.clear();
    if (IsEditable)
        *IsEditable = false;
    for (const auto& Item : Columns)
        if (Column == Item.Column)
        {
            if (!Item.Field)
                return embarc_column::NotSupported;
            FieldName = Item.Field;
            if (IsEditable)
                *IsEditable = Item.IsEditable;
            return embarc_column::Field;
        }

    // Column of an image element, the fields of the first one have no prefix
    const auto Size = Column.size();
    if (Size < 3 || Column[Size - 2] != '_' || Column[Size - 1] < '1' || Column[Size - 1] > '8')
        return embarc_column::Unknown;
    for (const auto& Item : Columns_ImageElement)
        if (strlen(Item.Column) == Size - 2 && !Column.compare(0, Size - 2, Item.Column))
        {
            if (Column[Size - 1] != '1')
            {
                FieldName = "Image element ";
                FieldName += Column[Size - 1];
                FieldName += " - ";
            }
            FieldName += Item.Field;
            if (IsEditable)
                *IsEditable = Item.IsEditable;
            return embarc_column::Field;
        }
    return embarc_column::Unknown;
}

//---------------------------------------------------------------------------
bool Embarc_Edits_IsJson(const char* Data, size_t Size)
{
    size_t Pos = Size >= 3 && !memcmp(Data, "\xEF\xBB\xBF", 3) ? 3 : 0; // BOM
    while (Pos < Size && (Data[Pos] == ' ' || Data[Pos] == '\t' || Data[Pos] == '\r' || Data[Pos] == '\n'))
        Pos++;
    return Pos < Size && Data[Pos] == '{';
}

//---------------------------------------------------------------------------
bool Embarc_Edits_Parse(const char* Data, size_t Size, vector<pair<string, string>>& Edits, string& Error)
{
    Edits.clear();
    Error.clear();
    json_value Root;
    if (!Json_Parse(Data, Size, Root, Error))
        return false;
    if (Root.Type != json_value::Object)
    {
        Error = "JSON object expected";
        return false;
    }
    for (const auto& Member : Root.Members)
    {
        // embARC accepts texts only, also for the numbers
        if (Member.second.Type != json_value::String)
        {
            Edits.clear();
            Error = "value of \"" + Member.first + "\" is not a text";
            return false;
        }
        string FieldName;
        switch (Embarc_Column(Member.first, FieldName))
        {
            case embarc_column::Field:
                break;
            case embarc_column::NotSupported:
                Edits.clear();
                Error = "column \"" + Member.first + "\" is not supported";
                return false;
            default:
                FieldName = Member.first; // Checked as the key of any edit
        }
        // In the user defined data, the line ends and the backslashes of an edit are escape sequences
        auto IsEscaped = FieldName.size() == 17;
        for (size_t i = 0; IsEscaped && i < 17; i++)
            IsEscaped = tolower((unsigned char)FieldName[i]) == "user defined data"[i];
        Edits.emplace_back(FieldName, IsEscaped ? input_base_uncompressed::Edit_Escape(Member.second.Text) : Member.second.Text);
    }
    return true;
}

//---------------------------------------------------------------------------
bool Embarc_Edits_Load(const string& FileName, vector<pair<string, string>>& Edits, string& Error)
{
    Edits.clear();
    Error.clear();
    filemap FileMap;
    if (FileMap.Open_ReadMode(FileName))
    {
        Error = "file '" + FileName + "' can not be read";
        return false;
    }
    if (!Embarc_Edits_Parse((const char*)FileMap.Data(), FileMap.Size(), Edits, Error))
    {
        Error = "file '" + FileName + "', " + Error;
        return false;
    }
    return true;
}
