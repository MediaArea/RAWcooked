/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Help.h"
#include "GUI/Qt/GUI_Job.h"
#include "GUI/Qt/GUI_Main_Output_Log.h"
#include "GUI/Qt/GUI_Options.h"
#include <QDialogButtonBox>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QKeySequence>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QVBoxLayout>
//---------------------------------------------------------------------------

//***************************************************************************
// Texts
//***************************************************************************

//---------------------------------------------------------------------------
// The texts of the library are the same for the whole life of the program
static const QString& Options_Text()
{
    static QString Text;
    if (Text.isEmpty())
        Text = GUI_Job::Help_Options();
    return Text;
}

//---------------------------------------------------------------------------
static const QString& Edits_Text()
{
    static QString Text;
    if (Text.isEmpty())
        Text = GUI_Job::Help_Edits();
    return Text;
}

//---------------------------------------------------------------------------
static const QString& Rules_Text()
{
    static QString Text;
    if (Text.isEmpty())
        Text = GUI_Job::Help_Rules();
    return Text;
}

//---------------------------------------------------------------------------
// Shortcut as the menus of this platform show it
static QString Key(const QKeySequence& Sequence)
{
    return Sequence.toString(QKeySequence::NativeText).toHtmlEscaped();
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Help::GUI_Help(QWidget* Parent)
    : QDialog(Parent)
{
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    setWindowTitle(tr("RAWcooked - Help"));

    // The keys starting the edition of a value, as the keyboards of the platform name it, and an analysis, as in the menu
    #ifdef Q_OS_MACOS
        const QString EditKey = Key(Qt::Key_Return);
        const QString AnalyzeKey = Key(QKeySequence(QKeySequence::Refresh));
        const QString PreferencesNote;
    #else
        const QString EditKey = tr("Enter");
        const QString AnalyzeKey = Key(Qt::Key_F5);
        const QString PreferencesNote = tr("; in the application menu on macOS");
    #endif

    Central = new QTabWidget(this);
    HowTo = new QTextBrowser(this);
    HowTo->setOpenExternalLinks(true);
    HowTo->setHtml(tr(
        "<p><b>Open</b> a directory or files with <i>File &gt; Open directory...</i> (%1) or <i>File &gt; Open file(s)...</i> (%2), or drop them on the window. "
        "What is opened in one go is a <b>package</b>, the unit of work: each directory is a package, files opened together are one package. "
        "A package is either uncompressed content, to encode, or a Matroska file made by RAWcooked, to decode or to check. "
        "When a package is opened, only the first and the last files of each sequence are read; the <i>Metadata</i> view reads all of them in the background when it is shown. "
        "<i>Actions &gt; Analyze again</i> (%3) reads all the files again, in the background too.</p>"
        "<p>A <b>track</b> is a sequence of image files, shown as one line (template of the file names, first and last numbers), or a single file (audio, video, or an image alone). "
        "The other files of the package are attachments.</p>"
        "<p>The <b>views</b> (menu <i>View</i> or tool bar): <i>Files</i> lists the packages with their tracks, their attachments and the status of the last operation; "
        "<i>Metadata</i> shows the fields of each track (a double click on a track in <i>Files</i>, or %4, goes to it); <i>Log</i> keeps the commands and the messages of all the operations. "
        "A click on the header of a column of <i>Files</i> sorts the packages (again: the other order, then the order of their opening). With several packages, the filter over the list (<i>View &gt; Filter</i>, %7) shows only some of them: "
        "an action without selection is then for the packages which are shown (<i>Save modified metadata</i> and <i>Close all</i> are always for all of them). "
        "<i>File &gt; Close</i> (%8) or the Delete key closes the selected packages: their files are not changed.</p>"
        "<p style=\"margin-bottom:4px;\"><b>Metadata</b> is shown once for all the files of a track. A field shows:</p>"
        "<ul style=\"margin-top:0px;\">"
        "<li>its value, if it is the same in all the files;</li>"
        "<li><code>first&nbsp;--&gt;&nbsp;last</code>, if the value increases from the first file to the last one (e.g. frame number, date and time);</li>"
        "<li><code>first&nbsp;...&nbsp;last</code> for other values which differ.</li>"
        "</ul>"
        "<p><b>Edit</b> a field which can be edited (they are listed in the tab <i>Metadata fields</i>) in the <i>Metadata</i> view: double-click its value, press %4 or just type. "
        "An empty value means that the field is not set. The new value is for all the files of the track. "
        "Modified fields are highlighted, they are written in the files by <i>File &gt; Save modified metadata</i> (%5); until then, the Delete key or the context menu reverts them. "
        "The save runs in the background: the line of the package in <i>Files</i> shows its progress, with a button for canceling it (the file being written is finished first), "
        "the window stays usable and the other packages can be opened, edited and encoded meanwhile; the package being saved can not be changed, analyzed, encoded or closed. "
        "If a file is used by another program, a question lets you retry when the file is free, ignore this file or abort the save.</p>"
        "<p><b>Rules</b> about the metadata of DPX files (requirements of the format, FADGI guidelines; they are listed in the tab <i>Rules</i>) are chosen in <i>%9 &gt; Rules</i>, "
        "or in <i>Options &gt; Temporary preferences (for this session only) &gt; Rules</i>. "
        "In the <i>Metadata</i> view a mark is shown before a field violating an active rule set (its tool tip says the rule and the count of files), "
        "each track has the count of files in violation per rule set, <i>Violations only</i> shows only these fields, and a value violating an active rule set is refused when a field is edited.</p>"
        "<p><b>Templates</b> are sets of values for the fields, in the menu <i>Templates</i> of the <i>Metadata</i> view. "
        "A template sets its values as modified values of the fields of the track shown (the track of the selected line), as if they were typed: they are checked and highlighted the same way, and written by the save only. "
        "<i>Save edits as template...</i> makes a template from the modified fields of the track, <i>Manage templates...</i> lists the templates and changes their values and their names. "
        "A value may have the variables <code>%FileName%</code>, <code>%FramePosition%</code> and <code>%FrameCount%</code>, replaced for each file when the metadata is saved "
        "(the context menu of the field <i>Image filename</i> has <i>Set from file name</i>). "
        "A template is a file which the command line program reads with <code>--edit-file</code>.</p>"
        "<p><b>Reports</b>: the menu <i>Reports</i> writes a file about the files of the selected package, after an analysis of the package: "
        "the rules of the active rule sets violated by each file (CSV), the issues in the numbering of the files of each track (the first one of each kind, or all of them; CSV), "
        "the metadata of each file (CSV, or JSON if the name of the file ends with <code>.json</code>), "
        "or the CRC-32C of the image data of each file, as embARC (CSV). "
        "The checksums of the frames (framemd5) are computed by FFmpeg, which reads the content of the package after the analysis, without encoding it: "
        "FFmpeg is needed, the package must be one which can be encoded, and the file is the one that <code>--framemd5</code> writes during an encoding. "
        "The reports are written in the background, one after the other, they do not wait for the encodings, decodings and checks of the queue.</p>"
        "<p><b>Encode</b>: <i>Actions &gt; Encode...</i> (%6) compresses each selected package (all of them if none is selected) to a Matroska file, "
        "by default with FFV1 for the video and FLAC for the audio. FFmpeg is needed. "
        "<i>Actions &gt; Show the FFmpeg command...</i> shows the FFmpeg command instead of running it.</p>"
        "<p><b>Decode</b>: <i>Actions &gt; Decode</i> restores the original files, with their times and their permissions, next to the Matroska file, <i>Actions &gt; Decode to...</i> in another directory. "
        "<i>Actions &gt; Check</i> checks that the Matroska file can be decoded to the original files: the decoded files are compared with the hashes of the original files if the Matroska file has them, else only the decoding is checked. "
        "<i>Actions &gt; Check against the original files...</i> compares the decoded files with the original files, in the directory which is chosen.</p>"
        "<p><b>Queue</b>: the encodings, the decodings, the checks and the reports run in the background: the encodings, the decodings and the checks one after the other, or several at the same time if the preferences allow it, the reports one at a time beside them. The line of the package in <i>Files</i> shows what is being done and the progress of the whole operation, with buttons for pausing and canceling, and for changing the order of the waiting ones. Each one keeps the preferences as they were when it was put in the queue. "
        "The progress of all of them is in the status bar and in the title of the window; the menu <i>Actions</i> pauses or cancels all of them, shows their summary (results, sizes, durations) and the history of all the operations, also the ones of the previous sessions, "
        "the failed and canceled ones can be put again in the queue from the summary, "
        "and, with <i>When the queue has finished</i>, quits, puts the computer to sleep or shuts it down at their end. If the window is closed before, what is not finished can be proposed at the next start. "
        "A question is asked before the start if a disk may not have enough free space; the queue is paused if a disk is nearly full, and goes on when there is space again. "
        "When another program is used, a notification of the system says that the queue, the saves of metadata or the analyses have finished, that an operation failed, that the queue is paused or that an answer is needed (it can be disabled in the preferences).</p>"
        "<p><b>Options</b> of the command line program are in the preferences (<i>%9</i>%10), "
        "with a field for the options without a control of their own; they are described in the tab <i>Options</i>. "
        "The license key has its own dialog (<i>Options &gt; License...</i>).</p>"
        ).arg(Key(Qt::CTRL | Qt::Key_D), Key(Qt::CTRL | Qt::Key_O), AnalyzeKey, EditKey, Key(Qt::CTRL | Qt::Key_S), Key(Qt::CTRL | Qt::Key_E),
            Key(QKeySequence(QKeySequence::Find)), Key(Qt::CTRL | Qt::Key_W), GUI_Options::Preferences_Path().toHtmlEscaped(), PreferencesNote));
    Central->addTab(HowTo, tr("How to"));
    // Lines as long as the ones of the text of the library
    Central->addTab(Text_Create(tr(
        "This is the help of the command line program. In the preferences, the label of a\n"
        "control has the name of its option; the actions and the reports of the menus give\n"
        "the options they need themselves (e.g. --check, --edit, --rules-report).") + QStringLiteral("\n\n") + Options_Text()), tr("Options"));
    Central->addTab(Text_Create(Edits_Text()), tr("Metadata fields"));
    Central->addTab(Text_Create(Rules_Text()), tr("Rules"));

    QDialogButtonBox* Buttons = new QDialogButtonBox(this);
    Close = Buttons->addButton(tr("&Close"), QDialogButtonBox::RejectRole);
    Close->setDefault(true);
    connect(Buttons, &QDialogButtonBox::rejected, this, &GUI_Help::close);

    QVBoxLayout* L = new QVBoxLayout();
    L->addWidget(Central);
    L->addWidget(Buttons);
    setLayout(L);

    // Sized from the fonts: the 80 columns of the texts of the library are visible and the lines of the how-to are not short; within the screen
    const QFontMetrics Metrics(GUI_Main_Output_Log::Font_Fixed());
    QSize Size(qMax(Metrics.horizontalAdvance(QString(92, QLatin1Char('0'))), fontMetrics().averageCharWidth() * 110), Metrics.lineSpacing() * 30);
    if (const QScreen* Screen = Parent ? Parent->screen() : QGuiApplication::primaryScreen())
        Size = Size.boundedTo(Screen->availableGeometry().size() * 9 / 10);
    resize(Size);
}

//***************************************************************************
// Events
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Help::showEvent(QShowEvent* Event)
{
    QDialog::showEvent(Event);

    // The first time, as high as the how-to needs for being read without scrolling, within the screen
    if (HowTo_IsFitted || Central->currentWidget() != HowTo)
        return;
    HowTo_IsFitted = true;
    const QScreen* Screen = screen();
    const int Height_Max = Screen ? Screen->availableGeometry().height() * 9 / 10 : height();
    for (int i = 0; i < 4; i++) // More than once: the text is wider when its scroll bar goes away
    {
        const int Missing = HowTo->verticalScrollBar()->maximum();
        if (Missing <= 0 || height() >= Height_Max)
            break;
        resize(width(), qMin(height() + Missing, Height_Max));
    }
    adjustPosition(parentWidget()); // Still centered on its parent
}

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
QWidget* GUI_Help::Text_Create(const QString& Text)
{
    QPlainTextEdit* Edit = new QPlainTextEdit(this);
    Edit->setReadOnly(true);
    Edit->setFont(GUI_Main_Output_Log::Font_Fixed());
    Edit->setLineWrapMode(QPlainTextEdit::NoWrap);
    Edit->setPlainText(Text);
    return Edit;
}
