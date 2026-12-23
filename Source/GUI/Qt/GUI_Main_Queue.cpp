/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_History.h"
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
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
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

//---------------------------------------------------------------------------
// Free space: period of its reading (ms), and free space under which a disk is nearly full, more if it decreases quickly (count of periods) up to a maximum
static const qint64 Space_Period = 1000;
static const qint64 Space_Margin_Min = (qint64)1 << 30;
static const qint64 Space_Margin_Max = (qint64)4 << 30;
static const qint64 Space_Margin_Periods = 4;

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
    if (Minutes < 2 * 24 * 60)
        return GUI_Main::tr("about 1 day %1 h left").arg(Minutes / 60 % 24);
    return GUI_Main::tr("about %1 days %2 h left").arg(Minutes / (24 * 60)).arg(Minutes / 60 % 24);
}

//---------------------------------------------------------------------------
GUI_Job::phase GUI_Main::Encoding_Phase(const encoding& Encoding)
{
    const GUI_Job::phase Phase = Encoding.Worker->Phase();
    if (Phase != GUI_Job::Phase_Files || Encoding.IsFromFiles() || !Encoding.Arguments.contains(QStringLiteral("--quiet")))
        return Phase;

    // There is no progress line, but the total is known when the content is read
    quint64 Current, Total;
    QString Text;
    Encoding.Worker->Progress(Current, Total, Text);
    return Total ? GUI_Job::Phase_Check : Phase;
}

//---------------------------------------------------------------------------
double GUI_Main::Encoding_Phase_Part(const encoding& Encoding)
{
    quint64 Current, Total;
    QString Text;
    Encoding.Worker->Progress(Current, Total, Text);
    if (!Total)
        return -1;
    if (!Encoding.IsFromFiles() && Encoding.Operation.Parts == 1 && Encoding.Compressed_Size > Total && Encoding_Phase(Encoding) == GUI_Job::Phase_Check)
    {
        // The run reads several Matroska files, the progress is the one of the current file: as it was when the finished ones were counted
        Current = qMin(Encoding.Files_Done + Encoding.File_Current, Encoding.Compressed_Size);
        Total = Encoding.Compressed_Size;
    }
    return Current >= Total ? 1 : (double)Current / (double)Total;
}

//---------------------------------------------------------------------------
bool GUI_Main::Report_IsQuick(const operation& Operation)
{
    return Operation.Kind == operation::Report && Operation.Which != operation::Report_Checksum && Operation.Which != operation::Report_FrameMd5;
}

