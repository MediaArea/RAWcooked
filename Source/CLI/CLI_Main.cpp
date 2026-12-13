/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <iostream>
#include <string>
#include "Lib/Core/Core.h"
#include "Lib/Core/Embarc_Cli.h"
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
static const char Stop_Message[] = "\nStopping, press Ctrl+C again for terminating now.\n";
#if defined(_WIN32) || defined(_WINDOWS)
static BOOL WINAPI Stop_Handler(DWORD Type)
{
    if ((Type != CTRL_C_EVENT && Type != CTRL_BREAK_EVENT) || !Core.Global.Stop_IsHandled || Core.Global.Stop_Requested.exchange(true))
        return FALSE;
    DWORD Written;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), Stop_Message, sizeof(Stop_Message) - 1, &Written, nullptr);
    return TRUE;
}
#else
extern "C" void Stop_Handler(int Signal)
{
    if (!Core.Global.Stop_IsHandled || Core.Global.Stop_Requested.exchange(true))
    {
        signal(Signal, SIG_DFL);
        raise(Signal);
        return;
    }
    if (write(STDERR_FILENO, Stop_Message, sizeof(Stop_Message) - 1) < 0)
        return;
}
#endif

//---------------------------------------------------------------------------
// Ask user about overwriting files
user_mode Ask_Callback(user_mode* Mode, const string& FileName, const string& ExtraText, bool Always, bool* ProgressIndicator_IsPaused, condition_variable* ProgressIndicator_IsEnd)
{
    if (Mode && *Mode != Ask)
        return *Mode;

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
    cerr << Question << " [y/N] ";
    string Result;
    getline(cin, Result);
    return !Result.empty() && (Result[0] == 'Y' || Result[0] == 'y');
}

//---------------------------------------------------------------------------
// Ask user what to do with a file to edit which is used by another program
// No answer (also the end of the input) or another text: abort, as no for the other questions
inuse_answer InUse_Callback(const string& FileName, bool* All)
{
    cerr << "File '" << FileName << "' is used by another program. Retry, ignore or abort? [r/i/A] ";
    string Result;
    getline(cin, Result);
    const auto Answer = Result.empty() ? inuse_answer::Abort : (Result[0] == 'R' || Result[0] == 'r') ? inuse_answer::Retry : (Result[0] == 'I' || Result[0] == 'i') ? inuse_answer::Ignore : inuse_answer::Abort;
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
int main(int argc, const char* argv[])
{
    #ifdef EMBARC
        if (Embarc_Cli_IsCommandLine(argc, argv))
            return Embarc_Cli_Main(argc, argv);
    #endif

    Core.Global.Ask_Callback = Ask_Callback;
    Core.Global.Question_Callback = Question_Callback;
    Core.Global.InUse_Callback = InUse_Callback;
    #if defined(_WIN32) || defined(_WINDOWS)
        SetConsoleCtrlHandler(Stop_Handler, TRUE);
    #else
        struct sigaction Action = {};
        Action.sa_handler = Stop_Handler;
        Action.sa_flags = SA_RESTART; // Reads and writes are not interrupted
        sigemptyset(&Action.sa_mask);
        sigaction(SIGINT, &Action, nullptr);
    #endif
    return Core.Run(argv, argc);
}
