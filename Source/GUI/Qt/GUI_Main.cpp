/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_History.h"
#include "GUI/Qt/GUI_Job.h"
#include "GUI/Qt/GUI_Worker.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Main_Metadata.h"
#include "GUI/Qt/GUI_Main_Output_Log.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QLockFile>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollBar>
#include <QSessionManager>
#include <QSet>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextOption>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#if defined(Q_OS_WIN)
    #include <qt_windows.h>
#endif
//---------------------------------------------------------------------------

static_assert(GUI_Options::RuleExceptions_Shift == GUI_Job::RuleExceptions_Shift, "Exceptions to the rules: same bits in the options and in the check of a value");

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
// Range of the progress bar, and time between two readings of the progress of a job, in ms
static const int Progress_Max = 1000;
static const int Progress_Period = 100;

//---------------------------------------------------------------------------
// Count of warnings shown with a question of a job, the other ones are in its details
static const int Warnings_Max = 20;
static const int Warnings_Short = 10;

//---------------------------------------------------------------------------
// Room kept on the screen around the window when it is first shown, for its frame
static const QSize Screen_Margin(40, 80);

//---------------------------------------------------------------------------
// Count of characters of the name of a package in a menu
static const int Menu_Text_Max = 60;

//---------------------------------------------------------------------------
// Opening: count of paths of a same directory from which the list of the directory is read,
// and count of entries read from this list for each of these paths
static const int Listing_Min = 64;
static const int Listing_Factor = 16;

//---------------------------------------------------------------------------
// Dialog with a text in a fixed font: count of characters of its lines (longer ones are wrapped) and count of its lines
static const int Text_Columns_Min = 60;
static const int Text_Columns_Max = 100;
static const int Text_Lines_Min = 6;
static const int Text_Lines_Max = 30;

//---------------------------------------------------------------------------
// Text of a part of a menu: not too long, and & is not a shortcut
static QString Menu_Text(QString Text)
{
    if (Text.size() > Menu_Text_Max)
        Text = Text.left(Menu_Text_Max / 2 - 2) + QStringLiteral("...") + Text.right(Menu_Text_Max / 2 - 2);
    return Text.replace(QLatin1Char('&'), QStringLiteral("&&"));
}

//---------------------------------------------------------------------------
// Name of a file or of a directory in a message
static QString Path_Name(const QString& Path)
{
    const QString Name = QFileInfo(Path).fileName();
    return Name.isEmpty() ? QDir::toNativeSeparators(Path) : Name; // A root has no name
}

//---------------------------------------------------------------------------
// Status naming a file or a directory: the views cut a status at its end, the name comes before its directory
static QString Status_File(const QString& Result, const QString& Path)
{
    const QFileInfo Info(Path);
    if (Info.fileName().isEmpty())
        return Result + QStringLiteral(": ") + QDir::toNativeSeparators(Path);
    return GUI_Main::tr("%1: %2 (in %3)").arg(Result, Info.fileName(), QDir::toNativeSeparators(Info.absolutePath()));
}

//---------------------------------------------------------------------------
// Status with the names of the files of a package: the directory which holds the package is not repeated
static QString Status_Short(const QString& Status, const gui_package& Package)
{
    if (Package.Inputs.isEmpty() || QFileInfo(Package.Inputs.first()).fileName().isEmpty())
        return Status; // A root has no name to keep
    // A directory package: its name stays; the files of a package of files: in the directory of the first one
    QString Directory = QDir::toNativeSeparators(Package.IsDirectory ? Package.Inputs.first() : QFileInfo(Package.Inputs.first()).absolutePath());
    if (!Directory.endsWith(QDir::separator()))
        Directory += QDir::separator();
    const QString Name = Package.IsDirectory ? QFileInfo(Package.Inputs.first()).fileName() + QDir::separator() : QString();
    return QString(Status).replace(Directory, Name, gui_package::Path_Sensitivity());
}

//---------------------------------------------------------------------------
// First line of a text
static QString Line_First(const QString& Text)
{
    return Text.section(QLatin1Char('\n'), 0, 0).trimmed();
}

//---------------------------------------------------------------------------
// Inputs of a package in a line of the log: a package may have thousands of files
static QString Inputs_Text(const QStringList& Inputs)
{
    if (Inputs.size() <= 1)
        return Inputs.value(0);
    return Inputs.size() == 2 ? GUI_Main::tr("%1 and 1 other file").arg(Inputs.first()) : GUI_Main::tr("%1 and %2 other files").arg(Inputs.first(), QString::number(Inputs.size() - 1));
}

//---------------------------------------------------------------------------
QString GUI_Main::Button_Text(const QAbstractButton* Button)
{
    QString Text;
    const QString Source = Button->text();
    for (int Pos = 0; Pos < Source.size(); Pos++)
    {
        if (Source.at(Pos) == QLatin1Char('&') && ++Pos >= Source.size())
            break;
        Text += Source.at(Pos);
    }
    return Text;
}

//---------------------------------------------------------------------------
// The weakest result of checks
static gui_compressed::checked Checked_Min(gui_compressed::checked Left, gui_compressed::checked Right)
{
    return Left < Right ? Left : Right;
}

