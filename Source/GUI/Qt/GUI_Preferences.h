/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef GUI_PreferencesH
#define GUI_PreferencesH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <QDialog>
#include <utility>
#include <vector>
class GUI_Options;
struct gui_option;
class QAbstractButton;
class QCheckBox;
class QDialogButtonBox;
class QScrollArea;
class QTabWidget;
//---------------------------------------------------------------------------

//***************************************************************************
// GUI_Preferences: every option of GUI_Options, a tab per group
//***************************************************************************

class GUI_Preferences : public QDialog
{
    Q_OBJECT

public:
    GUI_Preferences(GUI_Options* Options, QWidget* Parent = nullptr); // Options are modified and saved when the dialog is accepted

private Q_SLOTS:
    void                        OnSave();
    void                        OnDialogClicked(QAbstractButton* Button);
    void                        OnPreset_Activated();

private:
    GUI_Options*                Options;
    const gui_option*           List;           // Description of the options
    size_t                      List_Count;

    // GUI
    QTabWidget*                 Central;
    QDialogButtonBox*           Dialog;
    std::vector<QScrollArea*>   Pages;          // Tabs, one per group of options
    std::vector<QWidget*>       Widgets;        // Widget with the value of each option, in the order of the options
    std::vector<int>            Widgets_Page;   // Tab of each option
    std::vector<QCheckBox*>     RuleSets_Widgets; // Check box of each rule set, in the order of the rule sets
    std::vector<std::pair<QCheckBox*, QCheckBox*>> RuleExceptions_Widgets; // Check box of each exception to the rules, with the one of its rule set
    void                        Create();
    void                        RuleSets_Cascade(int RuleSet, bool IsChecked); // A rule set is checked with the ones it activates, unchecked with the ones activating it

    // Values of the options, as the widgets have them
    QString                     Value(size_t Pos) const;
    void                        Value_Set(size_t Pos, const QString& Value);
    void                        Preset_Apply(bool SetValues); // The options the preset decides only offer the values which can follow it, and get the ones it gives if asked
    void                        Browse(size_t Pos); // Choice of the file of an option

    // Events
    bool                        eventFilter(QObject* Object, QEvent* Event) override;
};

#endif
