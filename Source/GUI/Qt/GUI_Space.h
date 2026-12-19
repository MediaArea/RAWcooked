/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_SpaceH
#define GUI_SpaceH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QHash>
#include <QString>
#include <memory>
#include <vector>
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Space: free space of the disks which get the output files
//***************************************************************************

struct gui_volume
{
    QString                     Root;               // What identifies the disk, empty if unknown
    qint64                      Free = -1;          // In bytes, for this user, -1 if unknown
};

class GUI_Space
{
public:
    static gui_volume           Volume(const QString& Path); // Disk of a file or of a directory, which may not exist yet. It may wait for a network

    // Without waiting: the answer is taken later. A disk which does not answer does not delay the other ones
    void                        Ask(const QString& Root, const QString& Path); // Nothing is asked while the previous answer about this disk is not there
    std::vector<gui_volume>     Take();             // New answers
    void                        Clear();            // The answers which are not taken are forgotten

private:
    struct answer;
    QHash<QString, std::shared_ptr<answer>> Answers; // For each disk, shared with the thread which asks the system
};

#endif