//---------------------------------------------------------------------------
// Name of an existing directory as the system has it: links are followed. Empty if the system does not give it
static QString Directory_System(const QString& Directory)
{
    #if defined(Q_OS_WIN)
        // Qt keeps the junctions, the short names and the case as they are given; the system has the real ones.
        // The form of the name which has no limit of length is the one given to the system
        const QString Separators(2, QLatin1Char('\\'));
        const QString Long = Separators + QStringLiteral("?\\");
        const QString Long_Server = Long + QStringLiteral("UNC\\");
        QString Name = QDir::toNativeSeparators(Directory);
        Name = Name.startsWith(Separators) ? Long_Server + Name.mid(Separators.size()) : Long + Name;
        const HANDLE Handle = CreateFileW((const wchar_t*)Name.utf16(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Handle != INVALID_HANDLE_VALUE)
        {
            QString Result;
            const DWORD Size = GetFinalPathNameByHandleW(Handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS); // With the end of the text
            if (Size)
            {
                std::vector<wchar_t> Buffer(Size);
                const DWORD Length = GetFinalPathNameByHandleW(Handle, Buffer.data(), Size, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
                if (Length && Length < Size)
                    Result = QString::fromWCharArray(Buffer.data(), (int)Length);
            }
            CloseHandle(Handle);
            if (Result.startsWith(Long_Server))
                return QDir::fromNativeSeparators(Separators + Result.mid(Long_Server.size()));
            if (Result.startsWith(Long))
                return QDir::fromNativeSeparators(Result.mid(Long.size()));
        }
    #endif
    return QFileInfo(Directory).canonicalFilePath();
}

//---------------------------------------------------------------------------
// A name in a directory
static QString Path_Add(const QString& Directory, const QString& Name)
{
    return Directory.endsWith(QLatin1Char('/')) ? Directory + Name : Directory + QLatin1Char('/') + Name;
}

//---------------------------------------------------------------------------
// A name for comparing: on Windows the case makes no difference
static QString Name_Fold(const QString& Name)
{
    #if defined(Q_OS_WIN)
        return Name.toCaseFolded();
    #else
        return Name;
    #endif
}

//---------------------------------------------------------------------------
// Which paths are directories, for the paths which are many in a same directory: read from the list of this directory,
// much faster than a question to the system for each path. Not all the paths are in the result
static QHash<QString, bool> Paths_Kinds(const QStringList& Paths)
{
    QHash<QString, int> Counts;
    for (const QString& Path : Paths)
        Counts[QFileInfo(Path).absolutePath()]++;
    QHash<QString, bool> Kinds;
    for (auto Count = Counts.constBegin(); Count != Counts.constEnd(); ++Count)
    {
        if (Count.value() < Listing_Min)
            continue;
        QDirIterator Entries(Count.key(), QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (int Left = Count.value() * Listing_Factor; Left && Entries.hasNext(); Left--) // Not the whole list of a directory which has much more than what is asked
        {
            Entries.next();
            Kinds.insert(Name_Fold(Entries.filePath()), Entries.fileInfo().isDir());
        }
    }
    return Kinds;
}

//---------------------------------------------------------------------------
// Name of a directory for comparing: as the system has it, and from its parent directory if it does not exist
static QString Directory_Key(const QString& Directory, QHash<QString, QString>& Cache)
{
    const auto Known = Cache.constFind(Directory);
    if (Known != Cache.constEnd())
        return Known.value();
    QString Key = Directory_System(Directory);
    if (Key.isEmpty())
    {
        const QFileInfo Info(Directory);
        const QString Parent = Info.absolutePath();
        Key = Info.fileName().isEmpty() || Parent == Directory ? Directory : Path_Add(Directory_Key(Parent, Cache), Info.fileName());
    }
    Cache.insert(Directory, Key);
    return Key;
}

//***************************************************************************
// Status bar
//***************************************************************************

//---------------------------------------------------------------------------
namespace
{

// Text which stays in the status bar: cut at its end, with a mark, when the place is missing
class status_label : public QLabel
{
public:
    explicit status_label(QWidget* Parent) : QLabel(Parent) {}

    QSize minimumSizeHint() const override
    {
        return QSize(0, QLabel::minimumSizeHint().height());
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter Painter(this);
        const QRect Rect = contentsRect();
        Painter.drawText(Rect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, fontMetrics().elidedText(text(), Qt::ElideRight, Rect.width()));
    }
};

}

//***************************************************************************
// Progress dialog
//***************************************************************************

//---------------------------------------------------------------------------
namespace
{

// Stays until the job has finished: closing it is only a request of cancellation
class progress_dialog : public QProgressDialog
{
public:
    explicit progress_dialog(QWidget* Parent) : QProgressDialog(Parent) {}

    void reject() override
    {
        Q_EMIT canceled();
    }

protected:
    void closeEvent(QCloseEvent* Event) override
    {
        Q_EMIT canceled();
        Event->ignore();
    }
};

}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Main::GUI_Main()
{
    // Views, created once
    Views = new QStackedWidget(this);
    Files = new GUI_Main_Files(this);
    Metadata = new GUI_Main_Metadata(this);
    Log = new GUI_Main_Output_Log(this);
    Files_Page = Files->Page_Create(this);
    Views->addWidget(Files_Page);
    Views->addWidget(Metadata);
    Views->addWidget(Log);
    setCentralWidget(Views);

    // Menu and ToolBar
    Menu_Create();
    ToolBar_Create();

    // Status bar: the last result and the counts stay, the status tips of the actions are at their left
    setStatusBar(new QStatusBar());
    const int Margin = fontMetrics().averageCharWidth() * 3; // The texts do not touch each other
    Status_Result = new status_label(this);
    Status_Result->setTextFormat(Qt::PlainText);
    Status_Result->setContentsMargins(Margin, 0, 0, 0);
    statusBar()->addPermanentWidget(Status_Result);
    Status_Queue = new QLabel(this);
    Status_Queue->setContentsMargins(Margin, 0, 0, 0);
    statusBar()->addPermanentWidget(Status_Queue);
    Status_Queue->hide();
    Status_Counts = new QLabel(this);
    Status_Counts->setContentsMargins(Margin, 0, 0, 0);
    statusBar()->addPermanentWidget(Status_Counts);
    connect(statusBar(), &QStatusBar::messageChanged, this, &GUI_Main::OnStatus_MessageChanged);

    // Progress of the operations
    Timer = new QTimer(this);
    connect(Timer, &QTimer::timeout, this, &GUI_Main::OnJob_Timer);
    Encodings_Timer = new QTimer(this);
    connect(Encodings_Timer, &QTimer::timeout, this, &GUI_Main::OnEncodings_Timer);
    Saves_Timer = new QTimer(this);
    Saves_Timer->setSingleShot(true);
    connect(Saves_Timer, &QTimer::timeout, this, [this]() { Saves_After(); });
    Analyses_Timer = new QTimer(this);
    Analyses_Timer->setSingleShot(true);
    connect(Analyses_Timer, &QTimer::timeout, this, [this]() { Analyses_After(); Analyses_End(); });
    Queue_Timer = new QTimer(this);
    Queue_Timer->setSingleShot(true);
    connect(Queue_Timer, &QTimer::timeout, this, [this]() { Queue_End_Show(); });

    // End of the session of the user, end of the program
    #ifndef QT_NO_SESSIONMANAGER
        connect(qApp, &QGuiApplication::commitDataRequest, this, &GUI_Main::OnCommitDataRequest, Qt::DirectConnection);
    #endif
    connect(qApp, &QCoreApplication::aboutToQuit, this, &GUI_Main::OnAboutToQuit);

    // Views
    connect(Files, &GUI_Main_Files::Selection_Changed, this, &GUI_Main::Menu_Update);
    connect(Files, &GUI_Main_Files::Track_Activated, this, &GUI_Main::OnFiles_Track_Activated);
    connect(Files, &GUI_Main_Files::Close_Requested, this, &GUI_Main::OnMenu_File_Close_Files);
    connect(Metadata, &GUI_Main_Metadata::Modified, this, &GUI_Main::OnMetadata_Modified);

    // Window
    setWindowTitle(QStringLiteral("RAWcooked"));
    setMinimumSize(800, 500);
    QSize Size(1100, 650);
    Size.setHeight(qMax(Size.height(), sizeHint().height())); // High enough for the whole tool bar, if the screen is
    QScreen* Screen = screen();
    if (!Screen)
        Screen = QGuiApplication::primaryScreen();
    if (Screen)
    {
        const QRect Available = Screen->availableGeometry();
        Size = Size.boundedTo(Available.size() - Screen_Margin).expandedTo(minimumSize());
        setGeometry(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, Size, Available));
    }
    else
        resize(Size);
    Interface_Restore();

    // Drag n drop
    setAcceptDrops(true);

    // Content
    View_Refresh();
    View_Refresh(View_Files);
}

//---------------------------------------------------------------------------
GUI_Main::~GUI_Main()
{
    // Not expected (the window is not closed while an operation runs): the job is stopped while the window it asks its questions to is still there
    if (Job)
    {
        Job->disconnect(this);
        Job->Cancel(); // The questions of the job are answered no
        Job->wait();
        delete Job;
        Job = nullptr;
    }
}

//***************************************************************************
// Look of the window
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Interface_Save() const
{
    GUI_Options::Interface_Set(QStringLiteral("Window_Geometry"), saveGeometry());
    GUI_Options::Interface_Set(QStringLiteral("Window_State"), saveState());
    GUI_Options::Interface_Set(QStringLiteral("Files_Columns"), Files->Columns_Save());
}

//---------------------------------------------------------------------------
void GUI_Main::Interface_Restore()
{
    // Without a stored value, or with one which is not valid, nothing is changed. Qt moves a window which would be out of the screens
    restoreGeometry(GUI_Options::Interface_Get(QStringLiteral("Window_Geometry")).toByteArray());
    restoreState(GUI_Options::Interface_Get(QStringLiteral("Window_State")).toByteArray());
    Files->Columns_Restore(GUI_Options::Interface_Get(QStringLiteral("Files_Columns")).toStringList());
}

//***************************************************************************
// View_Refresh
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::View_Refresh(view View_New)
{
    // Another view is shown: the views have their content
    if (View_New != View_None)
    {
        const bool IsMetadata = Views->currentWidget() == Metadata;
        switch (View_New)
        {
            case View_Metadata  : Views->setCurrentWidget(Metadata); Menu_View_Metadata->setChecked(true); break;
            case View_Log       : Views->setCurrentWidget(Log); Menu_View_Log->setChecked(true); break;
            default             : if (Files_IsOutdated)
                                  {
                                      Files_IsOutdated = false;
                                      Files->Refresh();
                                  }
                                  Views->setCurrentWidget(Files_Page);
                                  Menu_View_Files->setChecked(true);
        }
        if (View_New != View_Metadata)
        {
            // Shown again later: a package which is still not read in full is analyzed again. The analysis which runs goes on, the waiting ones are not needed now
            Metadata_Analyzed.clear();
            Analyses.erase(std::remove_if(Analyses.begin(), Analyses.end(), [](const analysis& Analysis) { return Analysis.Operation.IsAutomatic && !Analysis.Worker; }), Analyses.end());
            QMetaObject::invokeMethod(this, [this]() { Analyses_End(); }, Qt::QueuedConnection);
        }
        else if (!IsMetadata)
            Metadata_Analyze();
        return;
    }

    // Content
    Files_IsOutdated = false;
    Files->Refresh();
    Metadata_IsOutdated = false;
    Metadata->Refresh();

    // Menu
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Metadata_Analyze()
{
    // The rule violations need all the files: once per package while the view is shown, no new run after a failure or a cancellation.
    // Not the packages in the queue, saved or analyzed nor the ones with modified fields, which Analyze again skips or asks about: the view says it
    if (Views->currentWidget() != Metadata || Close_Requested)
    {
        Metadata->Help_Update();
        return;
    }
    std::vector<size_t> List;
    for (const size_t Pos : Idle(All()))
    {
        const gui_package& Package = Packages[Pos];
        if (Package.Kind != gui_package::Kind_Uncompressed || Package.IsModified() || Metadata_Analyzed.contains(Package.Id)
         || std::none_of(Package.Tracks.begin(), Package.Tracks.end(), [](const gui_track& Track) { return Track.IsMetadataPartial; }))
            continue;
        Metadata_Analyzed.insert(Package.Id);
        List.push_back(Pos);
    }
    if (!List.empty())
        Analyses_Add(List, true);
    Metadata->Help_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::OnMetadata_Modified()
{
    // The Files view has the count of modified fields of each package: it is filled again now if it is shown, else when it is shown
    if (Views->currentWidget() == Files_Page)
        Files->Refresh();
    else
        Files_IsOutdated = true;

    Analyses_Start(); // Without the one of this package: the new values come first
    Menu_Update();
    QMetaObject::invokeMethod(this, [this]() { Metadata_Analyze(); }, Qt::QueuedConnection); // If the modification was reverted
}

//***************************************************************************
// Status bar
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Status_Set(const QString& Text, quint64 Package)
{
    Status_Package = Package;
    Status_Note.clear();
    Status_Result->setText(Text);
    Status_Result->setToolTip(GUI_Main_Files::ToolTip_Text(Text)); // The whole text, on several lines if it is long
    Status_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Status_Update()
{
    // The status bar shows a status tip up to where the result starts, and would cut it there without a mark.
    // While a tip is shown it has the place it needs, the result keeps a third of the place at least; then the tip is shortened
    QStatusBar* Bar = statusBar();
    const QFontMetrics Metrics(Bar->font());
    const int Room = Bar->width() - Status_Counts->sizeHint().width() - (Status_Queue->text().isEmpty() ? 0 : Status_Queue->sizeHint().width()) - Metrics.averageCharWidth() * 6;
    const int Tip = Status_Tip.isEmpty() ? 0 : (Metrics.horizontalAdvance(Status_Tip) + Metrics.averageCharWidth() * 2);
    const int Result_Max = qMax(qMax(Room - Tip, Room / 3), 0);
    Status_Result->setMaximumWidth(Result_Max);
    const QString Shown = Metrics.elidedText(Status_Tip, Qt::ElideRight, qMax(Room - qMin(Status_Result->sizeHint().width(), Result_Max), 0));
    if (Shown != Bar->currentMessage())
    {
        Status_Tip_Shown = Shown;
        Bar->showMessage(Shown);
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Title_Update()
{
    // The status bar may say something else meanwhile
    QString Title = QStringLiteral("RAWcooked");
    if (Close_Requested)
        Title += QStringLiteral(" - ") + tr("quitting when the canceled operations have ended");
    else if (Close_Saved_Window && !Saves.empty())
        Title += QStringLiteral(" - ") + tr("quitting when the metadata is saved");
    if (!Queue_Title.isEmpty() && !Close_Requested)
        Title = Queue_Title + QStringLiteral(" - ") + Title; // First: it is what a narrow button of the task bar shows
    if (Title != windowTitle())
        setWindowTitle(Title);
    if (Saves.empty())
        Session_Block(false);
}

//---------------------------------------------------------------------------
void GUI_Main::Quit_Status()
{
    if (!Close_Requested)
        return;
    QString Text = tr("Quitting when the canceled operations have ended...");
    if (!Saves.empty() && Saves.front().Worker)
    {
        QString Waiting;
        Save_Waiting(Saves.front(), &Waiting);
        Text = tr("Quitting: %1").arg(Waiting);
    }
    if (Status_Result->text() != Text)
        Status_Set(Text);
}

//---------------------------------------------------------------------------
#ifndef QT_NO_SESSIONMANAGER
void GUI_Main::OnCommitDataRequest(QSessionManager& Manager)
{
    // A save is never cut in the middle of a file: the end of the session is refused, the save is canceled (the file being written is finished)
    // and the window closes at its end. The system may end the session anyway
    if (Saves.empty())
        return;
    Manager.cancel();
    Session_Block(true);
    if (!Close_Requested)
    {
        Close_Requested = true;
        Operations_Cancel();
        Analyses_Drop();
        Queue_Keep(true);
        Encodings_CancelAll();
        Saves_CancelAll();
        Menu_Update(); // Nothing new
    }
    Quit_Status();
    Title_Update();
}
#endif

//---------------------------------------------------------------------------
void GUI_Main::OnAboutToQuit()
{
    // The session of the user ends without closing the window
    if (isVisible())
        Interface_Save();

    // The program ends while a save runs (e.g. the session ends anyway): the file being written is finished, as long as the system lets this program wait.
    // Its process is not stopped with this program, it ends by itself
    for (save& Save : Saves)
        if (Save.Worker)
            Save.Worker->Cancel();
    for (save& Save : Saves)
        if (Save.Worker)
            Save.Worker->Wait();
    Session_Block(false);
}

//---------------------------------------------------------------------------
void GUI_Main::Session_Block(bool Block)
{
    if (Block == Session_IsBlocked)
        return;
    Session_IsBlocked = Block;
    #if defined(Q_OS_WIN)
        if (Block)
            ShutdownBlockReasonCreate((HWND)winId(), (const wchar_t*)tr("The metadata is being saved, the file being written is finished first").utf16());
        else
            ShutdownBlockReasonDestroy((HWND)winId());
    #endif
}

//---------------------------------------------------------------------------
void GUI_Main::OnStatus_MessageChanged(const QString& Message)
{
    // A status tip of an action, by the status bar itself: it gets its place
    if (Message == Status_Tip_Shown)
        return; // The one shortened here
    Status_Tip = Message;
    Status_Tip_Shown = Message;
    Status_Update();
}

//***************************************************************************
// Events
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::dragEnterEvent(QDragEnterEvent* Event)
{
    // Only local files can be opened
    if (IsBusy() || Close_Requested || !Event->mimeData()->hasUrls())
        return;
    const QList<QUrl> Urls = Event->mimeData()->urls();
    for (const QUrl& Url : Urls)
        if (Url.isLocalFile())
        {
            Event->acceptProposedAction();
            return;
        }
}

//---------------------------------------------------------------------------
void GUI_Main::dropEvent(QDropEvent* Event)
{
    // Ignored while an operation is running or while the window is closing
    if (IsBusy() || Close_Requested || !Event->mimeData()->hasUrls())
        return;

    QStringList Paths;
    int NotLocal = 0;
    const QList<QUrl> Urls = Event->mimeData()->urls();
    for (const QUrl& Url : Urls)
    {
        const QString Path = Url.isLocalFile() ? Url.toLocalFile() : QString();
        if (Path.isEmpty())
            NotLocal++; // E.g. on a server which is not mounted
        else
            Paths.push_back(Path);
    }
    if (Paths.isEmpty())
        return;
    Event->acceptProposedAction();

    // After the end of the drop: the program the files come from waits for it
    QMetaObject::invokeMethod(this, [this, Paths, NotLocal]() { Open(Paths, NotLocal); }, Qt::QueuedConnection);
}

//---------------------------------------------------------------------------
void GUI_Main::closeEvent(QCloseEvent* Event)
{
    // An operation is running: it is canceled first, the window is closed when the job has finished. Same for the queue and the saves in the background
    if (IsBusy() || !Encodings.empty() || !Saves.empty())
    {
        Event->ignore();
        if (Close_Requested && !Close_Question && !Saves.empty() && Saves.front().Worker)
        {
            const quint64 Id = Saves.front().Id;
            QMetaObject::invokeMethod(this, [this, Id]() { Save_Stop_Ask(Id, false); }, Qt::QueuedConnection); // Asked again: what the window waits for
        }
        if (Close_Requested || Close_Question)
            return;
        const size_t Count = Encodings.size() + Saves.size();
        operation_count Queued;
        for (const encoding& Encoding : Encodings)
            Queued.Add(Encoding.Operation.Kind);
        const bool IsOne = IsBusy() ? !Count : Count == 1;
        QString Text;
        if (IsBusy())
            Text = !Count ? tr("An operation is running.") : (Count == 1 ? tr("An operation is running, and another one is not finished.") : tr("An operation is running, and %1 other ones are not finished.").arg(Count));
        else if (Saves.empty())
            Text = (IsOne ? tr("%1 is not finished.") : tr("%1 are not finished.")).arg(Queued.Text());
        else if (Encodings.empty())
            Text = IsOne ? tr("A save of the metadata is not finished.") : tr("%1 saves of the metadata are not finished.").arg(Count);
        else
            Text = tr("%1 operations are not finished.").arg(Count);
        const bool CanKeep = !Encodings.empty() && Queue_Own(); // The queue can be proposed at the next start
        QMessageBox::StandardButtons Buttons = QMessageBox::Yes | QMessageBox::No;
        button_texts Texts = { { QMessageBox::Yes, IsOne ? tr("&Cancel it and quit") : tr("&Cancel them and quit") }, { QMessageBox::No, tr("C&ontinue") } };
        if (CanKeep)
        {
            Buttons |= QMessageBox::YesToAll;
            Texts.push_back({ QMessageBox::YesToAll, tr("Quit, &keep the queue for the next start") });
        }
        const QPointer<QMessageBox> Box = Message_Create(this, QMessageBox::Question, Text, Buttons, QMessageBox::No, Texts);
        Box->setInformativeText((IsOne ? tr("Do you want to cancel it and quit?") : tr("Do you want to cancel them and quit?"))
                              + (CanKeep ? QLatin1Char('\n') + tr("What is not finished in the queue can be proposed at the next start, it is then done from its start.") : QString())
                              + (Saves.empty() ? QString() : QLatin1Char('\n') + tr("A file being written by a save is finished first."))); // A canceled save does not leave a file half written
        Close_Question = Box;
        Box->exec();
        const bool IsKept = CanKeep && Box && Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::YesToAll);
        const bool IsYes = IsKept || (Box && Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::Yes)); // Closed without answer when the operations end meanwhile
        delete Box;
        if (!IsYes)
        {
            if (Save_Question)
            {
                // The operation waits for this answer
                Save_Question->raise();
                Save_Question->activateWindow();
            }
            return;
        }
        if (IsKept && !Encodings.empty() && !Queue_Keep_Ask())
            return;
        if (IsBusy() || !Encodings.empty() || !Saves.empty())
        {
            Close_Requested = true;
            Operations_Cancel();
            Analyses_Drop();
            Encodings_CancelAll();
            Saves_CancelAll();
            Menu_Update(); // Nothing new
            Status_Set(tr("Quitting when the canceled operations have ended...")); // The window stays until then
            Title_Update();
        }
        else
            QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // Finished while the question was shown
        return;
    }

    // The summary or the history asks something (e.g. the name of a file): its window is not removed under this question
    if ((Summary_Window && Summary_Window->IsAsking()) || (History_Window && History_Window->IsAsking()))
    {
        Event->ignore();
        QTimer::singleShot(500, this, &QWidget::close);
        return;
    }

    Interface_Save(); // The widths of the columns are for the content, before its close

    // Unsaved modifications, also a value being typed
    Close_Requested = false; // Nothing runs any more
    if (!Action_Begin() || !Close(All(), true))
    {
        Event->ignore();
        QMetaObject::invokeMethod(this, [this]() { Analyses_End(); Metadata_Analyze(); }, Qt::QueuedConnection); // The analyses may have been stopped for this close
        return;
    }
    Analyses_Drop(); // Nothing is lost
    Analyses_Count = 0; // No message after the end of the window
    Analyses_Errors = 0;
    View_Refresh();
    if (Summary_Window)
        delete Summary_Window; // The program ends with the last window
    if (History_Window)
        delete History_Window;
    qDeleteAll(findChildren<QDialog*>(QStringLiteral("Errors"), Qt::FindDirectChildrenOnly));
    Event->accept();
}

//---------------------------------------------------------------------------
void GUI_Main::resizeEvent(QResizeEvent* Event)
{
    QMainWindow::resizeEvent(Event);

    Status_Update();
}

//***************************************************************************
// Paths
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_Main::Path_Key(const QString& Path, bool IsDirectory, path_cache* Cache)
{
    // A directory is named as the system names it, so that links, other spellings and other ways to it give the same key.
    // A file is its name in its directory: its directory is asked once for all its files
    path_cache Local;
    path_cache& Known = Cache ? *Cache : Local;
    const QFileInfo Info(QDir::cleanPath(QFileInfo(Path).absoluteFilePath()));
    QString Key;
    if (IsDirectory || Info.fileName().isEmpty())
        Key = Directory_Key(Info.filePath(), Known);
    else
    {
        Key = Path_Add(Directory_Key(Info.absolutePath(), Known), Info.fileName());
        #if defined(Q_OS_WIN)
            // It may be the short name of the file
            if (Info.fileName().contains(QLatin1Char('~')))
            {
                const QString Name = Directory_System(Info.filePath());
                if (!Name.isEmpty())
                    Key = Name;
            }
        #endif
    }
    return Name_Fold(Key);
}

//---------------------------------------------------------------------------
QString GUI_Main::Path_Key_Parent(const QString& Key)
{
    const auto Pos = Key.lastIndexOf(QLatin1Char('/'), -2);
    if (Pos < 0)
        return QString();
    return !Pos || Key.at(Pos - 1) == QLatin1Char(':') ? Key.left(Pos + 1) : Key.left(Pos); // The separator is a part of the name of a root
}

//***************************************************************************
// Actions
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Open(const QStringList& Paths)
{
    Open(Paths, 0);
}

//---------------------------------------------------------------------------
void GUI_Main::Open(const QStringList& Paths, int NotLocal)
{
    // While an operation is running the analysis is added to the current batch
    const bool Busy = IsBusy();
    if (!Busy && !Action_Begin())
        return; // A value being typed is not valid, the views are not filled again

    // What is asked: each directory is a package, all the files together are one package.
    // With many files nothing is searched in a list: the count of files of a sequence has no limit
    struct item
    {
        QString                 Name;
        QString                 Key;
        bool                    IsOpened = false;
    };
    std::vector<item> Directories, Files_New;
    path_cache Cache;
    QSet<QString> Keys;
    QString First;
    const QHash<QString, bool> Kinds = Paths_Kinds(Paths);
    for (const QString& Path : Paths)
    {
        if (Path.isEmpty())
            continue;
        QFileInfo Info(Path);
        #if defined(Q_OS_WIN)
            // A shortcut is opened as what it points to
            if (Path.endsWith(QLatin1String(".lnk"), Qt::CaseInsensitive) && Info.isShortcut() && !Info.symLinkTarget().isEmpty())
                Info.setFile(Info.symLinkTarget());
        #endif
        const auto Kind = Kinds.constFind(Name_Fold(Info.absoluteFilePath()));
        const bool IsDirectory = Kind != Kinds.constEnd() ? Kind.value() : Info.isDir();
        item Item;
        Item.Name = QDir::toNativeSeparators(QDir::cleanPath(Info.absoluteFilePath())); // Never a relative name: the library would take a name starting with - for an option
        Item.Key = Path_Key(Item.Name, IsDirectory, &Cache);
        if (First.isEmpty())
            First = Item.Name;
        if (Keys.contains(Item.Key))
            continue;
        Keys.insert(Item.Key);
        (IsDirectory ? Directories : Files_New).push_back(Item);
    }
    if (!First.isEmpty())
        Options.Directory_Set(QFileInfo(First).absolutePath());

    // What is open: the files, the directories, and the directories which hold them
    QSet<QString> Open_Files;
    QHash<QString, QString> Open_Directories, Open_Parents; // Name of the package, by key
    const auto Parents_Add = [&Open_Parents](const QString& Key, const QString& Package)
    {
        for (QString Parent = Path_Key_Parent(Key); !Parent.isEmpty() && !Open_Parents.contains(Parent); Parent = Path_Key_Parent(Parent))
            Open_Parents.insert(Parent, Package);
    };
    for (const gui_package& Package : Packages)
    {
        const QString Name = Package.Name();
        for (const QString& Input : Package.Inputs)
        {
            const QString Key = Path_Key(Input, Package.IsDirectory, &Cache);
            if (Package.IsDirectory)
                Open_Directories.insert(Key, Name);
            else
                Open_Files.insert(Key);
            Parents_Add(Key, Name);
        }
    }
    QHash<QString, QString> Inside_Known; // Name of the open directory which holds a directory, by key; empty if none
    const auto Inside = [&Open_Directories, &Inside_Known](const QString& Key)
    {
        const QString Directory = Path_Key_Parent(Key);
        const auto Known = Inside_Known.constFind(Directory);
        if (Known != Inside_Known.constEnd())
            return Known.value();
        QString Package;
        for (QString Parent = Directory; !Parent.isEmpty() && Package.isEmpty(); Parent = Path_Key_Parent(Parent))
            Package = Open_Directories.value(Parent);
        Inside_Known.insert(Directory, Package);
        return Package;
    };

    // The same content is not opened twice: not what is open or in a directory which is open, not a directory which holds something open.
    // The directories first, the ones which hold other ones before them: what they hold is then not opened
    enum reason
    {
        Reason_Open,
        Reason_Inside,
        Reason_Holds,
    };
    QStringList Refused;
    size_t Refused_Count = 0;
    const auto Refuse = [this, &Refused, &Refused_Count](reason Reason, const QString& Path, const QString& Package)
    {
        // The first one is named, the other ones are counted
        if (Refused_Count++)
            return;
        const QString Name = Path_Name(Path);
        switch (Reason)
        {
            case Reason_Open    : Refused.push_back(Package.isEmpty() || Package == Name ? tr("%1 is already open").arg(Name) : tr("%1 is already open, as %2").arg(Name, Package)); break; // Another way to the same directory
            case Reason_Inside  : Refused.push_back(tr("%1 is already open, in %2").arg(Name, Package)); break;
            case Reason_Holds   : Refused.push_back(tr("%1 is not opened: %2, which is open, is in it").arg(Name, Package)); break;
        }
    };
    std::vector<item*> Sorted;
    for (item& Directory : Directories)
        Sorted.push_back(&Directory);
    std::stable_sort(Sorted.begin(), Sorted.end(), [](const item* Left, const item* Right) { return Left->Key.size() < Right->Key.size(); });
    for (item* Directory : Sorted)
    {
        if (Open_Directories.contains(Directory->Key))
            Refuse(Reason_Open, Directory->Name, Open_Directories.value(Directory->Key));
        else if (!Inside(Directory->Key).isEmpty())
            Refuse(Reason_Inside, Directory->Name, Inside(Directory->Key));
        else if (Open_Parents.contains(Directory->Key))
            Refuse(Reason_Holds, Directory->Name, Open_Parents.value(Directory->Key));
        else
        {
            Directory->IsOpened = true;
            Open_Directories.insert(Directory->Key, Path_Name(Directory->Name));
            Parents_Add(Directory->Key, Path_Name(Directory->Name));
            Inside_Known.clear();
        }
    }

    // Packages, in the order they were asked
    std::vector<size_t> Added;
    for (const item& Directory : Directories)
    {
        if (!Directory.IsOpened)
            continue;
        gui_package Package;
        Package.Id = ++Packages_LastId;
        Package.Inputs.push_back(Directory.Name);
        Package.IsDirectory = true;
        Package.Status = tr("Not analyzed");
        Packages.push_back(Package);
        Added.push_back(Packages.size() - 1);
    }
    QStringList FileNames;
    for (const item& File : Files_New)
    {
        if (Open_Files.contains(File.Key))
            Refuse(Reason_Open, File.Name, QString());
        else if (!Inside(File.Key).isEmpty())
            Refuse(Reason_Inside, File.Name, Inside(File.Key));
        else
            FileNames.push_back(File.Name);
    }
    if (!FileNames.isEmpty())
    {
        gui_package Package;
        Package.Id = ++Packages_LastId;
        Package.Inputs = FileNames;
        Package.Status = tr("Not analyzed");
        Packages.push_back(Package);
        Added.push_back(Packages.size() - 1);
    }

    // What is not opened is said: now, or with the result of the operations
    if (Refused_Count > 1)
        Refused.push_back(Refused_Count == 2 ? tr("1 other item is not opened either") : tr("%1 other items are not opened either").arg(Refused_Count - 1));
    if (NotLocal)
        Refused.push_back(NotLocal == 1 ? tr("1 dropped item is not a local file") : tr("%1 dropped items are not local files").arg(NotLocal));
    const QString Note = Refused.join(QStringLiteral("; "));
    if (Added.empty() && !Busy)
    {
        if (!Note.isEmpty())
            Status_Set(Note);
        return;
    }

    // Packages, each one with its analysis
    if (!Added.empty())
    {
        Files->Filter_Clear(); // They are shown
        View_Refresh(); // Listed at once
    }
    Operations_Begin(tr("opening"), tr("Opening finished"));
    if (!Note.isEmpty())
        Operations_Note = Operations_Note.isEmpty() ? Note : (Operations_Note + QStringLiteral("; ") + Note);
    operation Operation;
    Operation.Kind = operation::Analyze;
    Operation.FirstLast = true; // Quick, also on network storage
    for (const size_t Pos : Added)
    {
        Operation.Package = Pos;
        Operations_Add(Operation);
    }
    Operations_Start();
}

//---------------------------------------------------------------------------
void GUI_Main::Menu_Update()
{
    // Everything which changes the content or uses the library waits for the end of the operations.
    // An action which can not be used says why
    const bool Busy = IsBusy() || Close_Requested; // Nothing new while the window waits for its end
    const QString Running = Close_Requested ? tr("Not available while the window is closing") : tr("Not available while an operation runs");
    const QString Nothing = Busy ? Running : tr("No package is open");

    // File
    Menu_Enable(Menu_File_Open_Files, !Busy, Running);
    Menu_Enable(Menu_File_Open_Directory, !Busy, Running);
    const std::vector<size_t> List = Selected(false);
    if (List.empty())
        Menu_File_Close_Files->setText(tr("C&lose"));
    else if (List.size() == 1)
        Menu_File_Close_Files->setText(tr("C&lose %1").arg(Menu_Text(Packages[List.front()].Name())));
    else
        Menu_File_Close_Files->setText(tr("C&lose %1 packages").arg(List.size()));
    const auto CanClose = [this](const std::vector<size_t>& Concerned) { return std::any_of(Concerned.begin(), Concerned.end(), [this](size_t Pos) { return !IsEncoding(Pos) && !IsSaving(Pos); }); }; // An analysis is stopped
    const auto NoClose = [](size_t Count) { return Count == 1 ? tr("The package is in the queue, or it is being saved") : tr("The packages are in the queue, or they are being saved"); };
    Menu_Enable(Menu_File_Close_Files, !Busy && CanClose(List), Busy || Packages.empty() ? Nothing : List.empty() ? tr("Select a package in the Files view to close it") : NoClose(List.size()));
    Menu_Enable(Menu_File_Close_All, !Busy && CanClose(All()), Busy || Packages.empty() ? Nothing : NoClose(Packages.size()));
    size_t Modified = 0;
    for (const gui_package& Package : Packages)
        Modified += Package.Modified_Count();
    const size_t Saveable = Modified_Count(Idle(All())); // Not the fields of the packages in the queue, saved or analyzed
    Menu_File_Save_All->setText(Saveable ? tr("&Save modified metadata (%1)").arg(Saveable) : tr("&Save modified metadata"));
    Menu_Enable(Menu_File_Save_All, !Busy && (Saveable != 0 || Metadata->Editor_IsTyped()), Busy ? Running : (Modified ? tr("The packages with modified metadata are in the queue, or they are being saved or analyzed")
                                                                                       : tr("No modified metadata to save (values are edited in the Metadata view)")));

    // Actions
    const std::vector<size_t> Uncompressed = Selection_Encode();
    const bool HasCompressed = !Selection_Decode().empty();
    const std::vector<size_t> Concerned = Selected(true);
    const bool CanAnalyze = !Idle(Concerned).empty();
    const bool IsTaken = !Concerned.empty() && !CanAnalyze;
    const QString Taken = Concerned.size() == 1 ? tr("The package is in the queue, or it is being saved or analyzed") : tr("The packages are in the queue, or they are being saved or analyzed");
    const QString Hidden = tr("The filter hides all the packages");
    const bool IsUnknown = !Concerned.empty() && std::all_of(Concerned.begin(), Concerned.end(), [this](size_t Pos) { return Packages[Pos].Kind == gui_package::Kind_Unknown; });
    const QString Unknown = Concerned.size() == 1 ? tr("The package is not analyzed: use Actions > Analyze again") : tr("The packages are not analyzed: use Actions > Analyze again");
    const bool IsRefused = Concerned.size() == 1 && Packages[Concerned.front()].Kind == gui_package::Kind_Uncompressed && !IsEncodable(Packages[Concerned.front()]);
    const bool IsAllShown = Concerned.size() == Packages.size();
    const bool IsEncodeQueued = Uncompressed.empty() && std::any_of(Concerned.begin(), Concerned.end(), [this](size_t Pos) { return IsEncodable(Packages[Pos]) && IsBusy(Pos); });
    const bool IsQueued = !HasCompressed && std::any_of(Concerned.begin(), Concerned.end(), [this](size_t Pos) { return IsDecodable(Packages[Pos]) && IsBusy(Pos); });
    const QString NoEncode = Busy || Packages.empty() ? Nothing : Concerned.empty() ? Hidden : IsTaken ? Taken : IsUnknown ? Unknown : IsRefused ? tr("The package can not be encoded: its status in the Files view says why") : IsEncodeQueued ? tr("The package to encode is in the queue, or it is being saved or analyzed") : (List.empty() ? (IsAllShown ? tr("No package to encode") : tr("No package to encode is shown")) : tr("No package to encode in the selection"));
    const QString NoMatroska = Busy || Packages.empty() ? Nothing : Concerned.empty() ? Hidden : IsTaken ? Taken : IsUnknown ? Unknown : IsQueued ? tr("The Matroska file is in the queue, or it is being saved or analyzed") : (List.empty() ? (IsAllShown ? tr("No Matroska file created by RAWcooked is open") : tr("No Matroska file created by RAWcooked is shown")) : tr("No Matroska file created by RAWcooked in the selection"));
    Menu_Enable(Menu_Actions_Encode, !Busy && !Uncompressed.empty(), NoEncode);
    Menu_Enable(Menu_Actions_Decode, !Busy && HasCompressed, NoMatroska);
    Menu_Enable(Menu_Actions_Decode_To, !Busy && HasCompressed, NoMatroska);
    Menu_Enable(Menu_Actions_Check, !Busy && HasCompressed, NoMatroska);
    Menu_Enable(Menu_Actions_Check_Originals, !Busy && HasCompressed, NoMatroska);
    Menu_Enable(Menu_Actions_Analyze, !Busy && CanAnalyze, Busy || Packages.empty() ? Nothing : IsTaken ? Taken : Hidden);
    Menu_Enable(Menu_Actions_Command, !Busy && Uncompressed.size() == 1, !Busy && Uncompressed.size() > 1 ? tr("Select one package: the FFmpeg command is the one of a package") : NoEncode);

    // Queue
    const bool CanQueue = std::any_of(Encodings.begin(), Encodings.end(), [](const encoding& Encoding) { return !Encoding.Worker || !Encoding.Worker->IsCanceled(); });
    const QString NoQueue = Encodings.empty() ? tr("The queue is empty: no encoding, decoding, check or report runs or waits") : tr("The operations of the queue are being canceled");
    Menu_Actions_Queue_Pause->setText(Queue_IsPaused() ? tr("&Resume the queue") : tr("&Pause the queue"));
    Menu_Enable(Menu_Actions_Queue_Pause, CanQueue, NoQueue);
    Menu_Enable(Menu_Actions_Queue_Cancel, CanQueue, NoQueue);
    for (size_t i = 0; i < Menu_Actions_Queue_After_List.size(); i++)
    {
        Menu_Actions_Queue_After_List[i]->setChecked(i == (size_t)After);
        Menu_Enable(Menu_Actions_Queue_After_List[i], !Close_Requested, Running); // It would be forgotten
    }
    Menu_Enable(Menu_Actions_Summary, !Summary.empty() || !Summary_Last.empty(), tr("No encoding, decoding, check or report has ended"));
    Menu_Enable(Menu_Actions_History, QFileInfo::exists(GUI_History::FileName()), History_Empty_Text());

    // View
    Menu_Enable(Menu_View_Filter, !Packages.empty(), Nothing);

    // Reports: a file about the files of a package
    const std::vector<size_t> Analyzable = Selection(gui_package::Kind_Uncompressed);
    const bool IsReportQueued = Analyzable.empty() && std::any_of(Concerned.begin(), Concerned.end(), [this](size_t Pos) { return Packages[Pos].Kind == gui_package::Kind_Uncompressed && IsBusy(Pos); });
    const QString NoReport = Busy || Packages.empty() ? Nothing : Concerned.empty() ? Hidden : IsTaken ? Taken : IsUnknown ? Unknown : IsReportQueued ? tr("The package with files to analyze is in the queue, or it is being saved or analyzed") : (Analyzable.size() > 1 ? tr("Select one package: a report is about the files of a package") : (List.empty() ? (IsAllShown ? tr("No package with files to analyze") : tr("No package with files to analyze is shown")) : tr("No package with files to analyze in the selection")));
    for (size_t i = 0; i < Menu_Reports_List.size(); i++)
    {
        if (i == operation::Report_FrameMd5 && Analyzable.size() == 1 && Uncompressed.empty())
            Menu_Enable(Menu_Reports_List[i], false, Busy ? Running : tr("The checksums are computed by FFmpeg: not available for a package which can not be encoded")); // FFmpeg may not read it
        else if (i == operation::Report_FrameMd5 && Analyzable.size() == 1 && !IsFrameMd5Possible(Packages[Analyzable.front()]))
            Menu_Enable(Menu_Reports_List[i], false, Busy ? Running : tr("The checksums are computed by FFmpeg: not available for DPX files whose offsets to the image data are not the same"));
        else if (i == operation::Report_Rules && Analyzable.size() == 1 && !Options.RuleSets())
            Menu_Enable(Menu_Reports_List[i], false, Busy ? Running : tr("No rule set is active (%1 > Rules)").arg(GUI_Options::Preferences_Path())); // The library would take all of them
        else
            Menu_Enable(Menu_Reports_List[i], !Busy && Analyzable.size() == 1, NoReport); // For the frame checksums, a package which can not be encoded is above
    }

    // Options, Help
    Menu_Enable(Menu_Options_Preferences, !Busy, Running);
    for (QAction* Action : Menu_Options_Temporary_Rules_List)
        Menu_Enable(Action, !Busy, Running);
    for (size_t i = 0; i < Menu_Options_Temporary_Rules_Exceptions.size(); i++)
        if (QAction* Action = Menu_Options_Temporary_Rules_Exceptions[i])
            Menu_Enable(Action, !Busy && (Options.RuleSets() & (1 << GUI_Options::RuleException_RuleSet((int)i))), Busy ? Running : tr("The rule set of this exception is not active"));
    Menu_Enable(Menu_Options_License, !Busy, Running);
    Menu_Enable(Menu_Help_Help, !Busy, Running);
    Menu_Enable(Menu_Help_About, !Busy, Running);

    // Status bar
    const size_t Shown = Files->Shown().size();
    Status_Counts->setText((Shown != Packages.size() ? (Packages.size() == 1 ? tr("%1 of 1 package shown").arg(Shown) : tr("%1 of %2 packages shown").arg(Shown).arg(Packages.size())) : (Packages.size() == 1 ? tr("1 package") : tr("%1 packages").arg(Packages.size())))
                         + QStringLiteral(", ")
                         + (Modified == 1 ? tr("1 modified field") : tr("%1 modified fields").arg(Modified)));
    Status_Update();
    Metadata->Help_Update(); // It says if the values can be edited
}

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::All() const
{
    std::vector<size_t> List(Packages.size());
    for (size_t Pos = 0; Pos < List.size(); Pos++)
        List[Pos] = Pos;
    return List;
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::Selected(bool AllIfNone) const
{
    std::vector<size_t> List = Files->Selection();
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return Pos >= Packages.size(); }), List.end()); // The view may show a previous content
    std::sort(List.begin(), List.end());
    List.erase(std::unique(List.begin(), List.end()), List.end());
    if (List.empty() && AllIfNone)
        return Files->Shown(); // Not the ones which the filter hides
    return List;
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::Selection(gui_package::kind Kind) const
{
    std::vector<size_t> List = Idle(Selected(true));
    List.erase(std::remove_if(List.begin(), List.end(), [this, Kind](size_t Pos) { return Packages[Pos].Kind != Kind; }), List.end());
    return List;
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::Selection_Encode() const
{
    std::vector<size_t> List = Selection(gui_package::Kind_Uncompressed);
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return !IsEncodable(Packages[Pos]); }), List.end());
    return List;
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::Selection_Decode() const
{
    std::vector<size_t> List = Selection(gui_package::Kind_Compressed);
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return !IsDecodable(Packages[Pos]); }), List.end());
    return List;
}

