/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_SystemH
#define GUI_SystemH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QCoreApplication>
#include <QString>
class QWidget;
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_System: what depends on the system around the window
//***************************************************************************

class GUI_System
{
    Q_DECLARE_TR_FUNCTIONS(GUI_System)

public:
    // Progress shown by the system for the program: button of the task bar (Windows), icon of the Dock (macOS), nothing elsewhere
    enum progress
    {
        Progress_None,
        Progress_Normal,
        Progress_Paused,
        Progress_Error,     // It goes on, something failed
    };
    static void                 Progress_Set(QWidget* Window, progress State, int Percent = 0);

    // Notification of the system, nothing if the program is the active one: the user sees it. A click on it shows the window
    static void                 Notify(QWidget* Window, const QString& Title, const QString& Text, bool IsProblem);

    // The computer does not go to sleep by itself while this is on (the screen may be turned off); the user can still ask for it. Nothing is said if the system can not do it
    static void                 Awake_Set(bool IsAwake);

    // False if the system refuses, Error then says why
    static bool                 Sleep(QString& Error);
    static bool                 ShutDown(QString& Error);   // The system then closes the programs, this one included
    static void                 ShutDown_Prepare();         // The system may need the consent of the user (macOS): asked while the user is there
};

#endif
