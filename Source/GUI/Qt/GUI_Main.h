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
#include <QMainWindow>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QToolBar>
#include <QMessageBox>
#include <QPointer>
#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <deque>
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
class QLabel;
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
    bool                        IsBusy(size_t Package) const { return IsBusy() || IsEncoding(Package); } // Same for a package, also while it is encoded
    bool                        IsEncoding(size_t Package) const; // The package is encoded in the background or waits for it, it must not be changed

    // Encodings in the background, for the views
    struct encoding_view
    {
        bool                    IsQueued = false;
        bool                    IsPaused = false;
        bool                    IsCanceling = false;
        int                     Percent = -1;   // -1 if unknown
        QString                 Text;           // What is shown with the progress
        QString                 Details;        // Progress line of the library or of the encoder
    };
    bool                        Encoding_View(size_t Package, encoding_view& View) const; // False if the package is not encoded nor queued
    void                        Encoding_Pause(quint64 Id);     // Id: gui_package::Id
    void                        Encoding_Resume(quint64 Id);
    void                        Encoding_Cancel(quint64 Id);    // Asks before canceling a running encoding, a queued one is removed from the queue

    // Actions
    void                        Open(const QStringList& Paths); // Each directory is a package, the files together are one package
    void                        Menu_Update(); // After a change of content, of selection or of modified fields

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
    void                        OnMenu_Reports(int Report);
    void                        OnMenu_View_Files();
    void                        OnMenu_View_Metadata();
    void                        OnMenu_View_Log();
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
    QMenu*                      Menu_Reports;
    std::vector<QAction*>       Menu_Reports_List; // A report each, in the order of operation::report
    QMenu*                      Menu_View;
    QAction*                    Menu_View_Files;
    QAction*                    Menu_View_Metadata;
    QAction*                    Menu_View_Log;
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
    QHash<QAction*, QString>    Menu_StatusTips; // Status tip of each action while it is enabled
    void                        Menu_Enable(QAction* Action, bool IsEnabled, const QString& Reason = QString()); // Reason: why the action is disabled, in place of its status tip
    void                        Menu_ToolTip(QAction* Action); // Tool tip of the action: its name, its shortcut and its status tip

    // ToolBar
    QToolBar*                   ToolBar;
    void                        ToolBar_Create();

    // Views
    enum view
    {
        View_None,
        View_Files,
        View_Metadata,
        View_Log,
    };
    QStackedWidget*             Views;
    GUI_Main_Files*             Files;
    GUI_Main_Metadata*          Metadata;
    GUI_Main_Output_Log*        Log;
    bool                        Files_IsOutdated = false; // Fields were modified since the Files view was filled
    void                        View_Refresh(view View_New = View_None); // Content of the views; with a view: this view is shown, the content of the views is not read again
    QSet<quint64>               Metadata_Analyzed; // Packages (gui_package::Id) read in full for the Metadata view since it is shown, not read again automatically
    void                        Metadata_Analyze(); // The Metadata view shows the values of all the files: its packages which had a quick analysis are analyzed again
    QPointer<QWidget>           Help;           // Help window, if it is open

    // Status bar
    QLabel*                     Status_Result;  // Result of the last operation or last message, it stays until the next one
    QLabel*                     Status_Counts;  // Counts of packages and of modified fields
    QString                     Status_Tip;     // Status tip of the status bar, in full
    QString                     Status_Tip_Shown; // What the status bar has of it, for the place it has
    void                        Status_Set(const QString& Text); // Result or message (a status names a file before its directory: the text is cut at its end)
    void                        Status_Update(); // Places of the result and of the status tip, for the width of the window

    // Operations: each one is a job of the library, they run one after the other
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
        bool                    Output_Existed = false; // Encode: a file had the output name before the run, with this size and this time of modification
        qint64                  Output_Size = 0;
        QDateTime               Output_Time;
        bool                    InfoOnly = false; // Analyze: without the options of an encoding, the content can not be encoded
        bool                    FirstLast = false; // Analyze: only the first and the last files of a sequence are read (opening), an edit or an encoding reads all of them
        QString                 Encode_Error;   // Analyze without the options of an encoding: why the content can not be encoded, and the messages about it
        QString                 Encode_Messages;
        bool                    Modified_Keep = false; // Analyze after edits: the fields whose edit failed stay modified
        bool                    Status_Keep = false; // Analyze after edits: an edit failed or was canceled, the package keeps the status it gave
    };
    std::deque<operation>       Operations;
    size_t                      Operations_Count = 0; // Count of operations of the current batch, for the progress
    size_t                      Operations_Errors = 0; // Count of failed operations of the current batch
    GUI_Job*                    Job = nullptr;  // Current operation, nullptr if none
    GUI_Job*                    Done = nullptr; // Job whose results are read: Job, or the results of an encoding in the background
    operation::kind             Done_Kind = operation::Analyze; // Its operation
    bool                        Done_Refused = false; // The user answered no to one of its questions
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
    void                        Edit_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Encode_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Decode_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Check_Finish(const operation& Operation, gui_package& Package, result Result);
    void                        Report_Finish(const operation& Operation, gui_package& Package, result Result);
    int                         Output_Remove(const operation& Operation); // Output of an encoding which did not end: 1 if removed, -1 if it can not be removed, 0 if the run did not change it
    static QString              Operation_Failed(operation::kind Kind); // Status of a failure without error message
    QString                     Job_Messages() const; // Messages of the job (errors, warnings, information)
    QString                     Job_Error() const; // Status of a failure of the job, in one line
    QString                     Job_Errors(const operation& Operation) const; // Text of the errors, for the dialog shown after the batch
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
    std::vector<size_t>         Edits_Started;  // Packages of the current batch whose files may have been written by an edit
    bool                        Job_Refused = false; // The user answered no to a question of the current job
    int                         Warnings_Shown = 0; // Warnings of the current job already shown with a question
    struct check_result
    {
        QString                 Name;           // File, relative to the package
        gui_compressed::checked Checked = gui_compressed::Checked_No;
        QString                 Error;          // First error, empty if no issue was detected
    };
    std::vector<check_result>   Check_Results;  // Check of a package file by file: results of its files, so far, and their messages
    QString                     Check_Messages;
    QProgressBar*               ProgressBar = nullptr;
    QPushButton*                ProgressCancel = nullptr;
    QString                     Progress_Title; // Current operation, as shown with the progress
    QPointer<QMessageBox>       Question;       // Question of the current job, while it is shown
    QPointer<QMessageBox>       Cancel_Question; // Question about the cancellation of the current operation, while it is shown
    QPointer<QMessageBox>       InUse_Question; // Question of the current job about a file used by another program, while it is shown (not modal)
    bool                        Close_Requested = false; // The window is closed when the current job has finished
    QPointer<QMessageBox>       Close_Question; // Question about closing while an operation runs, while it is shown
    std::vector<size_t>         Close_Saved;    // Packages to close when the current batch, their save, ends without issue
    bool                        Close_Saved_Window = false; // Same for the window
    void                        Operations_Begin(const QString& Name, const QString& Message); // Names of a new batch, nothing if a batch is running
    void                        Operations_Add(const operation& Operation);
    void                        Operations_Add(operation::kind Kind, const std::vector<size_t>& List, const QString& Output = QString()); // Same operation for each package
    void                        Operations_Add_Compressed(operation::kind Kind, const std::vector<size_t>& List, const QString& Output = QString()); // Decode or Check of the Matroska files of each package
    void                        Operations_Cancel(); // Stops the job, the other operations are dropped
    void                        Operations_End(); // Batch finished: views, messages
    QStringList                 Operation_Arguments(const operation& Operation) const; // As on the command line
    QString                     Operation_Title(const operation& Operation) const;
    void                        Progress_Show();
    void                        Progress_Text(const QString& Text); // Line under the title
    QString                     Progress_Phase() const; // Part of the operation which runs, for the title of the progress
    void                        Log_Begin(const operation& Operation); // What the operation does, in the log
    QString                     Log_Begin_Text(const operation& Operation, GUI_Job& Source); // Same, as text (Source: job with the arguments of the operation)
    void                        Log_Block(const QString& Text); // Text of an operation in the log, after an empty line
    QString                     Log_CommandLine(const operation& Operation, GUI_Job& Source); // Command line of the job, for the log: the first input and the count of the other ones
    void                        Log_Move(); // Text written by the job, to the log
    bool                        Job_Ask_Overwrite(const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll);
    bool                        Job_Ask_Question(const QString& Text);
    void                        Job_Ask_InUse(const QString& FileName, bool ApplyToAll, const GUI_Job::in_use_answer& Answer); // Returns at once, the question is not modal: the answer is given later
    typedef std::vector<std::pair<QMessageBox::StandardButton, QString>> button_texts; // Texts of buttons which say what they do
    QMessageBox::StandardButton Job_Ask(const QString& Text, const QString& Informative, const QString& Details, QMessageBox::StandardButtons Buttons, const button_texts& Texts = button_texts()); // While the job waits for the answer, No if the job is canceled
    bool                        Text_Show(const QString& Title, const QString& Message, const QString& Text, const QStringList& Notes, const QString& Copy, const QString& Other); // Dialog with a text in a fixed font. Buttons, if they have a text: Copy copies it, Other closes the dialog (true)
    void                        Errors_Show(const QString& Name, const QString& Text, const QStringList& Hints);
    void                        Command_Show(const QString& Command);

    // Encodings in the background: each one in a process of its own (GUI_Worker), the window stays usable.
    // They run at the same time up to a count from the preferences, the other ones wait in the queue
    struct encoding
    {
        operation               Operation;      // Package: index when the encoding starts, the package is known by its Id
        quint64                 Id = 0;         // gui_package::Id
        QStringList             Arguments;      // As on the command line, from the preferences when it was queued
        GUI_Worker*             Worker = nullptr; // nullptr while queued
        QString                 Log;            // Text for the log, added at the end in one block
        bool                    Refused = false; // The user answered no to one of its questions
    };
    std::vector<encoding>       Encodings;      // Running and queued, in the order of the requests
    QTimer*                     Encodings_Timer = nullptr;
    size_t                      Encodings_Errors = 0; // Failed encodings since the queue was empty, for the message when it is
    size_t                      Encodings_Count = 0;
    QString                     Encodings_ErrorText;
    QStringList                 Encodings_Hints;
    bool                        Encodings_ErrorsPending = false; // The message waits for the end of the current batch
    quint64                     Packages_LastId = 0;
    void                        Encodings_Add(const std::vector<operation>& List);
    void                        Encodings_Start(); // Next ones of the queue, up to the count of the preferences
    void                        Encodings_CancelAll(); // Queue emptied, running encodings canceled
    void                        Encoding_Finished(GUI_Worker* Worker);
    void                        Encodings_Errors_Show(); // Message about the failed encodings, when the queue is empty
    size_t                      Encodings_Max() const;
    size_t                      Package_Find(quint64 Id) const; // Index of the package, Packages.size() if it is closed
    std::vector<size_t>         Idle(std::vector<size_t> List) const; // Without the packages which are encoded or queued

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
    static bool                 IsEncodable(const gui_package& Package);
    static bool                 IsDecodable(const gui_package& Package);
    static QStringList          Decodable_Files(const gui_package& Package); // Matroska files of a package which can be decoded, empty for a directory whose Matroska files can all be decoded
    bool                        Close(const std::vector<size_t>& List, bool IsWindow = false); // Asks about unsaved modifications, false if the packages are not closed now (IsWindow: the window is being closed)
    std::vector<size_t>         Selected(bool AllIfNone) const; // Selected packages, all packages if none is selected and AllIfNone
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
    bool                        Encode_FrameMd5(const std::vector<operation>& List, bool AlwaysYes, bool AlwaysNo); // The framemd5 files which exist may be replaced, false if not
    bool                        Encode_Checks(operation::kind Kind, std::vector<operation>& List); // Checks the content needs (full check, padding bits), false if the user cancels
    bool                        Check_IsFull(const operation& Operation) const; // The encoding has the full check of reversibility after it
    QString                     Output_Refused(const gui_package& Package, const QString& Output) const; // Why a file can not be the output of an encoding of the package, empty if it can
    static QString              Originals_Directory(const gui_package& Package, const QString& Chosen); // Directory given to the check against the original files, from the one the user chose
    bool                        Padding_Ask(QStringList& Arguments, bool CanCheck, const QString& Accept); // Choice about padding bits (CanCheck: the full check after encoding is possible), false if the user cancels
    bool                        Remember(const QString& Option, const QString& Value); // The choice of a question, in the preferences; false (and said) if the preferences can not be written

    // Paths
    typedef QHash<QString, QString> path_cache; // Directories already asked to the system
    static QString              Path_Key(const QString& Path, bool IsDirectory, path_cache* Cache = nullptr); // What identifies a file or a directory, for comparing: its directory is named as the system names it (links followed)
    static QString              Path_Key_Parent(const QString& Key); // Key of the directory of a key, empty for a root
};

#endif