//---------------------------------------------------------------------------
bool GUI_Main::IsEncodable(const gui_package& Package)
{
    // Content which the library refuses to encode, or nothing to encode
    return Package.Kind == gui_package::Kind_Uncompressed && !Package.IsNotEncodable && !Package.Tracks.empty();
}

//---------------------------------------------------------------------------
bool GUI_Main::IsFrameMd5Possible(const gui_package& Package)
{
    // FFmpeg must be able to read the package. DPX content encoded only with the full check: the library refuses it for the checksums alone
    return IsEncodable(Package) && std::none_of(Package.Tracks.begin(), Package.Tracks.end(), [](const gui_track& Track) { return Track.NeedsCheck && Track.Flavor.startsWith(QLatin1String("DPX/")); });
}

//---------------------------------------------------------------------------
bool GUI_Main::IsDecodable(const gui_package& Package)
{
    // A Matroska file not made by RAWcooked can not be decoded to the original files
    if (Package.Kind != gui_package::Kind_Compressed)
        return false;
    for (const gui_compressed& Compressed : Package.Compressed)
        if (Compressed.HasReversibilityData)
            return true;
    return Package.Compressed.empty(); // Not known
}

//---------------------------------------------------------------------------
QStringList GUI_Main::Decodable_Files(const gui_package& Package)
{
    // The library finds the files of a directory, but fails on the ones not created by RAWcooked: then they are given one by one
    QStringList List;
    const bool IsAll = std::all_of(Package.Compressed.begin(), Package.Compressed.end(), [](const gui_compressed& Compressed) { return Compressed.HasReversibilityData; });
    if (Package.IsDirectory && IsAll)
        return List;
    const QDir Directory(Package.IsDirectory ? Package.Inputs.value(0) : QString());
    for (const gui_compressed& Compressed : Package.Compressed)
        if (Compressed.HasReversibilityData)
            List += QDir::toNativeSeparators(Package.IsDirectory ? Directory.absoluteFilePath(Compressed.FileName) : Compressed.FileName);
    return List;
}

//---------------------------------------------------------------------------
size_t GUI_Main::Modified_Count(const std::vector<size_t>& List) const
{
    size_t Count = 0;
    for (const size_t Pos : List)
        if (Pos < Packages.size())
            Count += Packages[Pos].Modified_Count();
    return Count;
}

