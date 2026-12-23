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
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>
using namespace std;
class global;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Field of a CSV line (RFC 4180); LineEnds_CRLF: each line end in the value (CR, LF or CRLF) written as CRLF
void Reports_Csv(string& Line, const string& Value, bool LineEnds_CRLF = false);
// String of a JSON text; Java_Escapes: also \b and \f, hexadecimal digits in lower case (as Java)
void Reports_Json(string& Text, const string& Value, bool Java_Escapes = false);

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
    void                        Add(uint64_t Index, vector<string>&& Values, const vector<bool>& Missing = vector<bool>(), const vector<bool>& Described = vector<bool>()); // Values of the file at this position in the track, from any thread and in any order; Missing: for each field, if the file has no place for it; Described: for each field, if the value only describes its content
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
    void                        Init(vector<metadata_rule>&& Rules, const vector<metadata_field>& Fields, rule_sets RuleSets, const shared_ptr<const custom_rules>& Custom = nullptr); // Rules and fields of the format, rule sets which are checked, rules of the user if they are in the rules (kept, the rules have its messages)
    void                        Add(uint64_t Index, const vector<uint16_t>& Violations); // Rules (positions in the list of rules) violated by the file at this position in the track, from any thread and in any order
    void                        Finish(); // No more file

    // Result, after Finish()
    const vector<rule>&         Rules() const { return Rules_Value; } // All rules of the format, sorted by rule set then by field
    rule_sets                   RuleSets() const { return RuleSets_Value; } // Rule sets which were checked, the rules of the other ones have no file
    uint64_t                    FileCount() const { return FileCount_Value; } // Count of files checked
    uint64_t                    FileCount(rule_set RuleSet) const { return RuleSet < RuleSet_Count ? FileCount_RuleSet[RuleSet] : 0; } // Count of files violating at least a rule of the rule set (the rule sets it activates are not counted)
    const char*                 RuleSet_Name(rule_set RuleSet) const { return ::RuleSet_Name(RuleSet, Custom.get()); } // The custom rule set has the name given by the user, if any
    static bool                 Contains(const vector<range>& Files, uint64_t Index); // True if the file at this position in the track is in the ranges

private:
    typedef map<uint64_t, uint64_t> ranges; // End of each range of files by its begin. Files arrive in any order: the count of ranges depends on the count of threads providing files and on the changes between files in violation and other files, not on the count of files
    static bool                 Ranges_Add(ranges& List, uint64_t Index); // False if the file is already there
    friend class reports; // Same ranges for the numbers of the files

    vector<rule>                Rules_Value;
    vector<ranges>              Ranges; // Per rule
    ranges                      Checked; // Files checked
    rule_sets                   RuleSets_Value = 0;
    uint64_t                    FileCount_Value = 0;
    uint64_t                    FileCount_RuleSet[RuleSet_Count] = {};
    shared_ptr<const custom_rules> Custom;
    mutex                       Mutex;
};

//---------------------------------------------------------------------------
// Reports about the files of the tracks, written during the analysis of the files
// Files are given from any thread and in any order, they are written in the order of the track; the files waiting for a previous file are kept in memory, their count is limited
class reports
{
public:
    // Config, before Open(); a report without file name is not written
    string                      Metadata_FileName;  // Metadata of each file, JSON if the name ends with .json, else CSV
    string                      Rules_FileName;     // Rules violated by each file, CSV
    string                      Sequence_FileName;  // Issues in the numbering of the files of each track, CSV
    bool                        Sequence_Full = false; // All issues, else the first one per column and track
    string                      Checksum_FileName;  // CRC-32C of the image data of each file, CSV as embARC
    rule_sets                   RuleSets = 0;       // Rule sets of the report about rules

    // Files
    bool                        Open(global& Global); // False if a file can not be created (the message is shown), an existing file is replaced after the agreement of the user (as for the other outputs)
    bool                        Close(); // False if something could not be written in a file

