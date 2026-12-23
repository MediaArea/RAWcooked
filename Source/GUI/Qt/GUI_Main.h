/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_MainH
#define GUI_MainH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Job.h"
#include "GUI/Qt/GUI_Package.h"
#include "GUI/Qt/GUI_Options.h"
#include "GUI/Qt/GUI_Space.h"
#include "GUI/Qt/GUI_Summary.h"
#include <QMainWindow>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QToolBar>
#include <QMessageBox>
#include <QPointer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <deque>
#include <memory>
#include <utility>
#include <vector>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
class GUI_Job;
class GUI_Worker;
class GUI_Main_Files;
class GUI_Main_Metadata;
class GUI_Main_Output_Log;
class QStackedWidget;
class QProgressDialog;
class QProgressBar;
class QPushButton;
class QSessionManager;
class QAbstractButton;
class QLabel;
class QLockFile;
class QTimer;
class QDropEvent;
class QDragEnterEvent;
class QCloseEvent;
class QResizeEvent;
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Main
//***************************************************************************

class GUI_Main : public QMainWindow
{
    Q_OBJECT

public:
    // Constructor/Destructor
    GUI_Main();
    ~GUI_Main();

    //-----------------------------------------------------------------------
    // Content, read (and for the modified fields, written) by the views
    std::vector<gui_package>    Packages;
    GUI_Options                 Options;
    bool                        IsBusy() const { return Job != nullptr; } // An operation is running, the content must not be changed
    bool                        IsBusy(size_t Package) const { return IsBusy() || IsEncoding(Package) || IsSaving(Package) || IsAnalyzing(Package); } // Same for a package, also while it is in the queue, saved or analyzed
    bool                        IsEncoding(size_t Package) const; // The package is encoded, decoded, checked or has a report in the background or waits for it, it must not be changed
    bool                        IsSaving(size_t Package) const; // The modified fields of the package are saved in the background or wait for it, it must not be changed
    bool                        IsAnalyzing(size_t Package) const; // The user asked for another analysis of the package, which runs in the background or waits for it: it must not be changed
    bool                        IsDiscarded(size_t Package) const; // Same, not canceled: its modified fields are lost, the user accepted it
    bool                        IsReading(size_t Package) const; // All the files of the package are read in the background for the Metadata view, or wait for it: any other action comes first

    // Encodings, decodings, checks, reports, analyses and saves in the background, for the views
    struct encoding_view
    {
        bool                    IsSave = false; // Save of the modified fields: it is not paused
        bool                    IsAnalysis = false; // Same for an analysis
        bool                    IsQueued = false;
        bool                    CanUp = false;  // A queued operation which can start before or after another queued one
        bool                    CanDown = false;
        bool                    IsPaused = false;
        bool                    IsCanceling = false;
        int                     Percent = -1;   // -1 if unknown
        QString                 Text;           // What is shown with the progress
        QString                 Details;        // Progress line of the library or of the encoder
        QString                 Cancel;         // What its cancellation does (e.g. Cancel the encoding)
    };
    bool                        Encoding_View(size_t Package, encoding_view& View) const; // False if nothing is done nor queued for the package
    void                        Encoding_Pause(quint64 Id);     // Id: gui_package::Id
    void                        Encoding_Resume(quint64 Id);
    void                        Encoding_Cancel(quint64 Id);    // Asks before canceling a running operation or save, a queued one is removed from the queue; an analysis is canceled without question
    void                        Encoding_Move(quint64 Id, bool IsUp); // Place in the queue of a queued operation
    void                        Encoding_Show(quint64 Id);      // The user points at the progress: a question which waits for an answer about it comes to the front

    // Actions
    void                        Open(const QStringList& Paths); // Each directory is a package, the files together are one package
    void                        Menu_Update(); // After a change of content, of selection or of modified fields
    void                        Menu_Package_Fill(QMenu* Menu); // Context menu of the Files view: the actions about the selected packages, the same as in the menus
    void                        Queue_Restore(); // At the start: operations of the queue which were not finished when the program was closed, if the user wants them, and results of the queue after which it was closed

    // Helpers for the views
    static bool                 IsEncodable(const gui_package& Package);

public Q_SLOTS:
    // Menu - Actions
    void                        OnMenu_File_Open_Files();
    void                        OnMenu_File_Open_Directory();
    void                        OnMenu_File_Close_Files();
    void                        OnMenu_File_Close_All();
    void                        OnMenu_File_Save_All();
    void                        OnMenu_Actions_Encode();
    void                        OnMenu_Actions_Decode();
    void                        OnMenu_Actions_Decode_To();
    void                        OnMenu_Actions_Check();
    void                        OnMenu_Actions_Analyze();
    void                        OnMenu_Actions_Command();
    void                        OnMenu_Actions_Queue_Pause(); // Or resume, if everything is paused
    void                        OnMenu_Actions_Queue_Cancel();
    void                        OnMenu_Actions_Queue_After(int Action); // after
    void                        OnMenu_Actions_Summary();
    void                        OnMenu_Actions_History();
    void                        OnMenu_Reports(int Report);
    void                        OnMenu_View_Files();
    void                        OnMenu_View_Metadata();
    void                        OnMenu_View_Log();
    void                        OnMenu_View_Filter();
    void                        OnMenu_Options_Preferences();
    void                        OnMenu_Options_Temporary_Rules(int RuleSet, bool IsChecked);
    void                        OnMenu_Options_Temporary_RuleException(int Exception, bool IsChecked);
    void                        OnMenu_Options_License();
    void                        OnMenu_Help_Help();
    void                        OnMenu_Help_About();
    void                        OnMenu_Help_Website();

    // Operations
    void                        OnJob_Timer();
    void                        OnJob_Finished();
    void                        OnEncodings_Timer();

private Q_SLOTS:
    // Menu - Actions
    void                        OnMenu_Actions_Check_Originals();

    // Operations
    void                        OnJob_Cancel();

