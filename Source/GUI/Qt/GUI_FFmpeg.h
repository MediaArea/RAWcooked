/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_FFmpegH
#define GUI_FFmpegH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QDialog>
#include <QProcess>
#include <QString>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
class QCheckBox;
class QLabel;
class QCloseEvent;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class QTemporaryDir;
class QFile;
#if defined(Q_OS_WIN)
class QWinEventNotifier;
#endif
//---------------------------------------------------------------------------

//***************************************************************************
// FFmpeg installation at startup
//***************************************************************************

class GUI_FFmpeg_Install : public QDialog
{
    Q_OBJECT

public:
    static void                 Check(QWidget* Parent, const QString& ConfiguredBinary = QString()); // Shows the dialog only if FFmpeg is missing or needs an update

protected:
    void                        closeEvent(QCloseEvent* Event) override;
    void                        reject() override;

private:
    enum phase
    {
        Phase_Prompt,
        Phase_Downloading,
        Phase_Installing,
        Phase_Installed,
    };

    GUI_FFmpeg_Install(QWidget* Parent, bool IsUpdate, const QString& InstalledVersion, const QString& RequiredVersion);

    static QString              Binary_Path(const QString& ConfiguredBinary = QString());
    static QString              Installed_Version(const QString& Binary);
    static bool                 Version_Is_Older(const QString& Installed, const QString& Required);
    static bool                 Prompt_Is_Suppressed(const QString& RequiredVersion);
    static void                 Suppress_Prompt(const QString& RequiredVersion);

    void                        Start_Installation();
    void                        Start_Download();
    void                        Download_Finished();
    void                        Start_Platform_Installer();
    void                        Verify_Installation();
    void                        Installation_Failed(const QString& Error);
    void                        Set_Status(const QString& Text);
    void                        Set_Installing();
    void                        Show_Manual_Installation();
    void                        Cleanup_Process();
    void                        Cleanup_Installation_Files();

#if defined(Q_OS_MACOS)
    enum mac_stage
    {
        Mac_Attach,
        Mac_Install,
        Mac_Detach,
    };

    void                        Start_Mac_Attach();
    void                        Mac_Process_Finished(int ExitCode, QProcess::ExitStatus ExitStatus);
    void                        Start_Mac_Install();
    void                        Start_Mac_Detach();
    QString                     Mac_Error(const QByteArray& StandardError) const;
    QString                     Mac_MountDirectory;
    QString                     Mac_Package;
    mac_stage                   Mac_Stage = Mac_Attach;
    bool                        Mac_Install_Succeeded = false;
    QString                     Mac_Install_Error;
#elif defined(Q_OS_WIN)
    void                        Windows_Installer_Finished();
    QWinEventNotifier*          Windows_Notifier = nullptr;
    void*                       Windows_Process = nullptr;
#endif

    bool                        IsUpdate;
    QString                     InstalledVersion;
    QString                     RequiredVersion;
    phase                       Phase = Phase_Prompt;
    QLabel*                     Status;
    QLabel*                     Informative;
    QCheckBox*                  DoNotAsk;
    QProgressBar*               Progress;
    QPushButton*                Install;
    QPushButton*                NotNow;

    QTemporaryDir*              TempDirectory = nullptr;
    QString                     Installer_Path;
    QNetworkAccessManager*      Network = nullptr;
    QNetworkReply*              Reply = nullptr;
    QFile*                      Download = nullptr;
#if defined(Q_OS_MACOS)
    QProcess*                   Process = nullptr;
#endif
};

#endif
