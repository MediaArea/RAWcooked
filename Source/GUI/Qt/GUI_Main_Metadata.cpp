/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Main_Metadata.h"
#include "GUI/Qt/GUI_Main.h"
#include "GUI/Qt/GUI_Main_Files.h"
#include "GUI/Qt/GUI_Job.h"
#include "GUI/Qt/GUI_Templates.h"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QValidator>
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <functional>
//---------------------------------------------------------------------------

//***************************************************************************
// Helpers
//***************************************************************************

//---------------------------------------------------------------------------
enum
{
    Column_Field,
    Column_Value,
    Column_Files,
    Column_Max
};

//---------------------------------------------------------------------------
// Kind of an item (type of the item) and what it shows (data of its first column)
enum
{
    Item_Track = QTreeWidgetItem::UserType,
    Item_Group,
    Item_Field,
    Item_Rules,                     // Under a track, before its groups: the files violating a rule set
};
enum
{
    Role_Package = Qt::UserRole,    // Tracks: index in the packages
    Role_Track,                     // Tracks: index in the tracks of the package
    Role_Field,                     // Fields: index in the fields of the track
    Role_Key,                       // Tracks and groups: what they show, same after a rebuild of the tree
    Role_Title,                     // Tracks and groups: their text, without the mark of the modified ones
    Role_Value,                     // Fields: their value as a text, empty if not set
    Role_RuleSet,                   // Fields: the first of the active rule sets they violate, -1 if none
};

//---------------------------------------------------------------------------
const int Field_Percent_Max = 45;       // Percent of the view for the names of the fields, at most: the values need the rest
const int Field_Lines_Min = 12;         // Width the names keep in a narrow view, in heights of a line of text
const int Refused_Lines_Max = 10;       // Values of a template which can not be applied, listed in the question

//---------------------------------------------------------------------------
// Property of an editor: the user changed its content
static const char* const Editor_IsEdited = "IsEdited";

//---------------------------------------------------------------------------
// A track is the same one after a rebuild of the tree if it has the same first file in the same package
static QString Track_Key(const gui_package& Package, const gui_track& Track)
{
    return QString::number(Package.Id) + QLatin1Char('\n') + Track.FileName; // Not the names of the files of the package: there may be many of them
}

//---------------------------------------------------------------------------
// Largest number which fits in the bytes of an unsigned integer field
static quint64 Unsigned_Max(int Size)
{
    return Size <= 0 || Size >= 8 ? (quint64)-1 : (((quint64)1 << (8 * Size)) - 1);
}

//---------------------------------------------------------------------------
// Same value in the files, whatever the way it is written
static bool Value_IsSame(const gui_field& Field, const QString& Left, const QString& Right)
{
    if (Left == Right)
        return true;
    if (Left.isEmpty() || Right.isEmpty())
        return false; // Not set is not a number
    bool Left_IsOk = false, Right_IsOk = false;
    switch (Field.Type)
    {
        case gui_field::Type_Unsigned:
            return Left.toULongLong(&Left_IsOk) == Right.toULongLong(&Right_IsOk) && Left_IsOk && Right_IsOk;
        case gui_field::Type_Float:
            return Left.toFloat(&Left_IsOk) == Right.toFloat(&Right_IsOk) && Left_IsOk && Right_IsOk;
        default:
            return false;
    }
}

//---------------------------------------------------------------------------
// The text of an editor for a value of the files: a line of text for the lines of the value
static QString Value_Edited(const gui_field& Field, const QString& Value)
{
    QString Text = Value;
    if (Field.IsEscaped)
    {
        Text.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
        Text.replace(QLatin1Char('\n'), QLatin1String("\\n"));
        Text.replace(QLatin1Char('\r'), QLatin1String("\\r"));
        Text.replace(QLatin1Char('\t'), QLatin1String("\\t"));
    }
    return Text;
}

//---------------------------------------------------------------------------
// The text of an editor as it will be read back from the files; with a variable, as it is typed (the value is made for each file)
static QString Value_Written(gui_field::type Type, int Size, const QString& Text)
{
    if (Type != gui_field::Type_Unsigned || Text.isEmpty() || GUI_Job::Edit_HasVariable(Text))
        return Text;
    const quint64 Number = Text.toULongLong();
    return Size > 0 && Number == Unsigned_Max(Size) ? QString() : QString::number(Number); // All bits set is how a field which is not set is written
}

//---------------------------------------------------------------------------
// First of the active rule sets (the one which matters the most) a field violates, -1 if none; Message: what its rule expects
// A modified field is checked with its new value: the files will not have another one
static int Field_Violation(const gui_field& Field, const gui_track& Track, int RuleSets, QString* Message = nullptr)
{
    if (Field.Rules.empty())
        return -1;
    if (Field.IsModified)
    {
        if (GUI_Job::Edit_HasVariable(Field.NewValue))
            return -1; // The value of each file is checked when it is written
        int RuleSet = -1;
        const QString Text = GUI_Job::Rules_Check(Track.Flavor, Field.Name, Field.NewValue, RuleSets, &RuleSet);
        if (Message && RuleSet >= 0)
            *Message = Text;
        return RuleSet;
    }
    for (const gui_rule& Rule : Field.Rules)
        if ((RuleSets & (1 << Rule.RuleSet)) && Rule.FileCount)
        {
            if (Message)
                *Message = Rule.Message;
            return Rule.RuleSet;
        }
    return -1;
}

//---------------------------------------------------------------------------
// Mark of a rule set, drawn here: grey square, red octagon, orange triangle then yellow circle, from the requirements of the format to the optional rules
// -1: nothing, with the size of a mark (the texts of the items with and without mark are aligned)
static QIcon RuleSet_Icon(int RuleSet)
{
    static QHash<int, QIcon> Icons;
    const auto Known = Icons.constFind(RuleSet);
    if (Known != Icons.constEnd())
        return Known.value();

    static const QColor Colors[] = { QColor(128, 128, 128), QColor(211, 47, 47), QColor(245, 124, 0), QColor(250, 204, 21) };
    QIcon Icon;
    for (const int Size : { 16, 20, 24, 32, 48, 64 }) // The sizes of the scale factors of the screens
    {
        QPixmap Pixmap(Size, Size);
        Pixmap.fill(Qt::transparent);
        if (RuleSet >= 0)
        {
            const QColor Color = Colors[qMin<int>(RuleSet, sizeof(Colors) / sizeof(*Colors) - 1)];
            const qreal Margin = Size / 8.0;
            const QRectF Rect(Margin, Margin, Size - 2 * Margin, Size - 2 * Margin);
            QPainter Painter(&Pixmap);
            Painter.setRenderHint(QPainter::Antialiasing);
            Painter.setPen(QPen(Color.darker(140), Size / 16.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin)); // Seen on a light and on a dark background
            Painter.setBrush(Color);
            switch (RuleSet)
            {
                case 0:
                    Painter.drawRect(Rect.adjusted(Margin / 2, Margin / 2, -Margin / 2, -Margin / 2));
                    break;
                case 1:
                {
                    QPolygonF Octagon;
                    for (int i = 0; i < 8; i++)
                    {
                        const double Angle = (22.5 + 45 * i) * 3.14159265358979323846 / 180;
                        Octagon << QPointF(Rect.center().x() + Rect.width() / 2 * std::cos(Angle), Rect.center().y() + Rect.height() / 2 * std::sin(Angle));
                    }
                    Painter.drawPolygon(Octagon);
                    break;
                }
                case 2:
                    Painter.drawPolygon(QPolygonF() << QPointF(Rect.center().x(), Rect.top()) << Rect.bottomRight() << Rect.bottomLeft());
                    break;
                default:
                    Painter.drawEllipse(Rect);
            }
        }
        Icon.addPixmap(Pixmap);
    }
    Icons.insert(RuleSet, Icon);
    return Icon;
}

//---------------------------------------------------------------------------
// What the value shown for a field is among the files of its track, and the mark of a field of the structure of the files
static QString Field_Files(const gui_field& Field, const gui_track& Track)
{
    QString Text;
    if (Field.IsModified)
        Text = Track.FileCount > 1 ? GUI_Main_Metadata::tr("all files, not saved") : GUI_Main_Metadata::tr("not saved");
    else if (Field.Kind == gui_field::Kind_Same && Track.IsMetadataPartial)
        Text = GUI_Main_Metadata::tr("first and last files");
    else if (Field.Kind == gui_field::Kind_Sequence)
        Text = GUI_Main_Metadata::tr("first --> last file");
    else if (Field.Kind == gui_field::Kind_Mixed)
        Text = GUI_Main_Metadata::tr("different values");
    if (!Field.IsStructural)
        return Text;
    return Text.isEmpty() ? GUI_Main_Metadata::tr("structure of the file") : GUI_Main_Metadata::tr("%1, structure of the file").arg(Text);
}

//---------------------------------------------------------------------------
// Value in a tool tip, its line ends are kept; only the start of a long one
static QString ToolTip_Value(const QString& Value)
{
    if (Value.isEmpty())
        return QLatin1String("<i>") + GUI_Main_Metadata::tr("not set") + QLatin1String("</i>");
    return GUI_Main_Files::ToolTip_Limit(Value).toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br>"));
}

//---------------------------------------------------------------------------
// Everything known about a field, with the rules of the active rule sets about it
static QString Field_ToolTip(const gui_field& Field, const gui_track& Track, int RuleSets)
{
    QStringList Lines;

    // Name, description
    QString Name = QLatin1String("<b>") + Field.Name.toHtmlEscaped() + QLatin1String("</b>");
    if (!Field.Group.isEmpty())
        Name += QLatin1String(" (") + Field.Group.toHtmlEscaped() + QLatin1Char(')');
    Lines += Name;
    if (!Field.Description.isEmpty())
        Lines += Field.Description.toHtmlEscaped();
    for (const gui_rule& Rule : Field.Rules)
        if (RuleSets & (1 << Rule.RuleSet))
            Lines += GUI_Main_Metadata::tr("%1 rule: %2").arg(GUI_Job::RuleSet_Name(Rule.RuleSet), Rule.Message).toHtmlEscaped();

    // Type and maximum length
    switch (Field.Type)
    {
        case gui_field::Type_Unsigned:
            Lines += Field.Size > 0 ? GUI_Main_Metadata::tr("Unsigned integer, %1 at most (%1 means not set)").arg(Unsigned_Max(Field.Size)) : GUI_Main_Metadata::tr("Unsigned integer");
            break;
        case gui_field::Type_Float:
            Lines += GUI_Main_Metadata::tr("Number");
            break;
        case gui_field::Type_TimeCode:
            Lines += GUI_Main_Metadata::tr("Time code, HH:MM:SS:FF");
            break;
        default:
            Lines += Field.Size > 0 ? GUI_Main_Metadata::tr("Text, %1 bytes at most").arg(Field.Size) : GUI_Main_Metadata::tr("Text");
    }

    // Values
    if (Field.Kind == gui_field::Kind_Same && Track.IsMetadataPartial)
        Lines += GUI_Main_Metadata::tr("Value in the first and last files: %1").arg(ToolTip_Value(Field.First));
    else if (Field.Kind == gui_field::Kind_Same)
        Lines += (!Track.IsMetadataComplete ? GUI_Main_Metadata::tr("Value in all the files read: %1") : Track.FileCount > 1 ? GUI_Main_Metadata::tr("Value in all files: %1") : GUI_Main_Metadata::tr("Value: %1")).arg(ToolTip_Value(Field.First));
    else
    {
        Lines += GUI_Main_Metadata::tr("First file: %1").arg(ToolTip_Value(Field.First));
        Lines += GUI_Main_Metadata::tr("Last file: %1").arg(ToolTip_Value(Field.Last));
        Lines += Field.Kind == gui_field::Kind_Sequence ? GUI_Main_Metadata::tr("The value increases from the first file to the last one") : GUI_Main_Metadata::tr("The files have different values");
    }
    if (Track.IsMetadataPartial && !Field.IsModified)
        Lines += GUI_Main_Metadata::tr("The other files were not read: Actions > Analyze again reads all of them");
    if (Field.IsModified)
    {
        Lines += GUI_Main_Metadata::tr("New value: %1").arg(ToolTip_Value(Field.NewValue));
        if (GUI_Job::Edit_HasVariable(Field.NewValue))
            Lines += GUI_Main_Metadata::tr("The variables are replaced for each file when the metadata is saved; a file whose value is not valid or violates an active rule set is not changed");
        Lines += QLatin1String("<b>") + GUI_Main_Metadata::tr("Modified, not saved") + QLatin1String("</b>");
    }

    // Violations of the rules: by the new value if there is one, else by the files
    if (Field.IsModified)
    {
        QString Message;
        const int RuleSet = Field_Violation(Field, Track, RuleSets, &Message);
        if (RuleSet >= 0)
            Lines += QLatin1String("<b>") + GUI_Main_Metadata::tr("%1 violation by the new value: %2").arg(GUI_Job::RuleSet_Name(RuleSet), Message).toHtmlEscaped() + QLatin1String("</b>");
    }
    else
        for (const gui_rule& Rule : Field.Rules)
            if ((RuleSets & (1 << Rule.RuleSet)) && Rule.FileCount)
            {
                QString Line = GUI_Main_Metadata::tr("%1 violation: %2").arg(GUI_Job::RuleSet_Name(Rule.RuleSet), Rule.Message);
                if (Track.Rules_FileCount > 1)
                    Line += QLatin1String(" (") + GUI_Main_Metadata::tr("%1 of %2 files").arg(Rule.FileCount).arg(Track.Rules_FileCount) + QLatin1Char(')');
                Lines += QLatin1String("<b>") + Line.toHtmlEscaped() + QLatin1String("</b>");
            }

    // Edition
    if (!Field.IsEditable)
        Lines += GUI_Main_Metadata::tr("Can not be edited");
    else if (Field.IsStructural)
        Lines += GUI_Main_Metadata::tr("Describes the structure of the files: a wrong value makes them unreadable");

    return QLatin1String("<qt>") + Lines.join(QLatin1String("<br>")) + QLatin1String("</qt>");
}