    // Views
    void                        OnFiles_Track_Activated(size_t Package, size_t Track);
    void                        OnMetadata_Modified();

    // Status bar
    void                        OnStatus_MessageChanged(const QString& Message);

private:
    // Menu - List
    void                        Menu_Create();
    QMenu*                      Menu_File;
    QAction*                    Menu_File_Open_Files;
    QAction*                    Menu_File_Open_Directory;
    QAction*                    Menu_File_Close_Files;
    QAction*                    Menu_File_Close_All;
    QAction*                    Menu_File_Save_All;
    QAction*                    Menu_File_Quit;
    QMenu*                      Menu_Actions;
    QAction*                    Menu_Actions_Encode;
    QAction*                    Menu_Actions_Decode;
    QAction*                    Menu_Actions_Decode_To;
    QAction*                    Menu_Actions_Check;
    QAction*                    Menu_Actions_Check_Originals;
    QAction*                    Menu_Actions_Analyze;
    QAction*                    Menu_Actions_Command;
    QAction*                    Menu_Actions_Queue_Pause;
    QAction*                    Menu_Actions_Queue_Cancel;
    QMenu*                      Menu_Actions_Queue_After;
    std::vector<QAction*>       Menu_Actions_Queue_After_List; // In the order of after
    QAction*                    Menu_Actions_Summary;
    QAction*                    Menu_Actions_History;
    QMenu*                      Menu_Reports;
    std::vector<QAction*>       Menu_Reports_List; // A report each, in the order of operation::report
    QMenu*                      Menu_View;
    QAction*                    Menu_View_Files;
    QAction*                    Menu_View_Metadata;
    QAction*                    Menu_View_Log;
    QAction*                    Menu_View_Filter;
    QActionGroup*               Menu_View_Group;
    QMenu*                      Menu_Options;
    QAction*                    Menu_Options_Preferences;
    QMenu*                      Menu_Options_Temporary;
    QMenu*                      Menu_Options_Temporary_Rules;
    std::vector<QAction*>       Menu_Options_Temporary_Rules_List; // A rule set each, in the order of the rule sets
    std::vector<QAction*>       Menu_Options_Temporary_Rules_Exceptions; // An exception to the rules each, in the order of the exceptions
    void                        Menu_Options_Temporary_Update(); // The items show the options as they are used
    QAction*                    Menu_Options_License;
    QMenu*                      Menu_Help;
    QAction*                    Menu_Help_Help;
    QAction*                    Menu_Help_About;
    QAction*                    Menu_Help_Website;
    QObject*                    Menu_Tips;      // Shows the status tips of the disabled items of the menus
    QHash<QAction*, QString>    Menu_StatusTips; // Status tip of each action while it is enabled
    void                        Menu_Enable(QAction* Action, bool IsEnabled, const QString& Reason = QString()); // Reason: why the action is disabled, in place of its status tip
    void                        Menu_ToolTip(QAction* Action); // Tool tip of the action: its name, its shortcut and its status tip

    // ToolBar
    QToolBar*                   ToolBar;
    void                        ToolBar_Create();

    // Look of the window kept for the next start: its geometry, the tool bar, the columns and the sort of the Files view. Not the filters, which hide packages
    void                        Interface_Save() const;
    void                        Interface_Restore();

    // Views
    enum view
    {
        View_None,
        View_Files,
        View_Metadata,
        View_Log,
    };
    QStackedWidget*             Views;
    QWidget*                    Files_Page;     // Files view with its filter
    GUI_Main_Files*             Files;
    GUI_Main_Metadata*          Metadata;
    GUI_Main_Output_Log*        Log;
    bool                        Files_IsOutdated = false; // Fields were modified since the Files view was filled
    void                        View_Refresh(view View_New = View_None); // Content of the views; with a view: this view is shown, the content of the views is not read again
    QSet<quint64>               Metadata_Analyzed; // Packages (gui_package::Id) read in full for the Metadata view since it is shown, not read again automatically
    void                        Metadata_Analyze(); // The Metadata view shows the values of all the files: its packages which had a quick analysis are analyzed again, in the background. Not an action of the user: the result of the last operation stays in the status bar
    QPointer<QWidget>           Help;           // Help window, if it is open

    // Status bar
    QLabel*                     Status_Result;  // Result of the last operation or last message, it stays until the next one
    QLabel*                     Status_Queue;   // Progress of the queue, hidden if it is empty
    QLabel*                     Status_Counts;  // Counts of packages and of modified fields
    QString                     Status_Tip;     // Status tip of the status bar, in full
    QString                     Status_Tip_Shown; // What the status bar has of it, for the place it has
    void                        Status_Set(const QString& Text, quint64 Package = 0); // Result or message (a status names a file before its directory: the text is cut at its end). Package: the text is the status of this analyzed package (gui_package::Id)
    quint64                     Status_Package = 0;
    QString                     Status_Note;    // After this status (e.g. what was not opened)
    void                        Status_Update(); // Places of the result and of the status tip, for the width of the window
    void                        Title_Update(); // The title of the window has the progress of the queue, and says that the window is going to close (at the end of a save, of canceled operations)
    void                        Quit_Status(); // While the window waits for canceled operations before it closes: what it waits for
    void                        OnCommitDataRequest(QSessionManager& Manager); // The session of the user is ending
    void                        OnAboutToQuit();
    void                        Session_Block(bool Block); // The system is told why the session can not end now
    bool                        Session_IsBlocked = false;

