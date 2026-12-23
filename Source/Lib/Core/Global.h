/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GlobalH
#define GlobalH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Core/Config.h"
#include "Lib/Common/Common.h"
#include "Lib/Uncompressed/HashSum/HashSum.h"
#include "Lib/License/License.h"
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include <string>
#include <thread>
#include <bitset>
#include <utility>
using namespace std;
//---------------------------------------------------------------------------

//--------------------------------------------------------------------------
class global
{
public:
    // Constructor/Destructor
                                ~global();

    // Options
    // Strings (arguments of the command line, options below, results) are file names and texts in the encoding of the system (local 8-bit encoding on Windows)
    // Numbers are read and written with the numeric locale of the C library, which must stay "C" in the process (e.g. a user interface library may change it)
    map<string, string>         VideoInputOptions;
    map<string, string>         OutputOptions; // Options of the encoder. A front end without standard input for the encoder adds "y" (with an empty value) before the run: the encoder overwrites its output without question, while the library still asks its own questions (-y on the command line also answers yes to them)
    vector<string>              MoreOutputOptions;
    map<string, string>         Edits;
    bool                        Edits_Enabled = false;
    bool                        Edits_Help = false;
    size_t                      IoThreads = 0;
    size_t                      AttachmentMaxSize = (size_t)-1;
    name_patterns               Excluded; // Files and directories which are not taken from an input directory (--exclude, and the default names without --no-exclude)
    string                      rawcooked_reversibility_FileName;
    string                      OutputFileName;
    string                      FrameMd5FileName;
    string                      LogFileName;
    string                      BinName;
    string                      LicenseKey;
    uint64_t                    SubLicenseId = 0;
    uint64_t                    SubLicenseDur = 1;
    filemap::method             FileOpenMethod = filemap::method::mmap;
    bool                        IgnoreLicenseKey = false;
    bool                        ShowLicenseKey = false;
    bool                        StoreLicenseKey = false;
    bool                        DisplayCommand = false;
    bool                        AcceptFiles = false;
    bool                        FileOption_IsProvided = false;
    bool                        HasAtLeastOneDir = false;
    bool                        HasAtLeastOneFile = false;
    bool                        OutputFileName_IsProvided = false;
    bool                        Decoder_IsProvided = false;
    bool                        Quiet = false;
    bool                        RestoreOwner = false; // Decoding: user and group of the files restored (POSIX), as "unzip -X"
    bool                        ShowStats = false;
    bitset<Action_Max>          Actions;
    rule_sets                   RuleSets = 0; // Rule sets about the metadata checked during the analysis of the files (--rules-...), with the rule sets they activate; their violations are shown after the analysis
    shared_ptr<const custom_rules> CustomRules; // Rules of the custom rule set (--rules-file)
    rule_exceptions             RuleExceptions = 0; // Exceptions to the rules of the rule sets (--rules-...-allow-...), an exception has no effect without its rule set
    bool                        Metadata_Show = false; // The summary of the metadata of each track is shown after the analysis of the files (--metadata)
    // Reports written during the analysis of the files, a report without name has a default name from the first input
    bool                        MetadataReport = false; // Metadata of each file (--metadata-report)
    bool                        RulesReport = false; // Rules violated by each file, for the rule sets of RuleSets, all rule sets if none (--rules-report)
    bool                        SequenceReport = false; // Issues in the numbering of the files of each track (--sequence-report)
    bool                        SequenceReport_Full = false; // All issues, else the first one per column and track (--sequence-report-full)
    bool                        ChecksumReport = false; // CRC-32C of the image data of each file, as embARC (--checksum-report)
    string                      MetadataReport_FileName; // JSON if the name ends with .json, else CSV
    string                      RulesReport_FileName;
    string                      SequenceReport_FileName;
    string                      ChecksumReport_FileName; // Default name with the local time, as embARC
    vector<size_t>              VulkanDecoders; // Index of the Vulkan device of each vulkan decoder
    file_range                  Range; // Files of the image sequence which are encoded, decoded or edited (--start, --end, --count and the FFmpeg options having the same meaning), the other tracks are not decoded
    bool                        Range_IsForEncoding = false; // Range is for the encoding of the input, not for the check of the output after it
    string                      Range_Option; // First option of the range on the command line (own name or FFmpeg name), for the messages
    string                      Range_Error; // First invalid value or second option for the same side of the range, shown only where a range of files applies

