/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include "Lib/Core/Core.h"
#include "Lib/Core/Embarc.h"
#include "Lib/Core/Global.h"
#include "Lib/Core/Input.h"
#include "Lib/Core/Metadata.h"
#include "Lib/Core/Output.h"
#include "Lib/Core/Help.h"
#include "Lib/Compressed/Matroska/Matroska.h"
#include "Lib/Uncompressed/DPX/DPX.h"
#include "Lib/Uncompressed/TIFF/TIFF.h"
#include "Lib/Uncompressed/PSD/PSD.h"
#include "Lib/Uncompressed/EXR/EXR.h"
#include "Lib/Uncompressed/WAV/WAV.h"
#include "Lib/Uncompressed/AIFF/AIFF.h"
#include "Lib/Uncompressed/AVI/AVI.h"
#include "Lib/Utils/Json/Json.h"
#include "Lib/Utils/RawFrame/RawFrame.h"
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include "Lib/CoDec/FFmpeg_Library.h"
#include "Lib/CoDec/Wrapper.h"
#include "Lib/ThirdParty/thread-pool/include/ThreadPool.h"
#include "Lib/Utils/Trace/Trace.h"
#include <atomic>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Stats (--show-stats)
static mutex Stats_Mutex;
struct stats_vulkan_device
{
    size_t                      Index;
    string                      Name;
    bool                        IsGPU;
};
static vector<stats_vulkan_device> Stats_Vulkan_Devices; // Vulkan devices used by the decoders

//---------------------------------------------------------------------------
// Device of FFmpeg decoders with Vulkan selected, each device is shown once
static void Stats_VulkanSelected(size_t Device, const string& DeviceName, bool IsGPU)
{
    lock_guard<mutex> Lock(Stats_Mutex);
    for (const auto& Device2 : Stats_Vulkan_Devices)
        if (Device2.Index == Device)
            return;
    Stats_Vulkan_Devices.push_back({ Device, DeviceName.empty() ? string("unknown device") : DeviceName, IsGPU });
    auto HasGPU = false;
    for (const auto& Device2 : Stats_Vulkan_Devices)
        HasGPU |= Device2.IsGPU;
    DecodersStats.Vulkan_IsGPU = HasGPU;
    cerr << "                                                            \r"; // Clean up the progress indicator
    cerr << "Info: " << (IsGPU ? "GPU" : "Vulkan CPU implementation") << " detected and selected for decoding: " << Stats_Vulkan_Devices.back().Name << ".\n" << endl;
}

//---------------------------------------------------------------------------
// FFmpeg decoder which is not explicitly requested (e.g. auto decoder) not used, with the reason, so a slow decoding without GPU is explained
// The missing GPU is shown once per run, a decoder once per track
static bool Stats_NoDevice_IsShown = false;
static void Stats_DecoderNotUsed(const ffmpeg_decode_failure& Failure)
{
    lock_guard<mutex> Lock(Stats_Mutex);
    string Info;
    if (Failure.Reason == ffmpeg_decode_failure::reason::Device && !Failure.Decoders)
    {
        if (Stats_NoDevice_IsShown)
            return;
        Stats_NoDevice_IsShown = true;
        Info = "Info: no GPU used for decoding (" + Failure.Error;
    }
    else
    {
        Info = "Info: " + FFmpeg_Library_DecoderName(Failure) + " is not used (";
        switch (Failure.Reason)
        {
        case ffmpeg_decode_failure::reason::Device: Info += "Vulkan device not available"; break;
        case ffmpeg_decode_failure::reason::Setup: Info += "it can not be initialized"; break;
        case ffmpeg_decode_failure::reason::Unsupported: Info += "it does not support this stream"; break;
        default: Info += "it failed to decode its first frame";
        }
        if (!Failure.Error.empty())
            Info += ": " + Failure.Error;
    }
    Info += ").";
    cerr << "                                                            \r"; // Clean up the progress indicator
    cerr << Info << '\n' << endl;
}

//---------------------------------------------------------------------------
// Duration as HH:MM:SS.mmm
static string Stats_Duration(double Seconds)
{
    auto Milliseconds = (uint64_t)(Seconds * 1000 + 0.5);
    ostringstream Result;
    Result << setfill('0') << setw(2) << Milliseconds / 3600000 << ':' << setw(2) << Milliseconds / 60000 % 60 << ':' << setw(2) << Milliseconds / 1000 % 60 << '.' << setw(3) << Milliseconds % 1000;
    return Result.str();
}

//---------------------------------------------------------------------------
// Speed compared to the duration of the content, else frames per second if the duration of the content is unknown, then duration
static string Stats_Speed(size_t Frames, double Content_Seconds, double Seconds)
{
    ostringstream Result;
    Result.setf(ios::fixed, ios::floatfield);
    if (Content_Seconds > 0 && Seconds > 0)
    {
        auto RealTime = Content_Seconds / Seconds;
        Result << setprecision(RealTime < 0.1 ? 3 : 2) << RealTime << "x realtime in ";
    }
    else if (Frames && Seconds > 0)
        Result << setprecision(1) << Frames / Seconds << " fps in ";
    Result << Stats_Duration(Seconds);
    return Result.str();
}

//---------------------------------------------------------------------------
static string Stats_Size(uint64_t Size)
{
    static const char* const Units[] = { "KiB", "MiB", "GiB", "TiB", "PiB" };
    ostringstream Result;
    if (Size < 1024)
    {
        Result << Size << (Size == 1 ? " byte" : " bytes");
        return Result.str();
    }
    auto Value = (double)Size / 1024;
    size_t Unit = 0;
    for (; Value >= 999.5 && Unit + 1 < sizeof(Units) / sizeof(*Units); Unit++) // 3 digits are enough
        Value /= 1024;
    Result.setf(ios::fixed, ios::floatfield);
    Result << setprecision(Value < 9.995 ? 2 : (Value < 99.95 ? 1 : 0)) << Value << ' ' << Units[Unit];
    return Result.str();
}

//---------------------------------------------------------------------------
// Sizes and size of the compressed file compared to the size of the uncompressed files, empty if a size is not known
static string Stats_Sizes(const char* Name1, uint64_t Size1, const char* Name2, uint64_t Size2, uint64_t Compressed, uint64_t Uncompressed)
{
    if (!Compressed || !Uncompressed)
        return string();
    ostringstream Result;
    Result.setf(ios::fixed, ios::floatfield);
    Result << "Info: " << Name1 << " size: " << Stats_Size(Size1) << ", " << Name2 << " size: " << Stats_Size(Size2)
           << ", compression ratio: " << setprecision(1) << (double)Compressed / (double)Uncompressed * 100 << "%.\n";
    return Result.str();
}

//---------------------------------------------------------------------------
static string Stats_CPU()
{
    return "\n      CPU: " + global::CPU_Name() + '.';
}

//---------------------------------------------------------------------------
static input_base_uncompressed* CreateParser(int i, errors* Errors, const input_base_uncompressed* SourceParser = nullptr)
{
    input_base_uncompressed* Parser;
    switch (i) {
    case Parser_DPX: Parser = new dpx(Errors); break;
    case Parser_TIFF: Parser = new tiff(Errors); break;
    case Parser_EXR: Parser = new exr(Errors); break;
    case Parser_WAV: Parser = new wav(Errors); break;
    case Parser_AIFF: Parser = new aiff(Errors); break;
    case Parser_AVI: Parser = new avi(Errors); break;
    case Parser_PSD: Parser = new psd(Errors); break;
    default: return  (input_base_uncompressed*)nullptr;
    }

    if (SourceParser) {
        Parser->CopyCommon(*SourceParser);
    }

    return Parser;
}

int Help_Edit() {
    for (int i = 0; i < Uncompressed_Max; i++) {
        auto Parser = CreateParser(i, nullptr);
        if (!Parser)
            continue;
        Parser->ListEdits();
        delete Parser;
    }
    cout << "\nVariables in the value of a text or unsigned integer field, replaced for\n"
            "each file:\n"
            "  %FileName% (name of the file, without directory)\n"
            "  %FramePosition% (position of the file in its track, the first one is 1)\n"
            "  %FrameCount% (count of files of the track)\n";

    return ReturnValue_OK;
}

int Help_Rules() {
    cout << "Rules about the metadata of the files, per format, rule set (with the option\n"
            "activating it) and field. A rule set also activates the rule sets before it.\n"
            "The files violating the rules are counted after the analysis of the files.\n\n";
    for (int i = 0; i < Uncompressed_Max; i++) {
        auto Parser = CreateParser(i, nullptr);
        if (!Parser)
            continue;
        Parser->ListRules_Help();
        delete Parser;
    }
    cout << "\nExceptions to the rules of a rule set, with the option activating each one:\n";
    for (uint8_t i = 0; i < RuleException_Max; i++)
        cout << "  " << RuleSet_Name(RuleException_RuleSet((rule_exception)i)) << " (" << RuleException_Option((rule_exception)i) << "):\n    " << RuleException_Description((rule_exception)i) << '\n';

    return ReturnValue_OK;
}

//---------------------------------------------------------------------------
bool Rules_CheckValue(parser ParserCode, const string& Name, const string& Value, rule_sets RuleSets, metadata_rule& Rule, const rule_file* File, const shared_ptr<const custom_rules>& Custom, rule_exceptions Exceptions)
{
    if (ParserCode >= Uncompressed_Max)
        return false;
    auto Parser = CreateParser(ParserCode, nullptr);
    if (!Parser)
        return false;
    if (Custom && (RuleSets & (1 << RuleSet_Custom)))
        Parser->SetCustomRules(Custom);
    Parser->RuleExceptions = Exceptions;
    auto IsViolated = Parser->CheckRule(Name, Value, RuleSets, Rule, File);
    delete Parser;
    return IsViolated;
}

//---------------------------------------------------------------------------
// True if a format has a field with this name (whatever the case)
static bool Rules_IsField(const string& Name)
{
    auto Name_Lower = Name;
    transform(Name_Lower.begin(), Name_Lower.end(), Name_Lower.begin(), ::tolower);
    for (int i = 0; i < Uncompressed_Max; i++) {
        auto Parser = CreateParser(i, nullptr);
        if (!Parser)
            continue;
        vector<metadata_field> Fields;
        Parser->ListMetadata(Fields);
        delete Parser;
        for (const auto& Field : Fields) {
            string Field_Lower = Field.Name;
            transform(Field_Lower.begin(), Field_Lower.end(), Field_Lower.begin(), ::tolower);
            if (Field_Lower == Name_Lower)
                return true;
        }
    }
    return false;
}

//---------------------------------------------------------------------------
bool Rules_Parse(const char* Data, size_t Size, custom_rules& Rules, string& Error)
{
    static const size_t Rules_Max = 10000; // Positions of rules are 16-bit numbers

    Rules = custom_rules();
    json_value Json;
    if (!Json_Parse(Data, Size, Json, Error))
        return false;
    const auto List = Json.Type == json_value::Object ? Json.Find("Rules") : nullptr;
    if (!List || List->Type != json_value::Array) {
        Error = "\"Rules\" array not found in the JSON object";
        return false;
    }
    if (List->Items.size() > Rules_Max) {
        Error = "too many rules, max is " + to_string(Rules_Max);
        return false;
    }
    if (const auto Name = Json.Find("Name")) {
        if (Name->Type != json_value::String || Name->Text.find_first_of("\r\n") != string::npos) {
            Error = "\"Name\" is not a string on one line";
            return false;
        }
        Rules.Name = Name->Text;
    }
    for (size_t i = 0; i < List->Items.size(); i++) {
        const auto& Item = List->Items[i];
        const auto Fail = [&](const string& Message) {
            Rules = custom_rules();
            Error = "rule " + to_string(i + 1) + ", " + Message;
            return false;
        };
        if (Item.Type != json_value::Object)
            return Fail("JSON object expected");
        custom_rule Rule;

        // Column of embARC, else name of a field
        const auto Column = Item.Find("Column");
        if (!Column || Column->Type != json_value::String)
            return Fail("\"Column\" string not found");
        switch (Embarc_Column(Column->Text, Rule.Column)) {
        case embarc_column::NotSupported:
            return Fail("column \"" + Column->Text + "\" is not supported");
        case embarc_column::Unknown:
            if (!Rules_IsField(Column->Text))
                return Fail("unknown column \"" + Column->Text + "\" (see --help-rules)");
            Rule.Column = Column->Text;
            break;
        default:;
        }

        const auto Operator = Item.Find("Operator");
        if (!Operator || Operator->Type != json_value::String)
            return Fail("\"Operator\" string not found");
        Rule.Operator = custom_rule::Op_Max;
        for (uint8_t j = 0; j < custom_rule::Op_Max; j++)
            if (Operator->Text == CustomRule_OperatorName((custom_rule::op)j))
                Rule.Operator = (custom_rule::op)j;
        if (Rule.Operator == custom_rule::Op_Max)
            return Fail("unknown operator \"" + Operator->Text + "\" (MIN, MAX, EQUALS, NOT_EQUALS, CONTAINS, STARTS_WITH, ENDS_WITH or NOT_EMPTY expected)");

        const auto Value = Item.Find("Value");
        if (Value && Value->Type != json_value::String && Value->Type != json_value::Number)
            return Fail("\"Value\" is not a string or a number");
        if (Value)
            Rule.Value = Value->Text;
        else if (Rule.Operator != custom_rule::NotEmpty)
            return Fail("\"Value\" not found");
        if (Rule.Operator == custom_rule::Min || Rule.Operator == custom_rule::Max) {
            char* End = nullptr;
            if (Rule.Value.empty() || Rule.Value.find_first_not_of("0123456789+-.eE") != string::npos || (strtold(Rule.Value.c_str(), &End), End != Rule.Value.c_str() + Rule.Value.size()))
                return Fail("\"Value\" is not a number");
        }
        Rule.Message = CustomRule_Message(Rule.Operator, Rule.Value);
        Rules.Rules.push_back(std::move(Rule));
    }
    return true;
}