    // Operations of the window (opening, FFmpeg command): each one is a job of the library, they run one after the other.
    // The other ones are in the background
    struct operation
    {
        enum kind
        {
            Analyze,            // Opening or refresh of a package
            Edit,               // Modified fields of a track written in its files
            Encode,
            Decode,
            Check,
            Command,            // FFmpeg command shown instead of run
            Report,             // Analysis of a package which writes a file about its files, the content shown is not changed
        };
        enum report
        {
            Report_Rules,       // Rules of the active rule sets violated by each file (CSV)
            Report_Checksum,    // CRC-32C of the image data of each file, as embARC (CSV)
            Report_FrameMd5,    // Checksums of the frames, computed by FFmpeg after the analysis (no encoding): for a package which can be encoded
            Report_Sequence,    // Issues in the numbering of the files, the first one per column and track (CSV)
            Report_Sequence_Full, // Same, all the issues
            Report_Metadata,    // Metadata of each file (CSV or JSON)
            Report_Max
        };
        kind                    Kind = Analyze;
        report                  Which = Report_Rules; // Report: the file which is written (its name is Output)
        size_t                  Package = 0;    // Index in Packages
        size_t                  Track = 0;      // Edit: index of the track in the package
        QStringList             Inputs;         // Decode, Check: files given to the library, empty for the inputs of the package
        size_t                  Part = 0;       // Check of a package file by file: position of this file, and count of files
        size_t                  Parts = 1;
        QString                 Output;         // Encode, Decode, Command: output file or directory, empty for the default one. Check: directory of the original files, empty if none. Report: file of the report
        QStringList             MoreArguments;  // For this operation only (e.g. choice about padding bits)
        bool                    Output_IsReplaced = false; // Report: a file had the output name when it was chosen, the user accepted its replacement
        bool                    Output_Existed = false; // Encode, Report: a file had the output name before the run, with this size and this time of modification
        qint64                  Output_Size = 0;
        QDateTime               Output_Time;
        bool                    InfoOnly = false; // Analyze: without the options of an encoding, the content can not be encoded
        bool                    FirstLast = false; // Analyze: only the first and the last files of a sequence are read (opening), an edit or an encoding reads all of them
        QString                 Encode_Error;   // Analyze without the options of an encoding: why the content can not be encoded, and the messages about it
        QString                 Encode_Messages;
        bool                    Modified_Keep = false; // Analyze after edits: the fields whose edit failed stay modified
        bool                    Status_Keep = false; // Analyze after edits: an edit failed or was canceled, the package keeps the status it gave
        bool                    IsAutomatic = false; // Analyze for the Metadata view (all the files), not asked by the user: the package keeps the result of its last operation if it is not an analysis (e.g. an encoding)
    };
    struct save;
    struct analysis;
    std::deque<operation>       Operations;
    size_t                      Operations_Count = 0; // Count of operations of the current batch, for the progress
    size_t                      Operations_Errors = 0; // Count of failed operations of the current batch
    GUI_Job*                    Job = nullptr;  // Current operation, nullptr if none
    GUI_Job*                    Done = nullptr; // Job whose results are read: Job, or the results of an operation in the background (queue, save, analysis)
    operation::kind             Done_Kind = operation::Analyze; // Its operation
    bool                        Done_Refused = false; // The user answered no to one of its questions
    bool                        Done_Canceled = false; // Its cancellation was asked (the results of another process may not say it)
    save*                       Done_Save = nullptr; // Its save in the background, nullptr if it is not an operation of a save
    analysis*                   Done_Analysis = nullptr; // Same for an analysis in the background
    struct check_state;
    check_state*                Done_Checks = nullptr; // Check: results of the files of the package, so far
    QProgressDialog*            ProgressDialog = nullptr;
    QTimer*                     Timer = nullptr;
    void                        Operations_Start(); // First of the list, if nothing is running
    void                        Job_End();      // Results of the job, then the job is destroyed
    void                        Operation_Finish(const operation& Operation); // Results of the job in the package
    enum result
    {
        Result_Ok,
        Result_Canceled,        // Also the answer no to a question, when the job has no error about its end
        Result_Failed,
    };
    bool                        Analyze_Finish(const operation& Operation, gui_package& Package, result Result); // True if a failure is not reported (the analysis is done again)
    static bool                 Analyze_Keeps(const operation& Operation, const gui_package& Package, result Result); // The analysis leaves the status and the messages of the package as they are
    void                        Edit_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Encode_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Decode_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Check_Finish(const operation& Operation, gui_package& Package, result Result);
    static void                 Check_Canceled(gui_package& Package, const check_state& Checks); // Its status, with the failures of the files already checked
    static void                 Compressed_Merge(gui_package& Package, const QStringList& Inputs, const std::vector<gui_compressed>& Results); // What the last run checked and decoded, in the Matroska files of the package
    void                        Report_Finish(const operation& Operation, gui_package& Package, result Result);
    int                         Output_Remove(const operation& Operation); // Output of an encoding which did not end: 1 if removed, -1 if it can not be removed, 0 if the run did not change it
    static QString              Operation_Failed(operation::kind Kind); // Status of a failure without error message
    static QString              Operation_Canceled(operation::kind Kind); // Status of an operation of the queue canceled before its start
    QString                     Job_Messages() const; // Messages of the job (errors, warnings, information)
    QString                     Job_Error() const; // Status of a failure of the job, in one line
    QString                     Job_Errors(const operation& Operation) const; // Text of the errors, for the dialog shown after the batch
    QStringList                 Edit_Warnings() const; // Warnings of the edit which has finished, about its files
    void                        Job_Hints(const operation& Operation, gui_package& Package); // What the user can do about the errors of the job
    QString                     Decode_Directory(const operation& Operation) const; // Where the files are decoded, empty if not known (several files)

