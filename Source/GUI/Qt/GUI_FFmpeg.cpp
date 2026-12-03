/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_FFmpeg.h"
#include "Lib/CoDec/FFmpeg_Library.h"
#include "Lib/Core/Help.h"
#include <QAbstractButton>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QList>
#include <QMessageBox>
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#endif
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStyle>
#include <QTemporaryDir>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <string>
#if defined(Q_OS_WIN)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <shellapi.h>
    #include <QWinEventNotifier>
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Version and installers
static const QString FFmpeg_DoNotAsk_Key = QStringLiteral("Interface/FFmpegInstallDoNotAskVersion");

static QString FFmpeg_Check_URL(const QString& Version)
{
    // The final URL contains the current RAWcooked version
    Q_UNUSED(Version);
    return QStringLiteral("https://raw.githubusercontent.com/g-maxime/MediaArea-Website/39c8f5f85a778d836f1bd5c1e90499678ffde1fc/web/rawcooked_check/changelog.bin");
    // return QStringLiteral("https://mediaarea.net/RAWcooked_check/changelog_%1.bin").arg(Version);
}

static QString FFmpeg_Installer_URL(const QString& RequiredVersion)
{
    #if defined(Q_OS_WIN)
        return QStringLiteral("https://mediaarea.net/download/binary/mediainfo-ffmpeg-plugin/%1/MediaInfo_FFmpegPlugin_%1_Windows.exe").arg(RequiredVersion);
    #elif defined(Q_OS_MACOS)
        return QStringLiteral("https://mediaarea.net/download/binary/ffmpeg/%1/ffmpeg-ma_%1_Mac.dmg").arg(RequiredVersion);
    #else
        Q_UNUSED(RequiredVersion);
        return QString();
    #endif
}

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
static QString FFmpeg_Online_Required_Version()
{
    QNetworkAccessManager Network;
    QNetworkRequest Request{QUrl(FFmpeg_Check_URL(QString::fromLatin1(GetLibraryVersion())))};
    Request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    Request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("RAWcooked"));
    QNetworkReply* Reply = Network.get(Request);

    QEventLoop Loop;
    QTimer Timeout;
    Timeout.setSingleShot(true);
    QObject::connect(Reply, &QNetworkReply::finished, &Loop, &QEventLoop::quit);
    QObject::connect(&Timeout, &QTimer::timeout, &Loop, &QEventLoop::quit);
    Timeout.start(5000);
    Loop.exec();
    if (!Reply->isFinished())
    {
        Reply->abort();
        Reply->deleteLater();
        return QString();
    }

    const QNetworkReply::NetworkError Error = Reply->error();
    const QByteArray Content = Reply->readAll();
    Reply->deleteLater();
    if (Error != QNetworkReply::NoError)
        return QString();

    for (const QByteArray& Line : Content.split('\n'))
    {
        const QList<QByteArray> Parts = Line.trimmed().split(';');
        if (Parts.size() >= 2 && Parts.at(0) == "FFmpegPluginNewVersion")
            return QString::fromLatin1(Parts.at(1)).trimmed();
    }
    return QString();
}
#endif
//---------------------------------------------------------------------------

//***************************************************************************
// Helpers
//***************************************************************************

//***************************************************************************
// Detection
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_FFmpeg_Install::Binary_Path(const QString& ConfiguredBinary)
{
    if (!ConfiguredBinary.isEmpty())
        return ConfiguredBinary;

    const std::string Path = FFmpeg_Binary();
    return Path.empty() ? QString() : QFile::decodeName(QByteArray::fromStdString(Path));
}