//---------------------------------------------------------------------------
bool Rules_Load(const string& FileName, custom_rules& Rules, string& Error)
{
    Rules = custom_rules();
    filemap FileMap;
    if (FileMap.Open_ReadMode(FileName)) {
        Error = "file '" + FileName + "' can not be read";
        return false;
    }
    if (!Rules_Parse((const char*)FileMap.Data(), FileMap.Size(), Rules, Error)) {
        Error = "file '" + FileName + "', " + Error;
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
// What is collected from each file of a track during its analysis, nothing if not requested
struct track_analysis
{
    metadata*                   Metadata = nullptr; // Summary of the metadata of the files
    metadata_rules*             Rules = nullptr; // Violations of the rules about the metadata
    reports*                    Reports = nullptr; // Reports about the files
    atomic<bool>*               NeedsCheck = nullptr; // Set if a file is refused by an encoding without the check of reversibility
};

//---------------------------------------------------------------------------
// Metadata of the file which was just parsed (its content is still available), for the summary of its track and the check of the rules
// FileName and FileSize: name and size on disk of the file, for the rules about them; FileMap: content of the file, for the reports needing it
static void Analysis_Add(const track_analysis& Analysis, input_base_uncompressed& Parser, uint64_t Index, const string& FileName, filemap& FileMap)
{
    if (Analysis.NeedsCheck && Parser.ParserCode == Parser_DPX && ((dpx&)Parser).OffsetToData_IsIncoherent)
        *Analysis.NeedsCheck = true;

    const uint64_t FileSize = FileMap.Size();
    if (!Analysis.Metadata && !Analysis.Rules && !Analysis.Reports)
        return; // Not requested

    vector<string> Values;
    vector<bool> Missing;
    vector<bool> Described;
    Parser.GetMetadata(Values, &Missing, &Described);
    vector<uint16_t> Violations;
    if (Analysis.Rules)
    {
        const auto Name_Pos = FileName.find_last_of("/\\");
        rule_file File;
        File.Name = FileName.c_str() + (Name_Pos == string::npos ? 0 : Name_Pos + 1); // Without directory
        File.Size = FileSize;
        Parser.CheckRules(Values, File, Analysis.Rules->RuleSets(), Violations);
        Analysis.Rules->Add(Index, Violations);
    }
    if (Analysis.Reports)
    {
        const uint8_t* Data = nullptr;
        size_t Data_Size = 0;
        filemap FileMap_Whole;
        if (Analysis.Reports->NeedsData())
        {
            if (FileMap.Data() && !FileMap.Readable_Begin() && FileMap.Readable_End() >= FileMap.Size())
            {
                Data = FileMap.Data();
                Data_Size = FileMap.Size();
            }
            else if (!FileMap_Whole.Open_ReadMode(FileName) && FileMap_Whole.Data()) // Only a part of the file was read
            {
                Data = FileMap_Whole.Data();
                Data_Size = FileMap_Whole.Size();
            }
        }
        Analysis.Reports->Add(Index, FileName, FileSize, Values, Missing, Violations, Data, Data_Size);
    }
    if (Analysis.Metadata)
        Analysis.Metadata->Add(Index, std::move(Values), Missing, Described);
}

//---------------------------------------------------------------------------
// Violations of the rule sets by the files of the tracks: a line per rule set having violations, with the count of files and the fields
static string Rules_Warnings(const vector<stream>& Streams, rule_sets RuleSets, const custom_rules* Custom)
{
    string Message;
    for (uint8_t i = 0; i < RuleSet_Count; i++)
    {
        if (!(RuleSets & (1 << i)))
            continue;
        uint64_t FileCount = 0;
        vector<string> Names;
        for (const auto& Stream : Streams)
        {
            if (!Stream.Rules)
                continue;
            FileCount += Stream.Rules->FileCount((rule_set)i);
            for (const auto& Rule : Stream.Rules->Rules())
                if (Rule.Info.RuleSet == i && Rule.FileCount && Rule.Field.Name && find(Names.begin(), Names.end(), Rule.Field.Name) == Names.end())
                    Names.push_back(Rule.Field.Name);
        }
        if (!FileCount)
            continue;
        Message += "Warning: ";
        Message += RuleSet_Name((rule_set)i, Custom);
        Message += " rules: ";
        Message += to_string(FileCount);
        Message += FileCount > 1 ? " files in violation (" : " file in violation (";
        for (size_t j = 0; j < Names.size(); j++)
        {
            if (j)
                Message += ", ";
            Message += Names[j];
        }
        Message += ").\n";
    }
    return Message;
}

//---------------------------------------------------------------------------
// Summary of the metadata of the tracks: per group and field, the value if it is the same in all files, else the values of the first and last files if they are a sequence
// Fields which are not set and which are not editable are not listed, as for an unused part of the format
static string Metadata_Summary(const vector<stream>& Streams)
{
    string Message;
    for (size_t i = 0; i < Streams.size(); i++)
    {
        if (!Streams[i].Metadata)
            continue;
        Message += "\nMetadata of track ";
        Message += to_string(i + 1);
        Message += ":\n";
        const char* Group = nullptr;
        for (const auto& Field : Streams[i].Metadata->Fields())
        {
            if (!(Field.Info.Flags & metadata_field::Editable) && Field.First.empty() && Field.Last.empty())
                continue;
            if (!Group || strcmp(Group, Field.Info.Group))
            {
                Group = Field.Info.Group;
                Message += ' ';
                Message += Group;
                Message += ":\n";
            }
            Message += "  ";
            Message += Field.Info.Name;
            Message += ": ";
            auto Value = Field.Kind == metadata::kind::Mixed ? string("(multiple values)") : Field.Kind == metadata::kind::Sequence ? Field.First + " --> " + Field.Last : Field.First;
            for (size_t Pos = 0; (Pos = Value.find_first_of("\r\n", Pos)) != string::npos; ) // On one line
            {
                const auto End = Value.find_first_not_of("\r\n", Pos);
                Value.replace(Pos, End == string::npos ? string::npos : End - Pos, End == string::npos ? "" : " | ");
            }
            Message += Value;
            Message += '\n';
        }
    }
    return Message;
}

//---------------------------------------------------------------------------
static const size_t AttachmentMaxSize_Default = 4 * 1024 * 1024; // Arbitrary chosen, big enough for hash files of long sequences

//---------------------------------------------------------------------------
struct parse_info
{
    string* Name = {};
    filemap FileMap;
    file_metadata FileMetadata; // File system metadata, read before the opening of the file (encoding only)
    vector<FileEntry> RemovedFiles;
    string FileName_Template;
    string FileName_StartNumber;
    string FileName_EndNumber;
    string FileList;
    string Flavor;
    string Slices;
    input_info InputInfo;
    size_t StreamCountMinus1 = 0;
    size_t FrameCount = 0; // Video frames in a container
    double FrameRate = 0; // Of the video in a container, 0 if unknown
    uint32_t Width = 0; // Of the video (first file of a sequence), 0 if unknown
    uint32_t Height = 0;
    bool   IsDetected = false;
    bool   IsContainer = false;
    bool   Problem = false;
    bool   MayHavePaddingBits = false; // DPX flavor with padding bits
    atomic<bool> NeedsCheck{ false }; // Content refused by an encoding without the check of reversibility
    shared_ptr<metadata> Metadata; // Summary of the metadata of the files of the track, if requested
    shared_ptr<metadata_rules> Rules; // Violations of the rules about the metadata by the files of the track, if requested and if the format has rules
    bool Reports_IsStarted = false; // The files of the track are given to the reports
    track_analysis Analysis() { track_analysis Value; Value.NeedsCheck = &NeedsCheck; Value.Metadata = Metadata.get(); Value.Rules = Rules.get(); Value.Reports = Reports_IsStarted ? Core.Reports.get() : nullptr; return Value; }

    // Core and its parts used by ParseFile_Input_Uncompressed()
    core& Core;
    global& Global;
    rawcooked& RAWcooked;

    parse_info(core& Core_Source) : Core(Core_Source), Global(Core_Source.Global), RAWcooked(Core_Source.RAWcooked) {}
    bool ParseFile_Input_Uncompressed(input_base_uncompressed& SingleFile, input& Input, size_t Files_Pos);
};

//---------------------------------------------------------------------------
// Frame rate as a number or a fraction, 0 if invalid
static double FrameRate_Value(const string& Text)
{
    auto Value = atof(Text.c_str());
    const auto Slash = Text.find('/');
    if (Slash != string::npos)
    {
        const auto Denominator = atof(Text.c_str() + Slash + 1);
        Value = Denominator ? Value / Denominator : 0;
    }
    return Value;
}

//---------------------------------------------------------------------------
bool core::ParseFile_Input(input_base& SingleFile, filemap& FileMap, input_info* InputInfo, bool OverrideCheckPadding)
{
    // Init
    SingleFile.Actions = Global.Actions;
    if (Global.AnalyzeOnly && SingleFile.ParserCode == Parser_Matroska)
    {
        // Compressed content is only listed, its conformance check and its check (set if another content needs it) would decode it
        SingleFile.Actions.reset(Action_Conch);
        SingleFile.Actions.reset(Action_Check);
    }
    if (Global.AnalyzeOnly && SingleFile.ParserCode == Parser_DPX)
        SingleFile.Actions.set(Action_Check); // Content accepted only with the check is listed, see NeedsCheck
    if (OverrideCheckPadding)
        SingleFile.Actions.set(Action_CheckPadding);
    SingleFile.Hashes = Global.Hashes;
    SingleFile.InputInfo = InputInfo;
    const auto ErrorCount = Global.Errors.ErrorCount();

    // Parse
    SingleFile.Parse(FileMap);
    Global.ProgressIndicator_Increment();

    // Read error (e.g. network storage unavailable while the file is read): the parsed content is not the one of the file
    if (input::ReadErrors(&FileMap, &Global.Errors))
        return true;

    if (SingleFile.ParserCode == Parser_EXR && SingleFile.IsDetected() && Global.Actions[Action_Encode] && !Global.Actions[Action_Check] && !Global.AnalyzeOnly) // Only an encoding is refused, the content can be listed or edited
    {
        Global.ProgressIndicator_Stop();
        cerr << "EXR support depends a lot on the FFmpeg version you have, it is safer to double check the output,\n"
            "use --check for adding checks after the encoding." << endl;
        return true;
    }

    if (Global.Edits_Only() ? Global.Errors.ErrorCount() != ErrorCount : Global.Errors.HasErrors()) // Edits: the errors of another track do not stop this one
    {
        if (strstr(Global.Errors.ErrorMessage().c_str(), "becoming too big"))
        {
            Global.ProgressIndicator_Stop();
            cerr << "Error: the reversibility file is becoming big.\n"
                "       FFmpeg, used for muxing the output, has some issues with big\n"
                "       attachments, and such big reversibility file is not expected\n"
                "       with such compression, we prefer to be safe and we reject the\n"
                "       compression.\n"
                "       Use \"--output-version 2\" option for supporting\n"
                "       such big reversibility file. Decoding will not be possible\n"
                "       with RAWcooked older than version 21.09.\n"
                << endl;
        }
        return true;
    }
    return false;
}

//---------------------------------------------------------------------------
bool core::ParseFile_AdditionalInput(input_base_uncompressed& S, filemap& FileMap, vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, size_t HeaderSize, const directory* Dir, size_t i, const sequence_format* First, const track_analysis& Analysis)
{
    const auto& Name = RemovedFiles[i].FileName;
    if (Global.Actions[Action_Encode] && !Global.AnalyzeOnly)
    {
        if (input::ReadMetadata(S.FileMetadata, Name, &Global.Errors, &Global.Cancel)) // Before the reading of the file (access time)
            return true; // It would be silently missing
    }
    else
        S.FileMetadata.Clear();
    if (input::OpenInput(FileMap, Name, RemovedFiles[i].FileSize, &Global.Errors, Global.Edits_Enabled, HeaderSize, Dir, &Global.Cancel, S.Edits_Rewrite ? S.Edits_Rewrite->InUse : file_inuse())) { // The files of an edited track may be freed by the user
        return true;
    }
    if (Restore_Interrupted(FileMap, Name, [&]() {
            if (Global.Actions[Action_Encode] && !Global.AnalyzeOnly && input::ReadMetadata(S.FileMetadata, Name, &Global.Errors, &Global.Cancel)) // Of the restored file
                return true; // It would be silently missing
            return input::OpenInput(FileMap, Name, 0, &Global.Errors, Global.Edits_Enabled, HeaderSize, Dir, &Global.Cancel, S.Edits_Rewrite ? S.Edits_Rewrite->InUse : file_inuse()); // Its size may be another one
        })) {
        return true;
    }
    if (!RemovedFiles[i].FileSize || (Global.Actions[Action_Encode] && !Global.Edits_Enabled))
        RemovedFiles[i].FileSize = FileMap.Size(); // The list of files did not have it, or it may be outdated; each file is handled by one thread
    RemovedFiles[i].Time = S.FileMetadata.Has(file_metadata::ModificationTime) ? S.FileMetadata.Times[file_metadata::ModificationTime] : file_metadata::Time_Unknown;
    if (Global.Actions[Action_Encode] || Global.Actions[Action_Hash] || Global.Edits_Enabled) { // Also needed for the hash, for its comparison with the hash files, and for the names of the files which can not be edited
        S.FileName = Name.substr(Global.Path_Pos_Global);
        FormatPath(S.FileName);
    }

    S.Index = i;
    S.FilePath = &Name;
    if (Global.Edits_Enabled)
        S.ClearErrorState(); // This file is edited even if the previous file parsed by this parser could not be edited
    if (ParseFile_Input(S, FileMap, nullptr, OverrideCheckPadding)) {
        if (Analysis.Reports && S.IsDetected()) {
            // The file is in the reports, its issue may be there (e.g. truncated file)
            auto Analysis_Reports = Analysis;
            Analysis_Reports.Metadata = nullptr;
            Analysis_Add(Analysis_Reports, S, i, Name, FileMap);
        }
        return true;
    }
    Analysis_Add(Analysis, S, i, Name, FileMap); // After the edit of the file, done at the end of its parsing
    if (First && input::CheckFormat(*First, S, &Global.Errors)) {
        return true;
    }

    return false;
}

//---------------------------------------------------------------------------
struct worker_data {
    thread Thread;
    filemap FileMap;
    input_base_uncompressed* Parser;
};
bool core::ParseFile_AdditionalInputs(input_base_uncompressed& SingleFile, filemap& FileMap, vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, const track_analysis& Analysis, size_t Files_Begin, size_t Files_End)
{
    // Files to parse (e.g. range of files to edit), the other files are not opened
    Files_End = min(Files_End, RemovedFiles.size());
    if (Files_Begin < 1)
        Files_Begin = 1;

    // Edit only: only the beginning of the files is needed (hash and padding bits check read the whole files sequentially)
    auto EditOnly = Global.Edits_Enabled && !Global.Actions[Action_Encode] && !Global.Actions[Action_Hash] && !Global.Actions[Action_Conch] && !Global.Actions[Action_CheckPadding] && !OverrideCheckPadding;

    // Only the header is needed if the files are only edited, read and written without memory map (quicker on Linux and macOS, munmap() is costly)
    // Not on Windows: with Windows Defender, the antivirus work is doubled with ReadFile() and WriteFile(), the memory map is quicker
    #if defined(_WIN32) || defined(_WINDOWS)
    size_t HeaderSize = 0;
    #else //defined(_WIN32) || defined(_WINDOWS)
    size_t HeaderSize = EditOnly ? SingleFile.HeaderSize() : 0;
    #endif //defined(_WIN32) || defined(_WINDOWS)

    // Hash: the whole files are read once, read in a buffer without memory map (and without the file cache if possible)
    // Also when encoding (the encoding is done in another phase), else page faults in the threads of the hash would be a bottleneck
    if (!Global.Edits_Enabled && Global.Actions[Action_Hash])
    {
        HeaderSize = filemap::WholeFile;
        filemap::WholeFile_Max_Set(Global.IoThreads); // Max size of the files read in a buffer, from the available memory
    }

    // Edit only: files opened from their name relative to their directory (kept open), with random access
    // (no gain measured on local storage, less work expected on network storage)
    directory Dir_Temp;
    const directory* Dir = nullptr;
    if (EditOnly && Files_Begin < Files_End && !Dir_Temp.Open_FromFileName(RemovedFiles[Files_Begin].FileName))
        Dir = &Dir_Temp;

    // Encoding: the other files must have the flavor, the frame size and the orientation of the first file
    // Same for the framemd5 file without encoding, FFmpeg reads the files the same way
    sequence_format First_Format;
    const sequence_format* First = nullptr;
    if (Global.Actions[Action_Encode] || Global.FrameMd5Only()) {
        First_Format = { SingleFile.Flavor, SingleFile.Flavor_String(), SingleFile.FrameWidth, SingleFile.FrameHeight, SingleFile.FrameOrientation };
        First = &First_Format;
    }

    // Quick analysis: the last file only, the files between the first and the last ones are only listed
    if (Global.AnalyzeOnly && Global.AnalyzeOnly_FirstLast) {
        if (RemovedFiles.size() < 2)
            return false;
        return ParseFile_AdditionalInput(SingleFile, FileMap, RemovedFiles, OverrideCheckPadding, HeaderSize, Dir, RemovedFiles.size() - 1, First, Analysis);
    }

    if (Global.IoThreads > 1) {
        const size_t numFiles = Files_End;
        atomic<size_t> nextIndex{ Files_Begin };
        atomic<bool> AnyError{ false };
        atomic<bool> HashFlush{ false };
        auto Work = [this, &nextIndex, numFiles, &RemovedFiles, OverrideCheckPadding, HeaderSize, Dir, First, &Analysis, &AnyError, &HashFlush](input_base_uncompressed& Parser, filemap& Worker_FileMap) {
            for (;;) {
                // Cancellation: an error, handled as if there is no more file, and tested before a file is taken (a taken file must be parsed, the reversibility data of the next files waits for it)
                bool IsCancelled = Global.Cancel;
                if (IsCancelled)
                    AnyError = true;
                auto i = IsCancelled ? numFiles : nextIndex.fetch_add(1, memory_order_relaxed);
                if (i >= numFiles || (AnyError && !Global.Edits_Enabled) || Global.Stop_Requested) { // Stop at the first error as with 1 thread, except for the edit (the next files are also edited)
                    if (i < numFiles && Parser.RAWcooked)
                        Parser.RAWcooked->Abort(); // A taken file is not parsed (e.g. cancellation or stop), the next files must not wait for its reversibility data
                    if (i < numFiles && Analysis.Reports)
                        Analysis.Reports->Skip(i); // Same for the reports
                    // No more files, hashes of the last files computed without waiting for other files
                    if (Parser.Hash_Batch && !HashFlush.exchange(true))
                        input_base::Hash_Batch_Flush(true);
                    break;
                }
                if (ParseFile_AdditionalInput(Parser, Worker_FileMap, RemovedFiles, OverrideCheckPadding, HeaderSize, Dir, i, First, Analysis)) {
                    AnyError = true;
                    if (Parser.RAWcooked)
                        Parser.RAWcooked->Abort(); // The reversibility data of this file may never be written (e.g. file which can not be opened, header not supported), the next files must not wait for it
                    if (Analysis.Reports)
                        Analysis.Reports->Skip(i); // Same for the reports, if the file is not already there
                }
            }
        };
        vector<worker_data> Pool;
        Pool.resize(Global.IoThreads);
        Pool[0].Parser = &SingleFile;
        SingleFile.Hash_Batch = Global.Actions[Action_Hash] ? input_base::Hash_Batch_Count(Global.IoThreads) : 0; // Hash of several files in parallel
        for (size_t w = 1; w < Global.IoThreads; ++w) {
            // Initialize each worker
            Pool[w].Parser = CreateParser(SingleFile.ParserCode, &Global.Errors, &SingleFile);
            if (!Pool[w].Parser) {
                AnyError = true;
                continue;
            }
            Pool[w].Parser->Hash_Batch = SingleFile.Hash_Batch;

            // Launch each worker
            worker_data* p = &Pool[w];
            p->Thread = thread([p, &Work]() { Work(*p->Parser, p->FileMap); });
        }

        // The current thread is also a worker, with the first parser
        Work(SingleFile, FileMap);

        // Join threads and cleanup parsers
        for (size_t w = 0; w < Global.IoThreads; ++w) {
            auto& P = Pool[w];
            if (P.Thread.joinable())
                P.Thread.join();
            if (w)
                delete P.Parser;
        }
        if (HashFlush)
            input_base::Hash_Batch_Flush(false);
        SingleFile.Hash_Batch = 0;

        return AnyError || Global.Stop_Requested;
    }

    auto AnyError = false;
    for (size_t i = Files_Begin; i < Files_End; i++) {
        if (Global.Cancel || Global.Stop_Requested)
            return true;
        if (ParseFile_AdditionalInput(SingleFile, FileMap, RemovedFiles, OverrideCheckPadding, HeaderSize, Dir, i, First, Analysis)) {
            if (!Global.Edits_Enabled)
                return true;
            AnyError = true; // Edit: the next files are also edited, as with several threads
        }
    }
    return AnyError;
}

//---------------------------------------------------------------------------
// File of a sequence as input without --file, the sequence is not handled as a whole: refused, true if refused
static bool IsFileNotAccepted(global& Global, bool IsNotSequence)
{
    if (!Global.HasAtLeastOneFile || Global.AcceptFiles || IsNotSequence)
        return false;
    Global.ProgressIndicator_Stop();
    cerr << "Input is a file so directory will not be handled as a whole.\nConfirm that this is what you want to do by adding \" --file\" to the command." << endl;
    return true;
}

//---------------------------------------------------------------------------
// Edits of a track, true if they are refused (the messages are shown)
// Images in a format which can not be edited are an error
// Another track which can not be edited (e.g. the audio of a package) is left as it is, the edits are for the other tracks
// With a range of files: EditedCount files are edited, the first file (already parsed) is edited only if FirstFile_IsEdited
static bool Edits_Track(global& Global, input_base_uncompressed& SingleFile, size_t FileCount, size_t EditedCount, bool FirstFile_IsEdited)
{
    SingleFile.Track_FileCount = FileCount; // For the variables of the edits, also with a range of files
    if (SingleFile.IsEditable())
    {
        // Files written again by an edit: accepted or refused as the other questions
        SingleFile.Edits_Rewrite = make_shared<input_base_uncompressed::edits_rewrite>();
        SingleFile.Edits_Rewrite->Question = [&Global](const string& Question)
        {
            switch (Global.Mode)
            {
            case AlwaysNo: return false;
            case AlwaysYes: return true;
            default:;
            }
            const auto WasShown = Global.ProgressIndicator_Suspend();
            const auto IsAccepted = Global.Question_Callback && Global.Question_Callback(Question);
            if (WasShown)
                Global.ProgressIndicator_Resume(); // The run goes on, also for the files which are not written again
            return IsAccepted;
        };
        SingleFile.Edits_Rewrite->InUse = [&Global](const string& Name, const function<bool()>& IsFree) { return Global.InUse_Retry(Name, IsFree); };
        SingleFile.Edits_Rewrite->Run = Global.Edits_Run;
        SingleFile.Edits_Rewrite->BackupLeft = [&Global](const string& Name) { Global.Edits_BackupLeft(Name); };
        SingleFile.Edits_Rewrite->IsStopped = [&Global]() { return Global.Cancel || Global.Stop_Requested; }; // The file being changed is finished, the other ones are not begun
        SingleFile.Edits_Rewrite->Done = &Global.Edits_Files_Done;
        if (SingleFile.AddEdits(Global.Edits, Global.RuleSets, FirstFile_IsEdited)) // A value violating an active rule set is refused
            return true;
        Global.Edits_Accepted = true;
        Global.Edits_Files_Total += EditedCount;
        return false;
    }
    if (SingleFile.IsSequence)
    {
        Global.ProgressIndicator_Stop();
        cerr << "Edit: " << ParserName(SingleFile.ParserCode) << " files can not be edited.\nSee --help-edit for the list of formats and keys." << endl;
        return true;
    }
    Global.Edits_NotEditable.set(SingleFile.ParserCode);
    return false;
}

//---------------------------------------------------------------------------
static bool Edits_MayBeEditable(const string& Name);

//---------------------------------------------------------------------------
// File half written by an interrupted edit
static bool File_IsHalfWritten(const string& Name)
{
    filemap FileMap; // Closed at the end, the file is not held
    return !FileMap.Open_HeaderMode(Name, File_Rewrite_Mark_Size) && File_IsRewriteMark(FileMap.Data(), FileMap.Readable_End());
}

//---------------------------------------------------------------------------
// Name of the file whose this file is the backup made by an edit, empty if it is not such a backup
static string File_FromBackup(const string& Name)
{
    static const size_t Suffix_Size = strlen(File_Suffix_Original);
    if (Name.size() <= Suffix_Size || Name.compare(Name.size() - Suffix_Size, Suffix_Size, File_Suffix_Original))
        return string();
    return Name.substr(0, Name.size() - Suffix_Size);
}

//---------------------------------------------------------------------------
// Range of files to edit (see global::Range): positions of the first and of the last files of the track (Files, FileCount) in the range, true if
// refused (the message is shown, nothing is written); the frame numbers of the files of a track increase with their position
// One image sequence only: refused if another file of the input may be edited, wherever it is (the next tracks are not known yet)
static bool Edits_Range(global& Global, const input& Input, size_t Files_Pos, const FileEntry* Files, size_t FileCount, size_t& First, size_t& Last)
{
    const auto& Range = Global.Range;

    // Another file to edit
    if (Global.Edits_FileName.empty())
        for (size_t i = 0; i < Input.Files.size(); i++)
            if (i != Files_Pos && Edits_MayBeEditable(Input.Files[i].FileName))
            {
                Global.ProgressIndicator_Stop();
                cerr << "Error: option " << Range.Option() << " needs only one image sequence to edit, " << Input.Files[i].FileName.substr(Global.Path_Pos_Global) << " is another file to edit." << endl;
                return true;
            }

    // Files in the range, only the files present are counted
    First = (size_t)-1;
    Last = 0;
    size_t Count = 0;
    for (size_t i = 0; i < FileCount && (Range.End_Unit != file_range::Unit_Count || Count < Range.End); i++)
    {
        uint64_t Number;
        if (!FileName_FrameNumber(Files[i].FileName, Number)
         || (Range.Start_Unit == file_range::Unit_Number && Number < Range.Start)
         || (Range.End_Unit == file_range::Unit_Number && Number > Range.End))
            continue;
        if (First == (size_t)-1)
            First = i;
        Last = i;
        Count++;
    }
    if (!Count)
    {
        Global.ProgressIndicator_Stop();
        cerr << "Error: " << Range.NoFileText(FileCount, Files[0].FileName.substr(Global.Path_Pos_Global), Files[FileCount - 1].FileName.substr(Global.Path_Pos_Global)) << '.' << endl;
        return true;
    }

    // File out of the range half written by an interrupted edit: restored from its backup only when it is read (as the first file)
    for (const auto& Backup : Input.Files)
    {
        const auto Name = File_FromBackup(Backup.FileName);
        if (Name.empty())
            continue;
        for (size_t i = 1; i < FileCount; i++)
            if ((i < First || i > Last) && Name == Files[i].FileName)
            {
                if (File_IsHalfWritten(Name))
                {
                    Global.ProgressIndicator_Stop();
                    cerr << "Error: " << Files[i].FileName.substr(Global.Path_Pos_Global) << " is half written by an interrupted edit and is out of the range of files (it would not be restored from its backup): include it in the range of files or edit without a range of files." << endl;
                    return true;
                }
                break;
            }
    }

    // Info
    Global.Edits_Range = FileName_FrameNumber_Text(Files[First].FileName);
    if (Last != First)
        Global.Edits_Range += " to " + FileName_FrameNumber_Text(Files[Last].FileName);
    Global.Edits_Range_Count = Count;
    Global.Edits_Range_NotEdited = FileCount - Count;
    return false;
}

//---------------------------------------------------------------------------
bool parse_info::ParseFile_Input_Uncompressed(input_base_uncompressed& SingleFile, input& Input, size_t Files_Pos)
{
    if (SingleFile.IsDetected())
        return false;

    // Init
    RAWcooked.Mode = &Global.Mode;
    RAWcooked.Ask_Callback = Global.Ask_Callback;
    RAWcooked.ProgressIndicator_IsEnd = &Global.ProgressIndicator_IsEnd;
    RAWcooked.ProgressIndicator_IsPaused = &Global.ProgressIndicator_IsPaused;
    RAWcooked.Errors = &Global.Errors;
    if (Global.Actions[Action_Encode] && !Global.AnalyzeOnly) { // No reversibility data if the inputs are only analyzed
        SingleFile.RAWcooked = &RAWcooked;
    }
    SingleFile.FileName = Name->substr(Global.Path_Pos_Global);
    FormatPath(SingleFile.FileName);
    SingleFile.FilePath = Name;
    SingleFile.FileMetadata = FileMetadata;
    SingleFile.Edits_Only = Global.Edits_Only(); // Whether the content can be decoded does not matter
    const auto Edits_IsLeftover = Global.Edits_Enabled && File_IsLeftover(*Name); // File left by an edit (temporary or backup file of a file written again): never edited, listed also when the edits are for another track
    const auto Edits_AreWanted = Global.Edits_Enabled && (Global.Edits_FileName.empty() || *Name == Global.Edits_FileName) && !Edits_IsLeftover; // Edits may be for one track only, the other tracks are not edited

    // Parse
    const auto IsNotParsed = Core.ParseFile_Input((input_base&)SingleFile, FileMap, &InputInfo, !Global.Actions[Action_CheckPaddingOptionIsSet]);
    const auto FirstFile_HasIssue = IsNotParsed && Edits_AreWanted && SingleFile.HasErrors() && SingleFile.Edit_IsPossible; // Issue about the content of the first file only: the files are edited, the run still fails
    if (IsNotParsed && !FirstFile_HasIssue)
    {
        if (Core.Reports && SingleFile.IsDetected() && SingleFile.ParserCode < Uncompressed_Max)
        {
            // The file is in the reports, its issue may be there (e.g. truncated file), as for the next files of a sequence
            vector<metadata_field> Fields;
            SingleFile.ListMetadata(Fields);
            Core.Reports->Track_Begin(Fields, nullptr);
            track_analysis Analysis_Reports;
            Analysis_Reports.Reports = Core.Reports.get();
            Analysis_Add(Analysis_Reports, SingleFile, 0, *Name, FileMap);
            Core.Reports->Track_End(1);
        }
        return true;
    }
    if (!SingleFile.IsDetected() || SingleFile.ParserCode >= Uncompressed_Max)
        return false;
    if (Edits_IsLeftover && SingleFile.IsEditable())
        Global.Edits_Leftovers.push_back(*Name); // Listed at the end of the run

    // FFmpeg binary for encoding and FFmpeg libraries for the check after encoding, before the analysis of the other files
    if (!Global.CheckFFmpeg(false))
    {
        Global.ProgressIndicator_Stop();
        cerr << Global.FFmpeg_Error << endl;
        return true;
    }

    // Management
    auto IsFlavorKnown = SingleFile.Flavor != (decltype(SingleFile.Flavor))-1; // Unsupported flavor not reported if not encoding (e.g. --info)
    Flavor = IsFlavorKnown ? SingleFile.Flavor_String() : (string(ParserName(SingleFile.ParserCode)) + "/unsupported");
    Width = SingleFile.FrameWidth;
    Height = SingleFile.FrameHeight;
    MayHavePaddingBits = IsFlavorKnown && ((SingleFile.ParserCode == Parser_DPX && dpx::MayHavePaddingBits((dpx::flavor)SingleFile.Flavor, SingleFile.FrameWidth)) || (SingleFile.ParserCode == Parser_TIFF && tiff::MayHavePaddingBits((tiff::flavor)SingleFile.Flavor, SingleFile.FrameWidth)));
    NeedsCheck = SingleFile.ParserCode == Parser_EXR; // As tested by ParseFile_Input(), other cases are known with the analysis of each file

    // License, before the analysis of the other files of a sequence
    if (IsFlavorKnown && Global.Actions[Action_Encode] && !Global.AnalyzeOnly && !Global.IgnoreLicenseKey && !Global.License.IsSupported(SingleFile.ParserCode, (uint8_t)SingleFile.Flavor))
    {
        Global.ProgressIndicator_Stop();
        cerr << "Error: input format flavor " << Flavor << " is not supported by the current license key.\n"
                "       Please contact info@mediaarea.net for a quote or a temporary key." << endl;
        return true;
    }

    if (SingleFile.IsSequence)
    {
        auto OnlyListedFiles = Global.HasAtLeastOneFile && Global.FileOption_IsProvided && Global.Inputs.size() == 1; // Only the given file, but whole sequences of a package
        Input.DetectSequence(Global.HasAtLeastOneFile && !OnlyListedFiles, OnlyListedFiles, Files_Pos, RemovedFiles, Global.Path_Pos_Global, FileName_Template, FileName_StartNumber, FileName_EndNumber, FileList, Global.Actions, &Global.Errors);
    }

    if (SingleFile.Version() == rawcooked::version::v2 && !Global.Actions[Action_VersionValueIsAuto]) // Automatic version: known after the parsing of all files
    {
        Global.ProgressIndicator_Stop();
        if (!Global.Actions[Action_Check] && !Global.Actions[Action_CheckOptionIsSet])
        {
            cerr << "Info: this is a preview release,\n"
                << "      --check is set in order to verify the reversibility.\n"
                << endl;

            Global.SetCheck(true);
        }
    }

    if (SingleFile.ParserCode == Parser_DPX && IsFlavorKnown)
    {
        if (((dpx&)SingleFile).OffsetToData_IsIncoherent && Global.Actions[Action_Encode] && !Global.AnalyzeOnly)
        {
            Global.ProgressIndicator_Stop();
            cerr << "Info: offset to data of the image element not same as offset to image data,\n"
                << "      decoding is not possible with RAWcooked 26.11 and older.\n"
                << endl;
        }
        bool ForceCheck = false;
        if (dpx::IsVFlip(SingleFile.Flavor))
        {
            Global.OutputOptions["vf"] = "vflip"; // TODO: better management of such FFmpeg option
            ForceCheck = true; // TODO: quicker check of FFmpeg support of DPX orientation
        }
        switch ((dpx::flavor)SingleFile.Flavor)
        {
        case dpx::flavor::Raw_Y_10_FilledA_BE: // TODO: remove when we are confident enough, old FFmpeg are not fully compatible and future FFmpeg may change their behavior
        case dpx::flavor::Raw_Y_10_FilledB_BE:
        case dpx::flavor::Raw_Y_12_Packed_BE:
            ForceCheck = true; // TODO: quicker check of FFmpeg support of alternate EOL
            break;
        default:;
        }
        if (ForceCheck && !Global.Actions[Action_Check] && !Global.Actions[Action_CheckOptionIsSet] && !Global.Edits_Enabled) // No reversibility to check when editing
        {
            cerr << "Info: this is a preview release,\n"
                << "      --check is set in order to verify the reversibility.\n"
                << endl;

            Global.SetCheck(true);
        }
    }

    if (SingleFile.ParserCode == Parser_TIFF && IsFlavorKnown)
    {
        bool ForceCheck = false;
        switch ((tiff::flavor)SingleFile.Flavor)
        {
        case tiff::flavor::Raw_RGB_8_U:
        case tiff::flavor::Raw_RGB_16_U_LE:
        case tiff::flavor::Raw_RGB_16_U_BE:
        case tiff::flavor::Raw_RGBA_8_U:
        case tiff::flavor::Raw_RGBA_16_U_LE:
        case tiff::flavor::Raw_Y_8_U:
        case tiff::flavor::Raw_Y_16_U_LE:
        case tiff::flavor::Raw_Y_16_U_BE:
            break;
        default: // TODO: remove when we are confident enough
            ForceCheck = true;
        }
        if (ForceCheck && !Global.Actions[Action_Check] && !Global.Actions[Action_CheckOptionIsSet] && !Global.Edits_Enabled) // No reversibility to check when editing
        {
            cerr << "Info: this is a preview release,\n"
                << "      --check is set in order to verify the reversibility.\n"
                << endl;

            Global.SetCheck(true);
        }
    }

    if (SingleFile.ParserCode == Parser_AVI || SingleFile.ParserCode == Parser_PSD)
    {
        bool ForceCheck = true; // TODO: remove when we are confident enough
        if (ForceCheck && !Global.Actions[Action_Check] && !Global.Actions[Action_CheckOptionIsSet] && !Global.Edits_Enabled) // No reversibility to check when editing
        {
            cerr << "Info: this is a preview release,\n"
                << "      --check is set in order to verify the reversibility.\n"
                << endl;

            Global.SetCheck(true);
        }
    }

    // Summary of the metadata of the files of the track
    if (Global.Metadata_Enabled || Global.Metadata_Show)
    {
        vector<metadata_field> Fields;
        SingleFile.ListMetadata(Fields);
        Metadata = make_shared<metadata>();
        Metadata->Init(move(Fields));
    }

    // Check of the rules about the metadata of the files of the track, if the format has rules
    const auto RuleSets = Global.RuleSets_CollectAll ? (rule_sets)(RuleSets_All | Global.RuleSets) : (rule_sets)(Global.RuleSets | (Core.Reports ? Core.Reports->RuleSets : 0)); // Also the rule sets of the report
    if (Global.CustomRules)
        SingleFile.SetCustomRules(Global.CustomRules); // Also for the edits
    SingleFile.RuleExceptions = Global.RuleExceptions;
    if (RuleSets)
    {
        vector<metadata_rule> List;
        SingleFile.ListRules(List);
        if (!List.empty())
        {
            vector<metadata_field> Fields;
            SingleFile.ListMetadata(Fields);
            Rules = make_shared<metadata_rules>();
            Rules->Init(std::move(List), Fields, RuleSets, Global.CustomRules);
        }
    }

    // Reports about the files of the track
    if (Core.Reports)
    {
        vector<metadata_field> Fields;
        SingleFile.ListMetadata(Fields);
        Core.Reports->Track_Begin(Fields, Rules.get());
        Reports_IsStarted = true;
    }

    if (RemovedFiles.empty())
    {
        size_t Range_First, Range_Last;
        if (Edits_AreWanted && Global.Range.IsSet() && SingleFile.IsEditable() && Edits_Range(Global, Input, Files_Pos, &Input.Files[Files_Pos], 1, Range_First, Range_Last))
            return true; // The file is not in the range
        if (Edits_AreWanted && Edits_Track(Global, SingleFile, 1, 1, true))
            return true;
        if (FirstFile_HasIssue)
            return true;
        RemovedFiles.push_back(Input.Files[Files_Pos]);
        if (!RemovedFiles[0].FileSize)
            RemovedFiles[0].FileSize = FileMap.Size();
        Analysis_Add(Analysis(), SingleFile, 0, *Name, FileMap);
    }
    else
    {
        // Files parsed: all the files, or the files of the range of files to edit
        size_t Range_First = 0;
        size_t Range_Last = RemovedFiles.size() - 1;

        // OverrideCheckPadding info
        bool OverrideCheckPadding = !Global.Actions[Action_CheckPadding] && SingleFile.RAWcooked && SingleFile.RAWcooked->HasInData();
        if (OverrideCheckPadding) // There are non-zero padding bits
        {
            Global.ProgressIndicator_Stop();
            cerr << "Info: non-zero padding bits found in first file,\n"
                << "      forcing the check of padding bits for all files.\n" << endl;
        }
        else if (((SingleFile.ParserCode == Parser_DPX && dpx::MayHavePaddingBits((dpx::flavor)SingleFile.Flavor, SingleFile.FrameWidth))
               || (SingleFile.ParserCode == Parser_TIFF && tiff::MayHavePaddingBits((tiff::flavor)SingleFile.Flavor, SingleFile.FrameWidth)))
              && !Global.Actions[Action_CheckPaddingOptionIsSet] && !Global.Edits_Enabled && !Global.AnalyzeOnly && !Global.FrameMd5Only()) // If --no-checking-padding is not present, and padding bits are not relevant when editing or for the framemd5 file without encoding, and this choice is not requested by an analysis
        {
            Global.ProgressIndicator_Stop();
            if (Global.Actions[Action_Check])
            {
                cerr << "Info: data can contain non-zero padding bits, padding bits will be\n"
                    "      checked only during reversibility check so after encoding,\n"
                    "      and will throw an error if non-zero padding bits are found\n"
                    "      at this moment, and in that case you'll have to re-encode with\n"
                    "      --check-padding option.\n" << endl;
            }
            else
            {
                cerr << "Error: data may contain non-zero padding bits but padding would never\n"
                    "       be tested with the current options, there is a risk of non-\n"
                    "       reversibility, use --no-check-padding for explicitly indicate\n"
                    "       that you are fine with that else use --check-padding for checking\n"
                    "       the padding bits before encoding, or alternatively use --check for\n"
                    "       checking padding bits after encoding (you'll have to re-encode\n"
                    "       with --check-padding option if non-zero padding bits are found).\n" << endl;
                return true;
            }
        }

        if (Global.Edits_Enabled && IsFileNotAccepted(Global, SingleFile.ParserCode == Parser_WAV || SingleFile.ParserCode == Parser_AIFF || SingleFile.ParserCode == Parser_AVI))
            return true; // Before the edit of the files, else the files are edited even if the command is refused
        if (Edits_AreWanted)
        {
            if (Global.Edits_FileCount && !Global.Edits_FileName.empty() && RemovedFiles.size() != Global.Edits_FileCount) // Not the files the caller knows, tested before the first write
            {
                Global.ProgressIndicator_Stop();
                cerr << "Error: content changed since its analysis, nothing is edited (" << RemovedFiles.size() << " files instead of " << Global.Edits_FileCount << ", first file " << *Name << ")." << endl;
                return true;
            }
            if (Global.Range.IsSet() && SingleFile.IsEditable() && Edits_Range(Global, Input, Files_Pos, RemovedFiles.data(), RemovedFiles.size(), Range_First, Range_Last))
                return true;
            if (Edits_Track(Global, SingleFile, RemovedFiles.size(), Range_Last + 1 - Range_First, !Range_First))
                return true;
        }
        auto FirstFile_NotEdited = Global.Edits_Enabled && SingleFile.HasErrors(); // The next files are also edited, as after another file which can not be edited
        if (!Range_First) // Else the first file is out of the range of files to edit, only its format is used
            Analysis_Add(Analysis(), SingleFile, 0, *Name, FileMap); // After the edit of the first file, and before the other files (its parser and its file map are reused for them)

        if (!RemovedFiles[0].FileSize)
            RemovedFiles[0].FileSize = FileMap.Size();
        Global.ProgressIndicator_Start(Input.Files.size() + Range_Last - max(Range_First, (size_t)1) + 1);
        SingleFile.InputInfo->FrameCount = RemovedFiles.size();
        if (Core.ParseFile_AdditionalInputs(SingleFile, FileMap, RemovedFiles, OverrideCheckPadding, Analysis(), Range_First, Range_Last + 1) || FirstFile_NotEdited) {
            return true;
        }
    }
    if (Metadata)
        Metadata->Finish();
    if (Rules)
        Rules->Finish();
    if (Reports_IsStarted)
        Core.Reports->Track_End(RemovedFiles.size());

    // License
    if (!Problem && Global.Actions[Action_Encode])
        Problem = !Global.License.IsSupported(SingleFile.ParserCode, (uint8_t)SingleFile.Flavor);

    // Technical limitations
    if (!Global.Edits_Enabled && (SingleFile.ParserCode == Parser_WAV || SingleFile.ParserCode == Parser_AIFF || SingleFile.ParserCode == Parser_AVI) && ((input_base_uncompressed_audio*)&SingleFile)->BitDepth() > 24) // No encoding when editing
    {
        const auto& c_a = Global.OutputOptions.find("c:a");
        if (c_a == Global.OutputOptions.end())
        {
            Global.ProgressIndicator_Stop();
            cerr << "Info: FLAC encoding is not supported with " << to_string(((input_base_uncompressed_audio*)&SingleFile)->BitDepth()) << "-bit audio input,\n"
                    "      using audio copy (no compression).\n"<< endl;
            Global.OutputOptions["c:a"] = "copy";
        }
        else if (c_a->second == "flac")
        {
            Global.ProgressIndicator_Stop();
            cerr << "Error: FLAC encoding is not supported with " << to_string(((input_base_uncompressed_audio*)&SingleFile)->BitDepth()) << "-bit audio input,\n"
                    "       use -c:a copy.\n" << endl;
            return true;
        }
    }
    if (SingleFile.ParserCode == Parser_AVI && Global.Actions[Action_Encode] && Global.Actions[Action_VulkanEncoder] && ((avi*)&SingleFile)->GetWidth() % 128)
    {
        // FFmpeg Vulkan encoder with FFV1 version 3 and chroma subsampling: width must be a multiple of 64 << chroma_h_shift
        Global.ProgressIndicator_Stop();
        cerr << "Error: ffv1_vulkan encoding of 4:2:2 video (v210) needs a width multiple\n"
                "       of 128 (width is " << ((avi*)&SingleFile)->GetWidth() << "), use -c:v ffv1.\n" << endl;
        return true;
    }

    return false;
}

//---------------------------------------------------------------------------
int core::ParseFile_Uncompressed(parse_info& ParseInfo, size_t Files_Pos)
{
    // Init
    RAWcooked.ResetTrack();
    auto IsNotSequence = false;

    for (int i = 0; i < Uncompressed_Max; i++) {
        auto Parser = CreateParser(i, &Global.Errors);
        if (!Parser)
            continue;
        auto NOK = ParseInfo.ParseFile_Input_Uncompressed(*Parser, Input, Files_Pos);
        if (!NOK && Parser->IsDetected()) {
            switch (i) {
            case Parser_WAV:
            case Parser_AIFF:
                IsNotSequence = true;
                break;
            case Parser_AVI:
                IsNotSequence = true;
                ParseInfo.IsContainer = true;
                ParseInfo.StreamCountMinus1 = ((avi*)Parser)->GetStreamCount() - 1;
                ParseInfo.FrameCount = ((avi*)Parser)->GetFrameCount();
                ParseInfo.FrameRate = ((avi*)Parser)->GetFrameRate();
                // fallthrough
            case Parser_DPX:
            case Parser_TIFF:
            case Parser_EXR:
            case Parser_PSD:
                ParseInfo.Slices = std::to_string(Parser->SliceCount(Global.Actions[Action_Encode] && !Global.AnalyzeOnly && Global.FFmpeg_LimitedSlices())); // Slice layouts accepted by the FFmpeg encoder depend on its version (the binary is not run by an analysis)
            }
            ParseInfo.IsDetected = true;
            delete Parser;
            break;
        }
        delete Parser;
        if (NOK) {
            return 1;
        }
    }

    // Unknown (but test if it is hashsum first)
    if (!ParseInfo.IsDetected)
    {
        bool HashFileParsed;
        const auto SearchExcluded = !Global.Edits_Enabled && (!Input.Exclusion.Files.empty() || !Input.Exclusion.Directories.empty()); // Also without conformance check, the hash file would not match the package
        if (Global.Actions[Action_Conch] || SearchExcluded)
        {
            hashsum HashSum;
            HashSum.HomePath = ParseInfo.Name->substr(Global.Path_Pos_Global);
            FormatPath(HashSum.HomePath);
            if (Global.Actions[Action_Conch])
                HashSum.List = Global.Hashes;
            if (ParseInfo.ParseFile_Input_Uncompressed(HashSum, Input, Files_Pos))
                return 1;
            HashFileParsed = HashSum.IsDetected();
            if (HashFileParsed && SearchExcluded)
            {
                const auto Root = ParseInfo.Name->substr(0, Global.Path_Pos_Global);
                for (const auto& Name : HashSum.Names)
                    if (Input.Exclusion.Contains(Root + HashSum.HomePath + Path_Clean(Name)))
                        Excluded_InHashFiles.push_back(HashSum.HomePath + Name);
            }
        }
        else
            HashFileParsed = false;
        if (HashFileParsed && Global.Actions[Action_Conch])
        {
            auto FileName = ParseInfo.Name->substr(Global.Path_Pos_Global);
            FormatPath(FileName);
            Global.Hashes->Ignore(FileName);
        }
        else if (!HashFileParsed)
        {
            unknown Unknown;
            if (ParseInfo.ParseFile_Input_Uncompressed(Unknown, Input, Files_Pos))
                return 1;
        }
    }

    // End
    if (IsFileNotAccepted(Global, IsNotSequence))
        return 1;
    if (ParseInfo.IsDetected)
    {
        stream Stream;

        Stream.FileName = ParseInfo.RemovedFiles[0].FileName;
        if (!ParseInfo.FileName_StartNumber.empty() && !ParseInfo.FileName_Template.empty())
        {
            Stream.FileName_Template = ParseInfo.FileName_Template;
            Stream.FileName_StartNumber = ParseInfo.FileName_StartNumber;
            Stream.FileName_EndNumber = ParseInfo.FileName_EndNumber;
            Stream.FileList = ParseInfo.FileList;
        }
        Stream.Flavor = ParseInfo.Flavor;
        Stream.Problem = ParseInfo.Problem;
        Stream.Width = ParseInfo.Width;
        Stream.Height = ParseInfo.Height;
        Stream.FileCount = ParseInfo.RemovedFiles.size();
        Stream.FirstLastOnly = Global.AnalyzeOnly && Global.AnalyzeOnly_FirstLast && ParseInfo.RemovedFiles.size() > 2;
        size_t FileSize_Unknown = 0;
        for (const auto& File : ParseInfo.RemovedFiles)
        {
            Stream.FileSize += File.FileSize;
            if (!File.FileSize)
                FileSize_Unknown++;
        }
        for (size_t i = 1; i < ParseInfo.RemovedFiles.size(); i++) // The first file is already there
        {
            const auto& File = ParseInfo.RemovedFiles[i];
            Input.Analyzed_File(File.FileName, Global.Edits_Enabled ? (uintmax_t)-1 : File.FileSize, Global.Edits_Enabled ? file_metadata::Time_Unknown : File.Time); // Changed by the edit
        }
        if (!ParseInfo.FileName_StartNumber.empty() && ParseInfo.FileList.empty())
            Input.Analyzed_Sequence(ParseInfo.RemovedFiles.back().FileName);
        if (FileSize_Unknown && FileSize_Unknown < ParseInfo.RemovedFiles.size()) // Files which were not read
        {
            Stream.FileSize += Stream.FileSize / (ParseInfo.RemovedFiles.size() - FileSize_Unknown) * FileSize_Unknown;
            Stream.FileSize_IsEstimated = true;
        }
        Stream.MayHavePaddingBits = ParseInfo.MayHavePaddingBits;
        Stream.NeedsCheck = ParseInfo.NeedsCheck;
        Stream.Metadata = ParseInfo.Metadata;
        Stream.Rules = ParseInfo.Rules;

        Stream.StreamCountMinus1 = ParseInfo.StreamCountMinus1;
        Stream.IsContainer = ParseInfo.IsContainer;
        Stream.Slices = ParseInfo.Slices;
        if (ParseInfo.IsContainer)
            Stream.FrameCount = ParseInfo.FrameCount;
        else if (!ParseInfo.Slices.empty()) // Video, a frame per file
            Stream.FrameCount = ParseInfo.RemovedFiles.size();
        map<string, string>::iterator FrameRateFromOptions = Global.VideoInputOptions.find("framerate");
        if (FrameRateFromOptions != Global.VideoInputOptions.end())
        {
            Stream.FrameRate = FrameRateFromOptions->second;
            ParseInfo.InputInfo.FrameRate = FrameRate_Value(Stream.FrameRate);
            ParseInfo.FrameRate = ParseInfo.InputInfo.FrameRate;
        }
        else if (ParseInfo.InputInfo.FrameRate)
            Stream.FrameRate = to_string(ParseInfo.InputInfo.FrameRate);

        Output.Streams.push_back(Stream);

        // Pre-set frame_size so ffmpeg's enc_open() does not set it to nb_samples,
        // which the FLAC encoder would reject as an invalid block size
        // if the audio stream has fewer samples than FLAC's minimum block size (16).
        if (ParseInfo.InputInfo.SampleCount > 0 && ParseInfo.InputInfo.SampleCount < 16)
        {
            if (Global.OutputOptions.find("frame_size") == Global.OutputOptions.end())
                Global.OutputOptions["frame_size"] = "16";
        }

        // Duration
        double Duration;
        if (ParseInfo.InputInfo.SampleCount && ParseInfo.InputInfo.SampleRate)
            Duration = ParseInfo.InputInfo.SampleCount / ParseInfo.InputInfo.SampleRate;
        else if (ParseInfo.InputInfo.FrameCount && ParseInfo.InputInfo.FrameRate)
            Duration = ParseInfo.InputInfo.FrameCount / ParseInfo.InputInfo.FrameRate;
        else
            Duration = 0;
        Output.Streams.back().Duration = (!Duration && ParseInfo.FrameCount && ParseInfo.FrameRate) ? ParseInfo.FrameCount / ParseInfo.FrameRate : Duration; // Also from the container (not for the coherency check)

        if (Global.Actions[Action_Coherency])
        {
            if (Duration)
            {
                Global.Durations.push_back(Duration);
                auto FileName = ParseInfo.Name->substr(Global.Path_Pos_Global);
                FormatPath(FileName);
                Global.Durations_FileName.push_back(FileName);
            }
        }
    }

    return 0;
}

//---------------------------------------------------------------------------
int core::ParseFile_Compressed(parse_info& ParseInfo, const string* FileOpenName)
{
    // Init
    string OutputDirectoryName;
    if (Global.OutputFileName.empty() && ParseInfo.Name)
        OutputDirectoryName = *ParseInfo.Name + ".RAWcooked" + PathSeparator;
    else
    {
        OutputDirectoryName = Global.OutputFileName;
        if (!OutputDirectoryName.empty() && OutputDirectoryName.find_last_of("/\\") != OutputDirectoryName.size() - 1)
            OutputDirectoryName += PathSeparator;
    }

    // Matroska
    int ReturnValue = 0;
    bool NoOutputCheck = !Global.Actions[Action_Decode] && !Global.OutputFileName_IsProvided;
    bool HasCheckedReversibility = !NoOutputCheck;
    auto DoesNotHaveReversibility = false;
    vector<string> NotListed; // Files without hash or attachments not in the reversibility data, not checked
    vector<string> NotFound_Excluded; // Files listed in a hash file and not in the package, having an excluded name
    compressed* Result = nullptr; // The file in the results
    size_t Decoding_Frames[decoders_stats::Max] = {};
    double Decoding_Seconds = 0;
    double Decoding_Content_Seconds = 0;
    const uint64_t Compressed_Size = ParseInfo.FileMap.Size();
    uint64_t Decoding_Size = 0; // Size of the decoded files, 0 if unknown
    string OutputDirectory_Info; // Directory compared if it is not the provided one
    string Range_Info; // Files decoded and not decoded with a range of files
    size_t Range_Count = 0; // Files in the range of files, 0 if all the files are decoded or checked
    auto Range_IsRefused = false;
    // With the auto decoder, the check is done again with less FFmpeg decoders with Vulkan (our decoder only if there was 1 of them) if one of them failed early in the file to decode a frame that our decoder can not decode again (not a keyframe), if no issue was found before
    auto Restartable = Global.Actions[Action_AutoDecoder] && !Global.Actions[Action_Decode] && FileOpenName && !Global.Errors.HasErrors() && !Global.Errors.HasWarnings();
    while (!ParseInfo.IsDetected)
    {
        // Threads
        unsigned threads;
        auto OutputOptions_Threads = Global.OutputOptions.find("threads");
        if (OutputOptions_Threads != Global.OutputOptions.end())
            threads = stoul(OutputOptions_Threads->second);
        else
            threads = 0;
        if (!threads)
            threads = thread::hardware_concurrency();
        ThreadPool* Thread_Pool;
        if (threads > 1)
        {
            Thread_Pool = new ThreadPool(threads, [] { trace::ThreadName("Pool"); });
            Thread_Pool->init();
        }
        else
            Thread_Pool = nullptr;

        matroska* M = new matroska(OutputDirectoryName, &Global.Mode, Global.Ask_Callback, Thread_Pool, &Global.Errors);
        M->Quiet = Global.Quiet;
        M->ProgressIndicator_Summary = !Global.ShowStats; // Speed in the stats
        M->ProgressIndicator_Shares = Global.ShowStats;
        M->NoOutputCheck = NoOutputCheck;
        M->OutputDirectory_MayBeTop = Global.OutputFileName_IsProvided && ParseInfo.Name; // Not for the check after an encoding, the directory of the source files is known
        M->RestoreOwner = Global.RestoreOwner;
        M->Excluded = &Global.Excluded;
        M->Progress = &Global.Progress;
        M->Decoders_Check = [this] { return !Global.Cancel && Global.CheckFFmpeg(true); }; // FFmpeg libraries for the FFmpeg decoders, before the decoding; the parsing is stopped the same way by a cancellation
        M->Cancel = &Global.Cancel;
        if (Global.Range.IsSet() && !Global.Range_IsForEncoding && (Global.Actions[Action_Decode] || Global.Actions[Action_Check]))
            M->Range = &Global.Range; // Also for a new check with less decoders
        if (FileOpenName)
            M->FileName = *FileOpenName;
        M->OpenStyle = Global.FileOpenMethod;
        for (size_t i = 0; i < decoders_stats::Max; i++)
            Decoding_Frames[i] = DecodersStats.Frames[i];
        auto Decoding_Start = chrono::steady_clock::now();
        auto Decoding_NOK = ParseFile_Input(*M, ParseInfo.FileMap, &ParseInfo.InputInfo);
        Decoding_Seconds = chrono::duration<double>(chrono::steady_clock::now() - Decoding_Start).count();
        Decoding_Content_Seconds = M->Timestamp_Get() / 1000.0;
        for (size_t i = 0; i < decoders_stats::Max; i++)
            Decoding_Frames[i] = DecodersStats.Frames[i] - Decoding_Frames[i];
        if (!M->OutputDirectory_Top.empty())
            OutputDirectory_Info = "Files are compared with the ones in " + M->OutputDirectory_Top + " itself, as it is the top directory of the stored names";
        Range_Info = M->Range_Info;
        Range_Count = M->Range_Count;
        ffmpeg_decode_failure Failure;
        if (Restartable && M->Decoders_AreMissing && !Global.Cancel && !Global.Stop_Requested && FFmpeg_Library_DecodeFailed(Failure) && Failure.Vulkan && (M->Decoders_AreMissing_Progress < 1.0 / 256 || Failure.Frame < 256)) // Early in the file (1/256 of the file, or the first frames of a short file), else a long check would be done again
        {
            // Same check again with 1 less FFmpeg decoder with Vulkan on this device, issues of the stopped check are forgotten
            delete M;
            delete Thread_Pool;
            AutoDecoder_VulkanMax[Failure.Device] = Failure.Decoders - 1;
            FFmpeg_Library_ResetVulkanIssues();
            Global.Errors.ClearErrors();
            Global.FFmpeg_Error.clear();
            if (!Global.Quiet || Global.Log)
            {
                auto Info = "\nInfo: " + FFmpeg_Library_DecoderName(Failure) + " failed to decode the frame " + to_string(Failure.Frame + 1) + (Failure.Error.empty() ? string() : " (" + Failure.Error + ')') + ",\n      checking again with "
                          + (Failure.Decoders > 1 ? to_string(Failure.Decoders - 1) : string("no")) + " vulkan decoder on this device.\n";
                if (!Global.Quiet)
                    cerr << Info;
                if (Global.Log)
                    *Global.Log += Info;
            }
            ParseInfo.FileMap.Close();
            if (input::OpenInput(ParseInfo.FileMap, *FileOpenName, 0, &Global.Errors, false, 0, nullptr, &Global.Cancel))
            {
                ReturnValue = 1;
                break;
            }
            continue;
        }
        if (M->IsDetected() && !M->Decoders_AreMissing && (!Global.Actions[Action_QuickCheckAfterEncode] || Global.Actions[Action_Info])) // Also a file with errors, but not if the parsing was stopped before the reversibility data (decoders not available, cancellation, quick check after an encoding): nothing is known about the file
        {
            compressed Compressed;
            if (FileOpenName)
                Compressed.FileName = *FileOpenName;
            Compressed.LibraryNameVersion = M->RAWcooked_LibraryNameVersion_Get();
            Compressed.HasHashes = M->Hashes_FromRAWcooked != nullptr;
            Compressed.DecodedSize = M->Decoded_Size;
            if (M->Hashes_FromAttachments)
                Compressed.HashFiles_Count = M->Hashes_FromAttachments->HashFiles_Count();
            Output.Compressed.push_back(Compressed);
            Result = &Output.Compressed.back();
        }
        if (!M->Range_Error.empty())
        {
            // Range of files refused, nothing is written or checked
            Range_IsRefused = true;
            auto Info = "\nError: " + M->Range_Error + '.';
            cerr << Info << endl;
            if (Global.Log)
                *Global.Log += Info + '\n';
            ParseInfo.IsDetected = true;
            DoesNotHaveReversibility = true; // No more info
            ReturnValue = 1;
        }
        else if (Decoding_NOK)
        {
            ReturnValue = 1;
        }
        else if (M->Decoders_AreMissing)
        {
            if (!Global.Cancel) // Else the parsing is stopped by the cancellation
            {
                cerr << '\n' << Global.FFmpeg_Error << endl;
                if (Global.Log)
                    *Global.Log += '\n' + Global.FFmpeg_Error + '\n';
            }
            ParseInfo.IsDetected = true;
            DoesNotHaveReversibility = true; // No more info
            ReturnValue = 1;
        }
        else if (M->IsDetected())
        {
            ParseInfo.IsDetected = true;
            M->Shutdown(); // End of the checks (e.g. attachments), before the use of their results
            Decoding_Size = M->Output_Size_Get();

            if (!HasCheckedReversibility && M->Hashes_FromRAWcooked)
                HasCheckedReversibility = true;
            if (M->Hashes_FromRAWcooked)
                NotListed = M->Hashes_FromRAWcooked->NotListed;
            NotListed.insert(NotListed.end(), M->Attachments_NotListed.begin(), M->Attachments_NotListed.end());
            if (M->Hashes_FromAttachments)
                for (const auto& Name : M->Hashes_FromAttachments->NotFound_Excluded)
                    if (find(Excluded_InHashFiles.begin(), Excluded_InHashFiles.end(), Name) == Excluded_InHashFiles.end()) // Already shown if it is the check after the encoding
                        NotFound_Excluded.push_back(Name);

            if (Global.Actions[Action_Info] || Global.Log)
            {
                string Info;
                if (!M->IsQuickCheck() && !M->RAWcooked_LibraryNameVersion_Get().empty())
                {
                    Info += "\nInfo: Reversibility data created by ";
                    Info += M->RAWcooked_LibraryNameVersion_Get();
                    Info += '.';
                }
                else if (Global.Actions[Action_Decode])
                {
                    Info += "\nInfo: No reversibility data found.";
                }
                if (M->Hashes_FromRAWcooked)
                {
                    Info += "\nInfo: Uncompressed file hashes (used by reversibility check) present.";
                }
                if (M->Hashes_FromAttachments && M->Hashes_FromAttachments->HashFiles_Count())
                {
                    Info += "\nInfo: ";
                    Info += to_string(M->Hashes_FromAttachments->HashFiles_Count());
                    Info += " hash file";
                    if (M->Hashes_FromAttachments->HashFiles_Count() > 1)
                        Info += 's';
                    Info += " (used by conformance check) found.";
                }
                if (Global.Actions[Action_Info])
                {
                    for (const auto& Files : M->Decoded_Files)
                    {
                        Info += "\nInfo: Decoding writes ";
                        Info += Files.FirstName;
                        if (!Files.LastName.empty())
                        {
                            Info += " to ";
                            Info += Files.LastName;
                            Info += " (";
                            Info += to_string(Files.Count);
                            Info += " files)";
                        }
                        Info += '.';
                    }
                }
                cout << endl;
                if (Global.Actions[Action_Info])
                    cout << Info;
                if (Global.Log)
                    *Global.Log += Info;
            }
            if (Global.Actions[Action_Decode] || Global.Actions[Action_Check])
            {
                if (M->RAWcooked_LibraryNameVersion_Get().empty())
                {
                    auto Info = "\nError: No reversibility data found.";
                    cerr << Info;
                    if (Global.Log)
                        *Global.Log += Info;
                    ReturnValue = 1;
                    DoesNotHaveReversibility = true;
                }
            }
        }
        delete M;
        delete Thread_Pool;
        break;
    }

    // End, the results are also data (the lines are not written if quiet)
    string Info;
    string Checked_Text = HasCheckedReversibility ? "Reversibility was checked" : "Decoding was checked";
    if (Range_Count)
        Checked_Text += " for the range of files only (" + to_string(Range_Count) + (Range_Count > 1 ? " files)" : " file)");
    for (const auto& Disabled : FFmpeg_Library_DecodersDisabled())
        if (!Global.Quiet || Global.Log)
            Info += "\nInfo: " + FFmpeg_Library_DecoderName(Disabled) + " failed to decode the frame " + to_string(Disabled.Frame + 1) + (Disabled.Error.empty() ? string() : " (" + Disabled.Error + ')')
                  + ",\n      decoded by the " + (Disabled.ByInternal ? "internal" : "FFmpeg ffv1") + " decoder, this decoder was not used for next frames.";
    if (!OutputDirectory_Info.empty() && !DoesNotHaveReversibility && (!Global.Quiet || Global.Log))
        Info += "\nInfo: " + OutputDirectory_Info + '.'; // Also if there are issues
    if (ParseInfo.IsDetected && !DoesNotHaveReversibility)
    {
        if (Global.Actions[Action_Decode])
        {
            if (Result)
            {
                // Without the path separator at its end, except for a root
                Result->OutputDirectory = OutputDirectoryName;
                const auto Size = Result->OutputDirectory.size();
                if (Size > 1 && Result->OutputDirectory.find_last_of("/\\") == Size - 1 && Result->OutputDirectory[Size - 2] != ':')
                    Result->OutputDirectory.pop_back();
            }
            if (!Global.Quiet)
            {
                cout << "\nInfo: Files are in ";
                cout << OutputDirectoryName;
                cout << ".";
            }
        }
        if (!Range_Info.empty() && (Global.Actions[Action_Decode] || Global.Actions[Action_Check]) && (!Global.Quiet || Global.Log))
            Info += "\nInfo: " + Range_Info + '.';
        if (Global.Actions[Action_Check] && !Global.AnalyzeOnly && !Global.Errors.HasErrors())
        {
            if (Result)
                Result->Checked = Range_Count ? compressed::checked::Range : HasCheckedReversibility ? compressed::checked::Reversibility : compressed::checked::Decoding;
            if (!Global.Quiet)
                Info += "\nInfo: " + Checked_Text + ", no issue detected.";
        }
    }
    if (Global.Actions[Action_Check] && !Global.AnalyzeOnly && Global.Errors.HasErrors() && !Range_IsRefused)
        Info += "\nInfo: " + Checked_Text + ", issues detected, see below.";
    if (!NotListed.empty() && !Global.Quiet)
    {
        sort(NotListed.begin(), NotListed.end());
        NotListed.erase(unique(NotListed.begin(), NotListed.end()), NotListed.end()); // An attachment may be both without hash and not in the attachments of the reversibility data
        Info += "\nInfo: files present but not listed in source, not checked (e.g. attachments added after the encoding):";
        for (size_t i = 0; i < NotListed.size() && i < 10; i++)
        {
            Info += "\n      ";
            Info += NotListed[i];
        }
        if (NotListed.size() > 10)
            Info += "\n      ...";
    }
    if (Global.ShowStats && ParseInfo.IsDetected && !DoesNotHaveReversibility)
    {
        size_t Frames = 0;
        for (auto Decoder_Frames : Decoding_Frames)
            Frames += Decoder_Frames;
        if (Frames)
        {
            Info += "\nInfo: Decoding: ";
            Info += Stats_Speed(Frames, Decoding_Content_Seconds, Decoding_Seconds);

            // Share of each decoder if several decoders are used in parallel, else the decoder
            auto Shares = DecodersStats.Shares(Decoding_Frames);
            if (!Shares.empty())
            {
                Info += " (";
                Info += Shares;
                Info += ')';
            }
            else
            {
                static const char* const Names[decoders_stats::Max] = { "internal ffv1", "FFmpeg ffv1", "FFmpeg ffv1_vulkan" };
                for (size_t i = 0; i < decoders_stats::Max; i++)
                    if (Decoding_Frames[i])
                    {
                        Info += ", ";
                        Info += Names[i];
                    }
            }
            Info += '.';
            if (Decoding_Frames[decoders_stats::Vulkan])
            {
                lock_guard<mutex> Lock(Stats_Mutex);
                for (const auto& Device : Stats_Vulkan_Devices)
                {
                    Info += Device.IsGPU ? "\n      GPU: " : "\n      Vulkan CPU implementation: ";
                    Info += Device.Name;
                    Info += '.';
                }
            }
            if (Decoding_Frames[decoders_stats::Ours] || Decoding_Frames[decoders_stats::FFmpeg])
                Info += Stats_CPU();
            Info += '\n';
        }

        // Not for a part of the files (range of files, issues, --conch alone: end of the audio files not decoded), nor for the check after the encoding (same sizes as the ones of the encoding)
        if ((Global.Actions[Action_Decode] || Global.Actions[Action_Check]) && ParseInfo.Name && !Range_Count && !ReturnValue && !Global.Errors.HasErrors() && !Global.Cancel && !Global.Stop_Requested)
        {
            const auto Sizes = Stats_Sizes("Compressed", Compressed_Size, "decoded", Decoding_Size, Compressed_Size, Decoding_Size);
            if (!Sizes.empty() && (Info.empty() || Info.back() != '\n'))
                Info += '\n';
            Info += Sizes;
        }
    }
    if (!Info.empty() && Info.back() != '\n')
        Info += '\n';
    cout << Info;
    if (Global.Log)
        *Global.Log += Info;
    if (!NotFound_Excluded.empty())
    {
        // Excluded by the encoding, or lost: never silent; all the names are in the log
        const auto Text = to_string(NotFound_Excluded.size()) + (NotFound_Excluded.size() > 1 ? " files listed in a checksum file are not in the package, their names are" : " file listed in a checksum file is not in the package, its name is") + " in the excluded names (see --exclude and --no-exclude)";
        const auto Begin = Info.empty() ? 0 : 1; // Without the first end of line after other lines
        cout << Names_Info(Text, {}, NotFound_Excluded, Global.Quiet ? Names_Count : Names_First).substr(Begin) << endl;
        if (Global.Log)
            *Global.Log += Names_Info(Text, {}, NotFound_Excluded, Names_All).substr(Begin) + '\n';
    }

    return ReturnValue;
}

//---------------------------------------------------------------------------
// File whose format is not known yet: true if it is in a format which can be edited (DPX)
// If it can not be read because it is used by another program: true if its name has the extension of such a format
// Never a file left by an edit (temporary or backup file), it is not edited
static bool Edits_MayBeEditable(const string& Name)
{
    if (File_IsLeftover(Name))
        return false;
    filemap FileMap; // Closed at the end, the file is not held
    if (FileMap.Open_HeaderMode(Name, 4))
    {
        static const char Extension[] = ".dpx";
        const auto Size = sizeof(Extension) - 1;
        if (!FileMap.IsInUse() || Name.size() <= Size)
            return false;
        for (size_t i = 0; i < Size; i++)
            if (tolower((unsigned char)Name[Name.size() - Size + i]) != Extension[i])
                return false;
        return true;
    }
    return FileMap.Readable_End() >= 4 && (!memcmp(FileMap.Data(), "SDPX", 4) || !memcmp(FileMap.Data(), "XPDS", 4)
        || (File_IsRewriteMark(FileMap.Data(), FileMap.Readable_End()) && File_IsRewriteName(Name, ".dpx"))); // Also half written by an interrupted edit, restored when it is parsed
}

//---------------------------------------------------------------------------
bool core::Restore_Interrupted(filemap& FileMap, const string& Name, const function<bool()>& Open)
{
    // Half written: it begins with the mark of a rewrite in place, and the backup, a complete DPX file, is next to it or to the file a symbolic link points to (where the rewrite puts it)
    const auto Size = min((size_t)FileMap.Size(), FileMap.Readable_End());
    if (Size < File_Rewrite_Mark_Size || !File_IsRewriteMark(FileMap.Data(), Size))
        return false;
    string Target;
    File_Replace_Check(Name, &Target);
    if (Target.empty())
        Target = Name;
    const auto Backup = Target + File_Suffix_Original;
    {
        filemap Backup_Map;
        if (Backup_Map.Open_HeaderMode(Backup, 8) || !dpx::IsRewriteBackup(Backup_Map.Data(), min((size_t)8, Backup_Map.Readable_End()), Backup_Map.Size()))
            return false; // Not restored, the parsing says why the file is not usable
    }
    if (!Global.Restore_Ask(Name, Backup))
        return false;

    // Not open here while it is written (as for a rewrite), and opened again whatever the result
    FileMap.Close();
    const auto InUse = [&](const string& FileName, const function<bool()>& IsFree) { return Global.InUse_Retry(FileName, IsFree); };
    {
        file_critical_hold Hold;
        auto IsBackupLeft = false;
        const auto Result = File_Restore(Target, Backup, IsBackupLeft, InUse, &Hold);
        switch (Result)
        {
        case restore::Done:
            Global.Restore_Done(Name, Backup);
            if (IsBackupLeft)
            {
                Global.Edits_BackupLeft(Backup);
                Hold.Message("\nWarning: backup file of an edit which could not be deleted, the file itself is complete: delete this backup file.\n       " + Backup + '\n');
            }
            break;
        case restore::NotDone:
            {
                lock_guard<mutex> Lock(Global.Restored_Mutex);
                Global.Restore_Failed.push_back(Name);
            }
            Hold.Message("\nWarning: file half written by an interrupted edit, not restored from its backup, the file and its backup are kept.\n       " + Name + '\n');
            break;
        default:;
        }
    }
    return Open();
}

//---------------------------------------------------------------------------
// Files half written by an interrupted edit, restored from their backup or not after the question
static void Restored_Show(global& Global)
{
    const auto List_Show = [&](vector<string>& List, const char* Text) {
        if (List.empty())
            return;
        Global.ProgressIndicator_Stop();
        sort(List.begin(), List.end()); // Not in the order of the threads
        cerr << Text;
        if (List.size() > 1)
            cerr << " (x" << List.size() << ')';
        cerr << ".\n";
        for (const auto& Name : List)
            cerr << "       " << Name << '\n';
        cerr << flush;
    };
    List_Show(Global.Restored, "Info: file half written by an interrupted edit, restored from its backup (.rawcooked.orig, deleted)");
    List_Show(Global.Restore_Failed, "Warning: file half written by an interrupted edit, its restore from its backup (.rawcooked.orig) failed, the file and its backup are kept");
}

//---------------------------------------------------------------------------
bool core::ParseFile_Open(filemap& FileMap, file_metadata& FileMetadata, size_t Files_Pos)
{
    const auto& FileName = Input.Files[Files_Pos].FileName;

    // File system metadata, before the reading of the file (access time)
    const auto Metadata_AreStored = Global.Actions[Action_Encode] && !Global.AnalyzeOnly;
    const auto Metadata_Known = Range_Encode_Metadata.find(FileName);
    if (Metadata_Known != Range_Encode_Metadata.end())
        FileMetadata = Metadata_Known->second;
    else if (Metadata_AreStored && input::ReadMetadata(FileMetadata, FileName, &Global.Errors, &Global.Cancel))
        return true; // It would be silently missing

    // Open file
    // Edit, file used by another program: its format is not known yet, the user is asked to free it only if it may be edited
    const auto InUse = [&](const string& Name, const function<bool()>& IsFree)
    {
        return (Global.Edits_FileName.empty() || Name == Global.Edits_FileName) && Edits_MayBeEditable(Name) && Global.InUse_Retry(Name, IsFree);
    };
    if (input::OpenInput(FileMap, FileName, Input.Files[Files_Pos].FileSize, &Global.Errors, Global.Edits_Enabled, 0, nullptr, &Global.Cancel, InUse))
        return true;
    return Restore_Interrupted(FileMap, FileName, [&]() {
            if (Metadata_AreStored && input::ReadMetadata(FileMetadata, FileName, &Global.Errors, &Global.Cancel)) // Of the restored file
                return true; // It would be silently missing
            return input::OpenInput(FileMap, FileName, 0, &Global.Errors, Global.Edits_Enabled, 0, nullptr, &Global.Cancel, InUse); // Its size may be another one
        });
}

//---------------------------------------------------------------------------
// Content of a file of the input, for a range of files to encode
enum class range_content
{
    Other, // Side file
    Image, // File of an image sequence
    Audio,
    Container,
    Matroska,
};
static range_content Range_Content(filemap& FileMap, double& FrameRate)
{
    if (FileMap.Size() >= 4 && !memcmp(FileMap.Data(), "\x1A\x45\xDF\xA3", 4))
        return range_content::Matroska;
    for (int i = 0; i < Uncompressed_Max; i++)
    {
        errors Errors; // Forgotten, the issues of the files which are encoded are found by their parsing
        input_info InputInfo;
        unique_ptr<input_base_uncompressed> Parser(CreateParser(i, &Errors));
        if (!Parser)
            continue;
        Parser->InputInfo = &InputInfo;
        Parser->Parse(FileMap);
        if (!Parser->IsDetected())
            continue;
        FrameRate = InputInfo.FrameRate;
        return Parser->IsSequence ? range_content::Image : (i == Parser_WAV || i == Parser_AIFF) ? range_content::Audio : range_content::Container;
    }
    return range_content::Other;
}

//---------------------------------------------------------------------------
bool core::Range_Encode()
{
    const auto& Range = Global.Range;
    const auto& Option = Range.Option();
    const auto Refuse = [](const string& Message) {
        cerr << "Error: " << Message << '.' << endl;
        return true;
    };
    const auto StoredName = [&](const string& Name) {
        auto Result = Name.substr(Global.Path_Pos_Global);
        FormatPath(Result);
        return Result;
    };
    const auto IsHalfWritten = [&](const string& Name) { return StoredName(Name) + " is half written by an interrupted edit and "; };

    // Image sequence (only its first file is opened) and side files, nothing else
    string Refused; // First other file, refused when it is known that there is an image sequence
    vector<string> HalfWritten; // Files of the image sequence half written by an interrupted edit, whose backup is in the input
    vector<FileEntry> Sequence;
    size_t Sequence_Pos = 0;
    double FrameRate = 0;
    struct hash_file
    {
        string                  Name;
        vector<string>          Files;
    };
    vector<hash_file> HashFiles;
    const size_t HashFile_MaxSize = Global.AttachmentMaxSize != (size_t)-1 ? Global.AttachmentMaxSize : AttachmentMaxSize_Default; // A bigger one is refused by the parsing
    for (size_t i = 0; i < Input.Files.size() && (Refused.empty() || Sequence.empty()); i++)
    {
        if (Global.Cancel || Global.Stop_Requested)
            return true;
        const auto Name = Input.Files[i].FileName;
        if (File_IsLeftover(Name) && Global.Restore_IsDeleted(Name))
            continue; // Backup of a file restored from it
        const auto Name_FromBackup = File_FromBackup(Name);
        if (!Name_FromBackup.empty() && File_IsHalfWritten(Name_FromBackup))
        {
            HalfWritten.push_back(Name_FromBackup); // Not opened yet: restored by the parsing, then the backup is skipped
            continue;
        }
        filemap FileMap;
        file_metadata FileMetadata;
        if (ParseFile_Open(FileMap, FileMetadata, i))
            return true;
        if (File_IsRewriteMark(FileMap.Data(), min((size_t)FileMap.Size(), FileMap.Readable_End())))
            return Refuse(IsHalfWritten(Name) + "is not restored from its backup");
        Range_Encode_Metadata[Name] = FileMetadata;
        double File_FrameRate = 0;
        const auto Content = Range_Content(FileMap, File_FrameRate);
        vector<string> HashFile_Files;
        if (Content == range_content::Other && FileMap.Size() < HashFile_MaxSize)
            HashFile_Files = HashFile_Names((const char*)FileMap.Data(), FileMap.Size());
        if (input::ReadErrors(&FileMap, &Global.Errors))
            return true;
        switch (Content)
        {
        case range_content::Image:
            if (!Sequence.empty())
            {
                Refused = "option " + Option + " needs only one image sequence to encode, " + StoredName(Name) + " is another file to encode";
                break;
            }
            {
                string FileName_Template, FileName_StartNumber, FileName_EndNumber, FileList;
                errors Errors; // Forgotten, the gaps in the range are found by the parsing
                Input.DetectSequence(false, false, i, Sequence, Global.Path_Pos_Global, FileName_Template, FileName_StartNumber, FileName_EndNumber, FileList, Global.Actions, &Errors);
            }
            Sequence_Pos = i;
            FrameRate = File_FrameRate;
            break;
        case range_content::Audio:
            if (Refused.empty())
                Refused = "option " + Option + " can not be used with the audio file " + StoredName(Name) + ", an audio file is not cut: remove it from the input or encode it apart";
            break;
        case range_content::Container:
        case range_content::Matroska:
            if (Refused.empty())
                Refused = "option " + Option + " needs only one image sequence to encode, " + StoredName(Name) + (Content == range_content::Matroska ? " is a Matroska file" : " is another file to encode");
            break;
        default:
            if (!HashFile_Files.empty())
                HashFiles.push_back({ StoredName(Name), move(HashFile_Files) });
        }
    }
    if (Sequence.empty())
        return Refuse("option " + Option + " needs an image sequence to encode, the input has none");
    if (!Refused.empty())
        return Refuse(Refused);

    // Frame rate, the one of the encoding of the whole image sequence also if the first file is out of the range
    auto& FrameRate_Text = Global.VideoInputOptions["framerate"];
    if (FrameRate_Text.empty())
        FrameRate_Text = FrameRate ? to_string(FrameRate) : string("24");
    uint64_t FrameDuration = 0;
    if (!Range.Time_Option().empty())
    {
        const auto Value = FrameRate_Value(FrameRate_Text);
        if (!(Value >= 0.000001 && Value <= 1000000))
            return Refuse("option " + Range.Time_Option() + " can not be used with the frame rate " + FrameRate_Text);
        FrameDuration = (uint64_t)(1000000000 / Value); // As in the output file
    }

    // Files in the range
    vector<FileEntry> Files;
    size_t Last = 0;
    Range.Select(Sequence.size(), FrameDuration, [&](size_t i) { return Sequence[i].FileName; }, [&](size_t i) {
        Files.push_back(Sequence[i]);
        Last = i;
    });
    if (Files.empty())
        return Refuse(Range.NoFileText(Sequence.size(), Sequence.front().FileName, Sequence.back().FileName));

    // File out of the range half written by an interrupted edit: not read, so it would not be restored
    for (const auto& Name : HalfWritten)
        if (find_if(Files.begin(), Files.end(), [&](const FileEntry& File) { return File.FileName == Name; }) == Files.end())
            return Refuse(IsHalfWritten(Name) + "is out of the range of files (it would not be restored from its backup): include it in the range of files or encode without a range of files");

    // Hash files: they are stored whole, so they must not list files of the image sequence out of the range (whatever the directory in the list)
    struct name_parts
    {
        string                  Before;
        string                  After;
        uint64_t                Number = 0;
        bool                    HasNumber;
        name_parts(string Name)
        {
            Name.erase(0, Name.find_last_of("/\\") + 1);
            size_t Number_Pos, Number_Size;
            HasNumber = FileName_FrameNumber(Name, Number_Pos, Number_Size);
            if (!HasNumber)
                return;
            FileName_FrameNumber(Name, Number);
            Before = Name.substr(0, Number_Pos);
            After = Name.substr(Number_Pos + Number_Size);
        }
    };
    const name_parts First_Name(Files.front().FileName);
    const name_parts Last_Name(Files.back().FileName);
    if (First_Name.HasNumber)
        for (const auto& HashFile : HashFiles)
            for (const auto& File : HashFile.Files)
            {
                const name_parts File_Name(File);
                if (File_Name.HasNumber && File_Name.Before == First_Name.Before && File_Name.After == First_Name.After && (File_Name.Number < First_Name.Number || File_Name.Number > Last_Name.Number))
                    return Refuse("the checksum file " + HashFile.Name + " does not match the range of files, it lists files of the image sequence out of the range (e.g. " + File + "), this is not supported");
            }

    // Info
    Range_Encode_Count = Files.size();
    Range_Encode_Info = "range of files " + FileName_FrameNumber_Text(Files.front().FileName);
    if (Files.size() > 1)
        Range_Encode_Info += " to " + FileName_FrameNumber_Text(Files.back().FileName);
    Range_Encode_Info += ", " + file_range::CountText(Files.size(), "file") + " encoded";
    if (Files.size() < Sequence.size())
        Range_Encode_Info += ", " + file_range::CountText(Sequence.size() - Files.size(), "image file") + " not encoded";

    // Only these files are parsed
    Input.Sequence_HasMoreFiles = Last + 1 < Sequence.size();

    // Files of the image sequence which are not selected whatever is added or removed (a start by time depends on the count of files before it)
    const auto First_FileName = Files.front().FileName;
    size_t Number_Pos, Number_Size;
    if (FileName_FrameNumber(First_FileName, Number_Pos, Number_Size))
    {
        uint64_t Last_Number = 0;
        FileName_FrameNumber(Files.back().FileName, Last_Number);
        const auto HasMoreFiles = Input.Sequence_HasMoreFiles;
        Input.IsOutOfRange = [this, First_FileName, Number_Pos, Number_Size, Last_Number, HasMoreFiles](const string& Name)
        {
            const auto& Range = Global.Range;
            uint64_t Number;
            if (Name.size() != First_FileName.size() || Name.compare(0, Number_Pos, First_FileName, 0, Number_Pos) || Name.compare(Number_Pos + Number_Size, string::npos, First_FileName, Number_Pos + Number_Size, string::npos) || !FileName_FrameNumber(Name, Number))
                return false;
            return (Range.Start_Unit == file_range::Unit_Number && Number < Range.Start)
                || (Range.End_Unit == file_range::Unit_Number ? Number > Range.End : (HasMoreFiles && Number > Last_Number));
        };
    }
    Input.Files.erase(Input.Files.begin() + Sequence_Pos);
    Input.Files.insert(Input.Files.begin() + Sequence_Pos, Files.begin(), Files.end());
    return false;
}

//---------------------------------------------------------------------------
int core::ParseFile(size_t Files_Pos)
{
    // Init
    parse_info ParseInfo(*this);
    ParseInfo.Name = &Input.Files[Files_Pos].FileName;

    // Backup of a file restored from it in this run: no more there
    if (File_IsLeftover(*ParseInfo.Name) && Global.Restore_IsDeleted(*ParseInfo.Name))
        return 0;

    // Open file
    if (ParseFile_Open(ParseInfo.FileMap, ParseInfo.FileMetadata, Files_Pos))
        return 1;
    const auto& FileMetadata = ParseInfo.FileMetadata;
    Input.Analyzed_File(*ParseInfo.Name, Global.Edits_Enabled ? (uintmax_t)-1 : ParseInfo.FileMap.Size(), !Global.Edits_Enabled && FileMetadata.Has(file_metadata::ModificationTime) ? FileMetadata.Times[file_metadata::ModificationTime] : file_metadata::Time_Unknown); // Changed by the edit

    // Compressed content
    if (int Value = ParseFile_Compressed(ParseInfo, ParseInfo.Name))
        return Value;
    if (ParseInfo.IsDetected)
        return 0;

    // Uncompressed content
    if (int Value = ParseFile_Uncompressed(ParseInfo, Files_Pos))
        return Value;
    if (ParseInfo.IsDetected)
        return 0;

    // Attachments
    size_t AttachmentSizeFinal = (Global.AttachmentMaxSize != (size_t)-1) ? Global.AttachmentMaxSize : AttachmentMaxSize_Default;
    if (ParseInfo.FileMap.Size() >= AttachmentSizeFinal)
    {
        cout << "Error: " << *ParseInfo.Name << " is not small, expected to be an attachment?\nUse --attachment-max-size for bigger attachments (current maximum is " << AttachmentSizeFinal << " bytes),\nor contact info@mediaarea.net if you want support of such file." << endl;
        return 1;
    }
    if (!ParseInfo.FileMap.Empty()) // Ignoring file with size of 0
    {
        attachment Attachment;
        Attachment.FileName_In = *ParseInfo.Name;
        Attachment.FileName_Out = ParseInfo.Name->substr(Global.Path_Pos_Global);
        FormatPath(Attachment.FileName_Out);
        Attachment.FileSize = ParseInfo.FileMap.Size();
        Output.Attachments.push_back(Attachment);
    }
    return 0;
}

//---------------------------------------------------------------------------
int core::Run(const char* argv[], int argc)
{
    // A core runs once, its options and its results are the ones of this run
    if (HasRun)
    {
        cerr << "Error: internal error, a core object runs once." << endl;
        return 1;
    }
    HasRun = true;
    const auto Run_Start = chrono::steady_clock::now();
    const auto Run_Start_Time = (int64_t)chrono::duration_cast<chrono::nanoseconds>(chrono::system_clock::now().time_since_epoch()).count(); // As the times in file_metadata
    filemap::ReadErrors_Take(&Global.Errors); // Read errors of a previous core with the same address, if any

    // Nothing is kept from a previous run in the same process, except the FFmpeg libraries if they are loaded
    FFmpeg_Library_Reset(); // Before the command line, which may provide a library

    // Manage command line
    Global.Stop_Requested = false;
    if (int Value = Global.ManageCommandLine(argv, argc))
        return Value;
    Global.Edits_Run = File_Run_New();
    VulkanDecoders_Devices = Global.VulkanDecoders;

    // Statistics and Vulkan device not found of a previous run are not kept either
    {
        lock_guard<mutex> Lock(Stats_Mutex);
        Stats_Vulkan_Devices.clear();
        Stats_NoDevice_IsShown = false;
    }
    DecodersStats.Vulkan_Selected = Global.ShowStats ? Stats_VulkanSelected : nullptr;
    DecodersStats.Decoder_NotUsed = !Global.Quiet && (Global.ShowStats || Global.Actions[Action_VulkanEncoder]) ? Stats_DecoderNotUsed : nullptr; // Also without the stats if the GPU is used by the encoder: the check after the encoding is expected to use it
    FFmpeg_Library_SetVulkanMissing((size_t)-1);

    // Analyze input
    if (int Value = Input.AnalyzeInputs(Global))
        return Value;
    input::Sort(Input.Files);
    if (!Global.Edits_Only()) // No track is created by an edit
        Input.Files_VideoFirst(); // Before the parsing: the inputs of FFmpeg and the reversibility data describe the tracks by position, in the order of the parsing

    // Range of files to encode, before anything is written
    if (Global.Range_IsForEncoding && Range_Encode())
    {
        if (Global.Errors.HasErrors())
            cerr << Global.Errors.ErrorMessage() << endl;
        Restored_Show(Global);
        return 1;
    }

    // Reports written during the analysis of the files
    if ((Global.MetadataReport || Global.RulesReport || Global.SequenceReport || Global.ChecksumReport) && !Global.Inputs.empty())
    {
        // Default names from the first input, as the other outputs
        auto Input_Name = Global.Inputs[0];
        if (Input_Name.size() > 1 && (Input_Name.back() == '/'
        #if defined(_WIN32) || defined(_WINDOWS)
            || Input_Name.back() == '\\'
        #endif // defined(_WIN32) || defined(_WINDOWS)
            ))
            Input_Name.pop_back();
        Reports = make_shared<reports>();
        if (Global.MetadataReport)
            Reports->Metadata_FileName = Global.MetadataReport_FileName.empty() ? Input_Name + ".metadata.csv" : Global.MetadataReport_FileName;
        if (Global.RulesReport)
        {
            Reports->Rules_FileName = Global.RulesReport_FileName.empty() ? Input_Name + ".rules.csv" : Global.RulesReport_FileName;
            Reports->RuleSets = Global.RuleSets ? Global.RuleSets : RuleSets_All; // All rule sets if none is requested
        }
        if (Global.SequenceReport)
        {
            Reports->Sequence_FileName = Global.SequenceReport_FileName.empty() ? Input_Name + ".sequence.csv" : Global.SequenceReport_FileName;
            Reports->Sequence_Full = Global.SequenceReport_Full;
        }
        if (Global.ChecksumReport)
        {
            if (Global.ChecksumReport_FileName.empty())
            {
                // Name of embARC, in the directory of the other reports
                auto Path_Pos = Input_Name.find_last_of(
                #if defined(_WIN32) || defined(_WINDOWS)
                    "/\\"
                #else // defined(_WIN32) || defined(_WINDOWS)
                    '/'
                #endif // defined(_WIN32) || defined(_WINDOWS)
                    );
                Reports->Checksum_FileName = (Path_Pos == string::npos ? string() : Input_Name.substr(0, Path_Pos + 1)) + ChecksumReport_DefaultName();
            }
            else
                Reports->Checksum_FileName = Global.ChecksumReport_FileName;
        }
        if (!Reports->Open(Global))
            return 1;
    }

    // Parse files
    Global.Stop_IsHandled = true; // Intermediate files are created from now
    RAWcooked.FileName = Global.rawcooked_reversibility_FileName;
    if (Global.Actions[Action_VersionValueIsAuto])
        RAWcooked.Version = rawcooked::version::mini;
    else if (Global.Actions[Action_Version2]) 
        RAWcooked.Version = rawcooked::version::v2;
    int Value = 0;
    const auto Edits_Only = Global.Edits_Only();
    auto Edits_Failed = false;
    for (size_t i = 0; i < Input.Files.size(); i++)
    {
        if (Global.Cancel)
            break;
        const auto ErrorCount = Global.Errors.ErrorCount();
        Value = ParseFile(i);
        if (Value && Edits_Only && Global.Errors.ErrorCount() != ErrorCount && !Global.Stop_Requested)
        {
            // Edits: a file which can not be edited is reported (error), the other tracks are still edited, as the other files of its track
            Edits_Failed = true;
            Value = 0;
            continue;
        }
        if (Value || Global.Stop_Requested)
            break;
    }
    if (Edits_Failed && !Value)
        Value = 1;
    if (Global.Range_IsForEncoding && !Value && !Global.Cancel && !Global.Stop_Requested && (Output.Streams.size() != 1 || Output.Streams[0].FileCount != Range_Encode_Count))
    {
        Global.ProgressIndicator_Stop();
        cerr << "Error: content changed since the selection of the range of files, nothing is encoded." << endl;
        Value = 1;
    }

    // Directories of the input directory, with their file system metadata, as ZIP archivers (the decoding creates the empty ones and restores the metadata after the creation of the files)
    if (!Value && !Global.Cancel && !Global.Stop_Requested)
        for (const auto& Directory : Input.Directories)
        {
            RAWcooked.ResetTrack(); // Not a file of the last track
            if (Directory.Name.size() <= Global.Path_Pos_Global)
                continue; // Not in the stored part of the names
            parse_params Params;
            Params.Unique = true;
            Params.IsDirectory = true;
            Params.InputFile_Name = Directory.Name.substr(Global.Path_Pos_Global);
            FormatPath(Params.InputFile_Name);
            if (Directory.Metadata)
                Params.InputFile_Metadata = &Directory.Metadata;
            RAWcooked.Parse(Params);
        }
    if (Global.Cancel)
        Value = 1; // The run fails and nothing more is run or written (also tested before the next steps)
    RAWcooked.Close();
    if (Global.Stop_Requested && !Value)
        Value = 1;
    if (Reports && !Reports->Close())
    {
        Global.ProgressIndicator_Stop();
        cerr << "Error: a report can not be written." << endl;
        Value = 1;
    }

    // Automatic version of the output
    if (!Value && Global.Actions[Action_VersionValueIsAuto] && RAWcooked.Version == rawcooked::version::v2)
    {
        Global.ProgressIndicator_Stop();
        cerr << "Info: big reversibility file support is needed,\n"
            << "      decoding is not possible with RAWcooked older than version 21.09.\n"
            << endl;
        cerr << "Info: RAWcooked reversibility file version is set to 2.\n"
            << endl;

        if (!Global.Actions[Action_Check] && !Global.Actions[Action_CheckOptionIsSet])
        {
            cerr << "Info: this is a preview release,\n"
                << "      --check is set in order to verify the reversibility.\n"
                << endl;

            Global.SetCheck(true);
        }
    }

    // Coherency checks
    if (Global.Actions[Action_Coherency])
    {
        input::CheckDurations(Global.Durations, Global.Durations_FileName, &Global.Errors);
    }

    // Hashes
    if (Global.Actions[Action_Hash])
    {
        Global.Hashes->NoMoreHashFiles();
        for (const auto& Name : Excluded_InHashFiles)
            Global.Hashes->NotSelected(Name); // Known, see the info about these files
        Global.Hashes->Finish();
        Global.Hashes->CheckFromFiles = true;
        Global.Hashes->WouldBeError = true;
    }

    // Read errors not reported by the parsing (e.g. hash of a file in another thread)
    if (input::ReadErrors(nullptr, &Global.Errors) && !Value)
        Value = 1;

    // Progress indicator
    Global.ProgressIndicator_Stop();

    // Edits for one track only: not a success if the track is not found (e.g. the files changed since the track was listed), nothing is edited
    if (!Value && Global.Edits_Enabled && !Global.Edits_FileName.empty() && !Global.Edits_Accepted && Global.Edits_NotEditable.none())
    {
        cerr << "Error: track to edit not found (first file " << Global.Edits_FileName << ")." << endl;
        Value = 1;
    }

    // Info about the excluded files, never silent; all the names are in the log
    sort(Excluded_InHashFiles.begin(), Excluded_InHashFiles.end(), [](const string& l, const string& r) { return input::FileName_Compare(l, r) < 0; });
    Excluded_InHashFiles.erase(unique(Excluded_InHashFiles.begin(), Excluded_InHashFiles.end()), Excluded_InHashFiles.end()); // May be in several hash files
    const auto Exclusion_Info = [&](names_shown Shown)
    {
        auto Info = Input.Exclusion_Info(Global.Path_Pos_Global, Shown);
        if (!Excluded_InHashFiles.empty())
            Info += Names_Info(to_string(Excluded_InHashFiles.size()) + (Excluded_InHashFiles.size() > 1 ? " files listed in a checksum file are" : " file listed in a checksum file is") + " excluded from the input, the checksum file does not match the package", {}, Excluded_InHashFiles, Shown);
        return Info;
    };
    if (Global.Quiet)
    {
        auto Info = Exclusion_Info(Names_Count);
        if (!Info.empty())
            cerr << Info.substr(1) << endl;
        if (Global.Log)
        {
            Info = Exclusion_Info(Names_All);
            if (!Info.empty())
                *Global.Log += Info.substr(1) + '\n';
        }
    }

    // Info
    if (!Global.Quiet)
    {
        string PrefixContent;
        auto ComputePrefix = [&](const string& FileName)
        {
            if (PrefixContent.size() > FileName.size())
                PrefixContent.resize(FileName.size());
            for (size_t j = 0; j < PrefixContent.size(); j++)
                if (PrefixContent[j] != FileName[j])
                {
                    PrefixContent.resize(j);
                    break;
                }
        };
        for (size_t i = 0; i < Output.Streams.size(); i++)
        {
            auto IsTemplate = !Output.Streams[i].FileName_Template.empty();
            const string& FileName = IsTemplate ? Output.Streams[i].FileName_Template : Output.Streams[i].FileName;
            if (!i)
            {
                PrefixContent = FileName;
                continue;
            }
            ComputePrefix(FileName);
        }
        for (const auto& Attachment : Output.Attachments)
        {
            ComputePrefix(Attachment.FileName_In);
        }
        PrefixContent.resize(PrefixContent.find_last_of("/\\") + 1); // Directories only, not the beginning of the file names
        auto PrefixSize = PrefixContent.size();

        if (Global.Log)
        {
            *Global.Log += GetLibraryName();
            *Global.Log += ' ';
            *Global.Log += GetLibraryVersion();
            if (((Global.Actions[Action_Encode] && !Global.AnalyzeOnly) || Global.FrameMd5Only()) && !Global.Cancel && !Global.FFmpeg_Version().empty()) // The binary is not run by an analysis, nor after a cancellation (the log is not written)
            {
                *Global.Log += ", FFmpeg ";
                *Global.Log += Global.FFmpeg_Version();
            }
            *Global.Log += "\nParameters used:";
            for (int i = 1; i < argc; i++)
            {
                if (Global.LogFile_IgnorePos.find(i) != Global.LogFile_IgnorePos.end())
                    continue;
                if (!strcmp(argv[i], "-b") || !strcmp(argv[i], "--bin-name"))
                {
                    i++;
                    continue;
                }
                *Global.Log += ' ';
                *Global.Log += argv[i];
            }
            *Global.Log += '\n';

            string PackageName;
            if (PrefixSize)
            {
                if (PrefixContent.find_first_of("\\/", PrefixContent.size() - 1) != string::npos)
                    PrefixContent.pop_back();
                PackageName = PrefixContent;
                if (!PackageName.empty())
                {
                    auto Pos = PackageName.find_last_of("\\/");
                    if (Pos != string::npos)
                        PackageName.erase(0, Pos + 1);
                }
            }
            *Global.Log += '\n';
            if (!PackageName.empty())
            {
                *Global.Log += "Package name: ";
                *Global.Log += PackageName;
                *Global.Log += '\n';
            }
        }

        string Message;
        const char* FlavorNotSupported = "\n *** This input format flavor is not supported by the current license key. ***";
        for (size_t i = 0; i < Output.Streams.size(); i++)
        {
            if (i)
                Message += '\n';
            Message += "Track ";
            Message += to_string(i + 1);
            Message += ":\n ";
            auto IsTemplate = !Output.Streams[i].FileName_Template.empty();
            const string& FileName = IsTemplate ? Output.Streams[i].FileName_Template : Output.Streams[i].FileName;
            #if defined(_WIN32) || defined(_WINDOWS)
            auto FileName2 = FileName.substr(PrefixSize);
            size_t Pos = 0;
            for (;;)
            {
                Pos = FileName2.find('\\');
                if (Pos == string::npos)
                    break;
                FileName2[Pos] = '/';
                Pos++;
            }
            Message += FileName2;
            #else
            Message += FileName.substr(PrefixSize);
            #endif
            if (IsTemplate)
            {
                Message += "\n (";
                Message += Output.Streams[i].FileName_StartNumber;
                Message += " --> ";
                Message += Output.Streams[i].FileName_EndNumber;
                if (Output.Streams[i].HasGaps())
                    Message += ", with gaps";
                Message += ')';
            }
            Message += "\n ";
            Message += Output.Streams[i].Flavor;
            if (Output.Streams[i].Problem)
                Message += FlavorNotSupported;
        }
        if (!Output.Attachments.empty())
        {
            Message += "\nAttachments:";
            for (const auto& Attachment : Output.Attachments)
            {
                Message += "\n ";
                Message += Attachment.FileName_In.substr(PrefixSize);
            }
        }
        string Message_End;
        if (Global.Edits_Accepted && !Global.Edits_Range.empty())
        {
            // Range of files to edit, the other files are not read
            const auto Count = Global.Edits_Range_Count;
            const auto Done = min<uint64_t>(Global.Edits_Files_Done, Count);
            Message_End += "\nInfo: range of files " + Global.Edits_Range + ", ";
            if (Done != Count)
                Message_End += to_string(Done) + " of ";
            Message_End += to_string(Count) + (Count > 1 ? " files edited" : " file edited");
            if (Global.Edits_Range_NotEdited)
                Message_End += ", " + to_string(Global.Edits_Range_NotEdited) + (Global.Edits_Range_NotEdited > 1 ? " image files" : " image file") + " not edited";
            Message_End += '.';
        }
        cerr << Message << Exclusion_Info(Names_First) << Message_End << endl;
        if (Global.Log)
        {
            for (;;)
            {
                auto Pos = Message.find(FlavorNotSupported);
                if (Pos == string::npos)
                    break;
                Message.erase(Pos, strlen(FlavorNotSupported));
            }
            *Global.Log += Message + Exclusion_Info(Names_All) + Message_End;
            *Global.Log += '\n';
        }
    }

    // Summary of the metadata of the tracks
    if (!Value && Global.Metadata_Show)
        cout << Metadata_Summary(Output.Streams) << flush;

    // Violations of the rule sets: only shown, nothing is refused
    if (!Value && Global.RuleSets)
    {
        const auto Warnings = Rules_Warnings(Output.Streams, Global.RuleSets, Global.CustomRules.get());
        if (!Warnings.empty())
            cerr << '\n' << Warnings << flush;
    }

    if (!Value && Global.Errors.HasWarnings())
    {
        cerr << Global.Errors.ErrorMessage() << endl;
        switch (Global.Mode)
        {
        case AlwaysNo: Value = 1; break;
        case AlwaysYes: break;
        default:
            if (Global.AnalyzeOnly)
                break; // No question, the warnings are only shown
            if ((!Value && (Global.Actions[Action_Encode] || Global.FrameMd5Only()) && !Output.Streams.empty())
                || (Global.Actions[Action_Check] && !Global.Errors.HasErrors() && !Global.OutputFileName.empty() && !Output.Streams.empty()))
            {
                if (!Global.Question_Callback || !Global.Question_Callback("Do you want to continue despite warnings?"))
                    Value = 1;
            }
        }
    }


    // FFmpeg, for the encoding or for the framemd5 file only
    const auto FrameMd5Only = Global.FrameMd5Only();
    auto Stop_DuringEncoding = false;
    string Encoding_Info; // Shown when the output file is complete
    if ((Global.Stop_Requested || Global.Cancel) && !Value)
        Value = 1;
    if (!Value && ((Global.Actions[Action_Encode] && !Global.AnalyzeOnly) || FrameMd5Only))
    {
        auto Encoding_Start = chrono::steady_clock::now();
        Value = Output.Process(Global, RAWcooked.Version == rawcooked::version::v2);
        if (Global.Stop_Requested)
        {
            Stop_DuringEncoding = !Global.DisplayCommand;
            if (!Value)
                Value = 1;
        }
        auto Encoding_Seconds = chrono::duration<double>(chrono::steady_clock::now() - Encoding_Start).count();
        if (!Value && Global.ShowStats && !Global.DisplayCommand && !Output.Streams.empty() && !FrameMd5Only)
        {
            // Duration of the content, with the frame rate given to FFmpeg if the input files have none
            double FrameRate = 0;
            auto FrameRate_Option = Global.VideoInputOptions.find("framerate");
            if (FrameRate_Option != Global.VideoInputOptions.end())
                FrameRate = FrameRate_Value(FrameRate_Option->second);
            size_t Frames = 0;
            double Content_Seconds = 0;
            for (const auto& Stream : Output.Streams)
            {
                Frames += Stream.FrameCount;
                auto Duration = Stream.Duration;
                if (!Duration && Stream.FrameCount && !Stream.IsContainer && FrameRate > 0)
                    Duration = Stream.FrameCount / FrameRate;
                Content_Seconds = max(Content_Seconds, Duration);
            }
            auto& Info = Encoding_Info;
            Info = "\nInfo: Encoding: " + Stats_Speed(Frames, Content_Seconds, Encoding_Seconds);
            const auto c_v = Global.OutputOptions.find("c:v");
            Info += ", FFmpeg ";
            Info += c_v == Global.OutputOptions.end() ? string("ffv1") : c_v->second;
            Info += '.';
            if (Global.Actions[Action_VulkanEncoder])
            {
                // Name of the device if it is the first one (default device of FFmpeg), from FFmpeg libraries
                const auto Device = Global.OutputOptions.find("init_hw_device");
                bool IsGPU = false;
                string Name;
                if (Device != Global.OutputOptions.end() && Device->second.find("vulkan=vk:0") != string::npos)
                    Name = FFmpeg_Library_VulkanName(&IsGPU);
                if (!Name.empty())
                {
                    Info += IsGPU ? "\n      GPU: " : "\n      Vulkan CPU implementation: ";
                    Info += Name;
                    Info += '.';
                }
            }
            else
                Info += Stats_CPU();
            Info += '\n';
        }
    }

    // Handling of big reversibility files
    auto Append_Failed = false;
    if (Global.Cancel)
        Value = 1;
    if (!Value && Global.Actions[Action_Encode] && !Global.AnalyzeOnly && RAWcooked.Version == rawcooked::version::v2 && !Output.Streams.empty())
    {
        rawcooked RAWcooked_Big;
        RAWcooked_Big.Version = rawcooked::version::v2;
        RAWcooked_Big.Errors = &Global.Errors;
        const auto ErrorCount = Global.Errors.ErrorCount();
        filemap ReversibilityFile;
        if (Global.DisplayCommand)
        {
            RAWcooked.Close();
            RAWcooked.Rename(Global.rawcooked_reversibility_FileName + ".tmp");
            ReversibilityFile.Open_ReadMode(RAWcooked.FileName);
            RAWcooked_Big.FileName = Global.rawcooked_reversibility_FileName;
        }
        else
        {
            ReversibilityFile.Open_ReadMode(Global.rawcooked_reversibility_FileName);
            RAWcooked_Big.FileName = Global.OutputFileName;
        }
        RAWcooked_Big.ReversibilityFile = &ReversibilityFile;
        if (ReversibilityFile.IsOpen() && ReversibilityFile.Size() == RAWcooked.WrittenSize())
            RAWcooked_Big.Parse();
        else
            RAWcooked.SetErrorReversibilityFileRead(); // Missing or not as it was written, not appended
        RAWcooked_Big.Close(); // Some write errors are known only here
        input::ReadErrors(&ReversibilityFile, &Global.Errors);
        if (Global.Errors.ErrorCount() != ErrorCount)
        {
            // Not checked, not seen as a good file
            Value = 1;
            Append_Failed = !Global.DisplayCommand;
        }
        if (Global.DisplayCommand)
        {
            ReversibilityFile.Close();
            RAWcooked.Delete();
        }
    }

    // Statistics of the encoding
    if (!Encoding_Info.empty())
    {
        // Sizes of the input files are the ones of the analysis
        uint64_t Input_Size = 0;
        auto Input_Size_IsKnown = true;
        for (const auto& Stream : Output.Streams)
        {
            Input_Size += Stream.FileSize;
            if (!Stream.FileSize || Stream.FileSize_IsEstimated)
                Input_Size_IsKnown = false;
        }
        for (const auto& Attachment : Output.Attachments)
            Input_Size += Attachment.FileSize;
        filemap OutputFile;
        if (!Value && Input_Size_IsKnown && !OutputFile.Open_HeaderMode(Global.OutputFileName, 4))
            Encoding_Info += Stats_Sizes("Input", Input_Size, "output", OutputFile.Size(), OutputFile.Size(), Input_Size);
        OutputFile.Close();
        cout << Encoding_Info << endl; // Empty line before the check
        if (Global.Log)
            *Global.Log += Encoding_Info;
    }

    // RAWcooked file
    auto IsDeleted = false;
    if (!Global.DisplayCommand || Global.Stop_Requested) // Kept for the displayed command, except after a stop
        IsDeleted = !RAWcooked.Delete();
    Global.Stop_IsHandled = false; // No intermediate file from now
    if (Global.Stop_Requested)
    {
        Global.ProgressIndicator_Stop();
        if (!Global.InUse_Aborted.empty())
            cerr << "\nStopped" << (Global.Mode == AlwaysNo ? "" : " by the user") << ", file '" << Global.InUse_Aborted << "' is used by another program; the files which are not yet edited are left as they are." << endl;
        else
            cerr << "\nStopped by the user" << (IsDeleted ? ", the reversibility data file is deleted." : ".") << endl;
        if (Stop_DuringEncoding)
            cerr << "Warning: " << (FrameMd5Only ? Global.FrameMd5FileName : Global.OutputFileName) << " is incomplete, it must not be used." << endl;
    }

    // Input compared with what the analysis read: a file written during the encoding is not in the output file, or not as it is now
    auto Input_Comparison = input::Comparison_Same;
    if (!Value && Global.Actions[Action_Encode] && !Global.AnalyzeOnly && !Global.DisplayCommand && !Output.Streams.empty())
    {
        // Written by this run, maybe in the input directory
        file_identities Outputs;
        const auto Outputs_Protocol = !Global.OutputFileName.compare(0, 5, "file:") ? 5 : 0; // The name may be given with the protocol of FFmpeg
        for (const auto& Name : { Global.OutputFileName.substr(Outputs_Protocol), Global.FrameMd5FileName, Global.LogFileName })
            Outputs.Add(Name);
        for (const auto& Name : Global.MoreOutputOptions) // Maybe other output files of FFmpeg
            Outputs.Add(Name);
        if (Reports)
            for (const auto& Name : { Reports->Metadata_FileName, Reports->Rules_FileName, Reports->Sequence_FileName, Reports->Checksum_FileName })
                Outputs.Add(Name);
        Outputs.Add_StandardOutputs();
        vector<string> Outputs_Directories; // Decoding of the RAWcooked files which are in the input
        for (const auto& Compressed : Output.Compressed)
            if (!Compressed.OutputDirectory.empty())
                Outputs_Directories.push_back(Compressed.OutputDirectory);

        Input_Comparison = Input.Analyzed_Compare(Global, Run_Start_Time, Outputs, Outputs_Directories);
        if (Input_Comparison != input::Comparison_Same)
            Value = 1; // The output file is not checked, it must not be seen as a good one
    }
    if (Global.Cancel)
        Input_Comparison = input::Comparison_Same; // Nothing is said about the input
    const auto Input_IsSame = Input_Comparison == input::Comparison_Same;

    // Check result
    if (!Value && !Global.DisplayCommand && !Global.AnalyzeOnly && (!Global.Actions[Action_CheckOptionIsSet] || Global.Actions[Action_Check]) && !Global.Errors.HasErrors() && !Global.OutputFileName.empty() && !Output.Streams.empty())
    {
        parse_info ParseInfo(*this);
        ParseInfo.FileMap.ReadErrors_SetOwner(&Global.Errors);
        Value = ParseInfo.FileMap.Open_ReadMode(Global.OutputFileName);
        if (Value)
        {
            cerr << "Error: output file '" << Global.OutputFileName << "' can not be opened, it is not checked." << endl;
            if (!Global.Actions[Action_Encode]) // Without encoding, an existing file is checked
                cerr << "       It is not created because encoding is disabled by " << (Global.Actions[Action_Info] ? "--info" : Global.Actions[Action_Conch] ? "--conch" : "--no-encode") << ", add --encode as last option for encoding." << endl;
        }
        else
        {
            // Configure for a 2nd pass
            auto FileOpenName = Global.OutputFileName;
            ParseInfo.Name = NULL;
            Global.OutputFileName_IsProvided = !Global.Actions[Action_Hash]; // If hashes are present in the file, output is checked by using hashes, the source files are not read again (also if the name of the output file was provided)

            // Remove the part of the input already in RAWcooked file data (file names are stored from Path_Pos_Global)
            Global.OutputFileName = Global.Inputs[0].substr(0, Global.Path_Pos_Global);

            // Parse (check mode)
            Global.Actions.set(Action_QuickCheckAfterEncode, !Global.Actions[Action_Check]);
            Global.Actions.set(Action_Decode, false); // Override config
            Global.Actions.set(Action_Hash, false); // The hashes of the decoded files are compared with the ones of the source files, the output file is not hashed
            Value = ParseFile_Compressed(ParseInfo, &FileOpenName);
            if (!Value && !ParseInfo.IsDetected)
            {
                cout << '\n' << "Error: " << Global.OutputFileName << endl;
                cout << "       output file can not be checked! Is it fine?" << endl;
                Value = 1;
            }
        }
    }

    // Range of files encoded
    if (!Value && !Range_Encode_Info.empty() && !Global.DisplayCommand && !Global.AnalyzeOnly && (!Global.Quiet || Global.Log))
    {
        const auto Info = "\nInfo: " + Range_Encode_Info + ".\n";
        if (!Global.Quiet)
            cout << Info << flush;
        if (Global.Log)
            *Global.Log += Info;
    }

    // Edits: an error if no track of the input accepted them
    if ((!Value || !Input_IsSame) && Global.Edits_Enabled && !Global.Edits_Accepted && !Global.Inputs.empty())
    {
        cerr << '\n';
        if (Global.Edits_NotEditable.none())
            cerr << "Edit: content to edit not found.\n"; // No track at all, e.g. only attachments
        for (size_t i = 0; i < Parser_Max; i++)
            if (Global.Edits_NotEditable[i])
                cerr << "Edit: " << ParserName((parser)i) << " files can not be edited.\n";
        cerr << "See --help-edit for the list of formats and keys." << endl;
        Value = 1;
    }

    // Global errors
    input::ReadErrors(nullptr, &Global.Errors); // Not reported by the check after the encoding
    if (Global.Errors.HasErrors())
    {
        const auto Message = Global.Errors.ErrorMessage();
        cerr << Message << endl;
        if (Global.Log && (!Input_IsSame || Append_Failed))
            *Global.Log += Message + '\n';
        if (!Value)
            Value = 1;
    }
    if (Append_Failed)
    {
        const auto Message = "Warning: " + Global.OutputFileName + " is incomplete, it must not be used.";
        cerr << Message << endl;
        if (Global.Log)
            *Global.Log += Message + '\n';
    }
    if (!Input_IsSame)
    {
        auto Message = "Warning: " + Global.OutputFileName;
        if (Input_Comparison == input::Comparison_Changed)
            Message += " is not checked and may not have the content of the input, encode again when the input is complete, or use --check on this file if the change does not matter.";
        else
            Message += " is not checked, the input can not be read again after the encoding and it is not known if it changed, use --check on this file.";
        cerr << Message << endl;
        if (Global.Log)
            *Global.Log += Message + '\n';
    }

    // Edit, files which were left because they are used by another program (they are also in the errors, as files which can not be written)
    if (!Global.InUse_Ignored.empty())
    {
        Global.ProgressIndicator_Stop();
        cerr << "Warning: file used by another program, not edited";
        if (Global.InUse_Ignored.size() > 1)
            cerr << " (x" << Global.InUse_Ignored.size() << ')';
        cerr << ".\n";
        for (const auto& Name : Global.InUse_Ignored)
            cerr << "       " << Name << '\n';
        cerr << flush;
    }

    // Edit, files which are not edited because they are files left by an edit
    if (!Global.Edits_Leftovers.empty())
    {
        Global.ProgressIndicator_Stop();
        cerr << "Warning: temporary or backup file left by an edit, not edited";
        if (Global.Edits_Leftovers.size() > 1)
            cerr << " (x" << Global.Edits_Leftovers.size() << ')';
        cerr << ".\n";
        for (const auto& Name : Global.Edits_Leftovers)
            cerr << "       " << Name << '\n';
        cerr << flush;
    }

    // Edit, backup files which are still there after the write of their file
    if (!Global.Edits_BackupsLeft.empty())
    {
        Global.ProgressIndicator_Stop();
        cerr << "Warning: backup file of an edit which could not be deleted, the file itself is complete: delete this backup file";
        if (Global.Edits_BackupsLeft.size() > 1)
            cerr << " (x" << Global.Edits_BackupsLeft.size() << ')';
        cerr << ".\n";
        for (const auto& Name : Global.Edits_BackupsLeft)
            cerr << "       " << Name << '\n';
        cerr << flush;
    }

    Restored_Show(Global);

    // Duration of the whole run (analysis, encoding or decoding, check)
    if (Global.ShowStats && !Global.DisplayCommand && !Global.Cancel)
    {
        Global.ProgressIndicator_Stop();
        string Info = "Info: Total duration: " + Stats_Duration(chrono::duration<double>(chrono::steady_clock::now() - Run_Start).count()) + ".\n";
        cout << Info << flush;
        if (Global.Log)
            *Global.Log += Info;
    }

    // Log
    if (Global.Cancel)
        Value = 1;
    else if (Global.Log)
    {
        file LogFile;
        auto IsWanted = LogFile.Open_WriteMode(Global.LogFileName, string(), true) != file::Error_FileAlreadyExists; // Created, or not created due to an error
        if (!IsWanted)
        {
            if (Global.Mode == AlwaysNo)
            {
                cerr << "Error: File '" << Global.LogFileName << "' already exists.\n";
                Value = 1;
            }
            else
            {
                bool WriteLog = false;
                if (Global.Mode != AlwaysYes)
                {
                    if (Global.Question_Callback && Global.Question_Callback("File '" + Global.LogFileName + "' already exists. Overwrite?"))
                        WriteLog = true;
                    else
                        Value = 1;
                }
                else
                    WriteLog = true;
                if (WriteLog)
                {
                    LogFile.Open_WriteMode(Global.LogFileName, string(), false, true);
                    IsWanted = true;
                }
            }
        }
        if (LogFile.IsOpen())
        {
            auto Write_Result = LogFile.Write((const uint8_t*)Global.Log->c_str(), Global.Log->size());
            if (LogFile.Close() || Write_Result)
            {
                cerr << "Error: File '" << Global.LogFileName << "' can not be written.\n";
                if (!Value)
                    Value = 1;
            }
        }
        else if (IsWanted) // Not an error if the existing file is not overwritten
        {
            cerr << "Error: File '" << Global.LogFileName << "' can not be created.\n";
            if (!Value)
                Value = 1;
        }
    }

    return Value;
}