    // Operations: current batch (what one action of the user queued) and current job
    operation                   Operation_Current; // Operation of Job
    size_t                      Operations_Pos = 0; // Position of the current operation in the current batch, from 1
    bool                        Operations_Canceled = false; // The user canceled the current batch
    QString                     Operations_Name; // What the current batch does, in the message about its errors
    QString                     Operations_Message; // Message when the current batch ends without error
    QString                     Operations_Note; // Said after the result of the current batch (e.g. what was not opened)
    QString                     Operations_ErrorText; // Errors of the failed operations of the current batch
    QStringList                 Operations_Hints; // What the user can do about these errors
    QString                     Operations_Command; // FFmpeg command, shown when the current batch ends
    QString                     Operations_Command_FileName; // Reversibility data file of this command, if chosen by the user
    bool                        Job_Refused = false; // The user answered no to a question of the current job
    int                         Warnings_Shown = 0; // Warnings of the current job already shown with a question
    struct check_result
    {
        QString                 Name;           // File, relative to the package
        gui_compressed::checked Checked = gui_compressed::Checked_No;
        QString                 Error;          // First error, empty if no issue was detected
    };
    struct check_state                          // Check of a package file by file: results of its files, so far, and their messages
    {
        std::vector<check_result> Results;
        QString                 Messages;
    };
    QProgressBar*               ProgressBar = nullptr;
    QPushButton*                ProgressCancel = nullptr;
    QString                     Progress_Title; // Current operation, as shown with the progress
    QPointer<QMessageBox>       Question;       // Question of the current job, while it is shown
    bool                        Close_Requested = false; // The window is closed when the current job, the queue and the saves have finished
    QPointer<QMessageBox>       Close_Question; // Question about closing while an operation runs, while it is shown
    void                        Operations_Begin(const QString& Name, const QString& Message); // Names of a new batch, nothing if a batch is running
    void                        Operations_Add(const operation& Operation);
    void                        Operations_Cancel(); // Stops the job, the other operations are dropped
    void                        Operations_End(); // Batch finished: views, messages
    QStringList                 Operation_Arguments(const operation& Operation) const; // As on the command line
    QString                     Operation_Title(const operation& Operation) const;
    void                        Progress_Show();
    void                        Progress_Text(const QString& Text); // Line under the title
    QString                     Progress_Phase() const; // Part of the operation which runs, for the title of the progress
    void                        Log_Begin(const operation& Operation); // What the operation does, in the log
    QString                     Log_Begin_Text(const operation& Operation, GUI_Job& Source); // Same, as text (Source: job with the arguments of the operation)
    int                         Log_Block(const QString& Text); // Text of an operation in the log, after an empty line; its place in the log (GUI_Main_Output_Log::Add)
    QString                     Log_CommandLine(const operation& Operation, GUI_Job& Source); // Command line of the job, for the log: the first input and the count of the other ones
    void                        Log_Move(); // Text written by the job, to the log
    bool                        Job_Ask_Overwrite(const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll);
    bool                        Job_Ask_Question(const QString& Text);
    typedef std::vector<std::pair<QMessageBox::StandardButton, QString>> button_texts; // Texts of buttons which say what they do
    QMessageBox::StandardButton Job_Ask(const QString& Text, const QString& Details, QMessageBox::StandardButtons Buttons, const button_texts& Texts = button_texts(), const QString& Log_Text = QString()); // While the job waits for the answer, No if the job is canceled. Log_Text: what the log says was asked, if not Text
    QDialog*                    Text_Create(const QString& Title, const QString& Message, const QString& Text, const QStringList& Notes, const QString& Copy, const QString& Other); // Dialog with a text in a fixed font. Buttons, if they have a text: Copy copies it, Other accepts the dialog
    bool                        Text_Show(const QString& Title, const QString& Message, const QString& Text, const QStringList& Notes, const QString& Copy, const QString& Other); // Same, shown until it is closed; true if it is by Other
    void                        Errors_Show(const QString& Name, const QString& Text, const QStringList& Hints);
    void                        Command_Show(const QString& Command, const QString& FileName); // FileName: reversibility data file chosen by the user, else empty

    // Encodings, decodings, checks and reports in the background: each one in a process of its own (GUI_Worker), the window stays usable.
    // They run at the same time up to a count from the preferences, the other ones wait in the queue. The reports do not wait for the other
    // operations, which may need hours: they run one after the other, beside them
    struct encoding
    {
        operation               Operation;      // Encode, Decode, Check or Report. Package: index when it starts, the package is known by its Id
        quint64                 Id = 0;         // gui_package::Id
        QStringList             Files;          // Check of several files, one after the other (Operation.Part): the library checks 1 file per run
        QStringList             Arguments;      // As on the command line, from the preferences when it was queued
        GUI_Worker*             Worker = nullptr; // nullptr while queued
        QString                 Log;            // Text for the log, added at the end in one block
        bool                    Refused = false; // The user answered no to one of its questions
        bool                    IsCanceled = false; // Asked by the user, also if the process had ended just before
        bool                    IsBlocked = false; // Queued: it could start, except that another operation uses its directory or its reversibility data file
        quint64                 Size = 0;       // Of the uncompressed files of the package, in bytes, 0 if unknown
        quint64                 Compressed_Size = 0; // Decode, Check: of the Matroska files which are read, 0 if unknown
        quint64                 Files_Done = 0; // Same, of the ones this run has finished
        quint64                 File_Size = 0;  // Of the one which is read now
        quint64                 File_Current = 0; // Position in it
        qint64                  Active = 0;     // Time since its start without the pauses, in milliseconds
        qint64                  Active_Files = 0; // Same, for the analysis of the files only
        QDateTime               Start;
        check_state             Checks;
        size_t                  Errors = 0;     // Of the files already checked
        QString                 ErrorText;
        QStringList             Hints;
        QStringList             Directories;    // As Path_Key() names them. Decode: where files are written. Check: where the original files are read. Encode, Report: the ones of the files of the package, and their parents
        QString                 Space_Path;     // Encode, Decode: directory of what is written
        QString                 Space_Root;     // Its disk (gui_volume::Root), empty if unknown
        quint64                 Space_Need = 0; // Maximum size of what is written, in bytes, 0 if unknown
        bool                    Space_IsMinimum = false; // Space_Need is a minimum (decoded size not known)
        bool                    Space_IsPaused = false; // Paused because a disk is nearly full
        bool                    Space_IsResumed = false; // Then resumed alone by the user

