/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <cmath>
#include <cstring>
#include <iostream>
extern "C"
{
#include "md5.h"
}
#include "Lib/Utils/FileIO/FileIO.h"
#include "Lib/Uncompressed/HashSum/HashSum.h"
#include "Lib/Utils/FileIO/Input_Base.h"
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include "Lib/Utils/MD5/MD5_Lanes.h"
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
input_base::input_base(parser ParserCode_) :
    ParserCode(ParserCode_)
{
}

//---------------------------------------------------------------------------
input_base::input_base(errors* Errors_Source, parser ParserCode_) :
    ParserCode(ParserCode_),
    Errors(Errors_Source)
{
}

//---------------------------------------------------------------------------
input_base::~input_base()
{
}

//---------------------------------------------------------------------------
bool input_base::Parse(filemap* FileMap_Source, const buffer_view& Buffer_Source, size_t FileSize_Source)
{
    FileMap = FileMap_Source;
    FileMap2 = nullptr;
    FileSize = FileSize_Source == (size_t)-1 ? Buffer_Source.Size() : FileSize_Source;
    Buffer = Buffer_Source;
    HashComputed = false;

    ParseBuffer_Init();
    ParseBuffer();
    if (IsDetected())
        Hash();

    return !IsDetected();
}

//---------------------------------------------------------------------------
void input_base::Hash()
{
    if (!Actions[Action_Hash] || HashComputed)
        return;

    // MD5, in SIMD lanes with the files hashed by other threads at the same time
    {
        MD5_CTX MD5;
        MD5_Init(&MD5);

        md5_part Part{ Buffer.Data(), Buffer.Size() };
        MD5_Update_Lanes(&MD5, &Part, 1, Hash_Batch);

        MD5_Final(HashValue.data(), &MD5);
        if (Hashes && !FileName.empty())
            Hashes->FromFile(FileName, HashValue);
    }
    HashComputed = true;
}

//---------------------------------------------------------------------------
void input_base::Hash_Batch_Flush(bool Begin)
{
    MD5_Lanes_Flush(Begin);
}

//---------------------------------------------------------------------------
size_t input_base::Hash_Batch_Count(size_t ThreadCount)
{
    if (ThreadCount < MD5_Lanes_Batch_Min)
        return 0;
    auto Count = MD5_Lanes_Count();
    return ThreadCount < Count ? ThreadCount : Count;
}

//---------------------------------------------------------------------------
// Common
#define TEST_BUFFEROVERFLOW(_SIZE) \
    if (Buffer_Offset + _SIZE - 1 >= Buffer.Size()) \
    { \
        SetBufferOverflow(); \
        return 0; \
    } \