    // Options not from the command line
    bool                        AnalyzeOnly = false; // Inputs are analyzed as for an encoding but nothing of the encoding is written or run (no reversibility data, no encoder, no check), and the choices needed for a real encoding are not requested. Other actions of the command line (decoding of a compressed input, edits, log file) are not changed: an analysis is requested with --info --encode
    bool                        AnalyzeOnly_FirstLast = false; // With AnalyzeOnly: only the first and the last files of a sequence are read, the other ones are only listed (quick on network storage)
    bool                        Metadata_Enabled = false; // The summary of the metadata of each track is computed (Output.Streams[].Metadata)
    bool                        RuleSets_CollectAll = false; // The violations of all rule sets are computed (Output.Streams[].Rules), not only the ones of RuleSets (only these ones are shown after the analysis): a user interface can show the violations of other rule sets without another analysis
    string                      Edits_FileName; // If not empty, edits are only for the track whose first file has this name (as in Output.Streams[].FileName), the run fails if no track takes them
    size_t                      Edits_FileCount = 0; // If not 0 and with Edits_FileName, count of files of the track taking the edits as the caller knows it, the run fails before anything is written if the track has another count

    // Intermediate info
    size_t                      Path_Pos_Global = 0;
    vector<string>              Inputs;
    set<int>                    LogFile_IgnorePos;
    license                     License;
    user_mode                   Mode = Ask;
    hashes*                     Hashes = nullptr;
    errors                      Errors;
    bool                        Edits_Accepted = false; // A track accepted the edits
    uint64_t                    Edits_Files_Total = 0; // Count of files of the tracks which accepted the edits
    atomic<uint64_t>            Edits_Files_Done{ 0 }; // Count of these files having the wanted values (edited, or they already had the values), e.g. after a stop or a cancellation
    uint64_t                    Edits_Run = 0; // File_Run_New() of this run, see File_Rewrite()
    vector<string>              Edits_Leftovers; // Tracks which are not edited because they are files left by an edit (temporary or backup file), first file of each one
    string                      Edits_Range; // Range of files edited (first and last frame numbers), empty if all the files are edited
    uint64_t                    Edits_Range_Count = 0; // Count of files in the range
    uint64_t                    Edits_Range_NotEdited = 0; // Count of files of the image sequence out of the range
    vector<string>              Edits_BackupsLeft; // Backup files which could not be deleted after the write of their file by an edit (the files are complete)
    mutex                       Edits_BackupsLeft_Mutex;
    void                        Edits_BackupLeft(const string& FileName); // From any thread
    bitset<Parser_Max>          Edits_NotEditable; // Formats of the tracks which are not images and can not be edited, such tracks are left as they are
    ask_callback                Ask_Callback = nullptr;
    question_callback           Question_Callback = nullptr;
    inuse_callback              InUse_Callback = nullptr;
    restore_callback            Restore_Callback = nullptr;
    run_callback                Run_Callback = nullptr;
    string*                     Log = nullptr;

    // Stop requested by the user (e.g. Ctrl+C), from any thread: the processing stops at the next file and the intermediate files are deleted
    atomic<bool>                Stop_Requested{ false };
    atomic<bool>                Stop_IsHandled{ false }; // A stop request is handled now (intermediate files may exist), else the caller may terminate the process

    // File to edit used by another program, from any thread: true if the file must be tried again
    // The user is asked (InUse_Callback), one question at a time; without question the file is not edited (-y, no callback) or the run stops (-n)
    // An answer for all the other files is for this run; "retry" is then without question for a while for each file, then asked again
    // IsFree, if set: the opening tried again, called before the question (e.g. after the question of another thread): true if the file is open now, nothing is asked
    bool                        InUse_Retry(const string& FileName, const function<bool()>& IsFree = {});
    vector<string>              InUse_Ignored; // Files which are not edited for this reason
    string                      InUse_Aborted; // File for which the run is stopped (Stop_Requested)
    mutex                       InUse_Mutex;
    uint8_t                     InUse_All = 0; // Answer for all the other files: 0 none, 1 retry, 2 ignore
    size_t                      InUse_Count = 0; // Count of questions

