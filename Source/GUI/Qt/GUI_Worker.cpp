/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Worker.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QEventLoop>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QtEndian>
#include <cerrno>
#include <mutex>
#include <thread>
#include <vector>
#if defined(Q_OS_WIN)
    #include <qt_windows.h>
    #include <io.h>
    #include <stdio.h>
#else
    #include <signal.h>
    #include <unistd.h>
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
const char GUI_Worker::Option[] = "--worker";

//---------------------------------------------------------------------------
// Period of the progress messages of the process (ms)
static const int Progress_Period = 200;

//---------------------------------------------------------------------------
// A canceled process which does not end in this time (ms) is stopped
static const int Cancel_Timeout = 60000;

//---------------------------------------------------------------------------
// Messages between the window and the process: size (32-bit big endian), then the content, which starts with its kind
enum message_kind : quint8
{
    Message_Request = 1,    // To the process: arguments and configuration of the job
    Message_Cancel,         // To the process
    Message_Answer,         // To the process: yes, apply to all
    Message_Progress,       // From the process: phase, current, total, text, encoder started, encoded, full check after the encoder, count of writes which are never cut and file of one of them
    Message_Log,            // From the process: text
    Message_Question,       // From the process: is overwrite, text (file name), extra text, can apply to all
    Message_Results,        // From the process: results of the job
    Message_InUse,          // From the process: file used by another program, apply to all as answered before
    Message_InUse_Answer,   // To the process: answer, apply to all
    Message_Stop,           // To the process: it ends without waiting for the job, after the writes which are never cut
    Message_Stopped,        // From the process, at its end after Message_Stop: what the library says about the files written by the job (text), if it says something
};

//---------------------------------------------------------------------------
static QByteArray Message_Frame(const QByteArray& Content)
{
    QByteArray Frame(4, '\0');
    qToBigEndian<quint32>((quint32)Content.size(), Frame.data());
    return Frame + Content;
}

//---------------------------------------------------------------------------
// Content of the next complete message, removed from Buffer; false if there is none yet
static bool Message_Take(QByteArray& Buffer, QByteArray& Content)
{
    if (Buffer.size() < 4)
        return false;
    const quint32 Size = qFromBigEndian<quint32>(Buffer.constData());
    if ((quint32)Buffer.size() - 4 < Size)
        return false;
    Content = Buffer.mid(4, (int)Size);
    Buffer.remove(0, 4 + (int)Size);
    return true;
}

//---------------------------------------------------------------------------
static void Stream_Init(QDataStream& Stream)
{
    Stream.setVersion(QDataStream::Qt_5_15); // Same program on both sides, any fixed version is fine
}

//***************************************************************************
// Process of the window: programs started in a group which is paused as a whole
//***************************************************************************

#if defined(Q_OS_UNIX)
//---------------------------------------------------------------------------
// In the new process: it leads a process group, the programs it starts stay in it (GUI_Job::Programs_SameGroup)
static void Worker_Child()
{
    setpgid(0, 0);
}
#endif

//---------------------------------------------------------------------------
class worker_process : public QProcess
{
public:
    explicit worker_process(QObject* Parent) : QProcess(Parent) {}
#if defined(Q_OS_UNIX) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
protected:
    void                        setupChildProcess() override { Worker_Child(); }
#endif
};

//***************************************************************************
// Internal data
//***************************************************************************

//---------------------------------------------------------------------------
struct GUI_Worker::private_data
{
    worker_process*             Process = nullptr;
    QByteArray                  Buffer;                 // Output of the process not yet read as messages
    QTimer*                     Cancel_Timer = nullptr;
    bool                        NeverStopped = false;
    #if defined(Q_OS_WIN)
        HANDLE                  Group = nullptr;        // Job object of the process and of what it starts
    #endif

    // State
    bool                        IsPaused = false;
    bool                        IsCanceled = false;
    bool                        IsFinished = false;
    int                         Asking = 0;             // Questions being asked: the end is said after them
    bool                        Finished_Pending = false;
    bool                        IsStarted = true;       // False if the process could not be started