//---------------------------------------------------------------------------
// Why the fields of a package can not be edited for the moment
static QString Busy_Text()
{
    return GUI_Main_Metadata::tr("The package is in the queue, or it is being saved or analyzed: its fields can not be modified now");
}

//---------------------------------------------------------------------------
// Color of the texts of the view over the color of its background, with this opacity in percent
static QColor Color_Mix(const QPalette& Palette, int Percent)
{
    const QColor Text = Palette.color(QPalette::Text);
    const QColor Base = Palette.color(QPalette::Base);
    return QColor((Text.red() * Percent + Base.red() * (100 - Percent)) / 100,
                  (Text.green() * Percent + Base.green() * (100 - Percent)) / 100,
                  (Text.blue() * Percent + Base.blue() * (100 - Percent)) / 100);
}

//---------------------------------------------------------------------------
// Texts and look of the item of a field
static void Field_Show(QTreeWidgetItem* Item, const gui_field& Field, const gui_track& Track, const QPalette& Palette, int RuleSets)
{
    // A cell without value says it, else nothing shows that there is a field to set
    const bool HasValue = Field.HasValue();
    Item->setText(Column_Field, Field.Name);
    Item->setText(Column_Value, HasValue ? Field.Display() : GUI_Main_Metadata::tr("not set"));
    Item->setData(Column_Value, Role_Value, HasValue ? Field.Display() : QString());
    Item->setText(Column_Files, Field_Files(Field, Track));

    // Mark of the rule set which is violated, at the place it has for all the fields of a track having rules
    const int Violation = Field_Violation(Field, Track, RuleSets);
    Item->setData(Column_Field, Role_RuleSet, Violation);
    Item->setIcon(Column_Field, Track.HasRules ? RuleSet_Icon(Violation) : QIcon());

    const QString ToolTip = Field_ToolTip(Field, Track, RuleSets);
    for (int i = 0; i < Column_Max; i++)
    {
        // Modified: bold. Not as the other ones (the name of a field of the structure, a text which is not a value): italic
        const bool IsItalic = i == Column_Field ? Field.IsStructural : (i == Column_Value && !HasValue);
        if (Field.IsModified || IsItalic)
        {
            QFont Font;
            if (Field.IsModified)
                Font.setBold(true);
            if (IsItalic)
                Font.setItalic(true);
            Item->setFont(i, Font);
        }
        else
            Item->setData(i, Qt::FontRole, QVariant());
        if (Field.IsModified)
        {
            // Green, with a text which can be read on it whatever the colors of the system
            Item->setBackground(i, QColor(144, 238, 144));
            Item->setForeground(i, QColor(0, 0, 0));
        }
        else
        {
            Item->setData(i, Qt::BackgroundRole, QVariant());
            Item->setData(i, Qt::ForegroundRole, QVariant());
        }
        Item->setToolTip(i, ToolTip);
    }
    if (Field.IsModified)
        return;
    if (!Field.IsEditable)
        Item->setForeground(Column_Value, Color_Mix(Palette, 55)); // Lighter, as what can not be changed, but it is content to read: not as light as a disabled text
    else if (!HasValue)
        Item->setForeground(Column_Value, Palette.color(QPalette::PlaceholderText));
}

//---------------------------------------------------------------------------
// Item of the track of an item
static const QTreeWidgetItem* Item_Track_Get(const QTreeWidgetItem* Item)
{
    while (Item && Item->type() != Item_Track)
        Item = Item->parent();
    return Item;
}
static QTreeWidgetItem* Item_Track_Get(QTreeWidgetItem* Item)
{
    while (Item && Item->type() != Item_Track)
        Item = Item->parent();
    return Item;
}

//***************************************************************************
// Validators of the editors
// An empty text is accepted, the field is not set, unless a rule expects a value.
// No key is refused (the text would not be what was typed, without a word):
// a text which is not valid stays, shown as such, and can not be validated
//***************************************************************************

//---------------------------------------------------------------------------
static bool IsDigit(QChar Char)
{
    return Char >= QLatin1Char('0') && Char <= QLatin1Char('9');
}

//---------------------------------------------------------------------------
// Line ends and tabs come with a text copied from a list or from a table, they are not content:
// removed at the ends of the text, one space inside it. IsFollowed: the text is the start of a longer one
static QString Text_Clean(const QString& Text, bool IsFollowed)
{
    QString Result;
    Result.reserve(Text.size());
    bool IsPending = false; // Some were met since the last character taken
    for (const QChar Char : Text)
    {
        if (Char == QLatin1Char('\n') || Char == QLatin1Char('\r') || Char == QLatin1Char('\t'))
        {
            IsPending = true;
            continue;
        }
        if (IsPending && !Result.isEmpty())
            Result += QLatin1Char(' ');
        IsPending = false;
        Result += Char;
    }
    if (IsPending && IsFollowed && !Result.isEmpty())
        Result += QLatin1Char(' ');
    return Result;
}

//---------------------------------------------------------------------------
class GUI_Main_Metadata_Validator : public QValidator
{
public:
    explicit GUI_Main_Metadata_Validator(QObject* Parent) : QValidator(Parent) {}

    State validate(QString& Input, int& Position) const override
    {
        if (Input.contains(QLatin1Char('\n')) || Input.contains(QLatin1Char('\r')) || Input.contains(QLatin1Char('\t')))
        {
            Position = (int)Text_Clean(Input.left(Position), !Text_Clean(Input.mid(Position), false).isEmpty()).size();
            Input = Text_Clean(Input, false);
        }
        return Check_All(Input, Position).isEmpty() ? Acceptable : Intermediate;
    }

    // What is wrong with the text of the editor, empty if the text is valid
    QString Problem(QString Text) const
    {
        int Position = 0;
        return Check_All(Text, Position);
    }

    // Same for a text which is not typed in an editor (e.g. the value of a template), changed to what is meant as the editor does
    QString Problem_Fix(QString& Text) const
    {
        int Position = (int)Text.size();
        Text = Text_Clean(Text, false);
        return Check_All(Text, Position);
    }

    // What the active rule sets refuse in a text which is valid for the field, empty if nothing; no function if the field has no rule
    std::function<QString(const QString& Text)> Rules;

protected:
    // What is wrong with the text, empty if it is valid. The text may be changed to what is meant, where it is seen at once
    virtual QString Check(QString& Input, int& Position) const = 0;

private:
    QString Check_All(QString& Input, int& Position) const
    {
        const QString Problem = Check(Input, Position);
        return Problem.isEmpty() && Rules && !GUI_Job::Edit_HasVariable(Input) ? Rules(Input) : Problem; // The value of each file is checked against the rules when a value with a variable is written
    }
};

//---------------------------------------------------------------------------
// Decimal digits, and the number fits in the bytes of the field
class GUI_Main_Metadata_Validator_Unsigned : public GUI_Main_Metadata_Validator
{
public:
    GUI_Main_Metadata_Validator_Unsigned(quint64 Max_, QObject* Parent) : GUI_Main_Metadata_Validator(Parent), Max(Max_) {}

protected:
    QString Check(QString& Input, int&) const override
    {
        if (GUI_Job::Edit_HasVariable(Input))
        {
            // As the library accepts it: digits around the variables, the number of each file is checked when it is written
            for (const QChar Char : GUI_Job::Edit_Variables(Input, QStringLiteral("1"), 1, 1))
                if (!IsDigit(Char))
                    return GUI_Main_Metadata::tr("Only digits around the variables: the value is a number from 0 to %1 for each file").arg(Max);
            return QString();
        }
        for (const QChar Char : Input)
            if (!IsDigit(Char))
                return GUI_Main_Metadata::tr("Only digits: the value is a number from 0 to %1").arg(Max);
        bool IsOk = true;
        if (!Input.isEmpty() && (Input.toULongLong(&IsOk) > Max || !IsOk))
            return GUI_Main_Metadata::tr("Too large: %1 at most").arg(Max);
        return QString();
    }

private:
    quint64                     Max;
};

//---------------------------------------------------------------------------
// Decimal number as the C library reads it (the library uses it), which can be stored in the 32 bits of the field
class GUI_Main_Metadata_Validator_Float : public GUI_Main_Metadata_Validator
{
public:
    explicit GUI_Main_Metadata_Validator_Float(QObject* Parent) : GUI_Main_Metadata_Validator(Parent) {}

protected:
    QString Check(QString& Input, int&) const override
    {
        Input.replace(QLatin1Char(','), QLatin1Char('.')); // The decimal separator of many keyboards
        if (Input.isEmpty())
            return QString();

        // Sign, digits with at most one point, exponent
        int Pos = 0;
        const auto Sign = [&]()
        {
            if (Pos < Input.size() && (Input.at(Pos) == QLatin1Char('+') || Input.at(Pos) == QLatin1Char('-')))
                Pos++;
        };
        const auto Digits = [&]()
        {
            const int Begin = Pos;
            while (Pos < Input.size() && IsDigit(Input.at(Pos)))
                Pos++;
            return Pos - Begin;
        };
        Sign();
        int Count = Digits();
        if (Pos < Input.size() && Input.at(Pos) == QLatin1Char('.'))
        {
            Pos++;
            Count += Digits();
        }
        if (Count && Pos < Input.size() && (Input.at(Pos) == QLatin1Char('e') || Input.at(Pos) == QLatin1Char('E')))
        {
            Pos++;
            Sign();
            Count = Digits();
        }
        if (!Count || Pos < Input.size())
            return GUI_Main_Metadata::tr("Not a number (examples: 24, 23.976, -0.5, 1.5e3)");

        // The conversion gives an infinite value or 0 for a number which is out of its own range
        const double Value = Input.toDouble();
        if (Value < -FLT_MAX || Value > FLT_MAX)
            return GUI_Main_Metadata::tr("Too large for the field");
        if (Value > -FLT_MIN && Value < FLT_MIN)
            for (const QChar Char : Input)
            {
                if (Char == QLatin1Char('e') || Char == QLatin1Char('E'))
                    break;
                if (Char >= QLatin1Char('1') && Char <= QLatin1Char('9'))
                    return GUI_Main_Metadata::tr("Too close to 0 for the field"); // The C library rejects it
            }
        return QString();
    }
};

