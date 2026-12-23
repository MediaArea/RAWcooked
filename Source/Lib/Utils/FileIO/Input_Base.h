/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

 //---------------------------------------------------------------------------
#ifndef Input_BaseH
#define Input_BaseH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include "Lib/Utils/Errors/Errors.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include <atomic>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
using namespace std;
class rawcooked;
class hashes;
//---------------------------------------------------------------------------

enum action : uint8_t
{
    Action_Encode,
    Action_Decode,
    Action_Hash,
    Action_Coherency,
    Action_Conch,
    Action_CheckPadding,
    Action_CheckPaddingOptionIsSet,
    Action_AcceptGaps,
    Action_RejectGaps, // --no-accept-gaps: gaps are an error, without question to the user
    Action_VersionValueIsAuto,
    Action_Version2,
    Action_AcceptTruncated,
    Action_Check,
    Action_CheckOptionIsSet,
    Action_Info,
    Action_FrameMd5,
    Action_FrameMd5An,
    Action_ComputeOutputHash,
    Action_QuickCheckAfterEncode, // Internal, indicating the 2nd pass
    Action_InternalDecoder, // Use our decoder for FFV1 in parallel with the FFmpeg decoders, if any (our decoder is used if no FFmpeg decoder is used)
    Action_FFmpegDecoder, // Use FFmpeg libavcodec decoder for FFV1
    Action_VulkanDecoder, // Use FFmpeg libavcodec decoders with Vulkan hardware decoding for FFV1 (on the Vulkan devices of VulkanDecoders_Devices)
    Action_AutoDecoder, // Use FFmpeg libavcodec decoders with Vulkan hardware decoding (in parallel with our decoder) if FFmpeg libraries and Vulkan GPUs are available, 2 decoders on big GPUs
    Action_VulkanEncoder, // FFmpeg Vulkan encoder is used, so Vulkan is wanted: Action_AutoDecoder by default, using Vulkan also if it is a CPU implementation (e.g. lavapipe)
    Action_Max
};

enum info : uint8_t
{
    Info_IsDetected,
    Info_IsSupported,
    Info_HasErrors,
    Info_BufferOverflow,
    Info_Max
};

typedef uint8_t flavor;

//---------------------------------------------------------------------------
struct input_info
{
    double                      FrameRate = 0;
    size_t                      FrameCount = 0;
    double                      SampleRate = 0;
    size_t                      SampleCount = 0;
};

//---------------------------------------------------------------------------
// Metadata field of a format
struct metadata_field
{
    enum type : uint8_t
    {
        Text,
        Unsigned,
        Float,
        TimeCode, // HH:MM:SS:FF
    };
    enum flag : uint8_t
    {
        Editable    = 1 << 0, // With the name of the field as key, and without value for a field not set; a field which is not editable is only read
        Structural  = 1 << 1, // The content can not be read with a wrong value
        Escaped     = 1 << 2, // The value of an edit has escape sequences (see Edit_Unescape()), the value which is read has not
        Addable     = 1 << 3, // An edit gives a place to the field in a file which has none
        Described   = 1 << 4, // The value which is read only describes the content of the field (e.g. binary data) in at least one file; set for the files of a track (see metadata), not in the list of fields of a format
    };
    const char*                 Group;          // Part of the format having the field
    const char*                 Name;           // Also the key for editing if editable. Unique in its group and among the editable fields, not in the whole list (a field of the format may have the name of a common field)
    const char*                 Description;    // Unit or format of the value, nullptr if none
    type                        Type;
    uint8_t                     Flags;
    uint16_t                    Size;           // Count of bytes of the field in the file (Text: max count of bytes of the value; Unsigned: the value must fit in them), 0 if it is not a field of the file or if its size depends on the file
};