    // Progress
    int                         Phase = GUI_Job::Phase_Files;
    quint64                     Current = 0;
    quint64                     Total = 0;
    QString                     Text;
    bool                        IsEncoderStarted = false;
    bool                        IsEncoded = false;
    bool                        IsCheckFull = false;
    QString                     Log;
    quint32                     Writing = 0;
    QString                     Writing_FileName;
    quint64                     Messages = 0;
    QString                     Stopped;

    // Results
    GUI_Job*                    Results = nullptr;
    bool                        HasResults = false;

    void                        Send(const QByteArray& Content);
    void                        Group_Pause(bool Pause);
    void                        Group_Kill();
};

//---------------------------------------------------------------------------
void GUI_Worker::private_data::Send(const QByteArray& Content)
{
    if (Process && Process->state() != QProcess::NotRunning)
        Process->write(Message_Frame(Content));
}

//---------------------------------------------------------------------------
#if defined(Q_OS_WIN)
typedef LONG (NTAPI* nt_process_function)(HANDLE);
static nt_process_function Nt_Function(const char* Name)
{
    HMODULE Module = GetModuleHandleW(L"ntdll.dll");
    return Module ? (nt_process_function)GetProcAddress(Module, Name) : nullptr;
}
#endif

//---------------------------------------------------------------------------
void GUI_Worker::private_data::Group_Pause(bool Pause)
{
    if (!Process || Process->state() == QProcess::NotRunning)
        return;
    #if defined(Q_OS_WIN)
        // Each process of the job object (the programs started by the process are in a job object inside it)
        const nt_process_function Function = Nt_Function(Pause ? "NtSuspendProcess" : "NtResumeProcess");
        if (!Function)
            return;
        std::vector<DWORD> Ids;
        if (Group)
        {
            struct
            {
                JOBOBJECT_BASIC_PROCESS_ID_LIST List;
                ULONG_PTR               More[255];
            } List = {};
            if (QueryInformationJobObject(Group, JobObjectBasicProcessIdList, &List, sizeof(List), nullptr))
                for (DWORD i = 0; i < List.List.NumberOfProcessIdsInList; i++)
                    Ids.push_back((DWORD)List.List.ProcessIdList[i]);
        }
        if (Ids.empty())
            Ids.push_back((DWORD)Process->processId());
        for (DWORD Id : Ids)
            if (HANDLE Handle = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, Id))
            {
                Function(Handle);
                CloseHandle(Handle);
            }
    #else
        const qint64 Id = Process->processId();
        if (Id > 0)
            ::kill(-(pid_t)Id, Pause ? SIGSTOP : SIGCONT);
    #endif
}

//---------------------------------------------------------------------------
void GUI_Worker::private_data::Group_Kill()
{
    if (!Process || Process->state() == QProcess::NotRunning || NeverStopped)
        return;
    #if defined(Q_OS_WIN)
        if (Group)
            TerminateJobObject(Group, 1);
    #else
        const qint64 Id = Process->processId();
        if (Id > 0)
        {
            ::kill(-(pid_t)Id, SIGKILL);
            ::kill(-(pid_t)Id, SIGCONT);
        }
    #endif
    Process->kill();
}

//***************************************************************************
// Window side
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Worker::GUI_Worker(QObject* Parent) :
    QObject(Parent),
    Data(new private_data)
{
}

//---------------------------------------------------------------------------
GUI_Worker::~GUI_Worker()
{
    if (Data->Process)
    {
        Data->Process->disconnect(this);
        if (Data->Process->state() != QProcess::NotRunning)
        {
            // Canceled for a clean end (e.g. the reversibility data file of the library is deleted), stopped if it takes too much time
            if (Data->IsPaused)
                Data->Group_Pause(false);
            Data->Send(QByteArray(1, (char)Message_Cancel));
            Data->Process->waitForBytesWritten(1000);
            if (!Data->Process->waitForFinished(Data->NeverStopped ? -1 : 10000))
            {
                Data->Group_Kill();
                Data->Process->waitForFinished(2000);
            }
        }
    }
    #if defined(Q_OS_WIN)
        if (Data->Group)
            CloseHandle(Data->Group);
    #endif
    delete Data;
}

