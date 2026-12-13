/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef MetadataH
#define MetadataH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Utils/FileIO/Input_Base.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Summary of the metadata of the files of a track: for each field, the value if it is the same in all files,
// else the values of the first and last files and if the values never decrease along the files (e.g. frame number, date)
class metadata
{
public:
    enum class kind : uint8_t
    {
        Same,       // Same value in all files
        Sequence,   // Values never decrease from a file to the next one, and are not all the same; for a text, only the numbers inside it change
        Mixed,      // Other
    };
    struct field
    {
        metadata_field          Info;       // Not editable if a file has no place for the field
        string                  First;      // Value in the first file, empty if not set
        string                  Last;       // Value in the last file
        kind                    Kind = kind::Same;
    };

    // Fill
    void                        Init(vector<metadata_field>&& Fields);
    void                        Add(uint64_t Index, vector<string>&& Values, const vector<bool>& Missing = vector<bool>()); // Values of the file at this position in the track, from any thread and in any order; Missing: for each field, if the file has no place for it
    void                        Finish(); // No more file

    // Result, after Finish()
    const vector<field>&        Fields() const { return Fields_Value; }
    size_t                      FileCount() const { return FileCount_Value; } // Count of files having provided values
    bool                        IsComplete() const { return IsComplete_Value; } // False if values of some files are missing (e.g. a file not parsed after an error); files missing after the last one having provided values are not known here, see FileCount()

private:
    // Summary of files following each other in the track
    struct range
    {
        uint64_t                End = 0;    // Position in the track after the last file
        vector<string>          First;      // Values of the first file
        vector<string>          Last;       // Values of the last file
        vector<kind>            Kinds;
    };
    void                        Merge(range& Range, range& Next); // Next, after Range in the track, is added to Range

    vector<field>               Fields_Value;
    map<uint64_t, range>        Ranges; // By position of their first file. Files arrive in any order, they are compared in the order of the track: a range per group of files following each other, so their count depends on the count of threads providing files, not on the count of files
    size_t                      FileCount_Value = 0;
    bool                        IsComplete_Value = true;
    mutex                       Mutex;
};

//---------------------------------------------------------------------------
// Violations of the rules about the metadata by the files of a track: for each rule, the files violating it
class metadata_rules
{
public:
    struct range
    {
        uint64_t                Begin;      // Position in the track of the first file
        uint64_t                End;        // Position in the track after the last file
    };
    struct rule
    {
        metadata_rule           Info;
        metadata_field          Field;      // Field of the rule (Info.Field is its position in the list of fields of the format, as in metadata::Fields())
        vector<range>           Files;      // Files violating the rule, in the order of the track, files following each other are in one range
        uint64_t                FileCount = 0; // Count of files violating the rule
    };

    // Fill
    void                        Init(vector<metadata_rule>&& Rules, const vector<metadata_field>& Fields, rule_sets RuleSets); // Rules and fields of the format, rule sets which are checked
    void                        Add(uint64_t Index, const vector<uint16_t>& Violations); // Rules (positions in the list of rules) violated by the file at this position in the track, from any thread and in any order
    void                        Finish(); // No more file

    // Result, after Finish()
    const vector<rule>&         Rules() const { return Rules_Value; } // All rules of the format, sorted by rule set then by field
    rule_sets                   RuleSets() const { return RuleSets_Value; } // Rule sets which were checked, the rules of the other ones have no file
    uint64_t                    FileCount() const { return FileCount_Value; } // Count of files checked
    uint64_t                    FileCount(rule_set RuleSet) const { return RuleSet < RuleSet_Max ? FileCount_RuleSet[RuleSet] : 0; } // Count of files violating at least a rule of the rule set (the rule sets it activates are not counted)
    static bool                 Contains(const vector<range>& Files, uint64_t Index); // True if the file at this position in the track is in the ranges

private:
    typedef map<uint64_t, uint64_t> ranges; // End of each range of files by its begin. Files arrive in any order: the count of ranges depends on the count of threads providing files and on the changes between files in violation and other files, not on the count of files
    static bool                 Ranges_Add(ranges& List, uint64_t Index); // False if the file is already there

    vector<rule>                Rules_Value;
    vector<ranges>              Ranges; // Per rule
    ranges                      Checked; // Files checked
    rule_sets                   RuleSets_Value = 0;
    uint64_t                    FileCount_Value = 0;
    uint64_t                    FileCount_RuleSet[RuleSet_Max] = {};
    mutex                       Mutex;
};

#endif