//---------------------------------------------------------------------------
// Rule sets about the metadata fields of a format
enum rule_set : uint8_t
{
    RuleSet_SMPTE_C,    // Requirements of the format (DPX: SMPTE ST 268)
    RuleSet_FADGI_SR,   // FADGI, strongly recommended
    RuleSet_FADGI_R,    // FADGI, recommended
    RuleSet_FADGI_O,    // FADGI, optional
    RuleSet_Max,        // Count of rule sets of the formats
    RuleSet_Custom = RuleSet_Max, // Rules of the user (custom_rules), not linked to the other rule sets
    RuleSet_Count
};
typedef uint8_t rule_sets; // A bit per rule set (1 << rule_set)
static const rule_sets RuleSets_All = (1 << RuleSet_Max) - 1; // Rule sets of the formats
struct custom_rules;
const char* RuleSet_Name(rule_set RuleSet, const custom_rules* Custom = nullptr); // e.g. FADGI-SR; the custom rule set has the name of Custom if any, else Custom
const char* RuleSet_Option(rule_set RuleSet); // Option of the command line activating the rule set, e.g. --rules-fadgi-sr
rule_sets RuleSets_Set(rule_sets RuleSets, rule_set RuleSet, bool Value); // RuleSets with a rule set activated, and the rule sets it activates (FADGI-O activates FADGI-R, which activates FADGI-SR, which activates SMPTE-C), or with a rule set deactivated, and the rule sets activating it; the custom rule set changes alone

//---------------------------------------------------------------------------
// Exceptions to the rules of a rule set: values accepted although a rule of the rule set refuses them
enum rule_exception : uint8_t
{
    RuleException_FADGI_SR_SmpteDate,   // Creation date/time: date and time in the form of the format (DPX: yyyy:mm:dd:hh:mm:ssLTZ)
    RuleException_FADGI_R_SmpteDate,    // Source image date/time: same
    RuleException_Max
};
typedef uint8_t rule_exceptions; // A bit per exception (1 << rule_exception)
rule_set RuleException_RuleSet(rule_exception Exception); // Rule set having the rule, the exception has no effect without it
const char* RuleException_Option(rule_exception Exception); // Option of the command line activating the exception, e.g. --rules-fadgi-sr-allow-smpte-date
const char* RuleException_Description(rule_exception Exception); // What is accepted

//---------------------------------------------------------------------------
// Rules of the user about metadata fields, they are the custom rule set
struct custom_rule
{
    enum op : uint8_t
    {
        Min,            // Number, not less than Value
        Max,            // Number, not more than Value
        Equals,         // Value (same number if the field is a number)
        NotEquals,
        Contains,
        StartsWith,
        EndsWith,
        NotEmpty,
        Op_Max
    };
    string                      Column;         // Name of the field (as for an edit), fields of the format before the fields common to all formats; the rule is not for the formats without this field
    op                          Operator = NotEmpty;
    string                      Value;
    string                      Message;        // What is expected, shown when the rule is violated
};
struct custom_rules
{
    string                      Name;           // Of the rule set
    vector<custom_rule>         Rules;
};
const char* CustomRule_OperatorName(custom_rule::op Operator); // e.g. STARTS_WITH
string CustomRule_Message(custom_rule::op Operator, const string& Value); // What is expected by a rule
bool CustomRule_IsViolated(const custom_rule& Rule, const string& Value, metadata_field::type Type); // True if the value of a field of this type (as in the metadata, empty if the field is not set) violates the rule

//---------------------------------------------------------------------------
// Rule of a rule set about a metadata field of a format
struct metadata_rule
{
    enum flag : uint8_t
    {
        NeedsFileName   = 1 << 0, // Checked only if the name of the file is known
        NeedsFileSize   = 1 << 1, // Checked only if the size of the file is known
    };
    size_t                      Field;          // Position of the field in the list of input_base_uncompressed::ListMetadata()
    rule_set                    RuleSet;
    uint8_t                     Flags;
    const char*                 Message;        // What is expected, shown when the rule is violated
};

//---------------------------------------------------------------------------
// What some rules need about the file having the values
struct rule_file
{
    const char*                 Name = nullptr;             // Name of the file without directory, nullptr if unknown
    uint64_t                    Size = (uint64_t)-1;        // Size of the file on disk, (uint64_t)-1 if unknown
};

//---------------------------------------------------------------------------
class input_base
{
public:
    // Constructor/Destructor
    input_base(parser ParserCode);
    input_base(errors* Errors, parser ParserCode);
    virtual ~input_base();