//---------------------------------------------------------------------------
void GUI_Worker::Start()
{
    Data->Results = new GUI_Job(this);
    Data->Results->Arguments = Arguments;
    Data->NeverStopped = NeverStopped;
    Data->Cancel_Timer = new QTimer(this);
    Data->Cancel_Timer->setSingleShot(true);
    connect(Data->Cancel_Timer, &QTimer::timeout, this, [this]() { Data->Group_Kill(); });

    worker_process* Process = new worker_process(this);
    Data->Process = Process;
    Process->setProgram(QCoreApplication::applicationFilePath());
    Process->setArguments(QStringList(QString::fromLatin1(Option)));
    Process->setStandardErrorFile(QProcess::nullDevice()); // What the library writes is in the messages, the rest is not for the user
    connect(Process, &QProcess::readyReadStandardOutput, this, &GUI_Worker::OnReadyRead);
    connect(Process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &GUI_Worker::OnProcessFinished);
    connect(Process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError Error)
    {
        if (Error == QProcess::FailedToStart)
        {
            Data->IsStarted = false;
            Finish(QStringLiteral("Error: the process of the operation can not be started."));
        }
    });

    #if defined(Q_OS_WIN)
        // The process is in a job object before it runs, so that what it starts is in it too (paused together, ended with this program).
        // Not a process which is never stopped: if this program ends, it ends by itself when its job has ended
        if (!NeverStopped)
            Data->Group = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits = {};
        Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (Data->Group && !SetInformationJobObject(Data->Group, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits)))
        {
            CloseHandle(Data->Group);
            Data->Group = nullptr;
        }
        PROCESS_INFORMATION* Information = nullptr;
        if (Data->Group)
            Process->setCreateProcessArgumentsModifier([&Information](QProcess::CreateProcessArguments* Arguments_)
            {
                Arguments_->flags |= CREATE_SUSPENDED;
                Information = Arguments_->processInformation;
            });
        Process->start();
        Process->setCreateProcessArgumentsModifier(QProcess::CreateProcessArgumentModifier());
        if (Information && Process->state() != QProcess::NotRunning)
        {
            if (!AssignProcessToJobObject(Data->Group, Information->hProcess))
            {
                CloseHandle(Data->Group); // Refused when this program is in a job object which accepts no other one: only the process itself is paused
                Data->Group = nullptr;
            }
            ResumeThread(Information->hThread);
        }
    #else
        #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            Process->setChildProcessModifier(Worker_Child);
        #endif
        Process->start();
    #endif

    // The request waits in the buffer of the process object until the process runs
    QByteArray Content;
    {
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_Request << Arguments << Overwrite << AnalyzeOnly << Metadata << FirstLast << Rules << Edits_FileName << Edits_FileCount << (bool)Ask_InUse;
    }
    Data->Send(Content);
}

//---------------------------------------------------------------------------
void GUI_Worker::Pause()
{
    if (Data->IsFinished || Data->IsPaused || Data->IsCanceled || Data->NeverStopped)
        return;
    Data->Group_Pause(true);
    Data->IsPaused = true;
}

//---------------------------------------------------------------------------
void GUI_Worker::Resume()
{
    if (!Data->IsPaused)
        return;
    Data->Group_Pause(false);
    Data->IsPaused = false;
}

//---------------------------------------------------------------------------
bool GUI_Worker::IsPaused() const
{
    return Data->IsPaused;
}

//---------------------------------------------------------------------------
void GUI_Worker::Cancel()
{
    if (Data->IsFinished || Data->IsCanceled)
        return;
    Data->IsCanceled = true;
    Resume();
    Data->Send(QByteArray(1, (char)Message_Cancel));
    if (Data->Cancel_Timer && !Data->NeverStopped)
        Data->Cancel_Timer->start(Cancel_Timeout);
}

//---------------------------------------------------------------------------
bool GUI_Worker::IsCanceled() const
{
    return Data->IsCanceled;
}

//---------------------------------------------------------------------------
bool GUI_Worker::IsFinished() const
{
    return Data->IsFinished;
}