        bool                    IsReport() const { return Operation.Kind == operation::Report; }
        bool                    IsFromFiles() const { return IsReport() || Operation.Kind == operation::Encode; } // Else from Matroska files
    };
    std::vector<encoding>       Encodings;      // Running and queued, in the order of the requests
    QTimer*                     Encodings_Timer = nullptr;
    size_t                      Encodings_Errors = 0; // Errors of the operation which has just ended, for the summary
    QString                     Encodings_ErrorText;
    QStringList                 Encodings_Hints;
    QString                     Report_Status;  // Result of the report which has just ended: the package does not show it
    quint64                     Packages_LastId = 0;
    struct operation_count                      // Of operations of the queue, by kind
    {
        size_t                  Encode = 0;
        size_t                  Decode = 0;
        size_t                  Check = 0;
        size_t                  Report = 0;
        void                    Add(operation::kind Kind) { (Kind == operation::Encode ? Encode : (Kind == operation::Decode ? Decode : (Kind == operation::Check ? Check : Report)))++; }
        size_t                  All() const { return Encode + Decode + Check + Report; }
        QString                 Text() const { return GUI_Summary::Count_Text(Encode, Decode, Check, Report); } // e.g. 3 encodings
    };
    std::vector<operation>      Compressed_Operations(operation::kind Kind, const std::vector<size_t>& List, const QString& Output = QString()); // Decode or Check of the Matroska files of each package, without the files being written
    void                        Encodings_Add(const std::vector<operation>& List); // The user is asked if a disk may not have enough space
    void                        Encodings_Add(const std::vector<encoding>& List);
    void                        Encodings_Start(); // Next ones of the queue, up to the count of the preferences
    void                        Encoding_Start(encoding& Encoding); // Its process
    bool                        Encoding_IsBlocked(const encoding& Encoding) const; // It would write in the directory of a running one, or use the same reversibility data file
    static void                 Encoding_Files_Set(encoding& Encoding, const QStringList& Files); // Files given to the library, empty for the inputs of the package
    void                        Encodings_CancelAll(); // Queue emptied, running operations canceled
    void                        Encoding_Removed(const encoding& Encoding); // Canceled before its start: status of its package
    void                        Encoding_Finished(GUI_Worker* Worker);
    size_t                      Encodings_Max() const;
    size_t                      Package_Find(quint64 Id) const; // Index of the package, Packages.size() if it is closed
    std::vector<size_t>         Idle(std::vector<size_t> List) const; // Without the packages which are in the queue, saved or analyzed
    bool                        Worker_Ask_Overwrite(const QString& About, const QString& FileName, const QString& ExtraText, const QStringList& Arguments, bool CanApplyToAll, bool& ApplyToAll, QString& Log_Text); // Questions of a process, About: its operation, Log_Text: question and answer for the log
    bool                        Worker_Ask_Question(const QString& About, const QString& Text, const QString& Warnings_Text, QString& Log_Text);
    QMessageBox*                Worker_Overwrite_Box(const QString& About, const QString& Question, bool CanApplyToAll); // The questions themselves, not yet shown
    QMessageBox*                Worker_Question_Box(const QString& About, const QString& Text, const QString& Warnings_Text);
    static bool                 Overwrite_IsLog(const QString& FileName, const QStringList& Arguments); // The log file of the preferences, as the operation has it: replaced without question
    void                        Workers_Timer(); // The progress is read while a process runs

    // Free space of the disks: asked before the start, then read while files are written. The queue is paused when a disk is nearly full
    // and goes on by itself when there is space again (GUI_Main_Queue.cpp)
    GUI_Space                   Space;
    QElapsedTimer               Space_Clock;    // Since the last request
    QHash<QString, qint64>      Space_Free;     // Last known free space of each disk
    QSet<QString>               Space_Ignored;  // Disks which are nearly full and the user resumed the queue
    bool                        Space_IsHeld = false;
    QString                     Space_Root;     // Because of this disk
    qint64                      Space_Margin = 0; // Free space under which the queue was paused
    QPointer<QMessageBox>       Space_Box;      // Message about it, the window stays usable
    bool                        Space_IsToSay = false; // The message is not shown yet, a question is in front of the window
    typedef QHash<QString, gui_volume> volume_cache; // Disk of each directory, for asking the system once for all the operations
    void                        Space_Set(encoding& Encoding, volume_cache& Cache) const; // What it writes
    quint64                     Space_Left(const encoding& Encoding) const; // What it may still write
    bool                        Space_Ask(const std::vector<encoding>& List, const volume_cache& Cache); // False if there may not be enough space and the user cancels
    void                        Space_Check();  // While the queue runs
    void                        Space_Update(const std::vector<gui_volume>& Volumes);
    qint64                      Space_Enough() const; // Free space from which the paused queue goes on
    void                        Space_Hold(const gui_volume& Volume, qint64 Margin);
    void                        Space_Say();    // Message about the pause
    void                        Space_Release(bool IsResumed); // End of this pause, IsResumed: what it paused is resumed
    void                        Space_Resume(); // Same, and the queue goes on

