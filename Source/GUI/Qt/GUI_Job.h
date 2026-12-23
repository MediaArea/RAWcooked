/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_JobH
#define GUI_JobH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Package.h"
#include <QThread>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>
#include <utility>
#include <vector>
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Job: one run of the library (same options and inputs as a command line
// of rawcooked) in its own thread. It is the only part of the user interface
// using the library.
// The library has process-wide state: only one job runs at a time.
//***************************************************************************

class GUI_Job : public QThread
{
    Q_OBJECT

public:
    explicit GUI_Job(QObject* Parent = nullptr);
    ~GUI_Job();

    //-----------------------------------------------------------------------
    // Configuration, before Start()
    QStringList                 Arguments;              // Options and inputs as on the command line of rawcooked, without the name of the program
    bool                        AnalyzeOnly = false;    // Inputs are analyzed as for an encoding but nothing is written or run
    bool                        Metadata = false;       // Tracks get the summary of the metadata of their files
    bool                        FirstLast = false;      // With AnalyzeOnly: only the first and the last files of a sequence are read (gui_track::IsMetadataPartial)
    bool                        Rules = false;          // Fields of the tracks get the files violating the rules of all the rule sets, whatever the rule sets of the arguments
    QString                     Edits_FileName;         // If not empty, edits (--edit) are only for the track having this first file (gui_track::FileName)
    quint64                     Edits_FileCount = 0;    // With Edits_FileName: count of files of this track as analyzed (sequences), nothing is written if it changed; 0 if unknown
    bool                        Overwrite = false;      // The encoder overwrites its output files without asking (the user already accepted it)

    // Questions of the library, called in the thread of the creator of the job while the job waits for the answer (true if yes)
    // Without a function the answer is no
    // Ask_Overwrite: "File <FileName> already exists<ExtraText>. Overwrite?", also for the log file of --log-name (FileName as given to the option)
    std::function<bool(const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)> Ask_Overwrite;
    // Ask_Question: also "File <FileName> is half written, ... Restore it from its backup <Backup>?" (rewrite in place by an edit interrupted), the file is then restored and handled
    std::function<bool(const QString& Question)> Ask_Question;
    // A file to edit is used by another program. Called in the thread of the creator of the job, which does not wait there (e.g. it shows a question which is not modal):
    // Answer is called later, once, from any thread, with the choice of the user (ApplyToAll: for all the other files of the job), the job waits for it; not called again before
    // ApplyToAll: as it was answered to the previous question. After Cancel() the answer is not needed (Abort). Without a function such files are not edited
    enum in_use
    {
        InUse_Retry,            // The file is tried again
        InUse_Ignore,           // This file is not edited
        InUse_Abort,            // The job stops, the files which are not yet edited are left as they are
    };
    typedef std::function<void(in_use Answer, bool ApplyToAll)> in_use_answer;
    std::function<void(const QString& FileName, bool ApplyToAll, const in_use_answer& Answer)> Ask_InUse;

    //-----------------------------------------------------------------------
    // Results, when finished
    int                         ExitCode = 1;           // 0 if no issue
    bool                        IsLicenseIgnored = false; // The library ignores the license (a build which does so, for each of its runs): tracks with IsNotLicensed are processed anyway
    bool                        IsEditAccepted = false; // Edits (--edit): a track took them, its files may have the new values, also when the run failed; else no file was written
    quint64                     Edits_Files_Total = 0;  // Edits (--edit): count of files of the tracks which took them; 0 if not known (no track took them, or the run gave no results)
    quint64                     Edits_Files_Done = 0;   // Edits (--edit): count of these files having the new values at the end of the run (edited, or they already had them), also when the run failed or was canceled
    std::vector<gui_track>      Tracks;                 // Uncompressed content found in the inputs (Name is not yet relative to the package)
    QStringList                 Attachments;            // Other files found in the inputs, as the library names them
    quint64                     Attachments_FileSize = 0; // Their size, in bytes
    bool                        IsCompressed = false;   // Inputs are compressed content (Matroska): Compressed is not empty and there is no track, also when the run failed
    std::vector<gui_compressed> Compressed;             // Matroska files of the inputs (also with tracks), output of an encoding with the full check; also when a check found issues,
                                                        // not when the parsing was stopped (cancellation, decoders missing). Name is not yet relative
    QString                     Out;                    // Standard output of the library (information, command with --display-command)
    QString                     Err;                    // Standard error of the library (messages, errors) and output of the encoder

    // Results also known inside Ask_Overwrite and Ask_Question, as they are so far
    bool                        IsEncoderStarted = false; // The program of the encoding was started (not its version request): its output file may exist and be incomplete
    bool                        IsEncoded = false;      // The encoder ended with the exit status 0: its output file is complete (the check after it may still fail or be canceled)
    bool                        IsCheckFull = false;    // The full check of reversibility follows the encoder (known when the encoder starts), also when the library decides it from the content
    bool                        IsEncoderMissing = false; // The program of the encoder could not be run (not found, not executable)
    // Messages: lines, a message is its first line and the lines indented under it (e.g. file names), in the order they were written;
    // a message written on both streams, or before a question and again at the end, is there once
    QStringList                 Messages_Error;         // Errors; the last lines of the output if the run failed without any
    bool                        Messages_Error_IsOutput = false; // Messages_Error is the end of the output (never after Cancel() or the answer no to a question).
                                                        // Also some errors of the library without "Error:" (e.g. an invalid value of an edit, EXR refused without --check)
    QStringList                 Messages_Warning;
    QStringList                 Messages_Info;          // Results of checks, hashes, statistics... (none with --quiet)

    //-----------------------------------------------------------------------
    // While running, from the thread of the creator of the job
    enum phase
    {
        Phase_Files,            // The inputs are read (files analyzed or edited, start of any run)
        Phase_Encoder,          // The encoder runs
        Phase_Check,            // After the encoder (check of its output), or compressed content is read (check, decoding)
    };
    bool                        Start();                // Instead of start(). False if the thread can not be created: the job never finishes, its results are the ones of a failure
    phase                       Phase() const;          // Without encoder, Phase_Check is known from the progress line of the library: not with --quiet
    void                        Cancel();               // Stops the processing as soon as possible, the job then finishes with an error; a waiting question is answered no, wait() returns
    bool                        IsCanceled() const;
    void                        Progress(quint64& Current, quint64& Total, QString& Text) const; // Total is 0 if unknown; Text: progress line of the library or of the encoder, may be empty
    QString                     Log_Take();             // Text written by the library and the encoder since the previous call (whole lines), for the log
    void                        Encoder_State(bool& IsStarted, bool& IsDone, bool& IsCheckFull_) const; // As IsEncoderStarted, IsEncoded and IsCheckFull, as they are now

    // Command line equivalent to the job, for the log (license keys are hidden)
    QString                     CommandLine() const;
    static QString              Arguments_Text(const QStringList& Arguments); // Arguments as on a command line, license keys hidden

    //-----------------------------------------------------------------------
    // Results of a job run in another process (GUI_Worker): saved there, loaded here in a job which is not run. Without Out and Err, which are in its log
    QByteArray                  Results_Save() const;
    bool                        Results_Load(const QByteArray& Bytes); // False if the bytes are not results
    void                        Results_Failure(const QString& Message, bool Canceled, const QString& Messages = QString()); // A failure without results (e.g. the process ended unexpectedly); Messages: what the library said anyway (text), its errors and warnings are added

    // External programs stay in the process group of this program (Unix), which is stopped and continued as a whole
    static void                 Programs_SameGroup();

    //-----------------------------------------------------------------------
    // Library, outside of a job (never while a job is running)
    static void                 Console_Init();         // Takes the standard output and error streams of the library, once, before anything else
    static QString              Library_Name();
    static QString              Library_Version();
    static QString              Help_Options();         // Help of the command line options, as rawcooked --help
    static QString              Help_Edits();           // List of the fields which can be edited, as rawcooked --help-edit
    static QString              Help_Rules();           // Rules of the rule sets, as rawcooked --help-rules

    // Rule sets about the metadata, in the order of the library; several of them are a bit per rule set (1 << position)
    static int                  RuleSets_Count();
    static QString              RuleSet_Name(int RuleSet); // e.g. FADGI-SR
    // What is expected by the first rule of these rule sets which this value of a field (name as for an edit) violates, empty if none; RuleSet then gets the rule set of this rule
    // Flavor: the one of the track of the field, for its format. Rules about a file (its name, its size) are not checked. May be called while a job is running
    // RuleSets has also the exceptions to the rules, in the order of the library, a bit per exception (1 << (RuleExceptions_Shift + position))
    static const int            RuleExceptions_Shift = 8;
    static QString              Rules_Check(const QString& Flavor, const QString& Field, const QString& Value, int RuleSets, int* RuleSet = nullptr);
    static QString              RuleSet_Option(int RuleSet); // e.g. --rules-fadgi-sr

    // File left next to a file by an edit which did not end as expected, known by the suffix of its name; the library never edits such a file
    enum leftover
    {
        Leftover_No,
        Leftover_Temp,          // Temporary file: copy under construction, the file itself was not changed
        Leftover_Original,      // Content of a file before its rewrite in place
        Leftover_Backup,        // File as it was before it was replaced, or the file itself if the replace was interrupted
    };
    static leftover             Leftover(const QString& FileName);

    // Files whose write is never cut (edit), in this process
    static quint32              Files_Writing(QString& FileName); // Count of the writes in progress, FileName: the file of one of them
    // No such write begins from now; the process is ended, at the end of the ones in progress
    // Messages, if set: called just before the end, from any thread, with what the library says about the files written by the job (e.g. a file which is not restored), if it says something
    static void                 Files_Writing_Stop(const std::function<void(const QString& Text)>& Messages = {});

    // Files of edits (--edit-file), the templates of the user interface: key and value of each edit, in the order of the file
    typedef std::vector<std::pair<QString, QString>> edits;
    static bool                 Edits_Load(const QString& FileName, edits& Edits, QString& Error); // False if the file can not be read as such a file, Error then says why
    static bool                 Edits_Save(const QString& FileName, const edits& Edits, QString& Error); // An existing file is replaced; false if the file can not be written, Error then says why
    // Variables in the value of an edit, replaced for each file when the edit is done (%FileName%, %FramePosition%, %FrameCount%)
    static bool                 Edit_HasVariable(const QString& Value);
    static QString              Edit_Variables(const QString& Value, const QString& FileName, quint64 FramePosition, quint64 FrameCount); // The value for a file
    static QString              ChecksumReport_DefaultName(); // Name of the report of the CRC-32C of the image data, as embARC (--checksum-report)

protected:
    void                        run() override;

private:
    struct private_data;
    private_data*               Data;
};

#endif