//---------------------------------------------------------------------------
GUI_Job::phase GUI_Worker::Phase() const
{
    return (GUI_Job::phase)Data->Phase;
}

//---------------------------------------------------------------------------
void GUI_Worker::Progress(quint64& Current, quint64& Total, QString& Text) const
{
    Current = Data->Current;
    Total = Data->Total;
    Text = Data->Text;
}

//---------------------------------------------------------------------------
QString GUI_Worker::Log_Take()
{
    QString Result;
    Result.swap(Data->Log);
    return Result;
}

//---------------------------------------------------------------------------
bool GUI_Worker::IsCheckFull() const
{
    return Data->IsCheckFull;
}

//---------------------------------------------------------------------------
quint32 GUI_Worker::Writing(QString& FileName) const
{
    FileName = Data->Writing_FileName;
    return Data->Writing;
}

//---------------------------------------------------------------------------
quint64 GUI_Worker::Messages() const
{
    return Data->Messages;
}

//---------------------------------------------------------------------------
void GUI_Worker::Stop()
{
    if (Data->IsFinished)
        return;
    Cancel();
    Data->Send(QByteArray(1, (char)Message_Stop));
}

//---------------------------------------------------------------------------
QString GUI_Worker::Stopped() const
{
    return Data->Stopped;
}

//---------------------------------------------------------------------------
void GUI_Worker::Kill()
{
    if (Data->IsFinished || !Data->Process || Data->Process->state() == QProcess::NotRunning)
        return;
    Data->IsCanceled = true;
    Data->NeverStopped = false;
    Data->Group_Kill();
}

//---------------------------------------------------------------------------
void GUI_Worker::Wait()
{
    if (!Data->Process || Data->Process->state() == QProcess::NotRunning)
        return;
    Data->Process->waitForBytesWritten(1000);
    Data->Process->waitForFinished(-1);
}

//---------------------------------------------------------------------------
GUI_Job* GUI_Worker::Results() const
{
    return Data->Results;
}

//---------------------------------------------------------------------------
void GUI_Worker::OnReadyRead()
{
    if (!Data->Process)
        return;
    Data->Buffer += Data->Process->readAllStandardOutput();

    // A question may run an event loop which calls this function again: each message is removed from the buffer before it is handled
    QPointer<GUI_Worker> Self(this);
    QByteArray Content;
    while (Self && Message_Take(Data->Buffer, Content))
    {
        QDataStream Stream(Content);
        Stream_Init(Stream);
        quint8 Kind = 0;
        Stream >> Kind;
        Data->Messages++;
        switch (Kind)
        {
            case Message_Progress:
            {
                qint32 Phase = 0;
                Stream >> Phase >> Data->Current >> Data->Total >> Data->Text >> Data->IsEncoderStarted >> Data->IsEncoded >> Data->IsCheckFull >> Data->Writing >> Data->Writing_FileName;
                Data->Phase = Phase;
                break;
            }
            case Message_Log:
            {
                QString Text;
                Stream >> Text;
                Data->Log += Text;
                break;
            }
            case Message_Question:
            {
                bool IsOverwrite = false, CanApplyToAll = false;
                QString Text, ExtraText;
                Stream >> IsOverwrite >> Text >> ExtraText >> CanApplyToAll;
                if (Ask_Later)
                {
                    // Nothing waits here: the answer is sent when it is given
                    if (Data->IsCanceled)
                        Question_Answer(false, false);
                    else
                        Ask_Later(IsOverwrite, Text, ExtraText, CanApplyToAll, [Self](bool Yes, bool ApplyToAll)
                        {
                            if (Self)
                                Self->Question_Answer(Yes, ApplyToAll);
                        });
                    break;
                }
                bool Yes = false, ApplyToAll = false;
                if (!Data->IsCanceled)
                {
                    Data->Asking++;
                    if (IsOverwrite && Ask_Overwrite)
                        Yes = Ask_Overwrite(Text, ExtraText, CanApplyToAll, ApplyToAll);
                    else if (!IsOverwrite && Ask_Question)
                        Yes = Ask_Question(Text, ExtraText);
                    if (!Self)
                        return;
                    Data->Asking--;
                }
                Question_Answer(Yes, ApplyToAll);
                if (!Data->Asking && Data->Finished_Pending)
                {
                    Data->Finished_Pending = false;
                    QMetaObject::invokeMethod(this, [this]() { Q_EMIT Finished(); }, Qt::QueuedConnection); // Not from the call which started or canceled it
                    return;
                }
                break;
            }
            case Message_Results:
            {
                QByteArray Bytes;
                Stream >> Bytes;
                Data->HasResults = Data->Results->Results_Load(Bytes);
                break;
            }
            case Message_Stopped:
            {
                QString Text;
                Stream >> Text;
                Data->Stopped += Text;
                Data->Log += Text;
                break;
            }
            case Message_InUse:
            {
                // Nothing waits here: the answer is sent when it is given
                QString FileName;
                bool ApplyToAll = false;
                Stream >> FileName >> ApplyToAll;
                if (Data->IsCanceled || !Ask_InUse)
                    InUse_Answer(GUI_Job::InUse_Abort, false);
                else
                    Ask_InUse(FileName, ApplyToAll, [Self](GUI_Job::in_use Answer, bool All)
                    {
                        if (Self)
                            Self->InUse_Answer(Answer, All);
                    });
                break;
            }
            default: ;
        }
    }
}