//---------------------------------------------------------------------------
// HH:MM:SS:FF with decimal digits, the only form the library reads as a time code
class GUI_Main_Metadata_Validator_TimeCode : public GUI_Main_Metadata_Validator
{
public:
    explicit GUI_Main_Metadata_Validator_TimeCode(QObject* Parent) : GUI_Main_Metadata_Validator(Parent) {}

protected:
    QString Check(QString& Input, int& Position) const override
    {
        bool IsRegular = true; // Digits and separators are at their places so far
        for (int i = 0; i < Input.size() && IsRegular; i++)
        {
            const QChar Char = Input.at(i);
            if (i % 3 != 2)
                IsRegular = IsDigit(Char); // Else a digit was removed or something else was typed: the text is not changed
            else if (IsDigit(Char))
            {
                // The separator is typed for the user
                Input.insert(i, QLatin1Char(':'));
                if (Position > i)
                    Position++;
            }
            else if (Char == QLatin1Char(';') || Char == QLatin1Char('.') || Char == QLatin1Char(','))
                Input[i] = QLatin1Char(':'); // The separators of other notations of a time code
            else
                IsRegular = Char == QLatin1Char(':');
        }
        if (Input.isEmpty())
            return QString();
        if (!IsRegular || Input.size() != 11)
            return GUI_Main_Metadata::tr("Not a time code: HH:MM:SS:FF, 2 digits each");
        const auto Part = [&](int Pos) { return Input.at(Pos).digitValue() * 10 + Input.at(Pos + 1).digitValue(); };
        if (Part(0) > 23)
            return GUI_Main_Metadata::tr("Hours: 23 at most");
        if (Part(3) > 59)
            return GUI_Main_Metadata::tr("Minutes: 59 at most");
        if (Part(6) > 59)
            return GUI_Main_Metadata::tr("Seconds: 59 at most");
        return QString();
    }
};

//---------------------------------------------------------------------------
// Text which the library can receive (local 8-bit encoding, as its file names), which fits in the bytes of the field
// and which is read back as it is written
class GUI_Main_Metadata_Validator_Text : public GUI_Main_Metadata_Validator
{
public:
    GUI_Main_Metadata_Validator_Text(int Size_, bool IsEscaped_, QObject* Parent) : GUI_Main_Metadata_Validator(Parent), Size(Size_), IsEscaped(IsEscaped_) {}

protected:
    QString Check(QString& Input, int&) const override
    {
        for (int i = 0; i < Input.size(); i++)
        {
            // Character by character, for the name of the one which is not valid
            if (IsEscaped && Input.at(i) == QLatin1Char('\\'))
            {
                // Escape sequence, for the characters of the lines
                i++;
                if (i >= Input.size() || !QStringLiteral("nrt\\").contains(Input.at(i)))
                    return GUI_Main_Metadata::tr("After \\: n (new line), r (carriage return), t (tab) or \\ (the character \\) only");
                continue;
            }
            if (Input.at(i).unicode() < 0x20 || Input.at(i).unicode() == 0x7F)
                return GUI_Main_Metadata::tr("A control character (code %1) can not be written").arg((int)Input.at(i).unicode()); // As a number whatever the version of Qt
            const QString Char = Input.mid(i, Input.at(i).isHighSurrogate() ? 2 : 1);
            i += Char.size() - 1;
            const QByteArray Bytes = Char.toLocal8Bit();
            if (QString::fromLocal8Bit(Bytes) != Char)
                return GUI_Main_Metadata::tr("The character '%1' can not be written: it is not in the character set of the system").arg(Char);
            if (Bytes.contains('\xFF'))
                return GUI_Main_Metadata::tr("The character '%1' can not be written: its code (255) is the end of a text in the files").arg(Char);
        }
        const int Bytes_Count = (int)Input.toLocal8Bit().size();
        if (Size > 0 && Bytes_Count > Size && !GUI_Job::Edit_HasVariable(Input)) // With a variable the length depends on the file, it is checked when the value is written
            return GUI_Main_Metadata::tr("Too long: %1 bytes, %2 at most").arg(Bytes_Count).arg(Size);
        return QString();
    }

private:
    int                         Size;
    bool                        IsEscaped;
};

//---------------------------------------------------------------------------
// Validator of the values of a field, with the rules of the active rule sets about it: a value violating one of them is refused,
// as an edit of the command line with these rule sets refuses it. Placeholder: what an empty editor of the field says
static GUI_Main_Metadata_Validator* Validator_Create(const gui_field& Field, const gui_track* Track, int RuleSets, QObject* Parent, QString* Placeholder = nullptr)
{
    GUI_Main_Metadata_Validator* Validator;
    QString Text;
    switch (Field.Type)
    {
        case gui_field::Type_Unsigned:
            Validator = new GUI_Main_Metadata_Validator_Unsigned(Unsigned_Max(Field.Size), Parent);
            Text = GUI_Main_Metadata::tr("Not set (number from 0 to %1)").arg(Unsigned_Max(Field.Size));
            break;
        case gui_field::Type_Float:
            Validator = new GUI_Main_Metadata_Validator_Float(Parent);
            Text = GUI_Main_Metadata::tr("Not set (number)");
            break;
        case gui_field::Type_TimeCode:
            Validator = new GUI_Main_Metadata_Validator_TimeCode(Parent);
            Text = GUI_Main_Metadata::tr("Not set (HH:MM:SS:FF)");
            break;
        default:
            Validator = new GUI_Main_Metadata_Validator_Text(Field.Size, Field.IsEscaped, Parent);
            Text = Field.Size > 0 ? GUI_Main_Metadata::tr("Not set (text, %1 bytes at most)").arg(Field.Size) : Field.IsEscaped ? GUI_Main_Metadata::tr("Not set (text, \\n for a new line)") : GUI_Main_Metadata::tr("Not set (text)");
    }
    if (Placeholder)
        *Placeholder = Text;

    if (Track && RuleSets && !Field.Rules.empty())
    {
        const QString Flavor = Track->Flavor;
        const QString Name = Field.Name;
        const gui_field::type Type = Field.Type;
        const int Size = Field.Size;
        Validator->Rules = [Flavor, Name, Type, Size, RuleSets](const QString& Value)
        {
            int RuleSet = -1;
            const QString Message = GUI_Job::Rules_Check(Flavor, Name, Value_Written(Type, Size, Value), RuleSets, &RuleSet);
            return RuleSet < 0 ? QString() : GUI_Main_Metadata::tr("Refused by the %1 rules: %2").arg(GUI_Job::RuleSet_Name(RuleSet), Message);
        };
    }
    return Validator;
}

//---------------------------------------------------------------------------
// What is wrong with a value of a field which is not typed in its editor (e.g. the value of a template), empty if the editor would accept it;
// the value is changed to what is meant, as the editor does
static QString Value_Problem(const gui_field& Field, const gui_track& Track, int RuleSets, QString& Value)
{
    QObject Owner;
    return Validator_Create(Field, &Track, RuleSets, &Owner)->Problem_Fix(Value);
}

//***************************************************************************
// GUI_Main_Metadata_Tree: the tree of the view
//***************************************************************************

class GUI_Main_Metadata_Tree : public QTreeWidget
{
public:
    explicit GUI_Main_Metadata_Tree(GUI_Main_Metadata* View_) : QTreeWidget(View_), View(View_) {}

    QString                     Hint; // Shown in place of the content when there is none

    // Not public in the tree of Qt (in all its versions)
    QTreeWidgetItem*            Item(const QModelIndex& Index) const { return itemFromIndex(Index); }
    int                         Column_Width(int Column) const { return qMax(sizeHintForColumn(Column), header()->sectionSizeHint(Column)); } // Needed by the fields and the title
    int                         Text_Width(const QString& Text, bool IsBold, bool IsItalic = false) const; // Needed by a cell for this text

protected:
    bool                        edit(const QModelIndex& Index, EditTrigger Trigger, QEvent* Event) override;
    void                        changeEvent(QEvent* Event) override;
    void                        drawRow(QPainter* Painter, const QStyleOptionViewItem& Option, const QModelIndex& Index) const override;
    void                        keyPressEvent(QKeyEvent* Event) override;
    void                        mouseReleaseEvent(QMouseEvent* Event) override;
    void                        contextMenuEvent(QContextMenuEvent* Event) override;
    void                        paintEvent(QPaintEvent* Event) override;
    void                        resizeEvent(QResizeEvent* Event) override;

private:
    GUI_Main_Metadata*          View;
    QPersistentModelIndex       Busy_Clicked; // Value which was double-clicked while it can not be edited

    void                        Busy_Show(const QModelIndex& Index); // Why the value can not be edited, at its place
};