    // Per track
    void                        Track_Begin(const vector<metadata_field>& Fields, const metadata_rules* Rules); // Fields and rules (if any) of the format of the files of the track
    void                        Track_End(uint64_t FileCount); // No more file, FileCount is the count of files of the track (with the files not given)

    // Per file of the track, from any thread and in any order
    void                        Add(uint64_t Index, const string& FileName, uint64_t FileSize, const vector<string>& Values, const vector<bool>& Missing, const vector<uint16_t>& Violations, const uint8_t* Data = nullptr, size_t Data_Size = 0); // Index: position in the track; FileName and FileSize: name and size on disk; Values and Missing: as from input_base_uncompressed::GetMetadata(); Violations: as from input_base_uncompressed::CheckRules(); Data and Data_Size: content of the whole file if NeedsData(), else nullptr
    bool                        NeedsData() const { return Checksum.IsOpen; } // The content of the whole file is needed by Add()
    void                        Skip(uint64_t Index); // Nothing about this file (e.g. it can not be parsed), the next files do not wait for it

private:
    // A report
    struct report
    {
        file                    File;
        string                  Buffer;     // Not yet written
        bool                    IsOpen = false;
        bool                    HasError = false;
        void                    Write(const string& Text);
        void                    Flush();
    };
    report                      Metadata;
    report                      Rules;
    report                      Sequence;
    report                      Checksum;
    bool                        Metadata_IsJson = false;
    bool                        Metadata_HasFile = false; // A file is already in the report
    bool                        Metadata_HasFields = false; // The format of the current track has fields of its own, else the track is not in the report
    vector<string>              Metadata_Columns; // Of the current block of the report (CSV)
    struct group
    {
        const char*             Name;
        vector<size_t>          Fields;
    };
    vector<group>               Metadata_Groups; // Fields of the track per group (JSON)

    // Columns of the report about the sequence
    enum column : uint8_t
    {
        Column_FileName,
        Column_ImageFileName,
        Column_SourceImageFileName,
        Column_FramePosition,
        Column_Max
    };
    struct sequence
    {
        map<uint64_t, uint64_t> Seen;       // Numbers already seen: end of each range of numbers by its begin
        uint64_t                Previous = 0;
        bool                    HasPrevious = false;
        bool                    HasIssue = false;
    };
    sequence                    Sequence_Columns[Column_Max];
    size_t                      Sequence_Fields[Column_Max] = {}; // Position of the field of each column in the fields of the track, (size_t)-1 if none
    size_t                      Sequence_Size_Field = (size_t)-1; // Position of the field having the size of the file
    bool                        Sequence_Size_HasIssue = false;
    size_t                      Checksum_Offset_Field = (size_t)-1; // Position of the field having the offset of the image data, no line in the report if none

    // What a file gives to the reports
    struct item
    {
        string                  Metadata;   // Text for the report
        string                  Rules;      // Text for the report
        string                  Checksum;   // Text for the report
        string                  FileName;   // For the report about the sequence
        uint64_t                Numbers[Column_Max];
        uint64_t                Size_Field = 0;
        uint64_t                Size_File = 0;
        uint8_t                 Has = 0;    // A bit per column having a number, bit Column_Max if the size is known
        bool                    IsSkipped = false;
    };
    void                        Write(const item& Item); // Files in the order of the track
    void                        Write_Pending(bool All);
    void                        Sequence_Issue(const item& Item, const char* Column, bool& HasIssue, const char* Issue, const string& Description);

    // Current track
    vector<metadata_field>      Fields;
    const metadata_rules*       Track_Rules = nullptr;
    uint64_t                    Track_Row = 0; // Count of files of the previous tracks
    map<uint64_t, item>         Pending; // Files waiting for a previous file, by position in the track
    uint64_t                    Next = 0; // Position of the next file to write
    mutex                       Mutex;
    condition_variable          Pending_Changed;
};

#endif
