/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_Main_FilesH
#define GUI_Main_FilesH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QTreeWidget>
#include <QIcon>
#include <QSet>
#include <cstddef>
#include <vector>
class GUI_Main;
class QAbstractScrollArea;
class QComboBox;
class QLineEdit;
class QStyleOptionViewItem;
struct gui_track;
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Main_Files: the opened packages with their tracks and attachments
//***************************************************************************

class GUI_Main_Files : public QTreeWidget
{
    Q_OBJECT

public:
    explicit GUI_Main_Files(GUI_Main* Main);

    // Content from Main->Packages (the selection is kept if possible)
    void                        Refresh();
    void                        Encodings_Update(); // Progress of the encodings in the background, in the lines of their packages

    // Filter, over the list in the page of the view
    QWidget*                    Page_Create(QWidget* Parent); // The page: the filter and this list
    void                        Filter_Show();  // For typing in it
    void                        Filter_Clear(); // All the packages are shown
    std::vector<size_t>         Shown() const;  // Indexes of the packages which the filter does not hide, in order

    // Selection
    void                        Package_Show(quint64 Id); // The package alone is selected (gui_package::Id), without the filter if it hides it
    std::vector<size_t>         Selection() const; // Indexes of the selected packages, in order (an item of a package selects its package)

    // Sort and widths set by the user, for the next start
    QStringList                 Columns_Save() const;
    void                        Columns_Restore(const QStringList& Stored); // Nothing if it is not what Columns_Save() gives

    // Look which the views share
    static constexpr int        Column_Margin = 8; // Pixels after the longest text of a column: texts do not touch the next column
    static QString              Track_Files(const gui_track& Track); // Count of files of a track and, for a sequence, the numbers of the first and last ones
    static QString              Leftover_Text(); // What a file left by an edit is, in a few words
    static QString              Leftover_Details(const QString& FileName); // What this file left by an edit is and what to do with it, empty if it is not such a file
    static QColor               Color_Error(const QPalette& Palette); // For the text of an error, readable on the background of a view
    static QColor               Color_Warning(const QPalette& Palette); // For the text of a warning
    static QString              ToolTip_Limit(const QString& Text); // Text for a tool tip: only the start of a long one
    static QString              ToolTip_Text(const QString& Text); // Tool tip showing a text as it is (no markup, line ends kept), on several lines if it is long; same limit
    static void                 Hint_Paint(QAbstractScrollArea* View, const QString& Text); // Text in the middle of a view which has no content
    static void                 FocusFrame_Hide(QStyleOptionViewItem* Option); // Whole lines are selected: the frame of the current cell is only for the keyboard

Q_SIGNALS:
    void                        Selection_Changed();
    void                        Track_Activated(size_t Package, size_t Track); // Double click or Enter on a track
    void                        Close_Requested(); // Delete key on the selection

private:
    GUI_Main*                   Main;

    // State
    QIcon                       Icon_Directory; // Asked once: the style takes time to give them
    QIcon                       Icon_File;
    bool                        Refreshing = false; // The tree is changed by its rebuild, not by the user
    QSet<quint64>               Collapsed;      // Packages (gui_package::Id) whose content is not shown
    int                         Sort_Column = -1; // Order of the packages, -1 for the one of their opening
    Qt::SortOrder               Sort_Order = Qt::AscendingOrder;
    QWidget*                    Filter_Bar = nullptr;
    QLineEdit*                  Filter_Text = nullptr;
    QComboBox*                  Filter_State = nullptr;
    bool                        Filter_IsWanted = false; // The bar is shown although it is not useful for a single package
    bool                        Columns_Fitting = false; // Widths are being set by the view, not by the user
    std::vector<int>            Columns_Wanted; // Width each column needs for the content
    int                         Status_Lines_Wanted = 0; // Width the status of the lines inside the packages (tracks, files) needs
    std::vector<bool>           Columns_User; // Columns whose width was set by the user: it is kept, the other widths follow the content and the size of the view

    // Events
    void                        changeEvent(QEvent* Event) override;
    void                        contextMenuEvent(QContextMenuEvent* Event) override;
    bool                        eventFilter(QObject* Object, QEvent* Event) override;
    void                        keyPressEvent(QKeyEvent* Event) override;
    void                        paintEvent(QPaintEvent* Event) override;
    void                        resizeEvent(QResizeEvent* Event) override;
    void                        showEvent(QShowEvent* Event) override;

    // Helpers
    bool                        Filter_IsActive() const;
    bool                        Filter_Match(size_t Pos) const; // The package is not hidden
    void                        Filter_Changed();
    void                        Sort_Clicked(int Column); // Increasing order, then decreasing, then the one of the opening
    void                        Sort_Show();    // Mark of the order in the header
    void                        Sort(std::vector<size_t>& List) const;
    QTreeWidgetItem*            Package_Add(size_t Pos); // Items of a package and of its content, at the end of the list
    void                        Encoding_Set(QTreeWidgetItem* Item, size_t Pos); // Progress of the encoding of the package, with its buttons, in the place of its status
    void                        Columns_Measure();
    void                        Columns_Fit();
};

#endif
