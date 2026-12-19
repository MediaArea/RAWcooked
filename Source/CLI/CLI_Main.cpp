/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <iostream>
#include <mutex>
#include <string>
#include "Lib/Core/Core.h"
#include "Lib/Core/Embarc_Cli.h"
#include "Lib/Utils/FileIO/FileIO.h"
#if defined(_WIN32) || defined(_WINDOWS)
    #define WIN32_LEAN_AND_MEAN
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <csignal>
    #include <unistd.h>
#endif
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
core Core;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Ctrl+C: clean stop (intermediate files deleted) if the processing handles it, else (or if pressed again) default handling (termination)
// POSIX: same for SIGTERM and SIGHUP (e.g. end of the session, terminal closed)
// The termination waits for the end of the write of a file by an edit (rewrite, or fields changed in place), if one is in progress (the file is not left half written), except if Ctrl+C is pressed once more
// What must be known about the files written meanwhile (e.g. a file which is not restored) is shown before this termination
static const char Stop_Message[] = "\nStopping, press Ctrl+C again for terminating now.\n";
static const char Stop_Wait_Message[] = "\nA file is being written again, terminating when it is done; press Ctrl+C again for terminating now (the file would be damaged; if it is rewritten, its previous content is in the .rawcooked.orig file next to it).\n";
#if defined(_WIN32) || defined(_WINDOWS)
static BOOL WINAPI Stop_Handler(DWORD Type)
{
    DWORD Written;
    const auto IsCtrl = Type == CTRL_C_EVENT || Type == CTRL_BREAK_EVENT;
    if (IsCtrl && Core.Global.Stop_IsHandled && !Core.Global.Stop_Requested.exchange(true))
    {
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), Stop_Message, sizeof(Stop_Message) - 1, &Written, nullptr);
        return TRUE;
    }

    // Termination
    if (IsCtrl)
    {
        // By Stop_Terminate() at the end of the write if one is in progress, now if Ctrl+C is pressed once more; no wait here, the next Ctrl+C would not be seen (the handlers are called one at a time)
        static atomic<bool> IsWaiting{ false };
        if (IsWaiting.exchange(true) || !File_Critical_Stop())
            return FALSE;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), Stop_Wait_Message, sizeof(Stop_Wait_Message) - 1, &Written, nullptr);
        return TRUE;
    }
    while (File_Critical_Stop()) // The console is closed, etc.: as long as the system lets it
        Sleep(20);
    return FALSE;
}
static void Stop_Terminate()
{
    DWORD Written;
    const auto Messages = File_Critical_Messages();
    if (!Messages.empty())
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), Messages.c_str(), (DWORD)Messages.size(), &Written, nullptr);
    ExitProcess(STATUS_CONTROL_C_EXIT);
}
#else
static volatile sig_atomic_t Stop_Signal = SIGINT; // The last one, for the termination
extern "C" void Stop_Handler(int Signal)
{
    Stop_Signal = Signal;
    if (Core.Global.Stop_IsHandled && !Core.Global.Stop_Requested.exchange(true))
    {
        if (write(STDERR_FILENO, Stop_Message, sizeof(Stop_Message) - 1) < 0)
            return;
        return;
    }

    // Termination, by Stop_Terminate() at the end of the write if one is in progress
    static volatile sig_atomic_t IsWaiting = 0;
    if (!IsWaiting && File_Critical_Stop())
    {
        IsWaiting = 1;
        if (write(STDERR_FILENO, Stop_Wait_Message, sizeof(Stop_Wait_Message) - 1) < 0)
            return;
        return;
    }
    signal(Signal, SIG_DFL);
    raise(Signal);
}
static void Stop_Terminate()
{
    const auto Messages = File_Critical_Messages();
    if (!Messages.empty() && write(STDERR_FILENO, Messages.c_str(), Messages.size()) < 0)
    {
    }
    signal(Stop_Signal, SIG_DFL);
    raise(Stop_Signal);
}
#endif

//---------------------------------------------------------------------------
// The questions are asked from several threads, all of them read the standard input: one question at a time, with its answers
static mutex Questions_Mutex;

//---------------------------------------------------------------------------
// Ask user about overwriting files
user_mode Ask_Callback(user_mode* Mode, const string& FileName, const string& ExtraText, bool Always, atomic<bool>* ProgressIndicator_IsPaused, condition_variable* ProgressIndicator_IsEnd)
{
    lock_guard<mutex> Lock(Questions_Mutex);
    if (Mode && *Mode != Ask)
        return *Mode; // Answered meanwhile for all the files

    string Result;
    if (ProgressIndicator_IsPaused)
        *ProgressIndicator_IsPaused = true;
    if (ProgressIndicator_IsEnd)
        ProgressIndicator_IsEnd->notify_one();
    cerr << "                                                            \r"; // Clean up output
    cerr << "File '" << FileName << "' already exists" << ExtraText << ". Overwrite? [y/N] ";
    getline(cin, Result);
    if (ProgressIndicator_IsPaused)
        *ProgressIndicator_IsPaused = false;
    if (ProgressIndicator_IsEnd)
        ProgressIndicator_IsEnd->notify_one();
    cerr << "                                                            \r"; // Clean up output
    user_mode NewMode = (!Result.empty() && (Result[0] == 'Y' || Result[0] == 'y')) ? AlwaysYes : AlwaysNo;

    if (Mode && Always)
    {
        cerr << "Use this choice for all other files? [y/N] ";
        getline(cin, Result);
        if (!Result.empty() && (Result[0] == 'Y' || Result[0] == 'y'))
            * Mode = NewMode;
    }

    cerr << endl;
    return NewMode;
}

