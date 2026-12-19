/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_Main_Output_LogH
#define GUI_Main_Output_LogH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QPlainTextEdit>
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Main_Output_Log: what the library and FFmpeg wrote, for all the
// operations since the start
//***************************************************************************

class GUI_Main_Output_Log : public QPlainTextEdit
{
    Q_OBJECT

public:
    explicit GUI_Main_Output_Log(QWidget* Parent = nullptr);

    int                         Add(const QString& Text); // Appended, the view follows the end if it was at the end. Place of the text: number of its first line since the start, from 1
    void                        Mark_Show(int Mark); // Goes to a place given by Add(), to the oldest line kept if it was dropped since

    static QFont                Font_Fixed(); // For the texts of the library, which are made for a fixed pitch

private:
    int                         Lines_Count = 0; // Lines added since the start, the ones which were dropped included

    // Events
    void                        resizeEvent(QResizeEvent* Event) override;
    void                        showEvent(QShowEvent* Event) override;

    // Helpers
    bool                        IsAtEnd() const;
    void                        End_Show();
};

#endif