    // Config
    bitset<Action_Max>          Actions;
    hashes*                     Hashes = nullptr;
    string                      FileName;
    file_metadata               FileMetadata; // File system metadata of the file (encoding), stored in the reversibility data, empty if not read
    filemap::method             OpenStyle = {};
    size_t                      Hash_Batch = 0; // Count of files hashed at the same time by other threads, the hash may wait for them (lower CPU usage), Hash_Batch_Flush(true) is needed after the last file; 0 if no wait
    static void                 Hash_Batch_Flush(bool Begin); // No wait for the hash of other files from Hash_Batch_Flush(true) to Hash_Batch_Flush(false)
    static size_t               Hash_Batch_Count(size_t ThreadCount); // Value of Hash_Batch for this count of threads hashing files at the same time (0 if too few threads, else each file would wait)

    // Parse
    bool                        Parse(const buffer_view& Buffer_Source, size_t FileSize_Source = (size_t)-1) { return Parse(nullptr, Buffer_Source, FileSize_Source); }
    bool                        Parse(filemap& FileMap_Source) { return Parse(&FileMap_Source, FileMap_Source); }

    // Info
    bool                        IsDetected() { return Info[Info_IsDetected]; }
    bool                        IsSupported() { return Info[Info_IsSupported] && !HasErrors(); }
    bool                        HasErrors() { return Info[Info_HasErrors]; }
    void                        ClearErrorState() { Info.reset(Info_HasErrors); Info.reset(Info_BufferOverflow); } // Before the parsing of another file by this parser, else the errors of the previous file stop the parsing of this file
    input_info*                 InputInfo = nullptr;
    bool                        IsQuickCheck() const { return Actions[Action_QuickCheckAfterEncode] && !Actions[Action_Decode] && !Actions[Action_Info]; } // Quick check after an encoding, the content is not decoded

    // Common info
    parser                      ParserCode;

protected:
    virtual void                ParseBuffer_Init() {} // Before each ParseBuffer(), a parser is reused for the files of a sequence
    virtual void                ParseBuffer() = 0;
    virtual void                BufferOverflow() = 0;
    filemap*                    FileMap;
    filemap*                    FileMap2;
    size_t                      FileSize;
    buffer_view                 Buffer;
    size_t                      Buffer_Offset;
    bool                        IsBigEndian;
    uint8_t                     Get_L1() { return Get_X1(); }
    uint8_t                     Get_B1() { return Get_X1(); }
    uint8_t                     Get_X1();
    uint16_t                    Get_L2();
    uint16_t                    Get_B2();
    uint16_t                    Get_X2() { return IsBigEndian ? Get_B2() : Get_L2(); }
    uint32_t                    Get_L4();
    uint32_t                    Get_B4();
    uint32_t                    Get_X4() { return IsBigEndian ? Get_B4() : Get_L4(); }
    double                      Get_XF4();
    uint64_t                    Get_L8();
    uint64_t                    Get_B8();
    long double                 Get_BF10();
    uint64_t                    Get_EB();

    // Error message
    void                        Undecodable(error::undecodable::code Code) { Error(error::type::Undecodable, (error::generic::code)Code); }
    void                        Undecodable(error::undecodable::code Code, const string& Detail) { Error(error::type::Undecodable, (error::generic::code)Code, &Detail); } // Detail listed after the message
    void                        Unsupported(error::unsupported::code Code) { if (!Actions[Action_Encode]) return;  Error(error::type::Unsupported, (error::generic::code)Code); }
    void                        Invalid(error::invalid::code Code) { Error(error::type::Invalid, (error::generic::code)Code); }

    // Info
    void                        ClearInfo() { Info.reset(); }
    void                        SetDetected() { Info.set(Info_IsDetected); }
    void                        SetSupported() { Info.set(Info_IsSupported); }
    void                        SetErrors() { Info.set(Info_HasErrors); }
    void                        SetBufferOverflow() { if (HasBufferOverflow()) return; BufferOverflow(); Info.set(Info_BufferOverflow); }
    bool                        HasBufferOverflow() { return Info[Info_BufferOverflow]; }

protected:
    // Actions
    bool                        Parse(filemap* FileMap, const buffer_view& Buffer, size_t FileSize = (size_t)-1);
    void                        Hash();

    // Errors
    void                        Error(error::type Type, error::generic::code Code, const string* Detail = nullptr);
    errors*                     Errors = NULL;