//---------------------------------------------------------------------------
// Ask user a question with a yes or no answer
bool Question_Callback(const string& Question)
{
    lock_guard<mutex> Lock(Questions_Mutex);
    cerr << Question << " [y/N] ";
    string Result;
    getline(cin, Result);
    return !Result.empty() && (Result[0] == 'Y' || Result[0] == 'y');
}

//---------------------------------------------------------------------------
// Ask user what to do with a file to edit which is used by another program
// No answer or another text: asked again, the 16th one in a row aborts (the input may be endless, e.g. the answers to other questions); end of the input: abort
inuse_answer InUse_Callback(const string& FileName, bool* All)
{
    lock_guard<mutex> Lock(Questions_Mutex);
    static const auto Unknown_Max = 16;
    auto Answer = inuse_answer::Abort;
    string Result;
    for (auto Unknown = 0;;)
    {
        cerr << "File '" << FileName << "' is used by another program. Retry, ignore or abort? [r/i/a] ";
        if (!getline(cin, Result))
            break;
        const auto First = Result.empty() ? '\0' : Result[0];
        if (First == 'R' || First == 'r')
            Answer = inuse_answer::Retry;
        else if (First == 'I' || First == 'i')
            Answer = inuse_answer::Ignore;
        else if (First != 'A' && First != 'a')
        {
            if (++Unknown < Unknown_Max)
                continue;
            cerr << "No answer among r, i and a after " << Unknown_Max << " questions, aborting.\n";
        }
        break;
    }
    if (All)
    {
        *All = false;
        if (Answer != inuse_answer::Abort)
        {
            cerr << "Use this choice for all other files? [y/N] ";
            getline(cin, Result);
            *All = !Result.empty() && (Result[0] == 'Y' || Result[0] == 'y');
        }
    }
    return Answer;
}

//---------------------------------------------------------------------------
// Ask user if a file half written by an interrupted edit must be restored from its backup
// No answer or another text: asked again, the 16th one in a row is no (as for a file in use); end of the input: no
bool Restore_Callback(const string& FileName, const string& Backup)
{
    lock_guard<mutex> Lock(Questions_Mutex);
    static const auto Unknown_Max = 16;
    string Result;
    for (auto Unknown = 0;;)
    {
        cerr << "File '" << FileName << "' is half written, its rewrite in place by an edit was interrupted. Restore it from its backup '" << Backup << "'? [y/n] ";
        if (!getline(cin, Result))
        {
            cerr << '\n';
            return false;
        }
        const auto First = Result.empty() ? '\0' : Result[0];
        if (First == 'Y' || First == 'y')
            return true;
        if (First == 'N' || First == 'n')
            return false;
        if (++Unknown >= Unknown_Max)
        {
            cerr << "No answer among y and n after " << Unknown_Max << " questions, the file is not restored.\n";
            return false;
        }
    }
}

//---------------------------------------------------------------------------
int main(int argc, const char* argv[])
{
    // Also for the options of embARC (termination only)
    File_Critical_AtEnd = Stop_Terminate;
    #if defined(_WIN32) || defined(_WINDOWS)
        SetConsoleCtrlHandler(Stop_Handler, TRUE);
    #else
        struct sigaction Action = {};
        Action.sa_handler = Stop_Handler;
        Action.sa_flags = SA_RESTART; // Reads and writes are not interrupted
        sigemptyset(&Action.sa_mask);
        for (const auto Signal : { SIGINT, SIGTERM, SIGHUP })
            sigaddset(&Action.sa_mask, Signal); // One handler at a time
        for (const auto Signal : { SIGINT, SIGTERM, SIGHUP })
        {
            struct sigaction Previous = {};
            if (!sigaction(Signal, nullptr, &Previous) && Previous.sa_handler != SIG_IGN) // Kept ignored, e.g. with nohup
                sigaction(Signal, &Action, nullptr);
        }
    #endif

    #ifdef EMBARC
        if (Embarc_Cli_IsCommandLine(argc, argv))
            return Embarc_Cli_Main(argc, argv);
    #endif

    Core.Global.Ask_Callback = Ask_Callback;
    Core.Global.Question_Callback = Question_Callback;
    Core.Global.InUse_Callback = InUse_Callback;
    Core.Global.Restore_Callback = Restore_Callback;
    return Core.Run(argv, argc);
}
