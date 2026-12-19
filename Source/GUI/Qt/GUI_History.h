/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_HistoryH
#define GUI_HistoryH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Summary.h"
#include <QCoreApplication>
#include <QString>
#include <vector>
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_History: all the operations which have ended, kept in a file.
// One operation per line (JSON), only appended: what is there is never
// written again, and several windows can add their operations
//***************************************************************************

class GUI_History
{
    Q_DECLARE_TR_FUNCTIONS(GUI_History)

public:
    static QString              FileName();

    // False if the file can not be used, Error then says why
    static bool                 Add(const gui_summary_item& Item, QString& Error);
    static bool                 Read(std::vector<gui_summary_item>& Items, QString& Error); // The last one first; a line which is not complete is skipped
    static bool                 Clear(QString& Error);
};

#endif
