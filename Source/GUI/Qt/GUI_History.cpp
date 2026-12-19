/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_History.h"
#include "GUI/Qt/GUI_Options.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Longest text of the messages of an operation: they may be about each file
static const int Details_Max = 10000;

//---------------------------------------------------------------------------
// Longest wait (ms) for another window which writes
static const int Lock_Timeout = 2000;

//***************************************************************************
// GUI_History
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_History::FileName()
{
    return QDir(GUI_Options::Settings_Directory()).filePath(QStringLiteral("RAWcooked-GUI-History.jsonl"));
}

//---------------------------------------------------------------------------
static bool History_Lock(QLockFile& Lock)
{
    QDir().mkpath(GUI_Options::Settings_Directory());
    return Lock.tryLock(Lock_Timeout);
}

//---------------------------------------------------------------------------
bool GUI_History::Add(const gui_summary_item& Item, QString& Error)
{
    QLockFile Lock(FileName() + QStringLiteral(".lock"));
    if (!History_Lock(Lock))
    {
        Error = tr("it is used by another program, or its directory is not writable");
        return false;
    }

    gui_summary_item Stored = Item;
    if (Stored.Details.size() > Details_Max)
        Stored.Details = Stored.Details.left(Details_Max) + QStringLiteral("\n...");
    QByteArray Line = QJsonDocument(Stored.Json()).toJson(QJsonDocument::Compact) + '\n';

    QFile File(FileName());
    if (!File.open(QIODevice::ReadWrite | QIODevice::Append))
    {
        Error = File.errorString();
        return false;
    }
    const qint64 Size = File.size();
    char Last = '\n';
    if (Size && (!File.seek(Size - 1) || !File.getChar(&Last)))
    {
        Error = File.errorString();
        return false;
    }
    if (Last != '\n')
        Line.prepend('\n'); // The last write was interrupted: only its operation is lost
    if (File.write(Line) != Line.size() || !File.flush())
    {
        Error = File.errorString();
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
bool GUI_History::Read(std::vector<gui_summary_item>& Items, QString& Error)
{
    Items.clear();
    QFile File(FileName());
    if (!File.exists())
        return true; // Nothing yet
    if (!File.open(QIODevice::ReadOnly))
    {
        Error = File.errorString();
        return false;
    }
    while (!File.atEnd())
    {
        const QJsonObject Object = QJsonDocument::fromJson(File.readLine()).object();
        if (!Object.isEmpty())
            Items.push_back(gui_summary_item::Json_From(Object));
    }
    std::reverse(Items.begin(), Items.end());
    return true;
}

//---------------------------------------------------------------------------
bool GUI_History::Clear(QString& Error)
{
    QLockFile Lock(FileName() + QStringLiteral(".lock"));
    if (!History_Lock(Lock))
    {
        Error = tr("it is used by another program, or its directory is not writable");
        return false;
    }
    QFile File(FileName());
    if (File.exists() && !File.remove())
    {
        Error = File.errorString();
        return false;
    }
    return true;
}
