/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Templates.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Options.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QTableWidget>
#include <QVBoxLayout>
//---------------------------------------------------------------------------

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
static const char* const Extension = ".txt";

//---------------------------------------------------------------------------
// Longest name of a template: its file has a name every file system accepts
static const int Name_Size_Max = 100;
static const int Name_Bytes_Max = 200; // Same in UTF-8, the limit of many file systems is in bytes

//---------------------------------------------------------------------------
enum
{
    Column_Field,
    Column_Value,
    Column_Max
};

//---------------------------------------------------------------------------
static void Message_Show(QWidget* Parent, const QString& Text, const QString& Informative = QString())
{
    QMessageBox Box(QMessageBox::Warning, GUI_Templates::tr("RAWcooked - Templates"), Text, QMessageBox::Ok, Parent);
    Box.setTextFormat(Qt::PlainText); // Names and values are not rich text
    Box.setInformativeText(Informative);
    Box.exec();
}

//***************************************************************************
// Storage
//***************************************************************************

//---------------------------------------------------------------------------
QStringList GUI_Templates::List()
{
    QStringList Result;
    const QStringList FileNames = QDir(GUI_Options::Templates_Directory()).entryList(QStringList(QLatin1Char('*') + QLatin1String(Extension)), QDir::Files, QDir::Name | QDir::IgnoreCase);
    for (const QString& Item : FileNames)
        Result += Item.left(Item.size() - (int)qstrlen(Extension));
    return Result;
}

//---------------------------------------------------------------------------
QString GUI_Templates::FileName(const QString& Name)
{
    return QDir::toNativeSeparators(QDir(GUI_Options::Templates_Directory()).filePath(Name + QLatin1String(Extension)));
}

//---------------------------------------------------------------------------
QString GUI_Templates::Name_Problem(const QString& Name)
{
    // The name of a file, on any system
    if (Name.isEmpty())
        return tr("A template needs a name.");
    if (Name.size() > Name_Size_Max)
        return tr("The name is too long: %1 characters at most.").arg(Name_Size_Max);
    if (Name.toUtf8().size() > Name_Bytes_Max)
        return tr("The name is too long: %1 bytes in UTF-8 at most.").arg(Name_Bytes_Max);
    if (Name != Name.trimmed() || Name.startsWith(QLatin1Char('.')) || Name.endsWith(QLatin1Char('.')))
        return tr("The name can not begin or end with a space or a point.");
    for (const QChar Char : Name)
        if (Char.unicode() < 0x20 || Char.unicode() == 0x7F || QStringLiteral("\\/:*?\"<>|").contains(Char))
            return tr("The name can not have one of the characters \\ / : * ? \" < > |");
    const QString Device = Name.section(QLatin1Char('.'), 0, 0).trimmed().toUpper(); // Whatever the extension
    if (Device == QLatin1String("CON") || Device == QLatin1String("PRN") || Device == QLatin1String("AUX") || Device == QLatin1String("NUL") || Device == QLatin1String("CONIN$") || Device == QLatin1String("CONOUT$")
     || (Device.size() == 4 && (Device.startsWith(QLatin1String("COM")) || Device.startsWith(QLatin1String("LPT"))) && QStringLiteral("123456789\u00B9\u00B2\u00B3").contains(Device.at(3)))) // The superscript digits are reserved too
        return tr("The name '%1' is reserved by Windows.").arg(Device);
    return QString();
}

//---------------------------------------------------------------------------
bool GUI_Templates::Load(const QString& Name, GUI_Job::edits& Edits, QString& Error)
{
    return GUI_Job::Edits_Load(FileName(Name), Edits, Error);
}

//---------------------------------------------------------------------------
bool GUI_Templates::Save(const QString& Name, const GUI_Job::edits& Edits, QString& Error)
{
    if (!QDir().mkpath(GUI_Options::Templates_Directory()))
    {
        Error = tr("the directory %1 can not be created").arg(GUI_Options::Templates_Directory());
        return false;
    }

    // The library writes another file, which then replaces the template at once: a write which fails does not lose the values that the template has
    const QString Target = FileName(Name);
    const QString Temp = Target + QLatin1String(".tmp"); // Not in the list of the templates
    bool IsSaved = GUI_Job::Edits_Save(Temp, Edits, Error);
    if (IsSaved)
    {
        QFile Source(Temp);
        QSaveFile File(Target);
        IsSaved = Source.open(QIODevice::ReadOnly);
        const QByteArray Content = Source.readAll();
        IsSaved = IsSaved && Source.error() == QFileDevice::NoError && File.open(QIODevice::WriteOnly) && File.write(Content) == Content.size() && File.commit();
        if (!IsSaved)
            Error = tr("file '%1' can not be written").arg(Target);
    }
    else
        Error.replace(Temp, Target);
    QFile::remove(Temp);
    return IsSaved;
}