    // Queue as a whole (GUI_Main_Queue.cpp)
    enum after                                  // What is done when the queue is empty, for this time only
    {
        After_Nothing,
        After_Quit,
        After_Sleep,
        After_ShutDown,
        After_Max
    };
    bool                        Queue_IsHeld = false; // Everything is paused: the waiting operations do not start
    QElapsedTimer               Queue_Clock;    // Since the last update of the times
    QString                     Queue_Title;    // Progress in the title of the window, empty if the queue is empty
    QTimer*                     Queue_Timer = nullptr; // What follows the end of the queue waits
    std::vector<gui_summary_item> Summary;      // Operations ended since the queue was empty
    std::vector<gui_summary_item> Summary_Last; // Same for the previous queue
    size_t                      Summary_LastCount = 0; // Count of the last ones of Summary_Last which are from this queue, the other ones are from the one before
    bool                        Summary_IsAgain = false; // Operations of Summary_Last are done again in the current queue
    bool                        Summary_IsPending = false; // To be shown
    bool                        Summary_IsKept = false; // Shown again at the next start: nobody may have seen it
    quint64                     Summary_LastNumber = 0;
    QPointer<GUI_Summary>       Summary_Window; // If it is open
    QPointer<GUI_Summary>       History_Window; // Same for the history
    QPointer<QMessageBox>       History_Box;    // The history can not be written
    bool                        History_IsFailed = false; // Said once
    after                       After = After_Nothing;
    bool                        After_IsPending = false; // The queue is empty, what the user asked for is not done yet
    static QString              Reversibility_FileName(const QStringList& Arguments); // Of an encoding: file chosen by the user, else empty
    static GUI_Job::phase       Encoding_Phase(const encoding& Encoding); // Of a running operation, also with --quiet for a decoding or a check
    static double               Encoding_Phase_Part(const encoding& Encoding); // Done part of the current phase, from 0 to 1, negative if unknown
    static bool                 Report_IsQuick(const operation& Operation); // Report which does not read all the content
    double                      Encoding_Part(const encoding& Encoding) const; // Done part of an operation, from 0 to 1
    void                        Queue_Tick();   // Updates the times
    void                        Queue_Update(); // Updates the progress of the whole queue: status bar, title, system
    bool                        Queue_IsPaused() const; // Nothing works, or a disk is nearly full
    void                        Queue_Pause(bool IsPaused);
    void                        Notify(const QString& Text, bool IsProblem = false); // The user may be in another program
    void                        Queue_End(bool IsCanceled); // The queue is empty. IsCanceled: the user canceled the last one, what was asked for the end of the queue is not done
    void                        Queue_End_Show(); // Summary or errors, then what was asked for the end of the queue, when it can be
    QPointer<QMessageBox>       After_Box;      // The question about it, during its delay
    void                        After_Ask();    // Nothing is done if the user refuses it in time
    void                        After_Run(after Action);
    gui_summary_item            Summary_Item(const encoding& Encoding, const gui_package& Package); // What does not depend on the results
    void                        Summary_Add(const encoding& Encoding, const gui_package& Package, bool IsCanceled); // Operation which has just ended, with its results in Done and in the package
    void                        History_Add(const gui_summary_item& Item);
    QString                     History_Empty_Text() const; // Why there is nothing to show
    static QString              Encoding_Options(const encoding& Encoding, const gui_package& Package); // Its arguments without the files nor the license key

    typedef QHash<QString, QString> path_cache; // Directories already asked to the system

    // The operations which are not finished are in a file: they can be done at the next start
    struct queue_item
    {
        quint64                 Id = 0;         // gui_package::Id, 0 if the package is not open
        QJsonObject             Json;           // As in the file
        bool                    IsMissing = false; // The files or the output directory are not found
        bool                    IsReplaced = false; // The output file exists, the user accepts that it is replaced
        bool                    IsRestoring = false; // The package is being analyzed, then it is in the queue
        bool                    IsAgain = false; // From the summary: not kept if it can not be started
        quint64                 Number = 0;     // Then gui_summary_item::Number
        bool                    IsFrameMd5Replaced = false; // The framemd5 file exists, the user accepts that it is replaced
    };
    std::vector<queue_item>     Queue_Kept;     // For the next start, not in Encodings
    QByteArray                  Queue_Saved;    // Content of the file
    std::unique_ptr<QLockFile>  Queue_Lock;     // The file is the one of a window at a time
    bool                        Queue_Own();    // False if the file is the one of another window
    bool                        Queue_Save();   // After a change of the queue. False if the file can not be written
    QStringList                 Queue_NotRestored; // Names of the ones whose package is already open, e.g. for another kept operation
    bool                        Queue_Keep(bool IsForced = false); // The operations are kept for the next start even if they are canceled. False if the file can not be written; IsForced: they are kept anyway, the next change of the queue tries again
    bool                        Queue_Keep_Ask(); // Same, if they can not be the user is asked: false if the user does not want to quit
    static QJsonObject          Queue_Json(const encoding& Encoding, const gui_package& Package);
    static QString              Queue_Kind(const operation& Operation); // As in the file, a kind for each report
    static operation            Queue_Kind(const QJsonObject& Json); // Only its kind
    void                        Queue_Forget(const gui_package& Package, const operation& Operation); // The opposite, also if it was opened in another way
    static QString              Queue_Key(const QStringList& Inputs, bool IsDirectory, path_cache& Cache); // What identifies the content
    static void                 Queue_Item_Check(queue_item& Item, QString& Name, QString& Replaced); // Sets IsMissing and IsReplaced; Name: for a message, with why it is missing; Replaced: output file which is replaced, empty if none
    bool                        Queue_IsSame(const QJsonObject& Json, quint64 Id, const gui_package& Package, const QString& Kind, QString& Key, path_cache& Cache) const; // The operation of this kind of the package. Key: Queue_Key() of the package, set when it is needed
    void                        Queue_Again(const std::vector<quint64>& Numbers); // Operations of the summary, again
    void                        Queue_Restored(bool IsCanceled = false); // Second part of Queue_Restore() and of Queue_Again(), when the packages are analyzed. IsCanceled: the user canceled their analysis

