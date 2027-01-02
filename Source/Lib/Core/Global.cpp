/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cfloat>
#include <climits>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#if defined(_WIN32) || defined(_WINDOWS)
    #include <direct.h>
    #define getcwd _getcwd
    #define popen _popen
    #define pclose _pclose
    #define WIN32_LEAN_AND_MEAN
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <unistd.h>
    #if defined(__APPLE__)
        #include <sys/sysctl.h>
    #else
        #include <fstream>
    #endif
#endif
#include "Lib/Core/Global.h"
#include "Lib/Core/Core.h"
#include "Lib/Core/Embarc.h"
#include "Lib/Core/Help.h"
#include "Lib/CoDec/FFmpeg_Library.h"
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Glue
void global_ProgressIndicator_Show(global* G)
{
    G->ProgressIndicator_Show();
}

//---------------------------------------------------------------------------
global::~global()
{
    ProgressIndicator_Stop(); // Its thread uses this object
    delete Hashes;
    delete Log;
}

//---------------------------------------------------------------------------
int global::SetOutputFileName(const char* FileName)
{
    OutputFileName = FileName;
    OutputFileName_IsProvided = true;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetComputeOutputHash(bool Value)
{
    Actions.set(Action_ComputeOutputHash, Value);
    return 0;
}

//---------------------------------------------------------------------------
// Path of the FFmpeg binary run by cmd: a directory with ';' breaks the search of the libraries of the binary, the short path (8.3) is used if available
static string Cmd_PathWithoutSemicolon(const string& Path)
{
    #if defined(_WIN32) || defined(_WINDOWS)
    if (Path.find(';') == string::npos)
        return Path;
    auto Size = GetShortPathNameA(Path.c_str(), nullptr, 0); // Same code page as the command line
    if (!Size)
        return Path;
    string Result(Size, '\0');
    Size = GetShortPathNameA(Path.c_str(), &Result[0], Size);
    if (!Size || Size >= Result.size())
        return Path;
    Result.resize(Size);
    if (Result.find(';') != string::npos)
        return Path; // No short name (e.g. disabled on the volume)
    return Result;
    #else
    return Path;
    #endif
}

//---------------------------------------------------------------------------
int global::SetBinName(const char* FileName)
{
    // FFmpeg binary, or libavcodec library for the FFmpeg decoders
    if (!FFmpeg_Library_SetPath(FileName))
    {
        BinName = Cmd_PathWithoutSemicolon(FileName);
        #if defined(_WIN32) || defined(_WINDOWS)
        if (BinName.find_first_of(" \t&|<>^(),;=") != string::npos && BinName.front() != '\"')
            BinName = '\"' + BinName + '\"'; // Used as is in command lines, as the searched binary; quoted if a character is special for cmd (% is escaped by Cmd_PercentEscaped only out of quotes)
        #else
        if (BinName.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./-+,:@%~") != string::npos && BinName.front() != '\"')
            BinName = QuotedName(BinName); // Used as is in command lines, as the searched binary; quoted if a character may be special for the shell
        #endif
    }
    return 0;
}

//---------------------------------------------------------------------------
const string& global::FFmpeg_Version()
{
    if (FFmpeg_Version_IsComputed)
        return FFmpeg_Version_Value;
    FFmpeg_Version_IsComputed = true;

    // Output of the binary
    string Text;
    int Value;
    if (Run_Callback)
        Value = Run_Callback(BinName + " -version", &Text);
    else
    {
        #if defined(_WIN32) || defined(_WINDOWS)
        auto Command = Cmd_PercentEscaped(BinName) + " -version 2>NUL";
        if (Command.front() == '\"')
            Command = '\"' + Command + '\"'; // cmd /c removes the first and last quotes of the command if it starts with a quote
        #else
        auto Command = BinName + " -version 2>/dev/null";
        #endif
        FILE* F = popen(Command.c_str(), "r");
        if (!F)
            return FFmpeg_Version_Value;
        char Result[256] = { };
        while (fgets(Result, sizeof(Result), F)) // Whole output, so the binary is not stopped by a closed pipe
            Text += Result;
        Value = pclose(F);
    }

    // Parsing of the lines
    istringstream Lines(Text);
    string Line;
    string Version;
    if (getline(Lines, Line))
    {
        // e.g. "ffmpeg version 8.0 Copyright..."
        auto Result2 = strchr(Line.c_str(), ' ');
        if (Result2)
        {
            Result2++;
            if (!strncmp(Result2, "version ", 8))
                Result2 += 8;
            Version.assign(Result2, strcspn(Result2, " \r\n"));
        }
    }
    uint32_t Libavcodec_Version = 0;
    while (getline(Lines, Line))
    {
        // e.g. "libavcodec     62. 11.100 / 62. 11.100", the version of the loaded library is after the slash
        unsigned Major, Minor, Micro, Major_Loaded, Minor_Loaded, Micro_Loaded;
        auto Count = sscanf(Line.c_str(), "libavcodec %u.%u.%u / %u.%u.%u", &Major, &Minor, &Micro, &Major_Loaded, &Minor_Loaded, &Micro_Loaded);
        if (Count == 6)
            Libavcodec_Version = (Major_Loaded << 16) | (Minor_Loaded << 8) | Micro_Loaded;
        else if (Count >= 3)
            Libavcodec_Version = (Major << 16) | (Minor << 8) | Micro;
    }
    if (!Value)
    {
        FFmpeg_Version_Value = Version;
        FFmpeg_Libavcodec_Version = Libavcodec_Version;
    }
    return FFmpeg_Version_Value;
}

//---------------------------------------------------------------------------
bool global::FFmpeg_LimitedSlices()
{
    // The FFV1 encoder accepts 2x more slices per line than per column and 32 slices per column since libavcodec 62.1.100 (FFmpeg 8.0)
    FFmpeg_Version();
    return FFmpeg_Libavcodec_Version && FFmpeg_Libavcodec_Version < ((62 << 16) | (1 << 8) | 100);
}

//---------------------------------------------------------------------------
bool global::FFmpeg_EncoderTagIsKept()
{
    // The name of the encoder is set before the metadata options since libavcodec 61.20.100 (FFmpeg 8.0), before it was set after them and only if there was no encoder tag
    FFmpeg_Version();
    return FFmpeg_Libavcodec_Version && FFmpeg_Libavcodec_Version < ((61 << 16) | (20 << 8) | 100);
}

//---------------------------------------------------------------------------
bool global::CheckFFmpeg(bool IsCompressed)
{
    // No FFmpeg binary or library is needed by the analysis of uncompressed inputs (the decoders of a compressed input are checked as usual)
    if (AnalyzeOnly && !IsCompressed)
        return true;

    // FFmpeg libraries are needed by the FFmpeg decoders for compressed input, or for the check after encoding
    if ((Actions[Action_FFmpegDecoder] || Actions[Action_VulkanDecoder])
     && (IsCompressed || ((Actions[Action_Encode] || Actions[Action_Check]) && !DisplayCommand && (!Actions[Action_CheckOptionIsSet] || Actions[Action_Check]))))
    {
        string Error;
        if (!FFmpeg_Library_Load(&Error))
        {
            FFmpeg_Error = "Error: decoder value '" + Decoder_Value + "' is not available (" + Error + ").";
            return false;
        }
    }

    // FFmpeg decoder with Vulkan failed to decode a frame that our decoder can not decode again (also with the auto decoder)
    ffmpeg_decode_failure Failure;
    if (FFmpeg_Library_DecodeFailed(Failure))
    {
        auto Decoder = Failure.Device ? "vulkan" + to_string(Failure.Device) : string("vulkan");
        FFmpeg_Error = "Error: " + FFmpeg_Library_DecoderName(Failure) + " failed to decode the frame " + to_string(Failure.Frame + 1) + (Failure.Error.empty() ? string() : " (" + Failure.Error + ')') + ",\n"
                       "       which no other decoder can decode again (not a keyframe, or no other\n"
                       "       decoder for it), decoding is stopped. It may be an issue of this\n"
                       "       decoder" + (Failure.Vulkan ? string(" (e.g. of the ") + (Failure.IsGPU ? "GPU or of its driver" : "Vulkan implementation") + ')' : string()) + " or of the file, test with\n"
                     + (Failure.Vulkan && Failure.Decoders > 1
                     ? "       1 vulkan decoder on this device, e.g. --decoder internal+" + Decoder + '.'
                     : string("       the internal decoder, --decoder internal."));
        return false;
    }

    if ((Actions[Action_FFmpegDecoder] || Actions[Action_VulkanDecoder])
     && (IsCompressed || ((Actions[Action_Encode] || Actions[Action_Check]) && !DisplayCommand && (!Actions[Action_CheckOptionIsSet] || Actions[Action_Check]))))
    {
        // Vulkan device of a vulkan decoder not available (known when the decoder creates the device) or not usable by the decoder (known when the decoder decodes the first frame)
        auto Vulkan_Missing = FFmpeg_Library_VulkanMissing();
        if (Vulkan_Missing != (size_t)-1)
        {
            string Name;
            bool IsGPU, Unsupported;
            if (FFmpeg_Library_VulkanSetupFailed(Name, IsGPU, Unsupported))
            {
                if (Unsupported)
                    FFmpeg_Error = "Error: decoder value '" + Decoder_Value + "' is not available (the FFmpeg ffv1_vulkan decoder does not support this stream, e.g. FFV1 version 0 or 1, or is not in this FFmpeg build, not an issue of the file).";
                else
                    FFmpeg_Error = "Error: decoder value '" + Decoder_Value + "' is not available (the FFmpeg ffv1_vulkan decoder can not be initialized on "
                                 + (Name.empty() ? "the Vulkan device with index " + to_string(Vulkan_Missing) : Name)
                                 + ", issue of this decoder, e.g. of the " + (IsGPU ? "GPU or of its driver" : "Vulkan implementation") + ", not of the file).";
            }
            else
                FFmpeg_Error = "Error: decoder value '" + Decoder_Value + "' is not available (unable to find Vulkan device with index " + to_string(Vulkan_Missing) + ").";
            return false;
        }
    }

    // Auto decoder because the video encoder is ffv1_vulkan, for the check after encoding: our decoder if the FFmpeg libraries are not available (the FFmpeg binary may be available without them)
    if (Actions[Action_AutoDecoder] && Actions[Action_VulkanEncoder] && !Decoder_IsProvided
     && !IsCompressed && (Actions[Action_Encode] || Actions[Action_Check]) && !DisplayCommand && (!Actions[Action_CheckOptionIsSet] || Actions[Action_Check]))
    {
        string Error;
        if (!FFmpeg_Library_Load(&Error))
        {
            Actions.reset(Action_AutoDecoder);
            Actions.set(Action_InternalDecoder);
            if (!Quiet)
            {
                ProgressIndicator_Stop();
                cerr << "Info: FFmpeg Vulkan decoder is not available (" << Error << "),\n"
                        "      internal decoder is used for the check after encoding.\n" << endl;
            }
        }
    }

    // FFmpeg binary is needed for encoding, and for the framemd5 file without encoding
    if (IsCompressed || (!Actions[Action_Encode] && !FrameMd5Only()) || DisplayCommand || !FFmpeg_Version().empty())
        return true;
    FFmpeg_Error = "Error: FFmpeg binary " + BinName + " can not be run, it is needed for " + (Actions[Action_Encode] ? "encoding" : "the framemd5 file");
    if (!BinName_IsProvided)
        FFmpeg_Error += " (ffmpeg-ma or ffmpeg is searched in the directory of the executable, in its ffmpeg, ffmpeg/lib or ffmpeg/bin subdirectory or in PATH)";
    FFmpeg_Error += '.';
    return false;
}

//---------------------------------------------------------------------------
string global::CPU_Name()
{
    string Name;
    #if defined(_WIN32) || defined(_WINDOWS)
        char Value[256];
        DWORD Value_Size = sizeof(Value);
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, nullptr, Value, &Value_Size) == ERROR_SUCCESS)
            Name = Value;
    #elif defined(__APPLE__)
        char Value[256];
        size_t Value_Size = sizeof(Value);
        if (!sysctlbyname("machdep.cpu.brand_string", Value, &Value_Size, nullptr, 0))
            Name.assign(Value, strnlen(Value, Value_Size));
    #else
        ifstream CpuInfo("/proc/cpuinfo");
        string Line;
        while (getline(CpuInfo, Line))
        {
            if (Line.compare(0, 10, "model name") && Line.compare(0, 8, "Hardware"))
                continue;
            auto Pos = Line.find(':');
            if (Pos != string::npos)
            {
                Name = Line.substr(Pos + 1);
                break;
            }
        }
    #endif

    // Clean up of the spaces
    auto Begin = Name.find_first_not_of(' ');
    auto End = Name.find_last_not_of(' ');
    Name = Begin == string::npos ? string() : Name.substr(Begin, End - Begin + 1);
    if (Name.empty())
        Name = "unknown CPU";
    if (auto Threads = thread::hardware_concurrency())
        Name += " (" + to_string(Threads) + " threads)";
    return Name;
}

