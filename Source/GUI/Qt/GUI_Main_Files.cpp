/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_Summary.h"
#include <QCollator>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QToolButton>
#include <QScrollBar>
#include <QSet>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <algorithm>
#include <climits>
#include <functional>
#include <memory>
//---------------------------------------------------------------------------

//***************************************************************************
// Operation of the queue or save in the background: progress and buttons in the line of the package
//***************************************************************************

//---------------------------------------------------------------------------
static QString Pause_Text(const GUI_Main::encoding_view& View)
{
    return View.IsPaused ? GUI_Main_Files::tr("Resume") : GUI_Main_Files::tr("Pause");
}

//---------------------------------------------------------------------------
static QString Cancel_Text(const GUI_Main::encoding_view& View)
{
    return View.IsSave && View.IsCanceling ? GUI_Main_Files::tr("Canceled save: what it waits for") : View.Cancel;
}

//---------------------------------------------------------------------------
static bool Cancel_IsEnabled(const GUI_Main::encoding_view& View)
{
    return !View.IsCanceling || View.IsSave; // A canceled save: what it waits for
}

//---------------------------------------------------------------------------
static bool Cancel_IsAsked(const GUI_Main::encoding_view& View)
{
    return !View.IsQueued && !View.IsAnalysis && !View.IsCanceling;
}

//---------------------------------------------------------------------------
static bool CanMove(const GUI_Main::encoding_view& View)
{
    return View.IsQueued && (View.CanUp || View.CanDown);
}

//---------------------------------------------------------------------------
static bool CanPause(const GUI_Main::encoding_view& View)
{
    return !View.IsQueued && !View.IsSave && !View.IsAnalysis; // A save is not paused: it has files open
}

//---------------------------------------------------------------------------
static QString Up_Text()
{
    return GUI_Main_Files::tr("Start it earlier");
}

//---------------------------------------------------------------------------
static QString Down_Text()
{
    return GUI_Main_Files::tr("Start it later");
}

//---------------------------------------------------------------------------
static QString Canceling_Text()
{
    return GUI_Main_Files::tr("Already being canceled");
}

//---------------------------------------------------------------------------
class files_encoding : public QWidget
{
public:
    files_encoding(GUI_Main* Main_, quint64 Id_, QWidget* Parent);
    void                        Set(const GUI_Main::encoding_view& View);

protected:
    void                        mousePressEvent(QMouseEvent* Event) override;

private:
    GUI_Main*                   Main;
    quint64                     Id;                     // gui_package::Id
    QProgressBar*               Bar;
    QToolButton*                Up;
    QToolButton*                Down;
    QToolButton*                Pause;
    QToolButton*                Stop;
    bool                        IsPaused = false;
};

//---------------------------------------------------------------------------
files_encoding::files_encoding(GUI_Main* Main_, quint64 Id_, QWidget* Parent) :
    QWidget(Parent),
    Main(Main_),
    Id(Id_)
{
    QHBoxLayout* Layout = new QHBoxLayout(this);
    Layout->setContentsMargins(2, 0, 2, 0);
    Layout->setSpacing(2);
    const int Size = fontMetrics().height(); // Buttons as high as a line of text
    Bar = new QProgressBar(this);
    Bar->setTextVisible(true);
    Bar->setMaximumHeight(Size + 4);
    Layout->addWidget(Bar, 1);
    const auto Button = [this, Size, Layout]()
    {
        QToolButton* Result = new QToolButton(this);
        Result->setAutoRaise(true);
        Result->setIconSize(QSize(Size - 2, Size - 2));
        Result->setFocusPolicy(Qt::NoFocus);
        Layout->addWidget(Result);
        return Result;
    };
    Up = Button();
    Up->setIcon(style()->standardIcon(QStyle::SP_ArrowUp));
    Up->setToolTip(Up_Text());
    Up->setAccessibleName(Up->toolTip());
    connect(Up, &QToolButton::clicked, this, [this]() { Main->Encoding_Move(Id, true); });
    Down = Button();
    Down->setIcon(style()->standardIcon(QStyle::SP_ArrowDown));
    Down->setToolTip(Down_Text());
    Down->setAccessibleName(Down->toolTip());
    connect(Down, &QToolButton::clicked, this, [this]() { Main->Encoding_Move(Id, false); });
    Pause = Button();
    Stop = Button();
    connect(Pause, &QToolButton::clicked, this, [this]()
    {
        if (IsPaused)
            Main->Encoding_Resume(Id);
        else
            Main->Encoding_Pause(Id);
    });
    connect(Stop, &QToolButton::clicked, this, [this]() { Main->Encoding_Cancel(Id); }); // This widget may be destroyed meanwhile (question, end of the operation)
}

//---------------------------------------------------------------------------
void files_encoding::mousePressEvent(QMouseEvent* Event)
{
    // A question about the operation may be behind another window
    if (Event->button() != Qt::RightButton) // The one of the context menu
        Main->Encoding_Show(Id);
    QWidget::mousePressEvent(Event);
}

//---------------------------------------------------------------------------
void files_encoding::Set(const GUI_Main::encoding_view& View)
{
    IsPaused = View.IsPaused;
    if (View.IsQueued || View.Percent < 0)
    {
        Bar->setRange(0, View.IsQueued || View.IsPaused ? 1 : 0); // Busy indicator while it runs without known progress
        Bar->setValue(0);
    }
    else
    {
        Bar->setRange(0, 100);
        Bar->setValue(View.Percent);
    }
    Bar->setFormat(View.Text);
    Bar->setAccessibleName(View.Text);
    Bar->setToolTip(GUI_Main_Files::ToolTip_Text(View.Text + QLatin1Char('\n') + View.Details));

    Up->setVisible(CanMove(View));
    Up->setEnabled(View.CanUp);
    Down->setVisible(CanMove(View));
    Down->setEnabled(View.CanDown);
    Pause->setVisible(CanPause(View));
    Pause->setEnabled(!View.IsCanceling);
    Pause->setIcon(style()->standardIcon(View.IsPaused ? QStyle::SP_MediaPlay : QStyle::SP_MediaPause));
    Pause->setToolTip(View.IsCanceling ? Canceling_Text() : Pause_Text(View));
    Pause->setAccessibleName(Pause_Text(View));
    Stop->setEnabled(Cancel_IsEnabled(View));
    Stop->setIcon(style()->standardIcon(View.IsQueued ? QStyle::SP_DialogCancelButton : QStyle::SP_MediaStop));
    Stop->setToolTip(Cancel_IsEnabled(View) ? Cancel_Text(View) : Canceling_Text());
    Stop->setAccessibleName(Cancel_Text(View));
}

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
enum
{
    Column_Name,
    Column_Type,
    Column_Files,
    Column_Size,
    Column_FrameSize,
    Column_FrameRate,
    Column_Duration,
    Column_Status,
    Column_Max
};

//---------------------------------------------------------------------------
// Kind of an item (type of the item) and what it shows (data of its first column)
enum
{
    Item_Package = QTreeWidgetItem::UserType,
    Item_Track,
    Item_Attachment,
    Item_Compressed,
};
enum
{
    Role_Package = Qt::UserRole,    // Index in the packages
    Role_Track,                     // Tracks: index in the tracks of the package
    Role_Id,                        // Packages: gui_package::Id, same after a rebuild of the tree
    Role_Elide,                     // Names: where the text is cut when the column is too narrow for it
};