//---------------------------------------------------------------------------
QString GUI_FFmpeg_Install::Installed_Version(const QString& Binary)
{
    // The Windows plugin records its version in the installation directory.
    #if defined(Q_OS_WIN)
        QFile VersionFile(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Plugin/FFmpeg/version.txt")));
        if (VersionFile.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            const QString Version = QString::fromUtf8(VersionFile.readAll()).trimmed();
            if (!Version.isEmpty())
                return Version;
        }
    #endif

    if (Binary.isEmpty())
        return QString();

    QProcess Version;
    #if defined(Q_OS_WIN)
        Version.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* Arguments)
        {
            Arguments->flags |= CREATE_NO_WINDOW;
        });
    #endif
    Version.start(Binary, QStringList() << QStringLiteral("-version"));
    if (!Version.waitForFinished(5000))
    {
        Version.kill();
        Version.waitForFinished();
        return QString();
    }
    if (Version.exitStatus() != QProcess::NormalExit || Version.exitCode() != 0)
        return QString();

    const QString Output = QString::fromLocal8Bit(Version.readAllStandardOutput());
    const QRegularExpressionMatch Match = QRegularExpression(QStringLiteral("\\bversion\\s+v?([0-9]+(?:\\.[0-9]+)+)")).match(Output);
    return Match.hasMatch() ? Match.captured(1) : QString();
}

//---------------------------------------------------------------------------
bool GUI_FFmpeg_Install::Version_Is_Older(const QString& Installed, const QString& Required)
{
    if (Installed.isEmpty())
        return true;

    const auto Parts = [](const QString& Version)
    {
        QList<quint64> Result;
        for (const QString& Part : Version.split(QLatin1Char('.')))
        {
            bool IsNumber = false;
            const quint64 Number = Part.toULongLong(&IsNumber);
            if (!IsNumber)
                break;
            Result += Number;
        }
        return Result;
    };

    QList<quint64> Left = Parts(Installed);
    QList<quint64> Right = Parts(Required);
    while (Left.size() < Right.size())
        Left += 0;
    while (Right.size() < Left.size())
        Right += 0;
    return std::lexicographical_compare(Left.cbegin(), Left.cend(), Right.cbegin(), Right.cend());
}

//---------------------------------------------------------------------------
bool GUI_FFmpeg_Install::Prompt_Is_Suppressed(const QString& RequiredVersion)
{
    QSettings Settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("RAWcooked"), QStringLiteral("RAWcooked-GUI"));
    #if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        #if QT_CONFIG(textcodec)
            Settings.setIniCodec("UTF-8");
        #endif
    #endif
    return Settings.value(FFmpeg_DoNotAsk_Key).toString() == RequiredVersion;
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Suppress_Prompt(const QString& RequiredVersion)
{
    QSettings Settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("RAWcooked"), QStringLiteral("RAWcooked-GUI"));
    #if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        #if QT_CONFIG(textcodec)
            Settings.setIniCodec("UTF-8");
        #endif
    #endif
    Settings.setValue(FFmpeg_DoNotAsk_Key, RequiredVersion);
    Settings.sync();
}

//***************************************************************************
// Public
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Check(QWidget* Parent, const QString& ConfiguredBinary)
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        const QString Required = FFmpeg_Online_Required_Version();
        if (Required.isEmpty())
            return;
        const QString Binary = Binary_Path(ConfiguredBinary);
        const QString Installed = Installed_Version(Binary);
        if (!Binary.isEmpty() && !Version_Is_Older(Installed, Required))
            return;
        if (Prompt_Is_Suppressed(Required))
            return;

        GUI_FFmpeg_Install Dialog(Parent, !Binary.isEmpty(), Installed, Required);
        Dialog.exec();
    #else
        (void)Parent;
        (void)ConfiguredBinary;
    #endif
}

//***************************************************************************
// Dialog
//***************************************************************************