//---------------------------------------------------------------------------
int GUI_Main_Metadata_Tree::Text_Width(const QString& Text, bool IsBold, bool IsItalic) const
{
    // As the style does for the text of an item
    QFont Font = font();
    Font.setBold(IsBold);
    Font.setItalic(IsItalic);
    return QFontMetrics(Font).horizontalAdvance(Text) + 2 * (style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, this) + 1);
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata_Tree::edit(const QModelIndex& Index, EditTrigger Trigger, QEvent* Event)
{
    // Only the value of a field which can be changed, from any column of its line
    const gui_field* Field = View->Field_Get(itemFromIndex(Index));
    if (!Field || !Field->IsEditable)
        return false;
    const QModelIndex Index_Value = Index.sibling(Index.row(), Column_Value);
    if (View->IsBusy(itemFromIndex(Index)))
    {
        if (Trigger == DoubleClicked)
            Busy_Clicked = Index_Value; // Said when the button is released: it hides the tool tips
        else if (Trigger == EditKeyPressed)
            Busy_Show(Index_Value);
        return false;
    }
    return QTreeWidget::edit(Index_Value, Trigger, Event);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::Busy_Show(const QModelIndex& Index)
{
    const QRect Rect = visualRect(Index);
    QToolTip::showText(viewport()->mapToGlobal(QPoint(Rect.left(), Rect.center().y())), Busy_Text(), viewport());
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::mouseReleaseEvent(QMouseEvent* Event)
{
    QTreeWidget::mouseReleaseEvent(Event);

    if (Busy_Clicked.isValid())
        Busy_Show(Busy_Clicked);
    Busy_Clicked = QPersistentModelIndex();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::changeEvent(QEvent* Event)
{
    QTreeWidget::changeEvent(Event);

    // Here, not in the view: the colors are the ones of the tree, which gets the new palette after the view
    if (Event->type() == QEvent::PaletteChange)
        View->Palette_Changed();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::drawRow(QPainter* Painter, const QStyleOptionViewItem& Option, const QModelIndex& Index) const
{
    const QTreeWidgetItem* Item_ = itemFromIndex(Index);
    if (!Item_ || Item_->type() == Item_Field || Item_->type() == Item_Rules)
    {
        QTreeWidget::drawRow(Painter, Option, Index);
        return;
    }

    // Tracks and groups are titles: a band on the whole line, the place of the branches included, and a line over a track
    const bool IsTrack = Item_->type() == Item_Track;
    const QRect Line(0, Option.rect.top(), viewport()->width(), Option.rect.height());
    Painter->fillRect(Line, Color_Mix(palette(), IsTrack ? 12 : 6));
    QTreeWidget::drawRow(Painter, Option, Index);
    if (IsTrack)
        Painter->fillRect(QRect(Line.left(), Line.top(), Line.width(), 1), Color_Mix(palette(), 32));
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::keyPressEvent(QKeyEvent* Event)
{
    if (Event->key() == Qt::Key_Delete || Event->key() == Qt::Key_Backspace)
    {
        // A modified value is reverted. These keys never start the editing of a value: it would be emptied
        View->Field_Revert(currentItem());
        Event->accept();
        return;
    }
    if (Event->matches(QKeySequence::Copy) && View->Field_Copy(currentItem()))
    {
        Event->accept();
        return;
    }
    if ((Event->key() == Qt::Key_Return || Event->key() == Qt::Key_Enter) && state() != EditingState && edit(currentIndex(), EditKeyPressed, nullptr))
    {
        // The key which ends the editing of a value also starts it
        // (not while editing: the key of the editor comes here after it. The key is not given to the new editor: it would end the editing at once)
        Event->accept();
        return;
    }

    QTreeWidget::keyPressEvent(Event);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::contextMenuEvent(QContextMenuEvent* Event)
{
    // From the keyboard: for the current item, the mouse may be anywhere
    const bool IsMouse = Event->reason() == QContextMenuEvent::Mouse;
    QTreeWidgetItem* Item_ = IsMouse ? itemAt(Event->pos()) : currentItem();
    if (!Item_)
        return;
    View->Menu_Show(Item_, IsMouse ? Event->globalPos() : viewport()->mapToGlobal(visualItemRect(Item_).center()));
    Event->accept();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::paintEvent(QPaintEvent* Event)
{
    QTreeWidget::paintEvent(Event);

    // Nothing to show: why is said where the content would be
    if (!Hint.isEmpty())
        GUI_Main_Files::Hint_Paint(this, Hint);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Tree::resizeEvent(QResizeEvent* Event)
{
    QTreeWidget::resizeEvent(Event);

    View->Columns_Fit();
}

//***************************************************************************
// GUI_Main_Metadata_Delegate: look of the items, editor of the value of a field
//***************************************************************************

class GUI_Main_Metadata_Delegate : public QStyledItemDelegate
{
public:
    explicit GUI_Main_Metadata_Delegate(GUI_Main_Metadata* View_) : QStyledItemDelegate(View_), View(View_) {}

    mutable QPointer<QLineEdit> Editor_Open;            // Editor of a value, nullptr when none is open

    // The text of the open editor is taken and the editor closed; false if the text is not valid (the editor stays, why is shown)
    bool                        Editor_Close();

    void                        paint(QPainter* Painter, const QStyleOptionViewItem& Option, const QModelIndex& Index) const override;
    QWidget*                    createEditor(QWidget* Parent, const QStyleOptionViewItem& Option, const QModelIndex& Index) const override;
    void                        setEditorData(QWidget* Editor, const QModelIndex& Index) const override;
    void                        setModelData(QWidget* Editor, QAbstractItemModel* Model, const QModelIndex& Index) const override;
    void                        updateEditorGeometry(QWidget* Editor, const QStyleOptionViewItem& Option, const QModelIndex& Index) const override;
    void                        destroyEditor(QWidget* Editor, const QModelIndex& Index) const override;

protected:
    bool                        eventFilter(QObject* Object, QEvent* Event) override;
    void                        initStyleOption(QStyleOptionViewItem* Option, const QModelIndex& Index) const override;

private:
    GUI_Main_Metadata*          View;
};

//---------------------------------------------------------------------------
// What is wrong with the text of an editor (its tool tip), shown under it without waiting for the mouse; hidden if nothing is wrong
static void Problem_Show(QWidget* Editor)
{
    QToolTip::showText(Editor->mapToGlobal(QPoint(0, Editor->height() / 2)), Editor->toolTip(), Editor);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::paint(QPainter* Painter, const QStyleOptionViewItem& Option, const QModelIndex& Index) const
{
    if (Index.parent().isValid() || Index.column() != Column_Field)
    {
        QStyledItemDelegate::paint(Painter, Option, Index);
        return;
    }

    // Track: its line is one cell, with its title at the start and the count of its files at the end,
    // under the title of its column if this column is wide enough for it
    const QModelIndex Index_Files = Index.sibling(Index.row(), Column_Files);
    QStyleOptionViewItem Option_Title = Option;
    initStyleOption(&Option_Title, Index);
    QStyleOptionViewItem Option_Files = Option;
    initStyleOption(&Option_Files, Index_Files);
    const QRect Line = Option.rect;
    const int Files_Wanted = QStyledItemDelegate::sizeHint(Option, Index_Files).width();
    int Files_Width = qMin(View->Tree->columnWidth(Column_Files), Line.width());
    if (Files_Width < Files_Wanted)
        Files_Width = qMin(Files_Wanted, Line.width() * 2 / 3); // The title keeps a part of the line
    Option_Title.rect = QStyle::visualRect(Option.direction, Line, QRect(Line.left(), Line.top(), Line.width() - Files_Width, Line.height()));
    Option_Files.rect = QStyle::visualRect(Option.direction, Line, QRect(Line.left() + Line.width() - Files_Width, Line.top(), Files_Width, Line.height()));
    Option_Title.viewItemPosition = QStyleOptionViewItem::Beginning;
    Option_Files.viewItemPosition = QStyleOptionViewItem::End;
    Option_Files.state &= ~QStyle::State_HasFocus; // Once for the line, with the title
    const QWidget* Widget = Option.widget;
    QStyle* Style = Widget ? Widget->style() : QApplication::style();
    Style->drawControl(QStyle::CE_ItemViewItem, &Option_Title, Painter, Widget);
    Style->drawControl(QStyle::CE_ItemViewItem, &Option_Files, Painter, Widget);
}

//---------------------------------------------------------------------------
QWidget* GUI_Main_Metadata_Delegate::createEditor(QWidget* Parent, const QStyleOptionViewItem&, const QModelIndex& Index) const
{
    const gui_field* Field = View->Field_Get(View->Tree->Item(Index));
    if (!Field || !Field->IsEditable || Index.column() != Column_Value || View->IsBusy(View->Tree->Item(Index)))
        return nullptr;

    // A text, checked while it is typed. The empty editor says what an empty text means
    QLineEdit* Editor = new QLineEdit(Parent);
    Editor->setFrame(Editor->style()->styleHint(QStyle::SH_ItemView_DrawDelegateFrame, nullptr, Editor));
    QString Placeholder;
    GUI_Main_Metadata_Validator* Validator = Validator_Create(*Field, View->Track_Get(View->Tree->Item(Index)), View->Main->Options.RuleSets(), Editor, &Placeholder);
    Editor->setPlaceholderText(Field->IsBinary && !Field->IsModified ? GUI_Main_Metadata::tr("Binary data: a text replaces it") : Placeholder);
    Editor->setValidator(Validator);

    // A text which is not valid is seen at once, what is wrong with it is its tool tip: the Enter key does nothing with it
    const QColor Color_Normal = Editor->palette().color(QPalette::Text);
    const QColor Color_Refused = GUI_Main_Files::Color_Error(Editor->palette());
    QObject::connect(Editor, &QLineEdit::textChanged, Editor, [Editor, Validator, Color_Normal, Color_Refused](const QString& Text)
    {
        const QString Problem_Before = Editor->toolTip();
        const QString Problem = Validator->Problem(Text);
        QPalette Palette = Editor->palette();
        Palette.setColor(QPalette::Text, Problem.isEmpty() ? Color_Normal : Color_Refused);
        Editor->setPalette(Palette);
        Editor->setToolTip(GUI_Main_Files::ToolTip_Text(Problem));
        if (!Problem_Before.isEmpty() && QToolTip::isVisible() && QToolTip::text() == Problem_Before)
            Problem_Show(Editor); // It was about the previous text
    });
    QObject::connect(Editor, &QLineEdit::textEdited, Editor, [this, Editor]()
    {
        if (Editor->property(Editor_IsEdited).toBool())
            return;
        Editor->setProperty(Editor_IsEdited, true);
        View->Main->Menu_Update(); // The value being typed can be saved
    });
    Editor_Open = Editor;
    return Editor;
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::setEditorData(QWidget* Editor, const QModelIndex& Index) const
{
    // The value if there is one for all files, else nothing: the files have several values, or binary data which is not a text to edit
    const gui_field* Field = View->Field_Get(View->Tree->Item(Index));
    QLineEdit* Edit = qobject_cast<QLineEdit*>(Editor);
    if (!Field || !Edit)
        return;
    if (Field->IsModified)
        Edit->setText(Field->NewValue);
    else if (Field->Kind == gui_field::Kind_Same && !Field->IsBinary)
        Edit->setText(Value_Edited(*Field, Field->First));
    else
        Edit->clear();
    if (Edit->text().isEmpty())
        Q_EMIT Edit->textChanged(QString()); // No change of the text of a new editor: a rule may refuse a field which is not set, it is said as for another text
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::setModelData(QWidget* Editor, QAbstractItemModel*, const QModelIndex& Index) const
{
    // Not from an editor which was only looked at: the text it starts with is not always the value (several values in the files)
    const QLineEdit* Edit = qobject_cast<QLineEdit*>(Editor);
    if (!Edit || !Edit->hasAcceptableInput() || !Edit->property(Editor_IsEdited).toBool())
        return;
    View->Field_Edit(View->Tree->Item(Index), Edit->text());
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::updateEditorGeometry(QWidget* Editor, const QStyleOptionViewItem& Option, const QModelIndex&) const
{
    Editor->setGeometry(Option.rect);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::destroyEditor(QWidget* Editor, const QModelIndex& Index) const
{
    // What was wrong with its text does not stay on the screen without it
    if (!Editor->toolTip().isEmpty() && QToolTip::isVisible() && QToolTip::text() == Editor->toolTip())
        QToolTip::hideText();
    if (Editor_Open == Editor)
        Editor_Open = nullptr; // It is deleted later
    if (Editor->property(Editor_IsEdited).toBool())
        QTimer::singleShot(0, View->Main, &GUI_Main::Menu_Update); // Its text can not be saved any more; later: the view may be changing

    QStyledItemDelegate::destroyEditor(Editor, Index);
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata_Delegate::Editor_Close()
{
    const QPointer<QLineEdit> Editor = Editor_Open;
    if (!Editor)
        return true;
    if (!Editor->hasAcceptableInput() && !Editor->property(Editor_IsEdited).toBool())
    {
        // Only looked at: the value of the files may violate a rule, it is not a text to correct before the action
        Q_EMIT closeEditor(Editor);
        return true;
    }
    if (!Editor->hasAcceptableInput())
    {
        Editor->setFocus(Qt::OtherFocusReason); // The user corrects it or leaves it with Escape
        Problem_Show(Editor);
        return false;
    }
    Q_EMIT commitData(Editor);
    if (Editor) // A question may have been asked meanwhile
        Q_EMIT closeEditor(Editor);
    return true;
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata_Delegate::eventFilter(QObject* Object, QEvent* Event)
{
    if (Event->type() == QEvent::KeyPress)
    {
        // The keys which validate do nothing with a text which is not valid: why is said at once
        const int Key = static_cast<QKeyEvent*>(Event)->key();
        QLineEdit* Editor = qobject_cast<QLineEdit*>(Object);
        if ((Key == Qt::Key_Enter || Key == Qt::Key_Return || Key == Qt::Key_Tab || Key == Qt::Key_Backtab) && Editor && !Editor->hasAcceptableInput())
            Problem_Show(Editor);
    }
    else if (Event->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent*>(Event)->matches(QKeySequence::Save))
    {
        // The value being typed is part of what the user saves: nothing is saved without it
        if (Object == Editor_Open && !Editor_Close())
        {
            Event->accept(); // The key is for the editor, not a shortcut
            return true;
        }
        return false;
    }

    return QStyledItemDelegate::eventFilter(Object, Event);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata_Delegate::initStyleOption(QStyleOptionViewItem* Option, const QModelIndex& Index) const
{
    QStyledItemDelegate::initStyleOption(Option, Index);

    // Tracks: when the view is too narrow the name of the track, at the end of the text, is more useful than the middle of the text
    // (not when the count of modified fields is after it)
    if (!Index.parent().isValid() && Index.column() == Column_Field && Option->text == Index.data(Role_Title).toString())
        Option->textElideMode = Qt::ElideMiddle;

    GUI_Main_Files::FocusFrame_Hide(Option);
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
GUI_Main_Metadata::GUI_Main_Metadata(GUI_Main* Main_)
    : QWidget(Main_)
    , Main(Main_)
{
    // Filter
    Filter = new QLineEdit(this);
    Filter->setPlaceholderText(tr("Filter fields"));
    Filter->setAccessibleName(tr("Filter on the name or the value of the fields"));
    Filter->setClearButtonEnabled(true);
    Filter->setAcceptDrops(false); // The files dropped there are opened too
    Filter->installEventFilter(this);
    Filter->setMaximumWidth(24 * fontMetrics().height()); // As the filter of the Files view
    Filter->setToolTip(GUI_Main_Files::ToolTip_Text(tr("Only the fields having this text in their name or in their value are shown")));
    connect(Filter, &QLineEdit::textChanged, this, [this]()
    {
        Filter_Apply();
    });
    connect(Filter, &QLineEdit::returnPressed, this, [this]() { Tree->setFocus(); });
    Violations = new QCheckBox(tr("Violations only"), this);
    Violations->setToolTip(GUI_Main_Files::ToolTip_Text(tr("Only the fields violating a rule of the active rule sets are shown (the rule sets are chosen in %1 > Rules)").arg(GUI_Options::Preferences_Path())));
    connect(Violations, &QCheckBox::toggled, this, [this]()
    {
        Filter_Apply();
    });
    Templates = new QPushButton(tr("Templates"), this);
    Templates->setToolTip(GUI_Main_Files::ToolTip_Text(tr("Templates of values: a template sets its values as modified values of the fields of a track, the modified values of a track can be saved as a template")));
    Templates->setMenu(new QMenu(Templates));
    Templates->menu()->setToolTipsVisible(true);
    connect(Templates->menu(), &QMenu::aboutToShow, this, &GUI_Main_Metadata::Templates_Menu);

    // How to edit, for who does not know that the values can be changed
    Help = new QLabel(this);
    Help->setAlignment(Qt::AlignLeft | Qt::AlignVCenter); // Over the start of the values
    Help->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // No minimum width for the window from it
    Help_Color();

    // Tree
    Tree = new GUI_Main_Metadata_Tree(this);
    Tree->setColumnCount(Column_Max);
    Tree->setHeaderLabels(QStringList() << tr("Field") << tr("Value") << tr("Files"));
    Tree->headerItem()->setToolTip(Column_Value, GUI_Main_Files::ToolTip_Text(tr("Value of the field in the files of the track: one value if all the files have the same one, else the values of the first file and of the last file")));
    Tree->headerItem()->setToolTip(Column_Files, GUI_Main_Files::ToolTip_Text(tr("Count of files of the track. For a field: what its value is among them, and whether the field describes the structure of the file (a wrong value makes the file unreadable)")));
    Tree->setItemDelegate(new GUI_Main_Metadata_Delegate(this));
    Tree->setSelectionMode(QAbstractItemView::SingleSelection);
    Tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    Tree->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
    Tree->setAlternatingRowColors(false); // The bands of the tracks and of the groups are the structure of the list
    Tree->setUniformRowHeights(true);
    Tree->setSortingEnabled(false);
    Tree->header()->setSectionsMovable(false);
    Tree->header()->setStretchLastSection(false);
    Tree->header()->setSectionResizeMode(Column_Value, QHeaderView::Stretch); // Values take what the other columns do not need
    connect(Tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* Item)
    {
        if (!Updating && !Filter_IsSet())
            Collapsed.insert(Item->data(Column_Field, Role_Key).toString());
    });
    connect(Tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* Item)
    {
        if (Updating)
            return;
        if (!Filter_IsSet())
            Collapsed.remove(Item->data(Column_Field, Role_Key).toString());
        Columns_Measure(); // More values are shown
        Columns_Fit();
    });
    connect(Tree->header(), &QHeaderView::sectionResized, this, [this](int Column)
    {
        // A width set by the user, for the content which is shown
        if (Columns_Fitting || !Columns_Wanted_Field || !isVisible())
            return;
        if (Column == Column_Field)
            Columns_User_Field = true;
        if (Column == Column_Files)
            Columns_User_Files = true;
    });

    // Layout
    QHBoxLayout* Top = new QHBoxLayout();
    Top->setContentsMargins(6, 6, 6, 6);
    Top->setSpacing(12);
    Top->addWidget(Filter, 1);
    Top->addWidget(Violations);
    Top->addWidget(Templates);
    Top->addWidget(Help, 2);
    QVBoxLayout* Layout = new QVBoxLayout(this);
    Layout->setContentsMargins(0, 0, 0, 0);
    Layout->setSpacing(0);
    Layout->addLayout(Top);
    Layout->addWidget(Tree);

    // The tree is what the keyboard is for when the view is shown, the filter comes after it
    setFocusProxy(Tree);
    setTabOrder(Tree, Filter);
    setTabOrder(Filter, Violations);
    setTabOrder(Violations, Templates);
    connect(this, &GUI_Main_Metadata::Modified, this, &GUI_Main_Metadata::Help_Update); // Modified fields change what the hint says about the reading of all the files

    Filter_Apply(); // Text of the empty view
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::eventFilter(QObject* Object, QEvent* Event)
{
    // Escape in the text of the filter: back to all the fields, as in the Files view
    if (Object == Filter && Event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(Event)->key() == Qt::Key_Escape)
    {
        Filter->clear();
        Violations->setChecked(false);
        Tree->setFocus();
        return true;
    }
    return QWidget::eventFilter(Object, Event);
}

//***************************************************************************
// Content
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Refresh()
{
    // What the user looks at is found again after the rebuild
    QString Current_Key;
    qlonglong Current_Field = -1;
    const int Current_Column = Tree->currentColumn();
    if (const QTreeWidgetItem* Item = Tree->currentItem())
    {
        if (Item->type() == Item_Field)
        {
            Current_Key = Item_Track_Get(Item)->data(Column_Field, Role_Key).toString();
            Current_Field = Item->data(Column_Field, Role_Field).toLongLong();
        }
        else
            Current_Key = Item->data(Column_Field, Role_Key).toString();
    }
    const int Scroll = Tree->verticalScrollBar()->value();

    // Rebuild
    Updating = true;
    Generation++;
    Tree->setUpdatesEnabled(false);
    Tree->clear();
    QTreeWidgetItem* Current = nullptr;
    HasEditable = false;
    QFont Bold;
    Bold.setBold(true);
    const QPalette Palette = Tree->palette();
    const int RuleSets = Main->Options.RuleSets();
    for (size_t i = 0; i < Main->Packages.size(); i++)
    {
        const gui_package& Package = Main->Packages[i];
        if (Package.Kind != gui_package::Kind_Uncompressed)
            continue;
        for (size_t j = 0; j < Package.Tracks.size(); j++)
        {
            const gui_track& Track = Package.Tracks[j];
            const QString Key = Track_Key(Package, Track);
            QTreeWidgetItem* Item_T = nullptr;
            QTreeWidgetItem* Item_G = nullptr;
            for (size_t k = 0; k < Track.Fields.size(); k++)
            {
                const gui_field& Field = Track.Fields[k];
                if (!Field.IsEditable && !Field.HasValue() && Field_Violation(Field, Track, RuleSets) < 0)
                    continue; // Not in the files, and no rule expects it

                // Track
                if (!Item_T)
                {
                    QString Title = Package.Name();
                    if (Title != Track.Name) // Else a file opened alone
                        Title += QLatin1String(" / ") + Track.Name;
                    QString ToolTip = QLatin1String("<qt><b>") + Title.toHtmlEscaped() + QLatin1String("</b>");
                    if (!Track.Flavor.isEmpty())
                        ToolTip += QLatin1String("<br>") + Track.Flavor.toHtmlEscaped();
                    ToolTip += QLatin1String("<br>") + GUI_Main_Files::Track_Files(Track).toHtmlEscaped();
                    ToolTip += QLatin1String("<br>") + Track.FileName.toHtmlEscaped() + QLatin1String("</qt>");
                    Item_T = new QTreeWidgetItem(Item_Track);
                    Item_T->setData(Column_Field, Role_Package, (qulonglong)i);
                    Item_T->setData(Column_Field, Role_Track, (qulonglong)j);
                    Item_T->setData(Column_Field, Role_Key, Key);
                    Item_T->setData(Column_Field, Role_Title, Title);
                    Item_T->setText(Column_Files, GUI_Main_Files::Track_Files(Track));
                    for (int Column = 0; Column < Column_Max; Column++)
                    {
                        Item_T->setFont(Column, Bold);
                        Item_T->setToolTip(Column, ToolTip);
                    }

                    // Files violating each of the active rule sets, and in which fields
                    for (int RuleSet = 0; Track.HasRules && RuleSet < (int)Track.Rules_FileCounts.size(); RuleSet++)
                    {
                        if (!(RuleSets & (1 << RuleSet)) || !Track.Rules_FileCounts[RuleSet])
                            continue;
                        QStringList Names;
                        for (const gui_field& Other : Track.Fields)
                            for (const gui_rule& Rule : Other.Rules)
                                if (Rule.RuleSet == RuleSet && Rule.FileCount && !Names.contains(Other.Name))
                                    Names += Other.Name;
                        const QString Name = GUI_Job::RuleSet_Name(RuleSet);
                        QTreeWidgetItem* Item_R = new QTreeWidgetItem(Item_T, Item_Rules);
                        Item_R->setText(Column_Field, (Track.IsMetadataPartial ? tr("Files with %1 violations: %2 of the %3 files read") : tr("Files with %1 violations: %2 of %3")).arg(Name).arg(Track.Rules_FileCounts[RuleSet]).arg(Track.Rules_FileCount));
                        Item_R->setIcon(Column_Field, RuleSet_Icon(RuleSet));
                        Item_R->setToolTip(Column_Field, QLatin1String("<qt><b>") + Item_R->text(Column_Field).toHtmlEscaped() + QLatin1String("</b><br>")
                                                       + tr("Fields violating the %1 rules in the files: %2").arg(Name, Names.join(QLatin1String(", "))).toHtmlEscaped() + QLatin1String("</qt>"));
                    }

                    // Quick analysis: the rules are checked on the files which were read only
                    if (Track.HasRules && RuleSets && Track.IsMetadataPartial)
                    {
                        QTreeWidgetItem* Item_R = new QTreeWidgetItem(Item_T, Item_Rules);
                        Item_R->setText(Column_Field, tr("Rules checked on the first and last files only"));
                        Item_R->setToolTip(Column_Field, GUI_Main_Files::ToolTip_Text(tr("The other files were not read: Actions > Analyze again reads all of them")));
                    }

                    // The values are not the ones of all the files
                    if (!Track.IsMetadataComplete)
                    {
                        QTreeWidgetItem* Item_R = new QTreeWidgetItem(Item_T, Item_Rules);
                        Item_R->setText(Column_Field, tr("The metadata of some files could not be read"));
                        Item_R->setToolTip(Column_Field, GUI_Main_Files::ToolTip_Text(tr("The values are the ones of the files which were read")));
                    }

                    // File left by an edit: its fields are shown, they can not be edited
                    if (Track.IsLeftover)
                    {
                        QTreeWidgetItem* Item_R = new QTreeWidgetItem(Item_T, Item_Rules);
                        Item_R->setText(Column_Field, GUI_Main_Files::Leftover_Text());
                        Item_R->setToolTip(Column_Field, GUI_Main_Files::ToolTip_Text(GUI_Main_Files::Leftover_Details(Track.FileName)));
                    }
                }

                // Group
                if (!Item_G || Item_G->data(Column_Field, Role_Title).toString() != Field.Group)
                {
                    Item_G = nullptr;
                    for (int Group = 0; Group < Item_T->childCount() && !Item_G; Group++)
                        if (Item_T->child(Group)->type() == Item_Group && Item_T->child(Group)->data(Column_Field, Role_Title).toString() == Field.Group)
                            Item_G = Item_T->child(Group);
                }
                if (!Item_G)
                {
                    Item_G = new QTreeWidgetItem(Item_T, Item_Group);
                    Item_G->setData(Column_Field, Role_Key, QString(Key + QLatin1Char('\n') + Field.Group));
                    Item_G->setData(Column_Field, Role_Title, Field.Group);
                    if (Item_G->data(Column_Field, Role_Key).toString() == Current_Key)
                        Current = Item_G;
                }

                // Field
                QTreeWidgetItem* Item_F = new QTreeWidgetItem(Item_G, Item_Field);
                Item_F->setData(Column_Field, Role_Field, (qulonglong)k);
                Item_F->setFlags(Field.IsEditable ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable) : (Qt::ItemIsEnabled | Qt::ItemIsSelectable));
                Field_Show(Item_F, Field, Track, Palette, RuleSets);
                if ((qlonglong)k == Current_Field && Key == Current_Key)
                    Current = Item_F;
                if (Field.IsEditable)
                    HasEditable = true;
            }
            if (!Item_T)
                continue; // Nothing to show for this track
            Item_Track_Update(Item_T);
            Tree->addTopLevelItem(Item_T);
            if (Current_Field < 0 && Key == Current_Key)
                Current = Item_T;
        }
    }
    for (int i = 0; i < Tree->topLevelItemCount(); i++)
    {
        // Titles, not cells of the columns: they have the place of the whole line, whatever the widths of the columns
        QTreeWidgetItem* Item_T = Tree->topLevelItem(i);
        Item_T->setFirstColumnSpanned(true);
        for (int j = 0; j < Item_T->childCount(); j++)
            Item_T->child(j)->setFirstColumnSpanned(true);
    }
    Filter_Apply();
    Help_Update();

    // Back to what the user was looking at
    if (Current && !Current->isHidden())
        Tree->setCurrentItem(Current, Current_Column < 0 ? 0 : Current_Column);
    Tree->doItemsLayout(); // The range of the scroll bar is the one of the new content
    Tree->verticalScrollBar()->setValue(Scroll);
    Tree->setUpdatesEnabled(true);
    Updating = false;

    Columns_Measure();
    Columns_Fit();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Help_Update()
{
    // The view reads all the files of a package which had a quick analysis, except while it is encoded or has modified fields (also while they are saved)
    QString Text;
    for (size_t i = 0; i < Main->Packages.size(); i++)
    {
        const gui_package& Package = Main->Packages[i];
        bool IsPartial = false;
        for (const gui_track& Track : Package.Tracks)
            IsPartial |= Track.IsMetadataPartial;
        if (Package.Kind != gui_package::Kind_Uncompressed || !IsPartial)
            continue;
        if (Package.IsModified() && !Main->IsDiscarded(i)) // Else the user accepted to lose them: the files are being read
        {
            Text = tr("First and last files only: the other files are read after the save of the modified values");
            break;
        }
        if (Main->IsEncoding(i))
            Text = tr("First and last files only: the other files are read after the operation of the queue");
        else if (Main->IsReading(i) || Main->IsAnalyzing(i))
        {
            GUI_Main::encoding_view View;
            if (Main->Encoding_View(i, View) && View.Percent >= 0)
            {
                Text = tr("First and last files only for the moment, the other files are being read: %1%").arg(View.Percent);
                break;
            }
            Text = tr("First and last files only for the moment, the other files are being read");
        }
    }
    if (Text.isEmpty() && HasEditable)
    {
        bool CanEdit = false;
        for (size_t i = 0; i < Main->Packages.size() && !CanEdit; i++)
            if (!Main->IsEncoding(i) && !Main->IsSaving(i) && !Main->IsAnalyzing(i))
                for (const gui_track& Track : Main->Packages[i].Tracks)
                    CanEdit = CanEdit || std::any_of(Track.Fields.begin(), Track.Fields.end(), [](const gui_field& Field) { return Field.IsEditable; });
        Text = CanEdit ? tr("Double-click a value to edit it") : tr("In the queue, or being saved or analyzed: the values can not be edited now");
    }
    Help->setToolTip(GUI_Main_Files::ToolTip_Text(Text)); // It may not have the place for the whole text
    Help->setText(Text); // Not hidden: it keeps the filter at the left
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Track_Show(size_t Package, size_t Track)
{
    QTreeWidgetItem* Item = Item_Find(Package, Track);
    if (!Item || !Track_Get(Item))
    {
        // The tree is not the one of the current content
        Refresh();
        Item = Item_Find(Package, Track);
    }
    if (!Item)
        return; // No metadata for this track

    if (Item->isHidden())
    {
        // No field of the track is shown with the filters
        Filter->clear();
        Violations->setChecked(false);
    }
    const QString Key = Item->data(Column_Field, Role_Key).toString();
    Collapsed.remove(Key);
    Item->setExpanded(true);
    Tree->setCurrentItem(Item);
    Tree->scrollToItem(Item, QAbstractItemView::PositionAtTop);
    Tree->setFocus();
    Track_ToShow = isVisible() ? QString() : Key; // The place depends on the size of the view, not known while it is hidden
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::IsBusy(const QTreeWidgetItem* Item) const
{
    // The package of the item may be in the queue, saved or analyzed in the background
    Item = Item_Track_Get(Item);
    if (!Item)
        return Main->IsBusy();
    return Main->IsBusy((size_t)Item->data(Column_Field, Role_Package).toULongLong());
}

//---------------------------------------------------------------------------
gui_track* GUI_Main_Metadata::Track_Get(const QTreeWidgetItem* Item) const
{
    Item = Item_Track_Get(Item);
    if (!Item)
        return nullptr;
    const size_t Package_Pos = (size_t)Item->data(Column_Field, Role_Package).toULongLong();
    const size_t Track_Pos = (size_t)Item->data(Column_Field, Role_Track).toULongLong();
    if (Package_Pos >= Main->Packages.size())
        return nullptr;
    gui_package& Package = Main->Packages[Package_Pos];
    if (Package.Kind != gui_package::Kind_Uncompressed || Track_Pos >= Package.Tracks.size())
        return nullptr;
    gui_track& Track = Package.Tracks[Track_Pos];
    if (Track_Key(Package, Track) != Item->data(Column_Field, Role_Key).toString())
        return nullptr;
    return &Track;
}

//---------------------------------------------------------------------------
gui_field* GUI_Main_Metadata::Field_Get(const QTreeWidgetItem* Item) const
{
    if (!Item || Item->type() != Item_Field)
        return nullptr;
    gui_track* Track = Track_Get(Item);
    const size_t Field_Pos = (size_t)Item->data(Column_Field, Role_Field).toULongLong();
    if (!Track || Field_Pos >= Track->Fields.size())
        return nullptr;
    gui_field& Field = Track->Fields[Field_Pos];
    if (Field.Name != Item->text(Column_Field))
        return nullptr;
    return &Field;
}

//***************************************************************************
// Items
//***************************************************************************

//---------------------------------------------------------------------------
QTreeWidgetItem* GUI_Main_Metadata::Item_Find(size_t Package, size_t Track) const
{
    for (int i = 0; i < Tree->topLevelItemCount(); i++)
    {
        QTreeWidgetItem* Item = Tree->topLevelItem(i);
        if (Item->data(Column_Field, Role_Package).toULongLong() == Package && Item->data(Column_Field, Role_Track).toULongLong() == Track)
            return Item;
    }
    return nullptr;
}

//---------------------------------------------------------------------------
QKeySequence GUI_Main_Metadata::Edit_Key()
{
    #ifdef Q_OS_MACOS
        return QKeySequence(Qt::Key_Return);
    #else
        return QKeySequence(Qt::Key_Enter);
    #endif
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Filter_Show()
{
    Filter->setFocus(Qt::ShortcutFocusReason);
    Filter->selectAll();
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Editor_Close()
{
    return static_cast<GUI_Main_Metadata_Delegate*>(Tree->itemDelegate())->Editor_Close();
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Editor_IsOpen() const
{
    return static_cast<GUI_Main_Metadata_Delegate*>(Tree->itemDelegate())->Editor_Open != nullptr;
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Editor_IsTyped() const
{
    const QLineEdit* Editor = static_cast<GUI_Main_Metadata_Delegate*>(Tree->itemDelegate())->Editor_Open;
    return Editor && Editor->property(Editor_IsEdited).toBool();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Item_Field_Update(QTreeWidgetItem* Item)
{
    const gui_field* Field = Field_Get(Item);
    const gui_track* Track = Track_Get(Item);
    if (Field && Track)
        Field_Show(Item, *Field, *Track, Tree->palette(), Main->Options.RuleSets());
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Item_Track_Update(QTreeWidgetItem* Item)
{
    Item = Item_Track_Get(Item);
    const gui_track* Track = Track_Get(Item);
    if (!Track)
        return;

    // Modified fields and fields violating the active rule sets are seen from the closed groups and tracks too
    const QString Mark = QStringLiteral(" *");
    int Track_Modified = 0;
    int Track_Violation = -1; // First rule set violated
    for (int i = 0; i < Item->childCount(); i++)
    {
        QTreeWidgetItem* Group = Item->child(i);
        if (Group->type() != Item_Group)
            continue;
        int Group_Modified = 0;
        int Group_Violations = 0;
        int Group_Violation = -1;
        for (int j = 0; j < Group->childCount(); j++)
        {
            const size_t Field_Pos = (size_t)Group->child(j)->data(Column_Field, Role_Field).toULongLong();
            if (Field_Pos < Track->Fields.size() && Track->Fields[Field_Pos].IsModified)
                Group_Modified++;
            const int Violation = Group->child(j)->data(Column_Field, Role_RuleSet).toInt();
            if (Violation < 0)
                continue;
            Group_Violations++;
            if (Group_Violation < 0 || Violation < Group_Violation)
                Group_Violation = Violation;
        }
        QString Title = Group->data(Column_Field, Role_Title).toString();
        if (Group_Violations)
            Title += QLatin1String(" (") + (Group_Violations == 1 ? tr("%n field in violation", nullptr, Group_Violations) : tr("%n fields in violation", nullptr, Group_Violations)) + QLatin1Char(')');
        Group->setText(Column_Field, Group_Modified ? Title + Mark : Title);
        Group->setIcon(Column_Field, Track->HasRules ? RuleSet_Icon(Group_Violation) : QIcon());
        QStringList ToolTip; // What the marks of the group mean
        if (Group_Modified)
            ToolTip += Group_Modified == 1 ? tr("%n modified field not saved", nullptr, Group_Modified) : tr("%n modified fields not saved", nullptr, Group_Modified);
        if (Group_Violation >= 0)
            ToolTip += tr("%1 violation").arg(GUI_Job::RuleSet_Name(Group_Violation)).toHtmlEscaped();
        Group->setToolTip(Column_Field, ToolTip.isEmpty() ? QString() : QLatin1String("<qt>") + ToolTip.join(QLatin1String("<br>")) + QLatin1String("</qt>"));
        Track_Modified += Group_Modified;
        if (Group_Violation >= 0 && (Track_Violation < 0 || Group_Violation < Track_Violation))
            Track_Violation = Group_Violation;
    }
    Item->setIcon(Column_Field, Track_Violation < 0 ? QIcon() : RuleSet_Icon(Track_Violation));
    QString Title = Item->data(Column_Field, Role_Title).toString();
    if (Track_Modified)
    {
        Title += Mark;
        Title += QLatin1Char(' ');
        Title += Track_Modified == 1 ? tr("%n modified field not saved", nullptr, Track_Modified) : tr("%n modified fields not saved", nullptr, Track_Modified);
    }
    Item->setText(Column_Field, Title);
}

//***************************************************************************
// Edition
//***************************************************************************

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Field_Edit(QTreeWidgetItem* Item, const QString& Text, bool Ask)
{
    gui_field* Field = Field_Get(Item);
    const gui_track* Track = Track_Get(Item);
    if (!Field || !Track || !Field->IsEditable || IsBusy(Item))
        return false;

    // The value as it will be read back from the files
    const QString Value = Value_Written(Field->Type, Field->Size, Text);

    // Is it a change?
    const bool HasValue = Field->IsModified || Field->Kind == gui_field::Kind_Same; // Else several values in the files, the editor shows none
    const bool IsBinary = Field->IsBinary && !Field->IsModified; // The editor shows no value either: no text is the same as the data
    if (HasValue && !IsBinary && Value_IsSame(*Field, Value, Field->IsModified ? Field->NewValue : Value_Edited(*Field, Field->First)))
        return false;

    // Back to the value of the files
    if (Field->IsModified && Field->Kind == gui_field::Kind_Same && !Field->IsBinary && Value_IsSame(*Field, Value, Value_Edited(*Field, Field->First)))
    {
        Field_Revert(Item);
        return true;
    }

    // What the value alone does not show is confirmed by the user, who may have validated the editor by habit: nothing is done by default
    QStringList Question; // Why it is asked, then what will be done
    if (!HasValue)
        Question += tr("This field does not have the same value in all files (%1).").arg(Field->Display());
    if (IsBinary)
        Question += Track->FileCount > 1 ? tr("This field has binary data in the files: it is lost if it is replaced.") : tr("This field has binary data in the file: it is lost if it is replaced.");
    if (Field->IsStructural)
        Question += tr("This field describes the structure of the files: a wrong value makes them unreadable.");
    if (Ask && !Question.isEmpty())
    {
        const int Count = (int)qMin<quint64>(Track->FileCount, INT_MAX);
        if (Value.isEmpty())
            Question += Count > 1 ? tr("The field will not be set in the %n files.", nullptr, Count) : tr("The field will not be set in the file.");
        else
            Question += (Count > 1 ? tr("The value '%1' will be written in the %n files.", nullptr, Count) : tr("The value '%1' will be written in the file.")).arg(Value);
        const size_t Generation_Before = Generation;
        QMessageBox Box(QMessageBox::Question, tr("RAWcooked - Metadata"), Question.join(QLatin1String("\n\n")), QMessageBox::Cancel, this);
        Box.setTextFormat(Qt::PlainText); // Values of the files are not rich text
        const QAbstractButton* Replace = Box.addButton(tr("&Replace"), QMessageBox::AcceptRole);
        Box.setDefaultButton(QMessageBox::Cancel);
        Box.setEscapeButton(QMessageBox::Cancel);
        Box.exec();
        if (Box.clickedButton() != Replace || Generation != Generation_Before || IsBusy(Item))
            return false;
        Field = Field_Get(Item); // The content may have changed while the question was shown
        if (!Field)
            return false;
    }

    Field->IsModified = true;
    Field->NewValue = Value;
    Item_Field_Update(Item);
    Item_Track_Update(Item);
    Columns_Measure(); // The new value may need more place than the other ones
    Columns_Fit();
    Q_EMIT Modified();
    return true;
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Field_Revert(QTreeWidgetItem* Item)
{
    gui_field* Field = Field_Get(Item);
    if (!Field || !Field->IsModified || IsBusy(Item))
        return;

    Field->IsModified = false;
    Field->NewValue.clear();
    Item_Field_Update(Item);
    Item_Track_Update(Item);
    Columns_Measure();
    Columns_Fit();
    Q_EMIT Modified();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Track_Revert(QTreeWidgetItem* Item)
{
    Item = Item_Track_Get(Item);
    gui_track* Track = Track_Get(Item);
    if (!Track || !Track->IsModified() || IsBusy(Item))
        return;

    for (gui_field& Field : Track->Fields)
    {
        Field.IsModified = false;
        Field.NewValue.clear();
    }
    for (int i = 0; i < Item->childCount(); i++)
        for (int j = 0; j < Item->child(i)->childCount(); j++)
            Item_Field_Update(Item->child(i)->child(j));
    Item_Track_Update(Item);
    Columns_Measure();
    Columns_Fit();
    Q_EMIT Modified();
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Field_Copy(QTreeWidgetItem* Item)
{
    const gui_field* Field = Field_Get(Item);
    if (!Field)
        return false;
    QApplication::clipboard()->setText(Field->Display());
    return true;
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Menu_Show(QTreeWidgetItem* Item, const QPoint& Position)
{
    const gui_track* Track = Track_Get(Item);
    if (!Track)
        return;
    const gui_field* Field = Field_Get(Item);
    const bool CanChange = !IsBusy(Item);

    QMenu Menu(this);
    Menu.setToolTipsVisible(true);
    const auto Enable = [CanChange](QAction* Action) // An item which can not be used says why
    {
        Action->setEnabled(CanChange);
        if (!CanChange)
            Action->setToolTip(GUI_Main_Files::ToolTip_Text(Busy_Text()));
    };
    QAction* Edit = nullptr;
    QAction* Revert = nullptr;
    QAction* Copy = nullptr;
    QAction* FromFileName = nullptr;
    if (Field && Field->IsEditable)
    {
        Edit = Menu.addAction(tr("&Edit value"));
        Edit->setShortcut(Edit_Key()); // The shortcuts of this menu are only shown, the keys are handled by the tree
        Enable(Edit);
    }
    if (Field && Field->IsEditable && Field->Type == gui_field::Type_Text && Field->Name == QLatin1String("Image filename"))
    {
        // The field which has the name of its file: each file gets its own name
        FromFileName = Menu.addAction(tr("Set from &file name"));
        Enable(FromFileName);
    }
    if (Field && Field->IsModified)
    {
        Revert = Menu.addAction(tr("&Revert this field"));
        Revert->setShortcut(QKeySequence(Qt::Key_Delete));
        Enable(Revert);
    }
    QAction* Revert_All = Menu.addAction(tr("Revert &all fields of this track"));
    Enable(Revert_All);
    if (CanChange && !Track->IsModified())
    {
        Revert_All->setEnabled(false);
        Revert_All->setToolTip(GUI_Main_Files::ToolTip_Text(tr("No field of this track is modified")));
    }
    if (Field)
    {
        Menu.addSeparator();
        Copy = Menu.addAction(tr("&Copy value"));
        Copy->setShortcut(QKeySequence(QKeySequence::Copy));
    }

    const size_t Generation_Before = Generation;
    const QAction* Action = Menu.exec(Position);
    if (!Action || Generation != Generation_Before)
        return; // The items of the tree may be other ones
    if (Action == Edit)
    {
        Tree->setCurrentItem(Item, Column_Value);
        Tree->editItem(Item, Column_Value);
    }
    else if (Action == FromFileName)
        Field_Edit(Item, QStringLiteral("%FileName%"), false); // Asked for all the files by its name, and nothing is written before the save
    else if (Action == Revert)
        Field_Revert(Item);
    else if (Action == Revert_All)
        Track_Revert(Item);
    else if (Action == Copy)
        Field_Copy(Item);
}

//***************************************************************************
// Templates
//***************************************************************************

//---------------------------------------------------------------------------
static void Template_Message(QWidget* Parent, QMessageBox::Icon Icon, const QString& Text, const QString& Informative)
{
    QMessageBox Box(Icon, GUI_Main_Metadata::tr("RAWcooked - Templates"), Text, QMessageBox::Ok, Parent);
    Box.setTextFormat(Qt::PlainText); // Names and values are not rich text
    Box.setInformativeText(Informative);
    Box.exec();
}

//---------------------------------------------------------------------------
QTreeWidgetItem* GUI_Main_Metadata::Templates_Track() const
{
    // The track the user works on, else the first one which is shown
    QTreeWidgetItem* Item = Item_Track_Get(Tree->currentItem());
    if (Item && !Item->isHidden() && Track_Get(Item))
        return Item;
    for (int i = 0; i < Tree->topLevelItemCount(); i++)
        if (!Tree->topLevelItem(i)->isHidden() && Track_Get(Tree->topLevelItem(i)))
            return Tree->topLevelItem(i);
    return nullptr;
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Templates_Menu()
{
    // The templates are files: the ones which are there now
    QMenu* Menu = Templates->menu();
    Menu->clear();
    const QTreeWidgetItem* Item = Templates_Track();
    const gui_track* Track = Track_Get(Item);
    const bool CanChange = !Main->IsBusy();
    const bool CanEdit = Track && !IsBusy(Item); // Not the fields of a package in the queue, saved or analyzed
    const QString Title = Item ? Item->data(Column_Field, Role_Title).toString() : QString();
    const QString NoTrack = Tree->topLevelItemCount() ? tr("No track is shown: the filters hide all the fields") : tr("No track is shown: open files first"); // Tracks which are there are hidden by the filters
    const QStringList Names = GUI_Templates::List();
    for (const QString& Name : Names)
    {
        QAction* Action = Menu->addAction(QString(Name).replace(QLatin1Char('&'), QLatin1String("&&")));
        Action->setEnabled(CanEdit);
        Action->setToolTip(GUI_Main_Files::ToolTip_Text(!Track ? NoTrack : (CanEdit || !CanChange ? tr("Set the values of the template %1 as modified values of the fields of %2").arg(Name, Title) : tr("The package of %1 is in the queue, or it is being saved or analyzed: its fields can not be modified now").arg(Title))));
        connect(Action, &QAction::triggered, this, [this, Name]() { Template_Apply(Name); });
    }
    if (Names.isEmpty())
        Menu->addAction(tr("No template"))->setEnabled(false);
    Menu->addSeparator();
    QAction* Save = Menu->addAction(tr("&Save edits as template..."));
    Save->setEnabled(CanChange && Track && Track->IsModified());
    Save->setToolTip(GUI_Main_Files::ToolTip_Text(!Track ? NoTrack : (Track->IsModified() ? tr("Save the modified values of %1 as a template").arg(Title) : tr("%1 has no modified value to save as a template").arg(Title))));
    connect(Save, &QAction::triggered, this, &GUI_Main_Metadata::Template_Save);
    QAction* Manage = Menu->addAction(tr("&Manage templates..."));
    Manage->setEnabled(CanChange);
    Manage->setToolTip(GUI_Main_Files::ToolTip_Text(tr("List of the templates: their values, rename, delete")));
    connect(Manage, &QAction::triggered, this, &GUI_Main_Metadata::Templates_Manage);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Template_Apply(const QString& Name)
{
    if (Main->IsBusy() || !Editor_Close())
        return;
    QTreeWidgetItem* Item = Templates_Track();
    const gui_track* Track = Track_Get(Item);
    if (!Track || IsBusy(Item))
        return;
    GUI_Job::edits Edits;
    QString Error;
    if (!GUI_Templates::Load(Name, Edits, Error))
    {
        Template_Message(this, QMessageBox::Warning, tr("The template %1 can not be read.").arg(Name), Error);
        return;
    }

    // Each value is checked as a value typed in the editor of its field; what can not be applied is listed
    struct value
    {
        size_t      Field;
        QString     Text;
    };
    std::vector<value> Values;
    QStringList Refused;
    const int RuleSets = Main->Options.RuleSets();
    for (const std::pair<QString, QString>& Edit : Edits)
    {
        size_t Pos = Track->Fields.size();
        bool IsKnown = false;
        for (size_t i = 0; i < Track->Fields.size() && Pos == Track->Fields.size(); i++)
            if (Track->Fields[i].Name.compare(Edit.first, Qt::CaseInsensitive) == 0) // As the keys of an edit of the command line
            {
                IsKnown = true;
                if (Track->Fields[i].IsEditable)
                    Pos = i;
            }
        if (Pos == Track->Fields.size())
        {
            Refused += tr("%1: %2").arg(Edit.first, IsKnown ? tr("this field can not be edited") : tr("not a field of this track"));
            continue;
        }
        QString Text = Edit.second;
        const QString Problem = Value_Problem(Track->Fields[Pos], *Track, RuleSets, Text);
        if (!Problem.isEmpty())
        {
            Refused += tr("%1: %2").arg(Edit.first, tr("value '%1' refused (%2)").arg(Edit.second, Problem));
            continue;
        }
        Values.erase(std::remove_if(Values.begin(), Values.end(), [Pos](const value& Value) { return Value.Field == Pos; }), Values.end()); // The last value of a field wins, as with the command line
        Values.push_back({ Pos, Text });
    }
    const QString Title = Item->data(Column_Field, Role_Title).toString();
    if (Values.empty())
    {
        Template_Message(this, QMessageBox::Warning, tr("No value of the template %1 can be applied to %2.").arg(Name, Title), Refused.join(QLatin1Char('\n')));
        return;
    }

    // Nothing is changed without the agreement of the user, who is told what the values alone do not show
    int Mixed = 0, Binary = 0, Structural = 0;
    for (const value& Value : Values)
    {
        const gui_field& Field = Track->Fields[Value.Field];
        if (!Field.IsModified && Field.Kind != gui_field::Kind_Same)
            Mixed++;
        if (!Field.IsModified && Field.IsBinary)
            Binary++;
        if (Field.IsStructural)
            Structural++;
    }
    const int Count = (int)Values.size();
    QStringList Informative;
    Informative += (Count == 1 ? tr("%n value of the template becomes the modified value of its field, as if it was typed.", nullptr, Count)
                               : tr("%n values of the template become the modified values of their fields, as if they were typed.", nullptr, Count))
                 + QLatin1Char(' ') + tr("Nothing is written in the files before File > Save modified metadata.");
    if (Mixed)
        Informative += Mixed == 1 ? tr("%n of these fields does not have the same value in all files.", nullptr, Mixed) : tr("%n of these fields do not have the same value in all files.", nullptr, Mixed);
    if (Binary)
        Informative += Binary == 1 ? tr("%n of these fields has binary data in the files: it is lost if it is replaced.", nullptr, Binary) : tr("%n of these fields have binary data in the files: it is lost if it is replaced.", nullptr, Binary);
    if (Structural)
        Informative += Structural == 1 ? tr("%n of these fields describes the structure of the files: a wrong value makes them unreadable.", nullptr, Structural)
                                       : tr("%n of these fields describe the structure of the files: a wrong value makes them unreadable.", nullptr, Structural);
    if (!Refused.isEmpty())
    {
        QStringList Lines = Refused.mid(0, Refused_Lines_Max);
        if (Lines.size() < Refused.size())
            Lines += QStringLiteral("...");
        Informative += (Refused.size() == 1 ? tr("%n value is not applied:", nullptr, (int)Refused.size()) : tr("%n values are not applied:", nullptr, (int)Refused.size())) + QLatin1Char('\n') + Lines.join(QLatin1Char('\n'));
    }
    const size_t Generation_Before = Generation;
    QMessageBox Box(QMessageBox::Question, tr("RAWcooked - Templates"), tr("Apply the template %1 to %2?").arg(Name, Title), QMessageBox::Cancel, this);
    Box.setTextFormat(Qt::PlainText);
    Box.setInformativeText(Informative.join(QLatin1String("\n\n")));
    QAbstractButton* Apply = Box.addButton(tr("&Apply"), QMessageBox::AcceptRole);
    if (Mixed || Binary || Structural)
        Box.setDefaultButton(QMessageBox::Cancel); // As for a value typed in the editor of such a field
    else
        Box.setDefaultButton(qobject_cast<QPushButton*>(Apply));
    Box.setEscapeButton(QMessageBox::Cancel);
    Box.exec();
    if (Box.clickedButton() != Apply || Generation != Generation_Before || IsBusy(Item) || !Track_Get(Item))
        return; // The content may have changed while the question was shown

    // As the editor of each field does
    for (const value& Value : Values)
        for (int i = 0; i < Item->childCount(); i++)
            for (int j = 0; j < Item->child(i)->childCount(); j++)
                if (Item->child(i)->child(j)->type() == Item_Field && (size_t)Item->child(i)->child(j)->data(Column_Field, Role_Field).toULongLong() == Value.Field)
                    Field_Edit(Item->child(i)->child(j), Value.Text, false);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Template_Save()
{
    if (Main->IsBusy() || !Editor_Close())
        return;
    const gui_track* Track = Track_Get(Templates_Track());
    if (!Track || !Track->IsModified())
        return;

    // The values as they would be saved in the files
    GUI_Job::edits Edits;
    for (const gui_field& Field : Track->Fields)
        if (Field.IsModified)
            Edits.push_back(std::make_pair(Field.Name, Field.NewValue));
    const QString Name = GUI_Templates::Name_Ask(this, tr("RAWcooked - Save edits as template"), QString(), true);
    if (Name.isEmpty())
        return;
    QString Error;
    if (!GUI_Templates::Save(Name, Edits, Error))
        Template_Message(this, QMessageBox::Warning, tr("The template %1 can not be saved.").arg(Name), Error);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Templates_Manage()
{
    if (Main->IsBusy() || !Editor_Close())
        return;

    // The fields a template can have and their values are the ones of the format of the track shown, checked as its editors check them
    const gui_track* Shown = Track_Get(Templates_Track());
    const gui_track Track = Shown ? *Shown : gui_track(); // The content of the view may change while the dialog is shown
    const int RuleSets = Main->Options.RuleSets();
    QStringList Fields;
    for (const gui_field& Field : Track.Fields)
        if (Field.IsEditable)
            Fields += Field.Name;
    GUI_Templates Dialog(Fields, [Track, RuleSets](const QString& Name, QString& Value)
    {
        for (const gui_field& Field : Track.Fields)
            if (Field.IsEditable && Field.Name.compare(Name, Qt::CaseInsensitive) == 0)
                return Value_Problem(Field, Track, RuleSets, Value);
        return QString(); // Not a field of this track: it may be the one of another format
    }, this);
    Dialog.exec();
}

//***************************************************************************
// View
//***************************************************************************

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Filter_Apply()
{
    // Fields having the text in their name or in their value, and violating the active rule sets if asked, with their group and their track
    // While there is a filter everything shown is open, without change of what the user closed
    const QString Text = Filter->text().trimmed();
    const bool Violations_Only = Violations->isChecked();
    const bool IsFiltered = Filter_IsSet();
    const bool WasUpdating = Updating;
    Updating = true;
    bool HasMatch = false;
    for (int i = 0; i < Tree->topLevelItemCount(); i++)
    {
        QTreeWidgetItem* Track = Tree->topLevelItem(i);
        bool Track_HasMatch = false;
        for (int j = 0; j < Track->childCount(); j++)
        {
            QTreeWidgetItem* Group = Track->child(j);
            if (Group->type() != Item_Group)
                continue; // About the track: shown with it
            bool Group_HasMatch = false;
            for (int k = 0; k < Group->childCount(); k++)
            {
                QTreeWidgetItem* Field = Group->child(k);
                const bool IsMatch = (Text.isEmpty() || Field->text(Column_Field).contains(Text, Qt::CaseInsensitive) || Field->data(Column_Value, Role_Value).toString().contains(Text, Qt::CaseInsensitive))
                                  && (!Violations_Only || Field->data(Column_Field, Role_RuleSet).toInt() >= 0);
                Field->setHidden(!IsMatch);
                if (IsMatch)
                    Group_HasMatch = true;
            }
            Group->setHidden(!Group_HasMatch);
            Group->setExpanded(IsFiltered || !Collapsed.contains(Group->data(Column_Field, Role_Key).toString()));
            if (Group_HasMatch)
                Track_HasMatch = true;
        }
        Track->setHidden(!Track_HasMatch);
        Track->setExpanded(IsFiltered || !Collapsed.contains(Track->data(Column_Field, Role_Key).toString()));
        if (Track_HasMatch)
            HasMatch = true;
    }
    Updating = WasUpdating;

    // Empty view
    if (!Tree->topLevelItemCount())
    {
        // Matroska files have none: what is opened is not the reason
        bool HasCompressed = false;
        for (const gui_package& Package : Main->Packages)
            if (Package.Kind == gui_package::Kind_Compressed)
                HasCompressed = true;
        Tree->Hint = HasCompressed ? tr("The metadata of the original files is not shown for a Matroska file: decode it and open the decoded files.")
                                   : tr("No metadata. Open a directory or DPX, TIFF, EXR, WAV, AIFF or AVI files.");
    }
    else if (!HasMatch && !Violations_Only)
        Tree->Hint = tr("No field has this text in its name or in its value.");
    else if (!HasMatch)
        Tree->Hint = Text.isEmpty() ? tr("No field violates the active rule sets.") : tr("No field violating the active rule sets has this text in its name or in its value.");
    else
        Tree->Hint.clear();
    Tree->viewport()->update();
}

//---------------------------------------------------------------------------
bool GUI_Main_Metadata::Filter_IsSet() const
{
    return !Filter->text().trimmed().isEmpty() || Violations->isChecked();
}

//---------------------------------------------------------------------------
// Width the columns need for their content
void GUI_Main_Metadata::Columns_Measure()
{
    Columns_Wanted_Field = 0;
    if (!Tree->topLevelItemCount())
    {
        // As at the start: the widths, the ones of the user too, were for a content which is not there any more
        Columns_User_Field = false;
        Columns_User_Files = false;
        Columns_Fitting = true;
        Tree->setColumnWidth(Column_Field, Tree->header()->defaultSectionSize());
        Tree->setColumnWidth(Column_Files, Tree->header()->defaultSectionSize());
        Columns_Fitting = false;
        return;
    }

    // Names of all the fields, shown or not, as when they are modified (bold): the columns do not move
    // when a track is opened, when the filter changes or at an edit
    const int Indentation = Tree->indentation() * 3; // Of the fields, with the place of the branches of the tracks
    const int Mark = Tree->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, Tree) + 2 * (Tree->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, Tree) + 1); // Place of the mark of a rule set, before the name
    int Field = Tree->header()->sectionSizeHint(Column_Field);
    int Files = Tree->header()->sectionSizeHint(Column_Files);
    QHash<QString, int> Names[2]; // Tracks often have the same fields. Second one: names in italic
    for (int i = 0; i < Tree->topLevelItemCount(); i++)
    {
        const QTreeWidgetItem* Track = Tree->topLevelItem(i);
        Files = qMax(Files, Tree->Text_Width(Track->text(Column_Files), true));
        for (int j = 0; j < Track->childCount(); j++)
        {
            const QTreeWidgetItem* Group = Track->child(j);
            for (int k = 0; k < Group->childCount(); k++)
            {
                const QString Name = Group->child(k)->text(Column_Field);
                const bool IsItalic = Group->child(k)->font(Column_Field).italic();
                auto Width = Names[IsItalic].find(Name);
                if (Width == Names[IsItalic].end())
                    Width = Names[IsItalic].insert(Name, Tree->Text_Width(Name, true, IsItalic));
                Field = qMax(Field, Indentation + Width.value() + (Group->child(k)->icon(Column_Field).isNull() ? 0 : Mark));
            }
        }
    }
    Columns_Wanted_Field = Field + GUI_Main_Files::Column_Margin;

    // The longest of the usual texts of the last column for a field (the text of a field which is two things at once may be cut)
    gui_track Probe_Track;
    Probe_Track.FileCount = 2;
    gui_field Probe;
    int Files_Fields = Tree->header()->sectionSizeHint(Column_Files);
    for (const gui_field::kind Kind : { gui_field::Kind_Sequence, gui_field::Kind_Mixed })
    {
        Probe.Kind = Kind;
        Files_Fields = qMax(Files_Fields, Tree->Text_Width(Field_Files(Probe, Probe_Track), false));
    }
    Probe.IsModified = true;
    Files_Fields = qMax(Files_Fields, Tree->Text_Width(Field_Files(Probe, Probe_Track), true));
    Probe = gui_field();
    Probe.IsStructural = true;
    Files_Fields = qMax(Files_Fields, Tree->Text_Width(Field_Files(Probe, Probe_Track), false));
    Columns_Wanted_Files_Fields = Files_Fields + GUI_Main_Files::Column_Margin;
    Columns_Wanted_Files = qMax(Columns_Wanted_Files_Fields, Files + GUI_Main_Files::Column_Margin);

    // Values: the ones which are shown
    Columns_Wanted_Value = Tree->Column_Width(Column_Value) + GUI_Main_Files::Column_Margin;
}

//---------------------------------------------------------------------------
// Widths of the columns for the content and the size of the view, but the widths set by the user. The values take what remains
void GUI_Main_Metadata::Columns_Fit()
{
    if (Columns_Fitting || !Columns_Wanted_Field || !isVisible())
        return;

    // The names do not take the place of the values.
    // If the values lack place, the last column only keeps what its fields need (the count of files of a track is written from where it needs)
    const int Available = Tree->viewport()->width();
    const int Field_Max = qMax(Available * Field_Percent_Max / 100, Field_Lines_Min * Tree->fontMetrics().height());
    const int Field = Columns_User_Field ? Tree->columnWidth(Column_Field) : qMin(Columns_Wanted_Field, Field_Max);
    int Files = Columns_Wanted_Files;
    if (Field + Columns_Wanted_Value + Files > Available)
        Files = qMax(Columns_Wanted_Files_Fields, Available - Field - Columns_Wanted_Value);

    Columns_Fitting = true;
    if (!Columns_User_Files)
        Tree->setColumnWidth(Column_Files, Files);
    if (!Columns_User_Field)
        Tree->setColumnWidth(Column_Field, Field);
    Columns_Fitting = false;
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Help_Color()
{
    QPalette Help_Palette = palette();
    Help_Palette.setColor(QPalette::WindowText, Help_Palette.color(QPalette::PlaceholderText));
    Help->setPalette(Help_Palette);
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::Palette_Changed()
{
    // The colors of the texts are chosen for the background (not while a value is typed: its editor would go)
    if (!Tree)
        return; // The view is being made
    Help_Color();
    if (Tree->topLevelItemCount() && !static_cast<GUI_Main_Metadata_Delegate*>(Tree->itemDelegate())->Editor_Open)
        Refresh();
}

//---------------------------------------------------------------------------
void GUI_Main_Metadata::showEvent(QShowEvent* Event)
{
    QWidget::showEvent(Event);

    // What depends on the size of the view could not be done while it was hidden
    Columns_Fit();
    if (!Track_ToShow.isEmpty())
    {
        for (int i = 0; i < Tree->topLevelItemCount(); i++)
            if (Tree->topLevelItem(i)->data(Column_Field, Role_Key).toString() == Track_ToShow)
                Tree->scrollToItem(Tree->topLevelItem(i), QAbstractItemView::PositionAtTop);
        Track_ToShow.clear();
    }
}
