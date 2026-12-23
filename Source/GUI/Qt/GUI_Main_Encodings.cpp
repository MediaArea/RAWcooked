/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_Job.h"
#include "GUI/Qt/GUI_Worker.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Main_Metadata.h"
#include "GUI/Qt/GUI_Main_Output_Log.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QStackedWidget>
#include <QTimer>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Period of the update of the progress of the queue (ms)
static const int Encodings_Period = 250;

//---------------------------------------------------------------------------
// A canceled save which does not end: delay (ms) before the window offers to stop it when no file is being written,
// and time without message of its process (ms) after which the process is said not to answer
static const int Save_Stop_Delay = 10000;
static const int Save_Silent_Delay = 30000;

//---------------------------------------------------------------------------
// Warnings shown with a question, more of them are in the details
static const int Warnings_Max = 20;
static const int Warnings_Short = 10;

//***************************************************************************
// Packages
//***************************************************************************

//---------------------------------------------------------------------------
size_t GUI_Main::Package_Find(quint64 Id) const
{
    for (size_t Pos = 0; Pos < Packages.size(); Pos++)
        if (Packages[Pos].Id == Id)
            return Pos;
    return Packages.size();
}

//---------------------------------------------------------------------------
bool GUI_Main::IsEncoding(size_t Package) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    return std::any_of(Encodings.begin(), Encodings.end(), [Id](const encoding& Encoding) { return Encoding.Id == Id; });
}

//---------------------------------------------------------------------------
bool GUI_Main::IsSaving(size_t Package) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    return std::any_of(Saves.begin(), Saves.end(), [Id](const save& Save) { return Save.Id == Id; });
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main::Idle(std::vector<size_t> List) const
{
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return IsEncoding(Pos) || IsSaving(Pos) || IsAnalyzing(Pos); }), List.end());
    return List;
}

//---------------------------------------------------------------------------
void GUI_Main::Workers_Timer()
{
    const bool IsRunning = std::any_of(Encodings.begin(), Encodings.end(), [](const encoding& Encoding) { return Encoding.Worker != nullptr; })
                        || std::any_of(Saves.begin(), Saves.end(), [](const save& Save) { return Save.Worker != nullptr; })
                        || std::any_of(Analyses.begin(), Analyses.end(), [](const analysis& Analysis) { return Analysis.Worker != nullptr; });
    if (!IsRunning && !Space_IsHeld) // Held: the free space is read
        Encodings_Timer->stop();
    else if (!Encodings_Timer->isActive())
        Encodings_Timer->start(Encodings_Period);
}

//***************************************************************************
// Questions of a process
//***************************************************************************

//---------------------------------------------------------------------------
bool GUI_Main::Overwrite_IsLog(const QString& FileName, const QStringList& Arguments)
{
    // The log file of the preferences is replaced by each operation: the user chose it for this. The preferences may have changed since the operation was queued
    const QString Log_FileName = GUI_Options::Log_FileName(Arguments);
    return !Log_FileName.isEmpty() && Path_Key(FileName, false) == Path_Key(Log_FileName, false);
}

//---------------------------------------------------------------------------
QMessageBox* GUI_Main::Worker_Overwrite_Box(const QString& About, const QString& Question, bool CanApplyToAll)
{
    QMessageBox::StandardButtons Buttons = QMessageBox::Yes | QMessageBox::No;
    button_texts Texts = { { QMessageBox::Yes, tr("&Replace") }, { QMessageBox::No, tr("&Keep") } };
    if (CanApplyToAll)
    {
        Buttons |= QMessageBox::YesToAll | QMessageBox::NoToAll;
        Texts.push_back({ QMessageBox::YesToAll, tr("Replace &all") });
        Texts.push_back({ QMessageBox::NoToAll, tr("Keep a&ll") });
    }
    QMessageBox* Box = Message_Create(this, QMessageBox::Question, Question, Buttons, QMessageBox::No, Texts);
    Box->setInformativeText(About);
    return Box;
}

//---------------------------------------------------------------------------
bool GUI_Main::Worker_Ask_Overwrite(const QString& About, const QString& FileName, const QString& ExtraText, const QStringList& Arguments, bool CanApplyToAll, bool& ApplyToAll, QString& Log_Text)
{
    ApplyToAll = false;
    if (Overwrite_IsLog(FileName, Arguments))
    {
        Log_Text = tr("File '%1' already exists. Replace it? Replace (log file of the preferences)").arg(FileName);
        return true;
    }

    const QString Question = tr("File '%1' already exists%2. Replace it?").arg(FileName, ExtraText);
    const QPointer<QMessageBox> Box = Worker_Overwrite_Box(About, Question, CanApplyToAll);
    Notify(tr("An answer is needed.") + QLatin1Char('\n') + About);
    const QMessageBox::StandardButton Answer = (QMessageBox::StandardButton)Box->exec();
    const QAbstractButton* Button = Box ? Box->button(Answer) : nullptr;
    Log_Text = Question + QLatin1Char(' ') + (Button ? Button_Text(Button) : tr("No"));
    delete Box;
    ApplyToAll = Answer == QMessageBox::YesToAll || Answer == QMessageBox::NoToAll;
    return Answer == QMessageBox::Yes || Answer == QMessageBox::YesToAll;
}

//---------------------------------------------------------------------------
QMessageBox* GUI_Main::Worker_Question_Box(const QString& About, const QString& Text, const QString& Warnings_Text)
{
    // The question may be about warnings the job just wrote (the log has them at the end of the operation)
    const QStringList Warnings = Warnings_Text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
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
    if (Text.startsWith(QLatin1String("Do you want to continue")) || Text.endsWith(QLatin1String(" Continue?")))
        Texts = { { QMessageBox::Yes, tr("&Continue") }, { QMessageBox::No, tr("&Stop") } };
    QMessageBox* Box = Message_Create(this, QMessageBox::Question, Text_Full, QMessageBox::Yes | QMessageBox::No, QMessageBox::No, Texts);
    Box->setInformativeText(About);
    if (!Details.isEmpty())
        Box->setDetailedText(Details);
    return Box;
}

//---------------------------------------------------------------------------
bool GUI_Main::Worker_Ask_Question(const QString& About, const QString& Text, const QString& Warnings_Text, QString& Log_Text)
{
    const QPointer<QMessageBox> Box = Worker_Question_Box(About, Text, Warnings_Text);
    Notify(tr("An answer is needed.") + QLatin1Char('\n') + About);
    Box->exec();
    const bool IsYes = Box && Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::Yes);
    const QAbstractButton* Button = Box ? Box->button(IsYes ? QMessageBox::Yes : QMessageBox::No) : nullptr;
    Log_Text = Text + QLatin1Char(' ') + (Button ? Button_Text(Button) : tr("No"));
    delete Box;
    return IsYes;
}

//---------------------------------------------------------------------------
size_t GUI_Main::Encodings_Max() const
{
    const uint Value = Options.Value(QStringLiteral("EncodingsMax")).toUInt();
    return Value ? (size_t)Value : 1;
}