    bool                        Edits_Only() { return Edits_Enabled && !Actions[Action_Encode] && !Actions[Action_Hash] && !Actions[Action_Conch] && !Actions[Action_CheckPadding] && !Actions[Action_Info]; } // A run which only edits files

    // File half written by an edit whose rewrite in place was interrupted, from any thread: true if it must be restored from its backup
    // Asked only if Restore_Callback is set (one question at a time, with the questions about the files used by another program); without question: restored with -y, not with -n
    bool                        Restore_Ask(const string& FileName, const string& Backup);
    void                        Restore_Done(const string& FileName, const string& Backup); // Restored, Backup is deleted
    bool                        Restore_IsDeleted(const string& Backup); // Backup deleted by a restore of this run (e.g. a file of the list of input files which is no more there)
    vector<string>              Restored; // Files restored from their backup
    vector<string>              Restore_Failed; // Files whose restore was accepted and failed (still half written)
    set<string>                 Restored_Backups;
    mutex                       Restored_Mutex;

    // Conformance check intermediary info
    vector<double>              Durations;
    vector<string>              Durations_FileName;

    // Options
    int ManageCommandLine(const char* argv[], int argc);
    int SetDefaults();

    // FFmpeg
    const string& FFmpeg_Version(); // Version of the FFmpeg binary, empty if it can not be run
    bool FFmpeg_LimitedSlices(); // True if the FFmpeg binary is older than FFmpeg 8.0 (its FFV1 encoder does not accept 2x more slices per line than per column or 32 slices per column), false if unknown
    bool FFmpeg_EncoderTagIsKept(); // True if the FFmpeg binary is older than FFmpeg 8.0 (an encoder tag copied from the input is kept instead of the name of the FFmpeg encoder), false if unknown
    bool CheckFFmpeg(bool IsCompressed); // False if the FFmpeg binary (encoding) or the FFmpeg libraries (FFmpeg decoders) are needed and not available, FFmpeg_Error is then set
    bool FrameMd5Only() const { return Actions[Action_FrameMd5] && !Actions[Action_Encode] && !Actions[Action_Info] && !AnalyzeOnly; } // FFmpeg is run for the framemd5 file only: no encoding, no Matroska file; nothing is written with --info
    string FFmpeg_Error;

    // Stats
    static string CPU_Name(); // Name of the CPU with its count of threads

    // Progress indicator
    void                        ProgressIndicator_Start(size_t Total);
    void                        ProgressIndicator_Increment() { ProgressIndicator_Current++; Progress.Current++; }
    void                        ProgressIndicator_Stop();
    bool                        ProgressIndicator_Suspend(); // Not shown during a question, the counts are kept; true if it was shown, see ProgressIndicator_Resume()
    void                        ProgressIndicator_Resume(); // Shown again after ProgressIndicator_Suspend(), if it was not stopped meanwhile and if no other question is being asked
    condition_variable          ProgressIndicator_IsEnd;
    atomic<bool>                ProgressIndicator_IsPaused{ false }; // Written by the question callback, without ProgressIndicator_Mutex

    // Progress and cancellation, for user interfaces
    progress                    Progress; // Analysis of the inputs: files, counted as the progress indicator does (a file is counted by each parser trying it, except the files of a sequence after the first one, so Current may be much more than Total, and both restart if a message was shown before a sequence); parsing of a compressed file: bytes of the file
    atomic<bool>                Cancel{ false }; // Set (maybe from another thread) for stopping the processing as soon as possible, the run then fails; tested before each file and before each block of a compressed file, what is between two tests is not interrupted (e.g. listing of the inputs, hash of a big file, external program)

    // Theading relating functions
    void                        ProgressIndicator_Show();

