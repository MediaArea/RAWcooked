/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_SummaryH
#define GUI_SummaryH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QDateTime>
#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <vector>
class QAction;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
//---------------------------------------------------------------------------

//***************************************************************************
// An encoding, a decoding, a check or a report which has ended, also a save of metadata in the history
//***************************************************************************

struct gui_summary_item
{
    enum kind
    {
        Kind_Encode,
        Kind_Decode,
        Kind_Check,
        Kind_Report,
        Kind_Save,
        Kind_Max
    };
    enum result
    {
        Result_Ok,
        Result_Canceled,
        Result_Failed,
    };

    kind                        Kind = Kind_Encode;
    quint64                     Id = 0;             // gui_package::Id, 0 if it is from a previous session
    QString                     Name;               // Of the package
    QString                     Input;              // What was opened, the first file if there are several
    QString                     Output;             // Encode: Matroska file. Decode: directory of the decoded files, the first one if there are several. Check: directory of the original files, empty if none. Report: its file. Save: empty
    result                      Result = Result_Ok;
    QString                     Status;             // As the package shows it
    QString                     Details;            // Errors or warnings. Save: first the fields which were changed
    QString                     Options;            // As on the command line, without the files and without the license key
    QString                     Program;            // Version of RAWcooked
    QStringList                 Hints;              // What the user can do about the errors
    quint64                     Original_Size = 0;  // Uncompressed files, in bytes, 0 if unknown
    quint64                     Encoded_Size = 0;   // Matroska files, 0 if there is no complete file
    bool                        IsQuick = false;    // Report which does not read all the content: its speed says nothing about the other ones. For this session only
    quint64                     Work_Size = 0;      // Its part in the progress of the queue, 0 if unknown. For this session only
    qint64                      Duration = 0;       // In milliseconds, without the pauses
    QDateTime                   Start;              // Not valid if it was canceled before its start
    QDateTime                   End;
    QJsonObject                 Again;              // What puts it again in the queue, if it failed or was canceled and if it was not done again since
    quint64                     Number = 0;         // Identifies it, in this session
    int                         Log_Mark = 0;       // Place in the log (GUI_Main_Output_Log::Add), 0 if none

    bool                        IsFromFiles() const { return Kind == Kind_Encode || Kind == Kind_Report || Kind == Kind_Save; } // Input is the original files, else the Matroska file
    QString                     Directory() const;  // Where its files are
    QJsonObject                 Json() const;       // Without what is only for this session
    static gui_summary_item     Json_From(const QJsonObject& Object);
};

//***************************************************************************
// GUI_Summary: the operations of a queue, when they have ended, or the
// history of all the operations.
// It is not modal, the main window stays usable
//***************************************************************************

class GUI_Summary : public QDialog
{
    Q_OBJECT

public:
    GUI_Summary(const std::vector<gui_summary_item>& Items, QWidget* Parent, bool IsHistory = false); // IsHistory: the last one first
    void                        Item_Add(const gui_summary_item& Item); // History: an operation has ended
    void                        Again_Remove(quint64 Number); // This operation is in the queue again

    // Texts which the views share
    bool                        IsAsking() const { return Asking; } // A dialog of this window is open: it must not be deleted
    static QString              Size_Text(quint64 Size); // e.g. 1.21 TiB
    static QString              Percent_Text(quint64 Original_Size, quint64 Encoded_Size); // Encoded size in percent of the original one, empty if not known
    static QString              Duration_Text(qint64 Milliseconds); // H:MM:SS
    static QString              Count_Text(size_t Encode, size_t Decode, size_t Check, size_t Report); // e.g. 1 encoding, 3 checks, 5 operations if they are of several kinds
    static QString              Total_Text(const std::vector<gui_summary_item>& Items); // Counts of the results and sizes, in one line

Q_SIGNALS:
    void                        Package_Show(quint64 Id);
    void                        Log_Show(int Mark);
    void                        Queue_Again(const std::vector<quint64>& Numbers); // gui_summary_item::Number
    void                        History_Cleared();

private:
    std::vector<gui_summary_item> Items;
    bool                        IsHistory;
    QLabel*                     Total;
    QLineEdit*                  Filter = nullptr;   // Of the history
    QTreeWidget*                Table = nullptr;
    QPlainTextEdit*             Details;
    QPushButton*                Button_Package;
    QPushButton*                Button_Log;
    QPushButton*                Button_Directory;
    QPushButton*                Button_Again;
    QPushButton*                Button_Clear = nullptr; // Of the history
    QPushButton*                Button_Copy;
    QPushButton*                Button_Csv;
    QAction*                    Again_Selected;
    QAction*                    Again_Failed;
    QAction*                    Again_All;
    bool                        Asking = false;

    static QString              Kind_Text(gui_summary_item::kind Kind);
    static QString              Result_Text(const gui_summary_item& Item);
    const gui_summary_item*     Current() const;    // Selected line, nullptr if none
    void                        Current_Changed();
    void                        Again_Update();
    std::vector<quint64>        Again_List(bool WithCanceled) const;
    void                        Line_Set(QTreeWidgetItem* Line, const gui_summary_item& Item) const;
    void                        Filter_Set();       // Lines which have the text of the filter
    std::vector<gui_summary_item> Shown() const;
    void                        Total_Set();
    void                        History_Clear();
    QString                     Text() const;       // Separated by tabulations, for a spreadsheet
    QString                     Csv() const;
    void                        Csv_Save();
    void                        Directory_Open();
    void                        changeEvent(QEvent* Event) override;
    bool                        eventFilter(QObject* Object, QEvent* Event) override;
};

#endif