//***************************************************************************
// Queue
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Encodings_Add(const std::vector<operation>& List)
{
    // The arguments come from the preferences as they are now, as the choices made for the encoding
    std::vector<encoding> New;
    volume_cache Volumes;
    for (const operation& Operation : List)
    {
        if (Operation.Package >= Packages.size() || IsEncoding(Operation.Package) || IsAnalyzing(Operation.Package))
            continue;
        encoding Encoding;
        Encoding.Operation = Operation;
        Encoding.Id = Packages[Operation.Package].Id;
        Encoding_Files_Set(Encoding, Operation.Inputs);
        Encoding.Arguments = Operation_Arguments(Encoding.Operation);
        Space_Set(Encoding, Volumes);
        New.push_back(Encoding);
    }
    if (!New.empty() && Space_Ask(New, Volumes))
        Encodings_Add(New);
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Files_Set(encoding& Encoding, const QStringList& Files)
{
    operation& Operation = Encoding.Operation;
    Operation.Inputs = Files;
    if (Operation.Kind != operation::Check || Files.size() < 2)
        return;
    Encoding.Files = Files;
    Operation.Inputs = QStringList(Files.front());
    Operation.Parts = (size_t)Files.size();
}

//---------------------------------------------------------------------------
void GUI_Main::Encodings_Add(const std::vector<encoding>& List)
{
    if (Close_Requested)
        return; // The window was closed under a question about these operations: nothing would start them

    // A new series
    if (Encodings.empty())
    {
        Summary.clear();
        Queue_IsHeld = false;
    }

    operation_count Added, Queued;
    for (const encoding& Item : List)
    {
        const size_t Pos = Package_Find(Item.Id);
        if (Pos >= Packages.size() || IsEncoding(Pos))
            continue;
        encoding Encoding = Item;
        const gui_package& Package = Packages[Pos];
        Encoding.Size = Package.FileSize();
        Encoding.Directories.clear();
        path_cache Cache;
        if (Encoding.IsFromFiles())
        {
            for (const QString& Input : Package.Inputs)
                for (QString Key = Package.IsDirectory ? Path_Key(Input, true, &Cache) : Path_Key_Parent(Path_Key(Input, false, &Cache)); !Key.isEmpty() && !Encoding.Directories.contains(Key); Key = Path_Key_Parent(Key))
                    Encoding.Directories << Key;
        }
        else
        {
            // As for an encoding: the work is about the uncompressed content
            quint64 Decoded = 0;
            for (const gui_compressed& Compressed : Package.Compressed)
            {
                Decoded += Compressed.DecodedSize;
                if (Compressed.HasReversibilityData)
                    Encoding.Compressed_Size += Compressed.FileSize;
            }
            Encoding.Size = qMax(Encoding.Compressed_Size ? Encoding.Compressed_Size : Encoding.Size, Decoded);

            // Directories of the decoded files, or of the original files for a check against them
            QStringList Directories;
            if (!Encoding.Operation.Output.isEmpty())
                Directories << Encoding.Operation.Output;
            else if (Encoding.Operation.Kind == operation::Decode)
                for (const QString& FileName : Encoding.Operation.Inputs.isEmpty() ? Compressed_Files(Package) : Encoding.Operation.Inputs)
                    Directories << FileName + QStringLiteral(".RAWcooked");
            for (const QString& Directory : Directories)
                Encoding.Directories << Path_Key(Directory, true, &Cache);
        }
        Queue_Forget(Package, Encoding.Operation); // Not twice
        Encodings.push_back(Encoding);
        Added.Add(Encoding.Operation.Kind);
    }

    Analyses_Start(); // Without the ones of these packages
    Encodings_Start();
    for (const encoding& Encoding : Encodings)
        if (!Encoding.Worker)
            Queued.Add(Encoding.Operation.Kind);
    if (Queued.All() && Queue_IsHeld)
        Status_Set(tr("The queue is paused, %1 waiting").arg(Queued.Text()));
    else if (Queued.All())
        Status_Set(tr("%1 waiting in the queue").arg(Queued.Text()));
    else if (Added.All())
        Status_Set(tr("%1 started").arg(Added.Text()));
    Files->Refresh();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encodings_Start()
{
    if (Close_Requested)
        return; // Nothing new while the window waits for the end of the queue

    // The reports are beside the other operations, one at a time
    size_t Running[2] = {};
    for (const encoding& Encoding : Encodings)
        if (Encoding.Worker)
            Running[Encoding.IsReport()]++;
    const size_t Max[2] = { Queue_IsHeld ? 0 : Encodings_Max(), (size_t)(Queue_IsHeld ? 0 : 1) };
    if (!Running[0] && !Running[1])
        Queue_Clock.start();
    for (encoding& Encoding : Encodings)
    {
        Encoding.IsBlocked = false;
        if (Encoding.Worker || Running[Encoding.IsReport()] >= Max[Encoding.IsReport()])
            continue;
        if (Encoding_IsBlocked(Encoding))
        {
            Encoding.IsBlocked = true;
            continue;
        }
        Encoding_Start(Encoding);
        if (Encoding.Worker)
            Running[Encoding.IsReport()]++;
    }

    Workers_Timer();
    Queue_Save();
    Queue_Update();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
// Reversibility data file chosen by the user, empty if it is the default one, whose name is different for each process
QString GUI_Main::Reversibility_FileName(const QStringList& Arguments)
{
    // What follows --encode is the files and the options of the encoder, which has a -r too
    for (auto i = Arguments.lastIndexOf(QStringLiteral("--encode")) - 2; i >= 0; i--)
        if (Arguments[i] == QLatin1String("--rawcooked-file-name") || Arguments[i] == QLatin1String("-r"))
            return Arguments[i + 1];
    return QString();
}

//---------------------------------------------------------------------------
bool GUI_Main::Encoding_IsBlocked(const encoding& Encoding) const
{
    // A reversibility data file with a fixed name is for one encoding at a time
    const QString FileName = Encoding.Operation.Kind == operation::Encode ? Reversibility_FileName(Encoding.Arguments) : QString();
    if (!FileName.isEmpty() && std::any_of(Encodings.begin(), Encodings.end(), [&FileName](const encoding& Other)
    {
        if (!Other.Worker || Other.Operation.Kind != operation::Encode)
            return false;
        const QString Other_FileName = Reversibility_FileName(Other.Arguments);
        return !Other_FileName.isEmpty() && Path_Key(Other_FileName, false) == Path_Key(FileName, false);
    }))
        return true;

    // 2 decodings may have files with the same names for the same directory, and the files of a decoding in progress can not be encoded, be in a report nor be the original files of a check
    const auto IsDecode = [](const encoding& Item) { return Item.Operation.Kind == operation::Decode; };
    return std::any_of(Encodings.begin(), Encodings.end(), [&](const encoding& Other)
    {
        return Other.Worker && (IsDecode(Other) || IsDecode(Encoding))
            && std::any_of(Encoding.Directories.begin(), Encoding.Directories.end(), [&Other](const QString& Directory) { return Other.Directories.contains(Directory); });
    });
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Start(encoding& Encoding)
{
    const size_t Pos = Package_Find(Encoding.Id);
    if (Pos >= Packages.size())
        return; // Not expected: a package is not closed while it is in the queue

    operation& Operation = Encoding.Operation;
    Operation.Package = Pos;
    QStringList Arguments = Encoding.Arguments;
    if (Encoding.IsFromFiles())
    {
        // What the run changes in a file which has the name of the output
        const QFileInfo Info(Operation.Output);
        Operation.Output_Existed = Info.exists();
        Operation.Output_Size = Info.size();
        Operation.Output_Time = Info.lastModified();
    }
    else if (Operation.Parts > 1)
    {
        // Next file of the check, in place of the first one
        Operation.Inputs = QStringList(Encoding.Files.at((int)Operation.Part));
        const auto File = Arguments.lastIndexOf(QStringLiteral("--file"));
        if (File >= 0 && File + 1 < Arguments.size())
            Arguments[File + 1] = Operation.Inputs.front();
    }

    // Process
    GUI_Worker* Worker = new GUI_Worker(this);
    Worker->Arguments = Arguments;
    Worker->AnalyzeOnly = Encoding.IsReport() && Operation.Which != operation::Report_FrameMd5; // Nothing but the report is written; the checksums are computed by FFmpeg after the analysis
    Worker->Overwrite = Operation.Kind == operation::Encode || (Encoding.IsReport() && !Worker->AnalyzeOnly && Operation.Output_IsReplaced); // Accepted by the user when the output file was chosen, or when the operation was proposed again
    const quint64 Id = Encoding.Id;
    const auto About = [this, Id](bool IsFile) -> QString
    {
        for (const encoding& Item : Encodings)
        {
            const size_t Package = Package_Find(Id);
            if (Item.Id != Id || Package >= Packages.size())
                continue;
            operation Operation = Item.Operation;
            Operation.Package = Package; // Other packages may have been closed meanwhile
            QString Text = Operation_Title(Operation);
            if (IsFile && Operation.Kind == operation::Decode)
            {
                // The library names a decoded file from the directory of the decoded files
                const QString Directory = Decode_Directory(Operation);
                Text += QLatin1Char('\n') + (Directory.isEmpty() ? tr("Directory of the decoded files: next to each Matroska file.") : tr("Directory of the decoded files: %1").arg(QDir::toNativeSeparators(Directory)));
            }
            return Text;
        }
        return QString();
    };
    const auto Answered = [this, Id](bool IsYes, const QString& Log_Text)
    {
        for (encoding& Item : Encodings)
            if (Item.Id == Id && Item.Worker)
            {
                if (!IsYes)
                    Item.Refused = true; // If the operation stops there, it is the choice of the user, not a failure
                if (!Item.Worker->IsCanceled()) // Else the question was closed without answer
                    Item.Log += Item.Worker->Log_Take() + Log_Text + QLatin1Char('\n');
            }
    };
    const QString Replaced = Encoding.IsReport() && Operation.Output_IsReplaced ? Operation.Output : QString(); // The previous report stays until the new one is written
    Worker->Ask_Overwrite = [this, About, Answered, Arguments, Replaced](const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)
    {
        QString Log_Text;
        bool IsYes = true;
        if (!Replaced.isEmpty() && Path_Key(FileName, false) == Path_Key(Replaced, false))
        {
            ApplyToAll = false;
            Log_Text = tr("File '%1' already exists. Replace it? Replace (accepted when the file was chosen)").arg(FileName);
        }
        else
            IsYes = Worker_Ask_Overwrite(About(true), FileName, ExtraText, Arguments, CanApplyToAll, ApplyToAll, Log_Text);
        Answered(IsYes, Log_Text);
        return IsYes;
    };
    Worker->Ask_Question = [this, About, Answered](const QString& Text, const QString& Warnings_Text)
    {
        QString Log_Text;
        const bool IsYes = Worker_Ask_Question(About(false), Text, Warnings_Text, Log_Text);
        Answered(IsYes, Log_Text);
        return IsYes;
    };
    connect(Worker, &GUI_Worker::Finished, this, [this, Worker]() { Encoding_Finished(Worker); });
    Encoding.Worker = Worker;
    Encoding.Refused = false;
    Worker->Start();
    Encoding.Log = Log_Begin_Text(Operation, *Worker->Results());
    if (!Operation.Part)
        Encoding.Start = QDateTime::currentDateTime();
}

//---------------------------------------------------------------------------
void GUI_Main::Encodings_CancelAll()
{
    // The queue first: nothing new starts when a running one ends
    for (auto Encoding = Encodings.begin(); Encoding != Encodings.end();)
    {
        if (Encoding->Worker)
        {
            ++Encoding;
            continue;
        }
        Encoding_Removed(*Encoding);
        Encoding = Encodings.erase(Encoding);
    }
    for (encoding& Encoding : Encodings)
    {
        Encoding.IsCanceled = true;
        Encoding.Worker->Cancel();
    }
    if (Encodings.empty())
        Queue_End(true);
    Queue_Save();
    Queue_Update();
    Files->Refresh();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Removed(const encoding& Encoding)
{
    const size_t Pos = Package_Find(Encoding.Id);
    if (Pos >= Packages.size())
        return;

    // In the summary: it can be put again in the queue from there
    gui_summary_item Item = Summary_Item(Encoding, Packages[Pos]);
    Item.Result = gui_summary_item::Result_Canceled;
    Item.Status = Operation_Canceled(Encoding.Operation.Kind);
    if (!Encoding.Operation.Part)
        Item.Start = QDateTime();
    else
    {
        // A check of several files which waits between 2 files: its first files were checked
        Check_Canceled(Packages[Pos], Encoding.Checks);
        Item.Status = Packages[Pos].Status;
        if (!Encoding.ErrorText.isEmpty())
        {
            Item.Result = gui_summary_item::Result_Failed;
            Item.Details = Encoding.ErrorText;
            Item.Hints = Encoding.Hints;
        }
    }
    Summary.push_back(Item);
    if (Item.Start.isValid())
        History_Add(Item);
    if (Encoding.IsReport() || Encoding.Operation.Part)
        return; // A report does not change what the package shows
    Packages[Pos].Status = Item.Status;
    Packages[Pos].IsError = false;
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Pause(quint64 Id)
{
    for (encoding& Encoding : Encodings)
        if (Encoding.Id == Id && Encoding.Worker)
        {
            Encoding.Worker->Pause();
            Encoding.Space_IsPaused = false;
            Encoding.Space_IsResumed = false;
        }
    Queue_Update();
    Files->Encodings_Update();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Resume(quint64 Id)
{
    for (encoding& Encoding : Encodings)
        if (Encoding.Id == Id && Encoding.Worker)
        {
            Encoding.Worker->Resume();
            Encoding.Space_IsPaused = false;
            Encoding.Space_IsResumed = Space_IsHeld;
        }
    if (!Space_IsHeld) // Else the other ones still wait for the free space
        Queue_IsHeld = false; // The waiting ones follow it, as before the pause of all
    Encodings_Start();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Cancel(quint64 Id)
{
    const auto Find = [this, Id]() { return std::find_if(Encodings.begin(), Encodings.end(), [Id](const encoding& Encoding) { return Encoding.Id == Id; }); };
    auto Encoding = Find();
    if (Encoding == Encodings.end())
    {
        const auto Save = std::find_if(Saves.begin(), Saves.end(), [Id](const save& Item) { return Item.Id == Id; });
        if (Save == Saves.end())
            Analysis_Cancel(Id);
        else if (!Save->Worker || Save->Worker->IsCanceled()) // Nothing done yet, or what a canceled one waits for
            Save_Cancel(Id);
        else
        {
            // A part of the files may already have the new values. The save goes on while the question is shown
            const size_t Pos = Package_Find(Id);
            if (Message_Ask(QMessageBox::Question, tr("Cancel the save of the metadata of %1?").arg(Pos < Packages.size() ? Packages[Pos].Name() : QString()),
                            Save->Operation.Kind == operation::Analyze && Save->IsWritten() ? tr("All the files have the new values, only the analysis which reads them back is canceled.")
                                                                                            : tr("The file being written is finished first, the files already saved keep the new values."),
                            QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                            { { QMessageBox::Yes, tr("&Cancel the save") }, { QMessageBox::No, tr("C&ontinue") } }) == QMessageBox::Yes)
                Save_Cancel(Id); // Nothing if it ended meanwhile
        }
        return;
    }
    const size_t Pos = Package_Find(Id);

    // A queued one did nothing yet
    const operation::kind Kind = Encoding->Operation.Kind;
    if (!Encoding->Worker)
    {
        const bool IsStarted = Encoding->Operation.Part; // A check which waits between 2 files
        Encoding_Removed(*Encoding);
        Encodings.erase(Encoding);
        if (Pos < Packages.size())
            Status_Set(tr("%1: %2").arg(Packages[Pos].Name(), IsStarted ? Packages[Pos].Status : tr("removed from the queue")));
        if (Encodings.empty())
            Queue_End(true);
        Queue_Save();
        Queue_Update();
        Files->Refresh();
        Menu_Update();
        return;
    }

    // Hours of work are not canceled by a click alone. The operation goes on while the question is shown
    if (Encoding->Worker->IsCanceled())
        return;
    QString Text, Informative, Accept;
    switch (Kind)
    {
        case operation::Decode  : Text = tr("Cancel the decoding of %1?"); Informative = tr("The files already decoded stay."); Accept = tr("&Cancel the decoding"); break;
        case operation::Check   : Text = tr("Cancel the check of %1?"); Accept = tr("&Cancel the check"); break;
        case operation::Report  : Text = tr("Cancel the report about %1?"); Informative = tr("The report file is removed if it is incomplete."); Accept = tr("&Cancel the report"); break;
        default                 : Text = tr("Cancel the encoding of %1?"); Informative = tr("The Matroska file is removed if it is incomplete."); Accept = tr("&Cancel the encoding"); break;
    }
    if (Message_Ask(QMessageBox::Question, Text.arg(Pos < Packages.size() ? Packages[Pos].Name() : QString()), Informative,
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                    { { QMessageBox::Yes, Accept }, { QMessageBox::No, tr("C&ontinue") } }) != QMessageBox::Yes)
        return;
    Encoding = Find(); // It may have ended meanwhile
    if (Encoding == Encodings.end())
        return;
    if (!Encoding->Worker)
    {
        Encoding_Cancel(Id); // It waits between 2 files
        return;
    }
    Encoding->IsCanceled = true;
    Encoding->Worker->Cancel();
    Files->Encodings_Update();
    Menu_Update();
}

//---------------------------------------------------------------------------
bool GUI_Main::Encoding_View(size_t Package, encoding_view& View) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    for (size_t Pos = 0; Pos < Saves.size(); Pos++)
    {
        const save& Save = Saves[Pos];
        if (Save.Id != Id)
            continue;

        View = encoding_view();
        View.IsSave = true;
        View.Cancel = tr("Cancel the save");
        if (!Save.Worker)
        {
            View.IsQueued = true;
            View.Text = tr("Waiting"); // For the end of the other saves, not in the queue of the encodings
            return true;
        }
        quint64 Current, Total;
        Save.Worker->Progress(Current, Total, View.Details);
        if (Total || Save.Steps_Done)
            View.Percent = qBound(0, (int)(((double)Save.Steps_Done + (Total ? (double)Current / (double)Total : 0.0)) / (double)(Save.Steps_Done + 1 + Save.Next.size()) * 100), 99); // Of the whole save, as for the operations of the queue. The text says which step runs
        static const QLatin1String Analyzing("Analyzing files"); // Progress line of the library while it reads the files, also when it edits each of them
        if (Save.Operation.Kind == operation::Edit && View.Details.startsWith(Analyzing))
        {
            const gui_package& Edited = Packages[Package];
            View.Details = (Save.Operation.Track < Edited.Tracks.size() ? tr("Editing the files of %1").arg(Edited.Tracks[Save.Operation.Track].Name) : tr("Editing the files")) + View.Details.mid(Analyzing.size());
        }
        View.IsCanceling = Save.Worker->IsCanceled();
        if (View.IsCanceling)
        {
            View.Text = tr("Canceling...");
            QString Waiting;
            Save_Waiting(Save, &Waiting);
            View.Details = Waiting.at(0).toUpper() + Waiting.mid(1);
        }
        else if (Save_Question)
            View.Text = tr("Waiting for your answer");
        else
        {
            View.Text = Save.Operation.Kind == operation::Edit ? tr("Saving") : tr("Analyzing");
            if (View.Percent >= 0)
                View.Text = tr("%1 %2%").arg(View.Text).arg(View.Percent);
        }
        return true;
    }
    size_t Queued[2] = {}; // The reports have their own order
    for (const encoding& Encoding : Encodings)
    {
        const bool IsReport = Encoding.IsReport();
        if (!Encoding.Worker)
            Queued[IsReport]++;
        if (Encoding.Id != Id)
            continue;

        View = encoding_view();
        const size_t Queued_Pos = Queued[IsReport];
        if (!Encoding.Worker)
        {
            View.IsQueued = true;
            View.Cancel = tr("Remove from the queue");
            View.CanUp = Queued_Pos > 1;
            View.CanDown = std::any_of(&Encoding + 1, Encodings.data() + Encodings.size(), [IsReport](const encoding& Next) { return !Next.Worker && Next.IsReport() == IsReport; });
            View.Text = Queue_IsHeld ? tr("Paused (number %1 in the queue)").arg(Queued_Pos) : tr("Waiting (number %1 in the queue)").arg(Queued_Pos);
            if (Encoding.IsBlocked && !Queue_IsHeld)
                View.Details = tr("It starts after the end of the operation which uses the same directory or the same reversibility data file");
            return true;
        }
        switch (Encoding.Operation.Kind)
        {
            case operation::Decode  : View.Cancel = tr("Cancel the decoding"); break;
            case operation::Check   : View.Cancel = tr("Cancel the check"); break;
            case operation::Report  : View.Cancel = tr("Cancel the report"); break;
            default                 : View.Cancel = tr("Cancel the encoding");
        }
        const GUI_Worker* Worker = Encoding.Worker;
        quint64 Current, Total;
        Worker->Progress(Current, Total, View.Details);
        if (Encoding.Operation.Parts > 1 || Encoding_Phase_Part(Encoding) >= 0)
            View.Percent = qBound(0, (int)(Encoding_Part(Encoding) * 100), 99); // Of the whole operation, as in the status bar. The text says which phase runs
        if (Encoding.Operation.Parts > 1)
        {
            // All the files of the check
            const QString File = tr("File %1 of %2: %3").arg(Encoding.Operation.Part + 1).arg(Encoding.Operation.Parts).arg(QFileInfo(Encoding.Operation.Inputs.value(0)).fileName());
            View.Details = View.Details.isEmpty() ? File : File + QLatin1Char('\n') + View.Details;
        }
        View.IsPaused = Worker->IsPaused();
        View.IsCanceling = Worker->IsCanceled();
        if (View.IsCanceling)
            View.Text = tr("Canceling...");
        else
        {
            switch (Encoding_Phase(Encoding))
            {
                case GUI_Job::Phase_Files   : View.Text = tr("Analyzing"); break;
                case GUI_Job::Phase_Encoder : View.Text = tr("Encoding"); break;
                case GUI_Job::Phase_Check   : View.Text = Encoding.Operation.Kind == operation::Decode ? tr("Decoding") : tr("Checking"); break;
            }
            if (Encoding.Operation.Parts > 1)
                View.Text = tr("Checking");
            if (IsReport)
                View.Text = tr("Writing the report");
            if (View.Percent >= 0)
                View.Text = tr("%1 %2%").arg(View.Text).arg(View.Percent);
            if (View.IsPaused)
                View.Text = tr("Paused, %1").arg(View.Text.at(0).toLower() + View.Text.mid(1));
        }
        return true;
    }
    for (const analysis& Analysis : Analyses)
    {
        if (Analysis.Id != Id)
            continue;
        if (!Analysis.Worker && Analysis.Operation.IsAutomatic)
            return false; // Any other action comes first
        View = encoding_view();
        View.IsAnalysis = true;
        View.Cancel = tr("Cancel the analysis");
        if (!Analysis.Worker)
        {
            View.IsQueued = true;
            View.Text = tr("Waiting");
            return true;
        }
        quint64 Current, Total;
        Analysis.Worker->Progress(Current, Total, View.Details);
        if (Total)
            View.Percent = qBound(0, (int)((double)Current / (double)Total * 100), 99); // Not finished, as for the operations of the queue
        View.IsCanceling = Analysis.IsCanceled;
        View.Text = View.IsCanceling ? tr("Canceling...") : (View.Percent >= 0 ? tr("%1 %2%").arg(tr("Analyzing")).arg(View.Percent) : tr("Analyzing"));
        return true;
    }
    return false;
}

//---------------------------------------------------------------------------
void GUI_Main::OnEncodings_Timer()
{
    Queue_Tick();
    for (encoding& Encoding : Encodings)
        if (Encoding.Worker)
            Encoding.Log += Encoding.Worker->Log_Take();
    for (save& Save : Saves)
        if (Save.Worker)
            Save.Log += Save.Worker->Log_Take();
    for (analysis& Analysis : Analyses)
        if (Analysis.Worker)
            Analysis.Log += Analysis.Worker->Log_Take();

    // A canceled save which does not end: the window says what it waits for and, when it is closing, offers what can be done
    if (!Saves.empty() && Saves.front().Worker)
    {
        save& Save = Saves.front();
        const quint64 Messages = Save.Worker->Messages();
        Save.Silent = Messages == Save.Messages ? Save.Silent + 1 : 0;
        Save.Messages = Messages;
        if (Save.Worker->IsCanceled())
        {
            Save.Canceling++;
            Quit_Status();
            if (Close_Requested && !Save_Stop_Question && !QApplication::activeModalWidget())
            {
                const save_waiting Waiting = Save_Waiting(Save);
                if ((Waiting == Save_Waiting_Silent && Save.Stop_Offered < 2) || (Waiting == Save_Waiting_Job && !Save.Stop_Offered && Save.Canceling * Encodings_Period >= Save_Stop_Delay))
                {
                    Save.Stop_Offered = Waiting == Save_Waiting_Silent ? 2 : 1;
                    const quint64 Id = Save.Id;
                    QMetaObject::invokeMethod(this, [this, Id]() { Save_Stop_Ask(Id, true); }, Qt::QueuedConnection); // Not from the timer
                }
            }
        }
    }
    Space_Check();
    Files->Encodings_Update();
    if (!Analyses.empty() && Views->currentWidget() == Metadata)
        Metadata->Help_Update(); // Progress of the analysis for this view
    if (!Encodings.empty())
        Queue_Update();
}

//---------------------------------------------------------------------------
GUI_Main::save_waiting GUI_Main::Save_Waiting(const save& Save, QString* Text) const
{
    const size_t Pos = Package_Find(Save.Id);
    const QString Name = Pos < Packages.size() ? Packages[Pos].Name() : QString();
    QString FileName;
    const quint32 Writing = Save.Worker ? Save.Worker->Writing(FileName) : 0;
    FileName = QDir::toNativeSeparators(FileName);
    const int Silent = Save.Silent * Encodings_Period;
    if (Silent >= Save_Silent_Delay)
    {
        if (Text)
            *Text = tr("the process of the save of %1 has not answered for %2 seconds").arg(Name, QString::number(Silent / 1000))
                  + (Writing ? tr(", it was writing %1").arg(FileName) : QString());
        return Writing ? Save_Waiting_SilentFile : Save_Waiting_Silent;
    }
    if (Writing)
    {
        if (Text)
            *Text = Writing == 1 ? tr("waiting for the end of the write of %1").arg(FileName) : (Writing == 2 ? tr("waiting for the end of the write of %1 and of 1 other file").arg(FileName) : tr("waiting for the end of the write of %1 and of %2 other files").arg(FileName, QString::number(Writing - 1)));
        return Save_Waiting_File;
    }
    if (Text)
        *Text = tr("waiting for the end of the canceled save of %1, no file is being written").arg(Name);
    return Save_Waiting_Job;
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Stop_Ask(quint64 Id, bool IsAuto)
{
    const auto Find = [this, Id]() { return !Saves.empty() && Saves.front().Id == Id && Saves.front().Worker && Saves.front().Worker->IsCanceled() && !Saves.front().Worker->IsFinished() ? &Saves.front() : nullptr; };
    save* Save = Find();
    if (!Save || Save_Stop_Question)
        return;
    QString Waiting;
    const save_waiting Kind = Save_Waiting(*Save, &Waiting);
    const bool IsForced = Kind == Save_Waiting_Silent;
    const bool IsEarly = Kind == Save_Waiting_Job && Save->Canceling * Encodings_Period < Save_Stop_Delay; // It usually ends by itself, after it removed its temporary files
    const bool CanStop = IsForced || (Kind == Save_Waiting_Job && !IsEarly); // Never while a file is being written
    if (IsAuto && !CanStop)
        return;
    QString FileName;
    Save->Worker->Writing(FileName);
    FileName = QDir::toNativeSeparators(FileName);
    const size_t Pos = Package_Find(Id);
    const QString Name = Pos < Packages.size() ? Packages[Pos].Name() : QString();
    const int Left = (Save_Stop_Delay - Save->Canceling * Encodings_Period + 999) / 1000; // Seconds before it can be stopped, if IsEarly
    QString Text, Informative;
    switch (Kind)
    {
        case Save_Waiting_Job:
            Text = tr("The save of the metadata of %1 is canceled but it has not ended yet.").arg(Name);
            Informative = IsEarly ? (Left == 1 ? tr("No file is being written, it ends as soon as it can. If it does not end, it can be stopped from here in 1 second.")
                                               : tr("No file is being written, it ends as soon as it can. If it does not end, it can be stopped from here in %1 seconds.").arg(Left))
                                  : tr("No file is being written. Do you want to stop it now?\nA temporary file may be left in the package: it is shown as such, with what to do.");
            break;
        case Save_Waiting_File:
            Text = tr("The save of the metadata of %1 is canceled, the file being written is finished first.").arg(Name);
            Informative = tr("It is %1.\nThe save is not stopped meanwhile: the file would be left incomplete.").arg(FileName);
            break;
        case Save_Waiting_Silent:
            Text = tr("The process of the save of the metadata of %1 has not answered for %2 seconds.").arg(Name, QString::number(Save->Silent * Encodings_Period / 1000));
            Informative = tr("No file was being written when it answered for the last time. If it writes a file anyway, stopping it leaves this file incomplete: the previous content of the file is then in a file with the same name and .rawcooked.bak or .rawcooked.orig at the end.\nDo you want to stop it by force?");
            break;
        case Save_Waiting_SilentFile:
            Text = tr("The process of the save of the metadata of %1 has not answered for %2 seconds.").arg(Name, QString::number(Save->Silent * Encodings_Period / 1000));
            Informative = tr("It was writing %1 when it answered for the last time.\nIt is not stopped from here: the file would be left incomplete.").arg(FileName);
            break;
    }
    const QPointer<QMessageBox> Box = CanStop ? Message_Create(this, IsForced ? QMessageBox::Warning : QMessageBox::Question, Text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                                                               { { QMessageBox::Yes, IsForced ? tr("&Stop it by force") : tr("&Stop it now") }, { QMessageBox::No, tr("&Wait") } })
                                              : Message_Create(this, QMessageBox::Information, Text, QMessageBox::Ok, QMessageBox::Ok, {});
    Box->setInformativeText(Informative);
    Save_Stop_Question = Box;
    Box->exec();
    const bool IsYes = Box && CanStop && Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::Yes); // Closed without answer when the save ends meanwhile
    delete Box;
    Save = Find();
    if (!IsYes || !Save)
        return;
    if (!IsForced)
        Save->Worker->Stop(); // A file whose write began meanwhile is finished
    else if (Save_Waiting(*Save) == Save_Waiting_Silent) // Still
        Save->Worker->Kill();
    Files->Encodings_Update();
}

//***************************************************************************
// End of an encoding, of a decoding, of a check or of a report
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Finished(GUI_Worker* Worker)
{
    const auto Item = std::find_if(Encodings.begin(), Encodings.end(), [Worker](const encoding& Encoding) { return Encoding.Worker == Worker; });
    if (Item == Encodings.end())
        return;
    Queue_Tick();
    encoding Encoding = *Item;
    const bool HasNext = Encoding.Operation.Part + 1 < Encoding.Operation.Parts;
    const bool IsCanceled = Worker->IsCanceled() || (HasNext && (Encoding.IsCanceled || Close_Requested)); // The process of a file may have ended just before the cancellation
    const bool IsLast = IsCanceled || !HasNext || Package_Find(Encoding.Id) >= Packages.size(); // Else the check goes on with the next file
    if (IsLast)
        Encodings.erase(Item);
    Worker->deleteLater();

    // Log, in one block
    QString Text = Encoding.Log + Worker->Log_Take();
    if (IsCanceled)
        Text += tr("Canceled by the user") + QLatin1Char('\n');
    const int Log_Mark = Log_Block(Text); // Before what the results say

    // Results in the package, as for an operation of the window, and in the summary
    const size_t Pos = Package_Find(Encoding.Id);
    if (Pos < Packages.size())
    {
        const operation::kind Kind = Encoding.Operation.Kind;
        Encodings_Errors = Encoding.Errors; // With the ones of the files already checked
        Encodings_ErrorText = Encoding.ErrorText;
        Encodings_Hints = Encoding.Hints;
        Encoding.Operation.Package = Pos;
        Done = Worker->Results();
        Done_Kind = Kind;
        Done_Refused = Encoding.Refused;
        Done_Checks = &Encoding.Checks;
        Operation_Finish(Encoding.Operation);
        Done_Checks = nullptr;
        if (IsCanceled && !Worker->IsCanceled())
            Check_Canceled(Packages[Pos], Encoding.Checks); // Only a check has several files. Not the result of the first ones alone
        if (!IsLast)
        {
            // Next file, also if this one has errors
            const auto Next = std::find_if(Encodings.begin(), Encodings.end(), [Worker](const encoding& Other) { return Other.Worker == Worker; });
            Encoding.Worker = nullptr;
            Encoding.Errors = Encodings_Errors;
            Encoding.ErrorText = Encodings_ErrorText;
            Encoding.Hints = Encodings_Hints;
            Encoding.Log.clear();
            Encoding.Operation.Part++;
            *Next = Encoding;
            if (!Queue_IsHeld || Encoding.Space_IsResumed)
                Encoding_Start(*Next); // It keeps its place among the running ones
        }
        else
        {
            const bool IsDone = !IsCanceled && (Kind == operation::Encode ? Done->IsEncoded : !Done->ExitCode);
            if (IsDone)
                Queue_Forget(Packages[Pos], Encoding.Operation); // Finished before its cancellation. Before its result, which may be a failure (e.g. the check after the encoding)
            Summary_Add(Encoding, Packages[Pos], IsCanceled || Encoding.Refused);
            Summary.back().Log_Mark = Log_Mark;
            History_Add(Summary.back());
            const auto IsFailed = [](const gui_summary_item& Item) { return Item.Result == gui_summary_item::Result_Failed; };
            if (!Encodings.empty() && !Close_Requested && IsFailed(Summary.back()) && std::count_if(Summary.begin(), Summary.end(), IsFailed) == 1)
                Notify(tr("%1: %2").arg(Summary.back().Name, Summary.back().Status) + QLatin1Char('\n') + tr("The queue goes on."), true); // The first one only, then at the end of the queue
            if (!IsDone && Kind == operation::Encode && Done->IsEncoded)
                for (queue_item& Kept : Queue_Kept)
                    if (Kept.Id == Encoding.Id)
                        Kept.Json.insert(QStringLiteral("IsEncoded"), true); // Only its check was canceled
            Status_Set(tr("%1: %2").arg(Packages[Pos].Name(), Encoding.IsReport() ? Report_Status : Packages[Pos].Status));
            if (Encoding.IsReport())
                Log->Add(Report_Status + QLatin1Char('\n'));
        }
        Done = nullptr;
    }

    // Next ones
    Encodings_Start();
    Workers_Timer();
    Files->Refresh();
    Menu_Update();

    // The Metadata view is filled again when no value is being typed and, if it is shown, it reads all the files of the package, as after a save
    Metadata_IsOutdated = true;
    QMetaObject::invokeMethod(this, [this]() { Saves_After(); }, Qt::QueuedConnection);

    // End of the queue
    if (Encodings.empty())
        Queue_End(IsCanceled);
    Queue_Save();
    Queue_Update();
}

//***************************************************************************
// Saves
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Saves_Start()
{
    while (!Saves.empty() && !Saves.front().Worker)
    {
        save& Save = Saves.front();
        const quint64 Id = Save.Id;
        const size_t Pos = Package_Find(Id); // Not closed while saved or queued

        // Next operation of the save
        while (!Save.Worker && Pos < Packages.size() && !Save.Next.empty())
        {
            Save.Operation = Save.Next.front();
            Save.Next.pop_front();
            operation& Operation = Save.Operation;
            Operation.Package = Pos;
            const gui_package& Package = Packages[Pos];
            if (Operation.Kind == operation::Edit && (Operation.Track >= Package.Tracks.size() || !Package.Tracks[Operation.Track].IsModified()))
                continue; // Nothing to save

            // Process
            GUI_Worker* Worker = new GUI_Worker(this);
            Worker->Arguments = Operation_Arguments(Operation);
            if (Operation.Kind == operation::Edit)
            {
                Worker->Edits_FileName = Package.Tracks[Operation.Track].FileName;
                Worker->Edits_FileCount = Package.Tracks[Operation.Track].FileCount; // Nothing is written if the files changed since they were analyzed
                Worker->NeverStopped = true; // A file being written is finished, whatever the time it takes
                Worker->Ask_InUse = [this, Id](const QString& FileName, bool ApplyToAll, const GUI_Job::in_use_answer& Answer) { Save_Ask_InUse(Id, FileName, ApplyToAll, Answer); };
                Save.IsEdited = true;
            }
            else
            {
                if (Views->currentWidget() == Metadata)
                    Operation.FirstLast = false; // The view needs all the files: they are read here rather than by the window after the save
                Worker->AnalyzeOnly = true;
                Worker->FirstLast = Operation.FirstLast;
                Worker->Metadata = true;
                Worker->Rules = true; // All the rule sets: the ones which are shown can change without another analysis
            }
            Worker->Ask_Later = [this, Id](bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, const GUI_Worker::answer& Answer) { Save_Ask(Id, IsOverwrite, Text, ExtraText, CanApplyToAll, Answer); }; // No question of a save is modal
            connect(Worker, &GUI_Worker::Finished, this, [this, Worker]() { Save_Finished(Worker); });
            Save.Worker = Worker;
            if (!Save.Start.isValid())
                Save.Start = QDateTime::currentDateTime();
            Save.Refused = false;
            Save.Messages = 0;
            Save.Silent = 0;
            Save.Canceling = 0;
            Save.Stop_Offered = 0;
            Worker->Start();
            Save.Log = Log_Begin_Text(Operation, *Worker->Results());
        }

        // No more operation: next save
        if (!Save.Worker)
            Save_End();
    }

    Workers_Timer();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Cancel(quint64 Id)
{
    const auto Save = std::find_if(Saves.begin(), Saves.end(), [Id](const save& Item) { return Item.Id == Id; });
    if (Save == Saves.end())
        return;
    const size_t Pos = Package_Find(Id);

    // A queued one did nothing yet
    if (!Save->Worker)
    {
        Saves.erase(Save);
        if (Pos < Packages.size())
        {
            Packages[Pos].Status = tr("Save canceled, no file was changed");
            Packages[Pos].IsError = false;
            Status_Set(tr("%1: %2").arg(Packages[Pos].Name(), Packages[Pos].Status));
        }
        Files->Refresh();
        Menu_Update();
        return;
    }

    // The file being written is finished. The other operations of the save are dropped, except the analysis after an edit which was started:
    // the views show what the files have
    if (Save->Worker->IsCanceled())
    {
        Save_Stop_Ask(Id, false); // Asked again: what the save waits for
        return;
    }
    Save->IsCanceled = true;
    const bool IsEdited = Save->IsEdited;
    Save->Next.erase(std::remove_if(Save->Next.begin(), Save->Next.end(), [IsEdited](const operation& Next) { return Next.Kind != operation::Analyze || !IsEdited; }), Save->Next.end());
    Save->Worker->Cancel();
    Save_Questions_Drop();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Saves_CancelAll()
{
    // The queue first: nothing new starts when the running one ends
    for (auto Save = Saves.begin(); Save != Saves.end();)
    {
        if (Save->Worker)
        {
            ++Save;
            continue;
        }
        const size_t Pos = Package_Find(Save->Id);
        if (Pos < Packages.size())
        {
            Packages[Pos].Status = tr("Save canceled, no file was changed");
            Packages[Pos].IsError = false;
        }
        Save = Saves.erase(Save);
    }
    for (save& Save : Saves)
    {
        Save.IsCanceled = true;
        Save.Next.clear();
        Save.Worker->Cancel();
    }
    Save_Questions_Drop();
    Files->Refresh();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Show(quint64 Id)
{
    // The save which runs may wait for an answer, its question may be behind another window
    if (Save_Question && !Saves.empty() && Saves.front().Id == Id)
    {
        Save_Question->raise();
        Save_Question->activateWindow();
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Save_Finished(GUI_Worker* Worker)
{
    if (Saves.empty() || Saves.front().Worker != Worker)
        return;

    // The questions of this operation have no more object
    Save_Questions_Drop();
    if (Save_Stop_Question)
        Save_Stop_Question->reject();

    // Stopped: what its process said about the files it wrote (e.g. a file which is not restored) is shown now, the window may be about to close
    const QString Stopped = Worker->Stopped().trimmed();
    if (!Stopped.isEmpty())
    {
        const size_t Stopped_Pos = Package_Find(Saves.front().Id);
        Text_Show(tr("RAWcooked - Errors"), tr("The save of the metadata of %1 was stopped. What it said about its files:").arg(Stopped_Pos < Packages.size() ? Packages[Stopped_Pos].Name() : QString()), Stopped, {}, QString(), QString());
        if (Saves.empty() || Saves.front().Worker != Worker)
            return;
    }
    save& Save = Saves.front();
    Save.Worker = nullptr;
    Save.Steps_Done++;
    Worker->deleteLater();

    // Log, in one block
    QString Text = Save.Log + Worker->Log_Take();
    if (Worker->IsCanceled())
        Text += tr("Canceled by the user") + QLatin1Char('\n');
    Log_Block(Text);
    Save.Log.clear();

    // Results in the package, as for an operation of the window
    const size_t Pos = Package_Find(Save.Id);
    if (Pos < Packages.size())
    {
        Save.Operation.Package = Pos;
        const size_t Next_Before = Save.Next.size();
        Done = Worker->Results();
        Done_Kind = Save.Operation.Kind;
        Done_Refused = Save.Refused;
        Done_Canceled = Worker->IsCanceled();
        Done_Save = &Save;
        Operation_Finish(Save.Operation);
        if (Done->ExitCode && Save.Next.size() <= Next_Before && !(Done_Canceled && Save.Operation.Kind == operation::Analyze))
            Save.IsFailed = true; // Neither an analysis which is done again nor a canceled one
        else if (Save.Next.size() > Next_Before && Save.Steps_Done)
            Save.Steps_Done--; // The same step, for the progress
        if (Save.Operation.Kind == operation::Edit)
            for (const QString& Warning : Edit_Warnings()) // E.g. the files which were left as they are
                if (!Save.Warnings.contains(Warning))
                    Save.Warnings += Warning; // Once for the save, e.g. a file left by a previous edit is listed by the edit of each track
        Done = nullptr;
        Done_Canceled = false;
        Done_Save = nullptr;
    }

    // Next operation of the save, or next save
    Saves_Start();
}

//---------------------------------------------------------------------------
void GUI_Main::Save_End()
{
    const save Save = Saves.front();
    Saves.erase(Saves.begin());
    Saves_Count++;
    if (Save.IsCanceled || (Save.Edits_Canceled && !Save.Edits_Failed)) // Also stopped by an answer to one of its questions
        Saves_Canceled++;
    else if (Save.IsFailed)
        Saves_Failed++;

    // Result: it stays in the status bar. The warnings of the edits are with the messages of the analysis which followed
    QString Saved_Text;
    const size_t Pos = Package_Find(Save.Id);
    if (Pos < Packages.size())
    {
        gui_package& Package = Packages[Pos];
        if (!Save.Warnings.isEmpty())
        {
            // The files left by an edit are said once: by the edits, not also by the analysis which followed
            static const QLatin1String Leftover("temporary or backup file left by an edit, not edited");
            static const QLatin1String Leftover_Line("temporary or backup file left by an edit, not edited: ");
            if (std::any_of(Save.Warnings.begin(), Save.Warnings.end(), [](const QString& Warning) { return Warning.contains(Leftover); }))
            {
                QStringList Lines = Package.Messages.split(QLatin1Char('\n'));
                Lines.erase(std::remove_if(Lines.begin(), Lines.end(), [](const QString& Line) { return Line.contains(Leftover_Line); }), Lines.end());
                Package.Messages = Lines.join(QLatin1Char('\n'));
            }
            Package.Messages = Save.Warnings.join(QLatin1Char('\n')) + (Package.Messages.isEmpty() ? QString() : QLatin1Char('\n') + Package.Messages);
            Package.HasWarnings = true;
        }
        const bool IsCanceled = (Save.IsCanceled && !Save.IsWritten()) || (Save.Edits_Canceled && !Save.Edits_Failed); // Else only the analysis was canceled
        QString Result;
        if (Save.IsFailed || IsCanceled || Package.Kind == gui_package::Kind_Unknown)
            Result = Package.Status;
        else if (Save.Files_InUse)
        {
            // Not a failure, but not what was asked: said as the errors are
            Result = Save.Files_InUse == 1 ? tr("Metadata saved, 1 file not edited (used by another program)") : tr("Metadata saved, %1 files not edited (used by another program)").arg(Save.Files_InUse);
            QStringList Lines;
            for (const QString& Warning : Save.Warnings)
                if (Warning.contains(QLatin1String("file used by another program, not edited")))
                    Lines += Warning;
            Saves_Errors++;
            Saves_ErrorText += (Saves_ErrorText.isEmpty() ? QString() : QStringLiteral("\n\n")) + tr("Saving the metadata of %1").arg(Package.Name()) + QStringLiteral(":\n") + Lines.join(QLatin1Char('\n'));
        }
        else
            Result = Save.Warnings.isEmpty() ? tr("Metadata saved") : tr("Metadata saved, with warnings");
        Saved_Text = tr("%1: %2").arg(Package.Name(), Result);
        Status_Set(Saved_Text);

        gui_summary_item Item;
        Item.Kind = gui_summary_item::Kind_Save;
        Item.Name = Package.Name();
        Item.Input = Package.Inputs.value(0);
        Item.Result = IsCanceled ? gui_summary_item::Result_Canceled : (Save.IsFailed ? gui_summary_item::Result_Failed : gui_summary_item::Result_Ok);
        Item.Status = Result;
        Item.Details = (Save.Changes + (Save.Error.isEmpty() ? QString() : Save.Error + QLatin1Char('\n')) + Save.Warnings.join(QLatin1Char('\n'))).trimmed();
        Item.Original_Size = Package.FileSize();
        Item.Start = Save.Start;
        Item.End = QDateTime::currentDateTime();
        Item.Duration = Item.Start.msecsTo(Item.End);
        History_Add(Item);
    }
    Files->Refresh();
    Metadata_IsOutdated = true; // Not filled again from here: a value may be being typed
    Menu_Update();

    // End of the queue
    if (Saves.empty())
    {
        if (Close_Requested)
        {
            if (!IsBusy() && Encodings.empty())
            {
                Close_Requested = false;
                Title_Update();
                Menu_Update(); // The window may stay, for the modified metadata
                QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // The window was waiting for the end of the saves
            }
            return;
        }
        if (!Save.IsCanceled) // Else the user is there
        {
            const bool IsProblem = Saves_Failed || Saves_Errors; // Also files which were not edited, they are in the dialog of the errors
            if (Saves_Count > 1 && (Saves_Failed || !Saves_Canceled)) // As the status bar: with a canceled one, the result of the last save
                Notify(!Saves_Failed ? tr("%1 saves of metadata finished").arg(Saves_Count) : (Saves_Failed == 1 ? tr("1 of %1 saves failed").arg(Saves_Count) : tr("%1 of %2 saves failed").arg(Saves_Failed).arg(Saves_Count)), IsProblem);
            else
                Notify(Saved_Text, IsProblem);
        }
        Saves_Pending = true;
    }
    QMetaObject::invokeMethod(this, [this]() { Saves_After(); }, Qt::QueuedConnection); // Not from the end of a process
}

//---------------------------------------------------------------------------
QString GUI_Main::Save_Status(const save& Save) const
{
    const bool IsFailed = Save.Edits_Failed;
    const quint64 Total = qMax(Save.Files_Total, Save.Files_Done);
    if (IsFailed && !Save.Files_IsUnknown && Save.Files_InUse && Save.Files_Done + Save.Files_InUse == Total)
    {
        // The files which were not written are the ones the user chose to ignore
        return Save.Files_InUse == 1 ? tr("Metadata saved in %1 of %2 files, 1 file not edited (used by another program)").arg(Save.Files_Done).arg(Total)
                                     : tr("Metadata saved in %1 of %2 files, %3 files not edited (used by another program)").arg(Save.Files_Done).arg(Total).arg(Save.Files_InUse);
    }
    QString Text;
    if (Save.Files_IsUnknown)
        Text = IsFailed ? tr("Save failed, a part of the files may have the new values") : tr("Save canceled, a part of the files may have the new values");
    else if (!Save.Files_Done)
        Text = IsFailed ? tr("Save failed, no file was changed") : tr("Save canceled, no file was changed");
    else
        Text = (IsFailed ? tr("Save failed, %1 of %2 files have the new values") : tr("Save canceled, %1 of %2 files have the new values, the other ones were not changed")).arg(Save.Files_Done).arg(Total);
    if (IsFailed && !Save.Error.isEmpty())
        Text = tr("%1: %2").arg(Text, Save.Error);
    return Text;
}

//---------------------------------------------------------------------------
void GUI_Main::Saves_After()
{
    if (!Saves_Pending && !Metadata_IsOutdated)
        return;

    // Not in the middle of an operation of the window (it calls this function at its end), of a question or of a value being typed
    if (IsBusy() || Close_Requested)
        return;
    if (QApplication::activeModalWidget() || Metadata->Editor_IsOpen())
    {
        Saves_Timer->start(1000);
        return;
    }

    // Content of the packages which were saved
    if (Metadata_IsOutdated)
    {
        Metadata_IsOutdated = false;
        Metadata->Refresh();
    }

    // Messages, when the queue is empty
    if (Saves_Pending && Saves.empty())
    {
        Saves_Pending = false;
        const size_t Count = Saves_Count;
        const size_t Errors = Saves_Errors;
        const size_t Failed = Saves_Failed;
        const size_t Canceled = Saves_Canceled;
        const QString ErrorText = Saves_ErrorText;
        const QStringList Hints = Saves_Hints;
        const std::vector<quint64> Saved_Ids = Close_Saved;
        const bool Saved_Window = Close_Saved_Window;
        Saves_Count = 0;
        Saves_Errors = 0;
        Saves_Failed = 0;
        Saves_Canceled = 0;
        Saves_ErrorText.clear();
        Saves_Hints.clear();
        Close_Saved.clear();
        Close_Saved_Window = false;
        Title_Update();
        if (Count > 1 && Failed)
            Status_Set(Failed == 1 ? tr("1 of %1 saves failed").arg(Count) : tr("%1 of %2 saves failed").arg(Failed).arg(Count));
        else if (Count > 1 && !Canceled)
            Status_Set(tr("%1 saves of metadata finished").arg(Count));
        if (Errors)
            Errors_Show(tr("saving the metadata"), ErrorText, Hints);

        // The close which asked for these saves, when everything is saved
        std::vector<size_t> Saved;
        for (const quint64 Id : Saved_Ids)
        {
            const size_t Pos = Package_Find(Id);
            if (Pos < Packages.size())
                Saved.push_back(Pos);
        }
        std::vector<size_t> Asked = Saved;
        Asked.erase(std::remove_if(Asked.begin(), Asked.end(), [this](size_t Pos) { return IsDiscarded(Pos); }), Asked.end()); // Their modified fields are not kept
        if ((Saved_Window || !Saved.empty()) && !Errors && !Canceled && !Modified_Count(Asked) && !IsBusy())
        {
            if (Saved_Window)
            {
                QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // Not from here: the request may come from a close event still in progress
                return;
            }
            if (Close(Saved))
                View_Refresh();
        }
    }

    // The Metadata view, if shown, needs all the files of the packages which were just read quickly, or which were not read while they were encoded
    Metadata_Analyze();
}