//---------------------------------------------------------------------------
GUI_FFmpeg_Install::GUI_FFmpeg_Install(QWidget* Parent, bool IsUpdate_, const QString& InstalledVersion_, const QString& RequiredVersion_)
    : QDialog(Parent), IsUpdate(IsUpdate_), InstalledVersion(InstalledVersion_), RequiredVersion(RequiredVersion_)
{
    setWindowTitle(tr("RAWcooked - FFmpeg"));
    setWindowModality(Qt::WindowModal);
    setMinimumWidth(520);

    auto Icon = new QLabel(this);
    Icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxQuestion).pixmap(32, 32));
    Icon->setAlignment(Qt::AlignTop | Qt::AlignHCenter);

    Status = new QLabel(this);
    Status->setTextFormat(Qt::PlainText);
    Status->setWordWrap(true);
    if (!IsUpdate)
        Status->setText(tr("FFmpeg was not found.\n\nWould you like to install FFmpeg %1?").arg(RequiredVersion));
    else if (InstalledVersion.isEmpty())
        Status->setText(tr("An FFmpeg installation was found, but its version could not be determined.\n\nWould you like to update it?"));
    else
        Status->setText(tr("FFmpeg %1 is required, but FFmpeg %2 is installed.\n\nWould you like to update it?").arg(RequiredVersion, InstalledVersion));

    Informative = new QLabel(tr("The installer will be downloaded from MediaArea.net. Administrator approval may be required."), this);
    Informative->setTextFormat(Qt::PlainText);
    Informative->setWordWrap(true);

    DoNotAsk = new QCheckBox(tr("Do not ask again"), this);

    Progress = new QProgressBar(this);
    Progress->hide();

    Install = new QPushButton(IsUpdate ? tr("&Update") : tr("&Install"), this);
    Install->setDefault(true);
    NotNow = new QPushButton(tr("&Not Now"), this);
    auto Buttons = new QHBoxLayout();
    Buttons->addStretch();
    Buttons->addWidget(Install);
    Buttons->addWidget(NotNow);

    auto Text = new QVBoxLayout();
    Text->addWidget(Status);
    Text->addWidget(Informative);

    auto Main = new QVBoxLayout(this);
    auto Header = new QHBoxLayout();
    Header->addWidget(Icon);
    Header->addLayout(Text, 1);
    Main->addLayout(Header);
    Main->addWidget(DoNotAsk);
    Main->addWidget(Progress);
    Main->addLayout(Buttons);

    connect(Install, &QPushButton::clicked, this, &GUI_FFmpeg_Install::Start_Installation);
    connect(NotNow, &QPushButton::clicked, this, &GUI_FFmpeg_Install::reject);
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::reject()
{
    if (Phase == Phase_Installing)
        return; // The elevated installer can not be stopped safely

    const bool ShowManual = Phase != Phase_Installed && DoNotAsk->isChecked();
    if (ShowManual)
        Suppress_Prompt(RequiredVersion);

    Cleanup_Installation_Files();
    QDialog::reject();
    if (ShowManual)
        Show_Manual_Installation();
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::closeEvent(QCloseEvent* Event)
{
    if (Phase == Phase_Installing)
    {
        Event->ignore();
        return;
    }
    reject();
    Event->accept();
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Set_Status(const QString& Text)
{
    Status->setText(Text);
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Set_Installing()
{
    Phase = Phase_Installing;
    Informative->hide();
    Progress->setRange(0, 0);
    Progress->show();
    Install->hide();
    NotNow->hide();
    DoNotAsk->hide();
}

//***************************************************************************
// Download
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Installation()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    Informative->hide();
    Progress->setRange(0, 100);
    Progress->setValue(0);
    Progress->show();
    Install->hide();
    NotNow->hide();
    DoNotAsk->hide();
    Set_Status(tr("Downloading FFmpeg %1...").arg(RequiredVersion));
    Start_Download();
    #endif
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Download()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    Phase = Phase_Downloading;

    TempDirectory = new QTemporaryDir(QDir::tempPath() + QStringLiteral("/rawcooked-ffmpeg-XXXXXX"));
    if (!TempDirectory->isValid())
    {
        Installation_Failed(tr("A temporary directory can not be created."));
        return;
    }

    #if defined(Q_OS_WIN)
        Installer_Path = TempDirectory->filePath(QStringLiteral("MediaInfo_FFmpegPlugin.exe"));
    #else
        Installer_Path = TempDirectory->filePath(QStringLiteral("ffmpeg-ma.dmg"));
    #endif

    Download = new QFile(Installer_Path, this);
    if (!Download->open(QIODevice::WriteOnly))
    {
        Installation_Failed(tr("The installer can not be saved."));
        return;
    }

    Network = new QNetworkAccessManager(this);
    QNetworkRequest Request{QUrl(FFmpeg_Installer_URL(RequiredVersion))};
    Request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    Request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("RAWcooked"));
    Reply = Network->get(Request);

    connect(Reply, &QNetworkReply::readyRead, this, [this]
    {
        if (Download && Download->write(Reply->readAll()) < 0)
            Reply->abort();
    });
    connect(Reply, &QNetworkReply::downloadProgress, this, [this](qint64 Received, qint64 Total)
    {
        if (Total > 0)
        {
            Progress->setRange(0, 100);
            Progress->setValue((int)(Received * 100 / Total));
        }
        else
            Progress->setRange(0, 0);
    });
    connect(Reply, &QNetworkReply::finished, this, &GUI_FFmpeg_Install::Download_Finished);
    #endif
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Download_Finished()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    if (!Reply)
        return;

    const QNetworkReply::NetworkError Error = Reply->error();
    const QString ErrorText = Reply->errorString();
    if (Download)
    {
        Download->write(Reply->readAll());
        Download->close();
    }
    Reply->deleteLater();
    Reply = nullptr;

    if (Error != QNetworkReply::NoError)
    {
        Installation_Failed(tr("The installer could not be downloaded: %1").arg(ErrorText));
        return;
    }
    if (!Download || Download->size() == 0)
    {
        Installation_Failed(tr("The downloaded installer is empty."));
        return;
    }

    Set_Status(tr("Installing FFmpeg %1...").arg(RequiredVersion));
    Start_Platform_Installer();
    #endif
}

//***************************************************************************
// Installers
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Platform_Installer()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    Set_Installing();

    #if defined(Q_OS_WIN)
        const QString Parameters_String = QStringLiteral("/S /D=") + QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
        const std::wstring Installer = QDir::toNativeSeparators(Installer_Path).toStdWString();
        const std::wstring Parameters = Parameters_String.toStdWString();
        SHELLEXECUTEINFOW Information = {};
        Information.cbSize = sizeof(Information);
        Information.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        Information.lpVerb = L"runas";
        Information.lpFile = Installer.c_str();
        Information.lpParameters = Parameters.c_str();
        Information.nShow = SW_HIDE;
        if (!ShellExecuteExW(&Information))
        {
            const DWORD Error = GetLastError();
            Installation_Failed(Error == ERROR_CANCELLED
                                ? tr("Installation was canceled.")
                                : tr("The installer could not be started (error %1).").arg(Error));
            return;
        }
        if (!Information.hProcess)
        {
            Installation_Failed(tr("The installer could not be started."));
            return;
        }
        Windows_Process = Information.hProcess;
        Windows_Notifier = new QWinEventNotifier(Information.hProcess, this);
        connect(Windows_Notifier, &QWinEventNotifier::activated, this, [this] { Windows_Installer_Finished(); });
    #elif defined(Q_OS_MACOS)
        Start_Mac_Attach();
    #endif
    #endif
}

