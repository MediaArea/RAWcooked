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
#include <QApplication>
#include <QFileInfo>
#include <QPointer>
#include <QTimer>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Period of the update of the progress of the encodings (ms)
static const int Encodings_Period = 250;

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
std::vector<size_t> GUI_Main::Idle(std::vector<size_t> List) const
{
    List.erase(std::remove_if(List.begin(), List.end(), [this](size_t Pos) { return IsEncoding(Pos); }), List.end());
    return List;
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
    // A new series: the messages about the previous one were shown
    if (Encodings.empty())
    {
        Encodings_Count = 0;
        Encodings_Errors = 0;
        Encodings_ErrorText.clear();
        Encodings_Hints.clear();
    }

    // The arguments come from the preferences as they are now, as the choices made for the encoding
    size_t Added = 0;
    for (const operation& Operation : List)
    {
        if (Operation.Package >= Packages.size() || IsEncoding(Operation.Package))
            continue;
        encoding Encoding;
        Encoding.Operation = Operation;
        Encoding.Id = Packages[Operation.Package].Id;
        Encoding.Arguments = Operation_Arguments(Operation);
        Encodings.push_back(Encoding);
        Added++;
    }

    Encodings_Start();
    const size_t Queued = (size_t)std::count_if(Encodings.begin(), Encodings.end(), [](const encoding& Encoding) { return !Encoding.Worker; });
    if (Queued)
        Status_Set(Queued == 1 ? tr("1 encoding waits for the end of another one") : tr("%1 encodings wait for the end of other ones").arg(Queued));
    else if (Added)
        Status_Set(Added == 1 ? tr("Encoding started") : tr("%1 encodings started").arg(Added));
    Files->Refresh();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encodings_Start()
{
    if (Close_Requested)
        return; // Nothing new while the window waits for the end of the encodings

    size_t Running = (size_t)std::count_if(Encodings.begin(), Encodings.end(), [](const encoding& Encoding) { return Encoding.Worker != nullptr; });
    const size_t Max = Encodings_Max();
    for (encoding& Encoding : Encodings)
    {
        if (Running >= Max)
            break;
        if (Encoding.Worker)
            continue;
        const size_t Pos = Package_Find(Encoding.Id);
        if (Pos >= Packages.size())
            continue; // Not expected: a package is not closed while encoded or queued

        // What the run changes in a file which has the name of the output
        operation& Operation = Encoding.Operation;
        Operation.Package = Pos;
        const QFileInfo Info(Operation.Output);
        Operation.Output_Existed = Info.exists();
        Operation.Output_Size = Info.size();
        Operation.Output_Time = Info.lastModified();

        // Process
        GUI_Worker* Worker = new GUI_Worker(this);
        Worker->Arguments = Encoding.Arguments;
        Worker->Overwrite = true; // Accepted by the user when the output file was chosen
        const quint64 Id = Encoding.Id;
        Worker->Ask_Overwrite = [this, Id](const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)
        {
            ApplyToAll = false;

            // The log file of the preferences is replaced by each operation: the user chose it for this
            const QString Log_FileName = Options.Log_FileName();
            if (!Log_FileName.isEmpty() && Path_Key(FileName, false) == Path_Key(Log_FileName, false))
                return true;

            const size_t Pos = Package_Find(Id);
            QMessageBox::StandardButtons Buttons = QMessageBox::Yes | QMessageBox::No;
            button_texts Texts = { { QMessageBox::Yes, tr("&Replace") }, { QMessageBox::No, tr("&Keep") } };
            if (CanApplyToAll)
            {
                Buttons |= QMessageBox::YesToAll | QMessageBox::NoToAll;
                Texts.push_back({ QMessageBox::YesToAll, tr("Replace &all") });
                Texts.push_back({ QMessageBox::NoToAll, tr("Keep a&ll") });
            }
            const QMessageBox::StandardButton Answer = Message_Ask(QMessageBox::Question, tr("File '%1' already exists%2. Replace it?").arg(FileName, ExtraText),
                                                                   Pos < Packages.size() ? tr("Encoding of %1").arg(Packages[Pos].Name()) : QString(), Buttons, QMessageBox::No, Texts);
            ApplyToAll = Answer == QMessageBox::YesToAll || Answer == QMessageBox::NoToAll;
            const bool IsYes = Answer == QMessageBox::Yes || Answer == QMessageBox::YesToAll;
            if (!IsYes)
                for (encoding& Item : Encodings)
                    if (Item.Id == Id)
                        Item.Refused = true;
            return IsYes;
        };
        Worker->Ask_Question = [this, Id](const QString& Text, const QString& Warnings_Text)
        {
            // The question may be about warnings the job just wrote (the log has them at the end of the encoding)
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
            if (Text.startsWith(QLatin1String("Do you want to continue")))
                Texts = { { QMessageBox::Yes, tr("&Continue") }, { QMessageBox::No, tr("&Stop") } };
            const size_t Pos = Package_Find(Id);
            const QPointer<QMessageBox> Box = Message_Create(this, QMessageBox::Question, Text_Full, QMessageBox::Yes | QMessageBox::No, QMessageBox::No, Texts);
            if (Pos < Packages.size())
                Box->setInformativeText(tr("Encoding of %1").arg(Packages[Pos].Name()));
            if (!Details.isEmpty())
                Box->setDetailedText(Details);
            Box->exec();
            const bool IsYes = Box && Box->clickedButton() && Box->clickedButton() == Box->button(QMessageBox::Yes);
            delete Box;
            if (!IsYes)
                for (encoding& Item : Encodings)
                    if (Item.Id == Id)
                        Item.Refused = true; // If the encoding stops there, it is the choice of the user, not a failure
            return IsYes;
        };
        connect(Worker, &GUI_Worker::Finished, this, [this, Worker]() { Encoding_Finished(Worker); });
        Encoding.Worker = Worker;
        Worker->Start();
        Encoding.Log = Log_Begin_Text(Operation, *Worker->Results());
        Running++;
    }

    if (Running)
    {
        if (!Encodings_Timer->isActive())
            Encodings_Timer->start(Encodings_Period);
    }
    else
        Encodings_Timer->stop();
    Files->Encodings_Update();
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
        const size_t Pos = Package_Find(Encoding->Id);
        if (Pos < Packages.size())
        {
            Packages[Pos].Status = tr("Encoding canceled");
            Packages[Pos].IsError = false;
        }
        Encoding = Encodings.erase(Encoding);
    }
    for (encoding& Encoding : Encodings)
        Encoding.Worker->Cancel();
    Files->Refresh();
    Menu_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Pause(quint64 Id)
{
    for (encoding& Encoding : Encodings)
        if (Encoding.Id == Id && Encoding.Worker)
            Encoding.Worker->Pause();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Resume(quint64 Id)
{
    for (encoding& Encoding : Encodings)
        if (Encoding.Id == Id && Encoding.Worker)
            Encoding.Worker->Resume();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Cancel(quint64 Id)
{
    const auto Find = [this, Id]() { return std::find_if(Encodings.begin(), Encodings.end(), [Id](const encoding& Encoding) { return Encoding.Id == Id; }); };
    auto Encoding = Find();
    if (Encoding == Encodings.end())
        return;
    const size_t Pos = Package_Find(Id);

    // A queued one did nothing yet
    if (!Encoding->Worker)
    {
        Encodings.erase(Encoding);
        if (Pos < Packages.size())
        {
            Packages[Pos].Status = tr("Encoding canceled");
            Packages[Pos].IsError = false;
            Status_Set(tr("%1: %2").arg(Packages[Pos].Name(), Packages[Pos].Status));
        }
        Files->Refresh();
        Menu_Update();
        return;
    }

    // Hours of work are not canceled by a click alone. The encoding goes on while the question is shown
    if (Encoding->Worker->IsCanceled())
        return;
    if (Message_Ask(QMessageBox::Question, tr("Cancel the encoding of %1?").arg(Pos < Packages.size() ? Packages[Pos].Name() : QString()), QString(),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No,
                    { { QMessageBox::Yes, tr("&Cancel the encoding") }, { QMessageBox::No, tr("C&ontinue") } }) != QMessageBox::Yes)
        return;
    Encoding = Find(); // It may have ended meanwhile
    if (Encoding == Encodings.end() || !Encoding->Worker)
        return;
    Encoding->Worker->Cancel();
    Files->Encodings_Update();
}

//---------------------------------------------------------------------------
bool GUI_Main::Encoding_View(size_t Package, encoding_view& View) const
{
    if (Package >= Packages.size())
        return false;
    const quint64 Id = Packages[Package].Id;
    size_t Queued_Pos = 0;
    for (const encoding& Encoding : Encodings)
    {
        if (!Encoding.Worker)
            Queued_Pos++;
        if (Encoding.Id != Id)
            continue;

        View = encoding_view();
        if (!Encoding.Worker)
        {
            View.IsQueued = true;
            View.Text = tr("Waiting (%1 in the queue)").arg(Queued_Pos);
            return true;
        }
        const GUI_Worker* Worker = Encoding.Worker;
        quint64 Current, Total;
        Worker->Progress(Current, Total, View.Details);
        if (Total)
            View.Percent = Current >= Total ? 100 : (int)((double)Current / (double)Total * 100);
        View.IsPaused = Worker->IsPaused();
        View.IsCanceling = Worker->IsCanceled();
        if (View.IsCanceling)
            View.Text = tr("Canceling...");
        else
        {
            switch (Worker->Phase())
            {
                case GUI_Job::Phase_Files   : View.Text = tr("Analyzing"); break;
                case GUI_Job::Phase_Encoder : View.Text = tr("Encoding"); break;
                case GUI_Job::Phase_Check   : View.Text = tr("Checking"); break;
            }
            if (View.Percent >= 0)
                View.Text = tr("%1 %2%").arg(View.Text).arg(View.Percent);
            if (View.IsPaused)
                View.Text = tr("Paused, %1").arg(View.Text.at(0).toLower() + View.Text.mid(1));
        }
        return true;
    }
    return false;
}

//---------------------------------------------------------------------------
void GUI_Main::OnEncodings_Timer()
{
    for (encoding& Encoding : Encodings)
        if (Encoding.Worker)
            Encoding.Log += Encoding.Worker->Log_Take();
    Files->Encodings_Update();
}

//***************************************************************************
// End of an encoding
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main::Encoding_Finished(GUI_Worker* Worker)
{
    const auto Item = std::find_if(Encodings.begin(), Encodings.end(), [Worker](const encoding& Encoding) { return Encoding.Worker == Worker; });
    if (Item == Encodings.end())
        return;
    encoding Encoding = *Item;
    Encodings.erase(Item);
    Worker->deleteLater();

    // Log, in one block
    QString Text = Encoding.Log + Worker->Log_Take();
    if (Worker->IsCanceled())
        Text += tr("Canceled by the user") + QLatin1Char('\n');
    Log_Block(Text);

    // Results in the package, as for an operation of the window
    const size_t Pos = Package_Find(Encoding.Id);
    if (Pos < Packages.size())
    {
        Encoding.Operation.Package = Pos;
        Done = Worker->Results();
        Done_Kind = operation::Encode;
        Done_Refused = Encoding.Refused;
        Operation_Finish(Encoding.Operation);
        Done = nullptr;
        Status_Set(tr("%1: %2").arg(Packages[Pos].Name(), Packages[Pos].Status));
    }
    Encodings_Count++;

    // Next ones
    Encodings_Start();
    Files->Refresh(); // The metadata view is not refreshed: a value may be being typed (the fields of the package can be edited again without it)
    Menu_Update();

    // End of the queue
    if (Encodings.empty())
    {
        if (Close_Requested)
        {
            if (!IsBusy())
            {
                Close_Requested = false;
                QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection); // The window was waiting for the end of the encodings
            }
            return;
        }
        QApplication::alert(this); // The user may be in another window
        if (Encodings_Errors)
            Encodings_Errors_Show();
        else if (Encodings_Count > 1)
            Status_Set(tr("%1 encodings finished").arg(Encodings_Count));
    }
}

//---------------------------------------------------------------------------
void GUI_Main::Encodings_Errors_Show()
{
    Encodings_ErrorsPending = false;
    if (!Encodings_Errors)
        return;

    // Not in the middle of an operation of the window or of a question
    if (IsBusy())
    {
        Encodings_ErrorsPending = true; // At the end of the batch
        return;
    }
    if (QApplication::activeModalWidget())
    {
        QTimer::singleShot(1000, this, [this]() { Encodings_Errors_Show(); });
        return;
    }

    const size_t Count = Encodings_Count;
    const size_t Errors = Encodings_Errors;
    const QString ErrorText = Encodings_ErrorText;
    const QStringList Hints = Encodings_Hints;
    Encodings_Count = 0;
    Encodings_Errors = 0;
    Encodings_ErrorText.clear();
    Encodings_Hints.clear();
    if (Count > 1)
        Status_Set(Errors == 1 ? tr("1 of %1 encodings failed").arg(Count) : tr("%1 of %2 encodings failed").arg(Errors).arg(Count));
    Errors_Show(tr("encoding"), ErrorText, Hints);
}