//---------------------------------------------------------------------------
// What the filter shows
enum
{
    State_All,
    State_ToEncode,
    State_Queue,
    State_Encoded,
    State_Errors,
    State_Warnings,
    State_Modified,
    State_Compressed,
    State_Max
};

//---------------------------------------------------------------------------
const int ToolTip_Lines_Max = 30;       // Lines of a text shown in a tool tip
const int ToolTip_Size_Max = 2000;      // Characters of a text shown in a tool tip
const int Column_Width_Max = 4000;      // Pixels, for a stored width
const int Hint_Margin = 16;             // Pixels around the text of a view without content

//---------------------------------------------------------------------------
// Look of the cells
class GUI_Main_Files_Delegate : public QStyledItemDelegate
{
public:
    explicit GUI_Main_Files_Delegate(QObject* Parent) : QStyledItemDelegate(Parent) {}

protected:
    void initStyleOption(QStyleOptionViewItem* Option, const QModelIndex& Index) const override
    {
        QStyledItemDelegate::initStyleOption(Option, Index);

        const QVariant Elide = Index.data(Role_Elide);
        if (Elide.isValid())
            Option->textElideMode = (Qt::TextElideMode)Elide.toInt();
        GUI_Main_Files::FocusFrame_Hide(Option);
    }
};

//---------------------------------------------------------------------------
// Count for a text with a plural (a count of files is far under the limit)
static int Count_Get(quint64 Count)
{
    return (int)qMin<quint64>(Count, INT_MAX);
}

//---------------------------------------------------------------------------
static QString Files_Text(quint64 Files)
{
    const int Count = Count_Get(Files);
    return Count == 1 ? GUI_Main_Files::tr("%n file", nullptr, Count) : GUI_Main_Files::tr("%n files", nullptr, Count);
}

//---------------------------------------------------------------------------
// Place in the packages of the track shown by an item, false if the item is not a track
static bool Item_Track_Get(const QTreeWidgetItem* Item, const GUI_Main* Main, size_t& Package, size_t& Track)
{
    if (!Item || Item->type() != Item_Track)
        return false;
    const size_t Package_Pos = (size_t)Item->data(Column_Name, Role_Package).toULongLong();
    const size_t Track_Pos = (size_t)Item->data(Column_Name, Role_Track).toULongLong();
    if (Package_Pos >= Main->Packages.size() || Track_Pos >= Main->Packages[Package_Pos].Tracks.size())
        return false; // The content changed since the last refresh
    Package = Package_Pos;
    Track = Track_Pos;
    return true;
}

//---------------------------------------------------------------------------
// The last operation failed, or an encoding is refused: the status says why
static bool Package_HasError(const gui_package& Package)
{
    return Package.IsError || Package.IsNotEncodable || Package.IsLicenseRefused();
}

//---------------------------------------------------------------------------
// Files of a package: the ones of its tracks and its attachments, or its Matroska files to decode
static quint64 Package_Files(const gui_package& Package)
{
    quint64 Count = (quint64)Package.Attachments.size();
    for (const gui_track& Track : Package.Tracks)
        Count += Track.FileCount;
    if (Package.Kind == gui_package::Kind_Compressed)
        Count += Package.Compressed.size();
    return Count;
}

//---------------------------------------------------------------------------
// Result of the last operation and what is waiting for a save
static QString Package_Status(const gui_package& Package)
{
    const int Modified = Count_Get(Package.Modified_Count());
    if (!Modified)
        return Package.Status;
    const QString Text = Modified == 1 ? GUI_Main_Files::tr("%n modified field not saved", nullptr, Modified) : GUI_Main_Files::tr("%n modified fields not saved", nullptr, Modified);
    return Package.Status.isEmpty() ? Text : Package.Status + QLatin1String("; ") + Text;
}

//---------------------------------------------------------------------------
// What a quick analysis did not read
static QString Partial_Text()
{
    return GUI_Main_Files::tr("Only the first and the last files were read, Actions > Analyze again reads all of them");
}

//---------------------------------------------------------------------------
// The status in full (its cell may be too narrow for it), then the messages of the last operation if they say more
static QString Package_Status_Details(const gui_package& Package)
{
    QString Status = Package_Status(Package);
    if (!Package_HasError(Package) && Package.Encoded_FileName.isEmpty()
     && std::any_of(Package.Tracks.begin(), Package.Tracks.end(), [](const gui_track& Track) { return Track.IsMetadataPartial; }))
        Status += QLatin1Char('\n') + Partial_Text(); // The other files may have issues; an encoding reads all of them
    const QString Messages = Package.Messages.trimmed();
    if (Messages.isEmpty() || Messages == Package.Status.trimmed())
        return Status;
    if (!Package.Status.trimmed().isEmpty() && Messages.startsWith(Package.Status.trimmed()) && !Package.Modified_Count())
        return Messages; // The status is the first message
    return Status + QLatin1Char('\n') + Messages;
}

//---------------------------------------------------------------------------
// What is known about a Matroska file to decode: in one line, and in full for its tool tip
static void Compressed_Status(const gui_compressed& Compressed, const QString& Name, QString& Text, QString& Details)
{
    if (!Compressed.HasReversibilityData)
    {
        Text = GUI_Main_Files::tr("%1: not created by RAWcooked, it can not be decoded to the original files").arg(Name);
        Details = GUI_Main_Files::tr("No reversibility data found: the file was not created by RAWcooked, it can not be decoded to the original files.");
        return;
    }
    const QString Creator = Compressed.LibraryNameVersion.isEmpty() ? QStringLiteral("RAWcooked") : Compressed.LibraryNameVersion;
    QStringList Texts, Lines;
    Texts += (Compressed.HasHashes ? GUI_Main_Files::tr("%1: created by %2, with the hashes of the original files") : GUI_Main_Files::tr("%1: created by %2, without the hashes of the original files")).arg(Name, Creator);
    Lines += GUI_Main_Files::tr("Reversibility data created by %1: the file can be decoded to the original files.").arg(Creator);
    Lines += Compressed.HasHashes ? GUI_Main_Files::tr("Hashes of the original files present: Actions > Check compares the decoded files with them.")
                                  : GUI_Main_Files::tr("No hashes of the original files: with Actions > Check only the decoding is checked, Actions > Check against the original files... compares the decoded files with them.");
    if (Compressed.HashFiles_Count)
    {
        const int Count = Count_Get(Compressed.HashFiles_Count);
        Texts += Count == 1 ? GUI_Main_Files::tr("%n hash file in the attachments", nullptr, Count) : GUI_Main_Files::tr("%n hash files in the attachments", nullptr, Count);
        Lines += Count == 1 ? GUI_Main_Files::tr("%n hash file in the attachments (used by the conformance check).", nullptr, Count)
                            : GUI_Main_Files::tr("%n hash files in the attachments (used by the conformance check).", nullptr, Count);
    }
    switch (Compressed.Checked)
    {
        case gui_compressed::Checked_Range:
            Texts += GUI_Main_Files::tr("a range of the files checked");
            Lines += GUI_Main_Files::tr("Last operation: only a range of the files was checked, no issue detected.");
            break;
        case gui_compressed::Checked_Decoding:
            Texts += GUI_Main_Files::tr("decoding checked");
            Lines += GUI_Main_Files::tr("Last operation: the decoding was checked, no issue detected.");
            break;
        case gui_compressed::Checked_Reversibility:
            Texts += GUI_Main_Files::tr("reversibility checked");
            Lines += GUI_Main_Files::tr("Last operation: the reversibility was checked, no issue detected.");
            break;
        default:;
    }
    if (!Compressed.OutputDirectory.isEmpty())
    {
        Texts += GUI_Main_Files::tr("decoded to %1").arg(Compressed.OutputDirectory);
        Lines += GUI_Main_Files::tr("Last operation: files decoded to %1").arg(Compressed.OutputDirectory);
    }
    Text = Texts.join(QLatin1String("; "));
    Details = Lines.join(QLatin1Char('\n'));
}

