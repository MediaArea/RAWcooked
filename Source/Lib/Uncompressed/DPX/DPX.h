/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef DPXH
#define DPXH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/CoDec/FFV1/FFV1_Frame.h"
#include "Lib/Utils/FileIO/Input_Base.h"
#include <cstdint>
#include <cstddef>
//---------------------------------------------------------------------------

namespace dpx_issue
{
    namespace undecodable { enum code : uint8_t; }
    namespace unsupported { enum code : uint8_t; }
    namespace invalid     { enum code : uint8_t; }
}

struct dpx_userdefined;

class dpx : public input_base_uncompressed_video
{
public:
    dpx(errors* Errors = nullptr);
    ~dpx();

    // Common
    void                        CopyCommonParser(const input_base_uncompressed& Parser);

    // General info
    string                      Flavor_String();
    bool                        OffsetToData_IsIncoherent = false; // Offset to image data of the file used instead of the one of the image element (not decodable by RAWcooked 26.11 and older)

    // Flavors
    ENUM_BEGIN(flavor)
        Raw_RGB_8,
        Raw_RGB_10_FilledA_LE,
        Raw_RGB_10_FilledA_BE,
        Raw_RGB_12_FilledA_LE,
        Raw_RGB_12_Packed_BE,
        Raw_RGB_12_FilledA_BE,
        Raw_RGB_16_LE,
        Raw_RGB_16_BE,
        Raw_RGBA_8,
        Raw_RGBA_10_FilledA_LE,
        Raw_RGBA_10_FilledA_BE,
        Raw_RGBA_12_FilledA_LE,
        Raw_RGBA_12_Packed_BE,
        Raw_RGBA_12_FilledA_BE,
        Raw_RGBA_16_LE,
        Raw_RGBA_16_BE,
        Raw_Y_8,
        Raw_Y_10_FilledA_BE,
        Raw_Y_10_FilledB_BE,
        Raw_Y_12_Packed_BE,
        Raw_Y_16_LE,
        Raw_Y_16_BE,
    ENUM_END(flavor)

    enum class feature
    {
        BlockSpan = 8,
        VFlip,
        Altern,
        NoLinePadding, // Decoding only, see LinePadding()
    };

    // Header (generic and industry specific)
    size_t                      HeaderSize() { return 2048; }
    static bool                 Field_Location(const string& Name, unsigned& Offset, unsigned& Size); // Place in the header of the field having this name (as in ListMetadata()), Size is 0 for the user defined data (up to the end of the user defined header); false if not a field
    static bool                 IsRewriteBackup(const uint8_t* Data, size_t Size, uint64_t FileSize); // The first Size bytes (8 or more) of a file of FileSize bytes may be the backup of a DPX file written again in place by an edit: a DPX file whose image data is in the file after the generic header (a condition of such an edit)

    // Info about flavors
    static size_t               BytesPerBlock(flavor Flavor);
    static size_t               PixelsPerBlock(flavor Flavor); // Need no overlap every x pixels
    static size_t               LinePadding(uint64_t Flavor, size_t Width); // Bytes from the end of the image data of a line to the next 32-bit boundary, 8-bit and 16-bit components only, 0 if the flavor has the feature NoLinePadding
    static bool                 MayHavePaddingBits(flavor Flavor);
    static bool                 MayHavePaddingBits(flavor Flavor, size_t Width) { return MayHavePaddingBits(Flavor) || LinePadding((uint64_t)Flavor, Width); } // With the ends of lines
    inline static bool          IsVFlip(uint64_t Flavor) { return Flavor & ((uint64_t)1 << (int)feature::VFlip); }
    inline static bool          IsAltern(uint64_t Flavor) { return Flavor & ((uint64_t)1 << (int)dpx::feature::Altern); }

private:
    void                        ParseBuffer();
    void                        BufferOverflow();
    void                        ConformanceCheck();
    void                        Undecodable(dpx_issue::undecodable::code Code) { input_base::Undecodable((error::undecodable::code)Code); }
    void                        Unsupported(dpx_issue::unsupported::code Code) { input_base::Unsupported((error::unsupported::code)Code); }
    void                        Invalid(dpx_issue::invalid::code Code) { input_base::Invalid((error::invalid::code)Code); }

    // Edit
    void                        AddEditsParser(map<string, string>& Edits);
    string                      ListEditsParser();
    void                        Edit();
    bool                        Edit_IsEscapedParser(const string& Name);
    map<unsigned, buffer>       Edits; // Numbers in the endianness of the first file
    map<unsigned, buffer>       Edits_OtherEndianness; // Created only if a file does not have the endianness of the first file
    map<unsigned, string>       Edits_Variable; // Values with variables, the content of the field is created for each file
    bool                        Edits_IsBigEndian = false;
    map<unsigned, string>       Edits_UserDefined; // User identification and user defined data (values may have variables): the size of the header may change, the file is then rewritten
    bool                        Edit_UserDefined_Prepare(dpx_userdefined& Plan); // True if the file can not be edited (the error is set), nothing is written
    bool                        Edit_UserDefined_Apply(const dpx_userdefined& Plan); // True if something is written in the file, in place

    // Metadata
    void                        ListMetadataParser(vector<metadata_field>& Fields);
    void                        GetMetadataParser(vector<string>& Values, vector<bool>* Missing, vector<bool>* Described);

    // Rules
    void                        ListRulesParser(vector<metadata_rule>& Rules, size_t Fields_Offset);
    void                        CheckRulesParser(const vector<string>& Values, size_t Fields_Offset, const rule_file& File, rule_sets RuleSets, vector<uint16_t>& Violations);
    bool                        CheckRuleParser(const string& Name, const string& Value, rule_sets RuleSets, size_t Fields_Offset, metadata_rule& Rule, const rule_file* File);
    string                      ListRulesParser_Help();

    // Comparison
    uint8_t*                    HeaderCopy = NULL;
    uint64_t                    HeaderCopy_Info; // 0-11: buffer size - 1, 12: ignore offsets to data image 

    // Temp
    buffer                      In;
    size_t                      In_FirstNonZero;
};

string DPX_Flavor_String(uint8_t Flavor);

//---------------------------------------------------------------------------
#endif