    int SetCheck(bool Value);
    int SetVersion(const char* Value);
    int SetOption(const char* argv[], int& i, int argc);
    int SetOutputFileName(const char* FileName);
    int SetComputeOutputHash(bool Value);
    int SetBinName(const char* FileName);
    int SetLicenseKey(const char* Key, bool Add);
    int SetSubLicenseId(uint64_t Id);
    int SetSubLicenseDur(uint64_t Dur);
    int SetDisplayCommand();
    int SetAcceptFiles();
    int SetCheck(const char* Value, int& i);
    int SetQuickCheck();
    int SetCheckPadding(bool Value);
    int SetQuickCheckPadding();
    int SetAcceptGaps(bool Value);
    int SetCoherency(bool Value);
    int SetConch(bool Value);
    int SetDecode(bool Value);
    int SetDecoder(const char* Value);
    int SetRange(const char* Option, const char* Value); // --start, --end, --count, or the name of an FFmpeg option having the same meaning (-start_number, -frames:v...) or a time (-ss, -to, -t)
    int Range_Refuse(const char* Reason); // Error for a range of files where it does not apply: the first option of the range and the reason, or the error of an FFmpeg option not yet tested if it has the name of an FFmpeg option (as without range); returns 1
    int SetEdit(const char* Value);
    int SetEditFile(const char* FileName); // Edits of a file (see Edits_Load()), an edit of a later file or of SetEdit() replaces the one of the file having the same key
    int SetRuleSet(rule_set RuleSet, bool Value);
    int SetRuleException(rule_exception Exception, bool Value);
    int SetRulesFile(const char* FileName); // Rules of the user (see Rules_Load()), they are the custom rule set, which is activated; a later file replaces the previous one
    int SetMetadataShow(bool Value);
    int SetMetadataReport(bool Value);
    int SetMetadataReportFileName(const char* FileName);
    int SetRulesReport(bool Value);
    int SetRulesReportFileName(const char* FileName);
    int SetSequenceReport(bool Value, bool Full = false);
    int SetSequenceReportFileName(const char* FileName);
    int SetChecksumReport(bool Value);
    int SetChecksumReportFileName(const char* FileName);
    int SetEncode(bool Value);
    int SetInfo(bool Value);
    int SetFrameMd5(bool Value);
    int SetFrameMd5An(bool Value);
    int SetFrameMd5FileName(const char* FileName);
    int SetHash(bool Value);
    int SetFileOpenMethod(const char* Value);
    int SetLogFileName(const char* FileName);
    int SetAll(bool Value);

private:
    // Progress indicator
    thread*                     ProgressIndicator_Thread = nullptr;
    bool                        ProgressIndicator_IsStarted = false;
    atomic<size_t>              ProgressIndicator_Current{ 0 };
    size_t                      ProgressIndicator_Total = 0;
    mutex                       ProgressIndicator_Mutex; // The end is notified under it, the thread tests the end under it before a wait (else it could start a wait after the notification)
    bool                        ProgressIndicator_IsStopping = false; // The end of the thread is asked (under ProgressIndicator_Mutex); the counts do not say it, files are counted by other threads meanwhile
    mutex                       ProgressIndicator_Control_Mutex; // Start and stop of the thread, they may be asked by several threads
    size_t                      ProgressIndicator_Suspended = 0; // Count of ProgressIndicator_Suspend() without ProgressIndicator_Resume() yet
    void                        ProgressIndicator_Thread_End();

    // FFmpeg binary
    string                      FFmpeg_Version_Value;
    uint32_t                    FFmpeg_Libavcodec_Version = 0; // As AV_VERSION_INT, 0 if unknown
    bool                        FFmpeg_Version_IsComputed = false;
    bool                        BinName_IsProvided = false;

    // Temp
    vector<pair<string, string>> Edits_FromFiles; // Edits of --edit-file, in the order of the command line
    string                      Decoder_Value;
    bool                        NextFileNameIsOutput = false;
    bool                        OptionsForOtherFiles = false;
};

//---------------------------------------------------------------------------
// File of edits (--edit-file, template of values): a "key=value" line per edit (key as for --edit, spaces around the key are ignored, the value is the rest of the line),
// lines beginning with # and empty lines are ignored, UTF-8 with or without BOM, LF or CRLF line ends
// Edits are in the order of the file, keys and values are the bytes of the file (UTF-8)
bool Edits_Load(const string& FileName, vector<pair<string, string>>& Edits, string& Error); // False if the file can not be read or if a line is not in the key=value form, Error is then the message and Edits is empty; a JSON file of changes of embARC is also read (see Embarc_Edits_Parse())
bool Edits_Save(const string& FileName, const vector<pair<string, string>>& Edits, string& Error); // An existing file is replaced; false if the file can not be written or if an edit can not be in such file (line end in it, key empty, with = or beginning with #), Error is then the message
string ChecksumReport_DefaultName(); // Name of the report of the CRC-32C of the image data with the local time, as embARC: ImageDataChecksumReport_<yyyyMMddHHmm>.csv

#endif