    // Info
    bitset<Info_Max>            Info;
    bool                        HashComputed = false;
    md5                         HashValue;
};

class uncompressed
{
public:
    // Constructor/Destructor
    uncompressed(bool IsSequence = false);
    virtual ~uncompressed();

    // Info
    uint64_t                    Flavor = (uint64_t)-1;
    virtual string              Flavor_String() = 0;
    uint32_t                    FrameWidth = 0; // Video only
    uint32_t                    FrameHeight = 0;
    uint16_t                    FrameOrientation = 0; // Value of the format
    uint8_t                     FrameBitDepth = 0; // Bits per sample

    // Common info
    bool                        IsSequence;
    rawcooked*                  RAWcooked = nullptr;
    uint64_t                    Index = 0;

    // Features
    rawcooked::version          Version() { return RAWcooked ? RAWcooked->Version : rawcooked::version::v1; }
};

class input_base_uncompressed : public input_base, public uncompressed
{
public:
    // Constructor/Destructor
    input_base_uncompressed(parser ParserCode, bool IsSequence = false) : input_base(ParserCode), uncompressed(IsSequence) {}
    input_base_uncompressed(errors* Errors, parser ParserCode, bool IsSequence = false) : input_base(Errors, ParserCode), uncompressed(IsSequence) {}
    virtual ~input_base_uncompressed() {}

    size_t                      SliceCount(bool LimitedSlices); // Slice count of the video encoder, from the frame size and bit depth, LimitedSlices for the encoder of FFmpeg before 8.0, 0 for the encoder default

    string                      UncompressedFileName;