    // Saves in the background: the modified fields of a package are written in its files, then read back, each operation in a process of its own (GUI_Worker)
    // as the encodings, the window stays usable. One save at a time (the first one), the other ones wait
    struct save
    {
        quint64                 Id = 0;         // gui_package::Id
        operation               Operation;      // The one which runs
        std::deque<operation>   Next;           // The ones which follow: edit of each track with modified fields, then the analysis
        GUI_Worker*             Worker = nullptr; // nullptr while queued
        QString                 Log;            // Text for the log, added at the end of each operation in one block
        QStringList             Warnings;       // Warnings of the edits, shown with the messages of the analysis
        QString                 Changes;        // For the history: fields which are changed, with their values before and after
        QDateTime               Start;          // Of its first process
        quint64                 Messages = 0;   // Of the process, when last seen
        int                     Silent = 0;     // Count of periods of the timer without message of the process
        int                     Canceling = 0;  // Count of periods of the timer since the cancellation
        int                     Stop_Offered = 0; // A canceled save which does not end: 1 if its stop was offered, 2 if its stop by force was
        bool                    Refused = false; // The user answered no to a question of the operation which runs
        bool                    IsEdited = false; // An edit was started: files may have the new values
        bool                    IsCanceled = false; // Canceled by the user
        bool                    IsFailed = false; // An operation failed
        quint64                 Files_Total = 0; // Files of the tracks to edit
        quint64                 Files_Done = 0; // Files having the new values, as the edits which ended say it
        size_t                  Steps_Done = 0; // Operations of the save which ended, for its progress
        quint64                 Files_InUse = 0; // Files left as they are because they are used by another program (choice of the user)
        bool                    Files_IsUnknown = false; // An edit ended without saying what its files have
        bool                    Edits_Failed = false; // An edit failed
        bool                    Edits_Canceled = false; // An edit was stopped by the user
        QString                 Error;          // First error of the edits, in one line

        bool                    IsWritten() const { return Files_Total && Files_Done >= Files_Total && !Files_IsUnknown && !Files_InUse && !Edits_Failed; } // All the files have the new values
    };
    std::vector<save>           Saves;          // Running and queued, in the order of the requests
    size_t                      Saves_Count = 0; // Saves ended since the queue was empty, for the messages when it is
    size_t                      Saves_Errors = 0; // Failed operations of these saves
    size_t                      Saves_Failed = 0;
    size_t                      Saves_Canceled = 0;
    QString                     Saves_ErrorText;
    QStringList                 Saves_Hints;
    bool                        Saves_Pending = false; // The messages wait (batch running, question shown, value being typed)
    bool                        Metadata_IsOutdated = false; // A save changed the content since the Metadata view was filled: filled again when no value is being typed
    QTimer*                     Saves_Timer = nullptr;
    std::vector<quint64>        Close_Saved;    // Packages to close when the saves end without issue
    bool                        Close_Saved_Window = false; // Same for the window
    QPointer<QMessageBox>       Save_Question;  // Question of the save which runs, while it is shown. It is not modal: the window stays usable, the process has its answer when the user chooses
    std::deque<std::function<void()>> Save_Questions; // Other questions of this save: each one is shown when the previous one is answered
    typedef std::function<void(save* Asking, QAbstractButton* Button)> save_answer; // Asking: nullptr if the save was canceled or ended meanwhile; Button: nullptr if the question was closed
    void                        Save_Question_Show(quint64 Id, QMessageBox* Box, const QString& Text, const save_answer& Answered); // Text: the question in one line
    void                        Save_Question_Place(QWidget* Parent = nullptr); // The question is owned by the progress of an operation of the window while it is shown, else by the window
    void                        Save_Questions_Drop(); // The questions of the save which runs have no more object
    enum save_waiting
    {
        Save_Waiting_Job,       // No file is being written
        Save_Waiting_File,      // A file being written is finished first
        Save_Waiting_Silent,    // The process does not answer, no file was being written when it did
        Save_Waiting_SilentFile,
    };
    save_waiting                Save_Waiting(const save& Save, QString* Text = nullptr) const; // What a canceled save which runs waits for
    void                        Save_Stop_Ask(quint64 Id, bool IsAuto); // A canceled save which does not end: what it waits for, and its stop if no file is being written. IsAuto: not asked by the user, only if there is something to offer
    QPointer<QMessageBox>       Save_Stop_Question;
    void                        Save_Ask(quint64 Id, bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, const std::function<void(bool Yes, bool ApplyToAll)>& Answer); // As Save_Ask_InUse(), for the other questions
    void                        Saves_Start(); // Next operation of the first save, or next save
    void                        Save_Cancel(quint64 Id); // A queued one is removed from the queue
    void                        Saves_CancelAll(); // Queue emptied, running save canceled: it ends when the file being written is finished
    void                        Save_Finished(GUI_Worker* Worker);
    void                        Save_End(); // The first save has no more operation
    QString                     Save_Status(const save& Save) const; // What the files of the package have after the edits of a save which failed or was stopped, in one line
    void                        Saves_After(); // Metadata view and messages after saves (the view also after an encoding), when they can be shown
    void                        Save_Ask_InUse(quint64 Id, const QString& FileName, bool ApplyToAll, const GUI_Job::in_use_answer& Answer); // Returns at once, the question is not modal: the answer is given later

    // Analyses in the background (GUI_Main_Analyses.cpp): all the files of a package are read, each analysis in a process of its own (GUI_Worker).
    // They are not in the queue: they do not wait for the encodings, and nothing is lost when one is stopped.
    // One at a time of the ones the user asked for, and one at a time of the ones for the Metadata view, which any other action on the package replaces
    struct analysis
    {
        quint64                 Id = 0;         // gui_package::Id
        operation               Operation;      // Analyze
        GUI_Worker*             Worker = nullptr; // nullptr while it waits
        QString                 Log;            // Text for the log, added at the end in one block
        bool                    Refused = false; // The user answered no to a question
        bool                    IsCanceled = false; // Canceled by the user
        bool                    IsAgain = false; // To be done again, without the options of an encoding
    };
    std::vector<analysis>       Analyses;       // Running and waiting, in the order of the requests
    size_t                      Analyses_Count = 0; // Analyses the user asked for which ended since there was none, for the messages
    size_t                      Analyses_Failed = 0; // Failed ones among them
    size_t                      Analyses_Errors = 0; // Failed ones, also for the Metadata view
    QString                     Analyses_Text;  // Result of the last one the user asked for
    bool                        Analyses_IsCanceled = false; // The user canceled it
    QString                     Analyses_ErrorText;
    QStringList                 Analyses_Hints;
    QTimer*                     Analyses_Timer = nullptr; // Something waits for the end of a question or of the typing of a value
    bool                        Analyses_IsHeld() const; // The content of the packages must not be changed now: question shown, menu open, value being typed
    void                        Analyses_Add(const std::vector<size_t>& List, bool IsAutomatic); // IsAutomatic: for the Metadata view
    void                        Analyses_Start(); // Next ones
    void                        Analysis_Start(analysis& Analysis, size_t Pos); // Its process
    void                        Analysis_Cancel(quint64 Id);
    void                        Analysis_Stop(analysis& Analysis); // Its process, without results
    void                        Analyses_Drop(); // All of them are stopped and forgotten, the packages are not changed
    void                        Analyses_Forget(); // Same for the ones for the Metadata view of packages which are modified or have another operation, and all the ones of closed packages
    void                        Analyses_After(); // Results of the ones which have ended, when the content of the packages can be changed
    void                        Analyses_End(); // Messages, when there is no more analysis the user asked for
    void                        Analysis_Finish(analysis& Analysis); // Results of an analysis in its package

