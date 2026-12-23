/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
// GUI_Main: analyses of all the files of a package, in the background
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_Worker.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Main_Metadata.h"
#include "GUI/Qt/GUI_Main_Output_Log.h"
#include <QApplication>
#include <QStackedWidget>
#include <QTimer>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Delay (ms) before what waits for the end of a question or of the typing of a value is tried again
static const int Analyses_Delay = 250;

//***************************************************************************
// Packages
//***************************************************************************

//---------------------------------------------------------------------------
bool GUI_Main::IsDiscarded(size_t Package) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    return std::any_of(Analyses.begin(), Analyses.end(), [Id](const analysis& Item) { return Item.Id == Id && !Item.Operation.IsAutomatic && !Item.IsCanceled; });
}

//---------------------------------------------------------------------------
bool GUI_Main::IsAnalyzing(size_t Package) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    return std::any_of(Analyses.begin(), Analyses.end(), [Id](const analysis& Analysis) { return Analysis.Id == Id && !Analysis.Operation.IsAutomatic; });
}

//---------------------------------------------------------------------------
bool GUI_Main::IsReading(size_t Package) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    return std::any_of(Analyses.begin(), Analyses.end(), [Id](const analysis& Analysis) { return Analysis.Id == Id && Analysis.Operation.IsAutomatic; });
}

//---------------------------------------------------------------------------
bool GUI_Main::Analyses_IsHeld() const
{
    return QApplication::activeModalWidget() || QApplication::activePopupWidget() || Metadata->Editor_IsOpen();
}

