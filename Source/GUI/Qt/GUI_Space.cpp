/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Space.h"
#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>
#include <atomic>
#include <system_error>
#include <thread>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
struct GUI_Space::answer
{
    gui_volume                  Volume;
    std::atomic<bool>           IsReady{ false };
};

//---------------------------------------------------------------------------
gui_volume GUI_Space::Volume(const QString& Path)
{
    gui_volume Result;
    if (Path.isEmpty())
        return Result;

    // The nearest directory which exists
    QString Directory = QDir::cleanPath(QFileInfo(Path).absoluteFilePath());
    while (!QFileInfo(Directory).isDir())
    {
        const QString Parent = QFileInfo(Directory).absolutePath();
        if (Parent == Directory)
            return Result;
        Directory = Parent;
    }

    const QStorageInfo Info(Directory);
    if (!Info.isValid() || !Info.isReady())
        return Result;
    Result.Root = Info.rootPath();
    if (Info.bytesTotal() > 0) // Some network file systems do not say their size
        Result.Free = Info.bytesAvailable();
    return Result;
}

//---------------------------------------------------------------------------
void GUI_Space::Ask(const QString& Root, const QString& Path)
{
    if (Answers.contains(Root))
        return;

    // A thread which is not waited for: a network share may take minutes before it says that it is not there
    const std::shared_ptr<answer> New = std::make_shared<answer>();
    try
    {
        std::thread([New, Path]()
        {
            New->Volume = Volume(Path);
            New->IsReady = true;
        }).detach();
    }
    catch (const std::system_error&)
    {
        return; // No thread now, next time
    }
    Answers.insert(Root, New);
}

//---------------------------------------------------------------------------
void GUI_Space::Clear()
{
    Answers.clear(); // The threads have their own reference
}

//---------------------------------------------------------------------------
std::vector<gui_volume> GUI_Space::Take()
{
    std::vector<gui_volume> Result;
    for (auto Answer = Answers.begin(); Answer != Answers.end();)
    {
        if (!Answer.value()->IsReady)
        {
            ++Answer;
            continue;
        }
        Result.push_back(Answer.value()->Volume);
        Answer = Answers.erase(Answer);
    }
    return Result;
}