//---------------------------------------------------------------------------
void GUI_Worker::InUse_Answer(GUI_Job::in_use Answer, bool ApplyToAll)
{
    QByteArray Content;
    {
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_InUse_Answer << (qint32)Answer << ApplyToAll;
    }
    Data->Send(Content);
}

//---------------------------------------------------------------------------
void GUI_Worker::Question_Answer(bool Yes, bool ApplyToAll)
{
    QByteArray Content;
    {
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_Answer << Yes << ApplyToAll;
    }
    Data->Send(Content);
}

//---------------------------------------------------------------------------
void GUI_Worker::OnProcessFinished()
{
    OnReadyRead(); // What is left
    if (Data->IsFinished)
        return;
    QString Failure;
    if (Data->Process->exitStatus() != QProcess::NormalExit)
        Failure = QStringLiteral("Error: the process of the operation stopped unexpectedly.");
    else
        Failure = QStringLiteral("Error: the process of the operation ended without results (exit code %1).").arg(Data->Process->exitCode());
    Finish(Failure);
}

//---------------------------------------------------------------------------
void GUI_Worker::Finish(const QString& Failure)
{
    if (Data->IsFinished)
        return;
    Data->IsFinished = true;
    Data->IsPaused = false;
    if (Data->Cancel_Timer)
        Data->Cancel_Timer->stop();
    if (!Data->HasResults)
    {
        Data->Results->IsEncoderStarted = Data->IsEncoderStarted;
        Data->Results->IsEncoded = false; // Not known to be complete
        Data->Results->IsEditAccepted = Data->IsStarted && Arguments.contains(QStringLiteral("--edit")); // Not known: files may have been written
        Data->Results->Results_Failure(Data->IsCanceled ? QStringLiteral("Error: canceled.") : Failure, Data->IsCanceled, Data->Stopped);
    }
    if (Data->Asking)
    {
        Data->Finished_Pending = true;
        return;
    }
    QMetaObject::invokeMethod(this, [this]() { Q_EMIT Finished(); }, Qt::QueuedConnection); // Not from the call which started or canceled it
}

//***************************************************************************
// Process side
//***************************************************************************

//---------------------------------------------------------------------------
namespace
{
struct worker_state
{
    #if defined(Q_OS_WIN)
        HANDLE                  In = nullptr;
        HANDLE                  Out = nullptr;
    #else
        int                     In = -1;
        int                     Out = -1;
    #endif
    GUI_Job*                    Job = nullptr;
    QTimer*                     Timer = nullptr;
    QEventLoop*                 Asking = nullptr;       // Loop waiting for an answer
    bool                        Answer = false;
    bool                        ApplyToAll = false;
    GUI_Job::in_use_answer      InUse_Answer;           // Answer to give about a file used by another program, while the window is asked
    bool                        IsEnded = false;        // The window can not be reached anymore
    bool                        IsWriteFailed = false;  // A message could not be sent: the window is gone
    int                         Warnings_Sent = 0;      // Warnings of the job already sent with a question
    std::mutex                  Write_Mutex;            // One message at a time: the last one may be sent from another thread
    quint64                     Current_Last = 0;       // Progress when it was last known
    quint64                     Total_Last = 0;