//***************************************************************************
// Start
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Analyses_Add(const std::vector<size_t>& List, bool IsAutomatic)
{
    size_t Added = 0;
    for (const size_t Pos : Idle(List))
    {
        const quint64 Id = Packages[Pos].Id;
        if (IsReading(Pos))
        {
            if (IsAutomatic)
                continue;
            for (auto Analysis = Analyses.begin(); Analysis != Analyses.end();)
            {
                if (Analysis->Id != Id)
                {
                    ++Analysis;
                    continue;
                }
                Analysis_Stop(*Analysis); // The files may have changed since its start
                Analysis = Analyses.erase(Analysis);
            }
        }
        analysis Analysis;
        Analysis.Id = Id;
        Analysis.Operation.Kind = operation::Analyze;
        Analysis.Operation.Package = Pos;
        Analysis.Operation.IsAutomatic = IsAutomatic;
        Analyses.push_back(Analysis);
        Added++;
    }
    if (!Added)
        return;

    Analyses_Start();
    if (!IsAutomatic) // Else not an action of the user: what the status bar says (e.g. the result of a save) stays
    {
        const size_t Waiting = (size_t)std::count_if(Analyses.begin(), Analyses.end(), [](const analysis& Analysis) { return !Analysis.Worker && !Analysis.Operation.IsAutomatic; });
        if (Waiting)
            Status_Set(Waiting == 1 ? tr("1 analysis waits for the end of another one") : tr("%1 analyses wait for the end of other ones").arg(Waiting));
        else
            Status_Set(tr("Analysis started"));
        Files->Refresh();
        Metadata->Help_Update();
    }
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Analyses_Start()
{
    if (Close_Requested)
        return; // The window is closing
    Analyses_Forget();

    // The ones the user asked for do not wait for the ones for the Metadata view
    for (const bool IsAutomatic : { false, true })
    {
        if (std::any_of(Analyses.begin(), Analyses.end(), [IsAutomatic](const analysis& Analysis) { return Analysis.Operation.IsAutomatic == IsAutomatic && Analysis.Worker; }))
            continue;
        const auto Next = std::find_if(Analyses.begin(), Analyses.end(), [IsAutomatic](const analysis& Analysis) { return Analysis.Operation.IsAutomatic == IsAutomatic; });
        if (Next != Analyses.end())
            Analysis_Start(*Next, Package_Find(Next->Id));
    }

    Workers_Timer();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Analysis_Start(analysis& Analysis, size_t Pos)
{
    operation& Operation = Analysis.Operation;
    Operation.Package = Pos;
    GUI_Worker* Worker = new GUI_Worker(this);
    Worker->Arguments = Operation_Arguments(Operation);
    Worker->AnalyzeOnly = true;
    Worker->FirstLast = Operation.FirstLast;
    Worker->Metadata = true;
    Worker->Rules = true; // All the rule sets: the ones which are shown can change without another analysis

    // Questions
    const quint64 Id = Analysis.Id;
    const auto About = [this, Id]() -> QString
    {
        const size_t Pos = Package_Find(Id);
        return Pos < Packages.size() ? tr("Analyzing %1").arg(Packages[Pos].Name()) : QString();
    };
    const auto Answered = [this, Worker](bool IsYes, const QString& Log_Text)
    {
        for (analysis& Item : Analyses)
            if (Item.Worker == Worker && !Worker->IsCanceled()) // Else the question was closed without answer
            {
                if (!IsYes)
                    Item.Refused = true;
                Item.Log += Worker->Log_Take() + Log_Text + QLatin1Char('\n');
            }
    };
    Worker->Ask_Overwrite = [this, Worker, About, Answered](const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)
    {
        QString Log_Text;
        const bool IsYes = Worker_Ask_Overwrite(About(), FileName, ExtraText, Worker->Arguments, CanApplyToAll, ApplyToAll, Log_Text);
        Answered(IsYes, Log_Text);
        return IsYes;
    };
    Worker->Ask_Question = [this, About, Answered](const QString& Text, const QString& Warnings_Text)
    {
        QString Log_Text;
        const bool IsYes = Worker_Ask_Question(About(), Text, Warnings_Text, Log_Text);
        Answered(IsYes, Log_Text);
        return IsYes;
    };
    connect(Worker, &GUI_Worker::Finished, this, [this]() { Analyses_After(); });
    Analysis.Worker = Worker;
    Analysis.Refused = false;
    Worker->Start();
    Analysis.Log = Log_Begin_Text(Operation, *Worker->Results());
}

//***************************************************************************
// Cancellation
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Analysis_Cancel(quint64 Id)
{
    // Without question: nothing is lost
    const auto Analysis = std::find_if(Analyses.begin(), Analyses.end(), [Id](const analysis& Item) { return Item.Id == Id; });
    if (Analysis == Analyses.end() || Analysis->IsCanceled)
        return;
    if (Analysis->Worker && !Analysis->Operation.IsAutomatic)
    {
        Analysis->IsCanceled = true;
        Analysis->Worker->Cancel();
        Files->Encodings_Update();
        return;
    }

    // The package is as before. For the Metadata view: not again while it is shown
    const size_t Pos = Package_Find(Id);
    if (Pos < Packages.size())
        Status_Set(tr("%1: Analysis of all the files canceled").arg(Packages[Pos].Name()));
    Analysis_Stop(*Analysis);
    Analyses.erase(Analysis);
    Analyses_Start();
    Files->Refresh();
    Metadata->Help_Update();
    Menu_Update();
    QMetaObject::invokeMethod(this, [this]() { Analyses_End(); }, Qt::QueuedConnection);
}

//---------------------------------------------------------------------------
void GUI_Main::Analysis_Stop(analysis& Analysis)
{
    GUI_Worker* Worker = Analysis.Worker;
    Analysis.Worker = nullptr;
    if (!Worker)
        return;
    Worker->disconnect(this);
    connect(Worker, &GUI_Worker::Finished, Worker, &QObject::deleteLater);
    if (Worker->IsFinished())
        Worker->deleteLater(); // Its results were waiting
    else
        Worker->Cancel();
}

//---------------------------------------------------------------------------
void GUI_Main::Analyses_Drop()
{
    for (analysis& Analysis : Analyses)
    {
        if (Analysis.Operation.IsAutomatic)
            Metadata_Analyzed.remove(Analysis.Id); // Read later if the window stays
        Analysis_Stop(Analysis);
    }
    Analyses.clear();
    Analyses_Timer->stop();
    Workers_Timer();
}

//---------------------------------------------------------------------------
void GUI_Main::Analyses_Forget()
{
    const size_t Before = Analyses.size();
    for (auto Analysis = Analyses.begin(); Analysis != Analyses.end();)
    {
        const size_t Pos = Package_Find(Analysis->Id);
        if (Pos < Packages.size() && (!Analysis->Operation.IsAutomatic || (!IsEncoding(Pos) && !IsSaving(Pos) && !Packages[Pos].IsModified())))
        {
            ++Analysis;
            continue;
        }
        Metadata_Analyzed.remove(Analysis->Id); // Read later
        Analysis_Stop(*Analysis);
        Analysis = Analyses.erase(Analysis);
    }
    if (Analyses.size() != Before)
        QMetaObject::invokeMethod(this, [this]() { Analyses_End(); }, Qt::QueuedConnection);
}

//***************************************************************************
// End
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Analyses_After()
{
    const auto IsEnded = [](const analysis& Analysis) { return Analysis.Worker && Analysis.Worker->IsFinished(); };
    if (Close_Requested || std::none_of(Analyses.begin(), Analyses.end(), IsEnded))
        return;

    // Not under a question, a menu or an editor: they may be about the content which is replaced
    if (Analyses_IsHeld())
    {
        Analyses_Timer->start(Analyses_Delay);
        return;
    }

    Analyses_Forget();
    for (;;)
    {
        const auto Item = std::find_if(Analyses.begin(), Analyses.end(), IsEnded);
        if (Item == Analyses.end())
            break;
        analysis Analysis = *Item;
        Analysis_Finish(Analysis);
        if (Analysis.IsAgain)
        {
            // Same place: it is the next one
            Analysis.IsAgain = false;
            *Item = Analysis;
        }
        else
            Analyses.erase(Item);
    }
    Analyses_Start();
    Workers_Timer();
    Files->Refresh();
    Menu_Update();

    // Values in the Metadata view, and its next packages to read
    Metadata_IsOutdated = true;
    Saves_After();

    Analyses_End();
}

//---------------------------------------------------------------------------
void GUI_Main::Analyses_End()
{
    if ((!Analyses_Count && !Analyses_Errors) || Close_Requested)
        return;
    if (std::any_of(Analyses.begin(), Analyses.end(), [](const analysis& Analysis) { return !Analysis.Operation.IsAutomatic; }) || (!Analyses_Count && !Analyses.empty()))
        return; // The ones for the Metadata view are waited for only if they are alone
    if (IsBusy() || Analyses_IsHeld())
    {
        Analyses_Timer->start(Analyses_Delay);
        return;
    }
    const size_t Count = Analyses_Count;
    const size_t Failed = Analyses_Failed;
    const size_t Errors = Analyses_Errors;
    const QString ErrorText = Analyses_ErrorText;
    const QStringList Hints = Analyses_Hints;
    Analyses_Count = 0;
    Analyses_Failed = 0;
    Analyses_Errors = 0;
    Analyses_ErrorText.clear();
    Analyses_Hints.clear();
    const QString Text = Count <= 1 ? Analyses_Text : (!Failed ? tr("%1 analyses finished").arg(Count) : (Failed == 1 ? tr("1 of %1 analyses failed").arg(Count) : tr("%1 of %2 analyses failed").arg(Failed).arg(Count)));
    if (Count > 1)
        Status_Set(Text);
    if (Count && !Analyses_IsCanceled) // Else the user is there
        Notify(Text, Failed != 0);
    if (Errors)
        Errors_Show(tr("analyzing"), ErrorText, Hints);
}

//---------------------------------------------------------------------------
void GUI_Main::Analysis_Finish(analysis& Analysis)
{
    GUI_Worker* Worker = Analysis.Worker;
    Analysis.Worker = nullptr;
    Worker->deleteLater();

    // Log, in one block
    QString Text = Analysis.Log + Worker->Log_Take();
    if (Analysis.IsCanceled)
        Text += tr("Canceled by the user") + QLatin1Char('\n');
    Log_Block(Text);
    Analysis.Log.clear();

    // Results in the package, as for an operation of the window
    const size_t Pos = Package_Find(Analysis.Id);
    if (Pos >= Packages.size())
        return;
    const operation Operation = [&]() { operation Result = Analysis.Operation; Result.Package = Pos; return Result; }(); // Analysis may have the next one after this
    Done = Worker->Results();
    Done_Kind = Operation.Kind;
    Done_Refused = Analysis.Refused;
    Done_Canceled = Analysis.IsCanceled;
    Done_Analysis = &Analysis;
    const size_t Errors_Before = Analyses_Errors;
    Operation_Finish(Operation);
    Done = nullptr;
    Done_Canceled = false;
    Done_Analysis = nullptr;
    if (Analysis.IsAgain)
        return;

    // Result: it stays in the status bar. The result of the operation before an analysis for the Metadata view stays;
    // if it is the status of this package, the analysis may have changed it
    const gui_package& Package = Packages[Pos];
    if (Analysis.IsCanceled && Views->currentWidget() == Metadata)
        Metadata_Analyzed.insert(Package.Id); // Not started again at once
    if (!Operation.IsAutomatic)
    {
        Analyses_Count++;
        if (Analyses_Errors != Errors_Before)
            Analyses_Failed++;
        Analyses_Text = tr("%1: %2").arg(Package.Name(), Package.Status);
        Analyses_IsCanceled = Analysis.IsCanceled;
        Status_Set(Analyses_Text, Package.Id);
    }
    else if (Status_Package == Package.Id)
    {
        const QString Note = Status_Note;
        Status_Set(tr("%1: %2").arg(Package.Name(), Package.Status) + (Note.isEmpty() ? QString() : QStringLiteral(" - ") + Note), Package.Id);
        Status_Note = Note;
    }
}