//***************************************************************************
// Windows installer
//***************************************************************************

#if defined(Q_OS_WIN)
//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Windows_Installer_Finished()
{
    if (!Windows_Notifier || !Windows_Process)
        return;

    Windows_Notifier->setEnabled(false);
    Windows_Notifier->deleteLater();
    Windows_Notifier = nullptr;

    DWORD ExitCode = 1;
    GetExitCodeProcess((HANDLE)Windows_Process, &ExitCode);
    CloseHandle((HANDLE)Windows_Process);
    Windows_Process = nullptr;

    if (ExitCode != 0)
    {
        Installation_Failed(tr("The installer ended with error %1.").arg(ExitCode));
        return;
    }
    Verify_Installation();
}
#endif

//***************************************************************************
// macOS installer
//***************************************************************************

#if defined(Q_OS_MACOS)
//---------------------------------------------------------------------------
static QString Error_Line(const QByteArray& StandardError)
{
    const QString Text = QString::fromLocal8Bit(StandardError).trimmed();
    return Text.section(QLatin1Char('\n'), 0, 0);
}

//---------------------------------------------------------------------------
static QString Shell_Quote(QString Text)
{
    Text.replace(QLatin1Char('\''), QLatin1String("'\\''"));
    return QLatin1Char('\'') + Text + QLatin1Char('\'');
}