//---------------------------------------------------------------------------
bool GUI_Main::Modified_Lose(const std::vector<size_t>& List, const QString& Consequence, const QString& Accept)
{
    const size_t Count = Modified_Count(List);
    if (!Count)
        return true;
    return Message_Ask(QMessageBox::Warning,
                       Count == 1 ? tr("1 modified field is not saved.") : tr("%1 modified fields are not saved.").arg(Count),
                       Consequence,
                       QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel,
                       { { QMessageBox::Yes, Accept } }) == QMessageBox::Yes;
}

//---------------------------------------------------------------------------
bool GUI_Main::Action_Begin()
{
    if (IsBusy() || Close_Requested)
        return false;

    // A value being edited is taken as if its editing was finished; a value which is not valid stays in its editor, which says why
    if (!Metadata->Editor_Close())
    {
        View_Refresh(View_Metadata);
        return false;
    }

    return !IsBusy() && !Close_Requested;
}

//---------------------------------------------------------------------------
QMessageBox* GUI_Main::Message_Create(QWidget* Parent, QMessageBox::Icon Icon, const QString& Text, QMessageBox::StandardButtons Buttons, QMessageBox::StandardButton Default, const button_texts& Texts) const
{
    QMessageBox* Box = new QMessageBox(Icon, QStringLiteral("RAWcooked"), Text, Buttons, Parent);
    Box->setTextFormat(Qt::PlainText); // Names of files are not rich text
    for (const std::pair<QMessageBox::StandardButton, QString>& Item : Texts)
        if (QAbstractButton* Button = Box->button(Item.first))
            Button->setText(Item.second); // A verb says what the button does
    Box->setDefaultButton(Default);
    Box->setEscapeButton(Buttons.testFlag(QMessageBox::Cancel) ? QMessageBox::Cancel : Default); // Never the answer which changes something
    Box->setWindowIcon(windowIcon());
    return Box;
}

//---------------------------------------------------------------------------
QMessageBox::StandardButton GUI_Main::Message_Ask(QMessageBox::Icon Icon, const QString& Text, const QString& Informative, QMessageBox::StandardButtons Buttons, QMessageBox::StandardButton Default, const button_texts& Texts)
{
    const QPointer<QMessageBox> Box = Message_Create(this, Icon, Text, Buttons, Default, Texts);
    Box->setInformativeText(Informative);
    const QMessageBox::StandardButton Answer = (QMessageBox::StandardButton)Box->exec();
    delete Box;
    return Answer;
}

//---------------------------------------------------------------------------
bool GUI_Main::Close(const std::vector<size_t>& List_All, bool IsWindow)
{
    // Not while an operation runs: its results are for a package at a given place in the list
    if (IsBusy())
        return false;

    // Not the packages in the queue or being saved: they stay until the end of their operation. An analysis is stopped
    std::vector<size_t> List = List_All;
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return IsEncoding(Pos) || IsSaving(Pos); }), List.end());
    if (List.size() != List_All.size())
    {
        const bool HasSaves = std::any_of(List_All.begin(), List_All.end(), [this](size_t Pos) { return IsSaving(Pos); });
        if (List.empty())
        {
            if (List_All.size() == 1)
                Status_Set((HasSaves ? tr("%1 is not closed: its metadata is being saved") : tr("%1 is not closed: it is in the queue")).arg(Packages[List_All.front()].Name()));
            else
                Status_Set(HasSaves ? tr("The packages are not closed: they are in the queue or being saved") : tr("The packages are not closed: they are in the queue"));
            return false;
        }
        Status_Set(HasSaves ? tr("Packages in the queue or being saved are not closed") : tr("Packages in the queue are not closed"));
    }

    // Unsaved modifications
    size_t Modified = 0;
    QString Name;
    for (const size_t Pos : List)
        if (Pos < Packages.size() && Packages[Pos].IsModified() && !IsDiscarded(Pos)) // Else the user already accepted to lose them
        {
            Modified++;
            Name = Packages[Pos].Name();
        }
    if (Modified)
    {
        switch (Message_Ask(QMessageBox::Warning,
                            Modified == 1 ? tr("%1 has been modified.").arg(Name) : tr("%1 packages have been modified.").arg(Modified),
                            tr("Do you want to save your changes?"),
                            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save))
        {
            case QMessageBox::Save      : // Closed when the files are written, if they are
                                          Save(List);
                                          if (!Saves.empty())
                                          {
                                              // With the ones of a previous close which still waits for its saves
                                              for (const size_t Pos : List)
                                                  if (Pos < Packages.size() && std::find(Close_Saved.begin(), Close_Saved.end(), Packages[Pos].Id) == Close_Saved.end())
                                                      Close_Saved.push_back(Packages[Pos].Id);
                                              Close_Saved_Window = Close_Saved_Window || IsWindow;
                                              if (Close_Saved_Window)
                                                  Status_Set(tr("Save started, the window is closed when the metadata is saved"));
                                              else
                                                  Status_Set(List.size() == 1 ? tr("Save started, %1 is closed when its metadata is saved").arg(Name) : tr("Save started, the packages are closed when their metadata is saved"));
                                              Title_Update();
                                          }
                                          else if (std::any_of(List.begin(), List.end(), [this](size_t Pos) { return Pos < Packages.size() && Packages[Pos].IsModified() && IsAnalyzing(Pos); }))
                                              Status_Set(tr("Not saved, the analysis is still being canceled: try again"));
                                          return false;
            case QMessageBox::Discard   : break;
            default                     : return false;
        }
        if (IsBusy())
            return false;
    }

    // Removed from the list, last first
    std::vector<size_t> Sorted(List);
    std::sort(Sorted.begin(), Sorted.end());
    Sorted.erase(std::unique(Sorted.begin(), Sorted.end()), Sorted.end());
    if (!Sorted.empty())
    {
        Files->clearSelection(); // The selection is by place in the list
        if (List.size() == List_All.size())
            Status_Set(QString()); // It may be about a package which is closed
    }
    for (auto Pos = Sorted.rbegin(); Pos != Sorted.rend(); ++Pos)
        if (*Pos < Packages.size())
            Packages.erase(Packages.begin() + (std::vector<gui_package>::difference_type)*Pos);
    Analyses_Start(); // Without the ones of these packages
    return true;
}

//---------------------------------------------------------------------------
void GUI_Main::Save(const std::vector<size_t>& List)
{
    if (IsBusy())
        return;

    // A new series: the messages about the previous one were shown
    if (Saves.empty() && !Saves_Pending)
    {
        Saves_Count = 0;
        Saves_Errors = 0;
        Saves_Failed = 0;
        Saves_Canceled = 0;
        Saves_ErrorText.clear();
        Saves_Hints.clear();
        Close_Saved.clear();
        Close_Saved_Window = false;
        Title_Update();
    }

    // In the background, as the encodings: the window stays usable, the packages being saved can not be changed
    size_t Added = 0;
    for (const size_t Pos : Idle(List))
    {
        if (Pos >= Packages.size() || !Packages[Pos].IsModified())
            continue;

        // The modified fields of each track, in its files
        save Item;
        Item.Id = Packages[Pos].Id;
        operation Operation;
        Operation.Package = Pos;
        Operation.Kind = operation::Edit;
        for (Operation.Track = 0; Operation.Track < Packages[Pos].Tracks.size(); Operation.Track++)
            if (Packages[Pos].Tracks[Operation.Track].IsModified())
            {
                Item.Next.push_back(Operation);
                const gui_track& Track = Packages[Pos].Tracks[Operation.Track];
                Item.Files_Total += Track.FileCount;
                Item.Changes += (Track.FileCount == 1 ? tr("%1 (1 file):").arg(Track.Name) : tr("%1 (%2 files):").arg(Track.Name, QString::number(Track.FileCount))) + QLatin1Char('\n');
                for (const gui_field& Field : Track.Fields)
                    if (Field.IsModified)
                    {
                        gui_field Before = Field;
                        Before.IsModified = false;
                        Item.Changes += QStringLiteral("- %1: %2 => %3\n").arg(Field.Name, Before.Display(), Field.Display());
                    }
            }

        // Then the values are read back from the files
        Operation.Kind = operation::Analyze;
        Operation.Track = 0;
        Operation.Modified_Keep = true;
        Operation.FirstLast = true; // The edit read all the files, it reports the files whose edit failed
        Item.Next.push_back(Operation);
        Saves.push_back(Item);
        Added++;
    }
    if (!Added)
        return;

    Analyses_Start(); // Without the ones of these packages
    Saves_Start();
    const size_t Queued = (size_t)std::count_if(Saves.begin(), Saves.end(), [](const save& Item) { return !Item.Worker; });
    if (Queued)
        Status_Set(Queued == 1 ? tr("1 save waits for the end of another one") : tr("%1 saves wait for the end of other ones").arg(Queued));
    else if (!Saves.empty())
        Status_Set(tr("Save started"));
    Files->Refresh();
    Menu_Update();
}

//***************************************************************************
// Operations
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Operations_Begin(const QString& Name, const QString& Message)
{
    if (Operations_Count)
        return;
    Operations_Name = Name;
    Operations_Message = Message;
}

//---------------------------------------------------------------------------
void GUI_Main::Operations_Add(const operation& Operation)
{
    Operations.push_back(Operation);
    Operations_Count++;
}

//---------------------------------------------------------------------------
QString GUI_Main::Operation_Title(const operation& Operation) const
{
    QString Name;
    if (Operation.Package < Packages.size())
    {
        const gui_package& Package = Packages[Operation.Package];
        Name = Package.Name();
        if (Operation.Kind == operation::Edit && Package.Tracks.size() > 1 && Operation.Track < Package.Tracks.size())
            Name += QStringLiteral(" / ") + Package.Tracks[Operation.Track].Name;
        if (Operation.Kind == operation::Check && Operation.Parts > 1 && Operation.Inputs.size() == 1)
            Name = QFileInfo(Operation.Inputs.first()).fileName(); // A file of the package
    }
    switch (Operation.Kind)
    {
        case operation::Analyze : return tr("Analyzing %1").arg(Name);
        case operation::Edit    : return tr("Saving the metadata of %1").arg(Name);
        case operation::Encode  : return tr("Encoding %1").arg(Name);
        case operation::Decode  : return tr("Decoding %1").arg(Name);
        case operation::Check   : return Operation.Output.isEmpty() ? tr("Checking %1").arg(Name) : tr("Checking %1 against the original files").arg(Name);
        case operation::Command : return tr("Preparing the FFmpeg command for %1").arg(Name);
        case operation::Report  : return tr("Writing the report about %1").arg(Name);
    }
    return Name;
}

//---------------------------------------------------------------------------
QStringList GUI_Main::Operation_Arguments(const operation& Operation) const
{
    // One action per run: the library has the encoding and the decoding on by default
    const gui_package& Package = Packages[Operation.Package];
    const QStringList& Inputs = Operation.Inputs.isEmpty() ? Package.Inputs : Operation.Inputs;
    QStringList Arguments;
    switch (Operation.Kind)
    {
        case operation::Analyze :
            // As for an encoding, nothing is written; else only what the content is
            Arguments = Options.Arguments(Operation_Analyze);
            Arguments << QStringLiteral("--info");
            if (!Operation.InfoOnly)
                Arguments << QStringLiteral("--encode");
            if (!Package.IsDirectory)
                Arguments << QStringLiteral("--file");
            Arguments << Inputs;
            break;
        case operation::Edit :
            Arguments = Options.Arguments(Operation_Edit);
            for (const gui_field& Field : Package.Tracks[Operation.Track].Fields)
                if (Field.IsModified)
                    Arguments << QStringLiteral("--edit") << Field.Name + QLatin1Char('=') + Field.NewValue;
            if (!Package.IsDirectory)
                Arguments << QStringLiteral("--file");
            Arguments << Inputs;
            break;
        case operation::Encode :
        case operation::Command :
        {
            Arguments = Options.Arguments(Operation_Encode);
            Arguments << Operation.MoreArguments;
            if (Operation.Kind == operation::Command)
            {
                // Nothing is done: the log file stays the one of the last operation
                for (int Pos; (Pos = (int)Arguments.indexOf(QStringLiteral("--log-name"))) >= 0;)
                    Arguments.erase(Arguments.begin() + Pos, Arguments.begin() + qMin(Pos + 2, (int)Arguments.size()));
                Arguments << QStringLiteral("--display-command");
            }
            Arguments << QStringLiteral("--no-decode") << QStringLiteral("--encode"); // The Matroska files of the package are not decoded
            const QStringList MoreOutputOptions = QProcess::splitCommand(Options.Value(QStringLiteral("MoreOutputOptions")));
            if (MoreOutputOptions.isEmpty())
            {
                if (!Package.IsDirectory)
                    Arguments << QStringLiteral("--file");
                Arguments << Inputs;
                Arguments << QStringLiteral("-o") << Operation.Output;
            }
            else
            {
                // Form of the command line of the encoder: what follows the output file is for the encoder
                if (!Package.IsDirectory)
                    Arguments << QStringLiteral("--file");
                for (const QString& Input : Inputs)
                    Arguments << QStringLiteral("-i") << Input;
                Arguments << Operation.Output;
                for (QString Option : MoreOutputOptions)
                {
                    // The library puts these arguments as they are in the command of the encoder: the quotes an argument needs there are part of it
                    if (Option.contains(QLatin1Char(' ')) || Option.contains(QLatin1Char('\t')) || Option.contains(QLatin1Char('"')))
                        Option = QLatin1Char('"') + Option.replace(QLatin1Char('"'), QLatin1String("\"\"\"")) + QLatin1Char('"');
                    Arguments << Option;
                }
            }
            break;
        }
        case operation::Decode :
            Arguments = Options.Arguments(Operation_Decode);
            Arguments << QStringLiteral("--no-encode") << QStringLiteral("--decode");
            if (!Package.IsDirectory || !Operation.Inputs.isEmpty()) // Also files of a directory
                Arguments << QStringLiteral("--file");
            Arguments << Inputs;
            if (!Operation.Output.isEmpty())
                Arguments << QStringLiteral("-o") << Operation.Output;
            break;
        case operation::Check :
            Arguments = Options.Arguments(Operation_Check);
            Arguments << QStringLiteral("--no-encode") << QStringLiteral("--check");
            if (!Package.IsDirectory || !Operation.Inputs.isEmpty())
                Arguments << QStringLiteral("--file");
            Arguments << Inputs;
            if (!Operation.Output.isEmpty())
                Arguments << QStringLiteral("-o") << Operation.Output; // The original files, compared with the decoded ones
            break;
        case operation::Report :
            // An analysis, as the one which opens the package, with the option of the report
            Arguments = Options.Arguments(Operation_Analyze);
            if (Operation.Which == operation::Report_FrameMd5)
            {
                // Not only an analysis: FFmpeg then reads the content for the checksums, without encoding
                if (Options.Arguments(Operation_Encode).contains(QStringLiteral("--framemd5-an")))
                    Arguments << QStringLiteral("--framemd5-an"); // Same content as the file written during an encoding
                const QString BinName = Options.Program_FileName();
                if (!BinName.isEmpty())
                    Arguments << QStringLiteral("--bin-name") << BinName; // The FFmpeg program of the encodings
                Arguments << QStringLiteral("--framemd5-name") << Operation.Output;
                Arguments << QStringLiteral("--no-decode") << QStringLiteral("--no-encode");
                if (!Package.IsDirectory)
                    Arguments << QStringLiteral("--file");
                Arguments << Inputs;
                break;
            }
            switch (Operation.Which)
            {
                case operation::Report_Rules :
                    // About the rule sets which are shown
                    for (int RuleSet = 0, RuleSets = Options.RuleSets(); RuleSet < GUI_Job::RuleSets_Count(); RuleSet++)
                        if (RuleSets & (1 << RuleSet))
                            Arguments << GUI_Job::RuleSet_Option(RuleSet);
                    Arguments << QStringLiteral("--rules-report-name") << Operation.Output;
                    break;
                case operation::Report_Sequence_Full :
                    Arguments << QStringLiteral("--sequence-report-full");
                    Arguments << QStringLiteral("--sequence-report-name") << Operation.Output;
                    break;
                case operation::Report_Sequence :
                    Arguments << QStringLiteral("--sequence-report-name") << Operation.Output;
                    break;
                case operation::Report_Checksum :
                    Arguments << QStringLiteral("--checksum-report-name") << Operation.Output;
                    break;
                default :
                    Arguments << QStringLiteral("--metadata-report-name") << Operation.Output;
            }
            Arguments << QStringLiteral("--info");
            if (!Package.IsNotEncodable)
                Arguments << QStringLiteral("--encode");
            if (!Package.IsDirectory)
                Arguments << QStringLiteral("--file");
            Arguments << Inputs;
            break;
    }
    return Arguments;
}

