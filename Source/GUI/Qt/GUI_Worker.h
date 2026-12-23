/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_WorkerH
#define GUI_WorkerH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Job.h"
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Worker: a job in a process of its own, so that several jobs run at the
// same time (the library has process-wide state) while the window is used.
// The process is this program started with Option: it runs a GUI_Job with
// what it gets on its standard input, and writes the progress, the log, the
// questions and the results on its standard output.
// The process and the programs it starts can be paused as a whole.
//***************************************************************************

class GUI_Worker : public QObject
{
    Q_OBJECT

public:
    explicit GUI_Worker(QObject* Parent = nullptr);
    ~GUI_Worker();                                      // A process still running is canceled, then stopped if it does not end

    //-----------------------------------------------------------------------
    // Configuration, before Start(): as GUI_Job
    QStringList                 Arguments;
    bool                        AnalyzeOnly = false;
    bool                        Metadata = false;
    bool                        FirstLast = false;
    bool                        Rules = false;
    QString                     Edits_FileName;
    quint64                     Edits_FileCount = 0;
    bool                        Overwrite = false;
    bool                        NeverStopped = false;   // The process is not stopped by force by a cancellation, it ends when the job has ended (edit: a file being written is finished); it is not paused
    std::function<bool(const QString& FileName, const QString& ExtraText, bool CanApplyToAll, bool& ApplyToAll)> Ask_Overwrite;
    std::function<bool(const QString& Question, const QString& Warnings)> Ask_Question; // Warnings: the ones written since the previous question (lines)
    std::function<void(const QString& FileName, bool ApplyToAll, const GUI_Job::in_use_answer& Answer)> Ask_InUse; // Answer is called later, or never if the process ends meanwhile
    // If set, called in place of Ask_Overwrite (Text: FileName) and of Ask_Question (Text: Question, ExtraText: Warnings): it returns at once (e.g. it shows a question which is not modal),
    // Answer is called later, once, with the choice of the user; the answer is not needed after Cancel() or the end of the process
    typedef std::function<void(bool Yes, bool ApplyToAll)> answer;
    std::function<void(bool IsOverwrite, const QString& Text, const QString& ExtraText, bool CanApplyToAll, const answer& Answer)> Ask_Later;

    //-----------------------------------------------------------------------
    // Run
    void                        Start();                // Finished() is emitted at the end, also when the process can not be started
    void                        Pause();
    void                        Resume();
    bool                        IsPaused() const;
    void                        Cancel();               // A paused process is resumed for its end
    bool                        IsCanceled() const;
    bool                        IsFinished() const;

    // While running, as GUI_Job (known at the period of the messages of the process)
    GUI_Job::phase              Phase() const;
    void                        Progress(quint64& Current, quint64& Total, QString& Text) const;
    QString                     Log_Take();
    bool                        IsCheckFull() const;    // The full check follows the encoder
    quint32                     Writing(QString& FileName) const; // Files whose write is never cut (edit): count of the writes in progress, and the file of one of them
    quint64                     Messages() const;       // Count of the messages of the process: it does not answer if the count does not change

    // A canceled process which does not end
    void                        Stop();                 // The process ends without waiting for the job, but after the writes which are never cut
    QString                     Stopped() const;        // After Stop(), when finished: what the process said at its end about the files written by the job (e.g. a file which is not restored), empty if nothing
    void                        Kill();                 // The process is stopped, whatever it does and also if it is never stopped else
    void                        Wait();                 // Until the process has ended; nothing else is done meanwhile

    // Results, when finished: a job which was not run, with the results of the one of the process
    GUI_Job*                    Results() const;

    //-----------------------------------------------------------------------
    // In the process of the worker
    static const char           Option[];               // Argument of the program for running as a worker
    static int                  Main();                 // Instead of the window, after the creation of the application

Q_SIGNALS:
    void                        Finished();

private:
    struct private_data;
    private_data*               Data;
    void                        OnReadyRead();
    void                        OnProcessFinished();
    void                        Finish(const QString& Failure); // Failure: message if the process gave no results
    void                        InUse_Answer(GUI_Job::in_use Answer, bool ApplyToAll);
    void                        Question_Answer(bool Yes, bool ApplyToAll);
};

#endif