    void                        CopyCommon(const input_base_uncompressed& Parser);
    virtual size_t              HeaderSize() { return 0; } // Count of bytes needed for parsing and editing the header if no other action needs the content, 0 if unknown
    bool                        IsEditable() { return !ListEditsParser().empty(); } // False if the format can not be edited
    int                         AddEdits(const map<string, string>& Edits); // Only if the format can be edited
    int                         AddEdits(const map<string, string>& Edits, rule_sets RuleSets, bool IsEdited = true); // Same, and an edit whose value violates a rule of these rule sets is refused; a value with variables is checked for each file, a file is not edited if its value violates a rule; the parsed file is not edited if !IsEdited (e.g. out of a range of files)
    static bool                 Edit_HasVariable(const string& Value); // True if the value of an edit has a variable, replaced for each file: %FileName% (name of the file without directory), %FramePosition% (position of the file in its track, first is 1), %FrameCount% (count of files of the track)
    static string               Edit_Variables(const string& Value, const string& FileName, uint64_t FramePosition, uint64_t FrameCount); // Value of an edit with its variables replaced, FileName with or without directory
    uint64_t                    Track_FileCount = 0; // Count of files of the track of the file, for the variables of the edits; before AddEdits()
    const string*               FilePath = nullptr; // Name of the parsed file, as it is opened: needed by an edit which rewrites the file; before the parsing
    struct edits_rewrite // Shared by the parsers of the files of a track
    {
        mutex                   Mutex;
        uint8_t                 Answer = 0; // 0 not asked, 1 accepted, 2 refused
        function<bool(const string&)> Question; // False: the files are not rewritten
        file_inuse              InUse; // A file can not be written because it is used by another program: true if it must be tried again; not tried again if not set
        uint64_t                Run = 0; // File_Run_New() of the run: a file having several names is changed once in a run, whatever the name used; not checked if 0
        function<void(const string&)> BackupLeft; // A backup file of a file written again could not be deleted (the file itself is complete): called with its name, from any thread
        function<bool()>        IsStopped; // True if a stop is requested (from any thread): a file to write again which is not yet changed is left as it is, without error
        atomic<uint64_t>*       Done = nullptr; // If set, count of files having the wanted values after their edit (edited, or they already had the values)
    };
    shared_ptr<edits_rewrite>   Edits_Rewrite; // Question asked once, before the first file is rewritten by an edit; rewritten without question if not set; before AddEdits()
    struct edit_moved // Image data of the last parsed file moved by an edit (the file is written again)
    {
        bool                    IsChecked = false; // The CRC-32C values are computed
        bool                    IsMoved = false; // The file is replaced
        uint32_t                Crc_Before = 0; // Of the image data
        uint32_t                Crc_After = 0;
        string                  BackupLeft; // Backup file which could not be deleted (the file itself is complete), if any
    };
    edit_moved                  Edit_Moved;
    bool                        Edit_IsDone = false; // The edits were applied to the last parsed file (or it already had the values), whatever the parsing says about its content
    bool                        Edit_IsStopped = false; // The last parsed file is not edited because a stop was requested before it was changed (see edits_rewrite::IsStopped), it is as before
    bool                        Edit_IsPossible = false; // The header of the last parsed file can be edited (the edit may still be refused, e.g. a field after the header), whatever the parsing says about its content
    bool                        Edits_Only = false; // The files are only edited (no other action needs their content): an issue about the content which does not prevent an edit is not reported; before the parsing of the first file
    static string               Edit_Escape(const string& Value); // Value of an edit with escape sequences (field with metadata_field::Escaped) from a value as it is read
    static bool                 Edit_Unescape(string& Value); // The opposite, with backslash + n (line feed), r (carriage return), t (tab) or backslash; false if a backslash is before another character
    int                         ListEdits();
    void                        ListMetadata(vector<metadata_field>& Fields); // Fields of the format, same list for all files
    static size_t               ListMetadata_CommonCount(); // Count of fields of ListMetadata() which are common to all formats (the first ones), a format having no field of its own has only them
    void                        SetCustomRules(const shared_ptr<const custom_rules>& Rules); // Rules of the user, they are the custom rule set of ListRules(), CheckRules() and CheckRule(); only the rules about a field of the format are used
    rule_exceptions             RuleExceptions = 0; // Exceptions to the rules, for CheckRules(), CheckRule() and the edits
    void                        ListRules(vector<metadata_rule>& Rules); // Rules of the format about the fields of ListMetadata(), same list for all files, sorted by rule set then by field, then the custom rules; empty if the format has no rule
    void                        CheckRules(const vector<string>& Values, const rule_file& File, rule_sets RuleSets, vector<uint16_t>& Violations); // Rules of these rule sets violated by a file having these values (from GetMetadata()): their positions in the list of ListRules(), sorted; only the values and File are used, so it is usable from any thread for any file of the format
    bool                        CheckRule(const string& Name, const string& Value, rule_sets RuleSets, metadata_rule& Rule, const rule_file* File = nullptr); // True if this value of the field having this name (as for an edit) violates a rule of these rule sets, Rule is then the first rule violated (the one of the first rule set); rules about the file are checked only with what is known in File; a rule about a field of an image element is checked whatever the count of image elements; no file is needed
    int                         ListRules_Help(); // Text about the rules of the format on the standard output, nothing if the format has no rule
    void                        GetMetadata(vector<string>& Values, vector<bool>* Missing = nullptr, vector<bool>* Described = nullptr); // Value of each field for the parsed file, in the order of ListMetadata(), empty if not set or not available; Missing (if not null): for each field, if the file has no place for it (e.g. a header ending before the field), such a field must not be edited; Described (if not null): for each field, if the value only describes the content of the field (e.g. binary data); to be called while the content of the file is still available
    void                        ParseRAWcooked(parse_params& Params);

protected:
    void                        ParseBuffer_Init();
    virtual void                CopyCommonParser(const input_base_uncompressed& /*Parser*/) {}
    virtual void                AddEditsParser(map<string, string>& /*Edits*/) {} // Removes the edits it will do, the value of the other ones becomes the error message, or empty if the name is unknown
    virtual void                Edit() {};
    string                      Edit_Variables(const string& Value) { return Edit_Variables(Value, FileName, Index + 1, Track_FileCount); } // Value of an edit for the parsed file, its variables are replaced
    rule_sets                   Edits_RuleSets = 0; // Rule sets for the values of the edits having variables
    shared_ptr<const custom_rules> CustomRules;
    struct custom_rule_field
    {
        size_t                  Rule;           // Position in CustomRules
        size_t                  Field;          // Position of its field in the list of ListMetadata()
        metadata_field::type    Type;
        const char*             Name;
    };
    vector<custom_rule_field>   CustomRules_Fields; // Custom rules about a field of the format
    size_t                      CustomRules_Offset = 0; // Position of the first one in the list of ListRules()
    virtual string              ListEditsParser() { return string(); } // Empty if the format can not be edited
    virtual void                ListMetadataParser(vector<metadata_field>& /*Fields*/) {}
    virtual void                GetMetadataParser(vector<string>& /*Values*/, vector<bool>* /*Missing*/, vector<bool>* /*Described*/) {}
    virtual void                ListRulesParser(vector<metadata_rule>& /*Rules*/, size_t /*Fields_Offset*/) {} // Fields_Offset: position of the first field of the parser in the list of ListMetadata()
    virtual void                CheckRulesParser(const vector<string>& /*Values*/, size_t /*Fields_Offset*/, const rule_file& /*File*/, rule_sets /*RuleSets*/, vector<uint16_t>& /*Violations*/) {}
    virtual bool                Edit_IsEscapedParser(const string& /*Name*/) { return false; } // True if the value of an edit of the field having this name has escape sequences
    virtual bool                CheckRuleParser(const string& /*Name*/, const string& /*Value*/, rule_sets /*RuleSets*/, size_t /*Fields_Offset*/, metadata_rule& /*Rule*/, const rule_file* /*File*/) { return false; }
    virtual string              ListRulesParser_Help() { return string(); } // Empty if the format has no rule
    void                        RegisterAsAttachment();
};