//---------------------------------------------------------------------------
void GUI_Main::Operations_Start()
{
    while (!Job)
    {
        // End of the batch
        if (Operations.empty())
        {
            if (Operations_Count)
                Operations_End();
            return;
        }

        // Next operation
        Operation_Current = Operations.front();
        Operations.pop_front();
        Operations_Pos++;
        if (Operation_Current.Package >= Packages.size() || Operation_Current.Kind == operation::Edit) // The edits are in the saves in the background
            continue;

        // Job
        Job = new GUI_Job(this);
        Job->Arguments = Operation_Arguments(Operation_Current);
        if (Operation_Current.Kind == operation::Analyze)
        {
            Job->AnalyzeOnly = true;
            Job->FirstLast = Operation_Current.FirstLast;
            Job->Metadata = true;
            Job->Rules = true; // All the rule sets: the ones which are shown can change without another analysis
        }
        Job->Ask_Overwrite = [this](const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll) { return Job_Ask_Overwrite(FileName, ExtraText, CanApplyToAll, ApplyToAll); };
        Job->Ask_Question = [this](const QString& Text) { return Job_Ask_Question(Text); };
        connect(Job, &QThread::finished, this, &GUI_Main::OnJob_Finished);
        Job_Refused = false;
        Warnings_Shown = 0;
        Log_Begin(Operation_Current);

        // Progress
        Progress_Show();
        if (!Timer->isActive())
        {
            // First job of the batch
            Timer->start(Progress_Period);
            Status_Set(QString()); // The result of the previous batch
            Menu_Update();
        }

        if (!Job->Start())
            Job_End(); // It never runs, its results are the ones of a failure
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Job_End()
{
    Log_Move();
    Done = Job;
    Done_Kind = Operation_Current.Kind;
    Done_Refused = Job_Refused;
    Operation_Finish(Operation_Current);
    Done = nullptr;

    // The job is destroyed before the next one is created
    delete Job;
    Job = nullptr;
}

//---------------------------------------------------------------------------
void GUI_Main::Log_Begin(const operation& Operation)
{
    Log_Block(Log_Begin_Text(Operation, *Job));
}

//---------------------------------------------------------------------------
int GUI_Main::Log_Block(const QString& Text)
{
    // Each operation after an empty line
    const QTextDocument* Document = Log->document();
    if (!Document->isEmpty() && !Document->lastBlock().text().trimmed().isEmpty())
        return Log->Add(QStringLiteral("\n") + Text) + 1;
    return Log->Add(Text);
}

//---------------------------------------------------------------------------
QString GUI_Main::Log_Begin_Text(const operation& Operation, GUI_Job& Source)
{
    // With the time it starts
    QString Text;
    Text += QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) + QLatin1Char('\n');

    const gui_package& Package = Packages[Operation.Package];
    switch (Operation.Kind)
    {
        case operation::Analyze :
        {
            // Not as a command line: the same command would encode
            const QStringList Arguments = Options.Arguments(Operation_Analyze);
            Text += (Operation.InfoOnly ? tr("Analysis of %1, without the options of an encoding") : tr("Analysis of %1")).arg(Inputs_Text(Package.Inputs));
            if (Operation.FirstLast)
                Text += tr(", first and last files of the sequences");
            if (!Arguments.isEmpty())
                Text += tr(", options: %1").arg(GUI_Job::Arguments_Text(Arguments));
            break;
        }
        case operation::Edit :
        {
            // What the files had, as the views showed it: a value saved by mistake can be found again
            const auto Value = [](const gui_field& Field)
            {
                const QString Shown = Field.Display();
                return Shown.isEmpty() ? tr("(not set)") : QLatin1Char('\'') + Shown + QLatin1Char('\'');
            };
            const gui_track& Track = Package.Tracks[Operation.Track];
            for (const gui_field& Field : Track.Fields)
                if (Field.IsModified)
                {
                    gui_field Before = Field;
                    Before.IsModified = false;
                    Text += tr("%1, %2: %3 => %4").arg(Track.Name, Field.Name, Value(Before), Value(Field)) + QLatin1Char('\n');
                }
            Text += QStringLiteral("> ") + Log_CommandLine(Operation, Source);
            break;
        }
        case operation::Report :
        {
            // Not as a command line, as an analysis: the same command would encode
            QStringList Arguments = Source.Arguments;
            const qsizetype Options_End = Arguments.indexOf(Operation.Which == operation::Report_FrameMd5 ? QStringLiteral("--no-decode") : QStringLiteral("--info"));
            if (Options_End >= 0)
                Arguments.erase(Arguments.begin() + Options_End, Arguments.end());
            Text += tr("Report about %1, options: %2").arg(Inputs_Text(Package.Inputs), GUI_Job::Arguments_Text(Arguments));
            break;
        }
        default :
            Text += QStringLiteral("> ") + Log_CommandLine(Operation, Source);
    }
    return Text + QLatin1Char('\n');
}

//---------------------------------------------------------------------------
QString GUI_Main::Log_CommandLine(const operation& Operation, GUI_Job& Source)
{
    // A package may have thousands of files: the first one and their count, as for an analysis
    const gui_package& Package = Packages[Operation.Package];
    const QStringList& Inputs = Operation.Inputs.isEmpty() ? Package.Inputs : Operation.Inputs;
    if (Inputs.size() < 2)
        return Source.CommandLine();
    const QStringList Arguments = Source.Arguments;
    QSet<QString> Others;
    for (int Pos = 1; Pos < Inputs.size(); Pos++)
        Others.insert(Inputs.at(Pos));
    QStringList Head, Tail; // Up to the first input, then without the other inputs
    bool IsTail = false;
    int Removed = 0;
    for (const QString& Argument : Arguments)
    {
        if (!IsTail)
        {
            Head += Argument;
            IsTail = Argument == Inputs.first();
            continue;
        }
        if (Others.contains(Argument))
        {
            if (!Tail.isEmpty() && Tail.last() == QLatin1String("-i"))
                Tail.removeLast(); // Form of the command line of the encoder
            Removed++;
            continue;
        }
        Tail += Argument;
    }
    if (!Removed)
        return Source.CommandLine();

    // The text of the job, for the same quotes and the license keys hidden
    Source.Arguments = Head;
    const QString Text_Head = Source.CommandLine();
    Source.Arguments = Head + Tail;
    const QString Text_All = Source.CommandLine();
    Source.Arguments = Arguments;
    return Text_Head + QLatin1Char(' ') + (Removed == 1 ? tr("(and 1 other file)") : tr("(and %1 other files)").arg(Removed)) + Text_All.mid(Text_Head.size());
}

//---------------------------------------------------------------------------
void GUI_Main::Progress_Show()
{
    if (!ProgressDialog)
    {
        ProgressDialog = new progress_dialog(this);
        ProgressDialog->setWindowModality(Qt::WindowModal);
        ProgressDialog->setWindowIcon(windowIcon());
        ProgressDialog->setMinimumDuration(0);
        ProgressDialog->setAutoClose(false);
        ProgressDialog->setAutoReset(false);
        QLabel* Label = new QLabel(ProgressDialog); // As the one the dialog has, for a text which may have the name of a file
        Label->setTextFormat(Qt::PlainText);
        Label->setAlignment(Qt::Alignment(ProgressDialog->style()->styleHint(QStyle::SH_ProgressDialog_TextLabelAlignment, nullptr, ProgressDialog)));
        ProgressDialog->setLabel(Label);
        ProgressBar = new QProgressBar(ProgressDialog); // Used directly: setting the value through the dialog handles pending events, e.g. the end of the job
        ProgressDialog->setBar(ProgressBar);
        ProgressDialog->setCancelButtonText(tr("Cancel"));
        ProgressCancel = ProgressDialog->findChild<QPushButton*>(); // The one the dialog has: with another one the dialog would have the Escape key twice, and not react to it
        if (ProgressCancel)
        {
            // Neither Enter nor Space cancel: the keyboard has Escape for it
            ProgressCancel->setAutoDefault(false);
            ProgressCancel->setDefault(false);
            ProgressCancel->setFocusPolicy(Qt::NoFocus);
        }
        disconnect(ProgressDialog, &QProgressDialog::canceled, ProgressDialog, nullptr); // The dialog would hide itself
        connect(ProgressDialog, &QProgressDialog::canceled, this, &GUI_Main::OnJob_Cancel);
        ProgressDialog->setMinimumWidth(ProgressDialog->fontMetrics().horizontalAdvance(QStringLiteral("frame=123456 fps=123 q=-0.0 size=12345678KiB time=00:00:00.00 bitrate=123456.7kbits/s speed=12.3x elapsed=0:00:00.00"))
                                      + ProgressDialog->fontMetrics().averageCharWidth() * 8); // Wide enough for a progress line of the encoder
    }

    Progress_Title = Operation_Title(Operation_Current);
    if (Operations_Count > 1)
        Progress_Title += QStringLiteral(" (%1/%2)").arg(Operations_Pos).arg(Operations_Count);
    ProgressDialog->setWindowTitle(QStringLiteral("RAWcooked - ") + Progress_Title);
    ProgressBar->setRange(0, 0);
    Progress_Text(QString());
    ProgressDialog->show();
    Save_Question_Place(); // A question of a save in the background can still be answered
}

//---------------------------------------------------------------------------
void GUI_Main::Progress_Text(const QString& Text)
{
    if (!ProgressDialog)
        return;

    // A progress line longer than the dialog (e.g. the one of the encoder for several video tracks) makes the dialog wider:
    // by steps and never back, else the dialog would be resized all the time; and not wider than the window
    const QFontMetrics Metrics(ProgressDialog->font());
    const int Margin = Metrics.averageCharWidth() * 6;
    const int Step = Metrics.averageCharWidth() * 10;
    const int Wanted = Metrics.horizontalAdvance(Text) + Margin;
    if (Wanted > ProgressDialog->minimumWidth() && ProgressDialog->minimumWidth() < width() - Step)
    {
        const int Width_Before = ProgressDialog->width();
        ProgressDialog->setMinimumWidth(qMin((Wanted / Step + 1) * Step, width() - Step));
        ProgressDialog->move(ProgressDialog->x() - (ProgressDialog->width() - Width_Before) / 2, ProgressDialog->y()); // Its center stays where it is
    }

    // Each line fits in the dialog. The part of the operation is said: the bar starts again with each part
    QString Title = Progress_Title;
    const QString Phase = Progress_Phase();
    if (!Phase.isEmpty())
        Title = tr("%1: %2").arg(Title, Phase);
    const int Width = qMax(ProgressDialog->width(), ProgressDialog->minimumWidth()) - Margin;
    ProgressDialog->setLabelText(Metrics.elidedText(Title, Qt::ElideMiddle, Width) + QLatin1Char('\n') + Metrics.elidedText(Text, Qt::ElideRight, Width));
}

//---------------------------------------------------------------------------
QString GUI_Main::Progress_Phase() const
{
    // The FFmpeg command has parts with their own progress; the other operations have one
    if (!Job || Operation_Current.Kind != operation::Command)
        return QString();
    switch (Job->Phase())
    {
        case GUI_Job::Phase_Files   : return tr("reading the files");
        case GUI_Job::Phase_Encoder : return tr("encoding with FFmpeg");
        case GUI_Job::Phase_Check   : return tr("checking the Matroska file");
    }
    return QString();
}

//---------------------------------------------------------------------------
void GUI_Main::Log_Move()
{
    if (!Job)
        return;
    const QString Text = Job->Log_Take();
    if (!Text.isEmpty())
        Log->Add(Text);
}

//---------------------------------------------------------------------------
void GUI_Main::OnJob_Timer()
{
    if (!Job || !ProgressDialog)
        return;

    // Log
    Log_Move();

    // Progress
    quint64 Current = 0;
    quint64 Total = 0;
    QString Text;
    Job->Progress(Current, Total, Text);
    if (Total)
    {
        ProgressBar->setRange(0, Progress_Max);
        ProgressBar->setValue(qBound(0, (int)((double)Current / (double)Total * Progress_Max), Progress_Max * 99 / 100)); // Not finished, as for the operations of the queue
    }
    else
        ProgressBar->setRange(0, 0); // Unknown
    Progress_Text(Operations_Canceled ? tr("Canceling...") : Text);
}

//---------------------------------------------------------------------------
void GUI_Main::OnJob_Cancel()
{
    Operations_Cancel(); // Without question: these operations are short, and done again at no cost
}

//---------------------------------------------------------------------------
void GUI_Main::Operations_Cancel()
{
    if (!Job || Operations_Canceled)
        return;
    Operations_Canceled = true;

    // The other operations of the batch are dropped
    Operations.clear();

    // The dialog stays until the job has finished
    Job->Cancel();
    Log->Add(tr("Canceled by the user") + QLatin1Char('\n'));
    if (ProgressCancel)
        ProgressCancel->setEnabled(false);
    Progress_Text(tr("Canceling..."));

    // A question of the job is no more relevant, its answer is no
    if (Question)
        Question->reject();
}

//---------------------------------------------------------------------------
void GUI_Main::OnJob_Finished()
{
    if (!Job || !Job->isFinished())
        return;

    // Results
    Job_End();

    // Next operation, without return to the event loop: no moment without operation running before the end of the batch
    Operations_Start();
}

//***************************************************************************
// Results of the operations
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_Main::Operation_Failed(operation::kind Kind)
{
    // What the status says when a job fails without telling why
    switch (Kind)
    {
        case operation::Analyze : return tr("Analysis failed");
        case operation::Edit    : return tr("Metadata not saved");
        case operation::Encode  : return tr("Encoding failed");
        case operation::Decode  : return tr("Decoding failed");
        case operation::Check   : return tr("Check failed");
        case operation::Command : return tr("FFmpeg command not available");
        case operation::Report  : return tr("Report not written");
    }
    return QString();
}

//---------------------------------------------------------------------------
QString GUI_Main::Operation_Canceled(operation::kind Kind)
{
    switch (Kind)
    {
        case operation::Decode  : return tr("Decoding canceled");
        case operation::Check   : return tr("Check canceled");
        case operation::Report  : return tr("Report canceled");
        default                 : return tr("Encoding canceled");
    }
}

//---------------------------------------------------------------------------
QString GUI_Main::Job_Messages() const
{
    QStringList Lines;
    Lines << Done->Messages_Error << Done->Messages_Warning << Done->Messages_Info;
    return Lines.join(QLatin1Char('\n'));
}

//---------------------------------------------------------------------------
QString GUI_Main::Job_Error() const
{
    // The first error; when the library has no error message, the last lines of the output say what failed
    const QStringList& Errors = Done->Messages_Error;
    if (Errors.isEmpty())
        return Operation_Failed(Done_Kind);
    if (Done->Messages_Error_IsOutput)
    {
        for (auto Line = Errors.crbegin(); Line != Errors.crend(); ++Line)
            if (!Line->trimmed().isEmpty())
                return tr("%1: %2").arg(Operation_Failed(Done_Kind), Line->section(QLatin1Char('\n'), -1).trimmed());
        return Operation_Failed(Done_Kind);
    }
    return Line_First(Errors.first());
}

//---------------------------------------------------------------------------
QString GUI_Main::Job_Errors(const operation& Operation) const
{
    QString Text = Done->Messages_Error.join(QLatin1Char('\n'));
    if (Text.isEmpty() || Done->Messages_Error_IsOutput)
        Text = Operation_Failed(Operation.Kind) + QLatin1Char('.') + (Text.isEmpty() ? QString() : QLatin1Char('\n') + Text);
    if (Operation.Kind == operation::Edit)
        for (const QString& Warning : Edit_Warnings())
            Text += QLatin1Char('\n') + Warning; // Which files were left as they are
    return Text;
}

//---------------------------------------------------------------------------
QStringList GUI_Main::Edit_Warnings() const
{
    // What an edit says about its files (e.g. the ones which were left as they are); the violations of rules are shown by the Metadata view after the analysis
    QStringList Warnings;
    for (const QString& Warning : Done->Messages_Warning)
        if (!Warning.contains(QLatin1String(" in violation (")))
            Warnings += Warning;
    return Warnings;
}

//---------------------------------------------------------------------------
void GUI_Main::Job_Hints(const operation& Operation, gui_package& Package)
{
    // Messages of the library are the ones of the command line: what to do in this window
    QStringList Hints;
    if (Done->IsEncoderMissing)
        Hints += tr("FFmpeg can not be run: choose the FFmpeg program in %1 > %2, or put FFmpeg in a directory named ffmpeg next to this program.").arg(GUI_Options::Preferences_Path(), GUI_Options::Where(QStringLiteral("BinName")));
    if (Done->Messages_Error.join(QLatin1Char('\n')).contains(QLatin1String("--attachment-max-size")) || Operation.Encode_Messages.contains(QLatin1String("--attachment-max-size"))) // Also from the analysis as for an encoding
        Hints += tr("A file has the maximum size of attachments or more: set a value bigger than the size of this file in %1 > %2, then use Actions > Analyze again.").arg(GUI_Options::Preferences_Path(), GUI_Options::Where(QStringLiteral("AttachmentMaxSize")));
    if (Operation.Kind == operation::Encode || Operation.Kind == operation::Command || Operation.Kind == operation::Decode || Operation.Kind == operation::Check)
    {
        // An option typed by the user: only these operations have them
        const QString Errors = Done->Messages_Error.join(QLatin1Char('\n'));
        if (Errors.contains(QLatin1String("See --help for the list of options")) || Errors.contains(QLatin1String(" not yet tested")))
        {
            const auto HasOption = [this, &Errors](const char* Name)
            {
                const QStringList Arguments = QProcess::splitCommand(Options.Value(QLatin1String(Name)));
                return std::any_of(Arguments.begin(), Arguments.end(), [&Errors](const QString& Argument) { return Argument.startsWith(QLatin1Char('-')) && (Errors.contains(QLatin1Char(' ') + Argument + QLatin1Char(' ')) || Errors.contains(QLatin1Char(' ') + Argument + QLatin1Char('.'))); });
            };
            const bool IsAfter = Operation.Kind != operation::Decode && Operation.Kind != operation::Check && !HasOption("More") && HasOption("MoreOutputOptions");
            Hints += tr("An option is not accepted: change it in %1 > %2. The tab Options of the help lists the options.").arg(GUI_Options::Preferences_Path(), GUI_Options::Where(IsAfter ? QStringLiteral("MoreOutputOptions") : QStringLiteral("More")));
        }
    }
    if (Operation.Kind == operation::Decode)
    {
        // Not if each Matroska file has its own directory
        QString Directory = Done->Compressed.size() == 1 ? Done->Compressed.front().OutputDirectory : QString();
        if (Directory.isEmpty())
            Directory = Decode_Directory(Operation);
        if (!Directory.isEmpty() && QDir(Directory).exists() && !QDir(Directory).isEmpty())
            Hints += tr("The files already decoded, if any, stay in %1.").arg(QDir::toNativeSeparators(Directory));
    }
    if (Operation.Kind == operation::Edit)
    {
        // About the track of this edit: another track of the save may have been written. Edits refused by the library (e.g. a value violating an active rule set) are refused before the first write
        const QString Name = Operation.Track < Package.Tracks.size() ? Package.Tracks[Operation.Track].Name : QString();
        if (!Done->IsEditAccepted)
            Hints += tr("%1: no file was changed.").arg(Name);
        else if (Done->Edits_Files_Total)
            Hints += tr("%1: %2 of %3 files have the new values.").arg(Name, QString::number(Done->Edits_Files_Done), QString::number(Done->Edits_Files_Total));
        else
            Hints += tr("%1: a part of the files may already have the new values.").arg(Name);
    }
    for (const QString& Hint : Hints)
    {
        if (Operation.Kind != operation::Report && !Package.Messages.contains(Hint))
            Package.Messages += (Package.Messages.isEmpty() ? QString() : QStringLiteral("\n")) + Hint;
        QStringList& Hints_All = Done == Job ? Operations_Hints : (Done_Save ? Saves_Hints : (Done_Analysis ? Analyses_Hints : Encodings_Hints));
        if (!Hints_All.contains(Hint))
            Hints_All += Hint;
    }
}

//---------------------------------------------------------------------------
QString GUI_Main::Decode_Directory(const operation& Operation) const
{
    // As the library names it: the directory given, else next to the Matroska file
    if (!Operation.Output.isEmpty())
        return Operation.Output;
    if (Operation.Package >= Packages.size())
        return QString();
    const gui_package& Package = Packages[Operation.Package];
    const QStringList& Inputs = Operation.Inputs.isEmpty() ? Package.Inputs : Operation.Inputs;
    if ((!Package.IsDirectory || !Operation.Inputs.isEmpty()) && Inputs.size() == 1)
        return Inputs.first() + QStringLiteral(".RAWcooked");
    if (Package.IsDirectory && Package.Compressed.size() == 1)
        return QDir::toNativeSeparators(QDir(Package.Inputs.value(0)).absoluteFilePath(Package.Compressed.front().FileName)) + QStringLiteral(".RAWcooked");
    return QString(); // One directory for each file
}

//---------------------------------------------------------------------------
int GUI_Main::Output_Remove(const operation& Operation)
{
    // The file is incomplete if the run changed it: also a previous file replaced by the encoder
    const QFileInfo Info(Operation.Output);
    if (Operation.Output.isEmpty() || !Info.exists())
        return 0;
    if (Operation.Output_Existed && Info.size() == Operation.Output_Size && Info.lastModified() == Operation.Output_Time)
        return 0; // Not touched by the encoder
    return QFile::remove(Operation.Output) ? 1 : -1;
}

//---------------------------------------------------------------------------
void GUI_Main::Operation_Finish(const operation& Operation)
{
    if (!Done || Operation.Package >= Packages.size())
        return;
    gui_package& Package = Packages[Operation.Package];

    // Stopped by the user: a cancellation, or no as answer to a question of the job when the job has no error message about its end
    // An edit says for each file that it was refused: nothing else went wrong
    result Result = Result_Ok;
    const bool IsRefusedOnly = Done_Refused && std::all_of(Done->Messages_Error.begin(), Done->Messages_Error.end(), [](const QString& Error) { return Error.startsWith(QLatin1Char(' ')) || Error.contains(QLatin1String(", refused (edit)")); });
    if (Done->ExitCode)
        Result = Done->IsCanceled() || Done_Canceled || IsRefusedOnly ? Result_Canceled : Result_Failed;

    // What the job says. The command does not change what the package shows, unless it fails, and a report never does; nor the analysis after a failed edit
    if (Result == Result_Failed && Operation.Kind != operation::Report && !(Operation.Kind == operation::Analyze && Operation.Status_Keep))
    {
        Package.Status = Status_Short(Job_Error(), Package);
        Package.IsError = true;
    }
    const bool IsKept = Analyze_Keeps(Operation, Package, Result);
    if (IsKept)
    {
        // With what this analysis adds
        for (const QString& Warning : Done->Messages_Warning)
            if (!Package.Messages.contains(Warning))
            {
                Package.Messages += (Package.Messages.isEmpty() ? QString() : QStringLiteral("\n")) + Warning;
                Package.HasWarnings = true;
            }
    }
    else if (Operation.Kind != operation::Report && (Result == Result_Failed || Operation.Kind != operation::Command))
    {
        if (Result == Result_Canceled)
            Package.IsError = false;
        Package.Messages = Job_Messages();
        Package.HasWarnings = !Done->Messages_Warning.isEmpty();
    }

    // Each kind of operation has its results
    bool IsHandled = false; // The failure is not one to report
    switch (Operation.Kind)
    {
        case operation::Analyze : IsHandled = Analyze_Finish(Operation, Package, Result); break;
        case operation::Edit    : Edit_Finish(Operation, Package, Result); break;
        case operation::Encode  : Encode_Finish(Operation, Package, Result); break;
        case operation::Decode  : Decode_Finish(Operation, Package, Result); break;
        case operation::Check   : Check_Finish(Operation, Package, Result); break;
        case operation::Command : if (Result == Result_Ok)
                                  {
                                      Operations_Command = Done->Out.trimmed();
                                      Operations_Command_FileName = Reversibility_FileName(Done->Arguments);
                                  }
                                  break;
        case operation::Report  : Report_Finish(Operation, Package, Result); break;
    }
    if (Operation.Kind == operation::Analyze && !IsKept && !Operation.Status_Keep)
        Package.Status_Analysis = Package.Status;

    // For the message at the end of the batch, or when the queue, the one of the saves or the one of the analyses is empty
    if (Result == Result_Failed && !IsHandled)
    {
        const bool IsBatch = Done == Job;
        QString& ErrorText = IsBatch ? Operations_ErrorText : (Done_Save ? Saves_ErrorText : (Done_Analysis ? Analyses_ErrorText : Encodings_ErrorText));
        (IsBatch ? Operations_Errors : (Done_Save ? Saves_Errors : (Done_Analysis ? Analyses_Errors : Encodings_Errors)))++;
        if (!ErrorText.isEmpty())
            ErrorText += QStringLiteral("\n\n");
        if (!IsBatch || Operations_Count > 1)
            ErrorText += Operation_Title(Operation) + QStringLiteral(":\n");
        ErrorText += Operation.InfoOnly ? Operation.Encode_Messages : Job_Errors(Operation); // An analysis is first done as for an encoding
        if (Operation.Kind == operation::Encode && Done->IsEncoderStarted)
        {
            // What happened to the output file, without the first error which is already above
            QString Status = Package.Status;
            const QString Error = QStringLiteral(". ") + Status_Short(Job_Error(), Package);
            if (Done->IsEncoded && Status.endsWith(Error))
                Status.chop(Error.size());
            ErrorText += QLatin1Char('\n') + Status;
        }
        Job_Hints(Operation, Package);
    }
}

//---------------------------------------------------------------------------
bool GUI_Main::Analyze_Keeps(const operation& Operation, const gui_package& Package, result Result)
{
    // An analysis started for the Metadata view is not an action of the user: the package keeps the result of its last operation (e.g. Encoded, with the name of the file)
    // and what it said, unless this result is the one of an analysis or the analysis has something else to say (failure, content which can not be encoded)
    return Operation.Kind == operation::Analyze && Operation.IsAutomatic && !Operation.InfoOnly && Result == Result_Ok && !Package.Status.isEmpty() && Package.Status != Package.Status_Analysis;
}

//---------------------------------------------------------------------------
bool GUI_Main::Analyze_Finish(const operation& Operation, gui_package& Package, result Result)
{
    // After an edit which was started: the files may have the new values
    const bool IsEdited = Operation.Modified_Keep && Done_Save && Done_Save->IsEdited;
    const bool IsCanceled = Done_Save ? Done_Save->IsCanceled : (Done_Analysis ? Done_Analysis->IsCanceled : Operations_Canceled); // The save, the analysis or the batch
    if (Operation.FirstLast)
        Metadata_Analyzed.remove(Package.Id); // Opened or saved by the user: the Metadata view reads all the files again

    if (Result == Result_Canceled)
    {
        // The package can be analyzed again; content which may be the one of before an edit is not shown
        if (IsEdited || Package.Kind == gui_package::Kind_Unknown)
            Package.Content_Clear();
        if (IsEdited && Done_Save->IsWritten())
            Package.Status = tr("Metadata saved, not analyzed: the analysis after the save was canceled (Actions > Analyze again)");
        else if (IsEdited)
            Package.Status = tr("Not analyzed: the analysis after the save was canceled, a part of the files may have the new values (Actions > Analyze again)");
        else if (Package.Kind == gui_package::Kind_Unknown)
            Package.Status = tr("Not analyzed: the analysis was canceled (Actions > Analyze again)");
        else
            Package.Status = tr("Analysis canceled: what is shown may be outdated (Actions > Analyze again)");
        return false;
    }

    if (Result == Result_Failed)
    {
        // The content may not be encodable but readable: once more without the options of an encoding, so that it can be seen and edited.
        // Also after an edit of a canceled save: the views show what the files have
        if (!Operation.InfoOnly && (!IsCanceled || IsEdited))
        {
            operation Next = Operation;
            Next.InfoOnly = true;
            Next.Encode_Error = Status_Short(Job_Error(), Package);
            Next.Encode_Messages = Job_Errors(Operation);
            if (Done_Save)
            {
                Done_Save->Next.push_front(Next);
                return true;
            }
            if (Done_Analysis)
            {
                Done_Analysis->Operation = Next;
                Done_Analysis->IsAgain = true;
                return true;
            }
            Operations.push_front(Next);
            Operations_Pos--; // The same operation, for the progress
            return true;
        }

        // The content is not known
        Package.Content_Clear();
        Package.IsError = true;
        if (Operation.InfoOnly)
        {
            // The error of the analysis as for an encoding comes first; the status of a failed edit is kept
            if (!Operation.Status_Keep)
                Package.Status = Operation.Encode_Error;
            Package.Messages = Operation.Encode_Messages;
        }
        return false;
    }

    // Fields whose edit failed stay modified
    struct modified
    {
        QString     FileName;
        QString     Group;
        QString     Name;
        QString     NewValue;
    };
    std::vector<modified> Kept;
    if (Operation.Modified_Keep)
        for (const gui_track& Track : Package.Tracks)
            for (const gui_field& Field : Track.Fields)
                if (Field.IsModified)
                    Kept.push_back({ Track.FileName, Field.Group, Field.Name, Field.NewValue });

    // Content, the modified fields of the previous content are dropped. The Matroska files of a package with tracks are listed, not encoded
    Package.Kind = Done->IsCompressed ? gui_package::Kind_Compressed : gui_package::Kind_Uncompressed;
    Package.Compressed_Set(Done->Compressed);
    Package.Content_Set(Done->Tracks, Done->Attachments, Done->Attachments_FileSize);
    Package.IsLicenseIgnored = Done->IsLicenseIgnored;
    Package.IsNotEncodable = Operation.InfoOnly;
    for (const modified& Modified : Kept)
        for (gui_track& Track : Package.Tracks)
            if (Track.FileName == Modified.FileName)
                for (gui_field& Field : Track.Fields)
                    if (Field.IsEditable && Field.Group == Modified.Group && Field.Name == Modified.Name
                     && (Field.Kind != gui_field::Kind_Same || Field.First != Modified.NewValue))
                    {
                        Field.IsModified = true;
                        Field.NewValue = Modified.NewValue;
                    }

    // An input file stands for its whole sequence on the disk
    if (!Package.IsDirectory)
    {
        quint64 Files_Tracks = 0;
        for (const gui_track& Track : Package.Tracks)
            Files_Tracks += Track.FileCount;
        const quint64 Opened = (quint64)Package.Inputs.size();
        if (Files_Tracks + Package.Attachments.size() + Package.Compressed.size() > Opened)
            Package.Messages += (Package.Messages.isEmpty() ? QString() : QStringLiteral("\n")) + (Opened == 1 ? tr("1 file opened, the tracks have %1 files: a sequence is taken whole").arg(Files_Tracks)
                                                                                                             : tr("%1 files opened, the tracks have %2 files: a sequence is taken whole").arg(Opened).arg(Files_Tracks));
    }

    // Why the content can not be encoded
    if (Operation.InfoOnly)
    {
        Package.Messages = Operation.Encode_Messages + (Package.Messages.isEmpty() ? QString() : QStringLiteral("\n") + Package.Messages);
        Job_Hints(Operation, Package);
    }

    // Files left by an edit: the package is fine without them, their line says what to do
    QStringList Leftovers;
    for (const gui_track& Track : Package.Tracks)
        if (Track.IsLeftover)
            Leftovers += Track.Name;
    for (const QString& Attachment : Package.Attachments)
        if (GUI_Job::Leftover(Attachment) != GUI_Job::Leftover_No)
            Leftovers += Attachment;
    for (const QString& Leftover : Leftovers)
    {
        const QString Line = tr("Warning: %1: %2").arg(GUI_Main_Files::Leftover_Text().at(0).toLower() + GUI_Main_Files::Leftover_Text().mid(1), Leftover);
        if (!Package.Messages.contains(Line))
            Package.Messages += (Package.Messages.isEmpty() ? QString() : QStringLiteral("\n")) + Line;
        Package.HasWarnings = true;
    }

    // Status, the one of a failed edit is kept: what can be done now
    if (Operation.Status_Keep || Analyze_Keeps(Operation, Package, Result))
        return false;
    Package.Encoded_Clear(); // The files may have changed since
    Package.IsError = false;
    if (Operation.InfoOnly)
    {
        Package.Status = tr("Can not be encoded: %1").arg(Operation.Encode_Error);
        Package.IsError = true;
    }
    else if (Package.Kind == gui_package::Kind_Compressed)
    {
        const size_t Decodable = (size_t)std::count_if(Package.Compressed.begin(), Package.Compressed.end(), [](const gui_compressed& Compressed) { return Compressed.HasReversibilityData; });
        if (!IsDecodable(Package))
        {
            Package.Status = tr("Not created by RAWcooked: it can not be decoded to the original files");
            Package.IsError = true;
        }
        else if (Decodable < Package.Compressed.size()) // The other files are not decoded nor checked
            Package.Status = (Package.HasWarnings ? tr("Ready to decode or check %1 of %2 Matroska files, with warnings") : tr("Ready to decode or check %1 of %2 Matroska files")).arg(Decodable).arg(Package.Compressed.size());
        else
            Package.Status = Package.HasWarnings ? tr("Ready to decode or check, with warnings") : tr("Ready to decode or check");
    }
    else if (Package.Tracks.empty())
        Package.Status = tr("Analyzed, no audio or video content");
    else if (Package.IsLicenseRefused())
        Package.Status = tr("Can not be encoded: a track is not in the license");
    else
        Package.Status = Package.HasWarnings ? tr("Ready to encode, with warnings") : tr("Ready to encode");
    return false;
}

//---------------------------------------------------------------------------
void GUI_Main::Edit_Finish(const operation& Operation, gui_package& Package, result Result)
{
    if (!Done_Save)
        return; // The edits are in the saves

    // What the files have is known for the whole save: a track may be written while another one fails
    quint64 InUse = 0;
    static const QLatin1String InUse_Text("file used by another program, not edited");
    for (const QString& Warning : Done->Messages_Warning)
    {
        const auto Pos = Warning.indexOf(InUse_Text);
        if (Pos < 0)
            continue;
        const QString After = Warning.mid(Pos + InUse_Text.size()); // " (x3)." if several files
        const auto End = After.indexOf(QLatin1Char(')'));
        InUse += After.startsWith(QLatin1String(" (x")) && End > 3 ? qMax<quint64>(After.mid(3, End - 3).toULongLong(), 1) : 1;
    }
    save& Save = *Done_Save;
    if (Done->IsEditAccepted || Done->Edits_Files_Done)
        Package.Encoded_Clear(); // The Matroska file has the previous values
    if (Done->Edits_Files_Total)
        Save.Files_Done += Done->Edits_Files_Done;
    else if (Done->IsEditAccepted)
        Save.Files_IsUnknown = true; // E.g. the process ended without results
    Save.Files_InUse += InUse;
    if (Result == Result_Failed)
    {
        Save.Edits_Failed = true;
        if (Save.Error.isEmpty())
            Save.Error = Package.Status;
    }
    if (Result == Result_Canceled)
        Save.Edits_Canceled = true;

    if (Result == Result_Ok)
    {
        // The values are in the files (the analysis which follows reads them back)
        if (Operation.Track < Package.Tracks.size())
            for (gui_field& Field : Package.Tracks[Operation.Track].Fields)
                if (Field.IsModified)
                {
                    Field.First = Field.NewValue;
                    Field.Last = Field.NewValue;
                    Field.Kind = gui_field::Kind_Same;
                    Field.IsBinary = false;
                    Field.IsModified = false;
                    Field.NewValue.clear();
                }
    }

    // The analysis which follows must not hide the result of the edits, and it reads all the files if some of them may not have the new values
    const bool IsPartial = Save.Edits_Failed || Save.Edits_Canceled;
    if (IsPartial)
        Package.Status = Save_Status(Save);
    if (IsPartial || Save.Files_InUse)
        for (operation& Next : Save.Next)
            if (Next.Kind == operation::Analyze)
            {
                Next.Status_Keep = IsPartial;
                Next.FirstLast = false;
                break;
            }
}

//---------------------------------------------------------------------------
// State of an operation which is complete
static QString Status_Warnings(const QString& Result, bool HasWarnings)
{
    return HasWarnings ? GUI_Main::tr("%1, with warnings").arg(Result) : Result;
}

//---------------------------------------------------------------------------
void GUI_Main::Report_Finish(const operation& Operation, gui_package&, result Result)
{
    if (Result == Result_Ok)
    {
        // What the package shows is not changed: the result is the file
        Report_Status = Status_File(Status_Warnings(tr("Report written"), !Done->Messages_Warning.isEmpty()), Operation.Output);
        return;
    }

    // A report which is not complete would be read as the one of all the files
    const QString Failed = Operation_Failed(Operation.Kind);
    const QString Error = Job_Error();
    const bool IsCanceled = Result == Result_Canceled;
    const int Removed = Output_Remove(Operation);
    if (Removed < 0)
        Report_Status = Status_File(tr("Report not complete, and it can not be removed"), Operation.Output);
    else if (Removed)
    {
        Report_Status = Status_File(Operation.Output_Existed ? (IsCanceled ? tr("Report canceled, the incomplete file which had replaced the previous file was removed") : tr("Report not written, the incomplete file which had replaced the previous file was removed"))
                                                             : (IsCanceled ? tr("Report canceled, the incomplete file was removed") : tr("Report not written, the incomplete file was removed")), Operation.Output);
        if (!IsCanceled && !Error.startsWith(Failed))
            Report_Status = tr("%1. %2").arg(Report_Status, Error);
    }
    else if (IsCanceled)
        Report_Status = Operation_Canceled(Operation.Kind);
    else
        Report_Status = Error.startsWith(Failed) ? Error : tr("%1: %2").arg(Failed, Error);
}

//---------------------------------------------------------------------------
void GUI_Main::Encode_Finish(const operation& Operation, gui_package& Package, result Result)
{
    // A complete output file is kept, whatever comes after the encoder
    if (Done->IsEncoded)
    {
        gui_compressed::checked Checked = gui_compressed::Checked_No;
        path_cache Cache;
        const QString Key = Path_Key(Operation.Output, false, &Cache);
        for (const gui_compressed& Compressed : Done->Compressed)
            if (Path_Key(Compressed.FileName, false, &Cache) == Key)
                Checked = Compressed.Checked;
        QString Text;
        switch (Result)
        {
            case Result_Ok          : Text = Checked == gui_compressed::Checked_Reversibility ? tr("Encoded, reversibility checked") : (Checked == gui_compressed::Checked_Decoding ? tr("Encoded, decoding checked") : tr("Encoded")); break;
            case Result_Canceled    : Text = tr("Encoded, the check was canceled"); break;
            case Result_Failed      : Text = Checked == gui_compressed::Checked_No && Done->IsCheckFull ? tr("Encoded, the check failed") : tr("Encoded, with errors after the encoding"); break;
        }
        if (Result == Result_Ok)
            Text = Status_Warnings(Text, Package.HasWarnings);
        Package.Encoded_FileName = Operation.Output;
        Package.Encoded_Size = (quint64)QFileInfo(Operation.Output).size();
        Package.Status = Status_File(Text, Operation.Output);
        if (Result == Result_Failed)
            Package.Status = tr("%1. %2").arg(Package.Status, Status_Short(Job_Error(), Package));
        Package.IsError = Result == Result_Failed;
        return;
    }

    // An incomplete output file is removed
    if (Done->IsEncoderStarted)
    {
        const bool IsCanceled = Result == Result_Canceled;
        const int Removed = Output_Remove(Operation);
        if (Removed && !Package.Encoded_FileName.isEmpty() && Path_Key(Package.Encoded_FileName, false) == Path_Key(Operation.Output, false))
            Package.Encoded_Clear(); // It was replaced by the incomplete one
        switch (Removed)
        {
            case 1  : Package.Status = Status_File(Operation.Output_Existed ? (IsCanceled ? tr("Encoding canceled, the incomplete file which had replaced the previous file was removed") : tr("Encoding failed, the incomplete file which had replaced the previous file was removed"))
                                                                            : (IsCanceled ? tr("Encoding canceled, the incomplete file was removed") : tr("Encoding failed, the incomplete file was removed")), Operation.Output);
                      return;
            case -1 : Package.Status = Status_File(IsCanceled ? tr("Encoding canceled, this file is incomplete") : tr("Encoding failed, this file is incomplete"), Operation.Output);
                      Package.IsError = true;
                      return;
            default : ;
        }
    }

    // Nothing was written
    if (Result == Result_Canceled)
    {
        Package.Status = tr("Encoding canceled");
        Package.IsError = false;
    }
    else if (Result == Result_Ok)
    {
        Package.Status = tr("Nothing was encoded: the encoder was not run"); // E.g. an option of the preferences changed the action
        Package.IsError = true;
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Compressed_Merge(gui_package& Package, const QStringList& Inputs, const std::vector<gui_compressed>& Results)
{
    // By key: a directory may have a lot of files
    path_cache Cache;
    QSet<QString> Inputs_Keys;
    for (const QString& Input : Inputs)
        Inputs_Keys.insert(Path_Key(Input, false, &Cache));
    QHash<QString, gui_compressed*> Files;
    for (gui_compressed& Compressed : Package.Compressed)
    {
        const QString Key = Path_Key(Compressed.FileName, false, &Cache);
        Files.insert(Key, &Compressed);
        if (!Inputs.isEmpty() && !Inputs_Keys.contains(Key))
            continue;

        // The files of the run which are not in its results (canceled, stopped) have nothing checked or decoded by it
        Compressed.Checked = gui_compressed::Checked_No;
        Compressed.OutputDirectory.clear();
    }

    for (const gui_compressed& Result : Results)
        if (gui_compressed* Compressed = Files.value(Path_Key(Result.FileName, false, &Cache)))
        {
            Compressed->Checked = Result.Checked;
            Compressed->OutputDirectory = Result.OutputDirectory;
        }
}

//---------------------------------------------------------------------------
void GUI_Main::Decode_Finish(const operation& Operation, gui_package& Package, result Result)
{
    Compressed_Merge(Package, Operation.Inputs, Done->Compressed);

    // Where the files are
    QStringList Directories;
    gui_compressed::checked Checked = gui_compressed::Checked_Reversibility;
    for (const gui_compressed& Compressed : Done->Compressed)
    {
        if (!Compressed.OutputDirectory.isEmpty() && !Directories.contains(Compressed.OutputDirectory))
            Directories += Compressed.OutputDirectory;
        Checked = Checked_Min(Checked, Compressed.Checked);
    }
    if (Directories.isEmpty())
    {
        const QString Directory = Decode_Directory(Operation);
        if (!Directory.isEmpty() && QFileInfo(Directory).isDir())
            Directories += Directory;
    }

    QString Text;
    if (Result == Result_Ok)
    {
        // A decoding may also check (preset of the checks)
        Text = Done->Compressed.empty() || Checked <= gui_compressed::Checked_Range ? tr("Decoded") : (Checked == gui_compressed::Checked_Reversibility ? tr("Decoded, reversibility checked") : tr("Decoded, decoding checked"));
        Package.IsError = false;
    }
    else if (Result == Result_Canceled)
    {
        Package.IsError = false;
        if (Directories.isEmpty())
        {
            Package.Status = Operation_Canceled(Operation.Kind);
            return;
        }
        Text = tr("Decoding canceled, the files already decoded stay");
    }
    else
        return;
    if (Result == Result_Ok)
        Text = Status_Warnings(Text, Package.HasWarnings);
    if (Directories.size() > 1)
        Text = tr("%1 (%2 directories)").arg(Text, QString::number(Directories.size()));
    Package.Status = Directories.isEmpty() ? Text : Status_File(Text, Directories.first());
}

//---------------------------------------------------------------------------
void GUI_Main::Check_Finish(const operation& Operation, gui_package& Package, result Result)
{
    Compressed_Merge(Package, Operation.Inputs, Done->Compressed);
    if (!Done_Checks)
        return;
    std::vector<check_result>& Check_Results = Done_Checks->Results;
    if (Result == Result_Canceled)
    {
        Check_Canceled(Package, *Done_Checks);
        return;
    }

    // Results of this run, for each file: a package of files is checked file by file, a directory in one run
    const QString Error = Result == Result_Failed ? Package.Status : QString();
    if (Done->Compressed.empty())
    {
        check_result Item;
        Item.Name = Operation.Inputs.size() == 1 ? QFileInfo(Operation.Inputs.first()).fileName() : Package.Name();
        Item.Checked = Result == Result_Ok ? gui_compressed::Checked_Decoding : gui_compressed::Checked_No;
        Item.Error = Error;
        Check_Results.push_back(Item);
    }
    for (const gui_compressed& Compressed : Done->Compressed)
    {
        check_result Item;
        Item.Name = QFileInfo(Compressed.FileName).fileName();
        Item.Checked = Compressed.Checked;
        Item.Error = Compressed.Checked == gui_compressed::Checked_No ? (Error.isEmpty() ? tr("Not checked") : Error) : QString();
        Check_Results.push_back(Item);
    }

    // The weakest result is the one of the package
    std::vector<const check_result*> Failed;
    gui_compressed::checked Checked = gui_compressed::Checked_Reversibility;
    size_t Reversibility = 0;
    for (const check_result& Item : Check_Results)
    {
        if (!Item.Error.isEmpty())
            Failed.push_back(&Item);
        Checked = Checked_Min(Checked, Item.Checked);
        if (Item.Checked == gui_compressed::Checked_Reversibility)
            Reversibility++;
    }
    if (Failed.empty())
    {
        if (Checked == gui_compressed::Checked_Reversibility)
            Package.Status = Operation.Output.isEmpty() ? tr("Reversibility was checked, no issue detected") : tr("Reversibility was checked against the original files, no issue detected");
        else if (Checked == gui_compressed::Checked_Range)
            Package.Status = tr("Only a range of the files was checked, no issue detected");
        else
        {
            Package.Status = tr("Decoding was checked, no issue detected");
            if (Reversibility)
                Package.Status += QStringLiteral("; ") + tr("reversibility was checked for %1 of %2 files").arg(Reversibility).arg(Check_Results.size());
        }
        Package.IsError = false;
    }
    else if (Check_Results.size() > 1)
    {
        Package.Status = tr("Check failed for %1 of %2 files: %3").arg(Failed.size()).arg(Check_Results.size()).arg(Failed.front()->Name);
        Package.IsError = true;
    }

    // Messages of each file, the ones of the previous files of the package first
    if (Operation.Parts > 1)
    {
        const check_result& Last = Check_Results.back();
        QString Details = Last.Name + QStringLiteral(": ");
        if (!Package.Messages.isEmpty())
            Details += Package.Messages; // With the result of the library
        else if (!Last.Error.isEmpty())
            Details += Last.Error;
        else
            Details += Last.Checked == gui_compressed::Checked_Reversibility ? tr("Reversibility was checked, no issue detected.") : (Last.Checked == gui_compressed::Checked_Range ? tr("Only a range of the files was checked, no issue detected.") : tr("Decoding was checked, no issue detected."));
        QString& Check_Messages = Done_Checks->Messages;
        Check_Messages += (Check_Messages.isEmpty() ? QString() : QStringLiteral("\n")) + Details;
        Package.Messages = Check_Messages;
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Check_Canceled(gui_package& Package, const check_state& Checks)
{
    Package.Status = Operation_Canceled(operation::Check);
    Package.IsError = false;
    const auto HasError = [](const check_result& Item) { return !Item.Error.isEmpty(); };
    const size_t Failed = (size_t)std::count_if(Checks.Results.begin(), Checks.Results.end(), HasError);
    if (!Failed)
        return;

    // A file which has an issue is not hidden by the cancellation of the check of the next ones
    const QString Name = std::find_if(Checks.Results.begin(), Checks.Results.end(), HasError)->Name;
    Package.Status += QStringLiteral("; ") + (Checks.Results.size() == 1 ? tr("check failed for %1").arg(Name) : tr("check failed for %1 of %2 files: %3").arg(QString::number(Failed), QString::number(Checks.Results.size()), Name));
    Package.IsError = true;
    Package.Messages = Checks.Messages;
}

//---------------------------------------------------------------------------
void GUI_Main::Operations_End()
{
    // Progress
    Timer->stop();
    if (ProgressDialog)
    {
        Save_Question_Place(this);
        ProgressDialog->hide();
        ProgressDialog->deleteLater();
        ProgressDialog = nullptr;
        ProgressBar = nullptr;
        ProgressCancel = nullptr;
    }

    // The question about closing the window has no more object: the window stays
    if (Close_Question)
        Close_Question->reject();

    // The batch is finished before anything is shown about it
    const size_t Count = Operations_Count;
    const size_t Errors = Operations_Errors;
    const bool Canceled = Operations_Canceled;
    const QString Name = Operations_Name;
    const QString ErrorText = Operations_ErrorText;
    const QStringList Hints = Operations_Hints;
    const QString Command = Operations_Command;
    const QString Command_FileName = Operations_Command_FileName;
    const QString Note = Operations_Note;
    QString Message = Operations_Message;
    quint64 Message_Package = 0;
    if (Operations_Count == 1 && Operation_Current.Kind != operation::Command && Operation_Current.Package < Packages.size())
    {
        const gui_package& Package = Packages[Operation_Current.Package];
        Message = tr("%1: %2").arg(Package.Name(), Package.Status);
        if (Operation_Current.Kind == operation::Analyze)
            Message_Package = Package.Id;
    }
    Operations_Count = 0;
    Operations_Pos = 0;
    Operations_Errors = 0;
    Operations_Canceled = false;
    Operations_Name.clear();
    Operations_Message.clear();
    Operations_Note.clear();
    Operations_ErrorText.clear();
    Operations_Hints.clear();
    Operations_Command.clear();
    Operations_Command_FileName.clear();

    // Views
    View_Refresh();

    // The packages which were opened for the queue are not put in it any more
    if (Close_Requested)
        Queue_Restored(Canceled);

    // The window was waiting for the end of the job (and of the queue and of the saves)
    if (Close_Requested && Encodings.empty() && Saves.empty())
    {
        Close_Requested = false;
        Title_Update();
        Menu_Update(); // The window may stay, for the modified metadata
        QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // Not from here: the request may come from a close event still in progress
        return;
    }

    // Result: it stays in the status bar
    if (Canceled)
        Message = Count == 1 ? Message : tr("Canceled");
    else if (Errors && Count > 1)
        Message = Errors == 1 ? tr("1 of %1 operations failed").arg(Count) : tr("%1 of %2 operations failed").arg(Errors).arg(Count);
    if (!Note.isEmpty())
        Message = Message.isEmpty() ? Note : (Message + QStringLiteral(" - ") + Note);
    Status_Set(Message, Message_Package);
    Status_Note = Note;
    if (!Close_Requested)
        Queue_Restored(Canceled); // Packages which were opened for this, they do not wait for the end of the dialogs
    if (Errors)
        Errors_Show(Name, ErrorText, Hints);
    else if (!Command.isEmpty())
        Command_Show(Command, Command_FileName);
    Saves_After(); // It was waiting for the end of this batch

    // The Metadata view, if shown, needs all the files of the packages which were just read quickly; not after a cancellation
    if (!Canceled)
        Metadata_Analyze();
    Queue_End_Show(); // The end of the queue was waiting too
}

//---------------------------------------------------------------------------
QMessageBox::StandardButton GUI_Main::Job_Ask(const QString& Text, const QString& Details, QMessageBox::StandardButtons Buttons, const button_texts& Texts, const QString& Log_Text)
{
    // The job waits for the answer in its thread, it can not finish meanwhile
    // The question is above the progress, which is above the window
    QWidget* Parent = this;
    if (ProgressDialog && ProgressDialog->isVisible())
        Parent = ProgressDialog;
    QPointer<QMessageBox> Box = Message_Create(Parent, QMessageBox::Question, Text, Buttons, QMessageBox::No, Texts);
    Box->setDetailedText(Details);
    Question = Box;
    Notify(tr("An answer is needed.") + QLatin1Char('\n') + Progress_Title);
    Box->exec();
    QMessageBox::StandardButton Answer = QMessageBox::No;
    QString Answer_Text; // As the button says it
    if (Box)
    {
        if (Box->clickedButton())
            Answer = Box->standardButton(Box->clickedButton());
        if (const QAbstractButton* Button = Box->button(Answer))
            Answer_Text = Button_Text(Button);
        delete Box;
    }

    // Canceled while the question was shown
    if (!Job || Operations_Canceled || Job->IsCanceled())
        return QMessageBox::No;

    // The log has what was asked and answered
    Log->Add((Log_Text.isEmpty() ? Text : Log_Text) + QLatin1Char(' ') + (Answer_Text.isEmpty() ? tr("No") : Answer_Text) + QLatin1Char('\n'));
    return Answer;
}

//---------------------------------------------------------------------------
bool GUI_Main::Job_Ask_Overwrite(const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)
{
    ApplyToAll = false;
    if (!Job || Operations_Canceled || Job->IsCanceled())
        return false;
    Log_Move(); // The question comes after what the job already wrote

    if (Overwrite_IsLog(FileName, Job->Arguments))
    {
        Log->Add(tr("File '%1' already exists. Replace it? Replace (log file of the preferences)").arg(FileName) + QLatin1Char('\n'));
        return true;
    }

    QMessageBox::StandardButtons Buttons = QMessageBox::Yes | QMessageBox::No;
    button_texts Texts = { { QMessageBox::Yes, tr("&Replace") }, { QMessageBox::No, tr("&Keep") } };
    if (CanApplyToAll)
    {
        Buttons |= QMessageBox::YesToAll | QMessageBox::NoToAll;
        Texts.push_back({ QMessageBox::YesToAll, tr("Replace &all") });
        Texts.push_back({ QMessageBox::NoToAll, tr("Keep a&ll") });
    }
    switch (Job_Ask(tr("File '%1' already exists%2. Replace it?").arg(FileName, ExtraText), QString(), Buttons, Texts))
    {
        case QMessageBox::Yes       : return true;
        case QMessageBox::YesToAll  : ApplyToAll = true;
                                      return true;
        case QMessageBox::NoToAll   : ApplyToAll = true;
                                      return false;
        default                     : return false;
    }
}

//---------------------------------------------------------------------------
bool GUI_Main::Job_Ask_Question(const QString& Text)
{
    if (!Job || Operations_Canceled || Job->IsCanceled())
        return false;
    Log_Move(); // The question comes after what the job already wrote

    // The question may be about warnings the job just wrote (the log is not visible while the question is shown)
    QStringList Warnings;
    for (int Pos = Warnings_Shown; Pos < Job->Messages_Warning.size(); Pos++)
        Warnings += Job->Messages_Warning.at(Pos).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    Warnings_Shown = (int)Job->Messages_Warning.size();
    QString Text_Full;
    QString Details;
    if (Warnings.size() > Warnings_Max)
    {
        Text_Full = QStringList(Warnings.mid(0, Warnings_Short)).join(QLatin1Char('\n')) + QStringLiteral("\n...\n\n");
        Details = Warnings.join(QLatin1Char('\n'));
    }
    else if (!Warnings.isEmpty())
        Text_Full = Warnings.join(QLatin1Char('\n')) + QStringLiteral("\n\n");
    Text_Full += Text;

    // The usual question, about going on, has answers which say what they do
    button_texts Texts;
    if (Text.startsWith(QLatin1String("Do you want to continue")))
        Texts = { { QMessageBox::Yes, tr("&Continue") }, { QMessageBox::No, tr("&Stop") } };

    const bool IsYes = Job_Ask(Text_Full, Details, QMessageBox::Yes | QMessageBox::No, Texts, Text) == QMessageBox::Yes; // The log already has the warnings
    if (!IsYes)
        Job_Refused = true; // If the job stops there, it is the choice of the user, not a failure
    return IsYes;
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Question_Show(quint64 Id, QMessageBox* Box, const QString& Text, const save_answer& Answered)
{
    // Not modal: nothing waits here, the process has its answer when the user chooses. The question is above the window, which stays usable
    Box->setAttribute(Qt::WA_DeleteOnClose);
    Box->setWindowModality(Qt::NonModal);
    Save_Question = Box;
    const QString Status_Before = Status_Result->text();
    const quint64 Status_Before_Package = Status_Package;
    const QString Status_Asking = tr("Waiting for your answer: %1").arg(Text);
    Status_Set(Status_Asking); // Also there, the question may be behind another window
    connect(Box, &QMessageBox::finished, this, [this, Box, Id, Status_Before, Status_Before_Package, Status_Asking, Answered]()
    {
        Save_Question = nullptr;
        if (Status_Result->text() == Status_Asking)
            Status_Set(Status_Before, Status_Before_Package); // Unless something else was said meanwhile

        // Canceled or ended while the question was shown: the answer is not needed
        save* Asking = !Saves.empty() && Saves.front().Id == Id && Saves.front().Worker && !Saves.front().Worker->IsCanceled() ? &Saves.front() : nullptr;
        Answered(Asking, Box->clickedButton());

        // Next question of the save
        if (!Save_Questions.empty())
        {
            const std::function<void()> Next = Save_Questions.front();
            Save_Questions.pop_front();
            Next();
        }
        Files->Encodings_Update();
    });
    Save_Question_Place();
    const bool IsTyping = Metadata->Editor_IsOpen();
    Box->setAttribute(Qt::WA_ShowWithoutActivating, IsTyping); // The keys of a value being typed are not an answer
    Box->show();
    Box->raise();
    if (!IsTyping)
        Box->activateWindow();
    const size_t Pos = Package_Find(Id);
    Notify(tr("An answer is needed.") + QLatin1Char('\n') + (Pos < Packages.size() ? tr("Saving the metadata of %1").arg(Packages[Pos].Name()) : Text));
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Question_Place(QWidget* Parent)
{
    // The progress of an operation of the window is modal for the window: it blocks the other windows of the window, not its own ones.
    // While it is shown the question is one of them, so that the save can still be answered
    if (!Save_Question)
        return;
    if (!Parent)
        Parent = ProgressDialog && ProgressDialog->isVisible() ? static_cast<QWidget*>(ProgressDialog) : this;
    if (Save_Question->parentWidget() == Parent)
        return;
    const bool IsVisible = Save_Question->isVisible();
    const QPoint Pos = Save_Question->pos();
    Save_Question->setParent(Parent, Save_Question->windowFlags()); // It is hidden by this
    if (!IsVisible)
        return;
    Save_Question->move(Pos);
    Save_Question->show();
    Save_Question->raise();
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Questions_Drop()
{
    Save_Questions.clear();
    if (Save_Question)
        Save_Question->reject(); // As if it was closed
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Ask_InUse(quint64 Id, const QString& FileName, bool ApplyToAll, const GUI_Job::in_use_answer& Answer)
{
    // The save which runs is the first one
    save* Save = !Saves.empty() && Saves.front().Id == Id && Saves.front().Worker && !Saves.front().Worker->IsCanceled() ? &Saves.front() : nullptr;
    if (!Save)
    {
        Answer(GUI_Job::InUse_Abort, false);
        return;
    }
    if (Save_Question)
    {
        Save_Questions.push_back([this, Id, FileName, ApplyToAll, Answer]() { Save_Ask_InUse(Id, FileName, ApplyToAll, Answer); }); // One question at a time
        return;
    }
    Save->Log += Save->Worker->Log_Take(); // The question comes after what the job already wrote

    const QString Text = tr("File '%1' is used by another program.").arg(QDir::toNativeSeparators(FileName));
    QMessageBox* Box = Message_Create(this, QMessageBox::Question, Text, QMessageBox::Retry | QMessageBox::Ignore | QMessageBox::Abort, QMessageBox::Retry,
                                      { { QMessageBox::Retry, tr("&Retry") }, { QMessageBox::Ignore, tr("&Ignore") }, { QMessageBox::Abort, tr("&Abort") } });
    Box->setInformativeText(tr("Close the file in the other program, then retry.\nIgnore: this file is not edited.\nAbort: the operation is stopped, the files which are not yet edited are left as they are."));
    Box->setEscapeButton(QMessageBox::Abort); // Closing the question stops the operation
    QCheckBox* All = new QCheckBox(tr("Apply &my choice to all files"), Box);
    All->setChecked(ApplyToAll);
    Box->setCheckBox(All);
    Save_Question_Show(Id, Box, Text, [this, Id, Box, All, Text, Answer](save* Asking, QAbstractButton* Clicked)
    {
        QMessageBox::StandardButton Button = QMessageBox::Abort; // Also when the question is closed
        QString Button_Name;
        if (Clicked)
        {
            Button = Box->standardButton(Clicked);
            Button_Name = Button_Text(Clicked);
        }
        const bool IsAll = All->isChecked() && Button != QMessageBox::Abort;
        if (!Asking)
        {
            Answer(GUI_Job::InUse_Abort, false);
            return;
        }

        // The log has what was asked and answered
        Asking->Log += Asking->Worker->Log_Take() + Text + QLatin1Char(' ') + (Button_Name.isEmpty() ? tr("Abort") : Button_Name) + (IsAll ? QLatin1Char(' ') + tr("(all files)") : QString()) + QLatin1Char('\n');
        switch (Button)
        {
            case QMessageBox::Retry     : Answer(GUI_Job::InUse_Retry, IsAll); break;
            case QMessageBox::Ignore    : Answer(GUI_Job::InUse_Ignore, IsAll); break;
            default                     : Answer(GUI_Job::InUse_Abort, false);
                                          Save_Cancel(Id); // The other tracks are not edited either
        }
    });
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Ask(quint64 Id, bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, const std::function<void(bool Yes, bool ApplyToAll)>& Answer)
{
    // The save which runs is the first one
    save* Save = !Saves.empty() && Saves.front().Id == Id && Saves.front().Worker && !Saves.front().Worker->IsCanceled() ? &Saves.front() : nullptr;
    if (!Save)
    {
        Answer(false, false);
        return;
    }
    if (Save_Question)
    {
        Save_Questions.push_back([this, Id, IsOverwrite, Text, ExtraText, CanApplyToAll, Answer]() { Save_Ask(Id, IsOverwrite, Text, ExtraText, CanApplyToAll, Answer); }); // One question at a time
        return;
    }
    Save->Log += Save->Worker->Log_Take(); // The question comes after what the job already wrote
    if (IsOverwrite && Overwrite_IsLog(Text, Save->Worker->Arguments))
    {
        Save->Log += tr("File '%1' already exists. Replace it? Replace (log file of the preferences)").arg(Text) + QLatin1Char('\n');
        Answer(true, false);
        return;
    }

    // As the question about a file used by another program: closing it is the answer which writes nothing
    const size_t Pos = Package_Find(Id);
    const QString About = Pos < Packages.size() ? tr("Saving the metadata of %1").arg(Packages[Pos].Name()) : QString();
    const QString Question = IsOverwrite ? tr("File '%1' already exists%2. Replace it?").arg(Text, ExtraText) : Text;
    QMessageBox* Box = IsOverwrite ? Worker_Overwrite_Box(About, Question, CanApplyToAll) : Worker_Question_Box(About, Text, ExtraText);
    Box->setEscapeButton(QMessageBox::No);
    Save_Question_Show(Id, Box, Question, [Box, Question, Answer](save* Asking, QAbstractButton* Clicked)
    {
        const QMessageBox::StandardButton Button = Clicked ? Box->standardButton(Clicked) : QMessageBox::No;
        const bool IsYes = Button == QMessageBox::Yes || Button == QMessageBox::YesToAll;
        if (!Asking)
        {
            Answer(false, false);
            return;
        }

        // The log has what was asked and answered
        Asking->Log += Asking->Worker->Log_Take() + Question + QLatin1Char(' ') + (Clicked ? Button_Text(Clicked) : tr("No")) + QLatin1Char('\n');
        if (!IsYes)
            Asking->Refused = true; // If the operation stops there, it is the choice of the user, not a failure
        Answer(IsYes, Button == QMessageBox::YesToAll || Button == QMessageBox::NoToAll);
    });
}

//---------------------------------------------------------------------------
QDialog* GUI_Main::Text_Create(const QString& Title, const QString& Message, const QString& Text, const QStringList& Notes, const QString& Copy, const QString& Other)
{
    QDialog* Dialog = new QDialog(this);
    Dialog->setWindowTitle(Title);
    Dialog->setWindowIcon(windowIcon());

    QVBoxLayout* Layout = new QVBoxLayout(Dialog);

    // Message
    QLabel* MessageLabel = new QLabel(Message, Dialog);
    MessageLabel->setTextFormat(Qt::PlainText); // It may have the name of a file
    Layout->addWidget(MessageLabel);

    // Text
    QPlainTextEdit* TextEdit = new QPlainTextEdit(Dialog);
    TextEdit->setReadOnly(true);
    TextEdit->setFont(GUI_Main_Output_Log::Font_Fixed());
    TextEdit->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere); // A line with a long name of file is wrapped: its end says what the problem is
    TextEdit->setPlainText(Text);
    Layout->addWidget(TextEdit, 1);

    // Notes
    for (const QString& Note : Notes)
    {
        QLabel* NoteLabel = new QLabel(Note, Dialog);
        NoteLabel->setTextFormat(Qt::PlainText);
        NoteLabel->setWordWrap(true);
        NoteLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        Layout->addWidget(NoteLabel);
    }

    // Buttons
    QHBoxLayout* ButtonLayout = new QHBoxLayout;
    if (!Copy.isEmpty())
    {
        QPushButton* CopyButton = new QPushButton(Copy, Dialog);
        connect(CopyButton, &QPushButton::clicked, Dialog, [Text]() { QGuiApplication::clipboard()->setText(Text); });
        ButtonLayout->addWidget(CopyButton);
    }
    if (!Other.isEmpty())
    {
        QPushButton* OtherButton = new QPushButton(Other, Dialog);
        connect(OtherButton, &QPushButton::clicked, Dialog, &QDialog::accept);
        ButtonLayout->addWidget(OtherButton);
    }
    ButtonLayout->addStretch(1);
    QPushButton* CloseButton = new QPushButton(tr("&Close"), Dialog);
    CloseButton->setDefault(true);
    connect(CloseButton, &QPushButton::clicked, Dialog, &QDialog::reject);
    ButtonLayout->addWidget(CloseButton);
    Layout->addLayout(ButtonLayout);

    // Size of the dialog: the one its text needs, with the long lines wrapped, limited by the screen
    const QFontMetrics Metrics(TextEdit->font());
    const QStringList Lines = Text.split(QLatin1Char('\n'));
    int Columns = Text_Columns_Min;
    for (const QString& Line : Lines)
        Columns = qMax(Columns, qMin((int)Line.size(), Text_Columns_Max));
    int Count = 1;
    for (const QString& Line : Lines)
        Count += 1 + (int)Line.size() / Columns;
    Count = qBound(Text_Lines_Min, Count, Text_Lines_Max);
    const int Frame = Metrics.lineSpacing() + TextEdit->verticalScrollBar()->sizeHint().width(); // Margins and scroll bar of the text
    QSize Size = Dialog->sizeHint() - TextEdit->sizeHint() + QSize(Metrics.horizontalAdvance(QLatin1Char('0')) * Columns + Frame, Metrics.lineSpacing() * Count + Frame / 2);
    if (const QScreen* Screen = screen())
        Size = Size.boundedTo(Screen->availableGeometry().size() * 2 / 3);
    Dialog->resize(Size);
    return Dialog;
}

//---------------------------------------------------------------------------
bool GUI_Main::Text_Show(const QString& Title, const QString& Message, const QString& Text, const QStringList& Notes, const QString& Copy, const QString& Other)
{
    const QPointer<QDialog> Dialog = Text_Create(Title, Message, Text, Notes, Copy, Other);
    const bool IsOther = Dialog->exec() == QDialog::Accepted;
    delete Dialog;
    return IsOther;
}

//---------------------------------------------------------------------------
void GUI_Main::Errors_Show(const QString& Name, const QString& Text, const QStringList& Hints)
{
    // If something is done at the end of the queue (e.g. the computer is stopped) nobody may be there: nothing waits for the closing of the dialog
    QDialog* Dialog = Text_Create(tr("RAWcooked - Errors"), tr("What went wrong while %1:").arg(Name), Text, Hints, QString(), tr("Show &log"));
    Dialog->setObjectName(QStringLiteral("Errors"));
    Dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(Dialog, &QDialog::accepted, this, [this]() { View_Refresh(View_Log); });
    if (After != After_Nothing)
        Dialog->show();
    else
        Dialog->exec();
}

//---------------------------------------------------------------------------
void GUI_Main::Command_Show(const QString& Command, const QString& FileName)
{
    // The command does not work without the file written for it, and deletes it after its use
    QStringList Notes;
    if (FileName.isEmpty())
        Notes << tr("The reversibility data file was written in the temporary directory of the system, the command needs it and deletes it after its use.");
    else
        Notes << tr("The reversibility data file was written, the command needs it and deletes it after its use:") << QDir::toNativeSeparators(FileName);

    Text_Show(tr("RAWcooked - FFmpeg command"), tr("FFmpeg command which would be used for the encoding:"), Command, Notes, tr("Cop&y"), QString());
}

//---------------------------------------------------------------------------
void GUI_Main::OnFiles_Track_Activated(size_t Package, size_t Track)
{
    if (Package >= Packages.size() || Track >= Packages[Package].Tracks.size())
        return;
    const gui_track& Activated = Packages[Package].Tracks[Track];
    if (Activated.Fields.empty())
    {
        Status_Set(tr("%1 has no metadata to show").arg(Activated.Name)); // The Metadata view does not have it
        return;
    }
    View_Refresh(View_Metadata);
    Metadata->Track_Show(Package, Track);
}