//---------------------------------------------------------------------------
static QString AppleScript_Quote(QString Text)
{
    Text.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    Text.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return QLatin1Char('"') + Text + QLatin1Char('"');
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Mac_Attach()
{
    Mac_Stage = Mac_Attach;
    Mac_MountDirectory = TempDirectory->filePath(QStringLiteral("mount"));
    if (!QDir().mkpath(Mac_MountDirectory))
    {
        Installation_Failed(tr("The installer disk image can not be mounted."));
        return;
    }

    Process = new QProcess(this);
    connect(Process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &GUI_FFmpeg_Install::Mac_Process_Finished);
    connect(Process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError Error)
    {
        if (Error == QProcess::FailedToStart)
            Installation_Failed(tr("The installer can not be started."));
    });
    Process->start(QStringLiteral("/usr/bin/hdiutil"), QStringList()
                   << QStringLiteral("attach")
                   << QStringLiteral("-nobrowse")
                   << QStringLiteral("-readonly")
                   << QStringLiteral("-mountpoint")
                   << Mac_MountDirectory
                   << Installer_Path);
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Mac_Process_Finished(int ExitCode, QProcess::ExitStatus ExitStatus)
{
    const QByteArray StandardError = Process->readAllStandardError();
    if (ExitStatus != QProcess::NormalExit || ExitCode != 0)
    {
        const QString Error = Mac_Error(StandardError);
        switch (Mac_Stage)
        {
            case Mac_Attach:
                Installation_Failed(Error.isEmpty() ? tr("The installer disk image can not be mounted.") : Error);
                break;
            case Mac_Install:
                Mac_Install_Succeeded = false;
                Mac_Install_Error = Error.isEmpty() ? tr("The installer ended with an error.") : Error;
                Start_Mac_Detach();
                break;
            case Mac_Detach:
                if (Mac_Install_Succeeded)
                    Verify_Installation();
                else
                    Installation_Failed(Mac_Install_Error);
                break;
        }
        return;
    }

    switch (Mac_Stage)
    {
        case Mac_Attach:
            Mac_Package = QDir(Mac_MountDirectory).filePath(QStringLiteral("ffmpeg-ma/ffmpeg-ma.pkg"));
            if (!QFileInfo::exists(Mac_Package))
            {
                QDirIterator Files(Mac_MountDirectory, QStringList() << QStringLiteral("*.pkg"), QDir::Files, QDirIterator::Subdirectories);
                if (Files.hasNext())
                    Mac_Package = Files.next();
            }
            if (Mac_Package.isEmpty() || !QFileInfo::exists(Mac_Package))
            {
                Mac_Install_Succeeded = false;
                Mac_Install_Error = tr("The FFmpeg package is not in the installer disk image.");
                Start_Mac_Detach();
                return;
            }
            Start_Mac_Install();
            break;
        case Mac_Install:
            Mac_Install_Succeeded = true;
            Start_Mac_Detach();
            break;
        case Mac_Detach:
            Verify_Installation();
            break;
    }
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Mac_Install()
{
    Mac_Stage = Mac_Install;
    const QString Command = QStringLiteral("/usr/sbin/installer -pkg ") + Shell_Quote(Mac_Package) + QStringLiteral(" -target /");
    const QString Script = QStringLiteral("do shell script ") + AppleScript_Quote(Command) + QStringLiteral(" with administrator privileges");
    Process->start(QStringLiteral("/usr/bin/osascript"), QStringList() << QStringLiteral("-e") << Script);
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Start_Mac_Detach()
{
    Mac_Stage = Mac_Detach;
    Process->start(QStringLiteral("/usr/bin/hdiutil"), QStringList()
                   << QStringLiteral("detach")
                   << QStringLiteral("-force")
                   << Mac_MountDirectory);
}

//---------------------------------------------------------------------------
QString GUI_FFmpeg_Install::Mac_Error(const QByteArray& StandardError) const
{
    const QString Error = Error_Line(StandardError);
    if (Error.contains(QLatin1String("-128")) || Error.contains(QLatin1String("User canceled"), Qt::CaseInsensitive))
        return tr("Installation was canceled.");
    return Error;
}
#endif

//***************************************************************************
// Result
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Verify_Installation()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    const QString Binary = Binary_Path();
    const QString Version = Installed_Version(Binary);
    if (Binary.isEmpty() || Version_Is_Older(Version, RequiredVersion))
    {
        Installation_Failed(tr("FFmpeg %1 could not be detected after the installation.").arg(RequiredVersion));
        return;
    }

    Phase = Phase_Installed;
    Progress->setRange(0, 100);
    Progress->setValue(100);
    Set_Status(tr("FFmpeg %1 was installed.").arg(RequiredVersion));
    accept();
    #endif
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Installation_Failed(const QString& Error)
{
    Phase = Phase_Prompt;
    Cleanup_Process();
    Cleanup_Installation_Files();
    Progress->hide();
    Informative->setText(tr("You can try again or install FFmpeg manually from the MediaArea download page."));
    Informative->show();
    Set_Status(Error);
    Install->setText(tr("&Try Again"));
    Install->setEnabled(true);
    NotNow->setEnabled(true);
    Install->show();
    NotNow->show();
    DoNotAsk->show();
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Show_Manual_Installation()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    QMessageBox Box(parentWidget());
    Box.setWindowTitle(tr("RAWcooked - Install FFmpeg manually"));
    Box.setIcon(QMessageBox::Information);
    #if defined(Q_OS_WIN)
        Box.setText(tr("Install the MediaInfo FFmpeg %1 plugin manually.").arg(RequiredVersion));
        Box.setInformativeText(tr("Run the downloaded installer and select the RAWcooked installation directory:\n%1\n\nThen restart RAWcooked.")
                               .arg(QDir::toNativeSeparators(QCoreApplication::applicationDirPath())));
    #else
        Box.setText(tr("Install ffmpeg-ma %1 manually.").arg(RequiredVersion));
        Box.setInformativeText(tr("Open the downloaded disk image and run ffmpeg-ma.pkg.\n\nThen restart RAWcooked."));
    #endif
    const QString Url = FFmpeg_Installer_URL(RequiredVersion);
    Box.setDetailedText(Url);
    QAbstractButton* Download = Box.addButton(tr("&Download Installer"), QMessageBox::ActionRole);
    Box.addButton(QMessageBox::Close);
    Box.exec();
    if (Box.clickedButton() == Download)
        QDesktopServices::openUrl(QUrl(Url));
    #endif
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Cleanup_Process()
{
    #if defined(Q_OS_MACOS)
        if (Process)
        {
            Process->disconnect(this);
            if (Process->state() != QProcess::NotRunning)
            {
                Process->kill();
                Process->waitForFinished();
            }
            Process->deleteLater();
            Process = nullptr;
        }
    #elif defined(Q_OS_WIN)
        if (Windows_Notifier)
        {
            Windows_Notifier->setEnabled(false);
            Windows_Notifier->deleteLater();
            Windows_Notifier = nullptr;
        }
        if (Windows_Process)
        {
            CloseHandle((HANDLE)Windows_Process);
            Windows_Process = nullptr;
        }
    #endif
}

//---------------------------------------------------------------------------
void GUI_FFmpeg_Install::Cleanup_Installation_Files()
{
    #if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    if (Reply)
    {
        Reply->disconnect(this);
        Reply->abort();
        Reply->deleteLater();
        Reply = nullptr;
    }
    #endif
    if (Download)
    {
        Download->close();
        Download->deleteLater();
        Download = nullptr;
    }
    delete TempDirectory;
    TempDirectory = nullptr;
    Installer_Path.clear();
}