    bool                        Read(char* Buffer, size_t Size);
    void                        Write(const QByteArray& Content);
    void                        Write_Failed();
    void                        Progress_Send();
    bool                        Ask(bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, bool* ApplyToAll_);
    void                        Handle(const QByteArray& Content);
    void                        End();
    void                        Job_Finished();
};

//---------------------------------------------------------------------------
bool worker_state::Read(char* Buffer, size_t Size)
{
    while (Size)
    {
        #if defined(Q_OS_WIN)
            DWORD Done = 0;
            if (!ReadFile(In, Buffer, (DWORD)Size, &Done, nullptr) || !Done)
                return false;
        #else
            const ssize_t Done = ::read(In, Buffer, Size);
            if (Done <= 0)
            {
                if (Done < 0 && errno == EINTR)
                    continue;
                return false;
            }
        #endif
        Buffer += Done;
        Size -= (size_t)Done;
    }
    return true;
}

//---------------------------------------------------------------------------
void worker_state::Write(const QByteArray& Content)
{
    std::lock_guard<std::mutex> Lock(Write_Mutex);
    const QByteArray Frame = Message_Frame(Content);
    const char* Buffer = Frame.constData();
    size_t Size = (size_t)Frame.size();
    while (Size)
    {
        #if defined(Q_OS_WIN)
            DWORD Done = 0;
            if (!WriteFile(Out, Buffer, (DWORD)Size, &Done, nullptr) || !Done)
            {
                Write_Failed();
                return;
            }
        #else
            const ssize_t Done = ::write(Out, Buffer, Size);
            if (Done <= 0)
            {
                if (Done < 0 && errno == EINTR)
                    continue;
                Write_Failed();
                return;
            }
        #endif
        Buffer += Done;
        Size -= (size_t)Done;
    }
}

//---------------------------------------------------------------------------
void worker_state::Write_Failed()
{
    // The window is gone: as a cancel, after the current call (the file being written is finished)
    if (IsWriteFailed)
        return;
    IsWriteFailed = true;
    QMetaObject::invokeMethod(QCoreApplication::instance(), [this]() { IsEnded = true; End(); }, Qt::QueuedConnection);
}

//---------------------------------------------------------------------------
void worker_state::Progress_Send()
{
    if (!Job)
        return;
    const QString Log = Job->Log_Take();
    if (!Log.isEmpty())
    {
        QByteArray Content;
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_Log << Log;
        Write(Content);
    }

    quint64 Current, Total;
    QString Text;
    Job->Progress(Current, Total, Text);
    if (Total)
    {
        Current_Last = Current;
        Total_Last = Total;
    }
    else if (Job->isFinished())
    {
        // The job has no more progress: as it was at its end, until the window has the results
        Current = Current_Last;
        Total = Total_Last;
    }
    bool IsEncoderStarted, IsEncoded, IsCheckFull;
    Job->Encoder_State(IsEncoderStarted, IsEncoded, IsCheckFull);
    QByteArray Content;
    QDataStream Stream(&Content, QIODevice::WriteOnly);
    Stream_Init(Stream);
    QString Writing_FileName;
    const quint32 Writing = GUI_Job::Files_Writing(Writing_FileName);
    Stream << (quint8)Message_Progress << (qint32)Job->Phase() << Current << Total << Text << IsEncoderStarted << IsEncoded << IsCheckFull << Writing << Writing_FileName;
    Write(Content);
}

//---------------------------------------------------------------------------
bool worker_state::Ask(bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, bool* ApplyToAll_)
{
    if (IsEnded || Asking || (Job && Job->IsCanceled()))
        return false;
    Progress_Send(); // The log before the question
    QByteArray Content;
    {
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_Question << IsOverwrite << Text << ExtraText << CanApplyToAll;
    }
    Write(Content);
    Answer = false;
    ApplyToAll = false;
    QEventLoop Loop;
    Asking = &Loop;
    Loop.exec();
    Asking = nullptr;
    if (ApplyToAll_)
        *ApplyToAll_ = ApplyToAll;
    return Answer;
}

//---------------------------------------------------------------------------
void worker_state::Handle(const QByteArray& Content)
{
    QDataStream Stream(Content);
    Stream_Init(Stream);
    quint8 Kind = 0;
    Stream >> Kind;
    switch (Kind)
    {
        case Message_Request:
        {
            if (Job)
                return;
            Job = new GUI_Job;
            bool HasInUse = false;
            Stream >> Job->Arguments >> Job->Overwrite >> Job->AnalyzeOnly >> Job->Metadata >> Job->FirstLast >> Job->Rules >> Job->Edits_FileName >> Job->Edits_FileCount >> HasInUse;
            Job->Ask_Overwrite = [this](const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll_) { return Ask(true, FileName, ExtraText, CanApplyToAll, &ApplyToAll_); };
            Job->Ask_Question = [this](const QString& Text)
            {
                // The question may be about warnings the job just wrote: they come with it
                QStringList Warnings;
                for (int Pos = Warnings_Sent; Pos < Job->Messages_Warning.size(); Pos++)
                    Warnings += Job->Messages_Warning.at(Pos);
                Warnings_Sent = (int)Job->Messages_Warning.size();
                return Ask(false, Text, Warnings.join(QLatin1Char('\n')), false, nullptr);
            };
            if (HasInUse)
                Job->Ask_InUse = [this](const QString& FileName, bool ApplyToAll_, const GUI_Job::in_use_answer& Answer_)
                {
                    // The job waits for the answer in its thread, not here
                    if (IsEnded || InUse_Answer || Job->IsCanceled())
                    {
                        Answer_(GUI_Job::InUse_Abort, false);
                        return;
                    }
                    Progress_Send(); // The log before the question
                    InUse_Answer = Answer_;
                    QByteArray Question;
                    {
                        QDataStream Out_(&Question, QIODevice::WriteOnly);
                        Stream_Init(Out_);
                        Out_ << (quint8)Message_InUse << FileName << ApplyToAll_;
                    }
                    Write(Question);
                };
            QObject::connect(Job, &QThread::finished, QCoreApplication::instance(), [this]() { Job_Finished(); });
            Timer = new QTimer;
            QObject::connect(Timer, &QTimer::timeout, QCoreApplication::instance(), [this]() { Progress_Send(); });
            Timer->start(Progress_Period);
            if (!Job->Start())
                Job_Finished(); // It never runs, its results are the ones of a failure
            break;
        }
        case Message_Answer:
            Stream >> Answer >> ApplyToAll;
            if (Asking)
                Asking->quit();
            break;
        case Message_InUse_Answer:
        {
            qint32 Value = GUI_Job::InUse_Abort;
            bool All = false;
            Stream >> Value >> All;
            const GUI_Job::in_use_answer Function = InUse_Answer;
            InUse_Answer = nullptr;
            if (Function)
                Function((GUI_Job::in_use)Value, All);
            break;
        }
        case Message_Cancel:
            End();
            break;
        case Message_Stop:
            End();
            GUI_Job::Files_Writing_Stop([this](const QString& Text)
            {
                // From the thread which ends the process
                QByteArray Content;
                {
                    QDataStream Stream(&Content, QIODevice::WriteOnly);
                    Stream_Init(Stream);
                    Stream << (quint8)Message_Stopped << Text;
                }
                Write(Content);
            }); // Now if no file is being written
            break;
        default: ;
    }
}

//---------------------------------------------------------------------------
void worker_state::End()
{
    // Canceled, or the window can not be reached anymore: the job ends as soon as possible, a question is answered no
    if (Asking)
    {
        Answer = false;
        Asking->quit();
    }
    InUse_Answer = nullptr; // The job has its answer by its cancellation
    if (Job)
        Job->Cancel();
    else
        QCoreApplication::exit(1);
}

//---------------------------------------------------------------------------
void worker_state::Job_Finished()
{
    if (!Job)
        return;
    Job->wait();
    if (Timer)
        Timer->stop();
    Progress_Send(); // Log and progress at the end
    QByteArray Content;
    {
        QDataStream Stream(&Content, QIODevice::WriteOnly);
        Stream_Init(Stream);
        Stream << (quint8)Message_Results << Job->Results_Save();
    }
    Write(Content);
    QCoreApplication::exit(0);
}
} // namespace