//---------------------------------------------------------------------------
double GUI_Main::Encoding_Part(const encoding& Encoding) const
{
    if (!Encoding.Worker)
        return (double)Encoding.Operation.Part / (double)Encoding.Operation.Parts;
    const double Part = qMax(Encoding_Phase_Part(Encoding), 0.);

    // A report is the analysis of the files, then FFmpeg reads them again for the checksums of the frames
    if (Encoding.IsReport())
        return Encoding.Operation.Which != operation::Report_FrameMd5 ? Part : (Encoding_Phase(Encoding) == GUI_Job::Phase_Files ? Part * Files_Part : Files_Part + Part * (1 - Files_Part));

    // A decoding and a check have one long phase, for each file
    if (Encoding.Operation.Kind != operation::Encode)
    {
        const double File = Encoding_Phase(Encoding) == GUI_Job::Phase_Check ? Files_Part + Part * (1 - Files_Part) : Part * Files_Part;
        return ((double)Encoding.Operation.Part + File) / (double)Encoding.Operation.Parts;
    }

    // The progress is the one of each phase, the analysis is short and the check is nearly as long as the encoding
    const double Encoder_Part = Encoding.Worker->IsCheckFull() ? 0.6 : 1; // As told by the run: the library may decide the check from the content
    switch (Encoding_Phase(Encoding))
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
            if (Encoding_Phase(Encoding) == GUI_Job::Phase_Files)
                Encoding.Active_Files += Elapsed;
            else if (!Encoding.IsFromFiles())
            {
                // Next Matroska file of the run. Not the same file again from its start (less decoders after an early failure of one of them)
                quint64 Current, Total;
                QString Text;
                Encoding.Worker->Progress(Current, Total, Text);
                if (Encoding.File_Size && (Total != Encoding.File_Size || (Current < Encoding.File_Current && Encoding.File_Current >= Encoding.File_Size / 2)))
                    Encoding.Files_Done += Encoding.File_Size;
                Encoding.File_Size = Total;
                Encoding.File_Current = Current;
            }
        }
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Update()
{
    // Each operation counts for the size of its files, the average one if it is not known. The canceled ones do not count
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
            Known_Add(Item.Work_Size);
    for (const encoding& Encoding : Encodings)
        Known_Add(Encoding.Size);
    const double Average = Known_Count ? (double)Known / (double)Known_Count : 1;
    const auto Weight = [Average](quint64 Size) { return Size ? (double)Size : Average; };

    struct speed
    {
        double                  Work = 0;       // What was encoded, decoded or checked
        qint64                  Active = 0;     // Time for it
        double                  Left = 0;
        size_t                  Working = 0;    // Count of the ones which run and are not paused
    };
    speed Kinds[5]; // Each kind of operation has its speed, the 2 last ones are the reports which read all the content and the quick ones
    const auto Kind_Speed = [&Kinds](operation::kind Kind, bool IsQuick) -> speed& { return Kinds[Kind == operation::Encode ? 0 : (Kind == operation::Decode ? 1 : (Kind == operation::Check ? 2 : (IsQuick ? 4 : 3)))]; };
    double Total = 0, Current = 0;
    operation_count Count;
    size_t Ended = 0, Running = 0, Paused = 0;
    bool IsFailed = false;
    for (const gui_summary_item& Item : Summary)
    {
        if (!Item.Start.isValid())
            continue; // Canceled before its start
        if (Item.Result == gui_summary_item::Result_Canceled)
            continue;
        Total += Weight(Item.Work_Size);
        Current += Weight(Item.Work_Size);
        Ended++;
        const operation::kind Kind = Item.Kind == gui_summary_item::Kind_Encode ? operation::Encode : (Item.Kind == gui_summary_item::Kind_Decode ? operation::Decode : (Item.Kind == gui_summary_item::Kind_Check ? operation::Check : operation::Report));
        Count.Add(Kind);
        if (Item.Result == gui_summary_item::Result_Failed)
            IsFailed = true; // It may have stopped at once: its time says nothing about the next ones
        else
        {
            speed& Speed = Kind_Speed(Kind, Item.IsQuick);
            Speed.Work += Weight(Item.Work_Size);
            Speed.Active += Item.Duration;
        }
    }
    for (const encoding& Encoding : Encodings)
    {
        const double Part = Encoding_Part(Encoding);
        Total += Weight(Encoding.Size);
        Current += Weight(Encoding.Size) * Part;
        speed& Speed = Kind_Speed(Encoding.Operation.Kind, Report_IsQuick(Encoding.Operation));
        Speed.Left += Weight(Encoding.Size) * (1 - Part);
        const bool IsFiles = Encoding.IsReport() && Encoding.Operation.Which != operation::Report_FrameMd5; // The analysis is all the work
        const double Before = IsFiles ? 0 : Files_Part;
        if (Part >= Before + Left_Part_Min)
        {
            Speed.Work += Weight(Encoding.Size) * (Part - Before);
            Speed.Active += Encoding.Active - (IsFiles ? 0 : Encoding.Active_Files);
        }
        Count.Add(Encoding.Operation.Kind);
        if (Encoding.Worker)
        {
            Running++;
            if (Encoding.Worker->IsPaused())
                Paused++;
            else
                Speed.Working++;
        }
    }

    GUI_System::Awake_Set(Running > Paused);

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
        double Work = 0;
        qint64 Work_Active = 0;
        for (int i = 0; i < 3; i++)
        {
            Work += Kinds[i].Work;
            Work_Active += Kinds[i].Active;
        }
        QStringList Texts;
        Texts << (Count.All() > 1 ? tr("%1 of %2 done, %3%").arg(Ended).arg(Count.Text()).arg(Percent)
                                  : (Count.Encode ? tr("Encoding: %1%") : (Count.Decode ? tr("Decoding: %1%") : (Count.Check ? tr("Check: %1%") : tr("Report: %1%")))).arg(Percent));
        if (Space_IsHeld && IsPaused)
            Texts << tr("paused, %1 is nearly full").arg(QDir::toNativeSeparators(Space_Root));
        else if (IsPaused)
            Texts << tr("paused");
        else
        {
            double Left = 0;
            size_t Working = 0;
            for (int i = 0; i < 3; i++)
            {
                if (Work > 0)
                    Left += Kinds[i].Left * (Kinds[i].Work > 0 ? (double)Kinds[i].Active / Kinds[i].Work : (double)Work_Active / Work); // The speed of the other ones if not known
                Working += Kinds[i].Working;
            }
            Left /= (double)qMax<size_t>(Working, 1);
            const bool HasOperations = Kinds[0].Left > 0 || Kinds[1].Left > 0 || Kinds[2].Left > 0;
            bool IsKnown = !HasOperations || (Work > 0 && Work_Active >= Left_Active_Min);

            // The reports are beside the other operations: the longest of both
            const speed& Reports = Kinds[3];
            if (Reports.Left > 0)
            {
                if (Reports.Work > 0 && Reports.Active >= Left_Active_Min)
                    Left = qMax(Left, Reports.Left * (double)Reports.Active / Reports.Work);
                else
                    IsKnown = false;
            }
            else if (!HasOperations)
                IsKnown = false; // Only quick ones
            if (IsKnown)
                Texts << Left_Text((qint64)Left);
        }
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
        if (Count.All() > 1)
            Queue_Title += QStringLiteral(" (%1/%2)").arg(Ended).arg(Count.All());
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
    if (Space_IsHeld)
        return true; // Also if the user resumed one operation alone: the other ones can be resumed

    // Also if the user paused each running operation
    size_t Running = 0;
    for (const encoding& Encoding : Encodings)
        if (Encoding.Worker && !Encoding.Worker->IsCanceled())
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
    // The waiting operations do not start meanwhile
    Queue_Tick();
    if (!IsPaused && Space_IsHeld)
        Space_Ignored.insert(Space_Root); // The user accepts it, until there is enough space
    Space_Release(!IsPaused); // Now as the user says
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
    Status_Set(IsPaused ? tr("The queue is paused") : tr("The queue is resumed"));
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Move(quint64 Id, bool IsUp)
{
    // Among the waiting ones, the reports have their own order
    const auto Item = std::find_if(Encodings.begin(), Encodings.end(), [Id](const encoding& Encoding) { return Encoding.Id == Id; });
    if (Item == Encodings.end() || Item->Worker)
        return;
    const bool IsReport = Item->IsReport();
    const auto IsQueued = [IsReport](const encoding& Encoding) { return !Encoding.Worker && Encoding.IsReport() == IsReport; };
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

    // The queue goes on while the question is shown
    operation_count Running, Waiting;
    for (const encoding& Encoding : Encodings)
        (Encoding.Worker ? Running : Waiting).Add(Encoding.Operation.Kind);
    QStringList Texts;
    if (Running.Encode)
        Texts << (Running.Encode == 1 ? tr("1 encoding runs, its Matroska file is removed if it is incomplete.") : tr("%1 encodings run, their Matroska files are removed if they are incomplete.").arg(Running.Encode));
    if (Running.Decode)
        Texts << (Running.Decode == 1 ? tr("1 decoding runs, the files already decoded stay.") : tr("%1 decodings run, the files already decoded stay.").arg(Running.Decode));
    if (Running.Check)
        Texts << (Running.Check == 1 ? tr("1 check runs.") : tr("%1 checks run.").arg(Running.Check));
    if (Running.Report)
        Texts << (Running.Report == 1 ? tr("1 report runs, its file is removed if it is incomplete.") : tr("%1 reports run, their files are removed if they are incomplete.").arg(Running.Report));
    if (Waiting.All())
        Texts << tr("%1 waiting.").arg(Waiting.Text());
    if (Message_Ask(QMessageBox::Question, tr("Cancel everything in the queue?"), Texts.join(QLatin1Char('\n')),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                    { { QMessageBox::Yes, tr("&Cancel everything") }, { QMessageBox::No, tr("C&ontinue") } }) != QMessageBox::Yes)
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
        Status_Set(tr("The queue is empty for the moment: it is for the end of the next operations"));
}

//***************************************************************************
// Free space of the disks
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Space_Set(encoding& Encoding, volume_cache& Cache) const
{
    const operation& Operation = Encoding.Operation;
    if (Operation.Package >= Packages.size())
        return;
    const gui_package& Package = Packages[Operation.Package];
    switch (Operation.Kind)
    {
        case operation::Encode :
            Encoding.Space_Path = QFileInfo(Operation.Output).absolutePath();
            Encoding.Space_Need = Package.FileSize(); // The Matroska file is usually smaller
            break;
        case operation::Decode :
            if (!Operation.Output.isEmpty())
                Encoding.Space_Path = Operation.Output;
            else if (Operation.Inputs.isEmpty())
                Encoding.Space_Path = Package.IsDirectory ? Package.Inputs.value(0) : QFileInfo(Package.Inputs.value(0)).absolutePath();
            else
                Encoding.Space_Path = QFileInfo(Operation.Inputs.front()).absolutePath();
            for (const gui_compressed& Compressed : Package.Compressed)
            {
                if (!Compressed.HasReversibilityData)
                    continue;
                Encoding.Space_Need += Compressed.DecodedSize ? Compressed.DecodedSize : Compressed.FileSize;
                if (!Compressed.DecodedSize)
                    Encoding.Space_IsMinimum = true; // The decoded files are bigger
            }
            break;
        default :
            return; // Nothing is written, or a small file
    }
    auto Volume = Cache.find(Encoding.Space_Path);
    if (Volume == Cache.end())
        Volume = Cache.insert(Encoding.Space_Path, GUI_Space::Volume(Encoding.Space_Path));
    Encoding.Space_Root = Volume.value().Root;
}

//---------------------------------------------------------------------------
quint64 GUI_Main::Space_Left(const encoding& Encoding) const
{
    if (!Encoding.Worker)
        return Encoding.Space_Need;
    const GUI_Job::phase Phase = Encoding_Phase(Encoding);
    if (Phase == GUI_Job::Phase_Files)
        return Encoding.Space_Need;
    if (Encoding.Operation.Kind == operation::Encode && Phase == GUI_Job::Phase_Check)
        return 0; // The file is complete
    return (quint64)((double)Encoding.Space_Need * (1 - qMax(Encoding_Phase_Part(Encoding), 0.)));
}

//---------------------------------------------------------------------------
bool GUI_Main::Space_Ask(const std::vector<encoding>& List, const volume_cache& Cache)
{
    // Each disk once, with what the queue still writes on it
    QStringList Roots, Lines;
    bool HasEncode = false, HasDecode = false;
    for (const encoding& Item : List)
    {
        if (Item.Space_Root.isEmpty() || Roots.contains(Item.Space_Root))
            continue;
        Roots << Item.Space_Root;
        qint64 Free = Cache.value(Item.Space_Path).Free;
        if (Free < 0)
            continue; // Not known
        quint64 Needed = 0, Queued = 0;
        bool IsMinimum = false, IsEncode = false, IsDecode = false;
        for (const encoding& Encoding : List)
        {
            if (Encoding.Space_Root != Item.Space_Root)
                continue;
            Needed += Encoding.Space_Need;
            IsMinimum = IsMinimum || Encoding.Space_IsMinimum;
            if (Encoding.Operation.Kind == operation::Encode)
            {
                IsEncode = true;
                Free += QFileInfo(Encoding.Operation.Output).size(); // Replaced, 0 if it does not exist
            }
            else
                IsDecode = true;
        }
        for (const encoding& Encoding : Encodings)
            if (Encoding.Space_Root == Item.Space_Root)
            {
                Queued += Space_Left(Encoding);
                IsMinimum = IsMinimum || Encoding.Space_IsMinimum;
            }
        if (Needed + Queued <= (quint64)Free)
            continue;
        HasEncode = HasEncode || IsEncode;
        HasDecode = HasDecode || IsDecode;
        QString Line = (IsMinimum ? tr("%1: %2 free, at least %3 needed") : tr("%1: %2 free, up to %3 needed")).arg(QDir::toNativeSeparators(Item.Space_Root), GUI_Summary::Size_Text((quint64)Free), GUI_Summary::Size_Text(Needed + Queued));
        if (Queued)
            Line += tr(" (%1 for what is already in the queue)").arg(GUI_Summary::Size_Text(Queued));
        Lines << Line;
    }
    if (Lines.isEmpty())
        return true;

    if (HasEncode)
        Lines << tr("A Matroska file is usually smaller than the original files.");
    if (HasDecode)
        Lines << tr("The files which are already decoded are counted too.");
    Lines << tr("If a disk is nearly full the queue is paused, it goes on by itself when there is space again.");
    return Message_Ask(QMessageBox::Warning, tr("There may not be enough free space."), Lines.join(QLatin1Char('\n')),
                       QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel,
                       { { QMessageBox::Ok, tr("C&ontinue anyway") } }) == QMessageBox::Ok;
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Check()
{
    Space_Update(Space.Take());
    Space_Say();
    if (Space_Clock.isValid() && Space_Clock.elapsed() < Space_Period)
        return;

    // The disks on which something is written now, and the one which must have more free space
    QStringList Roots;
    for (const encoding& Encoding : Encodings)
        if (!Encoding.Space_Root.isEmpty() && !Roots.contains(Encoding.Space_Root) && ((Space_IsHeld && Encoding.Space_Root == Space_Root) || (Encoding.Worker && !(Space_IsHeld && Encoding.Worker->IsPaused()))))
        {
            Roots << Encoding.Space_Root;
            Space.Ask(Encoding.Space_Root, Encoding.Space_Path);
        }
    if (Space_IsHeld && !Roots.contains(Space_Root))
    {
        Space_Resume(); // What needed this disk was canceled
        return;
    }
    for (auto Free = Space_Free.begin(); Free != Space_Free.end();) // An old value says nothing about the speed
    {
        if (Roots.contains(Free.key()))
            ++Free;
        else
            Free = Space_Free.erase(Free);
    }
    Space_Clock.start();
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Update(const std::vector<gui_volume>& Volumes)
{
    for (const gui_volume& Volume : Volumes)
    {
        if (Volume.Free < 0)
            continue;
        if (Space_IsHeld && Volume.Root == Space_Root)
        {
            if (Volume.Free < Space_Enough())
                continue;
            Space_Resume();
            Status_Set(tr("There is free space again on %1: the queue goes on").arg(QDir::toNativeSeparators(Volume.Root)));
            return;
        }

        // What is written before the next reading must fit
        const qint64 Written = Space_Free.value(Volume.Root, Volume.Free) - Volume.Free;
        const qint64 Margin = qBound(Space_Margin_Min, Written * Space_Margin_Periods, Space_Margin_Max);
        Space_Free.insert(Volume.Root, Volume.Free);
        quint64 Left = 0;
        bool IsUnknown = false;
        for (const encoding& Encoding : Encodings)
            if (Encoding.Space_Root == Volume.Root && Encoding.Worker && !Encoding.Worker->IsPaused() && !Encoding.Worker->IsCanceled())
            {
                Left += Space_Left(Encoding);
                IsUnknown = IsUnknown || Encoding.Space_IsMinimum || !Encoding.Space_Need;
            }
        if (!IsUnknown && !Left)
            continue; // Nothing is written
        const bool IsEnough = !IsUnknown && Left <= (quint64)Volume.Free;
        if (IsEnough || Volume.Free >= 2 * Space_Margin_Max) // Whatever the margin is at the next readings
            Space_Ignored.remove(Volume.Root);
        if (IsEnough || Volume.Free >= Margin || Space_Ignored.contains(Volume.Root))
            continue;
        Space_Hold(Volume, Margin);
        return;
    }
}

//---------------------------------------------------------------------------
qint64 GUI_Main::Space_Enough() const
{
    // Well above the margin, for not being paused again at once, or enough for all the queue
    const qint64 Enough = 2 * Space_Margin;
    quint64 Left = 0;
    for (const encoding& Encoding : Encodings)
        if (Encoding.Space_Root == Space_Root)
        {
            if (Encoding.Space_IsMinimum || !Encoding.Space_Need)
                return Enough; // Not known
            Left += Space_Left(Encoding);
        }
    return Left < (quint64)Enough ? (qint64)Left : Enough;
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Hold(const gui_volume& Volume, qint64 Margin)
{
    // As a pause by the user, but what the user paused before stays paused at the end
    Queue_Tick();
    Space_IsHeld = true;
    Space_Root = Volume.Root;
    Space_Margin = Margin;
    Queue_IsHeld = true;
    for (encoding& Encoding : Encodings)
        if (Encoding.Worker && !Encoding.Worker->IsPaused())
        {
            Encoding.Worker->Pause();
            Encoding.Space_IsPaused = true;
            Encoding.Space_IsResumed = false; // It was for another disk
        }
    Encodings_Start(); // Nothing starts, the views are updated
    Menu_Update();

    Status_Set(tr("The queue is paused: %1 is nearly full").arg(QDir::toNativeSeparators(Volume.Root)));
    Space_IsToSay = true;
    Space_Say();
    Notify(tr("The queue is paused: %1 is nearly full").arg(QDir::toNativeSeparators(Volume.Root)), true);
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Say()
{
    if (!Space_IsToSay || QApplication::activeModalWidget())
        return; // Behind a question it could not be closed
    Space_IsToSay = false;
    const QString Name = QDir::toNativeSeparators(Space_Root);
    delete Space_Box;
    Space_Box = Message_Create(this, QMessageBox::Warning, tr("%1 is nearly full: the queue is paused.").arg(Name), QMessageBox::Ok, QMessageBox::Ok, {});
    Space_Box->setInformativeText(tr("%1 free. The queue goes on by itself when %2 are free. Actions > Resume the queue makes it go on anyway.").arg(GUI_Summary::Size_Text((quint64)Space_Free.value(Space_Root)), GUI_Summary::Size_Text((quint64)Space_Enough())));
    Space_Box->setAttribute(Qt::WA_DeleteOnClose);
    Space_Box->setWindowModality(Qt::NonModal); // Nobody may be there, and the window stays usable
    Space_Box->show();
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Release(bool IsResumed)
{
    if (!Space_IsHeld)
        return;
    Space_IsHeld = false;
    Space_IsToSay = false;
    if (Space_Box)
        Space_Box->deleteLater();
    Space_Box = nullptr;
    Queue_IsHeld = false;
    for (encoding& Encoding : Encodings)
    {
        if (IsResumed && Encoding.Space_IsPaused && Encoding.Worker)
            Encoding.Worker->Resume();
        Encoding.Space_IsPaused = false;
        Encoding.Space_IsResumed = false;
    }
    Workers_Timer();
}

//---------------------------------------------------------------------------
void GUI_Main::Space_Resume()
{
    Space_Release(true);
    Encodings_Start();
    Menu_Update();
}

//***************************************************************************
// End of the queue
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Notify(const QString& Text, bool IsProblem)
{
    QApplication::alert(this);
    if (Options.Value(QStringLiteral("Notifications")) == QLatin1String("1"))
        GUI_System::Notify(this, QStringLiteral("RAWcooked"), Text, IsProblem);
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_End(bool IsCanceled)
{
    Space_Release(false);
    Space_Ignored.clear();
    Space_Free.clear();
    Space.Clear();
    Queue_IsHeld = false;
    if (IsCanceled && After != After_Nothing)
    {
        After = After_Nothing; // For this time only, not for another queue later
        Menu_Update();
    }
    if (Close_Requested)
    {
        if (!IsBusy() && Saves.empty())
        {
            Close_Requested = false;
            Title_Update();
            Menu_Update(); // The window may stay, for the modified metadata
            QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // The window was waiting for the end of the queue
        }
        return;
    }
    if (Summary.empty())
        return;

    // If operations of the previous queue were or are going to be done again, or if the window which proposes it is shown, the other ones of this queue stay: the failed ones can still be done again
    if (Summary_IsAgain
     || std::any_of(Queue_Kept.begin(), Queue_Kept.end(), [](const queue_item& Item) { return Item.IsAgain; })
     || (Summary_Window && std::any_of(Summary_Last.begin(), Summary_Last.end(), [](const gui_summary_item& Item) { return !Item.Again.isEmpty(); })))
        Summary_Last.erase(std::remove_if(Summary_Last.begin(), Summary_Last.end(), [](const gui_summary_item& Item) { return Item.Result != gui_summary_item::Result_Ok && Item.Again.isEmpty(); }), Summary_Last.end());
    else
        Summary_Last.clear();
    Summary_IsAgain = false;
    const std::vector<gui_summary_item> Ended = Summary;
    Summary.clear(); // The next ones are another series
    Summary_Last.insert(Summary_Last.end(), Ended.begin(), Ended.end());
    Summary_LastCount = Ended.size();
    Summary_IsPending = true;
    if (std::none_of(Ended.begin(), Ended.end(), [](const gui_summary_item& Item) { return Item.Start.isValid(); }))
    {
        // Only waiting ones, removed by the user
        Menu_Update();
        QMetaObject::invokeMethod(this, [this]() { Queue_End_Show(); }, Qt::QueuedConnection);
        return;
    }
    const QString Total = GUI_Summary::Total_Text(Ended);
    if (Ended.size() > 1)
        Status_Set(Total);
    if (After != After_Nothing && !IsCanceled)
        After_IsPending = true; // It has its own notification
    else if (!IsCanceled) // Else the user is there
    {
        const gui_summary_item& Item = Ended.front();
        Notify(Ended.size() > 1 ? tr("The queue has finished. %1").arg(Total) : tr("%1: %2").arg(Item.Name, Item.Status),
               std::any_of(Ended.begin(), Ended.end(), [](const gui_summary_item& Other) { return Other.Result == gui_summary_item::Result_Failed; }));
    }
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
        const std::vector<gui_summary_item> Ended(Summary_Last.end() - (std::vector<gui_summary_item>::difference_type)qMin(Summary_LastCount, Summary_Last.size()), Summary_Last.end());
        const bool HasErrors = std::any_of(Ended.begin(), Ended.end(), [](const gui_summary_item& Item) { return Item.Result == gui_summary_item::Result_Failed; });
        const auto IsRun = [](const gui_summary_item& Item) { return Item.Start.isValid(); };
        if (std::count_if(Ended.begin(), Ended.end(), IsRun) > 1 || (HasErrors && After_IsPending) || Summary_Window) // Else the window would show the previous results
            OnMenu_Actions_Summary();
        else if (HasErrors)
        {
            const gui_summary_item Item = *std::find_if(Ended.begin(), Ended.end(), IsRun);
            Errors_Show(Item.Kind == gui_summary_item::Kind_Encode ? tr("encoding") : (Item.Kind == gui_summary_item::Kind_Decode ? tr("decoding") : (Item.Kind == gui_summary_item::Kind_Check ? tr("checking") : tr("writing the report"))), Item.Details, Item.Hints);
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
    std::vector<size_t> Asked = All();
    Asked.erase(std::remove_if(Asked.begin(), Asked.end(), [this](size_t Pos) { return IsDiscarded(Pos); }), Asked.end()); // Their modified fields are not kept
    if (Action == After_ShutDown && Modified_Count(Asked))
    {
        After = After_Nothing;
        Menu_Update();
        const QString Text = tr("The computer is not shut down: the modified metadata is not saved");
        Status_Set(Text);
        Notify(tr("The queue has finished. %1").arg(Text), true);
        return;
    }

    // Time for refusing it
    QString Text, Text_Last, Accept;
    switch (Action)
    {
        case After_Quit     : Text = tr("The queue has finished. RAWcooked quits in %1 seconds."); Text_Last = tr("The queue has finished. RAWcooked quits in 1 second."); Accept = tr("&Quit now"); break;
        case After_Sleep    : Text = tr("The queue has finished. The computer goes to sleep in %1 seconds."); Text_Last = tr("The queue has finished. The computer goes to sleep in 1 second."); Accept = tr("&Sleep now"); break;
        default             : Text = tr("The queue has finished. The computer shuts down in %1 seconds."); Text_Last = tr("The queue has finished. The computer shuts down in 1 second."); Accept = tr("&Shut down now"); break;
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
    connect(Countdown, &QTimer::timeout, Box, [Box, Text, Text_Last]()
    {
        const int Left = Box->property("Left").toInt() - 1;
        Box->setProperty("Left", Left);
        if (Left > 0)
            Box->setText(Left == 1 ? Text_Last : Text.arg(Left));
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
    Notify(Text.arg(After_Delay));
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
gui_summary_item GUI_Main::Summary_Item(const encoding& Encoding, const gui_package& Package)
{
    gui_summary_item Item;
    Item.Number = ++Summary_LastNumber;
    Item.Kind = Encoding.Operation.Kind == operation::Encode ? gui_summary_item::Kind_Encode : (Encoding.Operation.Kind == operation::Decode ? gui_summary_item::Kind_Decode : (Encoding.IsReport() ? gui_summary_item::Kind_Report : gui_summary_item::Kind_Check));
    Item.Id = Package.Id;
    Item.Name = Package.Name();
    Item.Input = Package.Inputs.value(0);
    Item.Output = Encoding.Operation.Output;
    Item.Options = Encoding_Options(Encoding, Package);
    Item.Program = GUI_Job::Library_Version();
    Item.IsQuick = Report_IsQuick(Encoding.Operation);
    Item.Work_Size = Encoding.Size;
    if (Encoding.IsFromFiles())
        Item.Original_Size = Encoding.Size;
    Item.Duration = Encoding.Active;
    Item.Start = Encoding.Start;
    Item.End = QDateTime::currentDateTime();

    // The arguments come from the preferences when it is done again
    Item.Again = Queue_Json(Encoding, Package);
    Item.Again.remove(QStringLiteral("Arguments"));
    Item.Again.remove(QStringLiteral("IsStarted"));
    return Item;
}

//---------------------------------------------------------------------------
void GUI_Main::Summary_Add(const encoding& Encoding, const gui_package& Package, bool IsCanceled)
{
    const bool IsEncode = Encoding.Operation.Kind == operation::Encode;
    const bool IsReport = Encoding.IsReport();
    gui_summary_item Item = Summary_Item(Encoding, Package);
    Item.Status = IsReport ? Report_Status : Package.Status;
    if (IsEncode && Done->IsEncoded)
        Item.Encoded_Size = Package.Encoded_Size;
    if (!Encoding.IsFromFiles())
    {
        // Only of the files created by RAWcooked, the other ones are not read
        bool IsKnown = true;
        for (const gui_compressed& Compressed : Package.Compressed)
        {
            if (!Compressed.HasReversibilityData)
                continue;
            Item.Encoded_Size += Compressed.FileSize;
            Item.Original_Size += Compressed.DecodedSize;
            if (!Compressed.DecodedSize)
                IsKnown = false;
            if (Item.Output.isEmpty() && Encoding.Operation.Kind == operation::Decode)
                Item.Output = Compressed.OutputDirectory;
        }
        if (!IsKnown)
            Item.Original_Size = 0;
        if (Item.Output.isEmpty() && Encoding.Operation.Kind == operation::Decode)
        {
            const QString Directory = Decode_Directory(Encoding.Operation); // As in the status, e.g. canceled
            if (!Directory.isEmpty() && QFileInfo(Directory).isDir())
                Item.Output = Directory;
        }
    }
    if (!Encodings_ErrorText.isEmpty())
    {
        Item.Result = gui_summary_item::Result_Failed;
        Item.Details = Encodings_ErrorText;
        Item.Hints = Encodings_Hints;
    }
    else if (IsCanceled)
        Item.Result = gui_summary_item::Result_Canceled; // The status says if a file is left
    else if (IsReport ? Done->ExitCode != 0 : (Package.IsError || (IsEncode && !Done->IsEncoded))) // The package of a report may have had an error before
    {
        Item.Result = gui_summary_item::Result_Failed; // E.g. the encoder was not run
        Item.Details = Item.Status;
    }
    if (Item.Result != gui_summary_item::Result_Failed && (IsReport ? !Done->Messages_Warning.isEmpty() : Package.HasWarnings))
        Item.Details = IsReport ? Done->Messages_Warning.join(QLatin1Char('\n')) : Package.Messages;
    if (Item.Result == gui_summary_item::Result_Ok)
        Item.Again = QJsonObject();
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
    QByteArray Geometry; // The window stays where the user put it
    if (Summary_Window)
    {
        Geometry = Summary_Window->saveGeometry();
        delete Summary_Window;
    }
    Summary_Window = new GUI_Summary(Items, this);
    if (!Geometry.isEmpty())
        Summary_Window->restoreGeometry(Geometry);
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
    connect(Summary_Window, &GUI_Summary::Queue_Again, this, &GUI_Main::Queue_Again, Qt::QueuedConnection); // Not from the menu: the window may be replaced meanwhile
    Summary_Window->show();
}

//***************************************************************************
// History
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_Main::Encoding_Options(const encoding& Encoding, const gui_package& Package)
{
    const operation& Operation = Encoding.Operation;
    const QStringList Arguments = GUI_Options::Arguments_Storable(Encoding.Arguments);
    QSet<QString> Names; // There may be a lot of files
    for (const QStringList* List : { &Package.Inputs, &Operation.Inputs, &Encoding.Files })
        for (const QString& Name : *List)
            Names.insert(Name);
    Names.insert(Operation.Output);
    QStringList Result;
    for (const QString& Argument : Arguments)
    {
        if (Argument == QLatin1String("--file") || Argument == QLatin1String("-o") || Argument == QLatin1String("-i") || Names.contains(Argument))
            continue;
        Result << Argument;
    }
    return GUI_Job::Arguments_Text(Result);
}

//---------------------------------------------------------------------------
void GUI_Main::History_Add(const gui_summary_item& Item)
{
    if (Options.Value(QStringLiteral("History")) != QLatin1String("1"))
        return;
    gui_summary_item Added = Item;
    Added.Again = QJsonObject(); // Only for the summary
    if (Added.Program.isEmpty())
        Added.Program = GUI_Job::Library_Version();
    QString Error;
    if (!GUI_History::Add(Added, Error))
    {
        if (History_IsFailed)
            return;
        History_IsFailed = true;
        const QString Text = tr("The history of the operations can not be written: %1").arg(Error);
        Log->Add(Text + QLatin1Char('\n'));
        History_Box = Message_Create(this, QMessageBox::Warning, Text, QMessageBox::Ok, QMessageBox::Ok, {});
        History_Box->setInformativeText(QDir::toNativeSeparators(GUI_History::FileName()));
        History_Box->setAttribute(Qt::WA_DeleteOnClose);
        History_Box->setWindowModality(Qt::NonModal); // Nobody may be there
        History_Box->show();
        return;
    }
    History_IsFailed = false;
    if (History_Window)
        History_Window->Item_Add(Added);
}

//---------------------------------------------------------------------------
QString GUI_Main::History_Empty_Text() const
{
    return Options.Value(QStringLiteral("History")) == QLatin1String("1") ? tr("The history is empty: no operation has ended") : tr("The history is empty, it is disabled in %1 > %2").arg(GUI_Options::Preferences_Path(), GUI_Options::Where(QStringLiteral("History")));
}

//---------------------------------------------------------------------------
void GUI_Main::OnMenu_Actions_History()
{
    if (History_Window)
    {
        History_Window->setWindowState(History_Window->windowState() & ~Qt::WindowMinimized);
        History_Window->show();
        History_Window->raise();
        History_Window->activateWindow();
        return;
    }
    std::vector<gui_summary_item> Items;
    QString Error;
    if (!GUI_History::Read(Items, Error))
    {
        Message_Ask(QMessageBox::Warning, tr("The history of the operations can not be read: %1").arg(Error), QDir::toNativeSeparators(GUI_History::FileName()), QMessageBox::Ok, QMessageBox::Ok); // As when it can not be written
        return;
    }
    if (Items.empty())
    {
        Status_Set(History_Empty_Text());
        return;
    }
    History_Window = new GUI_Summary(Items, this, true);
    connect(History_Window, &GUI_Summary::History_Cleared, this, &GUI_Main::Menu_Update);
    History_Window->setAttribute(Qt::WA_DeleteOnClose);
    History_Window->setWindowIcon(windowIcon());
    History_Window->show();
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
QString GUI_Main::Queue_Kind(const operation& Operation)
{
    switch (Operation.Kind)
    {
        case operation::Decode  : return QStringLiteral("Decode");
        case operation::Check   : return QStringLiteral("Check");
        case operation::Report  : break;
        default                 : return QStringLiteral("Encode");
    }
    switch (Operation.Which)
    {
        case operation::Report_Rules            : return QStringLiteral("Report_Rules");
        case operation::Report_Checksum         : return QStringLiteral("Report_Checksum");
        case operation::Report_FrameMd5         : return QStringLiteral("Report_FrameMd5");
        case operation::Report_Sequence         : return QStringLiteral("Report_Sequence");
        case operation::Report_Sequence_Full    : return QStringLiteral("Report_Sequence_Full");
        default                                 : return QStringLiteral("Report_Metadata");
    }
}

//---------------------------------------------------------------------------
GUI_Main::operation GUI_Main::Queue_Kind(const QJsonObject& Json)
{
    const QString Name = Json.value(QStringLiteral("Kind")).toString();
    operation Operation;
    for (const operation::kind Kind : { operation::Decode, operation::Check })
    {
        Operation.Kind = Kind;
        if (Name == Queue_Kind(Operation))
            return Operation;
    }
    Operation.Kind = operation::Report;
    for (int Which = 0; Which < operation::Report_Max; Which++)
    {
        Operation.Which = (operation::report)Which;
        if (Name == Queue_Kind(Operation))
            return Operation;
    }
    Operation = operation();
    Operation.Kind = operation::Encode;
    return Operation;
}

//---------------------------------------------------------------------------
QJsonObject GUI_Main::Queue_Json(const encoding& Encoding, const gui_package& Package)
{
    const operation& Operation = Encoding.Operation;
    QJsonObject Object;
    Object.insert(QStringLiteral("Kind"), Queue_Kind(Operation));
    Object.insert(QStringLiteral("Inputs"), QJsonArray::fromStringList(Package.Inputs));
    Object.insert(QStringLiteral("IsDirectory"), Package.IsDirectory);
    Object.insert(QStringLiteral("Files"), QJsonArray::fromStringList(Encoding.Files.isEmpty() ? Operation.Inputs : Encoding.Files));
    Object.insert(QStringLiteral("Output"), Operation.Output);
    Object.insert(QStringLiteral("MoreArguments"), QJsonArray::fromStringList(GUI_Options::Arguments_Storable(Operation.MoreArguments)));
    Object.insert(QStringLiteral("Arguments"), QJsonArray::fromStringList(GUI_Options::Arguments_Storable(Encoding.Arguments)));
    Object.insert(QStringLiteral("IsStarted"), Encoding.Worker || Operation.Part);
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
    // One window at a time has the file: another one would take the operations which run in the first one for interrupted ones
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
bool GUI_Main::Queue_Save()
{
    if (!Queue_Own())
        return false;

    // What was kept, then the queue as it is now
    QJsonArray Array;
    for (const queue_item& Item : Queue_Kept)
        if (!Item.IsAgain) // Not started yet, the summary has it
            Array.append(Item.Json);
    for (const encoding& Encoding : Encodings)
    {
        const size_t Pos = Package_Find(Encoding.Id);
        if (Pos < Packages.size() && std::none_of(Queue_Kept.begin(), Queue_Kept.end(), [&Encoding](const queue_item& Item) { return !Item.IsAgain && Item.Id == Encoding.Id && Item.Json.value(QStringLiteral("Kind")).toString() == Queue_Kind(Encoding.Operation); }))
            Array.append(Queue_Json(Encoding, Packages[Pos]));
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
        return true;

    // Without it the queue runs as well: a failure is not said at each change
    const QString FileName = Queue_FileName();
    if (Content.isEmpty())
    {
        if (QFile::remove(FileName) || !QFile::exists(FileName))
            Queue_Saved = Content;
        return Content == Queue_Saved;
    }
    QSaveFile File(FileName);
    if (File.open(QIODevice::WriteOnly) && File.write(Content) == Content.size() && File.commit())
        Queue_Saved = Content;
    return Content == Queue_Saved;
}

//---------------------------------------------------------------------------
bool GUI_Main::Queue_Keep(bool IsForced)
{
    // Their cancellation does not remove them from the file
    const size_t Before = Queue_Kept.size();
    for (const encoding& Encoding : Encodings)
    {
        const size_t Pos = Package_Find(Encoding.Id);
        if (Pos >= Packages.size() || std::any_of(Queue_Kept.begin(), Queue_Kept.end(), [&Encoding](const queue_item& Item) { return !Item.IsAgain && Item.Id == Encoding.Id && Item.Json.value(QStringLiteral("Kind")).toString() == Queue_Kind(Encoding.Operation); }))
            continue;
        queue_item Item;
        Item.Id = Encoding.Id;
        Item.Json = Queue_Json(Encoding, Packages[Pos]);
        Queue_Kept.push_back(Item);
    }
    if (Queue_Save())
        return true;
    if (!IsForced)
        Queue_Kept.resize(Before); // The queue goes on. Else they stay: their cancellation does not remove what the file already has
    return false;
}

//---------------------------------------------------------------------------
bool GUI_Main::Queue_Keep_Ask()
{
    if (Queue_Keep())
        return true;
    if (Message_Ask(QMessageBox::Warning, tr("The queue can not be kept for the next start."), tr("The file %1 can not be written.").arg(QDir::toNativeSeparators(Queue_FileName())),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel, { { QMessageBox::Yes, tr("&Quit anyway") }, { QMessageBox::Cancel, tr("C&ontinue") } }) != QMessageBox::Yes)
        return false;
    Queue_Keep(true); // It may be possible later, e.g. when the incomplete files are removed from a full disk
    return true;
}

//---------------------------------------------------------------------------
QString GUI_Main::Queue_Key(const QStringList& Inputs, bool IsDirectory, path_cache& Cache)
{
    QStringList Keys;
    for (const QString& Input : Inputs)
        Keys << Path_Key(Input, IsDirectory, &Cache);
    Keys.sort();
    return Keys.join(QLatin1Char('\n'));
}

//---------------------------------------------------------------------------
bool GUI_Main::Queue_IsSame(const QJsonObject& Json, quint64 Id, const gui_package& Package, const QString& Kind, QString& Key, path_cache& Cache) const
{
    if (Json.value(QStringLiteral("Kind")).toString() != Kind)
        return false;
    if (Id == Package.Id)
        return true;
    if (Id && Package_Find(Id) < Packages.size())
        return false; // Another package which is open: the same content is not opened twice
    const bool IsDirectory = Json.value(QStringLiteral("IsDirectory")).toBool();
    if (IsDirectory != Package.IsDirectory)
        return false;
    if (Key.isEmpty())
        Key = Queue_Key(Package.Inputs, Package.IsDirectory, Cache);
    return Queue_Key(Json_Texts(Json, QStringLiteral("Inputs")), IsDirectory, Cache) == Key;
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Forget(const gui_package& Package, const operation& Operation)
{
    const auto IsAgain = [](const gui_summary_item& Item) { return !Item.Again.isEmpty(); };
    const bool HasAgain = std::any_of(Summary.begin(), Summary.end(), IsAgain) || std::any_of(Summary_Last.begin(), Summary_Last.end(), IsAgain);
    if (Queue_Kept.empty() && !HasAgain)
        return;
    const QString Kind = Queue_Kind(Operation);
    QString Key;
    path_cache Cache;
    Queue_Kept.erase(std::remove_if(Queue_Kept.begin(), Queue_Kept.end(), [&](const queue_item& Item) { return Queue_IsSame(Item.Json, Item.Id, Package, Kind, Key, Cache); }), Queue_Kept.end());

    // Also from the summary: it is done again
    for (std::vector<gui_summary_item>* Items : { &Summary, &Summary_Last })
        for (gui_summary_item& Item : *Items)
            if (IsAgain(Item) && Queue_IsSame(Item.Again, Item.Id, Package, Kind, Key, Cache))
            {
                Item.Again = QJsonObject();
                if (Items == &Summary_Last)
                    Summary_IsAgain = true;
                if (Summary_Window)
                    Summary_Window->Again_Remove(Item.Number);
            }
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Item_Check(queue_item& Item, QString& Name, QString& Replaced)
{
    const QStringList Inputs = Json_Texts(Item.Json, QStringLiteral("Inputs"));
    const QString Output = Item.Json.value(QStringLiteral("Output")).toString();
    const operation::kind Kind = Queue_Kind(Item.Json).Kind;
    const bool IsFile = Kind == operation::Encode || Kind == operation::Report; // The output is a file
    const bool IsInput = !Inputs.isEmpty() && std::all_of(Inputs.begin(), Inputs.end(), [](const QString& Input) { return QFileInfo::exists(Input); });
    const QString Directory = IsFile ? QFileInfo(Output).absolutePath() : Output; // Empty: next to the Matroska file
    Item.IsMissing = !IsInput || (!Directory.isEmpty() && !QFileInfo(Directory).isDir());
    Item.IsReplaced = IsFile && !Item.IsMissing && QFileInfo::exists(Output);
    gui_package Named; // The name the views give to the package
    Named.Inputs = Inputs;
    Named.IsDirectory = Item.Json.value(QStringLiteral("IsDirectory")).toBool();
    Name = Named.Name();
    Name = (Kind == operation::Encode ? tr("Encoding of %1") : (Kind == operation::Decode ? tr("Decoding of %1") : (Kind == operation::Check ? tr("Check of %1") : tr("Report about %1")))).arg(Name);
    if (Item.Json.value(QStringLiteral("IsEncoded")).toBool())
        Name = tr("%1 (encoded, its check was interrupted)").arg(Name);
    else if (Item.Json.value(QStringLiteral("IsStarted")).toBool())
        Name = tr("%1 (interrupted)").arg(Name);
    if (Item.IsMissing)
        Name = IsInput ? tr("%1 (directory not found: %2)").arg(Name, QDir::toNativeSeparators(Directory)) : tr("%1 (not found)").arg(Name);
    Replaced = Item.IsReplaced ? tr("%1, %2 of %3").arg(QDir::toNativeSeparators(Output), GUI_Summary::Size_Text((quint64)QFileInfo(Output).size()), QFileInfo(Output).lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))) : QString();
}

//---------------------------------------------------------------------------
static QString Names_List(const QStringList& Lines)
{
    if (Lines.size() <= Names_Max)
        return Lines.join(QLatin1Char('\n'));
    return QStringList(Lines.mid(0, Names_Max)).join(QLatin1Char('\n')) + QLatin1Char('\n') + QCoreApplication::translate("GUI_Main", "and %1 more").arg(Lines.size() - Names_Max);
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Again(const std::vector<quint64>& Numbers)
{
    if (!Action_Begin() || Close_Requested)
        return;

    // What can be done now
    std::vector<queue_item> List;
    QStringList Missing, Replaced;
    for (const std::vector<gui_summary_item>* Items : { &Summary_Last, &Summary })
        for (const gui_summary_item& Summary_Item : *Items)
        {
            if (Summary_Item.Again.isEmpty() || std::find(Numbers.begin(), Numbers.end(), Summary_Item.Number) == Numbers.end())
                continue;
            queue_item Item;
            Item.Id = Summary_Item.Id;
            Item.Json = Summary_Item.Again;
            Item.IsAgain = true;
            Item.Number = Summary_Item.Number;
            QString Name, Replaced_Name;
            Queue_Item_Check(Item, Name, Replaced_Name);
            if (Item.IsMissing)
            {
                Missing << Name;
                continue;
            }
            if (Item.IsReplaced)
                Replaced << Replaced_Name;
            if (Summary_Item.Kind == gui_summary_item::Kind_Encode)
            {
                // Written by the encoder too, it does not ask
                const QString FrameMd5 = FrameMd5_Output(Json_Texts(Item.Json, QStringLiteral("Inputs")), Options.Arguments(Operation_Encode));
                if (!FrameMd5.isEmpty() && QFileInfo::exists(FrameMd5))
                {
                    Item.IsFrameMd5Replaced = true;
                    if (!Replaced.contains(FrameMd5))
                        Replaced << FrameMd5;
                }
            }
            List.push_back(Item);
        }
    if (List.empty())
    {
        if (!Missing.isEmpty())
            Message_Ask(QMessageBox::Warning, Missing.size() == 1 ? tr("This operation can not be done now.") : tr("These operations can not be done now."), Names_List(Missing), QMessageBox::Ok, QMessageBox::Ok);
        else
            Status_Set(tr("This operation is not in the summary of the last queue any more"));
        return;
    }

    //User interaction: what the first run left
    if (!Replaced.isEmpty() || !Missing.isEmpty())
    {
        QStringList Texts;
        if (!Replaced.isEmpty())
            Texts << (Replaced.size() == 1 ? tr("This file exists and is replaced:") : tr("These files exist and are replaced:")) + QLatin1Char('\n') + Names_List(Replaced);
        if (!Missing.isEmpty())
            Texts << (Missing.size() == 1 ? tr("This operation can not be done now:") : tr("These operations can not be done now:")) + QLatin1Char('\n') + Names_List(Missing);
        if (Message_Ask(QMessageBox::Question, List.size() == 1 ? tr("Put 1 operation again in the queue?") : tr("Put %1 operations again in the queue?").arg(List.size()), Texts.join(QStringLiteral("\n\n")),
                        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel, { { QMessageBox::Yes, tr("&Queue again") } }) != QMessageBox::Yes || IsBusy())
            return;
    }

    // The packages which are closed are opened again, then their operation is in the queue
    path_cache Cache;
    QHash<QString, quint64> Opened; // Content of the open packages, if needed
    const auto Key = [&Cache](const QStringList& Inputs, bool IsDirectory) -> QString { return (IsDirectory ? QLatin1Char('/') : QLatin1Char('.')) + Queue_Key(Inputs, IsDirectory, Cache); };
    for (queue_item& Item : List)
    {
        size_t Pos = Item.Id ? Package_Find(Item.Id) : Packages.size();
        if (Pos >= Packages.size())
        {
            if (Opened.isEmpty())
                for (const gui_package& Package : Packages)
                    Opened.insert(Key(Package.Inputs, Package.IsDirectory), Package.Id);
            const QStringList Inputs = Json_Texts(Item.Json, QStringLiteral("Inputs"));
            const QString Item_Key = Key(Inputs, Item.Json.value(QStringLiteral("IsDirectory")).toBool());
            const auto Found = Opened.constFind(Item_Key);
            if (Found != Opened.constEnd())
                Pos = Package_Find(Found.value());
            else
            {
                const size_t Before = Packages.size();
                Open(Inputs);
                if (Packages.size() <= Before)
                {
                    Queue_NotRestored << QFileInfo(Inputs.value(0)).fileName();
                    Queue_Kept.push_back(Item); // For the message
                    continue;
                }
                Pos = Packages.size() - 1;
                Opened.insert(Item_Key, Packages[Pos].Id);
            }
        }
        Item.Id = Packages[Pos].Id;
        Item.IsRestoring = true;
        Queue_Kept.push_back(Item);
        for (std::vector<gui_summary_item>* Items : { &Summary_Last, &Summary })
            for (gui_summary_item& Other : *Items)
                if (Other.Number == Item.Number)
                    Other.Id = Item.Id;
    }
    if (!IsBusy())
        Queue_Restored();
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
    {
        Summary_Last.push_back(gui_summary_item::Json_From(Item.toObject()));
        Summary_Last.back().Number = ++Summary_LastNumber;
    }

    // Operations
    QStringList Names, Replaced;
    operation_count Count;
    size_t Missing = 0;
    const QJsonArray Array = Object.value(QStringLiteral("Encodings")).toArray();
    for (const QJsonValue& Value : Array)
    {
        queue_item Item;
        Item.Json = Value.toObject();
        const QStringList Inputs = Json_Texts(Item.Json, QStringLiteral("Inputs"));
        const QString Output = Item.Json.value(QStringLiteral("Output")).toString();
        const operation::kind Kind = Queue_Kind(Item.Json).Kind;
        const bool IsFile = Kind == operation::Encode || Kind == operation::Report; // The output is a file
        if (Inputs.isEmpty() || (Output.isEmpty() && IsFile))
            continue;
        QString Name, Replaced_Name;
        Queue_Item_Check(Item, Name, Replaced_Name);
        if (Item.IsReplaced)
            Replaced << Replaced_Name;
        if (Kind == operation::Encode && !Item.IsMissing)
        {
            // Written by the encoder too, it does not ask
            const QString FrameMd5 = FrameMd5_Output(Inputs, Json_Texts(Item.Json, QStringLiteral("Arguments")));
            if (!FrameMd5.isEmpty() && QFileInfo::exists(FrameMd5))
            {
                Item.IsFrameMd5Replaced = true;
                if (!Replaced.contains(FrameMd5))
                    Replaced << FrameMd5;
            }
        }
        Queue_Kept.push_back(Item);
        Count.Add(Kind);
        Names << Name;
        if (Item.IsMissing)
            Missing++;
    }
    Queue_Save(); // Without the summary

    if (!Queue_Kept.empty())
    {
        const bool IsOne = Queue_Kept.size() == 1;
        const bool CanStart = Missing < Queue_Kept.size();
        QString Informative = Names_List(Names);
        if (!Replaced.isEmpty())
            Informative += QStringLiteral("\n\n") + (Replaced.size() == 1 ? tr("This output file exists (e.g. incomplete after an interrupted encoding) and is replaced:") : tr("These output files exist (e.g. incomplete after an interrupted encoding) and are replaced:")) + QLatin1Char('\n') + Names_List(Replaced);
        Informative += QStringLiteral("\n\n") + (CanStart ? (IsOne ? tr("Do you want to do it now, from its start?") : tr("Do you want to do them now, from their start?"))
                                                          : (IsOne ? tr("It can not be done now (e.g. disk which is not connected).") : tr("They can not be done now (e.g. disk which is not connected).")));
        const QMessageBox::StandardButton Answer = Message_Ask(QMessageBox::Question, (IsOne ? tr("%1 was not finished when RAWcooked was closed.") : tr("%1 were not finished when RAWcooked was closed.")).arg(Count.Text()),
                                                               Informative,
                                                               (CanStart ? QMessageBox::Yes : QMessageBox::NoButton) | QMessageBox::No | QMessageBox::Cancel, CanStart ? QMessageBox::Yes : QMessageBox::Cancel,
                                                               { { QMessageBox::Yes, IsOne ? tr("&Start it") : tr("&Start them") }, { QMessageBox::No, IsOne ? tr("&Forget it") : tr("&Forget them") }, { QMessageBox::Cancel, tr("&Ask again at the next start") } });
        if (Answer == QMessageBox::No)
        {
            Queue_Kept.clear();
            Queue_Save();
        }
        else if (Answer == QMessageBox::Yes)
        {
            // Each one is opened as it was, it is in the queue after its analysis
            for (size_t i = 0; i < Queue_Kept.size(); i++)
            {
                if (Queue_Kept[i].IsMissing)
                    continue;
                const QStringList Inputs = Json_Texts(Queue_Kept[i].Json, QStringLiteral("Inputs"));
                const size_t Before = Packages.size();
                Open(Inputs);
                if (Packages.size() > Before)
                {
                    Queue_Kept[i].Id = Packages.back().Id;
                    Queue_Kept[i].IsRestoring = true;
                }
                else
                    Queue_NotRestored << QFileInfo(Inputs.front()).fileName(); // It stays for the next start
            }
            if (!IsBusy())
                Queue_Restored();
        }
    }

    if (!Summary_Last.empty())
    {
        Menu_Update(); // The summary can be shown again after its close
        OnMenu_Actions_Summary();
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Queue_Restored(bool IsCanceled)
{
    const auto Again_Forget = [this]() { Queue_Kept.erase(std::remove_if(Queue_Kept.begin(), Queue_Kept.end(), [](const queue_item& Item) { return Item.IsAgain; }), Queue_Kept.end()); }; // The summary still has them
    if (Close_Requested)
    {
        // Nothing new while the window waits for the end of what runs. The operations of the previous queue are proposed again at the next start
        for (queue_item& Item : Queue_Kept)
            Item.IsRestoring = false;
        Queue_NotRestored.clear();
        Again_Forget();
        Queue_Save();
        return;
    }

    // The packages are analyzed
    path_cache Cache;
    QSet<QString> Outputs;
    std::vector<encoding> List;
    volume_cache Volumes;
    QStringList Failed = Queue_NotRestored, NotLicensed;
    Queue_NotRestored.clear();
    const bool IsAgain = std::any_of(Queue_Kept.begin(), Queue_Kept.end(), [](const queue_item& Item) { return Item.IsAgain; });
    bool IsNotAnalyzed = false;
    for (queue_item& Item : Queue_Kept)
    {
        if (!Item.IsRestoring)
            continue;
        Item.IsRestoring = false;
        const size_t Pos = Package_Find(Item.Id);
        if (Pos >= Packages.size())
            continue;
        const operation Operation = Queue_Kind(Item.Json);
        const operation::kind Kind = Operation.Kind;
        const QStringList Files_Json = Json_Texts(Item.Json, QStringLiteral("Files"));
        bool IsPossible;
        if (Kind == operation::Encode)
            IsPossible = IsEncodable(Packages[Pos]);
        else if (Kind == operation::Report && Operation.Which == operation::Report_FrameMd5)
            IsPossible = IsFrameMd5Possible(Packages[Pos]);
        else if (Kind == operation::Report)
            IsPossible = Packages[Pos].Kind == gui_package::Kind_Uncompressed;
        else
            IsPossible = IsDecodable(Packages[Pos]);
        if (IsCanceled && Packages[Pos].Kind == gui_package::Kind_Unknown)
        {
            IsNotAnalyzed = true;
            continue; // The user knows why. It stays for the next start, except if it is from the summary
        }
        const quint64 Id = Item.Id;
        if (!IsPossible || IsEncoding(Pos) || IsSaving(Pos) || IsAnalyzing(Pos)
         || (Item.IsAgain && (Packages[Pos].IsModified() || std::any_of(List.begin(), List.end(), [Id](const encoding& Other) { return Other.Id == Id; }))) // One operation at a time
         || !std::all_of(Files_Json.begin(), Files_Json.end(), [](const QString& File) { return QFileInfo::exists(File); }))
        {
            Failed << Packages[Pos].Name(); // It stays for the next start
            continue;
        }
        if (Kind == operation::Encode && !Packages[Pos].IsLicenseIgnored && std::any_of(Packages[Pos].Tracks.begin(), Packages[Pos].Tracks.end(), [](const gui_track& Track) { return Track.IsNotLicensed; }))
        {
            NotLicensed << Packages[Pos].Name(); // Same, e.g. the license key was for the previous session only
            continue;
        }
        if ((Kind == operation::Encode || Kind == operation::Report) && !Item.IsReplaced && QFileInfo::exists(Item.Json.value(QStringLiteral("Output")).toString()))
        {
            Failed << Packages[Pos].Name(); // This file was not there when the question was asked
            continue;
        }
        if (Kind == operation::Encode || Kind == operation::Report)
        {
            const QString Key = Path_Key(Item.Json.value(QStringLiteral("Output")).toString(), false, &Cache);
            if (Outputs.contains(Key) || !Output_IsQueued(Key, Cache).isEmpty())
            {
                Failed << Packages[Pos].Name(); // It would replace the result of another operation
                continue;
            }
            Outputs.insert(Key);
        }
        encoding Encoding;
        Encoding.Id = Item.Id;
        Encoding.Operation = Operation;
        Encoding.Operation.Package = Pos;
        Encoding_Files_Set(Encoding, Files_Json);
        Encoding.Operation.Output = Item.Json.value(QStringLiteral("Output")).toString();
        Encoding.Operation.Output_IsReplaced = Item.IsReplaced;
        Encoding.Operation.MoreArguments = Json_Texts(Item.Json, QStringLiteral("MoreArguments"));
        if (Item.IsAgain)
            Encoding.Arguments = Operation_Arguments(Encoding.Operation); // As for a new one, with the license key if any
        else
            Encoding.Arguments = Json_Texts(Item.Json, QStringLiteral("Arguments"));
        if (Kind == operation::Encode && (Item.IsReplaced || Item.IsFrameMd5Replaced || Item.Json.value(QStringLiteral("IsStarted")).toBool()))
            Encoding.Arguments.removeAll(QStringLiteral("-n")); // What the interrupted encoding left is replaced, the user accepted it
        if (!Item.IsAgain && !Options.LicenseKey.isEmpty())
            Encoding.Arguments = QStringList { QStringLiteral("--license"), Options.LicenseKey } + Encoding.Arguments;
        Space_Set(Encoding, Volumes);
        List.push_back(Encoding);
    }
    if (!List.empty())
    {
        if (!Space_Ask(List, Volumes))
        {
            Again_Forget();
            Status_Set(IsAgain ? tr("Not started") : tr("Not started, the queue is proposed again at the next start"));
            return;
        }
        Encodings_Add(List);
    }
    if (IsAgain)
    {
        Again_Forget();
        Queue_Save();
        Failed += NotLicensed;
        if (!Failed.isEmpty())
            Message_Ask(QMessageBox::Warning, Failed.size() == 1 ? tr("This operation can not be put again in the queue now.") : tr("%1 operations can not be put again in the queue now.").arg(Failed.size()),
                        Names_List(Failed) + QStringLiteral("\n\n") + tr("The package can not be opened, is in the queue, being saved or analyzed, has modified metadata or is not in the license (Options > License...), its files were changed, or its output file exists or is the one of another operation."), QMessageBox::Ok, QMessageBox::Ok);
        return;
    }
    if (IsNotAnalyzed && List.empty())
        Status_Set(tr("Not started, the queue is proposed again at the next start"));
    Failed += NotLicensed;
    if (!Failed.isEmpty())
        Message_Ask(QMessageBox::Warning, Failed.size() == 1 ? tr("This operation can not be started now, it is proposed again at the next start.") : tr("%1 operations can not be started now, they are proposed again at the next start.").arg(Failed.size()),
                    Names_List(Failed) + QStringLiteral("\n\n") + tr("The package can not be opened, is in the queue, being saved or analyzed, or is not in the license (Options > License...), its files were changed, or its output file exists or is the one of another operation."), QMessageBox::Ok, QMessageBox::Ok);
}