    // Events
    void                        dragEnterEvent(QDragEnterEvent* Event) override;
    void                        dropEvent(QDropEvent* Event) override;
    void                        closeEvent(QCloseEvent* Event) override;
    void                        resizeEvent(QResizeEvent* Event) override;

    // Helpers
    void                        Open(const QStringList& Paths, int NotLocal); // NotLocal: count of dropped items which are not local files, for the message
    std::vector<size_t>         All() const; // All the packages
    std::vector<size_t>         Selection(gui_package::kind Kind) const; // Selected packages of this kind, all packages of this kind if none is selected
    std::vector<size_t>         Selection_Encode() const; // Same, for the packages which can be encoded
    std::vector<size_t>         Selection_Decode() const; // Same, for the packages which can be decoded or checked
    static bool                 IsDecodable(const gui_package& Package);
    static bool                 IsFrameMd5Possible(const gui_package& Package); // The frame checksums can be computed by FFmpeg
    static QStringList          Decodable_Files(const gui_package& Package); // Matroska files of a package which can be decoded, empty for a directory whose Matroska files can all be decoded
    bool                        Close(const std::vector<size_t>& List, bool IsWindow = false); // Asks about unsaved modifications, false if the packages are not closed now (IsWindow: the window is being closed)
    std::vector<size_t>         Selected(bool AllIfNone) const; // Selected packages, all the packages which the Files view shows if none is selected and AllIfNone
    size_t                      Modified_Count(const std::vector<size_t>& List) const; // Modified fields of the packages
    bool                        Modified_Lose(const std::vector<size_t>& List, const QString& Consequence, const QString& Accept); // Asks before unsaved modifications are ignored (Accept: text of the button which goes on), false if the user refuses
    void                        Save(const std::vector<size_t>& List); // Modified fields written in the files, then the packages are analyzed again
    bool                        Action_Begin(); // Before an action of the user: false if an operation is running, a value being edited is committed
    QMessageBox*                Message_Create(QWidget* Parent, QMessageBox::Icon Icon, const QString& Text, QMessageBox::StandardButtons Buttons, QMessageBox::StandardButton Default, const button_texts& Texts) const; // Question, as all the ones of the window. Escape: Cancel if there is one, else the default button
    QMessageBox::StandardButton Message_Ask(QMessageBox::Icon Icon, const QString& Text, const QString& Informative, QMessageBox::StandardButtons Buttons, QMessageBox::StandardButton Default, const button_texts& Texts = button_texts());
    bool                        Encode_Prepare(operation::kind Kind, const std::vector<size_t>& List, std::vector<operation>& Result); // Choices of the user before an encoding, false if the user cancels
    bool                        Encode_License(operation::kind Kind, std::vector<operation>& List); // Packages with tracks which are not in the license are not encoded, false if none is left or the user cancels
    bool                        Encode_Outputs(operation::kind Kind, std::vector<operation>& List, bool AlwaysYes, bool AlwaysNo); // Output files, false if the user cancels
    bool                        Encode_Ask(std::vector<operation>& List, bool AlwaysYes, bool AlwaysNo); // Confirmation of the encoding of several packages, with their output files; false if the user cancels
    QString                     FrameMd5_Output(const QStringList& Inputs, const QStringList& Arguments) const; // framemd5 file an encoding of these files with these arguments writes, empty if none
    bool                        Encode_FrameMd5(const std::vector<operation>& List, bool AlwaysYes, bool AlwaysNo); // The framemd5 files which exist may be replaced, false if not
    bool                        Encode_Checks(operation::kind Kind, std::vector<operation>& List); // Checks the content needs (full check, padding bits), false if the user cancels
    bool                        Check_IsFull(const operation& Operation) const; // The encoding has the full check of reversibility after it
    static QStringList          Compressed_Files(const gui_package& Package); // All the Matroska files of a package, with their directory
    QString                     Output_Refused(const gui_package& Package, const QString& Output) const; // Why a file can not be the output of an encoding of the package, empty if it can
    QString                     Report_Refused(const gui_package& Package, const QString& Output) const; // Same for a report
    QString                     Output_IsQueued(const QString& Key, path_cache& Cache) const; // Same for the files of the queue, Key: Path_Key() of the output
    static QString              Originals_Directory(const gui_package& Package, const QString& Chosen); // Directory given to the check against the original files, from the one the user chose
    bool                        Padding_Ask(QStringList& Arguments, bool CanCheck, const QString& Accept); // Choice about padding bits (CanCheck: the full check after encoding is possible), false if the user cancels
    bool                        Remember(const QString& Option, const QString& Value); // The choice of a question, in the preferences; false (and said) if the preferences can not be written

    // Paths
    static QString              Path_Key(const QString& Path, bool IsDirectory, path_cache* Cache = nullptr); // What identifies a file or a directory, for comparing: its directory is named as the system names it (links followed)
    static QString              Button_Text(const QAbstractButton* Button); // Without the mark of its key
    static QString              Path_Key_Parent(const QString& Key); // Key of the directory of a key, empty for a root
};

#endif