//---------------------------------------------------------------------------
// Size of the files of a package or of a track, empty if not known
static QString Size_Shown(quint64 Size, bool IsEstimated)
{
    if (!Size)
        return QString();
    return (IsEstimated ? QStringLiteral("~") : QString()) + GUI_Summary::Size_Text(Size);
}

//---------------------------------------------------------------------------
static QString Size_Details(quint64 Size, bool IsEstimated)
{
    const QString Text = GUI_Main_Files::tr("%1 bytes").arg(QLocale().toString((qulonglong)Size));
    return IsEstimated ? GUI_Main_Files::tr("about %1 (only the first and the last files were read)").arg(Text) : Text;
}

//---------------------------------------------------------------------------
// HH:MM:SS.mmm, empty if not known
static QString Track_Duration(double Seconds)
{
    if (!(Seconds > 0) || Seconds >= 360000000) // Also if not a number
        return QString();
    const quint64 Milliseconds = (quint64)(Seconds * 1000 + 0.5);
    return QStringLiteral("%1:%2:%3.%4")
        .arg(Milliseconds / 3600000, 2, 10, QLatin1Char('0'))
        .arg(Milliseconds / 60000 % 60, 2, 10, QLatin1Char('0'))
        .arg(Milliseconds / 1000 % 60, 2, 10, QLatin1Char('0'))
        .arg(Milliseconds % 1000, 3, 10, QLatin1Char('0'));
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Main_Files::GUI_Main_Files(GUI_Main* Main_)
    : QTreeWidget(Main_)
    , Main(Main_)
    , Icon_Directory(style()->standardIcon(QStyle::SP_DirIcon))
    , Icon_File(style()->standardIcon(QStyle::SP_FileIcon))
    , Columns_User(Column_Max, false)
{
    // Configuration
    setColumnCount(Column_Max);
    setHeaderLabels(QStringList() << tr("Name") << tr("Type") << tr("Files") << tr("Size") << tr("Frame size") << tr("Frame rate") << tr("Duration") << tr("Status"));
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setAlternatingRowColors(true);
    setUniformRowHeights(true);
    setSortingEnabled(false);
    setItemDelegate(new GUI_Main_Files_Delegate(this));
    header()->setSectionsMovable(false);
    header()->setStretchLastSection(true); // The status, which may be long
    header()->setSectionsClickable(true); // The packages are sorted by the view: their content stays in its order
    connect(header(), &QHeaderView::sectionClicked, this, &GUI_Main_Files::Sort_Clicked);

    connect(this, &QTreeWidget::itemSelectionChanged, this, [this]()
    {
        if (!Refreshing)
            Q_EMIT Selection_Changed();
    });
    connect(this, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* Item, int)
    {
        size_t Package, Track;
        if (Item_Track_Get(Item, Main, Package, Track))
            Q_EMIT Track_Activated(Package, Track);
    });
    connect(this, &QTreeWidget::itemExpanded, this, [this]()
    {
        if (Refreshing)
            return;
        Columns_Measure(); // More content is shown
        Columns_Fit();
    });
    connect(header(), &QHeaderView::sectionResized, this, [this](int Column)
    {
        if (!Columns_Fitting && !Columns_Wanted.empty() && Column >= 0 && Column < Column_Status && isVisible())
            Columns_User[Column] = true; // A width set by the user, for the content which is shown
    });
}