//---------------------------------------------------------------------------
int GUI_Worker::Main()
{
    // External programs stay in the group of this process, which the window pauses
    GUI_Job::Programs_SameGroup();

    // End of the session of the user: the system ends this process after the one of the window, which waits for a file being written as long as it can
    #if defined(Q_OS_WIN)
        SetProcessShutdownParameters(0x100, 0);
    #endif

    // Messages on the standard streams as they were given, what else writes to the standard output goes to the standard error
    static worker_state State;
    #if defined(Q_OS_WIN)
        State.In = GetStdHandle(STD_INPUT_HANDLE);
        if (!DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_OUTPUT_HANDLE), GetCurrentProcess(), &State.Out, 0, FALSE, DUPLICATE_SAME_ACCESS)) // The C runtime closes the original one below
            State.Out = GetStdHandle(STD_OUTPUT_HANDLE);
        SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
        if (_fileno(stdout) >= 0 && _fileno(stderr) >= 0)
            _dup2(_fileno(stderr), _fileno(stdout));
    #else
        State.In = 0;
        State.Out = dup(1);
        dup2(2, 1);

        // A write to the window which is gone fails instead of ending the process (SIGPIPE), the file being written is finished
        // SIGTERM, SIGHUP (e.g. end of the session): as a cancel from the window, the file being written is finished; the handler only wakes a thread up
        static int Signal_Pipe[2] = { -1, -1 };
        if (!pipe(Signal_Pipe))
        {
            struct sigaction Action = {};
            Action.sa_handler = [](int Signal)
            {
                const char Byte = 0;
                if (Signal != SIGPIPE && write(Signal_Pipe[1], &Byte, 1) < 0)
                    return;
            };
            Action.sa_flags = SA_RESTART;
            sigemptyset(&Action.sa_mask);
            for (const auto Signal : { SIGPIPE, SIGTERM, SIGHUP })
            {
                struct sigaction Previous = {};
                if (!sigaction(Signal, nullptr, &Previous) && Previous.sa_handler != SIG_IGN) // Kept ignored, e.g. with nohup
                    sigaction(Signal, &Action, nullptr);
            }
            std::thread([]()
            {
                for (;;)
                {
                    char Byte;
                    const ssize_t Done = ::read(Signal_Pipe[0], &Byte, 1);
                    if (Done < 0 && errno == EINTR)
                        continue;
                    if (Done <= 0)
                        return;
                    QMetaObject::invokeMethod(QCoreApplication::instance(), []() { State.End(); }, Qt::QueuedConnection);
                }
            }).detach();
        }
    #endif

    // Messages of the window, read in a thread of their own, handled in the main thread
    std::thread Reader([]()
    {
        for (;;)
        {
            char Size_Bytes[4];
            QByteArray Content;
            bool IsOk = State.Read(Size_Bytes, 4);
            if (IsOk)
            {
                Content.resize((int)qFromBigEndian<quint32>(Size_Bytes));
                IsOk = State.Read(Content.data(), (size_t)Content.size());
            }
            if (!IsOk)
            {
                QMetaObject::invokeMethod(QCoreApplication::instance(), []() { State.IsEnded = true; State.End(); }, Qt::QueuedConnection);
                return;
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [Content]() { State.Handle(Content); }, Qt::QueuedConnection);
        }
    });
    Reader.detach(); // Blocked in a read until the end of the process

    return QCoreApplication::exec();
}