//---------------------------------------------------------------------------
QString GUI_Templates::Name_Ask(QWidget* Parent, const QString& Title, const QString& Proposed, bool CanReplace)
{
    // Asked again while the name can not be used
    QString Name = Proposed;
    for (;;)
    {
        bool IsAccepted = false;
        Name = QInputDialog::getText(Parent, Title, tr("Name of the template:"), QLineEdit::Normal, Name, &IsAccepted, Qt::WindowTitleHint | Qt::WindowCloseButtonHint).trimmed();
        if (!IsAccepted)
            return QString();
        const QString Problem = Name_Problem(Name);
        if (!Problem.isEmpty())
        {
            Message_Show(Parent, Problem);
            continue;
        }
        if (!QFileInfo::exists(FileName(Name)))
            return Name;
        if (!CanReplace)
        {
            Message_Show(Parent, tr("The template %1 already exists.").arg(Name));
            continue;
        }
        QMessageBox Box(QMessageBox::Warning, tr("RAWcooked - Templates"), tr("The template %1 already exists.").arg(Name), QMessageBox::Cancel, Parent);
        Box.setTextFormat(Qt::PlainText);
        Box.setInformativeText(tr("Its values are replaced."));
        const QAbstractButton* Replace = Box.addButton(tr("&Replace"), QMessageBox::AcceptRole);
        Box.setDefaultButton(QMessageBox::Cancel);
        Box.setEscapeButton(QMessageBox::Cancel);
        Box.exec();
        if (Box.clickedButton() == Replace)
            return Name;
    }
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Templates::GUI_Templates(const QStringList& Fields_, const check& Check_, QWidget* Parent)
    : QDialog(Parent)
    , Fields(Fields_)
    , Check(Check_)
{
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    setWindowTitle(tr("RAWcooked - Templates"));

    // Templates
    Names = new QListWidget(this);
    Names->setObjectName(QStringLiteral("Names"));
    New = new QPushButton(tr("&New..."), this);
    Delete = new QPushButton(tr("&Delete..."), this);
    Import = new QPushButton(tr("&Import..."), this);
    Import->setToolTip(GUI_Main_Files::ToolTip_Text(tr("New template from a file of edits: a JSON file of changes of embARC, or a key=value text file")));
    connect(Import, &QPushButton::clicked, this, &GUI_Templates::OnImport);
    connect(Names, &QListWidget::currentRowChanged, this, [this]()
    {
        if (!Updating)
            Template_Show();
    });
    connect(New, &QPushButton::clicked, this, &GUI_Templates::OnNew);
    connect(Delete, &QPushButton::clicked, this, &GUI_Templates::OnDelete);

    // Selected template
    Name = new QLineEdit(this);
    Name->setObjectName(QStringLiteral("Name"));
    Name->setMaxLength(Name_Size_Max);
    Rename = new QPushButton(tr("&Rename"), this);
    connect(Name, &QLineEdit::textChanged, this, &GUI_Templates::Buttons_Update);
    connect(Name, &QLineEdit::returnPressed, this, &GUI_Templates::OnRename);
    connect(Rename, &QPushButton::clicked, this, &GUI_Templates::OnRename);
    Rows = new QTableWidget(0, Column_Max, this);
    Rows->setObjectName(QStringLiteral("Rows"));
    Rows->setHorizontalHeaderLabels(QStringList() << tr("Field") << tr("Value"));
    Rows->horizontalHeader()->setSectionResizeMode(Column_Field, QHeaderView::ResizeToContents);
    Rows->horizontalHeader()->setStretchLastSection(true);
    Rows->verticalHeader()->hide();
    Rows->setSelectionMode(QAbstractItemView::SingleSelection);
    Rows->setSelectionBehavior(QAbstractItemView::SelectRows);
    connect(Rows, &QTableWidget::itemChanged, this, &GUI_Templates::OnRows_Changed);
    connect(Rows, &QTableWidget::itemSelectionChanged, this, &GUI_Templates::Buttons_Update);
    Field = new QComboBox(this);
    Field->addItems(Fields);
    Field->setToolTip(GUI_Main_Files::ToolTip_Text(Fields.isEmpty() ? tr("The fields which can be added are the ones of the track shown in the Metadata view: open files first")
                                                                    : tr("Field to add: the fields which can be edited in the track shown in the Metadata view")));
    Add = new QPushButton(tr("&Add field"), this);
    Add->setToolTip(Field->toolTip()); // Also why it is disabled
    Remove = new QPushButton(tr("Re&move field"), this);
    connect(Add, &QPushButton::clicked, this, &GUI_Templates::OnAdd);
    connect(Remove, &QPushButton::clicked, this, &GUI_Templates::OnRemove);

    // The Delete key does in each list what its button does
    const auto Key_Add = [this](QWidget* List, int Key, void (GUI_Templates::*Slot)())
    {
        QShortcut* Shortcut = new QShortcut(QKeySequence(Key), List);
        Shortcut->setContext(Qt::WidgetShortcut); // Not while a value is typed
        connect(Shortcut, &QShortcut::activated, this, Slot);
    };
    Key_Add(Names, Qt::Key_Delete, &GUI_Templates::OnDelete);
    Key_Add(Rows, Qt::Key_Delete, &GUI_Templates::OnRemove);
    #if defined(Q_OS_MACOS)
    Key_Add(Names, Qt::Key_Backspace, &GUI_Templates::OnDelete); // The delete key of the keyboards of this platform
    Key_Add(Rows, Qt::Key_Backspace, &GUI_Templates::OnRemove);
    #endif

    // Where the templates are, and what a value can have
    QLabel* Hint = new QLabel(tr("A value may have the variables %FileName%, %FramePosition% and %FrameCount%, replaced for each file when the metadata is saved. "
                                 "An empty value means that the field is not set. Each change of the fields and of their values is saved at once, a new name is used after Rename.\n"
                                 "The templates are the files of %1, they can be given to the command line program (--edit-file).").arg(GUI_Options::Templates_Directory()), this);
    Hint->setWordWrap(true);
    Hint->setTextFormat(Qt::PlainText);
    Hint->setTextInteractionFlags(Qt::TextSelectableByMouse);

    QDialogButtonBox* Buttons = new QDialogButtonBox(this);
    QPushButton* Close = Buttons->addButton(tr("&Close"), QDialogButtonBox::RejectRole);
    Close->setAutoDefault(false); // The Enter key is for the name and the values
    connect(Buttons, &QDialogButtonBox::rejected, this, &GUI_Templates::reject);
    for (QPushButton* Button : { New, Delete, Import, Rename, Add, Remove })
        Button->setAutoDefault(false);

    // Layout
    QHBoxLayout* Names_Buttons = new QHBoxLayout();
    Names_Buttons->addWidget(New);
    Names_Buttons->addWidget(Delete);
    Names_Buttons->addWidget(Import);
    Names_Buttons->addStretch();
    QVBoxLayout* Left = new QVBoxLayout();
    Left->addWidget(new QLabel(tr("Templates:"), this));
    Left->addWidget(Names, 1);
    Left->addLayout(Names_Buttons);
    QHBoxLayout* Name_Line = new QHBoxLayout();
    Name_Line->addWidget(new QLabel(tr("Name:"), this));
    Name_Line->addWidget(Name, 1);
    Name_Line->addWidget(Rename);
    QHBoxLayout* Rows_Buttons = new QHBoxLayout();
    Rows_Buttons->addWidget(Field, 1);
    Rows_Buttons->addWidget(Add);
    Rows_Buttons->addWidget(Remove);
    QVBoxLayout* Right = new QVBoxLayout();
    Right->addLayout(Name_Line);
    Right->addWidget(Rows, 1);
    Right->addLayout(Rows_Buttons);
    QHBoxLayout* Content = new QHBoxLayout();
    Content->addLayout(Left, 1);
    Content->addLayout(Right, 3);
    QVBoxLayout* Layout = new QVBoxLayout(this);
    Layout->addLayout(Content, 1);
    Layout->addWidget(Hint);
    Layout->addWidget(Buttons);

    resize(fontMetrics().averageCharWidth() * 120, fontMetrics().lineSpacing() * 30);
    Names_Fill(QString());
}

//***************************************************************************
// Content
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Templates::Names_Fill(const QString& Selected)
{
    Updating = true;
    Names->clear();
    Names->addItems(List());
    int Row = Names->count() ? 0 : -1;
    for (int i = 0; i < Names->count(); i++)
        if (Names->item(i)->text() == Selected)
            Row = i;
    Names->setCurrentRow(Row);
    Updating = false;
    Template_Show();
}

//---------------------------------------------------------------------------
void GUI_Templates::Template_Show()
{
    Current = Names->currentItem() ? Names->currentItem()->text() : QString();
    Edits.clear();
    QString Error;
    const bool IsLoaded = Current.isEmpty() || Load(Current, Edits, Error);

    Updating = true;
    Name->setText(Current);
    Rows->setRowCount(0);
    Rows->setRowCount((int)Edits.size());
    for (int i = 0; i < (int)Edits.size(); i++)
    {
        QTableWidgetItem* Item_Field = new QTableWidgetItem(Edits[(size_t)i].first);
        Item_Field->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        Rows->setItem(i, Column_Field, Item_Field);
        Rows->setItem(i, Column_Value, new QTableWidgetItem(Edits[(size_t)i].second));
    }
    Updating = false;
    Rows->setEnabled(IsLoaded && !Current.isEmpty());
    Buttons_Update();

    // A file which is not a file of edits is not changed by the dialog, it can be deleted
    if (!IsLoaded)
    {
        Current.clear();
        Buttons_Update();
        Message_Show(this, tr("The template %1 can not be read.").arg(Name->text()), Error);
    }
}

//---------------------------------------------------------------------------
bool GUI_Templates::Template_Save()
{
    QString Error;
    if (Current.isEmpty() || Save(Current, Edits, Error))
        return true;
    Message_Show(this, tr("The template %1 can not be saved.").arg(Current), Error);
    return false;
}

//---------------------------------------------------------------------------
void GUI_Templates::Buttons_Update()
{
    const bool HasTemplate = !Current.isEmpty();
    Delete->setEnabled(Names->currentItem() != nullptr);
    Name->setEnabled(HasTemplate);
    Rename->setEnabled(HasTemplate && Name->text().trimmed() != Current);
    Field->setEnabled(HasTemplate && !Fields.isEmpty());
    Add->setEnabled(HasTemplate && !Fields.isEmpty());
    Remove->setEnabled(HasTemplate && Rows->currentRow() >= 0);
}

//***************************************************************************
// Actions
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Templates::OnNew()
{
    const QString Name_New = Name_Ask(this, tr("RAWcooked - New template"), QString(), false);
    if (Name_New.isEmpty())
        return;
    QString Error;
    if (!Save(Name_New, GUI_Job::edits(), Error))
        Message_Show(this, tr("The template %1 can not be saved.").arg(Name_New), Error);
    Names_Fill(Name_New);
}

//---------------------------------------------------------------------------
void GUI_Templates::OnImport()
{
    const QString Source = QFileDialog::getOpenFileName(this, tr("RAWcooked - Import a template"), QString(), tr("Files of edits (*.json *.txt);;All files (*)"));
    if (Source.isEmpty())
        return;

    // As the command line reads it (--edit-file): the names of columns of embARC are replaced by the names of the fields
    GUI_Job::edits Edits_New;
    QString Error;
    if (!GUI_Job::Edits_Load(Source, Edits_New, Error))
    {
        Message_Show(this, tr("The file %1 can not be imported.").arg(QDir::toNativeSeparators(Source)), Error);
        return;
    }

    const QString Name_New = Name_Ask(this, tr("RAWcooked - Import a template"), QFileInfo(Source).completeBaseName().left(Name_Size_Max), true);
    if (Name_New.isEmpty())
        return;
    if (!Save(Name_New, Edits_New, Error))
        Message_Show(this, tr("The template %1 can not be saved.").arg(Name_New), Error);
    Names_Fill(Name_New);
}

//---------------------------------------------------------------------------
void GUI_Templates::OnDelete()
{
    if (!Names->currentItem())
        return;
    const QString Name_Old = Names->currentItem()->text();
    QMessageBox Box(QMessageBox::Warning, windowTitle(), tr("Delete the template %1?").arg(Name_Old), QMessageBox::Cancel, this);
    Box.setTextFormat(Qt::PlainText);
    Box.setInformativeText(tr("Its file is deleted, it can not be undone."));
    const QAbstractButton* Accept = Box.addButton(tr("&Delete"), QMessageBox::DestructiveRole);
    Box.setDefaultButton(QMessageBox::Cancel);
    Box.setEscapeButton(QMessageBox::Cancel);
    Box.exec();
    if (Box.clickedButton() != Accept)
        return;
    QFile File(FileName(Name_Old));
    if (!File.remove())
        Message_Show(this, tr("The template %1 can not be deleted.").arg(Name_Old), File.errorString()); // As the other failures, with the reason
    Names_Fill(QString());
}

//---------------------------------------------------------------------------
void GUI_Templates::OnRename()
{
    const QString Name_New = Name->text().trimmed();
    if (Current.isEmpty() || Name_New == Current)
        return;
    const QString Problem = Name_Problem(Name_New);
    if (!Problem.isEmpty())
    {
        Message_Show(this, Problem);
        return;
    }
    const bool IsSameFile = Name_New.compare(Current, Qt::CaseInsensitive) == 0 && QFileInfo(FileName(Name_New)) == QFileInfo(FileName(Current)); // Another case of the letters, on a system which ignores it
    if (!IsSameFile && QFileInfo::exists(FileName(Name_New)))
    {
        Message_Show(this, tr("The template %1 already exists.").arg(Name_New));
        return;
    }
    QFile File(FileName(Current));
    if (!File.rename(FileName(Name_New)))
    {
        Message_Show(this, tr("The template %1 can not be renamed.").arg(Current), File.errorString());
        return;
    }
    Names_Fill(Name_New);
}

//---------------------------------------------------------------------------
void GUI_Templates::OnAdd()
{
    const QString Field_New = Field->currentText();
    if (Current.isEmpty() || Field_New.isEmpty())
        return;

    // A field has one value: its row is shown if it has one
    for (int i = 0; i < (int)Edits.size(); i++)
        if (Edits[(size_t)i].first.compare(Field_New, Qt::CaseInsensitive) == 0)
        {
            Rows->setCurrentCell(i, Column_Value);
            Rows->editItem(Rows->item(i, Column_Value));
            return;
        }

    // The value is typed in the new row; it is empty until then (the field is not set)
    const QString Value;
    Edits.push_back(std::make_pair(Field_New, Value));
    if (!Template_Save())
    {
        Template_Show();
        return;
    }
    Updating = true;
    const int Row = Rows->rowCount();
    Rows->insertRow(Row);
    QTableWidgetItem* Item_Field = new QTableWidgetItem(Field_New);
    Item_Field->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    Rows->setItem(Row, Column_Field, Item_Field);
    Rows->setItem(Row, Column_Value, new QTableWidgetItem(Value));
    Updating = false;
    Rows->setCurrentCell(Row, Column_Value);
    Rows->editItem(Rows->item(Row, Column_Value));
    Buttons_Update();
}

//---------------------------------------------------------------------------
void GUI_Templates::OnRemove()
{
    const int Row = Rows->currentRow();
    if (Current.isEmpty() || Row < 0 || Row >= (int)Edits.size())
        return;
    Edits.erase(Edits.begin() + Row);
    if (!Template_Save())
    {
        Template_Show();
        return;
    }
    Updating = true;
    Rows->removeRow(Row);
    Updating = false;
    Buttons_Update();
}

//---------------------------------------------------------------------------
void GUI_Templates::OnRows_Changed(QTableWidgetItem* Item)
{
    if (Updating || !Item || Item->column() != Column_Value || Item->row() >= (int)Edits.size())
        return;
    std::pair<QString, QString>& Edit = Edits[(size_t)Item->row()];
    QString Value = Item->text();
    const QString Problem = Check ? Check(Edit.first, Value) : QString();
    if (Problem.isEmpty())
    {
        const QString Value_Before = Edit.second;
        Edit.second = Value;
        if (!Template_Save())
            Edit.second = Value_Before;
    }
    else
        Message_Show(this, tr("The value '%1' can not be the one of the field %2.").arg(Item->text(), Edit.first), Problem);

    // The value which is stored, also when it is not the text typed (e.g. a separator added in a time code)
    if (Item->text() != Edit.second)
    {
        Updating = true;
        Item->setText(Edit.second);
        Updating = false;
    }
}