//***************************************************************************
// Content
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Files::Refresh()
{
    // What the user selected is found again after the rebuild, the order and the filter may be other ones
    struct place
    {
        quint64                 Id; // Of the package
        int                     Child; // -1 for the package itself
    };
    const auto Id_Get = [](const QTreeWidgetItem* Item) { return (quint64)Item->data(Column_Name, Role_Id).toULongLong(); };
    const auto Place_Get = [&Id_Get](QTreeWidgetItem* Item)
    {
        QTreeWidgetItem* Parent = Item->parent();
        return Parent ? place{ Id_Get(Parent), Parent->indexOfChild(Item) } : place{ Id_Get(Item), -1 };
    };
    QHash<quint64, QTreeWidgetItem*> Items;
    const auto Place_Item = [&Items](const place& Place)
    {
        QTreeWidgetItem* Item = Items.value(Place.Id);
        if (Item && Place.Child >= 0 && Place.Child < Item->childCount())
            Item = Item->child(Place.Child); // Else the package: its content is not the same
        return Item;
    };
    const std::vector<size_t> Selection_Before = Selection();
    std::vector<place> Selected;
    const QList<QTreeWidgetItem*> Selected_Items = selectedItems();
    for (QTreeWidgetItem* Item : Selected_Items)
        Selected.push_back(Place_Get(Item));
    const place Current = currentItem() ? Place_Get(currentItem()) : place{ 0, -1 };
    const int Current_Column = currentColumn();
    for (int i = 0; i < topLevelItemCount(); i++)
    {
        if (topLevelItem(i)->isExpanded())
            Collapsed.remove(Id_Get(topLevelItem(i)));
        else
            Collapsed.insert(Id_Get(topLevelItem(i)));
    }
    const int Scroll = verticalScrollBar()->value();

    // Rebuild
    Refreshing = true;
    setUpdatesEnabled(false);
    clear();
    std::vector<size_t> List = Shown();
    Sort(List);
    for (const size_t i : List)
    {
        QTreeWidgetItem* Item = Package_Add(i);
        Items.insert(Main->Packages[i].Id, Item);
        Item->setExpanded(!Collapsed.contains(Main->Packages[i].Id));
        Encoding_Set(Item, i);
    }
    if (Filter_Bar)
        Filter_Bar->setVisible(Main->Packages.size() > 1 || Filter_IsActive() || (Filter_IsWanted && !Main->Packages.empty()));

    // Back to what the user selected
    if (QTreeWidgetItem* Item = Place_Item(Current))
        setCurrentItem(Item, Current_Column < 0 ? 0 : Current_Column, QItemSelectionModel::NoUpdate);
    for (const place& Place : Selected)
        if (QTreeWidgetItem* Item = Place_Item(Place))
            Item->setSelected(true);
    doItemsLayout(); // The range of the scroll bar is the one of the new content
    verticalScrollBar()->setValue(Scroll);
    setUpdatesEnabled(true);
    Refreshing = false;

    Columns_Measure();
    Columns_Fit();

    if (Selection() != Selection_Before)
        Q_EMIT Selection_Changed();
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Encoding_Set(QTreeWidgetItem* Item, size_t Pos)
{
    GUI_Main::encoding_view View;
    files_encoding* Widget = static_cast<files_encoding*>(itemWidget(Item, Column_Status));
    if (!Main->Encoding_View(Pos, View))
    {
        if (Widget)
            removeItemWidget(Item, Column_Status);
        return;
    }
    if (!Widget)
    {
        Widget = new files_encoding(Main, Main->Packages[Pos].Id, this);
        Item->setSizeHint(Column_Status, QSize(0, Widget->sizeHint().height()));
        Item->setText(Column_Status, QString()); // Under the widget
        setItemWidget(Item, Column_Status, Widget);
    }
    Widget->Set(View);
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Encodings_Update()
{
    for (int i = 0; i < topLevelItemCount(); i++)
    {
        QTreeWidgetItem* Item = topLevelItem(i);
        const size_t Pos = (size_t)Item->data(Column_Name, Role_Package).toULongLong();
        if (Pos < Main->Packages.size())
            Encoding_Set(Item, Pos);
    }
}

//---------------------------------------------------------------------------
// Items of a package and of its content, at the end of the list
QTreeWidgetItem* GUI_Main_Files::Package_Add(size_t Pos)
{
    const gui_package& Package = Main->Packages[Pos];
    const QBrush Error(Color_Error(palette()));
    const QBrush Warning(Color_Warning(palette()));

    // Package
    QTreeWidgetItem* Item = new QTreeWidgetItem(Item_Package);
    Item->setData(Column_Name, Role_Package, (qulonglong)Pos);
    Item->setData(Column_Name, Role_Id, (qulonglong)Package.Id);
    Item->setData(Column_Name, Role_Elide, (int)Qt::ElideMiddle);
    Item->setText(Column_Name, Package.Name());
    Item->setToolTip(Column_Name, ToolTip_Text(Package.Inputs.mid(0, ToolTip_Lines_Max + 1).join(QLatin1Char('\n')))); // There may be many files
    Item->setIcon(Column_Name, Package.IsDirectory ? Icon_Directory : Icon_File);
    if (Package.Kind == gui_package::Kind_Compressed)
        Item->setText(Column_Type, Package.Inputs.size() > 1 ? tr("Matroska files") : tr("Matroska file"));
    else if (Package.IsDirectory)
        Item->setText(Column_Type, tr("Directory"));
    else
        Item->setText(Column_Type, Package.Inputs.size() > 1 ? tr("Files") : tr("File"));
    if (const quint64 Files = Package_Files(Package))
        Item->setText(Column_Files, Files_Text(Files));
    bool IsEstimated;
    if (const quint64 Size = Package.FileSize(&IsEstimated))
    {
        QString Text = Size_Shown(Size, IsEstimated);
        QString Details = (Package.Kind == gui_package::Kind_Compressed ? tr("Matroska files: %1") : tr("Original files: %1")).arg(Size_Details(Size, IsEstimated));
        quint64 Decoded = 0;
        for (const gui_compressed& Compressed : Package.Compressed)
            Decoded += Compressed.DecodedSize;
        if (Package.Kind == gui_package::Kind_Compressed && Decoded)
            Details += QLatin1Char('\n') + tr("Decoded files: %1").arg(Size_Details(Decoded, false));
        if (Package.Encoded_Size)
        {
            const QString Percent = GUI_Summary::Percent_Text(Size, Package.Encoded_Size);
            Text += QLatin1Char(' ') + QChar(0x2192) + QLatin1Char(' ') + GUI_Summary::Size_Text(Package.Encoded_Size) + QStringLiteral(" (") + Percent + QLatin1Char(')');
            Details += QLatin1Char('\n') + tr("Matroska file: %1, %2 of the original files").arg(Size_Details(Package.Encoded_Size, false), Percent) + QLatin1Char('\n') + Package.Encoded_FileName;
        }
        Item->setText(Column_Size, Text);
        Item->setToolTip(Column_Size, ToolTip_Text(Details));
    }
    Item->setText(Column_Status, Package_Status(Package));
    Item->setToolTip(Column_Status, ToolTip_Text(Package_Status_Details(Package)));
    if (Package_HasError(Package))
        Item->setForeground(Column_Status, Error);
    else if (Package.HasWarnings)
        Item->setForeground(Column_Status, Warning);

    // Tracks
    for (size_t j = 0; j < Package.Tracks.size(); j++)
    {
        const gui_track& Track = Package.Tracks[j];
        QTreeWidgetItem* Child = new QTreeWidgetItem(Item, Item_Track);
        Child->setData(Column_Name, Role_Package, (qulonglong)Pos);
        Child->setData(Column_Name, Role_Track, (qulonglong)j);
        Child->setData(Column_Name, Role_Elide, (int)Qt::ElideLeft); // Tracks of a package often differ by the directory nearest to their files
        Child->setText(Column_Name, Track.Name);
        QString Tip = Track.FileName;
        if (!Track.Fields.empty())
            Tip += QLatin1Char('\n') + tr("Double-click to see the metadata");
        if (Track.IsMetadataPartial)
            Tip += QLatin1Char('\n') + Partial_Text();
        Child->setToolTip(Column_Name, ToolTip_Text(Tip));
        Child->setText(Column_Type, Track.Flavor);
        Child->setToolTip(Column_Type, ToolTip_Text(Track.Flavor));
        Child->setText(Column_Files, Track_Files(Track));
        Child->setToolTip(Column_Files, ToolTip_Text(Track_Files(Track)));
        Child->setText(Column_Size, Size_Shown(Track.FileSize, Track.FileSize_IsEstimated));
        if (Track.FileSize)
            Child->setToolTip(Column_Size, ToolTip_Text(Size_Details(Track.FileSize, Track.FileSize_IsEstimated)));
        if (Track.Width && Track.Height)
            Child->setText(Column_FrameSize, QStringLiteral("%1x%2").arg(Track.Width).arg(Track.Height));
        Child->setText(Column_FrameRate, Track.FrameRate);
        Child->setText(Column_Duration, Track_Duration(Track.Duration));
        QStringList Texts, Details;
        if (Track.IsNotLicensed)
        {
            // Refused by an encoding, unless the library does not apply the license
            Texts += Package.IsLicenseIgnored ? tr("Not in the license (ignored for the moment)") : tr("Not in the license");
            Details += (Package.IsLicenseIgnored ? tr("%1 is not in the current license. The license is ignored for the moment: the track is encoded.")
                                                 : tr("%1 is not in the current license: the package can not be encoded.")).arg(Track.Flavor);
            Details += tr("Options > License... shows the license and takes a key. Contact info@mediaarea.net for a quote or a temporary key.");
            if (!Package.IsLicenseIgnored)
                Child->setForeground(Column_Status, Error);
        }
        if (Track.NeedsCheck)
        {
            Texts += tr("Full check needed");
            Details += tr("%1 is encoded only with the full check of reversibility after the encoding (preference %2).").arg(Track.Flavor, GUI_Options::Where(QStringLiteral("Check")));
        }
        if (!Track.IsMetadataComplete)
        {
            Texts += tr("The metadata of some files could not be read");
            Details += Texts.last();
            if (!Track.IsNotLicensed || Package.IsLicenseIgnored)
                Child->setForeground(Column_Status, Warning); // Else the one of the error stays
        }
        if (Track.IsLeftover)
        {
            // Not a file of the content: it is shown, never edited
            Texts += Leftover_Text();
            Details += Leftover_Details(Track.FileName);
            Child->setForeground(Column_Status, Warning);
        }
        Child->setText(Column_Status, Texts.join(QLatin1String("; ")));
        Child->setToolTip(Column_Status, ToolTip_Text(Details.join(QLatin1Char('\n'))));
    }

    // Attachments
    for (const QString& Attachment : Package.Attachments)
    {
        QTreeWidgetItem* Child = new QTreeWidgetItem(Item, Item_Attachment);
        Child->setData(Column_Name, Role_Package, (qulonglong)Pos);
        Child->setData(Column_Name, Role_Elide, (int)Qt::ElideLeft);
        Child->setText(Column_Name, Attachment);
        Child->setToolTip(Column_Name, ToolTip_Text(Attachment));
        Child->setText(Column_Type, tr("Attachment"));
        if (GUI_Job::Leftover(Attachment) != GUI_Job::Leftover_No)
        {
            Child->setText(Column_Status, Leftover_Text());
            Child->setToolTip(Column_Status, ToolTip_Text(Leftover_Details(Attachment)));
            Child->setForeground(Column_Status, Warning);
        }
    }

    // Matroska files
    QList<QTreeWidgetItem*> Sentences;
    for (const gui_compressed& Compressed : Package.Compressed)
    {
        QTreeWidgetItem* Child = new QTreeWidgetItem(Item, Item_Compressed);
        Child->setData(Column_Name, Role_Package, (qulonglong)Pos);
        const QString Name = Compressed.Name.isEmpty() ? Compressed.FileName : Compressed.Name;
        if (Package.Kind == gui_package::Kind_Uncompressed)
        {
            // Among content to encode: an encoding of the package leaves it out
            Child->setData(Column_Name, Role_Elide, (int)Qt::ElideLeft);
            Child->setText(Column_Name, Name);
            Child->setToolTip(Column_Name, ToolTip_Text(Compressed.FileName));
            Child->setText(Column_Type, tr("Matroska file"));
            Child->setText(Column_Size, Size_Shown(Compressed.FileSize, false));
            if (Compressed.FileSize)
                Child->setToolTip(Column_Size, ToolTip_Text(Size_Details(Compressed.FileSize, false)));
            Child->setText(Column_Status, tr("Not encoded with the package"));
            Child->setToolTip(Column_Status, ToolTip_Text(tr("A Matroska file is not encoded: it will not be in the Matroska file of the package.\nOpened alone, it can be checked and decoded.")));
            Child->setForeground(Column_Status, Warning);
            continue;
        }

        // Content to decode: what is known about it
        QString Text, Details;
        Compressed_Status(Compressed, Name, Text, Details);
        Child->setText(Column_Name, Text);
        Child->setToolTip(Column_Name, ToolTip_Text(Compressed.FileName + QLatin1Char('\n') + Details));
        if (!Compressed.HasReversibilityData)
            Child->setForeground(Column_Name, Error);
        Sentences.append(Child);
    }

    addTopLevelItem(Item);
    for (QTreeWidgetItem* Child : Sentences)
        Child->setFirstColumnSpanned(true); // Not a name: it takes the whole line
    return Item;
}

//***************************************************************************
// Filter
//***************************************************************************

//---------------------------------------------------------------------------
QWidget* GUI_Main_Files::Page_Create(QWidget* Parent)
{
    QWidget* Page = new QWidget(Parent);
    QVBoxLayout* Layout = new QVBoxLayout(Page);
    Layout->setContentsMargins(0, 0, 0, 0);
    Layout->setSpacing(0);

    const int Unit = fontMetrics().height();
    Filter_Bar = new QWidget(Page);
    QHBoxLayout* Bar = new QHBoxLayout(Filter_Bar);
    Bar->setContentsMargins(Unit / 4, Unit / 4, Unit / 4, Unit / 4);
    QLabel* Label = new QLabel(tr("Filter:"), Filter_Bar);
    Bar->addWidget(Label);
    Filter_Text = new QLineEdit(Filter_Bar);
    Filter_Text->setPlaceholderText(tr("Part of a name or of a path"));
    Filter_Text->setAccessibleName(tr("Filter on the name of the packages"));
    Filter_Text->setClearButtonEnabled(true);
    Filter_Text->setAcceptDrops(false); // The files dropped there are opened too
    Filter_Text->setMaximumWidth(24 * Unit);
    Bar->addWidget(Filter_Text, 1);
    Filter_State = new QComboBox(Filter_Bar);
    Filter_State->setAccessibleName(tr("Filter on the state of the packages"));
    static const char* const States[State_Max] =
    {
        QT_TR_NOOP("All the packages"),
        QT_TR_NOOP("To encode"),
        QT_TR_NOOP("Running or waiting"),
        QT_TR_NOOP("Encoded"),
        QT_TR_NOOP("With errors"),
        QT_TR_NOOP("With warnings"),
        QT_TR_NOOP("With modified metadata"),
        QT_TR_NOOP("Matroska files"),
    };
    for (const char* const State : States)
        Filter_State->addItem(tr(State));
    Bar->addWidget(Filter_State);
    Bar->addStretch(1);
    Layout->addWidget(Filter_Bar);
    Layout->addWidget(this, 1);
    Page->setFocusProxy(this);

    connect(Filter_Text, &QLineEdit::textChanged, this, [this]() { Filter_Changed(); });
    connect(Filter_Text, &QLineEdit::returnPressed, this, [this]() { setFocus(); });
    connect(Filter_State, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { Filter_Changed(); });
    Filter_Text->installEventFilter(this);
    return Page;
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Filter_Show()
{
    Filter_IsWanted = true;
    Filter_Bar->setVisible(!Main->Packages.empty());
    Filter_Text->setFocus();
    Filter_Text->selectAll();
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Filter_Clear()
{
    if (!Filter_IsActive())
        return;
    {
        const QSignalBlocker Text_Blocker(Filter_Text); // Once for both
        const QSignalBlocker State_Blocker(Filter_State);
        Filter_Text->clear();
        Filter_State->setCurrentIndex(State_All);
    }
    Filter_Changed();
}

//---------------------------------------------------------------------------
bool GUI_Main_Files::Filter_IsActive() const
{
    return Filter_Text && (!Filter_Text->text().trimmed().isEmpty() || Filter_State->currentIndex() > State_All);
}

//---------------------------------------------------------------------------
bool GUI_Main_Files::Filter_Match(size_t Pos) const
{
    const gui_package& Package = Main->Packages[Pos];
    const bool IsRunning = Main->IsEncoding(Pos) || Main->IsSaving(Pos) || Main->IsAnalyzing(Pos);
    switch (Filter_State->currentIndex())
    {
        case State_ToEncode     : if (IsRunning || !GUI_Main::IsEncodable(Package) || Package.IsLicenseRefused() || !Package.Encoded_FileName.isEmpty()) return false; break;
        case State_Queue        : if (!IsRunning) return false; break;
        case State_Encoded      : if (IsRunning || Package.Encoded_FileName.isEmpty()) return false; break;
        case State_Errors       : if (!Package_HasError(Package)) return false; break;
        case State_Warnings     : if (!Package.HasWarnings) return false; break;
        case State_Modified     : if (!Package.IsModified()) return false; break;
        case State_Compressed   : if (Package.Kind != gui_package::Kind_Compressed) return false; break;
        default                 : ;
    }
    const QString Text = Filter_Text->text().trimmed();
    return Text.isEmpty() || Package.Name().contains(Text, Qt::CaseInsensitive)
        || std::any_of(Package.Inputs.begin(), Package.Inputs.end(), [&Text](const QString& Input) { return Input.contains(Text, Qt::CaseInsensitive); });
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Filter_Changed()
{
    Refresh();
    Q_EMIT Selection_Changed(); // An action without selection is for the packages which are shown
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main_Files::Shown() const
{
    const bool IsAll = !Filter_IsActive();
    std::vector<size_t> List;
    for (size_t i = 0; i < Main->Packages.size(); i++)
        if (IsAll || Filter_Match(i))
            List.push_back(i);
    return List;
}

//***************************************************************************
// Order
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Files::Sort_Clicked(int Column)
{
    if (Column != Sort_Column)
    {
        Sort_Column = Column;
        Sort_Order = Qt::AscendingOrder;
    }
    else if (Sort_Order == Qt::AscendingOrder)
        Sort_Order = Qt::DescendingOrder;
    else
        Sort_Column = -1;
    Sort_Show();
    Refresh();
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Sort_Show()
{
    header()->setSortIndicatorShown(Sort_Column >= 0);
    if (Sort_Column >= 0)
        header()->setSortIndicator(Sort_Column, Sort_Order);
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Sort(std::vector<size_t>& List) const
{
    if (Sort_Column < 0)
        return;

    // What the packages are compared with; the ones without it are at the end in both orders
    struct key
    {
        size_t                  Pos;
        bool                    IsKnown;
        double                  Number;
        QString                 Text;
    };
    std::vector<key> Keys;
    Keys.reserve(List.size());
    for (const size_t Pos : List)
    {
        const gui_package& Package = Main->Packages[Pos];
        key Key{ Pos, true, 0, QString() };
        switch (Sort_Column)
        {
            case Column_Name        : Key.Text = Package.Name(); break;
            case Column_Type        : Key.Number = Package.Kind == gui_package::Kind_Compressed ? 2 : (Package.IsDirectory ? 0 : 1);
                                      if (!Package.Tracks.empty())
                                          Key.Text = Package.Tracks.front().Flavor;
                                      break;
            case Column_Files       : Key.Number = (double)Package_Files(Package);
                                      Key.IsKnown = Key.Number > 0;
                                      break;
            case Column_Size        : Key.Number = (double)Package.FileSize(); Key.IsKnown = Key.Number > 0; break;
            case Column_FrameSize   : for (const gui_track& Track : Package.Tracks)
                                          Key.Number = qMax(Key.Number, (double)Track.Width * (double)Track.Height);
                                      Key.IsKnown = Key.Number > 0;
                                      break;
            case Column_FrameRate   : for (const gui_track& Track : Package.Tracks)
                                          if (!(Key.Number > 0))
                                              Key.Number = Track.FrameRate.section(QLatin1Char(' '), 0, 0).toDouble();
                                      Key.IsKnown = Key.Number > 0;
                                      break;
            case Column_Duration    : for (const gui_track& Track : Package.Tracks)
                                          Key.Number = qMax(Key.Number, Track.Duration);
                                      Key.IsKnown = Key.Number > 0;
                                      break;
            default                 : // What needs the user first
                                      Key.Number = Package_HasError(Package) ? 0 : (Package.HasWarnings ? 1 : (Package.IsModified() ? 2 : (Main->IsEncoding(Pos) || Main->IsSaving(Pos) || Main->IsAnalyzing(Pos) ? 3 : 4)));
                                      Key.Text = Package.Status;
        }
        Keys.push_back(Key);
    }
    QCollator Collator(QLocale().language() == QLocale::C ? QLocale(QLocale::English) : QLocale()); // Without language the numbers would not be compared as such
    Collator.setNumericMode(true); // reel2 before reel10
    Collator.setCaseSensitivity(Qt::CaseInsensitive);
    const bool IsDescending = Sort_Order == Qt::DescendingOrder;
    std::stable_sort(Keys.begin(), Keys.end(), [&Collator, IsDescending](const key& Left, const key& Right)
    {
        if (Left.IsKnown != Right.IsKnown)
            return Left.IsKnown;
        const key& First = IsDescending ? Right : Left;
        const key& Second = IsDescending ? Left : Right;
        if (First.Number != Second.Number)
            return First.Number < Second.Number;
        return Collator.compare(First.Text, Second.Text) < 0;
    });
    for (size_t i = 0; i < Keys.size(); i++)
        List[i] = Keys[i].Pos;
}

//***************************************************************************
// Selection
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Files::Package_Show(quint64 Id)
{
    const auto Find = [this, Id]() -> QTreeWidgetItem*
    {
        for (int i = 0; i < topLevelItemCount(); i++)
            if (topLevelItem(i)->data(Column_Name, Role_Id).toULongLong() == Id)
                return topLevelItem(i);
        return nullptr;
    };
    QTreeWidgetItem* Item = Find();
    if (!Item)
    {
        Filter_Clear();
        Item = Find();
    }
    if (!Item)
        return;
    setCurrentItem(Item, Column_Name, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    scrollToItem(Item);
    setFocus();
}

//---------------------------------------------------------------------------
std::vector<size_t> GUI_Main_Files::Selection() const
{
    std::vector<size_t> List;
    for (int i = 0; i < topLevelItemCount(); i++)
    {
        const QTreeWidgetItem* Item = topLevelItem(i);
        bool IsSelected = Item->isSelected();
        for (int j = 0; !IsSelected && j < Item->childCount(); j++)
            IsSelected = Item->child(j)->isSelected();
        const size_t Package = (size_t)Item->data(Column_Name, Role_Package).toULongLong();
        if (IsSelected && Package < Main->Packages.size()) // Not if packages were removed since the last refresh
            List.push_back(Package);
    }
    std::sort(List.begin(), List.end()); // The packages may be shown in another order
    return List;
}

//***************************************************************************
// Look which the views share
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_Main_Files::Track_Files(const gui_track& Track)
{
    if (!Track.FileCount)
        return QString();
    QString Text = Files_Text(Track.FileCount);
    if (!Track.Numbers.isEmpty())
        Text += QLatin1String(" (") + Track.Numbers + QLatin1Char(')');
    return Text;
}

//---------------------------------------------------------------------------
QString GUI_Main_Files::Leftover_Text()
{
    return tr("Temporary or backup file left by an edit, not edited"); // As the library says it
}

//---------------------------------------------------------------------------
QString GUI_Main_Files::Leftover_Details(const QString& FileName)
{
    // The file it was created for has the same name without the suffix
    QString Text;
    switch (GUI_Job::Leftover(FileName))
    {
        case GUI_Job::Leftover_Temp     : Text = tr("Temporary file of an edit which was interrupted: the file with the same name without .rawcooked.tmp was not changed.\nDelete this temporary file, then Actions > Analyze again."); break;
        case GUI_Job::Leftover_Original : Text = tr("Content, before its rewrite by an edit, of the file with the same name without .rawcooked.orig.\nIf that file is complete (no error about it), delete this backup; if that file is half written, copy this backup over it, then delete this backup. Then Actions > Analyze again."); break;
        case GUI_Job::Leftover_Backup   : Text = tr("File with the same name without .rawcooked.bak as it was before an edit replaced it.\nIf that file is there, delete this backup; if that file is missing, give its name to this backup. Then Actions > Analyze again."); break;
        default                         : return QString();
    }
    return Leftover_Text() + QLatin1String(".\n") + Text + QLatin1Char('\n') + tr("A file with such a name is never edited; it is encoded with the other files of the package.");
}

//---------------------------------------------------------------------------
QColor GUI_Main_Files::Color_Error(const QPalette& Palette)
{
    return Palette.color(QPalette::Base).lightness() < 128 ? QColor(255, 110, 110) : QColor(200, 0, 0);
}

//---------------------------------------------------------------------------
QColor GUI_Main_Files::Color_Warning(const QPalette& Palette)
{
    return Palette.color(QPalette::Base).lightness() < 128 ? QColor(255, 180, 80) : QColor(152, 96, 0);
}

//---------------------------------------------------------------------------
QString GUI_Main_Files::ToolTip_Limit(const QString& Text)
{
    QString Shown = Text.left(ToolTip_Size_Max);
    if (!Shown.isEmpty() && Shown.at(Shown.size() - 1).isHighSurrogate())
        Shown.chop(1); // Not the half of a character
    QStringList Lines = Shown.remove(QLatin1Char('\r')).split(QLatin1Char('\n'));
    const bool IsCut = Text.size() > ToolTip_Size_Max || Lines.size() > ToolTip_Lines_Max;
    if (Lines.size() > ToolTip_Lines_Max)
        Lines.erase(Lines.begin() + ToolTip_Lines_Max, Lines.end());
    if (IsCut)
        Lines += QStringLiteral("...");
    return Lines.join(QLatin1Char('\n'));
}

//---------------------------------------------------------------------------
QString GUI_Main_Files::ToolTip_Text(const QString& Text)
{
    QString Shown = Text;
    while (!Shown.isEmpty() && Shown.at(Shown.size() - 1).isSpace())
        Shown.chop(1);
    if (Shown.isEmpty())
        return QString();
    return QStringLiteral("<p style='white-space:pre-wrap'>") + ToolTip_Limit(Shown).toHtmlEscaped() + QStringLiteral("</p>");
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Hint_Paint(QAbstractScrollArea* View, const QString& Text)
{
    QPainter Painter(View->viewport());
    QFont Font = View->font();
    if (Font.pointSizeF() > 0)
        Font.setPointSizeF(Font.pointSizeF() * 1.25);
    Painter.setFont(Font);
    Painter.setPen(View->palette().color(QPalette::PlaceholderText));
    Painter.drawText(View->viewport()->rect().adjusted(Hint_Margin, Hint_Margin, -Hint_Margin, -Hint_Margin), Qt::AlignCenter | Qt::TextWordWrap, Text);
}

//---------------------------------------------------------------------------
void GUI_Main_Files::FocusFrame_Hide(QStyleOptionViewItem* Option)
{
    if (!(Option->state & QStyle::State_KeyboardFocusChange))
        Option->state &= ~QStyle::State_HasFocus;
}

//***************************************************************************
// Events
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Files::changeEvent(QEvent* Event)
{
    QTreeWidget::changeEvent(Event);

    // The colors of the texts are chosen for the background: again for the one of a new theme
    if (Event->type() == QEvent::PaletteChange && topLevelItemCount())
        Refresh();
}

//---------------------------------------------------------------------------
void GUI_Main_Files::contextMenuEvent(QContextMenuEvent* Event)
{
    // The menu is about the selection, as the actions: a line which is not selected is selected first.
    // From the keyboard: for the current line, or else a selected one, the mouse may be anywhere
    Event->accept();
    const bool IsMouse = Event->reason() == QContextMenuEvent::Mouse;
    QTreeWidgetItem* Item = IsMouse ? itemAt(Event->pos()) : currentItem();
    if (!IsMouse && !(Item && Item->isSelected()) && !selectedItems().isEmpty())
        Item = selectedItems().first();
    if (!Item)
        return;
    if (!Item->isSelected())
        setCurrentItem(Item, Column_Name, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QPoint Position = Event->globalPos();
    if (!IsMouse)
    {
        if (Item->parent() && !Item->parent()->isExpanded())
            Item = Item->parent();
        scrollToItem(Item);
        Position = viewport()->mapToGlobal(visualItemRect(Item).center());
    }

    // The buttons of the operation of the package, which is known by its Id: the view may be filled again meanwhile
    QMenu Menu(this);
    std::vector<std::unique_ptr<QAction>> Actions;
    const auto Add = [this, &Menu, &Actions](const QString& Text, const QString& Tip, bool IsEnabled, const QString& Reason, const std::function<void()>& Do)
    {
        QAction* Action = new QAction(Text, Main); // The status tips are for the window
        Actions.emplace_back(Action);
        Action->setEnabled(IsEnabled);
        Action->setStatusTip(IsEnabled ? Tip : Reason);
        connect(Action, &QAction::triggered, this, Do);
        Menu.addAction(Action);
    };
    const std::vector<size_t> List = Selection();
    GUI_Main::encoding_view View;
    if (List.size() == 1 && Main->Encoding_View(List.front(), View))
    {
        const quint64 Id = Main->Packages[List.front()].Id;
        if (CanPause(View))
        {
            const bool IsPaused = View.IsPaused;
            Add(Pause_Text(View), Pause_Text(View), !View.IsCanceling, Canceling_Text(), [this, Id, IsPaused]() { IsPaused ? Main->Encoding_Resume(Id) : Main->Encoding_Pause(Id); });
        }
        Add(Cancel_Text(View) + (Cancel_IsAsked(View) ? QStringLiteral("...") : QString()), Cancel_Text(View), Cancel_IsEnabled(View), Canceling_Text(), [this, Id]() { Main->Encoding_Cancel(Id); });
        if (CanMove(View))
        {
            Add(Up_Text(), Up_Text(), View.CanUp, tr("It is the first one to start"), [this, Id]() { Main->Encoding_Move(Id, true); });
            Add(Down_Text(), Down_Text(), View.CanDown, tr("It is the last one to start"), [this, Id]() { Main->Encoding_Move(Id, false); });
        }
        Menu.addSeparator();
    }

    Main->Menu_Package_Fill(&Menu);
    Menu.exec(Position);
}

//---------------------------------------------------------------------------
bool GUI_Main_Files::eventFilter(QObject* Object, QEvent* Event)
{
    // Escape in the text of the filter: back to the whole list
    if (Object == Filter_Text && Event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Escape)
    {
        Filter_IsWanted = false;
        Filter_Clear();
        Refresh(); // Also without filter: the bar may have to be hidden
        setFocus();
        return true;
    }
    return QTreeWidget::eventFilter(Object, Event);
}

//---------------------------------------------------------------------------
void GUI_Main_Files::keyPressEvent(QKeyEvent* Event)
{
    if (!(Event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
    {
        switch (Event->key())
        {
            case Qt::Key_Return:
            case Qt::Key_Enter:
            {
                size_t Package, Track;
                if (Item_Track_Get(currentItem(), Main, Package, Track))
                {
                    Event->accept();
                    Q_EMIT Track_Activated(Package, Track);
                    return;
                }
                break;
            }
            case Qt::Key_Delete:
            #if defined(Q_OS_MACOS)
            case Qt::Key_Backspace: // The delete key of the keyboards of this platform
            #endif
                if (!Main->IsBusy() && !Selection().empty())
                {
                    Event->accept();
                    Q_EMIT Close_Requested();
                    return;
                }
                break;
            default:;
        }
    }

    QTreeWidget::keyPressEvent(Event);
}

//---------------------------------------------------------------------------
void GUI_Main_Files::paintEvent(QPaintEvent* Event)
{
    QTreeWidget::paintEvent(Event);

    // Nothing opened: what to do is said where the content will be
    if (!topLevelItemCount() && !Main->Packages.empty())
        Hint_Paint(this, tr("No package matches the filter"));
    else if (!topLevelItemCount())
        Hint_Paint(this, tr("Drop a directory or files here, or use File > Open directory... or Open file(s)..."));
}

//---------------------------------------------------------------------------
void GUI_Main_Files::resizeEvent(QResizeEvent* Event)
{
    QTreeWidget::resizeEvent(Event);

    Columns_Fit();
}

//---------------------------------------------------------------------------
void GUI_Main_Files::showEvent(QShowEvent* Event)
{
    QTreeWidget::showEvent(Event);

    Columns_Fit(); // Content received while the view was hidden, its size was not known
}

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
// Column of the sort (-1 if none), its order, then the width of each column but the last one, 0 if it follows the content
QStringList GUI_Main_Files::Columns_Save() const
{
    QStringList List;
    List << QString::number(Sort_Column) << QString::number((int)Sort_Order);
    for (int i = 0; i < Column_Status; i++)
        List << QString::number(Columns_User[i] ? columnWidth(i) : 0);
    return List;
}

//---------------------------------------------------------------------------
void GUI_Main_Files::Columns_Restore(const QStringList& Stored)
{
    if (Stored.size() != 2 + Column_Status)
        return;
    Sort_Column = qBound(-1, Stored[0].toInt(), Column_Max - 1);
    Sort_Order = Stored[1].toInt() == Qt::DescendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
    Sort_Show();
    for (int i = 0; i < Column_Status; i++)
    {
        const int Width = Stored[2 + i].toInt();
        if (Width > 0)
        {
            setColumnWidth(i, qBound(header()->minimumSectionSize(), Width, Column_Width_Max));
            Columns_User[i] = true;
        }
    }
}

//---------------------------------------------------------------------------
// Width each column needs for its content
void GUI_Main_Files::Columns_Measure()
{
    if (!topLevelItemCount() && !Main->Packages.empty())
        return; // They are hidden by the filter
    const bool HadContent = !Columns_Wanted.empty();
    Columns_Wanted.clear();
    Status_Lines_Wanted = 0;
    if (!topLevelItemCount())
    {
        if (!HadContent)
            return; // The widths of the previous session wait for the content

        // As at the first start: the widths, the ones of the user too, were for a content which is not there any more
        Columns_User.assign(Column_Max, false);
        Columns_Fitting = true;
        for (int i = 0; i < Column_Status; i++)
            setColumnWidth(i, header()->defaultSectionSize());
        Columns_Fitting = false;
        return;
    }
    for (int i = 0; i < Column_Max; i++)
        Columns_Wanted.push_back(qMax(sizeHintForColumn(i), header()->sectionSizeHint(i)) + Column_Margin);

    // The status of a track or of a file is short and has no other place: it is kept whole if the view can
    QSet<QString> Measured; // The same texts come again and again
    for (int i = 0; i < topLevelItemCount(); i++)
    {
        QTreeWidgetItem* Package = topLevelItem(i);
        if (!Package->isExpanded())
            continue;
        for (int j = 0; j < Package->childCount(); j++)
        {
            QTreeWidgetItem* Child = Package->child(j);
            const QString Text = Child->text(Column_Status);
            if (Text.isEmpty() || Measured.contains(Text))
                continue;
            Measured.insert(Text);
            Status_Lines_Wanted = qMax(Status_Lines_Wanted, sizeHintForIndex(indexFromItem(Child, Column_Status)).width() + Column_Margin);
        }
    }
}

//---------------------------------------------------------------------------
// Widths of the columns for the content and the size of the view, but the widths set by the user
void GUI_Main_Files::Columns_Fit()
{
    if (Columns_Fitting || Columns_Wanted.empty() || !isVisible())
        return;

    // The status is the last column, it gets what remains. If the view is too narrow, the names, the status and the other long texts
    // give place in turn. The limits are in heights of a line of text: they follow the font
    const int Unit = fontMetrics().height();
    const int Status_Lines = qMin(Status_Lines_Wanted, 24 * Unit);
    const int Status_Max = qMax(12 * Unit, Status_Lines);   // A long status is cut first: it starts with what matters
    const int Status_Short = qMax(11 * Unit, Status_Lines); // Place of the short texts (e.g. why a track is not encoded)
    const int Status_Min = 6 * Unit;
    const int Name_Min = qBound(10 * Unit, viewport()->width() / 5, 12 * Unit);
    std::vector<int> Widths = Columns_Wanted;
    for (int i = 0; i < Column_Status; i++)
        if (Columns_User[i])
            Widths[i] = columnWidth(i);
    Widths[Column_Status] = qMin(Widths[Column_Status], Status_Max);
    int Missing = -viewport()->width();
    for (const int Width : Widths)
        Missing += Width;
    const auto Give = [&](int Column, int Width_Min)
    {
        if (Missing <= 0 || Columns_User[Column])
            return;
        const int Given = qMin(Missing, qMax(Widths[Column] - Width_Min, 0));
        Widths[Column] -= Given;
        Missing -= Given;
    };
    Give(Column_Name, qMax(Widths[Column_Name] * 7 / 10, Name_Min)); // A part of a name can go without loss: its end says the most
    Give(Column_Status, Status_Short);
    Give(Column_Name, Name_Min);
    Give(Column_Files, Widths[Column_Files] * 2 / 3); // The count of files comes first, the range of the numbers after it says less
    Give(Column_Status, Status_Min);
    const int Long = (Columns_User[Column_Type] ? 0 : Widths[Column_Type]) + (Columns_User[Column_Files] ? 0 : Widths[Column_Files]);
    if (Missing > 0 && Long > 0)
    {
        const int Long_New = qMax(Long - Missing, Long / 2); // Not less: the view scrolls
        for (const int i : { Column_Type, Column_Files })
            if (!Columns_User[i])
                Widths[i] = Widths[i] * Long_New / Long;
    }

    Columns_Fitting = true;
    for (int i = 0; i < Column_Status; i++)
        if (!Columns_User[i])
            setColumnWidth(i, Widths[i]);

    // The status takes what remains but not less than what was kept for it (the view scrolls then): it is its width without the stretch
    header()->setStretchLastSection(false);
    setColumnWidth(Column_Status, Widths[Column_Status]);
    header()->setStretchLastSection(true);
    Columns_Fitting = false;
}
