/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_TemplatesH
#define GUI_TemplatesH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "GUI/Qt/GUI_Job.h"
#include <QDialog>
#include <QString>
#include <QStringList>
#include <functional>
class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Templates: the templates of edits. A template is a file of edits, as
// the command line reads them (--edit-file), in the directory of the
// templates; its name is the name of its file without the extension.
// The dialog lists them and changes them, each change is saved at once
//***************************************************************************

class GUI_Templates : public QDialog
{
    Q_OBJECT

public:
    // What is wrong with a value of a field, empty if it can be its value (the value may be changed to what is meant)
    typedef std::function<QString(const QString& Field, QString& Value)> check;

    // Fields: the fields which can be added to a template (the editable fields of the track shown), none if no track is shown
    // Check: for the values typed in the dialog, as the Metadata view checks them; a field which is not known is not checked
    GUI_Templates(const QStringList& Fields, const check& Check, QWidget* Parent = nullptr);

    // Storage
    static QStringList          List(); // Names of the templates, sorted
    static QString              FileName(const QString& Name); // File of a template
    static QString              Name_Problem(const QString& Name); // Why a text can not be the name of a template, empty if it can
    static bool                 Load(const QString& Name, GUI_Job::edits& Edits, QString& Error);
    static bool                 Save(const QString& Name, const GUI_Job::edits& Edits, QString& Error); // The directory of the templates is created if needed, an existing template is replaced
    static QString              Name_Ask(QWidget* Parent, const QString& Title, const QString& Proposed, bool CanReplace); // Name asked to the user, empty if the user cancels; CanReplace: the name of an existing template is accepted after a confirmation, else it is refused

private:
    QStringList                 Fields;
    check                       Check;

    // GUI
    QListWidget*                Names;          // The templates
    QPushButton*                New;
    QPushButton*                Delete;
    QPushButton*                Import;
    QLineEdit*                  Name;           // Name of the selected template
    QPushButton*                Rename;
    QTableWidget*               Rows;           // Its edits: field, value
    QComboBox*                  Field;          // Field of a new row
    QPushButton*                Add;
    QPushButton*                Remove;

    // Selected template
    QString                     Current;        // Its name, empty if none
    GUI_Job::edits              Edits;
    bool                        Updating = false; // The widgets are changed by the dialog, not by the user

    void                        Names_Fill(const QString& Selected); // List of the templates, with this one selected if it exists
    void                        Template_Show(); // Name and rows of the selected template
    bool                        Template_Save(); // Edits to the file of the selected template; false (and said) if they can not be written
    void                        Buttons_Update();
    void                        OnNew();
    void                        OnDelete();
    void                        OnImport(); // New template from a file of edits, also the JSON files of changes of embARC
    void                        OnRename();
    void                        OnAdd();
    void                        OnRemove();
    void                        OnRows_Changed(QTableWidgetItem* Item);
};

#endif
