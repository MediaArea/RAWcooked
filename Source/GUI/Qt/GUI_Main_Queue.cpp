/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Main_Metadata.h"
#include "GUI/Qt/GUI_Main_Output_Log.h"
#include "GUI/Qt/GUI_System.h"
#include "GUI/Qt/GUI_Worker.h"
#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QLockFile>
#include <QSaveFile>
#include <QTimer>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// The time left is known after a part of the work of the encoder: active time (ms) and part of an encoding
static const qint64 Left_Active_Min = 20000;
static const double Left_Part_Min = 0.02;

//---------------------------------------------------------------------------
// Part of the progress of an encoding for the analysis of the files before it, quicker than the encoding
static const double Files_Part = 0.05;

//---------------------------------------------------------------------------
// Longest time between 2 updates of the progress (ms): more is not work (e.g. the computer was sleeping)
static const qint64 Tick_Max = 5000;

//---------------------------------------------------------------------------
// Delay for refusing what is done at the end of the queue (seconds)
static const int After_Delay = 60;

//---------------------------------------------------------------------------
// Names listed in a question, the other ones are counted
static const int Names_Max = 10;

//***************************************************************************
// Progress of the whole queue
//***************************************************************************

//---------------------------------------------------------------------------
// Time left, not more precise than what is known
static QString Left_Text(qint64 Milliseconds)
{
    const qint64 Minutes = (Milliseconds + 30000) / 60000;
    if (Minutes < 1)
        return GUI_Main::tr("less than 1 min left");
    if (Minutes < 60)
        return GUI_Main::tr("about %1 min left").arg(Minutes);
    if (Minutes < 24 * 60)
        return GUI_Main::tr("about %1 h %2 min left").arg(Minutes / 60).arg(Minutes % 60, 2, 10, QLatin1Char('0'));
    return GUI_Main::tr("about %1 days %2 h left").arg(Minutes / (24 * 60)).arg(Minutes / 60 % 24);
}