//---------------------------------------------------------------------------
int global::SetLicenseKey(const char* Key, bool StoreIt)
{
    LicenseKey = Key;
    StoreLicenseKey = StoreIt;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetSubLicenseId(uint64_t Id)
{
    if (!Id || Id >= 127)
    {
        cerr << "Error: sub-licensee ID must be between 1 and 126.\n";
        return 1;
    }
    SubLicenseId = Id;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetSubLicenseDur(uint64_t Dur)
{
    if (Dur > 12)
    {
        cerr << "Error: sub-licensee duration must be between 0 and 12.\n";
        return 1;
    }
    SubLicenseDur = Dur;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetDisplayCommand()
{
    DisplayCommand = true;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetAcceptFiles()
{
    AcceptFiles = true;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetCheck(bool Value)
{
    Actions.set(Action_Check, Value);
    Actions.set(Action_CheckOptionIsSet);
    if (Value)
        return SetDecode(false);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetQuickCheck()
{
    Actions.set(Action_Check, false);
    Actions.set(Action_CheckOptionIsSet, false);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetCheck(const char* Value, int& i)
{
    if (Value && (strcmp(Value, "0") == 0 || strcmp(Value, "partial") == 0))
    {
        SetCheckPadding(false);
        ++i; // Next argument is used
        cerr << "Warning: \" --check " << Value << "\" is deprecated, use \" --no-check-padding\" instead.\n" << endl;
        return 0;
    }
    if (Value && (strcmp(Value, "1") == 0 || strcmp(Value, "full") == 0))
    {
        SetCheckPadding(true);
        ++i; // Next argument is used
        cerr << "Warning: \" --check " << Value << "\" is deprecated, use \" --check-padding\" instead.\n" << endl;
        return 0;
    }

    SetCheck(true);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetCheckPadding(bool Value)
{
    Actions.set(Action_CheckPadding, Value);
    Actions.set(Action_CheckPaddingOptionIsSet);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetQuickCheckPadding()
{
    Actions.set(Action_CheckPadding, false);
    Actions.set(Action_CheckPaddingOptionIsSet, false);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetAcceptGaps(bool Value)
{
    Actions.set(Action_AcceptGaps, Value);
    Actions.set(Action_RejectGaps, false);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetVersion(const char* Value)
{
    if (Value[0] == '1' && !Value[1])
    {
        Actions.set(Action_VersionValueIsAuto, false);
        Actions.set(Action_Version2, false);
        return 0;
    }
    if (Value[0] == '2' && !Value[1])
    {
        Actions.set(Action_VersionValueIsAuto, false);
        Actions.set(Action_Version2);
        return 0;
    }
    cerr << "Error: unknown version value '" << Value << "'." << endl;
    return 1;
}

//---------------------------------------------------------------------------
int global::SetCoherency(bool Value)
{
    Actions.set(Action_Coherency, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetConch(bool Value)
{
    Actions.set(Action_Conch, Value);
    if (Value)
    {
        SetDecode(false);
        SetEncode(false);
    }
    return 0;
}

//---------------------------------------------------------------------------
int global::SetDecode(bool Value)
{
    Actions.set(Action_Decode, Value);
    return 0;
}

//---------------------------------------------------------------------------
// Edit having this key in a list of edits (the case of the keys is ignored), end of the list if none
static map<string, string>::iterator Edits_Find(map<string, string>& Edits, const string& Key)
{
    auto Lower = [](string Text) -> string { transform(Text.begin(), Text.end(), Text.begin(), ::tolower); return Text; };
    const auto Key_Lower = Lower(Key);
    auto Edit = Edits.begin();
    while (Edit != Edits.end() && Lower(Edit->first) != Key_Lower)
        ++Edit;
    return Edit;
}

//---------------------------------------------------------------------------
int global::SetEdit(const char* Value)
{
    int Result = SetAll(false);
    if (Result)
        return Result;

    auto Delimiter = strchr(Value, '=');
    if (!Delimiter) {
        cerr << "Error: --edit value '" << Value << "' is not in the key=value form.\nSee --help-edit for the list of keys." << endl;
        return 1;
    }
    auto ValueS = string(Value);
    const auto Key = ValueS.substr(0, Delimiter - Value);
    const auto Previous = Edits_Find(Edits, Key);
    if (Previous != Edits.end())
        Edits.erase(Previous); // A later edit replaces the one having the same key, whatever the case of the key
    Edits[Key] = ValueS.substr(Delimiter - Value + 1);
    Edits_Enabled = true;
    return 0;
}

//---------------------------------------------------------------------------
bool Edits_Load(const string& FileName, vector<pair<string, string>>& Edits, string& Error)
{
    Edits.clear();
    Error.clear();
    filemap FileMap;
    if (FileMap.Open_ReadMode(FileName))
    {
        Error = "file '" + FileName + "' can not be read";
        return false;
    }
    const auto Data = (const char*)FileMap.Data();
    const auto Size = FileMap.Size();
    if (Embarc_Edits_IsJson(Data, Size))
    {
        // File of changes of embARC
        if (!Embarc_Edits_Parse(Data, Size, Edits, Error))
        {
            Error = "file '" + FileName + "', " + Error;
            return false;
        }
        return true;
    }
    size_t Pos = Size >= 3 && !memcmp(Data, "\xEF\xBB\xBF", 3) ? 3 : 0; // BOM
    for (size_t Line = 1; Pos < Size; Line++)
    {
        // Line without its end
        auto End = Pos;
        while (End < Size && Data[End] != '\n')
            End++;
        auto Text_End = End;
        if (Text_End > Pos && Data[Text_End - 1] == '\r')
            Text_End--;
        auto Begin = Pos;
        Pos = End + 1;
        while (Begin < Text_End && (Data[Begin] == ' ' || Data[Begin] == '\t'))
            Begin++;
        if (Begin == Text_End || Data[Begin] == '#')
            continue; // Empty line or comment

        // Key without spaces around it, the value is kept as is
        auto Delimiter = Begin;
        while (Delimiter < Text_End && Data[Delimiter] != '=')
            Delimiter++;
        auto Key_End = Delimiter;
        while (Key_End > Begin && (Data[Key_End - 1] == ' ' || Data[Key_End - 1] == '\t'))
            Key_End--;
        if (Delimiter == Text_End || Key_End == Begin)
        {
            Edits.clear();
            Error = "line " + to_string(Line) + " of file '" + FileName + "' is not in the key=value form";
            return false;
        }
        Edits.emplace_back(string(Data + Begin, Key_End - Begin), string(Data + Delimiter + 1, Text_End - Delimiter - 1));
    }
    return true;
}

//---------------------------------------------------------------------------
string ChecksumReport_DefaultName()
{
    const auto Time = time(nullptr);
    struct tm Local;
    #if defined(_WIN32) || defined(_WINDOWS)
        const auto IsOk = !localtime_s(&Local, &Time);
    #else
        const auto IsOk = localtime_r(&Time, &Local) != nullptr;
    #endif
    char Text[32];
    if (!IsOk || !strftime(Text, sizeof(Text), "%Y%m%d%H%M", &Local))
        Text[0] = '\0';
    return string("ImageDataChecksumReport_") + Text + ".csv";
}

//---------------------------------------------------------------------------
bool Edits_Save(const string& FileName, const vector<pair<string, string>>& Edits, string& Error)
{
    Error.clear();
    string Content;
    for (const auto& Edit : Edits)
    {
        const auto& Key = Edit.first;
        if (Key.empty() || Key.find_first_of("=\r\n") != string::npos || Key[0] == '#' || Key[0] == ' ' || Key[0] == '\t' || Key.back() == ' ' || Key.back() == '\t' || Edit.second.find_first_of("\r\n") != string::npos)
        {
            Error = "edit \"" + Key + "\" can not be stored in a file";
            return false;
        }
        Content += Key;
        Content += '=';
        Content += Edit.second;
        Content += '\n';
    }
    file File;
    if (File.Open_WriteMode(FileName, string(), false, true))
    {
        Error = "file '" + FileName + "' can not be created";
        return false;
    }
    const auto Write_Result = File.Write((const uint8_t*)Content.data(), Content.size());
    if (File.Close() || Write_Result)
    {
        Error = "file '" + FileName + "' can not be written";
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
int global::SetEditFile(const char* FileName)
{
    int Result = SetAll(false);
    if (Result)
        return Result;

    vector<pair<string, string>> List;
    string Error;
    if (!Edits_Load(FileName, List, Error)) {
        cerr << "Error: --edit-file, " << Error << ".\nSee --help-edit for the list of keys." << endl;
        return 1;
    }
    Edits_FromFiles.insert(Edits_FromFiles.end(), List.begin(), List.end());
    Edits_Enabled = true;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetRuleSet(rule_set RuleSet, bool Value)
{
    RuleSets = RuleSets_Set(RuleSets, RuleSet, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetRuleException(rule_exception Exception, bool Value)
{
    if (Exception < RuleException_Max)
        RuleExceptions = (rule_exceptions)(Value ? RuleExceptions | (1 << Exception) : RuleExceptions & ~(1 << Exception));
    return 0;
}

//---------------------------------------------------------------------------
// Exception of a --rules-...-allow-... option (Value is true) or of a --no-rules-...-allow-... option (Value is false), RuleException_Max if it is not such an option
static rule_exception RuleException_FromOption(const char* Option, bool& Value)
{
    if (strncmp(Option, "--", 2))
        return RuleException_Max;
    Value = strncmp(Option, "--no-", 5) != 0;
    for (uint8_t i = 0; i < RuleException_Max; i++)
        if (!strcmp(Option + (Value ? 2 : 5), RuleException_Option((rule_exception)i) + 2))
            return (rule_exception)i;
    return RuleException_Max;
}

//---------------------------------------------------------------------------
int global::SetRulesFile(const char* FileName)
{
    auto Rules = make_shared<custom_rules>();
    string Error;
    if (!Rules_Load(FileName, *Rules, Error)) {
        cerr << "Error: --rules-file, " << Error << '.' << endl;
        return 1;
    }
    CustomRules = Rules;
    return SetRuleSet(RuleSet_Custom, true);
}

//---------------------------------------------------------------------------
int global::SetMetadataShow(bool Value)
{
    Metadata_Show = Value;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetMetadataReport(bool Value)
{
    MetadataReport = Value;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetMetadataReportFileName(const char* FileName)
{
    MetadataReport_FileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetRulesReport(bool Value)
{
    RulesReport = Value;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetRulesReportFileName(const char* FileName)
{
    RulesReport_FileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetSequenceReport(bool Value, bool Full)
{
    SequenceReport = Value;
    SequenceReport_Full = Value && Full;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetSequenceReportFileName(const char* FileName)
{
    SequenceReport_FileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetChecksumReport(bool Value)
{
    ChecksumReport = Value;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetChecksumReportFileName(const char* FileName)
{
    ChecksumReport_FileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
// Rule set of a --rules-... option (Value is true) or of a --no-rules-... option (Value is false), RuleSet_Max if it is not such an option
static rule_set RuleSet_FromOption(const char* Option, bool& Value)
{
    if (strncmp(Option, "--", 2))
        return RuleSet_Max;
    Value = strncmp(Option, "--no-", 5) != 0;
    for (uint8_t i = 0; i < RuleSet_Max; i++)
        if (!strcmp(Option + (Value ? 2 : 5), RuleSet_Option((rule_set)i) + 2))
            return (rule_set)i;
    return RuleSet_Max;
}

//---------------------------------------------------------------------------
int global::SetEncode(bool Value)
{
    Actions.set(Action_Encode, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetInfo(bool Value)
{
    Actions.set(Action_Info, Value);
    if (Value)
    {
        SetDecode(false);
        SetEncode(false);
    }
    return 0;
}

//---------------------------------------------------------------------------
int global::SetFrameMd5(bool Value)
{
    Actions.set(Action_FrameMd5, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetFrameMd5An(bool Value)
{
    Actions.set(Action_FrameMd5An, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetFrameMd5FileName(const char* FileName)
{
    FrameMd5FileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetHash(bool Value)
{
    Actions.set(Action_Hash, Value);
    return 0;
}

//---------------------------------------------------------------------------
int global::SetFileOpenMethod(const char* Value)
{
    if (strcmp(Value, "mmap") == 0)
    {
        FileOpenMethod = filemap::method::mmap;
        return 0;
    }
    if (strcmp(Value, "fstream") == 0)
    {
        FileOpenMethod = filemap::method::fstream;
        return 0;
    }
    if (strcmp(Value, "fopen") == 0)
    {
        FileOpenMethod = filemap::method::fopen;
        return 0;
    }
    if (strcmp(Value, "open") == 0)
    {
        FileOpenMethod = filemap::method::open;
        return 0;
    }
    #if defined(_WIN32) || defined(_WINDOWS)
    if (strcmp(Value, "createfile") == 0)
    {
        FileOpenMethod = filemap::method::createfile;
        return 0;
    }
    #endif
    cerr << "Error: unknown io value '" << Value << "'." << endl;
    return 1;
}

//---------------------------------------------------------------------------
int global::SetDecoder(const char* Value)
{
    // auto (resolved when a decoder is needed), or decoders in parallel: internal, ffmpeg, vulkan or a combination of them with + (e.g. internal+vulkan), in any order,
    // vulkan on the default Vulkan device or vulkanN on the Vulkan device N, up to 2 vulkan decoders on a device (e.g. vulkan+vulkan) and up to 8 vulkan decoders
    static const char* const Names[] = { "internal", "ffmpeg" };
    static const action Decoders_Actions[] = { Action_InternalDecoder, Action_FFmpegDecoder };
    bool Decoders[2] = {};
    vector<size_t> Vulkan_Devices;
    auto IsAuto = strcmp(Value, "auto") == 0;
    if (IsAuto)
        Decoders[0] = true;
    else
        for (auto Name = Value;;)
        {
            auto Name_End = strchr(Name, '+');
            auto Name_Size = Name_End ? (size_t)(Name_End - Name) : strlen(Name);
            size_t i = 0;
            while (i < 2 && (Decoders[i] || strlen(Names[i]) != Name_Size || strncmp(Name, Names[i], Name_Size)))
                i++;
            if (i < 2)
                Decoders[i] = true;
            else
            {
                // vulkan or vulkanN
                auto IsVulkan = Name_Size >= 6 && !strncmp(Name, "vulkan", 6) && Name_Size <= 6 + 3; // Up to 3 digits
                size_t Device = 0;
                for (size_t j = 6; IsVulkan && j < Name_Size; j++)
                {
                    if (Name[j] < '0' || Name[j] > '9')
                        IsVulkan = false;
                    Device = Device * 10 + (Name[j] - '0');
                }
                size_t Device_Count = 0;
                for (auto Device2 : Vulkan_Devices)
                    if (Device2 == Device)
                        Device_Count++;
                if (!IsVulkan || Device_Count >= 2 || Vulkan_Devices.size() >= 8)
                {
                    cerr << "Error: unknown decoder value '" << Value << "'." << endl;
                    return 1;
                }
                Vulkan_Devices.push_back(Device);
            }
            if (!Name_End)
                break;
            Name = Name_End + 1;
        }
    for (size_t i = 0; i < 2; i++)
        Actions.set(Decoders_Actions[i], Decoders[i]);
    Actions.set(Action_VulkanDecoder, !Vulkan_Devices.empty());
    VulkanDecoders = Vulkan_Devices;
    Actions.set(Action_AutoDecoder, IsAuto);
    Decoder_IsProvided = true;
    Decoder_Value = Value; // Availability of FFmpeg libraries is checked after the command line, if decoding is requested
    return 0;
}

//---------------------------------------------------------------------------
// Number of a range of files: digits only (leading zeros are optional), not more than Max
static bool RangeNumber_Read(const char* Value, uint64_t& Number, uint64_t Max)
{
    if (!*Value)
        return false;
    uint64_t Result = 0;
    for (; *Value; Value++)
    {
        if (*Value < '0' || *Value > '9')
            return false;
        uint64_t Digit = *Value - '0';
        if (Result > (Max - Digit) / 10)
            return false;
        Result = Result * 10 + Digit;
    }
    Number = Result;
    return true;
}

//---------------------------------------------------------------------------
// Time of a range of files, as the durations of FFmpeg: [HH:]MM:SS[.m...] or S+[.m...], with an optional unit s, ms or us; in microseconds,
// not negative
static bool RangeTime_Read(const char* Value, uint64_t& Time)
{
    // Hours, minutes and seconds separated by colons (minutes and seconds: 1 or 2 digits, less than 60), or seconds
    static const uint64_t Seconds_Max = 1000000000; // Values in nanoseconds fit in 64 bits
    uint64_t Parts[3];
    size_t Parts_Digits[3];
    size_t Parts_Count = 0;
    for (;;)
    {
        if (*Value < '0' || *Value > '9' || Parts_Count == 3)
            return false;
        uint64_t Part = 0;
        size_t Digits = 0;
        for (; *Value >= '0' && *Value <= '9'; Value++, Digits++)
        {
            Part = Part * 10 + (*Value - '0');
            if (Part > Seconds_Max)
                return false;
        }
        Parts[Parts_Count] = Part;
        Parts_Digits[Parts_Count++] = Digits;
        if (*Value != ':')
            break;
        Value++;
    }
    uint64_t Seconds = 0;
    for (size_t i = 0; i < Parts_Count; i++)
    {
        if (Parts_Count > 1 && (i || Parts_Count == 2) && (Parts_Digits[i] > 2 || Parts[i] >= 60))
            return false;
        Seconds = Seconds * 60 + Parts[i];
    }
    if (Seconds > Seconds_Max)
        return false;

    // Fraction of a second (digits after the 6th one are ignored), unit
    uint64_t Microseconds = 0;
    if (*Value == '.')
        for (uint64_t Scale = 100000; *(++Value) >= '0' && *Value <= '9'; Scale /= 10)
            Microseconds += Scale * (*Value - '0');
    uint64_t Unit = 1000000;
    if (Value[0] == 'm' && Value[1] == 's')
    {
        Unit = 1000;
        Microseconds /= 1000;
        Value += 2;
    }
    else if (Value[0] == 'u' && Value[1] == 's')
    {
        Unit = 1;
        Microseconds = 0;
        Value += 2;
    }
    else if (Value[0] == 's')
        Value++;
    if (*Value)
        return false;
    Time = Seconds * Unit + Microseconds;
    return true;
}

//---------------------------------------------------------------------------
int global::SetRange(const char* Option, const char* Value)
{
    if (Range_Option.empty())
        Range_Option = Option;
    if (!Range.Options.empty())
        Range.Options += ' ';
    Range.Options += Option;
    Range.Options += ' ';
    Range.Options += Value;

    // One option for the start and one option for the end
    const auto IsStart = !strcmp(Option, "--start") || !strcmp(Option, "-start_number") || !strcmp(Option, "-ss");
    auto& Side_Option = IsStart ? Range.Start_Option : Range.End_Option;
    if (!Side_Option.empty())
    {
        if (Range_Error.empty())
            Range_Error = "option " + string(Option) + " can not be used with " + Side_Option + ", both set the " + (IsStart ? "start" : "end") + " of the range of files";
        return 0;
    }
    Side_Option = Option;
    auto& Unit = IsStart ? Range.Start_Unit : Range.End_Unit;
    auto& Number = IsStart ? Range.Start : Range.End;

    const char* Expected;
    if (!strcmp(Option, "--start") || !strcmp(Option, "-start_number") || !strcmp(Option, "--end"))
    {
        Unit = file_range::Unit_Number;
        if (RangeNumber_Read(Value, Number, 999999999))
            return 0;
        Expected = "a file number (up to 999999999)";
    }
    else if (!strcmp(Option, "-ss") || !strcmp(Option, "-to"))
    {
        Unit = file_range::Unit_Time;
        if (RangeTime_Read(Value, Number))
            return 0;
        Expected = "a time in seconds (e.g. 2.5) or [hh:]mm:ss[.fff]";
    }
    else if (!strcmp(Option, "-t"))
    {
        Unit = file_range::Unit_Duration;
        if (RangeTime_Read(Value, Number) && Number)
            return 0;
        Expected = "a duration in seconds (e.g. 2.5) or [hh:]mm:ss[.fff], more than 0";
    }
    else // --count, -frames:v, -vframes, -frames
    {
        Unit = file_range::Unit_Count;
        if (RangeNumber_Read(Value, Number, (uint64_t)-1) && Number)
            return 0;
        Expected = "a count of files, more than 0";
    }
    if (Range_Error.empty())
        Range_Error = "invalid " + string(Option) + " value '" + Value + "', it must be " + Expected;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetLogFileName(const char* FileName)
{
    LogFileName = FileName;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetAll(bool Value)
{
    if (int ReturnValue = SetInfo(Value))
        return ReturnValue;
    if (int ReturnValue = SetConch(Value))
        return ReturnValue;
    if (int ReturnValue = (Value?SetCheck(true):SetQuickCheck())) // Never implicitly set no check
        return ReturnValue;
    if (int ReturnValue = (Value && SetCheckPadding(Value))) // Never implicitly set no check padding
        return ReturnValue;
    if (int ReturnValue = SetAcceptGaps(Value))
        return ReturnValue;
    if (int ReturnValue = SetCoherency(Value))
        return ReturnValue;
    if (int ReturnValue = SetDecode(Value))
        return ReturnValue;
    if (int ReturnValue = SetEncode(Value))
        return ReturnValue;
    if (int ReturnValue = SetHash(Value))
        return ReturnValue;
    if (int ReturnValue = SetComputeOutputHash(true))
        return ReturnValue;
    return 0;
}

//---------------------------------------------------------------------------
int Error_NotTested(const char* Option1, const char* Option2 = NULL)
{
    cerr << "Error: option " << Option1;
    if (Option2)
        cerr << ' ' << Option2;
    cerr << " not yet tested.\nPlease contact info@mediaarea.net if you want support of such option." << endl;
    return 1;
}

//---------------------------------------------------------------------------
// Frame rate: a number or a fraction, positive and finite
static bool FrameRate_IsValid(const char* Value)
{
    char* End;
    errno = 0;
    auto FrameRate = strtod(Value, &End);
    if (End != Value && *End == '/')
    {
        auto Denominator = End + 1;
        FrameRate /= strtod(Denominator, &End);
        if (End == Denominator)
            return false;
    }
    return End != Value && !*End && !errno && FrameRate > 0 && FrameRate <= DBL_MAX;
}

//---------------------------------------------------------------------------
// Count (e.g. of threads): digits only, not more than the maximum of int
static bool Count_IsValid(const char* Value)
{
    char* End;
    errno = 0;
    auto Count = strtoul(Value, &End, 10);
    return *Value >= '0' && *Value <= '9' && !*End && !errno && Count <= INT_MAX;
}

//---------------------------------------------------------------------------
// FFmpeg package next to the executable or ffmpeg-ma package, else ffmpeg in PATH
static string FFmpeg_BinName()
{
    auto Binary = FFmpeg_Binary();
    return Binary.empty() ? string("ffmpeg") : QuotedName(Cmd_PathWithoutSemicolon(Binary));
}

//---------------------------------------------------------------------------
// Option in the full help of the FFmpeg binary (e.g. "-c[:<stream_spec>] <codec>" or "  -slicecrc  <int>"): 1 if present, 0 if not present, -1 if the binary can not be run
static int FFmpeg_HasOption(const string& BinName, const char* Option)
{
    // Name without the stream specifier (e.g. -b:v) and without the "no" prefix of boolean options (e.g. -nostats)
    string Name(Option + 1, strcspn(Option + 1, ":"));
    string Name_WithoutNo = Name.size() > 2 && !Name.compare(0, 2, "no") ? Name.substr(2) : string();

    #if defined(_WIN32) || defined(_WINDOWS)
    auto Command = Cmd_PercentEscaped(BinName) + " -hide_banner -h full 2>NUL";
    if (Command.front() == '\"')
        Command = '\"' + Command + '\"'; // cmd /c removes the first and last quotes of the command if it starts with a quote
    #else
    auto Command = BinName + " -hide_banner -h full 2>/dev/null";
    #endif
    FILE* F = popen(Command.c_str(), "r");
    if (!F)
        return -1;
    char Result[1024];
    auto Found = false;
    auto LineBegin = true;
    while (fgets(Result, sizeof(Result), F)) // Whole output, so the binary is not stopped by a closed pipe
    {
        if (LineBegin && !Found)
        {
            auto Line = Result + strspn(Result, " ");
            if (*Line == '-')
            {
                Line++;
                string Help_Name(Line, strcspn(Line, " [<\r\n"));
                Found = Help_Name == Name || (!Name_WithoutNo.empty() && Help_Name == Name_WithoutNo);
            }
        }
        LineBegin = strchr(Result, '\n') != nullptr;
    }
    if (pclose(F))
        return -1;
    return Found;
}

//---------------------------------------------------------------------------
static int Error_Unknown(const char* Option, const string& BinName)
{
    if (Option[1] != '-')
    {
        // May be an FFmpeg option
        switch (FFmpeg_HasOption(BinName.empty() ? FFmpeg_BinName() : BinName, Option))
        {
        case 1:
            cerr << "Error: FFmpeg option " << Option << " not yet tested.\nPlease contact info@mediaarea.net if you want support of such option." << endl;
            return 1;
        case -1:
            cerr << "Error: option " << Option << " is unknown, or is an FFmpeg option not yet tested.\nSee --help for the list of options, or please contact info@mediaarea.net if you want support of such option." << endl;
            return 1;
        default:;
        }
    }
    cerr << "Error: unknown option " << Option << ".\nSee --help for the list of options." << endl;
    return 1;
}

//---------------------------------------------------------------------------
int global::Range_Refuse(const char* Reason)
{
    cerr << "Error: option " << Range_Option << ' ' << Reason << '.' << endl;
    return 1;
}

//---------------------------------------------------------------------------
// Input which may be decoded with a range of files: a Matroska file, or a file which can not be read (its parsing reports the error)
static bool Range_MayBeDecoded(const string& Name)
{
    filemap FileMap; // Closed at the end, the file is not held
    if (FileMap.Open_HeaderMode(Name, 4))
        return true;
    return FileMap.Readable_End() >= 4 && !memcmp(FileMap.Data(), "\x1A\x45\xDF\xA3", 4);
}

//---------------------------------------------------------------------------
int Error_Missing(const char* Option1)
{
    cerr << "Error: missing argument for option '" << Option1 << "'." << endl;
    return 1;
}

//---------------------------------------------------------------------------
int global::SetOption(const char* argv[], int& i, int argc)
{
    if (strcmp(argv[i], "-c:a") == 0)
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (strcmp(argv[i], "copy") == 0)
        {
            OutputOptions["c:a"] = argv[i];
            License.Encoder(encoder::PCM);
            return 0;
        }
        if (strcmp(argv[i], "flac") == 0)
        {
            OutputOptions["c:a"] = argv[i];
            License.Encoder(encoder::FLAC);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-c:v"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "ffv1"))
        {
            OutputOptions["c:v"] = argv[i];
            Actions.set(Action_VulkanEncoder, false);
            License.Encoder(encoder::FFV1);
            return 0;
        }
        if (!strncmp(argv[i], "ffv1_vulkan", 11) && (!argv[i][11] || (argv[i][11] == ':' && argv[i][12] >= '0' && argv[i][12] <= '9' && !argv[i][13])))
        {
            OutputOptions["c:v"] = "ffv1_vulkan";
            if (argv[i][11])
                OutputOptions["init_hw_device"] = "\"vulkan=vk" + string(argv[i] + 11) + '\"';
            else
                OutputOptions["init_hw_device"] = "\"vulkan=vk:0\"";
            OutputOptions["vf"] = "hwupload";
            Actions.set(Action_VulkanEncoder, true);
            License.Encoder(encoder::FFV1);
            #if !defined(__APPLE__) // Support of GPU on macOS is sponsored
            License.Feature(feature::HwAccel);
            #endif
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-coder"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "0")
         || !strcmp(argv[i], "1")
         || !strcmp(argv[i], "2"))
        {
            OutputOptions["coder"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-context"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "0")
         || !strcmp(argv[i], "1"))
        {
            OutputOptions["context"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-f"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "matroska"))
        {
            OutputOptions["f"] = argv[i];
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-g"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (atoi(argv[i]))
        {
            OutputOptions["g"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        cerr << "Invalid \"" << argv[i - 1] << " " << argv[i] << "\" value, it must be a number\n";
        return 1;
    }
    if (!strcmp(argv[i], "-level"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "0")
         || !strcmp(argv[i], "1")
         || !strcmp(argv[i], "3"))
        {
            OutputOptions["level"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-map"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "0"))
        {
            // Do nothing
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-slicecrc"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        if (!strcmp(argv[i], "0")
         || !strcmp(argv[i], "1"))
        {
            OutputOptions["slicecrc"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }
    if (!strcmp(argv[i], "-slices"))
    {
        if (++i >= argc)
            return Error_NotTested(argv[i - 1]);
        int SliceCount = atoi(argv[i]);
        if (SliceCount) //TODO: not all slice counts are accepted by FFmpeg, we should filter
        {
            OutputOptions["slices"] = argv[i];
            License.Feature(feature::EncodingOptions);
            return 0;
        }
        return Error_NotTested(argv[i - 1], argv[i]);
    }

    return Error_Unknown(argv[i], BinName);
}

//---------------------------------------------------------------------------
// Options which can not be used with --edit, they do not apply to an edit: encoding, decoding, check of the encoding, hash, compressed content, output
// (the options handled by global::SetOption, given to FFmpeg, and an output file name after -i can not be used either)
static const char* const Options_NotWithEdit[] =
{
    "--all",
    "--bin-name", "-b",
    "--check",
    "--check-padding",
    "--checksum-report",
    "--checksum-report-name",
    "--compute-output-hash",
    "--decode",
    "--decoder",
    "--display-command", "-d",
    "--encode",
    "--framemd5",
    "--framemd5-an",
    "--framemd5-name",
    "--hash",
    "--info",
    "--io",
    "--metadata",
    "--metadata-report",
    "--metadata-report-name",
    "--output-name", "-o",
    "--output-version",
    "--rawcooked-file-name", "-r",
    "--restore-owner",
    "--rules-report",
    "--rules-report-name",
    "--sequence-report",
    "--sequence-report-full",
    "--sequence-report-name",
    "--show-stats",
    "-threads",
};

//---------------------------------------------------------------------------
int global::ManageCommandLine(const char* argv[], int argc)
{
    if (argc < 2)
        return Usage(argv[0]);

    AttachmentMaxSize = (size_t)-1;
    Excluded = {};
    Edits_Enabled = false;
    Edits_Help = false;
    RuleSets = 0;
    IoThreads = 0;
    IgnoreLicenseKey = !License.IsSupported_License();
    SubLicenseId = 0;
    SubLicenseDur = 1;
    FileOpenMethod = filemap::method::mmap;
    ShowLicenseKey = false;
    StoreLicenseKey = false;
    DisplayCommand = false;
    AcceptFiles = false;
    FileOption_IsProvided = false;
    OutputFileName_IsProvided = false;
    Decoder_IsProvided = false;
    Quiet = false;
    ShowStats = false;
    Actions.set(Action_Encode);
    Actions.set(Action_Decode);
    Actions.set(Action_Coherency);
    Actions.set(Action_VersionValueIsAuto);
    Hashes = new hashes(&Errors);
    ProgressIndicator_Thread = NULL;

    const char* Edit_Refused = nullptr; // First option of the command line which can not be used with --edit, wherever --edit is
    bool RuleSet_Value = false;
    bool Excluded_Default_IsUsed = true;
    bool SequenceReport_FullIsRequested = false; // --sequence-report-full, before or after --sequence-report
    for (int i = 1; i < argc; i++)
    {
        if (!Edit_Refused)
            for (const auto Name : Options_NotWithEdit)
                if (!strcmp(argv[i], Name))
                    Edit_Refused = argv[i];

        if ((argv[i][0] == '.' && argv[i][1] == '\0')
         || (argv[i][0] == '.' && (argv[i][1] == '/' || argv[i][1] == '\\') && argv[i][2] == '\0'))
        {
            //translate to "../xxx" in order to get the top level directory name
            char buff[FILENAME_MAX];
            if (getcwd(buff, FILENAME_MAX))
            {
                string Arg = buff;
                size_t Path_Pos = Arg.find_last_of("/\\");
                Arg = ".." + Arg.substr(Path_Pos);
                Inputs.push_back(Arg);
            }
            else
            {
                cerr << "Error: " << argv[i] << " can not be transformed to a directory name." << endl;
                return 1;
            }
        }
        else if (strcmp(argv[i], "--all") == 0)
        {
            int Value = SetAll(true);
            if (Value)
                return Value;
        }
        else if ((strcmp(argv[i], "--attachment-max-size") == 0 || strcmp(argv[i], "-s") == 0))
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            AttachmentMaxSize = atoi(argv[++i]);
            License.Feature(feature::GeneralOptions);
        }
        else if ((strcmp(argv[i], "--bin-name") == 0 || strcmp(argv[i], "-b") == 0))
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetBinName(argv[++i]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--check") == 0)
        {
            if (i + 1 < argc)
            {
                // Deprecated version handling
                int Value = SetCheck(argv[i + 1], i);
                if (Value)
                    return Value;
            }
            else
            {
                int Value = SetCheck(true);
                if (Value)
                    return Value;
            }
        }
        else if (strcmp(argv[i], "--check-padding") == 0)
        {
            int Value = SetCheckPadding(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--accept-gaps") == 0)
        {
            int Value = SetAcceptGaps(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--coherency") == 0)
        {
            int Value = SetCoherency(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--conch") == 0)
        {
            int Value = SetConch(true);
            if (Value)
                return Value;
        }
        else if ((strcmp(argv[i], "--display-command") == 0 || strcmp(argv[i], "-d") == 0))
        {
            int Value = SetDisplayCommand();
            if (Value)
                return Value;
            License.Feature(feature::GeneralOptions);
        }
        else if (strcmp(argv[i], "--decode") == 0)
        {
            int Value = SetDecode(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--decoder") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetDecoder(argv[++i]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--edit") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetEdit(argv[++i]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--edit-file") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetEditFile(argv[++i]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--encode") == 0)
        {
            int Value = SetEncode(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--exclude") == 0)
        {
            if (i + 1 == argc || Excluded.Add(argv[i + 1]))
                return Error_Missing(argv[i]);
            i++;
        }
        else if (strcmp(argv[i], "--framemd5") == 0)
        {
            int Value = SetFrameMd5(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--framemd5-an") == 0)
        {
            int Value = SetFrameMd5An(true);
            if (Value)
                return Value;
            Value = SetFrameMd5(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--framemd5-name") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetFrameMd5FileName(argv[++i]);
            if (Value)
                return Value;
            Value = SetFrameMd5(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--hash") == 0)
        {
            int Value = SetHash(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--file") == 0)
        {
            FileOption_IsProvided = true; // Only the provided files, not the rest of their sequence
            int Value = SetAcceptFiles();
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--log-name") == 0)
        {
            LogFile_IgnorePos.insert(i);
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetLogFileName(argv[++i]);
            LogFile_IgnorePos.insert(i);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0)
        {
            int Value = Help(argv[0]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--help-edit") == 0)
        {
            int Value = Help_Edit();
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--help-rules") == 0)
        {
            int Value = Help_Rules();
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--info") == 0)
        {
            int Value = SetInfo(true);
            if (Value)
                return Value;
        }
        else if ((strcmp(argv[i], "--license") == 0 || strcmp(argv[i], "--licence") == 0))
        {
            LogFile_IgnorePos.insert(i); // The key is not written in the log file
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetLicenseKey(argv[++i], false);
            LogFile_IgnorePos.insert(i);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--metadata") == 0 || strcmp(argv[i], "--no-metadata") == 0)
        {
            int Value = SetMetadataShow(argv[i][2] != 'n');
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--metadata-report") == 0 || strcmp(argv[i], "--no-metadata-report") == 0)
        {
            int Value = SetMetadataReport(argv[i][2] != 'n');
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--metadata-report-name") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetMetadataReportFileName(argv[++i]);
            if (Value)
                return Value;
            Value = SetMetadataReport(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--rules-report") == 0 || strcmp(argv[i], "--no-rules-report") == 0)
        {
            int Value = SetRulesReport(argv[i][2] != 'n');
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--rules-report-name") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetRulesReportFileName(argv[++i]);
            if (Value)
                return Value;
            Value = SetRulesReport(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--sequence-report") == 0 || strcmp(argv[i], "--sequence-report-full") == 0 || strcmp(argv[i], "--no-sequence-report") == 0)
        {
            if (argv[i][2] == 'n')
                SequenceReport_FullIsRequested = false;
            else if (strcmp(argv[i], "--sequence-report-full") == 0)
                SequenceReport_FullIsRequested = true;
            int Value = SetSequenceReport(argv[i][2] != 'n', SequenceReport_FullIsRequested);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--sequence-report-name") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetSequenceReportFileName(argv[++i]);
            if (Value)
                return Value;
            if (!SequenceReport)
                Value = SetSequenceReport(true, SequenceReport_FullIsRequested);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--checksum-report") == 0 || strcmp(argv[i], "--no-checksum-report") == 0)
        {
            int Value = SetChecksumReport(argv[i][2] != 'n');
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--checksum-report-name") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetChecksumReportFileName(argv[++i]);
            if (Value)
                return Value;
            Value = SetChecksumReport(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-exclude") == 0)
        {
            Excluded_Default_IsUsed = false;
        }
        else if (strcmp(argv[i], "--no-accept-gaps") == 0)
        {
            int Value = SetAcceptGaps(false);
            if (Value)
                return Value;
            Actions.set(Action_RejectGaps);
        }
        else if (strcmp(argv[i], "--no-check") == 0)
        {
            int Value = SetCheck(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-check-padding") == 0)
        {
            int Value = SetCheckPadding(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-coherency") == 0)
        {
        int Value = SetCoherency(false);
        if (Value)
            return Value;
        }
        else if (strcmp(argv[i], "--no-conch") == 0)
        {
            int Value = SetConch(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-decode") == 0)
        {
            int Value = SetDecode(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-encode") == 0)
        {
            int Value = SetEncode(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-framemd5") == 0)
        {
            int Value = SetFrameMd5(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-compute-output-hash") == 0)
        {
            int Value = SetComputeOutputHash(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-hash") == 0)
        {
            int Value = SetHash(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--no-info") == 0)
        {
            int Value = SetInfo(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--none") == 0)
        {
            int Value = SetAll(false);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--compute-output-hash") == 0)
        {
            int Value = SetComputeOutputHash(true);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--quick-check") == 0)
        {
            int Value = SetQuickCheck();
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--quick-check-padding") == 0)
        {
            int Value = SetQuickCheckPadding();
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--version") == 0)
        {
            int Value = Version();
            if (Value)
                return Value;
        }
        else if ((strcmp(argv[i], "--output-name") == 0 || strcmp(argv[i], "-o") == 0))
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetOutputFileName(argv[++i]);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--output-version") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            if (int Value = SetVersion(argv[++i]))
                return Value;
        }
        else if (strcmp(argv[i], "--rules-file") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetRulesFile(argv[++i]);
            if (Value)
                return Value;
        }
        else if (RuleException_FromOption(argv[i], RuleSet_Value) != RuleException_Max)
        {
            int Value = SetRuleException(RuleException_FromOption(argv[i], RuleSet_Value), RuleSet_Value);
            if (Value)
                return Value;
        }
        else if (RuleSet_FromOption(argv[i], RuleSet_Value) != RuleSet_Max)
        {
            int Value = SetRuleSet(RuleSet_FromOption(argv[i], RuleSet_Value), RuleSet_Value);
            if (Value)
                return Value;
        }
        else if (strcmp(argv[i], "--quiet") == 0)
        {
            OutputOptions["loglevel"] = "warning";
            Quiet = true;
        }
        else if (strcmp(argv[i], "--restore-owner") == 0)
        {
            RestoreOwner = true;
        }
        else if ((strcmp(argv[i], "--rawcooked-file-name") == 0 || strcmp(argv[i], "-r") == 0))
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            rawcooked_reversibility_FileName = argv[++i];
        }
        else if (strcmp(argv[i], "--show-license") == 0 || strcmp(argv[i], "--show-licence") == 0)
        {
            ShowLicenseKey = true;
        }
        else if (strcmp(argv[i], "--show-stats") == 0)
        {
            ShowStats = true;
        }
        else if (strcmp(argv[i], "--sublicense") == 0 || strcmp(argv[i], "--sublicence") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            License.Feature(feature::SubLicense);
            if (auto Value = SetSubLicenseId(atoi(argv[++i])))
                return Value;
        }
        else if (strcmp(argv[i], "--sublicense-dur") == 0 || strcmp(argv[i], "--sublicence-dur") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            License.Feature(feature::SubLicense);
            if (auto Value = SetSubLicenseDur(atoi(argv[++i])))
                return Value;
        }
        else if ((strcmp(argv[i], "--store-license") == 0 || strcmp(argv[i], "--store-licence") == 0))
        {
            LogFile_IgnorePos.insert(i); // The key is not written in the log file
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetLicenseKey(argv[++i], true);
            LogFile_IgnorePos.insert(i);
            if (Value)
                return Value;
        }
        else if (!strcmp(argv[i], "-i"))
        {
            if (OptionsForOtherFiles)
            {
                cerr << "-i after first output file name not tested\n";
                return 1;
            }
            if (++i >= argc)
                return Error_NotTested(argv[i - 1]);
            Inputs.push_back(argv[i]);
            NextFileNameIsOutput = true;
            if (auto Value = SetAcceptFiles())
                return Value;
        }
        else if (strcmp(argv[i], "--io") == 0)
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetFileOpenMethod(argv[++i]);
            if (Value)
                return Value;
        }
        else if (!strcmp(argv[i], "--io-threads"))
        {
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            IoThreads = Count_IsValid(argv[++i]) ? atoi(argv[i]) : 0;
            if (!IoThreads)
            {
                cerr << "Invalid \"" << argv[i - 1] << " " << argv[i] << "\" value, it must be a non zero positive number.\n";
                return 1;
            }
        }
        else if (!strcmp(argv[i], "-framerate"))
        {
            if (OptionsForOtherFiles)
            {
                cerr << "-framerate after first output file name not tested\n";
                return 1;
            }
            if (++i >= argc)
                return Error_NotTested(argv[i - 1]);
            if (!FrameRate_IsValid(argv[i]))
            {
                cerr << "Invalid \"" << argv[i - 1] << " " << argv[i] << "\" value, it must be a positive number\n";
                return 1;
            }
            VideoInputOptions["framerate"] = argv[i];
            License.Feature(feature::InputOptions);
        }
        else if (!strcmp(argv[i], "-loglevel") || !strcmp(argv[i], "-v"))
        {
            if (++i >= argc)
                return Error_NotTested(argv[i - 1]);
            if (strcmp(argv[i], "error")
             && strcmp(argv[i], "warning"))
                return Error_NotTested(argv[i - 1], argv[i]);
            OutputOptions["loglevel"] = argv[i];
            Quiet = true;
        }
        else if (strcmp(argv[i], "-n") == 0)
        {
            OutputOptions["n"] = string();
            OutputOptions.erase("y");
            Mode = AlwaysNo; // Also RAWcooked itself
            LogFile_IgnorePos.insert(i);
        }
        else if (!strcmp(argv[i], "-threads"))
        {
            if (++i >= argc)
                return Error_NotTested(argv[i - 1]);
            if (!Count_IsValid(argv[i]))
            {
                cerr << "Invalid \"" << argv[i - 1] << " " << argv[i] << "\" value, it must be 0 or a positive number\n";
                return 1;
            }
            OutputOptions["threads"] = argv[i];
            License.Feature(feature::GeneralOptions);
        }
        else if (strcmp(argv[i], "-y") == 0)
        {
            OutputOptions["y"] = string();
            OutputOptions.erase("n");
            Mode = AlwaysYes; // Also RAWcooked itself
            LogFile_IgnorePos.insert(i);
        }
        else if (!strcmp(argv[i], "--start") || !strcmp(argv[i], "--end") || !strcmp(argv[i], "--count")
              || !strcmp(argv[i], "-start_number") || !strcmp(argv[i], "-frames:v") || !strcmp(argv[i], "-vframes") || !strcmp(argv[i], "-frames")
              || !strcmp(argv[i], "-ss") || !strcmp(argv[i], "-to") || !strcmp(argv[i], "-t"))
        {
            // Range of files, also with the names of the FFmpeg options having the same meaning, never given to FFmpeg (also after the output
            // file name)
            if (i + 1 == argc)
                return Error_Missing(argv[i]);
            int Value = SetRange(argv[i], argv[i + 1]);
            i++;
            if (Value)
                return Value;
        }
        else if (OptionsForOtherFiles)
        {
            MoreOutputOptions.push_back(argv[i]);
        }
        else if (argv[i][0] == '-' && argv[i][1] != '\0')
        {
            if (!Edit_Refused)
                Edit_Refused = argv[i]; // Option given to FFmpeg
            int Value = SetOption(argv, i, argc);
            if (Value)
                return Value;
        }
        else if (NextFileNameIsOutput)
        {
            int Value = SetOutputFileName(argv[i]);
            if (Value)
                return Value;
            OptionsForOtherFiles = true;
            Value = SetAcceptFiles();
            if (Value)
                return Value;
        }
        else
        {
            Inputs.push_back(argv[i]);
            LogFile_IgnorePos.insert(i);
        }
    }

    // Edits of the files: an edit of a later file replaces the one of a previous file, an edit of the command line is kept
    if (!Edits_FromFiles.empty()) {
        map<string, string> Edits_Files;
        for (const auto& Edit : Edits_FromFiles) {
            const auto Previous = Edits_Find(Edits_Files, Edit.first);
            if (Previous != Edits_Files.end())
                Edits_Files.erase(Previous);
            Edits_Files[Edit.first] = Edit.second;
        }
        for (const auto& Edit : Edits_Files)
            if (Edits_Find(Edits, Edit.first) == Edits.end())
                Edits[Edit.first] = Edit.second;
        Edits_FromFiles.clear();
    }
    if (Edits_Enabled && Edits.empty()) {
        cerr << "Error: --edit-file, no edit in the file (only empty lines or comments), nothing to edit.\nSee --help-edit for the list of keys." << endl;
        return 1;
    }

    if (Edits_Enabled && Edit_Refused) {
        cerr << "Error: option " << Edit_Refused << " can not be used with --edit." << endl;
        return 1;
    }
    if (Edits_Enabled && Range.IsSet()) {
        // Range of files of the image sequence to edit: frame numbers or count of files, the frame rate of the files is not known
        const auto Time_Option = Range.Time_Option();
        if (!Time_Option.empty()) {
            cerr << "Error: option " << Time_Option << " can not be used with --edit, the frame rate of the files is not known, use " << (Time_Option == "-ss" ? "--start" : Time_Option == "-t" ? "--count" : "--end or --count") << " instead." << endl;
            return 1;
        }
        if (!Edits_Only()) {
            cerr << "Error: option " << Range_Option << " can be used with --edit only if the files are only edited." << endl;
            return 1;
        }
    }
    if (Edits_Enabled && OutputFileName_IsProvided) {
        cerr << "Error: output file name '" << OutputFileName << "' can not be used with --edit." << endl;
        return 1;
    }

    if (Excluded_Default_IsUsed)
        Excluded.Add_Default();

    BinName_IsProvided = !BinName.empty();
    if (BinName.empty())
        BinName = FFmpeg_BinName();

    // Range of files: only for the encoding of an image sequence, for the decoding or the check of a package, or for an edit, with one input;
    // refused before the listing of a directory
    if (Range.IsSet() && !Inputs.empty()) {
        if (Inputs.size() > 1)
            return Range_Refuse("can be used with only one input");
        if (!Edits_Enabled) {
            const auto IsDirectory = IsDir(Inputs[0].c_str());
            if (IsDirectory || !Range_MayBeDecoded(Inputs[0])) {
                if (!Actions[Action_Encode])
                    return Range_Refuse("can be used only for the encoding, the decoding, the check or the edit of files");
                if (!IsDirectory)
                    return Range_Refuse("can not be used with a file to encode, the input must be the directory of the image sequence");
                Range_IsForEncoding = true;
                License.Feature(feature::GeneralOptions);
            }
            else if ((!Actions[Action_Decode] && !Actions[Action_Check]) || Actions[Action_Info] || Actions[Action_Conch])
                return Range_Refuse("is only for the decoding or the check of a RAWcooked file");
        }

        // Range of files which applies: its invalid value, or its second option for the same side
        if (!Range_Error.empty()) {
            cerr << "Error: " << Range_Error << '.' << endl;
            return 1;
        }
    }

    // Vulkan is wanted if the video encoder is ffv1_vulkan, so the decoder for checking is auto if no decoder is provided (Vulkan also if it is a CPU implementation)
    if (Actions[Action_VulkanEncoder] && !Decoder_IsProvided)
        Actions.set(Action_AutoDecoder);

    if (!IoThreads) {
        IoThreads = thread::hardware_concurrency();
        if (!IoThreads)
            IoThreads = 4;

        // The threads also wait for the storage (files read without the file cache: no read-ahead), more requests in parallel
        // Edit only: the threads mainly wait for the storage
        if (Edits_Enabled && !Actions[Action_Encode] && !Actions[Action_Hash] && !Actions[Action_Conch] && !Actions[Action_CheckPadding])
            IoThreads *= 4;
        else
            IoThreads *= 2;
    }

    // GPU decoding (vulkan decoder, or auto decoder which uses it with a Vulkan GPU) needs the same license feature as GPU encoding
    auto HwAccelDecoder = Actions[Action_VulkanDecoder] || Actions[Action_AutoDecoder];
    #if !defined(__APPLE__) // Support of GPU on macOS is sponsored
    if (HwAccelDecoder)
        License.Feature(feature::HwAccel);
    #endif

    // License
    if (Actions[Action_Encode] || HwAccelDecoder) {
        if (License.LoadLicense(LicenseKey, StoreLicenseKey))
            return true;
        License.ShowStatus(ShowLicenseKey); // Before the checks, as an outdated license is replaced by the default one
        if (!License.IsSupported())
        {
            cerr << "One or more requested features are not supported with the current license key.\n";
            cerr << "****** Please contact info@mediaarea.net for a quote or a temporary key." << endl;
            if (!IgnoreLicenseKey)
                return 1;
            cerr << "       Ignoring the license for the moment.\n" << endl;
        }
        if (License.ShowLicense(ShowLicenseKey, SubLicenseId, SubLicenseDur))
            return 1;
        #if defined(__APPLE__)
        // Sponsor message if the license (the default one if outdated) does not include GPU
        if ((Actions[Action_VulkanEncoder] || HwAccelDecoder) && !License.IsSupported(feature::HwAccel))
            cerr << "Support of GPU on macOS is sponsored by Centre national de l'audiovisuel (CNA) Luxembourg.\n" << endl;
        #endif
    }
    if (Inputs.empty() && (ShowLicenseKey || SubLicenseId))
        return 0;

    if (!LogFileName.empty())
        Log = new string;
    return 0;
}

//---------------------------------------------------------------------------
int global::SetDefaults()
{
    // Container format
    if (OutputOptions.find("f") == OutputOptions.end())
        OutputOptions["f"] = "matroska"; // Container format is Matroska

    // Video format
    if (OutputOptions.find("c:v") == OutputOptions.end())
        OutputOptions["c:v"] = "ffv1"; // Video format is FFV1

    // Audio format
    if (OutputOptions.find("c:a") == OutputOptions.end())
        OutputOptions["c:a"] = "flac"; // Audio format is FLAC
                                 
    // FFV1 specific
    if (OutputOptions["c:v"] == "ffv1")
    {
        if (OutputOptions.find("coder") == OutputOptions.end())
            OutputOptions["coder"] = "1"; // Range Coder
        if (OutputOptions.find("context") == OutputOptions.end())
            OutputOptions["context"] = "1"; // Large context
        if (OutputOptions.find("g") == OutputOptions.end())
            OutputOptions["g"] = "1"; // Intra
        if (OutputOptions.find("level") == OutputOptions.end())
        {
            auto slices = OutputOptions.find("slices");
            if (slices != OutputOptions.end() && slices->second == "1")
                OutputOptions["level"] = "1"; // FFV1 v1 when no slice
            else
                OutputOptions["level"] = "3"; // FFV1 v3
        }
        if (OutputOptions.find("slicecrc") == OutputOptions.end())
        {
            auto Level = OutputOptions.find("level");
            if (Level == OutputOptions.end() || (Level->second != "0" && Level->second != "1"))
                OutputOptions["slicecrc"] = "1"; // Slice CRC on
        }

        // Check incompatible options
        if (OutputOptions["level"] == "0" || OutputOptions["level"] == "1")
        {
            map<string, string>::iterator slices = OutputOptions.find("slices");
            if (slices == OutputOptions.end() || slices->second != "1")
            {
                cerr << "\" -level " << OutputOptions["level"] << "\" does not permit slices, is it intended ? if so, add \" -slices 1\" to the command." << endl;
                return 1;
            }
        }
    }

    return 0;
}

//---------------------------------------------------------------------------
void global::ProgressIndicator_Start(size_t Total)
{
    lock_guard<mutex> Control(ProgressIndicator_Control_Mutex);
    if (ProgressIndicator_IsStarted)
        return;
    ProgressIndicator_IsStarted = true;
    ProgressIndicator_Current = 0;
    ProgressIndicator_Total = Total;
    Progress.Current = 0;
    Progress.Total = Total;
    if (!Quiet) // Nothing shown, the progress is still provided
        ProgressIndicator_Thread = new thread(global_ProgressIndicator_Show, this);
}

//---------------------------------------------------------------------------
void global::Edits_BackupLeft(const string& FileName)
{
    lock_guard<mutex> Lock(Edits_BackupsLeft_Mutex);
    Edits_BackupsLeft.push_back(FileName);
}

//---------------------------------------------------------------------------
bool global::InUse_Retry(const string& FileName, const function<bool()>& IsFree)
{
    // "Retry" for all the other files: a file is tried again without question during this time, then the user is asked again
    static const auto Retry_Duration = chrono::seconds(5);
    static const auto Retry_Pause = chrono::milliseconds(250);
    thread_local string Retry_FileName;
    thread_local chrono::steady_clock::time_point Retry_End;

    unique_lock<mutex> Lock(InUse_Mutex); // One question at a time
    for (;;)
    {
        if (Cancel || Stop_Requested)
            return false; // Also after the answer "abort" to the question of another thread
        if (!IsFree)
            break;

        // The file may be free now, e.g. after the wait for the question of another thread; tried without the lock (the opening may wait for a thread which waits for its question)
        const auto Count = InUse_Count;
        Lock.unlock();
        if (IsFree())
            return true;
        Lock.lock();
        if (Count == InUse_Count)
            break; // Else there was another question meanwhile, the file is tried again
    }
    auto Answer = inuse_answer::Ignore;
    switch (Mode)
    {
    case AlwaysYes:
        break;
    case AlwaysNo:
        Answer = inuse_answer::Abort;
        break;
    default:
        if (InUse_All == 2 || !InUse_Callback)
            break;
        if (InUse_All == 1)
        {
            if (Retry_FileName != FileName)
            {
                Retry_FileName = FileName;
                Retry_End = chrono::steady_clock::now() + Retry_Duration;
            }
            if (chrono::steady_clock::now() < Retry_End)
            {
                Lock.unlock();
                this_thread::sleep_for(Retry_Pause);
                return true;
            }
        }
        const auto WasShown = ProgressIndicator_Suspend(); // Under the lock: not shown again by the end of the question of another thread
        auto All = InUse_All == 1;
        InUse_Count++;
        Answer = InUse_Callback(FileName, &All);
        InUse_All = !All || Answer == inuse_answer::Abort ? 0 : Answer == inuse_answer::Retry ? 1 : 2;
        if (Cancel)
            return false; // Canceled during the question
        if (WasShown && Answer != inuse_answer::Abort)
            ProgressIndicator_Resume(); // The run goes on
    }
    switch (Answer)
    {
    case inuse_answer::Retry:
        Retry_FileName = FileName;
        Retry_End = chrono::steady_clock::now() + Retry_Duration;
        return true;
    case inuse_answer::Abort:
        InUse_Aborted = FileName;
        Stop_Requested = true;
        return false;
    default:
        InUse_Ignored.push_back(FileName);
        return false;
    }
}

//---------------------------------------------------------------------------
bool global::Restore_Ask(const string& FileName, const string& Backup)
{
    if (!Restore_Callback)
        return false; // Nobody can be asked (e.g. not a command line), the file is left as it is
    unique_lock<mutex> Lock(InUse_Mutex); // One question at a time
    if (Cancel || Stop_Requested)
        return false;
    switch (Mode)
    {
    case AlwaysYes:
        return true;
    case AlwaysNo:
        return false;
    default:;
    }
    const auto WasShown = ProgressIndicator_Suspend(); // Under the lock: not shown again by the end of the question of another thread
    InUse_Count++; // Another question meanwhile, see InUse_Retry()
    const auto IsYes = Restore_Callback(FileName, Backup);
    if (Cancel)
        return false; // Canceled during the question
    if (WasShown)
        ProgressIndicator_Resume();
    return IsYes;
}

//---------------------------------------------------------------------------
void global::Restore_Done(const string& FileName, const string& Backup)
{
    lock_guard<mutex> Lock(Restored_Mutex);
    Restored.push_back(FileName);
    Restored_Backups.insert(Backup);
}

//---------------------------------------------------------------------------
bool global::Restore_IsDeleted(const string& Backup)
{
    lock_guard<mutex> Lock(Restored_Mutex);
    return Restored_Backups.find(Backup) != Restored_Backups.end();
}

//---------------------------------------------------------------------------
void global::ProgressIndicator_Stop()
{
    lock_guard<mutex> Control(ProgressIndicator_Control_Mutex);
    ProgressIndicator_IsStarted = false;
    ProgressIndicator_Suspended = 0;
    ProgressIndicator_Thread_End();
}

//---------------------------------------------------------------------------
bool global::ProgressIndicator_Suspend()
{
    lock_guard<mutex> Control(ProgressIndicator_Control_Mutex);
    if (!ProgressIndicator_IsStarted)
        return false;
    ProgressIndicator_Suspended++;
    ProgressIndicator_Thread_End();
    return true;
}

//---------------------------------------------------------------------------
void global::ProgressIndicator_Resume()
{
    lock_guard<mutex> Control(ProgressIndicator_Control_Mutex);
    if (ProgressIndicator_Suspended)
        ProgressIndicator_Suspended--;
    if (!ProgressIndicator_Suspended && ProgressIndicator_IsStarted && !ProgressIndicator_Thread && !Quiet)
        ProgressIndicator_Thread = new thread(global_ProgressIndicator_Show, this);
}

//---------------------------------------------------------------------------
// End of the thread, asked with a flag: the counts are not changed, files are still counted by other threads
void global::ProgressIndicator_Thread_End()
{
    if (!ProgressIndicator_Thread)
        return;
    {
        lock_guard<mutex> Lock(ProgressIndicator_Mutex); // The thread is waiting or will see the end before a wait
        ProgressIndicator_IsStopping = true;
    }
    ProgressIndicator_IsEnd.notify_one();
    ProgressIndicator_Thread->join();
    delete ProgressIndicator_Thread;
    ProgressIndicator_Thread = NULL;
    ProgressIndicator_IsStopping = false;
}

//---------------------------------------------------------------------------
// Progress indicator show
void global::ProgressIndicator_Show()
{
    // Configure progress indicator precision
    size_t ProgressIndicator_Value = (size_t)-1;
    size_t ProgressIndicator_Frequency = 100;
    streamsize Precision = 0;
    ostringstream Line; // Format flags of cerr are shared with other threads, e.g. another progress indicator
    Line.setf(ios::fixed, ios::floatfield);

    // Configure benches
    using namespace chrono;
    steady_clock::time_point Clock_Init = steady_clock::now();
    steady_clock::time_point Clock_Previous = Clock_Init;
    uint64_t FileCount_Previous = 0;

    // Show progress indicator at a specific frequency
    const chrono::seconds Frequency = chrono::seconds(1);
    size_t StallDetection = 0;
    unique_lock<mutex> Lock(ProgressIndicator_Mutex);
    for (;;)
    {
        // The end is asked with ProgressIndicator_IsStopping only; nothing is shown during a pause (a question is shown), the progress is shown again after it
        const bool IsPaused = ProgressIndicator_IsPaused;
        const auto Wait = [&]() {
            return ProgressIndicator_IsEnd.wait_for(Lock, Frequency, [&]() { return ProgressIndicator_IsStopping || ProgressIndicator_IsPaused != IsPaused; }) && ProgressIndicator_IsStopping;
        };
        if (IsPaused)
        {
            ProgressIndicator_Value = (size_t)-1;
            if (Wait())
                break;
            continue;
        }

        const auto ProgressIndicator_Count = min((size_t)ProgressIndicator_Current, ProgressIndicator_Total); // A file may be counted several times: never more than the total
        size_t ProgressIndicator_New = (size_t)(((float)ProgressIndicator_Count) * ProgressIndicator_Frequency / ProgressIndicator_Total);
        if (ProgressIndicator_New == ProgressIndicator_Value)
        {
            StallDetection++;
            if (StallDetection >= 4)
            {
                while (ProgressIndicator_New == ProgressIndicator_Value && ProgressIndicator_Frequency < 10000)
                {
                    ProgressIndicator_Frequency *= 10;
                    ProgressIndicator_Value *= 10;
                    Precision++;
                    ProgressIndicator_New = (size_t)(((float)ProgressIndicator_Count) * ProgressIndicator_Frequency / ProgressIndicator_Total);
                }
            }
        }
        else
            StallDetection = 0;
        if (ProgressIndicator_New != ProgressIndicator_Value)
        {
            float FileRate = 0;
            if (ProgressIndicator_Value != (size_t)-1)
            {
                steady_clock::time_point Clock_Current = steady_clock::now();
                steady_clock::duration Duration = Clock_Current - Clock_Previous;
                FileRate = (float)(ProgressIndicator_Current - FileCount_Previous) * 1000 / duration_cast<milliseconds>(Duration).count();
                Clock_Previous = Clock_Current;
                FileCount_Previous = ProgressIndicator_Current;
            }
            Line << '\r';
            Line << "Analyzing files (" << setprecision(Precision) << ((float)ProgressIndicator_New) * 100 / ProgressIndicator_Frequency << "%)";
            if (FileRate)
            {
                Line << ", ";
                Line << setprecision(0) << FileRate;
                Line << " files/s";
            }
            Line << "    "; // Clean up in case there is less content outputted than the previous time
            cerr << Line.str();
            Line.str(string());

            ProgressIndicator_Value = ProgressIndicator_New;
        }
        if (Wait())
            break;
    }

    // Show summary
    cerr << '\r';
    cerr << "                                                            \r"; // Clean up in case there is less content outputted than the previous time
}
