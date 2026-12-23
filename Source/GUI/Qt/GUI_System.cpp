/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_System.h"
#include <QApplication>
#include <QIcon>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QWidget>
#if defined(Q_OS_WIN)
    #include <qt_windows.h>
    #include <shobjidl.h>
    #include <powrprof.h>
#endif
//---------------------------------------------------------------------------

//***************************************************************************
// Progress
//***************************************************************************

//---------------------------------------------------------------------------
#if defined(Q_OS_MACOS)
    void GUI_System_Mac_Badge(const QString& Text); // GUI_System_Mac.mm
#endif

//---------------------------------------------------------------------------
void GUI_System::Progress_Set(QWidget* Window, progress State, int Percent)
{
    #if defined(Q_OS_WIN)
        // Created once, kept until the end of the program
        static ITaskbarList3* List = nullptr;
        static bool IsTried = false;
        if (!IsTried)
        {
            IsTried = true;
            if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&List))))
                List = nullptr;
            else if (FAILED(List->HrInit()))
            {
                List->Release();
                List = nullptr;
            }
        }
        if (!List)
            return;
        const HWND Handle = (HWND)Window->winId();
        TBPFLAG Flag = TBPF_NOPROGRESS;
        switch (State)
        {
            case Progress_Normal    : Flag = TBPF_NORMAL; break;
            case Progress_Paused    : Flag = TBPF_PAUSED; break;
            case Progress_Error     : Flag = TBPF_ERROR; break;
            default                 : ;
        }
        List->SetProgressState(Handle, Flag);
        if (State != Progress_None)
            List->SetProgressValue(Handle, (ULONGLONG)qBound(1, Percent, 100), 100); // Not 0: the state would not be visible
    #elif defined(Q_OS_MACOS)
        Q_UNUSED(Window);
        static QString Shown;
        const QString Text = State == Progress_None ? QString() : QString::number(Percent) + QLatin1Char('%');
        if (Text == Shown)
            return;
        Shown = Text;
        GUI_System_Mac_Badge(Text);
    #else
        Q_UNUSED(Window);
        Q_UNUSED(State);
        Q_UNUSED(Percent);
    #endif
}

//***************************************************************************
// Notifications
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_System::Notify(QWidget* Window, const QString& Title, const QString& Text, bool IsProblem)
{
    if (QGuiApplication::applicationState() == Qt::ApplicationActive)
        return;

    // Linux: the tool of the desktop, not all the desktops have a tray
    #if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
        const QString Program = QStandardPaths::findExecutable(QStringLiteral("notify-send"));
        if (!Program.isEmpty())
        {
            QString Body = Text; // It may have markup
            Body.replace(QLatin1Char('&'), QLatin1String("&amp;")).replace(QLatin1Char('<'), QLatin1String("&lt;")).replace(QLatin1Char('>'), QLatin1String("&gt;"));
            const QString Icon = IsProblem ? QStringLiteral("dialog-warning") : QStringLiteral("dialog-information");
            if (QProcess::startDetached(Program, { QStringLiteral("--app-name=RAWcooked"), QStringLiteral("--icon=") + Icon, QStringLiteral("--"), Title, Body }))
                return;
        }
    #endif

    // The system needs an icon next to the notification, it is there only until the user comes back
    if (!QSystemTrayIcon::isSystemTrayAvailable() || !QSystemTrayIcon::supportsMessages())
        return;
    static QPointer<QSystemTrayIcon> Icon;
    if (!Icon)
    {
        QIcon Image = Window->windowIcon();
        if (Image.isNull()) // E.g. macOS, where it comes from the bundle
            Image = QIcon(QStringLiteral(":/Image/hicolor/32x32/apps/rawcooked.png"));
        Icon = new QSystemTrayIcon(Image, Window);
        const auto Show = [Window]()
        {
            Window->setWindowState((Window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
            Window->raise();
            Window->activateWindow();
        };
        QObject::connect(Icon.data(), &QSystemTrayIcon::messageClicked, Window, Show);
        QObject::connect(Icon.data(), &QSystemTrayIcon::activated, Window, Show);
        QObject::connect(qApp, &QGuiApplication::applicationStateChanged, Icon.data(), [](Qt::ApplicationState State)
        {
            if (State == Qt::ApplicationActive)
                Icon->hide();
        });
    }
    Icon->setToolTip(Title);
    Icon->show();
    Icon->showMessage(Title, Text, IsProblem ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
}

//***************************************************************************
// Power
//***************************************************************************

#if defined(Q_OS_WIN)

//---------------------------------------------------------------------------
static QString Error_Text(DWORD Code)
{
    return qt_error_string((int)Code).trimmed();
}

//---------------------------------------------------------------------------
// The users have the right to stop the computer but it is not active by default
static bool Privilege_Enable(QString& Error)
{
    HANDLE Token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &Token))
    {
        Error = Error_Text(GetLastError());
        return false;
    }
    TOKEN_PRIVILEGES Privileges = {};
    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    DWORD Code = ERROR_SUCCESS;
    if (!LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &Privileges.Privileges[0].Luid))
        Code = GetLastError();
    else
    {
        AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, nullptr, nullptr);
        Code = GetLastError(); // Also set when the function succeeds without giving the right
    }
    CloseHandle(Token);
    if (Code == ERROR_SUCCESS)
        return true;
    Error = Error_Text(Code);
    return false;
}

