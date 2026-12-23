/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Summary.h"
#include "GUI/Qt/GUI_History.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include <QAction>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QShortcut>
#include <QSplitter>
#include <QStringList>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
enum
{
    Column_Name,
    Column_Kind,
    Column_Result,
    Column_Original,
    Column_Encoded,
    Column_Percent,
    Column_Duration,
    Column_Date,    // Of the history, shown first
    Column_Max
};

//---------------------------------------------------------------------------
// Names in the files, in the order of gui_summary_item::kind and gui_summary_item::result
static const char* const Kinds_Names[gui_summary_item::Kind_Max] = { "Encode", "Decode", "Check", "Report", "Save" };
static const char* const Results_Names[] = { "Ok", "Canceled", "Failed" };

//---------------------------------------------------------------------------
static int Name_Pos(const char* const* Names, int Count, const QString& Name)
{
    for (int i = 0; i < Count; i++)
        if (Name == QLatin1String(Names[i]))
            return i;
    return 0;
}

//---------------------------------------------------------------------------
static QString Date_Text(const gui_summary_item& Item)
{
    return (Item.Start.isValid() ? Item.Start : Item.End).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

//---------------------------------------------------------------------------
// Names of files are not rich text
static void Warning_Show(QWidget* Parent, const QString& Text)
{
    QMessageBox Box(QMessageBox::Warning, Parent->windowTitle(), Text, QMessageBox::Ok, Parent);
    Box.setTextFormat(Qt::PlainText);
    Box.exec();
}

//***************************************************************************
// gui_summary_item
//***************************************************************************

//---------------------------------------------------------------------------
QString gui_summary_item::Directory() const
{
    if (Kind == Kind_Decode)
        return Output;
    const bool IsInput = Kind == Kind_Check || Kind == Kind_Save;
    const QString FileName = IsInput ? Input : Output;
    if (IsInput && QFileInfo(FileName).isDir())
        return FileName;
    return FileName.isEmpty() ? QString() : QFileInfo(FileName).absolutePath();
}

//---------------------------------------------------------------------------
QJsonObject gui_summary_item::Json() const
{
    // The sizes as text: the numbers of JSON are not precise enough for all of them
    QJsonObject Object;
    Object.insert(QStringLiteral("Kind"), QString::fromLatin1(Kinds_Names[Kind]));
    Object.insert(QStringLiteral("Name"), Name);
    Object.insert(QStringLiteral("Input"), Input);
    Object.insert(QStringLiteral("Output"), Output);
    Object.insert(QStringLiteral("Result"), QString::fromLatin1(Results_Names[Result]));
    Object.insert(QStringLiteral("Status"), Status);
    Object.insert(QStringLiteral("Details"), Details);
    Object.insert(QStringLiteral("Hints"), Hints.join(QLatin1Char('\n')));
    Object.insert(QStringLiteral("Original_Size"), QString::number(Original_Size));
    Object.insert(QStringLiteral("Encoded_Size"), QString::number(Encoded_Size));
    Object.insert(QStringLiteral("Duration"), QString::number(Duration));
    if (!Again.isEmpty())
        Object.insert(QStringLiteral("Again"), Again);
    Object.insert(QStringLiteral("Options"), Options);
    Object.insert(QStringLiteral("Program"), Program);
    Object.insert(QStringLiteral("Start"), Start.toString(Qt::ISODate));
    Object.insert(QStringLiteral("End"), End.toString(Qt::ISODate));
    return Object;
}

//---------------------------------------------------------------------------
gui_summary_item gui_summary_item::Json_From(const QJsonObject& Object)
{
    gui_summary_item Item;
    Item.Kind = (kind)Name_Pos(Kinds_Names, Kind_Max, Object.value(QStringLiteral("Kind")).toString());
    Item.Name = Object.value(QStringLiteral("Name")).toString();
    Item.Input = Object.value(QStringLiteral("Input")).toString();
    Item.Output = Object.value(QStringLiteral("Output")).toString();
    Item.Result = (result)Name_Pos(Results_Names, (int)(sizeof(Results_Names) / sizeof(*Results_Names)), Object.value(QStringLiteral("Result")).toString());
    Item.Status = Object.value(QStringLiteral("Status")).toString();
    Item.Details = Object.value(QStringLiteral("Details")).toString();
    Item.Hints = Object.value(QStringLiteral("Hints")).toString().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    Item.Original_Size = Object.value(QStringLiteral("Original_Size")).toString().toULongLong();
    Item.Encoded_Size = Object.value(QStringLiteral("Encoded_Size")).toString().toULongLong();
    Item.Duration = Object.value(QStringLiteral("Duration")).toString().toLongLong();
    Item.Again = Object.value(QStringLiteral("Again")).toObject();
    Item.Options = Object.value(QStringLiteral("Options")).toString();
    Item.Program = Object.value(QStringLiteral("Program")).toString();
    Item.Start = QDateTime::fromString(Object.value(QStringLiteral("Start")).toString(), Qt::ISODate);
    Item.End = QDateTime::fromString(Object.value(QStringLiteral("End")).toString(), Qt::ISODate);
    return Item;
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Summary::GUI_Summary(const std::vector<gui_summary_item>& Items_, QWidget* Parent, bool IsHistory_)
    : QDialog(Parent)
    , Items(Items_)
    , IsHistory(IsHistory_)
{
    setWindowTitle(IsHistory ? tr("RAWcooked - History") : tr("RAWcooked - Summary of the queue"));

    QVBoxLayout* Layout = new QVBoxLayout(this);
    Total = new QLabel(this);
    Total->setTextFormat(Qt::PlainText);
    Total->setWordWrap(true);
    Layout->addWidget(Total);
    if (IsHistory)
    {
        Filter = new QLineEdit(this);
        Filter->setPlaceholderText(tr("Filter (name, date, operation, result, files, options)"));
        Filter->setAccessibleName(tr("Filter"));
        Filter->setClearButtonEnabled(true);
        connect(Filter, &QLineEdit::textChanged, this, [this]() { Filter_Set(); });
        Filter->installEventFilter(this);
        Layout->addWidget(Filter);
        connect(new QShortcut(QKeySequence(QKeySequence::Find), this), &QShortcut::activated, this, [this]() { Filter->setFocus(); Filter->selectAll(); }); // As in the main window
    }

    // An operation per line, what is said about the selected one is under them
    QSplitter* Splitter = new QSplitter(Qt::Vertical, this);
    Splitter->setChildrenCollapsible(false);
    Table = new QTreeWidget(Splitter);
    Table->setAccessibleName(tr("Operations"));
    Table->setColumnCount(Column_Max);
    Table->setHeaderLabels(QStringList() << tr("Package") << tr("Operation") << tr("Result") << tr("Original size") << tr("Matroska size") << tr("Ratio") << tr("Duration") << tr("Date"));
    Table->setRootIsDecorated(false);
    Table->setAlternatingRowColors(true);
    Table->setUniformRowHeights(true);
    Table->setAllColumnsShowFocus(true);
    QList<QTreeWidgetItem*> Lines;
    for (const gui_summary_item& Item : Items)
    {
        QTreeWidgetItem* Line = new QTreeWidgetItem;
        Line_Set(Line, Item);
        Lines << Line;
    }
    Table->addTopLevelItems(Lines);
    if (IsHistory)
        Table->header()->moveSection(Column_Date, 0);
    else
        Table->setColumnHidden(Column_Date, true);
    Details = new QPlainTextEdit(Splitter);
    Details->setAccessibleName(tr("Details"));
    Details->setReadOnly(true);
    Splitter->setStretchFactor(0, 3);
    Splitter->setStretchFactor(1, 1);
    Layout->addWidget(Splitter, 1);

    // Buttons about the selected operation, then about all of them
    QHBoxLayout* Buttons = new QHBoxLayout;
    const auto Button = [this, Buttons](const QString& Text, const QString& ToolTip)
    {
        QPushButton* Result = new QPushButton(Text, this);
        Result->setToolTip(GUI_Main_Files::ToolTip_Text(ToolTip));
        Buttons->addWidget(Result);
        return Result;
    };
    Button_Package = Button(tr("Show the &package"), tr("Select the package in the Files view"));
    connect(Button_Package, &QPushButton::clicked, this, [this]() { if (const gui_summary_item* Item = Current()) Q_EMIT Package_Show(Item->Id); });
    Button_Package->setVisible(!IsHistory); // The packages may be closed since a long time
    Button_Log = Button(tr("Show in the &log"), tr("What RAWcooked and FFmpeg said during this operation"));
    connect(Button_Log, &QPushButton::clicked, this, [this]() { if (const gui_summary_item* Item = Current()) Q_EMIT Log_Show(Item->Log_Mark); });
    Button_Log->setVisible(!IsHistory);
    Button_Directory = Button(tr("&Open the directory"), IsHistory ? tr("Open the directory of the Matroska file, of the decoded files, of the report or of the files whose metadata was saved") : tr("Open the directory of the Matroska file, of the decoded files or of the report"));
    connect(Button_Directory, &QPushButton::clicked, this, &GUI_Summary::Directory_Open);
    Button_Again = Button(tr("&Queue again"), tr("Put the failed or canceled operations again in the queue, with the preferences as they are now"));
    QMenu* Again = new QMenu(Button_Again);
    Again_Selected = Again->addAction(tr("The &selected operation"), this, [this]() { if (const gui_summary_item* Item = Current()) Q_EMIT Queue_Again(std::vector<quint64>(1, Item->Number)); });
    Again_Failed = Again->addAction(QString(), this, [this]() { Q_EMIT Queue_Again(Again_List(false)); });
    Again_All = Again->addAction(QString(), this, [this]() { Q_EMIT Queue_Again(Again_List(true)); });
    Button_Again->setMenu(Again);
    Buttons->addStretch(1);
    if (IsHistory)
    {
        Button_Clear = Button(tr("C&lear the history..."), tr("Remove all the operations from the history"));
        connect(Button_Clear, &QPushButton::clicked, this, &GUI_Summary::History_Clear);
    }
    Button_Copy = Button(tr("Cop&y"), IsHistory ? tr("Copy the lines which are shown, for a spreadsheet") : tr("Copy the summary, for a spreadsheet"));
    connect(Button_Copy, &QPushButton::clicked, this, [this]() { QGuiApplication::clipboard()->setText(Text()); });
    Button_Csv = Button(tr("&Save as CSV..."), IsHistory ? tr("Save the lines which are shown in a file") : tr("Save the summary in a file"));
    connect(Button_Csv, &QPushButton::clicked, this, &GUI_Summary::Csv_Save);
    QPushButton* Button_Close = Button(tr("&Close"), QString());
    Button_Close->setDefault(true);
    connect(Button_Close, &QPushButton::clicked, this, &QWidget::close);
    Layout->addLayout(Buttons);

    connect(Table, &QTreeWidget::currentItemChanged, this, [this]() { Current_Changed(); });
    connect(Table, &QTreeWidget::itemDoubleClicked, this, [this]() { (IsHistory ? Button_Directory : Button_Package)->click(); }); // Nothing if it is disabled
    Table->installEventFilter(this); // Enter on a line, as a double click

    // Size: the content, limited by the screen
    const int Unit = fontMetrics().height();
    int Width = 0;
    for (int Column = 0; Column < Column_Max; Column++)
    {
        if (Table->isColumnHidden(Column))
            continue;
        Table->resizeColumnToContents(Column);
        Table->setColumnWidth(Column, qMin(Table->columnWidth(Column) + Unit, 30 * Unit));
        Width += Table->columnWidth(Column);
    }
    Table->header()->setStretchLastSection(false);
    Table->header()->setSectionResizeMode(Column_Name, QHeaderView::Stretch);
    QSize Size(qMax(Width + 4 * Unit, sizeHint().width()), (qBound(6, (int)Items.size(), 20) * 3 / 2 + 16) * Unit);
    if (const QScreen* Screen = Parent ? Parent->screen() : QGuiApplication::primaryScreen())
        Size = Size.boundedTo(Screen->availableGeometry().size() * 2 / 3);
    resize(Size);

    // The first failure is what matters the most, for a queue
    const auto Failed = IsHistory ? Items.end() : std::find_if(Items.begin(), Items.end(), [](const gui_summary_item& Item) { return Item.Result == gui_summary_item::Result_Failed; });
    Total_Set();
    Table->setCurrentItem(Table->topLevelItem(Failed == Items.end() ? 0 : (int)(Failed - Items.begin())));
    Current_Changed();
}

//***************************************************************************
// Lines
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Summary::Line_Set(QTreeWidgetItem* Line, const gui_summary_item& Item) const
{
    Line->setText(Column_Name, Item.Name);
    Line->setToolTip(Column_Name, GUI_Main_Files::ToolTip_Text(QDir::toNativeSeparators(Item.Input)));
    Line->setText(Column_Kind, Kind_Text(Item.Kind));
    Line->setText(Column_Result, Result_Text(Item));
    Line->setToolTip(Column_Result, GUI_Main_Files::ToolTip_Text(Item.Status));
    if (Item.Original_Size)
        Line->setText(Column_Original, Size_Text(Item.Original_Size));
    if (Item.Encoded_Size)
        Line->setText(Column_Encoded, Size_Text(Item.Encoded_Size));
    Line->setText(Column_Percent, Percent_Text(Item.Original_Size, Item.Encoded_Size));
    Line->setText(Column_Duration, Duration_Text(Item.Duration));
    Line->setText(Column_Date, Date_Text(Item));
    for (const int Column : { Column_Original, Column_Encoded, Column_Percent, Column_Duration })
        Line->setTextAlignment(Column, Qt::AlignRight | Qt::AlignVCenter);
    if (Item.Result == gui_summary_item::Result_Failed)
        Line->setForeground(Column_Result, GUI_Main_Files::Color_Error(palette()));
    else if (Item.Result == gui_summary_item::Result_Canceled)
        Line->setForeground(Column_Result, GUI_Main_Files::Color_Warning(palette()));
}

//---------------------------------------------------------------------------
void GUI_Summary::Item_Add(const gui_summary_item& Item)
{
    Items.insert(Items.begin(), Item);
    QTreeWidgetItem* Line = new QTreeWidgetItem;
    Line_Set(Line, Item);
    Table->insertTopLevelItem(0, Line);
    Filter_Set();
    if (!Table->currentItem())
        Table->setCurrentItem(Line);
}

//---------------------------------------------------------------------------
void GUI_Summary::changeEvent(QEvent* Event)
{
    QDialog::changeEvent(Event);

    // The colors of the results are chosen for the background: again for the one of a new theme
    if (Event->type() == QEvent::PaletteChange && Table)
        for (int i = 0; i < Table->topLevelItemCount(); i++)
            Line_Set(Table->topLevelItem(i), Items[(size_t)i]);
}

//---------------------------------------------------------------------------
bool GUI_Summary::eventFilter(QObject* Object, QEvent* Event)
{
    // Escape in the text of the filter: back to all the lines, as in the Files view; without text it closes the window
    if (Object == Filter && Event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Escape && !Filter->text().isEmpty())
    {
        Filter->clear();
        Table->setFocus();
        return true;
    }

    // Enter in the text of the filter: to the lines, as in the Files view; not the default button, which closes the window
    if (Object == Filter && Event->type() == QEvent::KeyPress && (static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Return || static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Enter))
    {
        Table->setFocus();
        return true;
    }
    // Enter on a line: as a double click, as in the Files view; not the default button, which closes the window
    if (Object == Table && Event->type() == QEvent::KeyPress && (static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Return || static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Enter))
    {
        (IsHistory ? Button_Directory : Button_Package)->click();
        return true;
    }
    return QDialog::eventFilter(Object, Event);
}

//---------------------------------------------------------------------------
void GUI_Summary::Filter_Set()
{
    // All the words, anywhere
    const QStringList Words = Filter ? Filter->text().split(QLatin1Char(' '), Qt::SkipEmptyParts) : QStringList();
    for (size_t i = 0; i < Items.size(); i++)
    {
        const gui_summary_item& Item = Items[i];
        const QString Line = (QStringList() << Item.Name << Date_Text(Item) << Kind_Text(Item.Kind) << Result_Text(Item) << Item.Status << QDir::toNativeSeparators(Item.Input) << QDir::toNativeSeparators(Item.Output) << Item.Options).join(QLatin1Char('\n'));
        Table->topLevelItem((int)i)->setHidden(std::any_of(Words.begin(), Words.end(), [&Line](const QString& Word) { return !Line.contains(Word, Qt::CaseInsensitive); }));
    }
    Total_Set();
    Current_Changed();
}

//---------------------------------------------------------------------------
std::vector<gui_summary_item> GUI_Summary::Shown() const
{
    std::vector<gui_summary_item> Result;
    for (size_t i = 0; i < Items.size(); i++)
        if (!Table->topLevelItem((int)i)->isHidden())
            Result.push_back(Items[i]);
    return Result;
}

//---------------------------------------------------------------------------
void GUI_Summary::Total_Set()
{
    const std::vector<gui_summary_item> List = Shown();
    if (Items.empty())
        Total->setText(tr("The history is empty"));
    else
        Total->setText(List.empty() ? tr("No operation matches the filter") : Total_Text(List));
    if (Button_Clear)
        Button_Clear->setEnabled(!Items.empty());
    Button_Copy->setEnabled(!List.empty()); // Only the lines which are shown
    Button_Csv->setEnabled(!List.empty());
}

//---------------------------------------------------------------------------
void GUI_Summary::History_Clear()
{
    if (Items.empty())
        return;
    const QString Text = Shown().size() == Items.size() ? tr("Remove all the operations from the history?") : tr("Remove all the operations from the history, also the ones which the filter hides?");
    QMessageBox Box(QMessageBox::Warning, windowTitle(), Text, QMessageBox::Yes | QMessageBox::Cancel, this);
    Box.setInformativeText(tr("They can not be restored. The files of the packages are not changed."));
    Box.button(QMessageBox::Yes)->setText(tr("&Remove all"));
    Box.setDefaultButton(QMessageBox::Cancel);
    Asking = true;
    const bool IsYes = Box.exec() == QMessageBox::Yes;
    QString Error;
    if (IsYes && !GUI_History::Clear(Error))
        Warning_Show(this, tr("The history can not be cleared: %1").arg(Error));
    else if (IsYes)
    {
        Items.clear();
        Table->clear();
        Total_Set();
        Current_Changed();
        Q_EMIT History_Cleared();
    }
    Asking = false;
}

//***************************************************************************
// Texts
//***************************************************************************

//---------------------------------------------------------------------------
QString GUI_Summary::Size_Text(quint64 Size)
{
    static const char* const Units[] = { "KiB", "MiB", "GiB", "TiB", "PiB" };
    if (Size < 1024)
        return Size == 1 ? tr("1 byte") : tr("%1 bytes").arg(Size);
    double Value = (double)Size / 1024;
    size_t Unit = 0;
    while (Value >= 999.5 && Unit + 1 < sizeof(Units) / sizeof(*Units)) // 3 digits are enough
    {
        Value /= 1024;
        Unit++;
    }
    return QString::number(Value, 'f', Value < 9.995 ? 2 : (Value < 99.95 ? 1 : 0)) + QLatin1Char(' ') + QLatin1String(Units[Unit]);
}

//---------------------------------------------------------------------------
QString GUI_Summary::Percent_Text(quint64 Original_Size, quint64 Encoded_Size)
{
    if (!Original_Size || !Encoded_Size)
        return QString();
    return QString::number((double)Encoded_Size / (double)Original_Size * 100, 'f', 1) + QLatin1Char('%');
}

//---------------------------------------------------------------------------
QString GUI_Summary::Duration_Text(qint64 Milliseconds)
{
    const qint64 Seconds = (Milliseconds + 500) / 1000;
    return QStringLiteral("%1:%2:%3").arg(Seconds / 3600).arg(Seconds / 60 % 60, 2, 10, QLatin1Char('0')).arg(Seconds % 60, 2, 10, QLatin1Char('0'));
}

//---------------------------------------------------------------------------
QString GUI_Summary::Count_Text(size_t Encode, size_t Decode, size_t Check, size_t Report)
{
    const size_t Count = Encode + Decode + Check + Report;
    if (Count == Encode)
        return Count == 1 ? tr("1 encoding") : tr("%1 encodings").arg(Count);
    if (Count == Decode)
        return Count == 1 ? tr("1 decoding") : tr("%1 decodings").arg(Count);
    if (Count == Check)
        return Count == 1 ? tr("1 check") : tr("%1 checks").arg(Count);
    if (Count == Report)
        return Count == 1 ? tr("1 report") : tr("%1 reports").arg(Count);
    return tr("%1 operations").arg(Count);
}

//---------------------------------------------------------------------------
QString GUI_Summary::Kind_Text(gui_summary_item::kind Kind)
{
    switch (Kind)
    {
        case gui_summary_item::Kind_Decode      : return tr("Decoding");
        case gui_summary_item::Kind_Check       : return tr("Check");
        case gui_summary_item::Kind_Report      : return tr("Report");
        case gui_summary_item::Kind_Save        : return tr("Save of metadata");
        default                                 : return tr("Encoding");
    }
}

//---------------------------------------------------------------------------
QString GUI_Summary::Result_Text(const gui_summary_item& Item)
{
    switch (Item.Result)
    {
        case gui_summary_item::Result_Failed    : return tr("Failed");
        case gui_summary_item::Result_Canceled  : return tr("Canceled");
        default                                 : ;
    }
    switch (Item.Kind)
    {
        case gui_summary_item::Kind_Decode      : return tr("Decoded");
        case gui_summary_item::Kind_Check       : return tr("Checked");
        case gui_summary_item::Kind_Report      : return tr("Written");
        case gui_summary_item::Kind_Save        : return tr("Saved");
        default                                 : return tr("Encoded");
    }
}

//---------------------------------------------------------------------------
QString GUI_Summary::Total_Text(const std::vector<gui_summary_item>& Items)
{
    size_t Kinds[gui_summary_item::Kind_Max] = {}, Ok[gui_summary_item::Kind_Max] = {}, Counts[3] = {};
    quint64 Original_Size = 0, Encoded_Size = 0; // Of the encodings
    for (const gui_summary_item& Item : Items)
    {
        Kinds[Item.Kind]++;
        Counts[Item.Result]++;
        if (Item.Result == gui_summary_item::Result_Ok)
            Ok[Item.Kind]++;
        if (Item.Kind == gui_summary_item::Kind_Encode && Item.Original_Size && Item.Encoded_Size)
        {
            Original_Size += Item.Original_Size;
            Encoded_Size += Item.Encoded_Size;
        }
    }
    QStringList Texts;
    if (Ok[gui_summary_item::Kind_Encode])
        Texts << tr("%1 encoded").arg(Ok[gui_summary_item::Kind_Encode]);
    if (Ok[gui_summary_item::Kind_Decode])
        Texts << tr("%1 decoded").arg(Ok[gui_summary_item::Kind_Decode]);
    if (Ok[gui_summary_item::Kind_Check])
        Texts << tr("%1 checked").arg(Ok[gui_summary_item::Kind_Check]);
    if (Ok[gui_summary_item::Kind_Report])
        Texts << (Ok[gui_summary_item::Kind_Report] == 1 ? tr("1 report written") : tr("%1 reports written").arg(Ok[gui_summary_item::Kind_Report]));
    if (Ok[gui_summary_item::Kind_Save])
        Texts << (Ok[gui_summary_item::Kind_Save] == 1 ? tr("1 save of metadata finished") : tr("%1 saves of metadata finished").arg(Ok[gui_summary_item::Kind_Save]));
    if (Counts[gui_summary_item::Result_Failed])
        Texts << tr("%1 failed").arg(Counts[gui_summary_item::Result_Failed]);
    if (Counts[gui_summary_item::Result_Canceled])
        Texts << tr("%1 canceled").arg(Counts[gui_summary_item::Result_Canceled]);
    const QString Count = Kinds[gui_summary_item::Kind_Save] ? (Items.size() == 1 ? tr("1 operation") : tr("%1 operations").arg(Items.size()))
                                                             : Count_Text(Kinds[gui_summary_item::Kind_Encode], Kinds[gui_summary_item::Kind_Decode], Kinds[gui_summary_item::Kind_Check], Kinds[gui_summary_item::Kind_Report]);
    QString Result = Count + QStringLiteral(": ") + Texts.join(QStringLiteral(", "));
    if (Encoded_Size)
        Result += QStringLiteral("; ") + tr("%1 of original files, %2 of Matroska files (%3)").arg(Size_Text(Original_Size), Size_Text(Encoded_Size), Percent_Text(Original_Size, Encoded_Size));
    return Result;
}

//***************************************************************************
// Selected line
//***************************************************************************

//---------------------------------------------------------------------------
const gui_summary_item* GUI_Summary::Current() const
{
    const int Pos = Table->indexOfTopLevelItem(Table->currentItem());
    if (Pos >= 0 && Table->topLevelItem(Pos)->isHidden())
        return nullptr;
    return Pos >= 0 && (size_t)Pos < Items.size() ? &Items[(size_t)Pos] : nullptr;
}

//---------------------------------------------------------------------------
void GUI_Summary::Current_Changed()
{
    const gui_summary_item* Item = Current();
    Button_Package->setEnabled(Item && Item->Id);
    Button_Log->setEnabled(Item && Item->Log_Mark);
    Button_Directory->setEnabled(Item && !Item->Directory().isEmpty());
    Again_Update();
    QStringList Lines;
    if (Item)
    {
        Lines << Item->Status;
        if (!Item->Details.isEmpty())
            Lines << QString() << Item->Details;
        if (!Item->Hints.isEmpty())
            Lines << QString() << Item->Hints;
        Lines << QString() << (Item->IsFromFiles() ? tr("Original files: %1") : tr("Matroska file: %1")).arg(QDir::toNativeSeparators(Item->Input));
        if (!Item->Output.isEmpty())
        {
            QString Output;
            switch (Item->Kind)
            {
                case gui_summary_item::Kind_Decode  : Output = tr("Decoded files: %1"); break;
                case gui_summary_item::Kind_Check   : Output = tr("Original files: %1"); break;
                case gui_summary_item::Kind_Report  : Output = tr("Report: %1"); break;
                default                             : Output = tr("Matroska file: %1");
            }
            Lines << Output.arg(QDir::toNativeSeparators(Item->Output));
        }
        if (!Item->Options.isEmpty())
            Lines << tr("Options: %1").arg(Item->Options);
        if (!Item->Program.isEmpty())
            Lines << tr("RAWcooked %1").arg(Item->Program);
        if (!Item->Start.isValid())
            Lines << tr("Not started");
        else if (Item->End.isValid())
            Lines << tr("From %1 to %2").arg(Item->Start.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), Item->End.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    }
    Details->setPlainText(Lines.join(QLatin1Char('\n')));
}

//---------------------------------------------------------------------------
std::vector<quint64> GUI_Summary::Again_List(bool WithCanceled) const
{
    std::vector<quint64> Numbers;
    for (const gui_summary_item& Item : Items)
        if (!Item.Again.isEmpty() && (WithCanceled || Item.Result == gui_summary_item::Result_Failed))
            Numbers.push_back(Item.Number);
    return Numbers;
}

//---------------------------------------------------------------------------
void GUI_Summary::Again_Update()
{
    // Nothing failed nor was canceled: no button
    const bool HasAgain = std::any_of(Items.begin(), Items.end(), [](const gui_summary_item& Item) { return Item.Result != gui_summary_item::Result_Ok; });
    Button_Again->setVisible(!IsHistory && HasAgain);
    const gui_summary_item* Item = Current();
    const size_t Failed = Again_List(false).size();
    const size_t All = Again_List(true).size();
    Again_Selected->setEnabled(Item && !Item->Again.isEmpty());
    Again_Failed->setText(Failed == 1 ? tr("The &failed operation") : tr("All the &failed operations (%1)").arg(Failed));
    Again_Failed->setEnabled(Failed);
    Again_All->setText(tr("All the failed and &canceled operations (%1)").arg(All));
    Again_All->setEnabled(All);
    Again_All->setVisible(All > Failed);
    Button_Again->setEnabled(All);
}

//---------------------------------------------------------------------------
void GUI_Summary::Again_Remove(quint64 Number)
{
    for (gui_summary_item& Item : Items)
        if (Item.Number == Number)
            Item.Again = QJsonObject();
    Again_Update();
}

//---------------------------------------------------------------------------
void GUI_Summary::Directory_Open()
{
    const gui_summary_item* Item = Current();
    if (!Item)
        return;
    const QString Directory = Item->Directory();
    if (!QFileInfo(Directory).isDir() || !QDesktopServices::openUrl(QUrl::fromLocalFile(Directory)))
    {
        Asking = true;
        Warning_Show(this, tr("This directory can not be opened: %1").arg(QDir::toNativeSeparators(Directory)));
        Asking = false;
    }
}

//***************************************************************************
// Export
//***************************************************************************

//---------------------------------------------------------------------------
// A name starting as a formula is shown as it is by a spreadsheet, not computed
static QString Cell_Text(const QString& Text)
{
    return !Text.isEmpty() && QStringLiteral("=+-@\t\r").contains(Text.at(0)) ? QLatin1Char('\'') + Text : Text;
}

//---------------------------------------------------------------------------
QString GUI_Summary::Text() const
{
    QStringList Lines;
    const QStringList Date = IsHistory ? QStringList(tr("Date")) : QStringList();
    Lines << (Date + (QStringList() << tr("Package") << tr("Operation") << tr("Result") << tr("Original size") << tr("Matroska size") << tr("Ratio") << tr("Duration"))).join(QLatin1Char('\t'));
    for (const gui_summary_item& Item : Shown())
        Lines << ((IsHistory ? QStringList(Date_Text(Item)) : QStringList()) + (QStringList() << Cell_Text(Item.Name.simplified()) << Kind_Text(Item.Kind) << Result_Text(Item) << (Item.Original_Size ? Size_Text(Item.Original_Size) : QString()) << (Item.Encoded_Size ? Size_Text(Item.Encoded_Size) : QString())
                                << Percent_Text(Item.Original_Size, Item.Encoded_Size) << Duration_Text(Item.Duration))).join(QLatin1Char('\t'));
    return Lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

//---------------------------------------------------------------------------
QString GUI_Summary::Csv() const
{
    // The numbers without unit, for computing with them
    const auto Quoted = [](QString Text) -> QString { return QLatin1Char('"') + Text.replace(QLatin1Char('"'), QLatin1String("\"\"")) + QLatin1Char('"'); };
    QString Result = QStringLiteral("Package,Operation,Original files,Matroska file,Report,Result,Original size (bytes),Matroska size (bytes),Ratio (%),Duration (seconds),Start,End,Options,Program,Message\r\n");
    for (const gui_summary_item& Item : Shown())
    {
        QString Percent = Percent_Text(Item.Original_Size, Item.Encoded_Size);
        Percent.chop(1);
        const bool IsReport = Item.Kind == gui_summary_item::Kind_Report;
        const QString Matroska = Item.Kind == gui_summary_item::Kind_Encode ? Item.Output : (Item.IsFromFiles() ? QString() : Item.Input);
        QStringList Cells;
        Cells << Quoted(Cell_Text(Item.Name)) << Quoted(Kind_Text(Item.Kind)) << Quoted(QDir::toNativeSeparators(Item.IsFromFiles() ? Item.Input : Item.Output)) << Quoted(QDir::toNativeSeparators(Matroska))
              << Quoted(IsReport ? QDir::toNativeSeparators(Item.Output) : QString()) << Quoted(Result_Text(Item))
              << (Item.Original_Size ? QString::number(Item.Original_Size) : QString()) << (Item.Encoded_Size ? QString::number(Item.Encoded_Size) : QString()) << Percent
              << QString::number((Item.Duration + 500) / 1000) << Item.Start.toString(Qt::ISODate) << Item.End.toString(Qt::ISODate)
              << Quoted(Cell_Text(Item.Options)) << Quoted(Item.Program)
              << Quoted(Item.Details.isEmpty() ? Item.Status : Item.Status + QLatin1Char('\n') + Item.Details);
        Result += Cells.join(QLatin1Char(',')) + QLatin1String("\r\n");
    }
    return Result;
}

//---------------------------------------------------------------------------
void GUI_Summary::Csv_Save()
{
    const QString Directory = Items.empty() ? QString() : (IsHistory ? QDir::homePath() : Items.front().Directory());
    const QString Proposed = QDir(Directory).filePath((IsHistory ? QStringLiteral("RAWcooked_History_%1.csv") : QStringLiteral("RAWcooked_%1.csv")).arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm"))));
    Asking = true;
    const QString FileName = QFileDialog::getSaveFileName(this, IsHistory ? tr("RAWcooked - Save the history") : tr("RAWcooked - Save the summary"), Proposed, tr("CSV files (*.csv);;All files (*)"));
    Asking = false;
    if (FileName.isEmpty())
        return;
    QSaveFile File(FileName);
    const QByteArray Bytes = QByteArray("\xEF\xBB\xBF") + Csv().toUtf8(); // Some spreadsheets need the mark of UTF-8
    if (!File.open(QIODevice::WriteOnly) || File.write(Bytes) != Bytes.size() || !File.commit())
    {
        Asking = true;
        Warning_Show(this, tr("%1 can not be written: %2").arg(QDir::toNativeSeparators(FileName), File.errorString()));
        Asking = false;
    }
}