//---------------------------------------------------------------------------
double GUI_Main::Encoding_Part(const encoding& Encoding) const
{
    if (!Encoding.Worker)
        return 0;
    quint64 Current, Total;
    QString Text;
    Encoding.Worker->Progress(Current, Total, Text);
    const double Part = !Total ? 0 : (Current >= Total ? 1 : (double)Current / (double)Total);

    // The progress is the one of each phase, the analysis is short and the check is nearly as long as the encoding
    const double Encoder_Part = GUI_Options::Check_IsFull(Encoding.Arguments) ? 0.6 : 1; // The preferences may be other ones now
    switch (Encoding.Worker->Phase())
    {
        case GUI_Job::Phase_Files   : return Part * Files_Part;
        case GUI_Job::Phase_Encoder : return Files_Part + Part * (Encoder_Part - Files_Part);
        case GUI_Job::Phase_Check   : return Encoder_Part + Part * (1 - Encoder_Part);
    }
    return 0;
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Tick()
{
    // Time of work, without the pauses
    if (!Queue_Clock.isValid())
    {
        Queue_Clock.start();
        return;
    }
    const qint64 Elapsed = qMin(Queue_Clock.restart(), Tick_Max);
    for (encoding& Encoding : Encodings)
        if (Encoding.Worker && !Encoding.Worker->IsPaused())
        {
            Encoding.Active += Elapsed;
            if (Encoding.Worker->Phase() == GUI_Job::Phase_Files)
                Encoding.Active_Files += Elapsed;
        }
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Update()
{
    // Each encoding counts for the size of its files, the average one if it is not known. The canceled ones do not count
    quint64 Known = 0;
    size_t Known_Count = 0;
    const auto Known_Add = [&Known, &Known_Count](quint64 Size)
    {
        if (!Size)
            return;
        Known += Size;
        Known_Count++;
    };
    for (const gui_summary_item& Item : Summary)
        if (Item.Result != gui_summary_item::Result_Canceled)
            Known_Add(Item.Original_Size);
    for (const encoding& Encoding : Encodings)
        Known_Add(Encoding.Size);
    const double Average = Known_Count ? (double)Known / (double)Known_Count : 1;
    const auto Weight = [Average](quint64 Size) { return Size ? (double)Size : Average; };

    double Total = 0, Current = 0;
    double Work = 0;        // What the encoder did
    qint64 Work_Active = 0; // Time for it
    size_t Count = 0, Ended = 0, Running = 0, Paused = 0;
    bool IsFailed = false;
    for (const gui_summary_item& Item : Summary)
    {
        if (Item.Result == gui_summary_item::Result_Canceled)
            continue;
        Total += Weight(Item.Original_Size);
        Current += Weight(Item.Original_Size);
        Ended++;
        Count++;
        if (Item.Result == gui_summary_item::Result_Failed)
            IsFailed = true; // It may have stopped at once: its time says nothing about the next ones
        else
        {
            Work += Weight(Item.Original_Size);
            Work_Active += Item.Duration;
        }
    }
    for (const encoding& Encoding : Encodings)
    {
        const double Part = Encoding_Part(Encoding);
        Total += Weight(Encoding.Size);
        Current += Weight(Encoding.Size) * Part;
        if (Part >= Files_Part + Left_Part_Min)
        {
            Work += Weight(Encoding.Size) * (Part - Files_Part);
            Work_Active += Encoding.Active - Encoding.Active_Files;
        }
        Count++;
        if (Encoding.Worker)
        {
            Running++;
            if (Encoding.Worker->IsPaused())
                Paused++;
        }
    }

    // Nothing to show when nothing runs or waits
    if (Encodings.empty())
    {
        Queue_Title.clear();
        Status_Queue->hide();
        Status_Queue->clear();
        GUI_System::Progress_Set(this, GUI_System::Progress_None);
    }
    else
    {
        const double Part = Total > 0 ? Current / Total : 0;
        const int Percent = qBound(0, (int)(Part * 100), 99); // Not finished
        const bool IsPaused = Paused == Running;
        QStringList Texts;
        Texts << (Count == 1 ? tr("Encoding: %1%").arg(Percent) : tr("%1 of %2 encodings done, %3%").arg(Ended).arg(Count).arg(Percent));
        if (IsPaused)
            Texts << tr("paused");
        else if (Work > 0 && Work_Active >= Left_Active_Min)
            Texts << Left_Text((qint64)((double)Work_Active / Work * (Total - Current) / (double)(Running - Paused)));
        switch (After)
        {
            case After_Quit     : Texts << tr("then quit"); break;
            case After_Sleep    : Texts << tr("then sleep"); break;
            case After_ShutDown : Texts << tr("then shut down"); break;
            default             : ;
        }
        Status_Queue->setText(Texts.join(QStringLiteral(", ")));
        Status_Queue->show();
        Queue_Title = QString::number(Percent) + QLatin1Char('%');
        if (Count > 1)
            Queue_Title += QStringLiteral(" (%1/%2)").arg(Ended).arg(Count);
        if (IsPaused)
            Queue_Title = tr("Paused, %1").arg(Queue_Title);
        GUI_System::Progress_Set(this, IsPaused ? GUI_System::Progress_Paused : (IsFailed ? GUI_System::Progress_Error : GUI_System::Progress_Normal), Percent);
    }
    Title_Update();
    Status_Update();
}

//***************************************************************************
// Actions on the whole queue
//***************************************************************************

//---------------------------------------------------------------------------
bool GUI_Main::Queue_IsPaused() const
{
    // Also if the user paused each running encoding
    size_t Running = 0;
    for (const encoding& Encoding : Encodings)
        if (Encoding.Worker)
        {
            if (!Encoding.Worker->IsPaused())
                return false;
            Running++;
        }
    return Queue_IsHeld || Running;
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Pause(bool IsPaused)
{
    // The waiting encodings do not start meanwhile
    Queue_Tick();
    Queue_IsHeld = IsPaused && !Encodings.empty();
    for (encoding& Encoding : Encodings)
        if (Encoding.Worker)
        {
            if (IsPaused)
                Encoding.Worker->Pause();
            else
                Encoding.Worker->Resume();
        }
    Encodings_Start(); // What waited, if it was held
    Status_Set(IsPaused ? tr("The encodings are paused") : tr("The encodings are resumed"));
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Move(quint64 Id, bool IsUp)
{
    // Among the waiting ones
    const auto IsQueued = [](const encoding& Encoding) { return !Encoding.Worker; };
    const auto Item = std::find_if(Encodings.begin(), Encodings.end(), [Id](const encoding& Encoding) { return Encoding.Id == Id; });
    if (Item == Encodings.end() || !IsQueued(*Item))
        return;
    if (IsUp)
    {
        const auto Previous = std::find_if(std::make_reverse_iterator(Item), Encodings.rend(), IsQueued);
        if (Previous == Encodings.rend())
            return;
        std::iter_swap(Item, Previous);
    }
    else
    {
        const auto Next = std::find_if(Item + 1, Encodings.end(), IsQueued);
        if (Next == Encodings.end())
            return;
        std::iter_swap(Item, Next);
    }
    Queue_Save();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::OnMenu_Actions_Queue_Pause()
{
    if (!Encodings.empty())
        Queue_Pause(!Queue_IsPaused());
}

//---------------------------------------------------------------------------
void GUI_Main::OnMenu_Actions_Queue_Cancel()
{
    if (Encodings.empty())
        return;

    // The encodings go on while the question is shown
    const size_t Running = (size_t)std::count_if(Encodings.begin(), Encodings.end(), [](const encoding& Encoding) { return Encoding.Worker != nullptr; });
    const size_t Waiting = Encodings.size() - Running;
    QStringList Texts;
    if (Running)
        Texts << (Running == 1 ? tr("1 encoding runs, its incomplete file is removed.") : tr("%1 encodings run, their incomplete files are removed.").arg(Running));
    if (Waiting)
        Texts << (Waiting == 1 ? tr("1 encoding waits.") : tr("%1 encodings wait.").arg(Waiting));
    if (Message_Ask(QMessageBox::Question, tr("Cancel all the encodings?"), Texts.join(QLatin1Char('\n')),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                    { { QMessageBox::Yes, tr("&Cancel all the encodings") }, { QMessageBox::No, tr("C&ontinue") } }) != QMessageBox::Yes)
        return;
    if (!Encodings.empty())
        Encodings_CancelAll();
}

//---------------------------------------------------------------------------
void GUI_Main::OnMenu_Actions_Queue_After(int Action)
{
    After = (after)Action;
    if (After == After_ShutDown)
        GUI_System::ShutDown_Prepare();
    Menu_Update();
    Queue_Update();
    if (Encodings.empty() && After != After_Nothing)
        Status_Set(tr("No encoding runs for the moment: it is for the end of the next ones"));
}

//***************************************************************************
// End of the queue
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Queue_End(bool IsCanceled)
{
    Queue_IsHeld = false;
    if (IsCanceled && After != After_Nothing)
    {
        After = After_Nothing; // For this time only, not for other encodings later
        Menu_Update();
    }
    if (Close_Requested)
    {
        if (!IsBusy() && Saves.empty())
        {
            Close_Requested = false;
            Title_Update();
            QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // The window was waiting for the end of the encodings
        }
        return;
    }
    if (Summary.empty())
        return; // Only waiting ones, removed by the user

    QApplication::alert(this); // The user may be in another window
    Summary_Last = Summary;
    Summary_IsPending = true;
    Summary.clear(); // The next ones are another series
    if (Summary_Last.size() > 1)
        Status_Set(GUI_Summary::Total_Text(Summary_Last));
    if (After != After_Nothing && !IsCanceled)
        After_IsPending = true;
    QMetaObject::invokeMethod(this, [this]() { Queue_End_Show(); }, Qt::QueuedConnection); // Not from the end of a process
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_End_Show()
{
    if ((!Summary_IsPending && !After_IsPending) || Close_Requested)
        return;

    // Not in the middle of an operation of the window (it calls this function at its end), of a question or of a value being typed
    if (IsBusy())
        return;
    if (QApplication::activeModalWidget() || Metadata->Editor_IsOpen() || (Summary_Window && Summary_Window->IsAsking()))
    {
        Queue_Timer->start(1000);
        return;
    }

    // Results. If the computer is going to be stopped nobody may be there: nothing which waits for an answer
    if (Summary_IsPending)
    {
        Summary_IsPending = false;
        const bool HasErrors = std::any_of(Summary_Last.begin(), Summary_Last.end(), [](const gui_summary_item& Item) { return Item.Result == gui_summary_item::Result_Failed; });
        if (Summary_Last.size() > 1 || (HasErrors && After_IsPending))
            OnMenu_Actions_Summary();
        else if (HasErrors)
        {
            const gui_summary_item Item = Summary_Last.front();
            Errors_Show(tr("encoding"), Item.Details, Item.Hints);
        }
    }

    // What the user asked for the end of the queue
    if (!After_IsPending)
        return;
    if (!Encodings.empty() || After == After_Nothing)
    {
        After_IsPending = false; // At the end of the new ones
        return;
    }
    if (!Saves.empty() || Saves_Pending)
    {
        Queue_Timer->start(1000); // The metadata is saved first
        return;
    }
    After_IsPending = false;
    After_Ask();
}

//---------------------------------------------------------------------------
void GUI_Main::After_Ask()
{
    // The files with modified metadata are not left without a save: the user is needed for this
    const after Action = After;
    if (Action == After_ShutDown && Modified_Count(All()))
    {
        After = After_Nothing;
        Menu_Update();
        Status_Set(tr("The computer is not shut down: the modified metadata is not saved"));
        return;
    }

    // Time for refusing it
    QString Text, Accept;
    switch (Action)
    {
        case After_Quit     : Text = tr("The encodings have finished. RAWcooked quits in %1 seconds."); Accept = tr("&Quit now"); break;
        case After_Sleep    : Text = tr("The encodings have finished. The computer goes to sleep in %1 seconds."); Accept = tr("&Sleep now"); break;
        default             : Text = tr("The encodings have finished. The computer shuts down in %1 seconds."); Accept = tr("&Shut down now"); break;
    }
    QMessageBox* Box = Message_Create(this, QMessageBox::Information, Text.arg(After_Delay), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel,
                                      { { QMessageBox::Yes, Accept }, { QMessageBox::Cancel, tr("&Cancel") } });
    #if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        Box->setOption(QMessageBox::Option::DontUseNativeDialog); // The text of a native dialog does not follow the countdown
    #endif
    Box->setAttribute(Qt::WA_DeleteOnClose);
    Box->setWindowModality(Qt::WindowModal);
    After_Box = Box;
    QTimer* Countdown = new QTimer(Box);
    Box->setProperty("Left", After_Delay);
    connect(Countdown, &QTimer::timeout, Box, [Box, Text]()
    {
        const int Left = Box->property("Left").toInt() - 1;
        Box->setProperty("Left", Left);
        if (Left > 0)
            Box->setText(Text.arg(Left));
        else
            Box->button(QMessageBox::Yes)->click();
    });
    Countdown->start(1000);
    connect(Box, &QMessageBox::finished, this, [this, Box, Action]()
    {
        // Once, also if it is refused
        After = After_Nothing;
        After_Box = nullptr;
        Menu_Update();
        if (Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::Yes))
            QMetaObject::invokeMethod(this, [this, Action]() { After_Run(Action); }, Qt::QueuedConnection); // After the end of the dialog
        else
            QMetaObject::invokeMethod(this, [this]() { Metadata_Analyze(); }, Qt::QueuedConnection); // It was waiting
    });
    Box->show();
    QApplication::alert(this);
}

//---------------------------------------------------------------------------
void GUI_Main::After_Run(after Action)
{
    // Something was started meanwhile: after it
    if (IsBusy() || !Encodings.empty() || !Saves.empty())
    {
        After = Action;
        After_IsPending = true;
        Queue_Timer->start(1000);
        Menu_Update();
        return;
    }

    QString Error;
    if (Action == After_Sleep)
    {
        if (!GUI_System::Sleep(Error))
            Message_Ask(QMessageBox::Warning, tr("The computer can not go to sleep."), Error, QMessageBox::Ok, QMessageBox::Ok);
        return;
    }

    // The results are shown at the next start
    Summary_IsKept = true;
    Queue_Save();
    if (Action == After_ShutDown && !GUI_System::ShutDown(Error))
    {
        Summary_IsKept = false;
        Queue_Save();
        Message_Ask(QMessageBox::Warning, tr("The computer can not be shut down."), Error, QMessageBox::Ok, QMessageBox::Ok);
        return;
    }
    if (!close())
    {
        // Unsaved modifications: the window stays
        Summary_IsKept = false;
        Queue_Save();
    }
}

//***************************************************************************
// Summary
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Summary_Add(const encoding& Encoding, const gui_package& Package, bool IsCanceled)
{
    gui_summary_item Item;
    Item.Id = Package.Id;
    Item.Name = Package.Name();
    Item.Input = Package.Inputs.value(0);
    Item.Output = Encoding.Operation.Output;
    Item.Status = Package.Status;
    Item.Original_Size = Encoding.Size;
    if (Done->IsEncoded)
        Item.Encoded_Size = Package.Encoded_Size;
    Item.Duration = Encoding.Active;
    Item.Start = Encoding.Start;
    Item.End = QDateTime::currentDateTime();
    if (!Encodings_ErrorText.isEmpty())
    {
        Item.Result = gui_summary_item::Result_Failed;
        Item.Details = Encodings_ErrorText;
        Item.Hints = Encodings_Hints;
    }
    else if (IsCanceled)
        Item.Result = gui_summary_item::Result_Canceled; // The status says if a file is left
    else if (Package.IsError || !Done->IsEncoded)
    {
        Item.Result = gui_summary_item::Result_Failed; // E.g. the encoder was not run
        Item.Details = Package.Status;
    }
    if (Item.Result != gui_summary_item::Result_Failed && Package.HasWarnings)
        Item.Details = Package.Messages;
    Summary.push_back(Item);
}

//---------------------------------------------------------------------------
void GUI_Main::OnMenu_Actions_Summary()
{
    // The ones which have just ended first, if the queue is not finished
    const std::vector<gui_summary_item>& Items = Summary.empty() ? Summary_Last : Summary;
    if (Items.empty())
        return;
    if (Summary_Window && Summary_Window->IsAsking())
        return; // Its question first
    if (Summary_Window)
        delete Summary_Window;
    Summary_Window = new GUI_Summary(Items, this);
    Summary_Window->setAttribute(Qt::WA_DeleteOnClose);
    Summary_Window->setWindowIcon(windowIcon());
    connect(Summary_Window, &GUI_Summary::Package_Show, this, [this](quint64 Id)
    {
        const size_t Pos = Package_Find(Id);
        if (Pos >= Packages.size())
        {
            Status_Set(tr("This package is closed"));
            return;
        }
        View_Refresh(View_Files);
        Files->Package_Show(Id);
        activateWindow();
    });
    connect(Summary_Window, &GUI_Summary::Log_Show, this, [this](int Mark)
    {
        View_Refresh(View_Log);
        Log->Mark_Show(Mark);
        activateWindow();
    });
    Summary_Window->show();
}

//***************************************************************************
// Queue kept for the next start
//***************************************************************************

//---------------------------------------------------------------------------
static QString Queue_FileName()
{
    return QDir(GUI_Options::Settings_Directory()).filePath(QStringLiteral("RAWcooked-GUI-Queue.json"));
}

//---------------------------------------------------------------------------
static QJsonObject Queue_Json(const QStringList& Inputs, bool IsDirectory, const QString& Output, const QStringList& MoreArguments, const QStringList& Arguments, bool IsStarted)
{
    // A license key for the session is never stored
    QStringList Stored;
    for (int i = 0; i < Arguments.size(); i++)
    {
        if (Arguments[i] == QLatin1String("--license"))
            i++;
        else
            Stored << Arguments[i];
    }
    QJsonObject Object;
    Object.insert(QStringLiteral("Inputs"), QJsonArray::fromStringList(Inputs));
    Object.insert(QStringLiteral("IsDirectory"), IsDirectory);
    Object.insert(QStringLiteral("Output"), Output);
    Object.insert(QStringLiteral("MoreArguments"), QJsonArray::fromStringList(MoreArguments));
    Object.insert(QStringLiteral("Arguments"), QJsonArray::fromStringList(Stored));
    Object.insert(QStringLiteral("IsStarted"), IsStarted);
    return Object;
}

//---------------------------------------------------------------------------
static QStringList Json_Texts(const QJsonObject& Object, const QString& Name)
{
    QStringList List;
    const QJsonArray Array = Object.value(Name).toArray();
    for (const QJsonValue& Value : Array)
        List << Value.toString();
    return List;
}

//---------------------------------------------------------------------------
bool GUI_Main::Queue_Own()
{
    // One window at a time has the file: another one would take the encodings which run in the first one for interrupted ones
    if (!Queue_Lock)
    {
        const QString Directory = GUI_Options::Settings_Directory();
        QDir().mkpath(Directory);
        Queue_Lock.reset(new QLockFile(QDir(Directory).filePath(QStringLiteral("RAWcooked-GUI-Queue.lock"))));
        Queue_Lock->setStaleLockTime(0); // Never too old while its program runs
        Queue_Lock->tryLock(0);
    }
    return Queue_Lock->isLocked();
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Save()
{
    if (!Queue_Own())
        return;

    // What was kept, then the encodings as they are now
    QJsonArray Array;
    for (const queue_item& Item : Queue_Kept)
        Array.append(Item.Json);
    for (const encoding& Encoding : Encodings)
    {
        const size_t Pos = Package_Find(Encoding.Id);
        if (Pos < Packages.size() && std::none_of(Queue_Kept.begin(), Queue_Kept.end(), [&Encoding](const queue_item& Item) { return Item.Id == Encoding.Id; }))
            Array.append(Queue_Json(Packages[Pos].Inputs, Packages[Pos].IsDirectory, Encoding.Operation.Output, Encoding.Operation.MoreArguments, Encoding.Arguments, Encoding.Worker != nullptr));
    }
    QJsonObject Object;
    if (!Array.isEmpty())
        Object.insert(QStringLiteral("Encodings"), Array);
    if (Summary_IsKept)
    {
        QJsonArray Items;
        for (const gui_summary_item& Item : Summary_Last)
            Items.append(Item.Json());
        Object.insert(QStringLiteral("Summary"), Items);
    }
    const QByteArray Content = Object.isEmpty() ? QByteArray() : QJsonDocument(Object).toJson(QJsonDocument::Compact);
    if (Content == Queue_Saved)
        return;

    // Without it the encodings run as well: a failure is not said at each change
    const QString FileName = Queue_FileName();
    if (Content.isEmpty())
    {
        if (QFile::remove(FileName) || !QFile::exists(FileName))
            Queue_Saved = Content;
        return;
    }
    QSaveFile File(FileName);
    if (File.open(QIODevice::WriteOnly) && File.write(Content) == Content.size() && File.commit())
        Queue_Saved = Content;
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Keep()
{
    // Their cancellation does not remove them from the file
    for (const encoding& Encoding : Encodings)
    {
        const size_t Pos = Package_Find(Encoding.Id);
        if (Pos >= Packages.size() || std::any_of(Queue_Kept.begin(), Queue_Kept.end(), [&Encoding](const queue_item& Item) { return Item.Id == Encoding.Id; }))
            continue;
        queue_item Item;
        Item.Id = Encoding.Id;
        Item.Json = Queue_Json(Packages[Pos].Inputs, Packages[Pos].IsDirectory, Encoding.Operation.Output, Encoding.Operation.MoreArguments, Encoding.Arguments, Encoding.Worker != nullptr);
        Queue_Kept.push_back(Item);
    }
    Queue_Save();
}

//---------------------------------------------------------------------------
QString GUI_Main::Queue_Key(const QStringList& Inputs, bool IsDirectory)
{
    path_cache Cache;
    QStringList Keys;
    for (const QString& Input : Inputs)
        Keys << Path_Key(Input, IsDirectory, &Cache);
    Keys.sort();
    return Keys.join(QLatin1Char('\n'));
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Forget(const gui_package& Package)
{
    if (Queue_Kept.empty())
        return;
    const QString Key = Queue_Key(Package.Inputs, Package.IsDirectory);
    Queue_Kept.erase(std::remove_if(Queue_Kept.begin(), Queue_Kept.end(), [&Package, &Key](const queue_item& Item)
    {
        if (Item.Id == Package.Id)
            return true;
        const bool IsDirectory = Item.Json.value(QStringLiteral("IsDirectory")).toBool();
        return IsDirectory == Package.IsDirectory && Queue_Key(Json_Texts(Item.Json, QStringLiteral("Inputs")), IsDirectory) == Key;
    }), Queue_Kept.end());
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Restore()
{
    if (!Queue_Own())
        return;
    QFile File(Queue_FileName());
    if (!File.open(QIODevice::ReadOnly))
        return;
    const QByteArray Content = File.readAll();
    File.close();
    const QJsonObject Object = QJsonDocument::fromJson(Content).object();
    Queue_Saved = Content;

    // Results of the previous session, which ended by itself
    const QJsonArray Items = Object.value(QStringLiteral("Summary")).toArray();
    for (const QJsonValue& Item : Items)
        Summary_Last.push_back(gui_summary_item::Json_From(Item.toObject()));

    // Encodings
    QStringList Names, Replaced;
    size_t Missing = 0;
    const QJsonArray Array = Object.value(QStringLiteral("Encodings")).toArray();
    for (const QJsonValue& Value : Array)
    {
        queue_item Item;
        Item.Json = Value.toObject();
        const QStringList Inputs = Json_Texts(Item.Json, QStringLiteral("Inputs"));
        const QString Output = Item.Json.value(QStringLiteral("Output")).toString();
        if (Inputs.isEmpty() || Output.isEmpty())
            continue;
        const bool IsInput = std::all_of(Inputs.begin(), Inputs.end(), [](const QString& Input) { return QFileInfo::exists(Input); });
        const bool IsDirectory = QFileInfo(QFileInfo(Output).absolutePath()).isDir();
        Item.IsMissing = !IsInput || !IsDirectory;
        Item.IsReplaced = !Item.IsMissing && QFileInfo::exists(Output);
        Queue_Kept.push_back(Item);
        QString Name = QFileInfo(Inputs.front()).fileName();
        if (Name.isEmpty())
            Name = Inputs.front();
        if (Item.Json.value(QStringLiteral("IsEncoded")).toBool())
            Name = tr("%1 (encoded, its check was interrupted)").arg(Name);
        else if (Item.Json.value(QStringLiteral("IsStarted")).toBool())
            Name = tr("%1 (interrupted)").arg(Name);
        if (Item.IsMissing)
        {
            Name = IsInput ? tr("%1 (directory of the Matroska file not found)").arg(Name) : tr("%1 (not found)").arg(Name);
            Missing++;
        }
        Names << Name;
        if (Item.IsReplaced)
            Replaced << tr("%1, %2 of %3").arg(QDir::toNativeSeparators(Output), GUI_Summary::Size_Text((quint64)QFileInfo(Output).size()), QLocale().toString(QFileInfo(Output).lastModified(), QLocale::ShortFormat));
    }
    Queue_Save(); // Without the summary

    if (!Queue_Kept.empty())
    {
        const auto List = [](const QStringList& Lines)
        {
            return Lines.size() <= Names_Max ? Lines.join(QLatin1Char('\n')) : QStringList(Lines.mid(0, Names_Max)).join(QLatin1Char('\n')) + QLatin1Char('\n') + tr("and %1 more").arg(Lines.size() - Names_Max);
        };
        const bool IsOne = Queue_Kept.size() == 1;
        const bool CanEncode = Missing < Queue_Kept.size();
        QString Informative = List(Names);
        if (!Replaced.isEmpty())
            Informative += QStringLiteral("\n\n") + (Replaced.size() == 1 ? tr("This output file exists (e.g. incomplete after an interrupted encoding) and is replaced:") : tr("These output files exist (e.g. incomplete after an interrupted encoding) and are replaced:")) + QLatin1Char('\n') + List(Replaced);
        Informative += QStringLiteral("\n\n") + (CanEncode ? (IsOne ? tr("Do you want to encode it now, from its start?") : tr("Do you want to encode them now, from their start?"))
                                                           : (IsOne ? tr("It can not be encoded now (e.g. disk which is not connected).") : tr("They can not be encoded now (e.g. disk which is not connected).")));
        const QMessageBox::StandardButton Answer = Message_Ask(QMessageBox::Question, IsOne ? tr("An encoding was not finished when RAWcooked was closed.") : tr("%1 encodings were not finished when RAWcooked was closed.").arg(Queue_Kept.size()),
                                                               Informative,
                                                               (CanEncode ? QMessageBox::Yes : QMessageBox::NoButton) | QMessageBox::No | QMessageBox::Cancel, CanEncode ? QMessageBox::Yes : QMessageBox::Cancel,
                                                               { { QMessageBox::Yes, IsOne ? tr("&Encode it") : tr("&Encode them") }, { QMessageBox::No, IsOne ? tr("&Forget it") : tr("&Forget them") }, { QMessageBox::Cancel, tr("&Ask again at the next start") } });
        if (Answer == QMessageBox::No)
        {
            Queue_Kept.clear();
            Queue_Save();
        }
        else if (Answer == QMessageBox::Yes)
        {
            // Each one is opened as it was, it is encoded after its analysis
            for (size_t i = 0; i < Queue_Kept.size(); i++)
            {
                if (Queue_Kept[i].IsMissing)
                    continue;
                const QStringList Inputs = Json_Texts(Queue_Kept[i].Json, QStringLiteral("Inputs"));
                const size_t Count = Packages.size();
                Open(Inputs);
                if (Packages.size() > Count)
                {
                    Queue_Kept[i].Id = Packages.back().Id;
                    Queue_Kept[i].IsRestoring = true;
                }
            }
            if (!IsBusy())
                Queue_Restored();
        }
    }

    if (!Summary_Last.empty())
        OnMenu_Actions_Summary();
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Restored()
{
    // The packages are analyzed
    std::vector<encoding> List;
    QStringList Failed, NotLicensed;
    for (queue_item& Item : Queue_Kept)
    {
        if (!Item.IsRestoring)
            continue;
        Item.IsRestoring = false;
        const size_t Pos = Package_Find(Item.Id);
        if (Pos >= Packages.size())
            continue;
        if (!IsEncodable(Packages[Pos]) || IsEncoding(Pos) || IsSaving(Pos))
        {
            Failed << Packages[Pos].Name(); // It stays for the next start
            continue;
        }
        if (!Packages[Pos].IsLicenseIgnored && std::any_of(Packages[Pos].Tracks.begin(), Packages[Pos].Tracks.end(), [](const gui_track& Track) { return Track.IsNotLicensed; }))
        {
            NotLicensed << Packages[Pos].Name(); // Same, e.g. the license key was for the previous session only
            continue;
        }
        if (!Item.IsReplaced && QFileInfo::exists(Item.Json.value(QStringLiteral("Output")).toString()))
        {
            Failed << Packages[Pos].Name(); // This file was not there when the question was asked
            continue;
        }
        encoding Encoding;
        Encoding.Id = Item.Id;
        Encoding.Operation.Kind = operation::Encode;
        Encoding.Operation.Package = Pos;
        Encoding.Operation.Output = Item.Json.value(QStringLiteral("Output")).toString();
        Encoding.Operation.MoreArguments = Json_Texts(Item.Json, QStringLiteral("MoreArguments"));
        Encoding.Arguments = Json_Texts(Item.Json, QStringLiteral("Arguments"));
        if (Item.IsReplaced || Item.Json.value(QStringLiteral("IsStarted")).toBool())
            Encoding.Arguments.removeAll(QStringLiteral("-n")); // What the interrupted encoding left is replaced, the user accepted it
        if (!Options.LicenseKey.isEmpty())
            Encoding.Arguments = QStringList { QStringLiteral("--license"), Options.LicenseKey } + Encoding.Arguments;
        List.push_back(Encoding);
    }
    if (!List.empty())
        Encodings_Add(List);
    if (!NotLicensed.isEmpty())
        Status_Set(NotLicensed.size() == 1 ? tr("%1 is not in the license (Options > License), it is not encoded").arg(NotLicensed.front()) : tr("%1 packages are not in the license (Options > License), they are not encoded").arg(NotLicensed.size()));
    else if (!Failed.isEmpty())
        Status_Set(Failed.size() == 1 ? tr("%1 can not be encoded now, it is proposed again at the next start").arg(Failed.front()) : tr("%1 packages can not be encoded now, they are proposed again at the next start").arg(Failed.size()));
}