#else

//---------------------------------------------------------------------------
static bool Program_Run(const QString& Program, const QStringList& Arguments, QString& Error)
{
    QProcess Process;
    Process.setProcessChannelMode(QProcess::MergedChannels);
    Process.start(Program, Arguments);
    if (!Process.waitForStarted())
    {
        Error = QStringLiteral("%1: %2").arg(Program, Process.errorString());
        return false;
    }
    Process.waitForFinished(60000); // The system may ask the user
    if (Process.state() == QProcess::NotRunning && Process.exitStatus() == QProcess::NormalExit && !Process.exitCode())
        return true;
    Error = QString::fromLocal8Bit(Process.readAll()).trimmed();
    if (Error.isEmpty())
        Error = GUI_System::tr("%1 failed").arg(Program);
    return false;
}

#endif

//---------------------------------------------------------------------------
void GUI_System::Awake_Set(bool IsAwake)
{
    static bool IsSet = false;
    if (IsAwake == IsSet)
        return;
    IsSet = IsAwake;
    #if defined(Q_OS_WIN)
        SetThreadExecutionState(IsAwake ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
    #else
        // The tool of the system does it as long as its command runs: this command ends with its input, also if this program is stopped
        static QPointer<QProcess> Process;
        if (Process)
        {
            Process->closeWriteChannel();
            Process = nullptr;
        }
        if (!IsAwake)
            return;
        #if defined(Q_OS_MACOS)
            const QString Program = QStringLiteral("caffeinate");
            const QStringList Arguments = QStringList() << QStringLiteral("-i") << QStringLiteral("cat");
        #else
            const QString Program = QStringLiteral("systemd-inhibit");
            const QStringList Arguments = QStringList() << QStringLiteral("--what=idle") << QStringLiteral("--who=RAWcooked") << QStringLiteral("--why=") + tr("The queue is running") << QStringLiteral("--mode=block") << QStringLiteral("cat");
        #endif
        QProcess* const New = new QProcess(qApp);
        Process = New;
        New->setStandardOutputFile(QProcess::nullDevice());
        New->setStandardErrorFile(QProcess::nullDevice());
        QObject::connect(New, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), New, &QObject::deleteLater);
        QObject::connect(New, &QProcess::errorOccurred, New, [New](QProcess::ProcessError Error)
        {
            if (Error == QProcess::FailedToStart)
                New->deleteLater();
        });
        New->start(Program, Arguments);
    #endif
}

//---------------------------------------------------------------------------
bool GUI_System::Sleep(QString& Error)
{
    #if defined(Q_OS_WIN)
        if (!Privilege_Enable(Error))
            return false;
        if (SetSuspendState(FALSE, FALSE, FALSE))
            return true;
        Error = Error_Text(GetLastError());
        return false;
    #elif defined(Q_OS_MACOS)
        return Program_Run(QStringLiteral("pmset"), QStringList() << QStringLiteral("sleepnow"), Error);
    #else
        return Program_Run(QStringLiteral("systemctl"), QStringList() << QStringLiteral("suspend"), Error);
    #endif
}

//---------------------------------------------------------------------------
void GUI_System::ShutDown_Prepare()
{
    #if defined(Q_OS_MACOS)
        QProcess::startDetached(QStringLiteral("osascript"), QStringList() << QStringLiteral("-e") << QStringLiteral("tell application \"System Events\" to get name")); // Nothing is changed
    #endif
}

//---------------------------------------------------------------------------
bool GUI_System::ShutDown(QString& Error)
{
    #if defined(Q_OS_WIN)
        // Not forced: another program can refuse it (e.g. a document which is not saved)
        if (!Privilege_Enable(Error))
            return false;
        if (ExitWindowsEx(EWX_POWEROFF, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED))
            return true;
        Error = Error_Text(GetLastError());
        return false;
    #elif defined(Q_OS_MACOS)
        return Program_Run(QStringLiteral("osascript"), QStringList() << QStringLiteral("-e") << QStringLiteral("tell application \"System Events\" to shut down"), Error);
    #else
        return Program_Run(QStringLiteral("systemctl"), QStringList() << QStringLiteral("poweroff"), Error);
    #endif
}