//---------------------------------------------------------------------------
uint8_t input_base::Get_X1()
{
    TEST_BUFFEROVERFLOW(1);

    uint8_t ToReturn = Buffer[Buffer_Offset];
    Buffer_Offset ++;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint16_t input_base::Get_L2()
{
    TEST_BUFFEROVERFLOW(2);

    uint16_t ToReturn = Buffer[Buffer_Offset + 0] | (Buffer[Buffer_Offset + 1] << 8);
    Buffer_Offset += 2;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint16_t input_base::Get_B2()
{
    TEST_BUFFEROVERFLOW(2);

    uint16_t ToReturn = (Buffer[Buffer_Offset + 0] << 8) | Buffer[Buffer_Offset + 1];
    Buffer_Offset += 2;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint32_t input_base::Get_L4()
{
    TEST_BUFFEROVERFLOW(4);

    uint32_t ToReturn = Buffer[Buffer_Offset + 0] | (Buffer[Buffer_Offset + 1] << 8) | (Buffer[Buffer_Offset + 2] << 16) | (Buffer[Buffer_Offset + 3] << 24);
    Buffer_Offset += 4;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint32_t input_base::Get_B4()
{
    TEST_BUFFEROVERFLOW(4);

    uint32_t ToReturn = (Buffer[Buffer_Offset + 0] << 24) | (Buffer[Buffer_Offset + 1] << 16) | (Buffer[Buffer_Offset + 2] << 8) | Buffer[Buffer_Offset + 3];
    Buffer_Offset += 4;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint64_t input_base::Get_L8()
{
    TEST_BUFFEROVERFLOW(8);

    uint64_t ToReturn = ((uint64_t)Buffer[Buffer_Offset + 0]) | (((uint64_t)Buffer[Buffer_Offset + 1]) << 8) | (((uint64_t)Buffer[Buffer_Offset + 2]) << 16) | (((uint64_t)Buffer[Buffer_Offset + 3]) << 24) | (((uint64_t)Buffer[Buffer_Offset + 4]) << 32) | (((uint64_t)Buffer[Buffer_Offset + 5]) << 40) | (((uint64_t)Buffer[Buffer_Offset + 6]) << 48) | (((uint64_t)Buffer[Buffer_Offset + 7]) << 56);
    Buffer_Offset += 8;
    return ToReturn;
}

//---------------------------------------------------------------------------
uint64_t input_base::Get_B8()
{
    TEST_BUFFEROVERFLOW(8);

    uint64_t ToReturn = ((uint64_t)Buffer[Buffer_Offset + 0] << 56) | ((uint64_t)Buffer[Buffer_Offset + 1] << 48) | ((uint64_t)Buffer[Buffer_Offset + 2] << 40) | ((uint64_t)Buffer[Buffer_Offset + 3] << 32) | (((uint64_t)Buffer[Buffer_Offset + 4]) << 24) | (((uint64_t)Buffer[Buffer_Offset + 5]) << 16) | (((uint64_t)Buffer[Buffer_Offset + 6]) << 8) | ((uint64_t)Buffer[Buffer_Offset + 7]);
    Buffer_Offset += 8;
    return ToReturn;
}

//---------------------------------------------------------------------------
long double input_base::Get_BF10()
{
    TEST_BUFFEROVERFLOW(10);

    //sign          1 bit
    //exponent     15 bit
    //integer?      1 bit
    //significand  63 bit

    //Retrieving data
    uint16_t Integer1 = Get_B2();
    uint64_t Integer2 = Get_B8();

    //Retrieving elements
    bool     Sign = (Integer1 & 0x8000) ? true : false;
    uint16_t Exponent = Integer1 & 0x7FFF;
    uint64_t Mantissa = Integer2 & 0x7FFFFFFFFFFFFFFFLL; //Only 63 bits, 1 most significant bit is explicit
    //Some computing
    if (Exponent == 0 || Exponent == 0x7FFF)
        return 0; //These are denormalised numbers, NANs, and other horrible things
    Exponent -= 0x3FFF; //Bias
    long double ToReturn = (((long double)Mantissa) / 9223372036854775808.0 + 1.0)*std::pow((float)2, (int)Exponent); //(1+Mantissa) * 2^Exponent
    if (Sign)
        ToReturn = -ToReturn;

    return (long double)ToReturn;
}

//---------------------------------------------------------------------------
double input_base::Get_XF4()
{
    TEST_BUFFEROVERFLOW(4);

    // sign          1 bit
    // exponent      8 bit
    // significand  23 bit

    // Retrieving data
    uint32_t Integer = Get_X4();

    // Retrieving elements
    bool     Sign = (Integer >> 31) ? true : false;
    uint32_t Exponent = (Integer >> 23) & 0xFF;
    uint32_t Mantissa = Integer & 0x007FFFFF;

    // Some computing
    if (Exponent == 0 || Exponent == 0xFF)
        return 0; // These are denormalised numbers, NANs, and other horrible things
    Exponent -= 0x7F; // Bias
    double Answer = (((double)Mantissa) / 8388608 + 1.0)*std::pow((double)2, (int)Exponent); // (1+Mantissa) * 2^Exponent
    if (Sign)
        Answer = -Answer;

    return Answer;
}

//---------------------------------------------------------------------------
uint64_t input_base::Get_EB()
{
    TEST_BUFFEROVERFLOW(1);

    uint64_t ToReturn = Buffer[Buffer_Offset];
    if (!ToReturn)
        return (uint64_t)-1; // Out of specifications, consider the value as Unlimited
    uint64_t s = 0;
    while (!(ToReturn&(((uint64_t)1) << (7 - s))))
        s++;
    ToReturn ^= (((uint64_t)1) << (7 - s));
    TEST_BUFFEROVERFLOW(1 + s);
    uint64_t UnknownValue = (((uint64_t)1) << ((s + 1) * 7)) - 1;
    while (s)
    {
        ToReturn <<= 8;
        Buffer_Offset++;
        s--;
        ToReturn |= Buffer[Buffer_Offset];
    }
    if (ToReturn==UnknownValue)
        ToReturn=(uint64_t)-1; // Unknown size
    Buffer_Offset++;

    return ToReturn;
}

//---------------------------------------------------------------------------
void input_base::Error(error::type Type, error::generic::code Code, const string* Detail)
{
    if (HasBufferOverflow() || !IsDetected())
        return; // Next errors are not real, due to buffer overflow
    if (!HasErrors())
    {
        switch (Type)
        {
            case error::type::Undecodable:
            case error::type::Unsupported:
                SetErrors();
                break;
            default:;
        }
    }
    if (Errors)
    {
        Errors->Error(ParserCode, Type, Code);
        if (Detail)
            Errors->Error(ParserCode, Type, Code, *Detail);
    }
}

//---------------------------------------------------------------------------
uncompressed::uncompressed(bool IsSequence_) :
    IsSequence(IsSequence_)
{
}

//---------------------------------------------------------------------------
uncompressed::~uncompressed()
{
}

//---------------------------------------------------------------------------
void unknown::ParseBuffer()
{
    SetDetected();
    SetSupported();
    RegisterAsAttachment();
}

//---------------------------------------------------------------------------
void input_base_uncompressed::ParseBuffer_Init()
{
    // Nothing from the previous file, e.g. its flavor if this one is not supported
    Flavor = (decltype(Flavor))-1;
    FrameWidth = 0;
    FrameHeight = 0;
    FrameOrientation = 0;
    FrameBitDepth = 0;
    Edit_IsPossible = false;
}

//---------------------------------------------------------------------------
void input_base_uncompressed::CopyCommon(const input_base_uncompressed& Parser)
{
    RAWcooked = Parser.RAWcooked;
    Track_FileCount = Parser.Track_FileCount;
    Edits_RuleSets = Parser.Edits_RuleSets;
    Edits_Only = Parser.Edits_Only;
    RuleExceptions = Parser.RuleExceptions;
    Edits_Rewrite = Parser.Edits_Rewrite;
    CustomRules = Parser.CustomRules;
    CustomRules_Fields = Parser.CustomRules_Fields;
    CustomRules_Offset = Parser.CustomRules_Offset;
    SetDetected();
    SetSupported();

    CopyCommonParser(Parser);
}

//---------------------------------------------------------------------------
size_t input_base_uncompressed::SliceCount(bool LimitedSlices)
{
    if (Actions[Action_VulkanEncoder])
        return 0; // Encoder default

    // Computing optimal count of slices. TODO: agree with everyone about the goal and/or permit multiple formulas
    // Current idea:
    // - have some SIMD compatible slice count (e.g. AVX-512 has 16 32-bit blocks, let's take multiples of 16)
    // - each slice has around 256 KiB of data, there is a similar risk of losing 1 LTO block (correction code per block, to be confirmed but looks like a 256 KiB block size is classic and LTFS 2.4 spec indicates 512 KiB in the example)
    // This leads to:
    // SD: 16 slices (10-bit) or 32 slices (16-bit)
    // HDReady: 32 slices (10-bit) or 64 slices (16-bit)
    // HD/2K: 128 slices (10-bit) or 256 slices (16-bit)
    // UHD/4K: 512 slices (10-bit) or 1024 slices (16-bit)
    // FFmpeg encoder before 8.0 (2x more slices per line than per column and 32 slices per column are not accepted):
    // SD/HDReady: 16 slices (10-bit) or 24 slices (16-bit)
    // HD/2K: 64 slices (10-bit) or 96 slices (16-bit)
    // UHD/4K: 256 slices (10-bit) or 384 slices (16-bit)
    enum { SD, HDReady, HD, UHD } Size;
    if (FrameWidth >= 2880) // more than 3/2 of 1920, oversampled HD is not included
        Size = UHD;
    else if (FrameWidth >= 1440) // more than 2/3 of 1920, so e.g. DV100 is included
        Size = HD;
    else if (FrameWidth >= 960) // more than 4/3 of 720, so e.g. DVCPRO HD 720p is included
        Size = HDReady;
    else
        Size = SD;
    auto Is16Bit = FrameBitDepth > 10;
    size_t num_h_slices, num_v_slices;
    if (LimitedSlices)
    {
        num_v_slices = Size == UHD ? 16 : Size == HD ? 8 : 4;
        num_h_slices = Is16Bit ? num_v_slices * 3 / 2 : num_v_slices; // 1.5x more slices if 16-bit
    }
    else
    {
        int Count_Log2 = Size == UHD ? 9 : Size == HD ? 7 : Size == HDReady ? 5 : 4;
        if (Is16Bit)
            Count_Log2++; // 2x more slices if 16-bit
        num_v_slices = (size_t)1 << (Count_Log2 / 2);
        num_h_slices = (size_t)1 << ((Count_Log2 + 1) / 2);
    }

    // At least 2 pixels per slice in each direction
    if (num_h_slices > FrameWidth / 2)
        num_h_slices = FrameWidth / 2;
    if (num_v_slices > FrameHeight / 2)
        num_v_slices = FrameHeight / 2;

    // Layout accepted by the FFmpeg encoder: num_v_slices <= num_h_slices <= 2 * num_v_slices and num_v_slices <= 32 (num_h_slices < 2 * num_v_slices and num_v_slices < 32 before FFmpeg 8.0)
    if (num_v_slices > num_h_slices)
        num_v_slices = num_h_slices;
    if (!num_v_slices)
        return 1;
    auto num_h_slices_Max = 2 * num_v_slices - (LimitedSlices ? 1 : 0);
    if (num_h_slices > num_h_slices_Max)
        num_h_slices = num_h_slices_Max;

    return num_h_slices * num_v_slices;
}

//---------------------------------------------------------------------------
// Variables in the value of an edit
static const char* const Edit_Variable_Names[] =
{
    "%FileName%",
    "%FramePosition%",
    "%FrameCount%",
};
static const size_t Edit_Variable_Count = sizeof(Edit_Variable_Names) / sizeof(const char*);

//---------------------------------------------------------------------------
// Variable at this position of the value of an edit, Edit_Variable_Count if none
static size_t Edit_Variable_Find(const string& Value, size_t Pos)
{
    for (size_t i = 0; i < Edit_Variable_Count; i++)
        if (!Value.compare(Pos, strlen(Edit_Variable_Names[i]), Edit_Variable_Names[i]))
            return i;
    return Edit_Variable_Count;
}

//---------------------------------------------------------------------------
string input_base_uncompressed::Edit_Escape(const string& Value)
{
    string Result;
    Result.reserve(Value.size());
    for (const auto Char : Value)
        switch (Char)
        {
        case '\\': Result += "\\\\"; break;
        case '\n': Result += "\\n"; break;
        case '\r': Result += "\\r"; break;
        case '\t': Result += "\\t"; break;
        default: Result += Char;
        }
    return Result;
}

//---------------------------------------------------------------------------
bool input_base_uncompressed::Edit_Unescape(string& Value)
{
    size_t Out = 0;
    for (size_t Pos = 0; Pos < Value.size(); Pos++)
    {
        auto Char = Value[Pos];
        if (Char == '\\')
        {
            if (++Pos == Value.size())
                return false;
            switch (Value[Pos])
            {
            case '\\': break;
            case 'n': Char = '\n'; break;
            case 'r': Char = '\r'; break;
            case 't': Char = '\t'; break;
            default: return false;
            }
        }
        Value[Out++] = Char;
    }
    Value.resize(Out);
    return true;
}

//---------------------------------------------------------------------------
bool input_base_uncompressed::Edit_HasVariable(const string& Value)
{
    for (auto Pos = Value.find('%'); Pos != string::npos; Pos = Value.find('%', Pos + 1))
        if (Edit_Variable_Find(Value, Pos) != Edit_Variable_Count)
            return true;
    return false;
}

//---------------------------------------------------------------------------
string input_base_uncompressed::Edit_Variables(const string& Value, const string& FileName, uint64_t FramePosition, uint64_t FrameCount)
{
    string Result;
    size_t Begin = 0;
    for (auto Pos = Value.find('%'); Pos != string::npos; Pos = Value.find('%', Pos))
    {
        const auto Variable = Edit_Variable_Find(Value, Pos);
        if (Variable == Edit_Variable_Count)
        {
            Pos++; // Kept as is
            continue;
        }
        Result.append(Value, Begin, Pos - Begin);
        switch (Variable)
        {
        case 0:
        {
            const auto Name_Pos = FileName.find_last_of("/\\");
            Result.append(FileName, Name_Pos == string::npos ? 0 : Name_Pos + 1, string::npos); // Without directory
            break;
        }
        case 1: Result += to_string(FramePosition); break;
        default: Result += to_string(FrameCount);
        }
        Pos += strlen(Edit_Variable_Names[Variable]);
        Begin = Pos;
    }
    Result.append(Value, Begin, string::npos);
    return Result;
}

//---------------------------------------------------------------------------
int input_base_uncompressed::AddEdits(const map<string, string>& Edits_Wanted)
{
    return AddEdits(Edits_Wanted, 0);
}

//---------------------------------------------------------------------------
int input_base_uncompressed::AddEdits(const map<string, string>& Edits_Wanted, rule_sets RuleSets, bool IsEdited)
{
    Edits_RuleSets = RuleSets;
    auto Edits = Edits_Wanted; // The parser removes the edits it handles, the edits wanted must stay for the next sequences
    AddEditsParser(Edits);

    // A value accepted by the parser must not violate a rule (a value with variables is checked for each file)
    if (RuleSets)
        for (const auto& Edit : Edits_Wanted) {
            metadata_rule Rule;
            if (Edits.find(Edit.first) == Edits.end() && !Edit_HasVariable(Edit.second) && CheckRule(Edit.first, Edit.second, RuleSets, Rule))
                Edits[Edit.first] = string("violates the ") + RuleSet_Name(Rule.RuleSet, CustomRules.get()) + " rules (" + Rule.Message + ')';
        }

    auto HasUnknownName = false;
    for (auto& Edit : Edits) {
        cerr << "Edit \"" << Edit.first;
        if (Edit.second.empty()) {
            cerr << "\" unknown." << endl;
            HasUnknownName = true;
        }
        else {
            cerr << "\" " << Edit.second << '.' << endl;
        }
    }
    if (HasUnknownName)
        cerr << "See --help-edit for the list of keys." << endl;

    auto WillEdit = !Edits.empty();
    if (!WillEdit && IsEdited)
        Edit(); // If the first file can not be edited, the other files are edited, as after another file which can not be edited (the error is checked by the caller)
    return WillEdit;
}

int input_base_uncompressed::ListEdits()
{
    cout << ListEditsParser();
    return 0;
}

//---------------------------------------------------------------------------
static const size_t Metadata_Common_Count = 4; // Fields common to all formats, before the ones of the parser

//---------------------------------------------------------------------------
void input_base_uncompressed::ListMetadata(vector<metadata_field>& Fields)
{
    // Common to all formats
    Fields.clear();
    Fields.push_back({ "Format", "Format", nullptr, metadata_field::Text, 0, 0 });
    Fields.push_back({ "Format", "Width", "pixels", metadata_field::Unsigned, 0, 0 });
    Fields.push_back({ "Format", "Height", "pixels", metadata_field::Unsigned, 0, 0 });
    Fields.push_back({ "Format", "Bit depth", nullptr, metadata_field::Unsigned, 0, 0 });

    ListMetadataParser(Fields);
}

//---------------------------------------------------------------------------
size_t input_base_uncompressed::ListMetadata_CommonCount()
{
    return Metadata_Common_Count;
}

//---------------------------------------------------------------------------
static const char* const RuleSet_Names[] =
{
    "SMPTE-C",
    "FADGI-SR",
    "FADGI-R",
    "FADGI-O",
    "Custom",
};
static_assert(RuleSet_Count == sizeof(RuleSet_Names) / sizeof(const char*), IncoherencyMessage);
static const char* const RuleSet_Options[] =
{
    "--rules-smpte-c",
    "--rules-fadgi-sr",
    "--rules-fadgi-r",
    "--rules-fadgi-o",
    "--rules-file",
};
static_assert(RuleSet_Count == sizeof(RuleSet_Options) / sizeof(const char*), IncoherencyMessage);

//---------------------------------------------------------------------------
const char* RuleSet_Name(rule_set RuleSet, const custom_rules* Custom)
{
    if (RuleSet == RuleSet_Custom && Custom && !Custom->Name.empty())
        return Custom->Name.c_str();
    return RuleSet < RuleSet_Count ? RuleSet_Names[RuleSet] : "";
}

//---------------------------------------------------------------------------
const char* RuleSet_Option(rule_set RuleSet)
{
    return RuleSet < RuleSet_Count ? RuleSet_Options[RuleSet] : "";
}

//---------------------------------------------------------------------------
rule_sets RuleSets_Set(rule_sets RuleSets, rule_set RuleSet, bool Value)
{
    if (RuleSet >= RuleSet_Max)
        return RuleSet >= RuleSet_Count ? RuleSets : (rule_sets)(Value ? RuleSets | (1 << RuleSet) : RuleSets & ~(1 << RuleSet)); // Not linked to the other rule sets

    // Each rule set activates the previous one
    if (Value)
        return (rule_sets)(RuleSets | (((rule_sets)1 << (RuleSet + 1)) - 1));
    return (rule_sets)(RuleSets & ((((rule_sets)1 << RuleSet) - 1) | ~RuleSets_All));
}

//---------------------------------------------------------------------------
struct rule_exception_info
{
    rule_set                    RuleSet;
    const char*                 Option;
    const char*                 Description;
};
static const rule_exception_info RuleException_Infos[] =
{
    { RuleSet_FADGI_SR, "--rules-fadgi-sr-allow-smpte-date", "Creation date/time: SMPTE date and time (yyyy:mm:dd:hh:mm:ssLTZ) also accepted" },
    { RuleSet_FADGI_R,  "--rules-fadgi-r-allow-smpte-date",  "Source image date/time: SMPTE date and time (yyyy:mm:dd:hh:mm:ssLTZ) also accepted" },
};
static_assert(RuleException_Max == sizeof(RuleException_Infos) / sizeof(rule_exception_info), IncoherencyMessage);

//---------------------------------------------------------------------------
rule_set RuleException_RuleSet(rule_exception Exception)
{
    return Exception < RuleException_Max ? RuleException_Infos[Exception].RuleSet : RuleSet_Max;
}

//---------------------------------------------------------------------------
const char* RuleException_Option(rule_exception Exception)
{
    return Exception < RuleException_Max ? RuleException_Infos[Exception].Option : "";
}

//---------------------------------------------------------------------------
const char* RuleException_Description(rule_exception Exception)
{
    return Exception < RuleException_Max ? RuleException_Infos[Exception].Description : "";
}

//---------------------------------------------------------------------------
static const char* const CustomRule_OperatorNames[] =
{
    "MIN",
    "MAX",
    "EQUALS",
    "NOT_EQUALS",
    "CONTAINS",
    "STARTS_WITH",
    "ENDS_WITH",
    "NOT_EMPTY",
};
static_assert(custom_rule::Op_Max == sizeof(CustomRule_OperatorNames) / sizeof(const char*), IncoherencyMessage);

//---------------------------------------------------------------------------
const char* CustomRule_OperatorName(custom_rule::op Operator)
{
    return Operator < custom_rule::Op_Max ? CustomRule_OperatorNames[Operator] : "";
}

//---------------------------------------------------------------------------
string CustomRule_Message(custom_rule::op Operator, const string& Value)
{
    switch (Operator)
    {
    case custom_rule::Min: return Value + " or more expected";
    case custom_rule::Max: return Value + " or less expected";
    case custom_rule::Equals: return '"' + Value + "\" expected";
    case custom_rule::NotEquals: return "other than \"" + Value + "\" expected";
    case custom_rule::Contains: return "text with \"" + Value + "\" expected";
    case custom_rule::StartsWith: return "text starting with \"" + Value + "\" expected";
    case custom_rule::EndsWith: return "text ending with \"" + Value + "\" expected";
    default: return "value expected";
    }
}

//---------------------------------------------------------------------------
// Number of a custom rule or of a field, false if the text is not only a number
static bool CustomRule_Number(const string& Text, long double& Number)
{
    if (Text.empty() || Text.find_first_not_of("0123456789+-.eE") != string::npos)
        return false; // Also the texts read as a number by strtold (spaces before, hexadecimal, infinity)
    char* End;
    Number = strtold(Text.c_str(), &End);
    return End == Text.c_str() + Text.size();
}

//---------------------------------------------------------------------------
bool CustomRule_IsViolated(const custom_rule& Rule, const string& Value, metadata_field::type Type)
{
    switch (Rule.Operator)
    {
    case custom_rule::Min:
    case custom_rule::Max:
    {
        // A value which is not set or which is not a number violates the rule
        long double Number, Expected;
        if (!CustomRule_Number(Value, Number) || !CustomRule_Number(Rule.Value, Expected))
            return true;
        return Rule.Operator == custom_rule::Min ? Number < Expected : Number > Expected;
    }
    case custom_rule::Equals:
    case custom_rule::NotEquals:
    {
        // Numbers are compared as numbers (e.g. 010 and 10)
        long double Number, Expected;
        const auto IsEqual = (Type == metadata_field::Unsigned || Type == metadata_field::Float) && CustomRule_Number(Value, Number) && CustomRule_Number(Rule.Value, Expected) ? Number == Expected : Value == Rule.Value;
        return IsEqual != (Rule.Operator == custom_rule::Equals);
    }
    case custom_rule::Contains:
        return Value.find(Rule.Value) == string::npos;
    case custom_rule::StartsWith:
        return Value.compare(0, Rule.Value.size(), Rule.Value) != 0;
    case custom_rule::EndsWith:
        return Value.size() < Rule.Value.size() || Value.compare(Value.size() - Rule.Value.size(), string::npos, Rule.Value) != 0;
    default:
        return Value.empty();
    }
}

//---------------------------------------------------------------------------
// Names of fields are compared as the keys of the edits
static bool Metadata_SameName(const char* Name, const string& Name_Lower)
{
    if (!Name || strlen(Name) != Name_Lower.size())
        return false;
    for (size_t i = 0; i < Name_Lower.size(); i++)
        if ((char)tolower((unsigned char)Name[i]) != Name_Lower[i])
            return false;
    return true;
}

//---------------------------------------------------------------------------
void input_base_uncompressed::SetCustomRules(const shared_ptr<const custom_rules>& Rules)
{
    CustomRules = Rules;
    CustomRules_Fields.clear();
    CustomRules_Offset = 0;
    if (!Rules)
        return;

    // Field of each rule: a field of the format, else a field common to all formats (a format may have a field with the name of a common field)
    vector<metadata_field> Fields;
    ListMetadata(Fields);
    for (size_t i = 0; i < Rules->Rules.size(); i++)
    {
        auto Name_Lower = Rules->Rules[i].Column;
        for (auto& Char : Name_Lower)
            Char = (char)tolower((unsigned char)Char);
        auto Field = Fields.size();
        for (size_t j = Metadata_Common_Count; j < Fields.size() && Field == Fields.size(); j++)
            if (Metadata_SameName(Fields[j].Name, Name_Lower))
                Field = j;
        for (size_t j = 0; j < Metadata_Common_Count && j < Fields.size() && Field == Fields.size(); j++)
            if (Metadata_SameName(Fields[j].Name, Name_Lower))
                Field = j;
        if (Field < Fields.size())
            CustomRules_Fields.push_back({ i, Field, Fields[Field].Type, Fields[Field].Name });
    }
    vector<metadata_rule> List;
    ListRulesParser(List, Metadata_Common_Count);
    CustomRules_Offset = List.size();
    if (CustomRules_Offset + CustomRules_Fields.size() > 0xFFFF)
        CustomRules_Fields.resize(0xFFFF - CustomRules_Offset); // Positions of rules are 16-bit numbers
}

//---------------------------------------------------------------------------
void input_base_uncompressed::ListRules(vector<metadata_rule>& Rules)
{
    Rules.clear();
    ListRulesParser(Rules, Metadata_Common_Count);
    for (const auto& Item : CustomRules_Fields)
        Rules.push_back({ Item.Field, RuleSet_Custom, 0, CustomRules->Rules[Item.Rule].Message.c_str() });
}

//---------------------------------------------------------------------------
void input_base_uncompressed::CheckRules(const vector<string>& Values, const rule_file& File, rule_sets RuleSets, vector<uint16_t>& Violations)
{
    Violations.clear();
    CheckRulesParser(Values, Metadata_Common_Count, File, RuleSets, Violations);
    if (RuleSets & (1 << RuleSet_Custom))
        for (size_t i = 0; i < CustomRules_Fields.size(); i++)
        {
            const auto& Item = CustomRules_Fields[i];
            if (Item.Field < Values.size() && CustomRule_IsViolated(CustomRules->Rules[Item.Rule], Values[Item.Field], Item.Type))
                Violations.push_back((uint16_t)(CustomRules_Offset + i));
        }
}

//---------------------------------------------------------------------------
bool input_base_uncompressed::CheckRule(const string& Name, const string& Value_Edit, rule_sets RuleSets, metadata_rule& Rule, const rule_file* File)
{
    // The rules are about the value as it is in the file
    auto Value = Value_Edit;
    if (Edit_IsEscapedParser(Name) && !Edit_Unescape(Value))
        Value = Value_Edit;

    if (CheckRuleParser(Name, Value, RuleSets, Metadata_Common_Count, Rule, File))
        return true;
    if (!(RuleSets & (1 << RuleSet_Custom)) || CustomRules_Fields.empty())
        return false;

    // Field having this name, as for an edit: a field of the format
    auto Name_Lower = Name;
    for (auto& Char : Name_Lower)
        Char = (char)tolower((unsigned char)Char);
    for (const auto& Item : CustomRules_Fields)
        if (Item.Field >= Metadata_Common_Count && Metadata_SameName(Item.Name, Name_Lower) && CustomRule_IsViolated(CustomRules->Rules[Item.Rule], Value, Item.Type))
        {
            Rule = { Item.Field, RuleSet_Custom, 0, CustomRules->Rules[Item.Rule].Message.c_str() };
            return true;
        }
    return false;
}

//---------------------------------------------------------------------------
int input_base_uncompressed::ListRules_Help()
{
    cout << ListRulesParser_Help();
    return 0;
}

//---------------------------------------------------------------------------
void input_base_uncompressed::GetMetadata(vector<string>& Values, vector<bool>* Missing, vector<bool>* Described)
{
    // Common to all formats, a value per field of ListMetadata() whatever is known about the file
    Values.clear();
    Values.push_back((flavor)Flavor == (flavor)-1 ? string() : Flavor_String()); // Unknown flavor: tested on the bits of the flavor only, the other bits are not always set (e.g. WAV not supported, when not encoding)
    Values.push_back(FrameWidth ? to_string(FrameWidth) : string());
    Values.push_back(FrameHeight ? to_string(FrameHeight) : string());
    Values.push_back(FrameBitDepth ? to_string(FrameBitDepth) : string());
    if (Missing)
        Missing->assign(Values.size(), false);
    if (Described)
        Described->assign(Values.size(), false);

    GetMetadataParser(Values, Missing, Described);
    if (Missing)
        Missing->resize(Values.size()); // A flag per value, also if the parser gives none
    if (Described)
        Described->resize(Values.size());
}

//---------------------------------------------------------------------------
void input_base_uncompressed::RegisterAsAttachment()
{
    // Write RAWcooked file
    if (RAWcooked)
    {
        parse_params Params;
        Params.Unique = true;
        if (Actions[Action_Version2]) // Not with the automatic version, attachments may be before the change of version so all are muxed by FFmpeg
        {
            Params.InData = Buffer.Data();
            Params.InData_Size = FileSize;
        }
        else
        {
            Params.InputFile_Size = FileSize;
        }
        if (Actions[Action_Hash])
        {
            Hash();
            Params.HashValue = &HashValue;
        }
        Params.IsAttachment = true;
        ParseRAWcooked(Params);
    }
}

//---------------------------------------------------------------------------
void input_base_uncompressed::ParseRAWcooked(parse_params& Params)
{
    if (!RAWcooked)
        return;

    if (IsSupported())
    {
        if (Actions[Action_Hash])
        {
            Hash();
            Params.HashValue = &HashValue;
        }
        Params.InputFile_Name = FileName;
        if (FileMetadata)
            Params.InputFile_Metadata = &FileMetadata;
    }

    RAWcooked->Parse(Params, Index);
}

//---------------------------------------------------------------------------
file_output::~file_output()
{
    delete (MD5_CTX*)MD5;
}