class input_base_uncompressed_video : public input_base_uncompressed
{
public:
    // Constructor/Destructor
    input_base_uncompressed_video(parser ParserCode) : input_base_uncompressed(ParserCode) {}
    input_base_uncompressed_video(errors* Errors, parser ParserCode, bool IsSequence = false) : input_base_uncompressed(Errors, ParserCode, IsSequence) {}
    virtual ~input_base_uncompressed_video() {}
};

class input_base_uncompressed_audio : public input_base_uncompressed
{
public:
    // Constructor/Destructor
    input_base_uncompressed_audio(parser ParserCode) : input_base_uncompressed(ParserCode) {}
    input_base_uncompressed_audio(errors* Errors, parser ParserCode, bool IsSequence = false) : input_base_uncompressed(Errors, ParserCode, IsSequence) {}
    virtual ~input_base_uncompressed_audio() {}

    // Info about formats
    virtual uint8_t             BitDepth() = 0;
    virtual sign                Sign() = 0;
    virtual endianness          Endianness() = 0;

    // Size of the audio data declared in the file header, (uint64_t)-1 if unknown
    uint64_t                    DataSize = (uint64_t)-1;
};

struct file_output
{
    ~file_output();

    file                        Write;
    filemap                     Read;
    size_t                      Offset = 0;
    void*                       MD5 = nullptr; // MD5_CTX*
};

class input_base_uncompressed_compound : public input_base_uncompressed_audio
{
public:
    // Constructor/Destructor
    input_base_uncompressed_compound(parser ParserCode) : input_base_uncompressed_audio(ParserCode) {}
    input_base_uncompressed_compound(errors* Errors, parser ParserCode, bool IsSequence = false) : input_base_uncompressed_audio(Errors, ParserCode, IsSequence) {}

    // Info about formats
    virtual size_t              GetStreamCount() = 0;

    // Demux
    uint64_t                    InputOutput_Diff = 0;
    struct position
    {
        uint16_t                Index;
        uint32_t                Size;
        uint64_t                Input_Offset;
        uint64_t                Output_Offset;
        buffer*                 Buffer;

        ~position()
        {
            delete Buffer;
        }
    };
    vector<position>            Positions;
    size_t                      Positions_Offset_InFileWritten = 0;
    size_t                      Positions_Offset_Video = 0;
    size_t                      Positions_Offset_Audio = 0;
    size_t                      Positions_Offset_Audio_AdditionalBytes = 0;
    buffer                      Input;
    file_output                 Output;
};

class unknown : public input_base_uncompressed
{
public:
    unknown() : input_base_uncompressed(nullptr, Parser_Unknown, false) {}

private:
    string                      Flavor_String() { return string(); } /// Not used
    void                        ParseBuffer(); // Accept any
    void                        BufferOverflow() {} // Not used
};

#endif
