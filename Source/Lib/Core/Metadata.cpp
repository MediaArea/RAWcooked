/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Core/Metadata.h"
#include "Lib/Core/Global.h"
#include "Lib/Core/Input.h"
#include "Lib/Utils/CRC32/CRC32C.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Order of the values of a field in 2 files, negative if Left is before Right, positive if Left is after Right, 0 if same
static int Compare(metadata_field::type Type, const string& Left, const string& Right)
{
    switch (Type)
    {
    case metadata_field::Unsigned:
    {
        const auto l = strtoull(Left.c_str(), nullptr, 10);
        const auto r = strtoull(Right.c_str(), nullptr, 10);
        return l < r ? -1 : l > r ? 1 : 0;
    }
    case metadata_field::Float: // Read with the numeric locale of the C library, as the parsers write the values
    {
        const auto l = strtod(Left.c_str(), nullptr);
        const auto r = strtod(Right.c_str(), nullptr);
        return l < r ? -1 : l > r ? 1 : 0;
    }
    default: // Text and time code: natural order, numbers inside the text are compared by value
        return input::FileName_Compare(Left, Right);
    }
}

//---------------------------------------------------------------------------
// True if 2 texts are the same once their numbers (runs of digits) are removed
static bool SameWithoutNumbers(const string& Left, const string& Right)
{
    const auto IsDigit = [](char Char) { return Char >= '0' && Char <= '9'; };
    size_t l = 0;
    size_t r = 0;
    for (;;)
    {
        while (l < Left.size() && IsDigit(Left[l]))
            l++;
        while (r < Right.size() && IsDigit(Right[r]))
            r++;
        if (l >= Left.size() || r >= Right.size())
            return l >= Left.size() && r >= Right.size();
        if (Left[l] != Right[r])
            return false;
        l++;
        r++;
    }
}

//---------------------------------------------------------------------------
// Kind of a field with a file more: Kind is the one for the files before it, Previous_Value the value in the last one of them, Value the value in the file
static void Kind_Add(metadata::kind& Kind, metadata_field::type Type, const string& Previous_Value, const string& Value)
{
    if (Kind == metadata::kind::Mixed || Value == Previous_Value)
        return;
    if (Value.empty() || Previous_Value.empty())
    {
        Kind = metadata::kind::Mixed; // Not set in some files only
        return;
    }
    if (Type == metadata_field::Text && !SameWithoutNumbers(Previous_Value, Value))
    {
        Kind = metadata::kind::Mixed; // Not an incremented value (e.g. 2 names in alphabetical order)
        return;
    }
    const auto Order = Compare(Type, Previous_Value, Value);
    if (Order < 0)
        Kind = metadata::kind::Sequence;
    else if (Order > 0)
        Kind = metadata::kind::Mixed; // Decreases
}

//---------------------------------------------------------------------------
void metadata::Init(vector<metadata_field>&& Fields)
{
    Fields_Value.clear();
    Fields_Value.resize(Fields.size());
    for (size_t i = 0; i < Fields.size(); i++)
        Fields_Value[i].Info = Fields[i];
    Ranges.clear();
    FileCount_Value = 0;
    IsComplete_Value = true;
}

//---------------------------------------------------------------------------
void metadata::Add(uint64_t Index, vector<string>&& Values, const vector<bool>& Missing, const vector<bool>& Described)
{
    lock_guard<mutex> Lock(Mutex);

    // Ranges before and after the file
    auto Next = Ranges.upper_bound(Index);
    auto Previous = Next;
    if (Previous == Ranges.begin())
        Previous = Ranges.end(); // None
    else if ((--Previous)->second.End > Index)
        return; // The file at this position is already there
    Values.resize(Fields_Value.size()); // A value per field
    FileCount_Value++;

    // A field can be edited only if all files have a place for it, or if an edit gives it one
    for (size_t i = 0; i < Fields_Value.size() && i < Missing.size(); i++)
        if (Missing[i] && !(Fields_Value[i].Info.Flags & metadata_field::Addable))
            Fields_Value[i].Info.Flags &= (uint8_t)~metadata_field::Editable;
    for (size_t i = 0; i < Fields_Value.size() && i < Described.size(); i++)
        if (Described[i])
            Fields_Value[i].Info.Flags |= metadata_field::Described;

    // The file extends the range it follows, else it is a new range
    if (Previous != Ranges.end() && Previous->second.End == Index)
    {
        auto& Range = Previous->second;
        for (size_t i = 0; i < Fields_Value.size(); i++)
            Kind_Add(Range.Kinds[i], Fields_Value[i].Info.Type, Range.Last[i], Values[i]);
        Range.Last.swap(Values); // The values of the previous file are freed by the caller, out of the lock
        Range.End++;
    }
    else
    {
        range Range;
        Range.End = Index + 1;
        Range.First = Values;
        Range.Last = move(Values);
        Range.Kinds.resize(Fields_Value.size(), kind::Same);
        Previous = Ranges.emplace_hint(Next, Index, move(Range));
    }

    // No more file missing before the next range
    if (Next != Ranges.end() && Next->first == Previous->second.End)
    {
        Merge(Previous->second, Next->second);
        Ranges.erase(Next);
    }
}

//---------------------------------------------------------------------------
void metadata::Finish()
{
    lock_guard<mutex> Lock(Mutex);

    // Files are missing before the first range or between ranges
    if (Ranges.size() > 1 || (!Ranges.empty() && Ranges.begin()->first))
        IsComplete_Value = false;
    while (Ranges.size() > 1)
    {
        auto Next = Ranges.begin();
        ++Next;
        Merge(Ranges.begin()->second, Next->second);
        Ranges.erase(Next);
    }
    if (Ranges.empty())
        return;

    // Summary of all files
    const auto& Range = Ranges.begin()->second;
    for (size_t i = 0; i < Fields_Value.size(); i++)
    {
        auto& Field = Fields_Value[i];
        Field.First = Range.First[i];
        Field.Last = Range.Last[i];
        Field.Kind = Range.Kinds[i];
    }
}

//---------------------------------------------------------------------------
void metadata_rules::Init(vector<metadata_rule>&& Rules, const vector<metadata_field>& Fields, rule_sets RuleSets, const shared_ptr<const custom_rules>& Custom_Source)
{
    Custom = Custom_Source;
    Rules_Value.clear();
    Rules_Value.resize(Rules.size());
    for (size_t i = 0; i < Rules.size(); i++)
    {
        Rules_Value[i].Info = Rules[i];
        Rules_Value[i].Field = Rules[i].Field < Fields.size() ? Fields[Rules[i].Field] : metadata_field();
    }
    Ranges.clear();
    Ranges.resize(Rules.size());
    Checked.clear();
    RuleSets_Value = RuleSets;
    FileCount_Value = 0;
    for (auto& Count : FileCount_RuleSet)
        Count = 0;
}

//---------------------------------------------------------------------------
bool metadata_rules::Ranges_Add(ranges& List, uint64_t Index)
{
    // Ranges before and after the file
    auto Next = List.upper_bound(Index);
    if (Next != List.begin())
    {
        auto Previous = Next;
        --Previous;
        if (Previous->second > Index)
            return false; // Already there
        if (Previous->second == Index)
        {
            // The file extends the range it follows, no more file missing before the next range
            Previous->second++;
            if (Next != List.end() && Next->first == Previous->second)
            {
                Previous->second = Next->second;
                List.erase(Next);
            }
            return true;
        }
    }

    // The file is before the next range, else it is a new range
    auto End = Index + 1;
    if (Next != List.end() && Next->first == End)
    {
        End = Next->second;
        Next = List.erase(Next);
    }
    List.emplace_hint(Next, Index, End);
    return true;
}

//---------------------------------------------------------------------------
void metadata_rules::Add(uint64_t Index, const vector<uint16_t>& Violations)
{
    lock_guard<mutex> Lock(Mutex);

    if (!Ranges_Add(Checked, Index))
        return; // The file at this position is already there
    FileCount_Value++;

    rule_sets RuleSets = 0;
    for (const auto Violation : Violations)
    {
        if (Violation >= Rules_Value.size())
            continue;
        auto& Rule = Rules_Value[Violation];
        Ranges_Add(Ranges[Violation], Index);
        Rule.FileCount++;
        if (Rule.Info.RuleSet < RuleSet_Count && !(RuleSets & (1 << Rule.Info.RuleSet)))
        {
            RuleSets |= (rule_sets)(1 << Rule.Info.RuleSet);
            FileCount_RuleSet[Rule.Info.RuleSet]++; // A file is counted once per rule set
        }
    }
}

//---------------------------------------------------------------------------
void metadata_rules::Finish()
{
    lock_guard<mutex> Lock(Mutex);

    for (size_t i = 0; i < Rules_Value.size(); i++)
    {
        auto& Files = Rules_Value[i].Files;
        Files.clear();
        Files.reserve(Ranges[i].size());
        for (const auto& Range : Ranges[i])
            Files.push_back({ Range.first, Range.second });
        Ranges[i].clear();
    }
    Checked.clear();
}

//---------------------------------------------------------------------------
bool metadata_rules::Contains(const vector<range>& Files, uint64_t Index)
{
    // First range ending after the file
    size_t Begin = 0;
    auto End = Files.size();
    while (Begin < End)
    {
        const auto Middle = Begin + (End - Begin) / 2;
        if (Files[Middle].End <= Index)
            Begin = Middle + 1;
        else
            End = Middle;
    }
    return Begin < Files.size() && Files[Begin].Begin <= Index;
}

//---------------------------------------------------------------------------
void metadata::Merge(range& Range, range& Next)
{
    for (size_t i = 0; i < Fields_Value.size(); i++)
    {
        auto& Kind = Range.Kinds[i];
        if (Kind != kind::Mixed && Next.Kinds[i] != kind::Same)
            Kind = Next.Kinds[i]; // Not the same value in the files of the next range
        Kind_Add(Kind, Fields_Value[i].Info.Type, Range.Last[i], Next.First[i]);
    }
    Range.Last = move(Next.Last);
    Range.End = Next.End;
}

//---------------------------------------------------------------------------
// Reports
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
static const size_t Reports_Pending_Max = 1024; // Count of files waiting for a previous file from which the next files wait
static const size_t Reports_Buffer_Max = 64 * 1024; // Count of bytes from which the content of a report is written
static const char* const Reports_Sequence_Columns[] =
{
    "Filename",
    "Image filename",
    "Source image filename",
    "Frame position in sequence",
};
static const char* const Reports_Size_Column = "Total image file size";
static const char* const Reports_Checksum_Field = "Offset to image data"; // Image data, from this offset to the end of the file
static const char* const Reports_ImageElement = "Image element"; // Beginning of the name of the groups which are subsections
static const char* const Reports_ImageElement_Section = "Image information";

//---------------------------------------------------------------------------
// Text in UTF-8, bytes which are not UTF-8 are converted
static string Reports_Utf8(const string& Value)
{
    string Result(Value);
    FileName_LegacyToUTF8(Result);
    return Result;
}

//---------------------------------------------------------------------------
void Reports_Csv(string& Line, const string& Value, bool LineEnds_CRLF)
{
    if (Value.find_first_of(",\"\r\n") == string::npos)
    {
        Line += Value;
        return;
    }
    Line += '"';
    for (size_t i = 0; i < Value.size(); i++)
    {
        const auto Char = Value[i];
        if (Char == '"')
            Line += '"';
        if (LineEnds_CRLF && (Char == '\r' || Char == '\n'))
        {
            if (Char == '\r' && i + 1 < Value.size() && Value[i + 1] == '\n')
                i++;
            Line += "\r\n";
            continue;
        }
        Line += Char;
    }
    Line += '"';
}

//---------------------------------------------------------------------------
void Reports_Json(string& Text, const string& Value, bool Java_Escapes)
{
    const char* const Digits = Java_Escapes ? "0123456789abcdef" : "0123456789ABCDEF";
    Text += '"';
    for (const auto Char : Value)
    {
        switch (Char)
        {
        case '"': Text += "\\\""; break;
        case '\\': Text += "\\\\"; break;
        case '\n': Text += "\\n"; break;
        case '\r': Text += "\\r"; break;
        case '\t': Text += "\\t"; break;
        default:
            if (Java_Escapes && (Char == '\b' || Char == '\f'))
                Text += Char == '\b' ? "\\b" : "\\f";
            else if ((uint8_t)Char < 0x20)
            {
                Text += "\\u00";
                Text += Digits[(uint8_t)Char >> 4];
                Text += Digits[(uint8_t)Char & 0xF];
            }
            else
                Text += Char;
        }
    }
    Text += '"';
}

//---------------------------------------------------------------------------
// Number at the end of the name of a file, before its extension if any; false if there is none
static bool Reports_Number(const string& Name, uint64_t& Number)
{
    auto Begin = Name.find_last_of("/\\");
    Begin = Begin == string::npos ? 0 : Begin + 1;
    auto End = Name.rfind('.');
    if (End == string::npos || End <= Begin)
        End = Name.size();
    auto Pos = End;
    while (Pos > Begin && Name[Pos - 1] >= '0' && Name[Pos - 1] <= '9')
        Pos--;
    if (Pos == End)
        return false;
    if (End - Pos > 19)
        Pos = End - 19; // The last digits, they fit in the number
    Number = strtoull(Name.substr(Pos, End - Pos).c_str(), nullptr, 10);
    return true;
}

//---------------------------------------------------------------------------
// Value of an unsigned field, false if it is not set
static bool Reports_Unsigned(const string& Value, uint64_t& Number)
{
    if (Value.empty() || Value.find_first_not_of("0123456789") != string::npos)
        return false;
    Number = strtoull(Value.c_str(), nullptr, 10);
    return true;
}

//---------------------------------------------------------------------------
// File of a report created, an existing file is replaced after the agreement of the user; false if it is not created
static bool Reports_Open(file& File, const string& Name, global& Global)
{
    auto Result = File.Open_WriteMode(Name, string(), true);
    if (Result == file::Error_FileAlreadyExists)
    {
        if (Global.Mode == AlwaysNo)
        {
            cerr << "Error: File '" << Name << "' already exists." << endl;
            return false;
        }
        if (Global.Mode != AlwaysYes && (!Global.Question_Callback || !Global.Question_Callback("File '" + Name + "' already exists. Overwrite?")))
            return false;
        Result = File.Open_WriteMode(Name, string(), false, true);
    }
    if (Result)
    {
        cerr << "Error: File '" << Name << "' can not be created." << endl;
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
void reports::report::Write(const string& Text)
{
    if (!IsOpen)
        return;
    Buffer += Text;
    if (Buffer.size() >= Reports_Buffer_Max)
        Flush();
}

//---------------------------------------------------------------------------
void reports::report::Flush()
{
    if (!IsOpen || Buffer.empty())
        return;
    if (File.Write((const uint8_t*)Buffer.data(), Buffer.size()))
        HasError = true;
    Buffer.clear();
}

//---------------------------------------------------------------------------
bool reports::Open(global& Global)
{
    if (!Metadata_FileName.empty())
    {
        if (!Reports_Open(Metadata.File, Metadata_FileName, Global))
            return false;
        Metadata.IsOpen = true;
        auto Extension = Metadata_FileName.size() >= 5 ? Metadata_FileName.substr(Metadata_FileName.size() - 5) : string();
        for (auto& Char : Extension)
            if (Char >= 'A' && Char <= 'Z')
                Char += 'a' - 'A';
        Metadata_IsJson = Extension == ".json";
        if (Metadata_IsJson)
            Metadata.Write("{\"Files\":[");
    }
    if (!Rules_FileName.empty())
    {
        if (!Reports_Open(Rules.File, Rules_FileName, Global))
            return false;
        Rules.IsOpen = true;
        Rules.Write("RowNum,FileName,Section,Subsection,Column,RuleSet,Error\r\n");
    }
    if (!Sequence_FileName.empty())
    {
        if (!Reports_Open(Sequence.File, Sequence_FileName, Global))
            return false;
        Sequence.IsOpen = true;
        Sequence.Write("Filename,Column,Error,Error Description\r\n");
    }
    if (!Checksum_FileName.empty())
    {
        if (!Reports_Open(Checksum.File, Checksum_FileName, Global))
            return false;
        Checksum.IsOpen = true;
        Checksum.Write("RowNum,FileName,CRC-32C\r\n");
    }
    return true;
}

//---------------------------------------------------------------------------
bool reports::Close()
{
    lock_guard<mutex> Lock(Mutex);

    Write_Pending(true); // Files of a track which was not finished
    if (Metadata.IsOpen && Metadata_IsJson)
        Metadata.Write(Metadata_HasFile ? "\n]}\n" : "]}\n");
    auto HasError = false;
    for (const auto Report : { &Metadata, &Rules, &Sequence, &Checksum })
    {
        if (!Report->IsOpen)
            continue;
        Report->Flush();
        if (Report->File.Close())
            Report->HasError = true;
        Report->IsOpen = false;
        if (Report->HasError)
            HasError = true;
    }
    return !HasError;
}

//---------------------------------------------------------------------------
void reports::Track_Begin(const vector<metadata_field>& Fields_Source, const metadata_rules* Rules_Source)
{
    lock_guard<mutex> Lock(Mutex);

    Fields = Fields_Source;
    Track_Rules = Rules_Source;
    Pending.clear();
    Next = 0;

    // Fields of the report about the sequence
    for (size_t i = 0; i < Column_Max; i++)
    {
        Sequence_Columns[i] = sequence();
        Sequence_Fields[i] = (size_t)-1;
    }
    Sequence_Size_Field = (size_t)-1;
    Sequence_Size_HasIssue = false;
    Checksum_Offset_Field = (size_t)-1;
    for (size_t i = 0; i < Fields.size(); i++)
    {
        if (Checksum_Offset_Field == (size_t)-1 && !strcmp(Fields[i].Name, Reports_Checksum_Field))
            Checksum_Offset_Field = i;
        for (size_t j = Column_FileName + 1; j < Column_Max; j++)
            if (Sequence_Fields[j] == (size_t)-1 && !strcmp(Fields[i].Name, Reports_Sequence_Columns[j]))
                Sequence_Fields[j] = i;
        if (Sequence_Size_Field == (size_t)-1 && !strcmp(Fields[i].Name, Reports_Size_Column))
            Sequence_Size_Field = i;
    }

    // Report about the metadata, not for a track having only the fields common to all formats (e.g. audio); the columns of the previous block are kept
    Metadata_HasFields = Fields.size() > input_base_uncompressed::ListMetadata_CommonCount();
    if (!Metadata.IsOpen || !Metadata_HasFields)
        return;
    if (Metadata_IsJson)
    {
        // An object per group
        Metadata_Groups.clear();
        for (size_t i = 0; i < Fields.size(); i++)
        {
            size_t Group = 0;
            while (Group < Metadata_Groups.size() && strcmp(Metadata_Groups[Group].Name, Fields[i].Group))
                Group++;
            if (Group == Metadata_Groups.size())
                Metadata_Groups.push_back({ Fields[i].Group, vector<size_t>() });
            Metadata_Groups[Group].Fields.push_back(i);
        }
        return;
    }

    // A column per field: the name of the field, with its group for a field which is not a key of edit and has the name of another field
    vector<string> Columns;
    Columns.reserve(Fields.size());
    for (size_t i = 0; i < Fields.size(); i++)
    {
        auto IsUnique = true;
        for (size_t j = 0; IsUnique && j < Fields.size(); j++)
            if (j != i && !strcmp(Fields[i].Name, Fields[j].Name))
                IsUnique = false;
        if (IsUnique || (Fields[i].Flags & metadata_field::Editable))
            Columns.push_back(Fields[i].Name);
        else
            Columns.push_back(string(Fields[i].Group) + " - " + Fields[i].Name);
    }
    if (Columns == Metadata_Columns)
        return; // Same block
    string Line;
    if (!Metadata_Columns.empty())
        Line += "\r\n"; // Another block
    Line += "FileName,FilePath,FileSize";
    for (const auto& Column : Columns)
    {
        Line += ',';
        Reports_Csv(Line, Column);
    }
    Line += "\r\n";
    Metadata.Write(Line);
    Metadata_Columns = std::move(Columns);
}

//---------------------------------------------------------------------------
void reports::Track_End(uint64_t FileCount)
{
    lock_guard<mutex> Lock(Mutex);

    Write_Pending(true);
    Track_Row += FileCount;
    Next = 0;
    Fields.clear();
    Track_Rules = nullptr;
}

//---------------------------------------------------------------------------
void reports::Add(uint64_t Index, const string& FileName, uint64_t FileSize, const vector<string>& Values, const vector<bool>& Missing, const vector<uint16_t>& Violations, const uint8_t* Data, size_t Data_Size)
{
    // Content of the reports for this file, out of the lock
    item Item;
    const auto Name_Pos = FileName.find_last_of("/\\");
    const auto Name = Reports_Utf8(FileName.substr(Name_Pos == string::npos ? 0 : Name_Pos + 1)); // Without directory
    if (Metadata.IsOpen && Metadata_HasFields)
    {
        auto& Text = Item.Metadata;
        if (Metadata_IsJson)
        {
            Text += "{\"FileName\":";
            Reports_Json(Text, Name);
            Text += ",\"FilePath\":";
            Reports_Json(Text, Reports_Utf8(FileName));
            Text += ",\"FileSize\":";
            Text += to_string(FileSize);
            for (const auto& Group : Metadata_Groups)
            {
                auto HasField = false;
                for (const auto Field : Group.Fields)
                {
                    if (Field < Missing.size() && Missing[Field])
                        continue; // The file has no place for it
                    if (HasField)
                        Text += ',';
                    else
                    {
                        Text += ',';
                        Reports_Json(Text, Group.Name);
                        Text += ":{";
                        HasField = true;
                    }
                    Reports_Json(Text, Fields[Field].Name);
                    Text += ':';
                    Reports_Json(Text, Field < Values.size() ? Reports_Utf8(Values[Field]) : string());
                }
                if (HasField)
                    Text += '}';
            }
            Text += '}';
        }
        else
        {
            Reports_Csv(Text, Name);
            Text += ',';
            Reports_Csv(Text, Reports_Utf8(FileName));
            Text += ',';
            Text += to_string(FileSize);
            for (size_t i = 0; i < Fields.size(); i++)
            {
                Text += ',';
                if (i < Values.size() && !Values[i].empty())
                    Reports_Csv(Text, Reports_Utf8(Values[i]));
            }
            Text += "\r\n";
        }
    }
    if (Rules.IsOpen && Track_Rules)
    {
        const auto& List = Track_Rules->Rules();
        for (const auto Violation : Violations)
        {
            if (Violation >= List.size())
                continue;
            const auto& Rule = List[Violation];
            if (!(RuleSets & (1 << Rule.Info.RuleSet)) || !Rule.Field.Name)
                continue;
            auto& Text = Item.Rules;
            Text += to_string(Track_Row + Index + 1);
            Text += ',';
            Reports_Csv(Text, Name);
            Text += ',';
            const string Group = Rule.Field.Group ? Rule.Field.Group : "";
            if (!Group.compare(0, strlen(Reports_ImageElement), Reports_ImageElement))
            {
                Text += Reports_ImageElement_Section;
                Text += ',';
                Reports_Csv(Text, Group.size() == strlen(Reports_ImageElement) ? Group + " 1" : Group);
            }
            else
            {
                Reports_Csv(Text, Group);
                Text += ',';
            }
            Text += ',';
            Reports_Csv(Text, Rule.Field.Name);
            Text += ',';
            Reports_Csv(Text, Track_Rules->RuleSet_Name(Rule.Info.RuleSet));
            Text += ',';
            Reports_Csv(Text, Rule.Info.Message ? Rule.Info.Message : "");
            Text += "\r\n";
        }
    }
    if (Sequence.IsOpen)
    {
        Item.FileName = Name;
        if (Reports_Number(Name, Item.Numbers[Column_FileName]))
            Item.Has |= 1 << Column_FileName;
        for (size_t i = Column_FileName + 1; i < Column_Max; i++)
        {
            const auto Field = Sequence_Fields[i];
            if (Field >= Values.size())
                continue;
            if (i == Column_FramePosition ? Reports_Unsigned(Values[Field], Item.Numbers[i]) : Reports_Number(Values[Field], Item.Numbers[i]))
                Item.Has |= 1 << i;
        }
        if (Sequence_Size_Field < Values.size() && FileSize != (uint64_t)-1 && Reports_Unsigned(Values[Sequence_Size_Field], Item.Size_Field))
        {
            Item.Size_File = FileSize;
            Item.Has |= 1 << Column_Max;
        }
    }
    if (Checksum.IsOpen && Checksum_Offset_Field < Values.size())
    {
        auto& Text = Item.Checksum;
        Text += to_string(Track_Row + Index + 1);
        Text += ',';
        Reports_Csv(Text, Name);
        Text += ',';
        uint64_t Offset;
        if (Data && Reports_Unsigned(Values[Checksum_Offset_Field], Offset) && Offset <= Data_Size) // Nothing if the image data is unknown
        {
            // Lower case hexadecimal without leading zeros (at least 2 digits), as embARC
            const auto Value = CRC32C(Data + Offset, Data_Size - (size_t)Offset);
            char Hex[9];
            int Pos = 8;
            Hex[Pos] = '\0';
            for (auto Temp = Value; Temp || Pos > 6; Temp >>= 4)
                Hex[--Pos] = "0123456789abcdef"[Temp & 0xF];
            Text += Hex + Pos;
        }
        Text += "\r\n";
    }

    // In the order of the track; not too many files are kept, the file which is waited for is never blocked
    unique_lock<mutex> Lock(Mutex);
    while (Index > Next && Pending.size() >= Reports_Pending_Max)
        Pending_Changed.wait(Lock);
    if (Index < Next)
        return; // The file at this position is already there
    if (Index != Next)
    {
        Pending.emplace(Index, std::move(Item));
        return;
    }
    Write(Item);
    Next++;
    Write_Pending(false);
    Pending_Changed.notify_all();
}

//---------------------------------------------------------------------------
void reports::Skip(uint64_t Index)
{
    lock_guard<mutex> Lock(Mutex);

    if (Index < Next)
        return;
    if (Index != Next)
    {
        item Item;
        Item.IsSkipped = true;
        Pending.emplace(Index, std::move(Item)); // Not replaced if the file is already there
        return;
    }
    Next++;
    Write_Pending(false);
    Pending_Changed.notify_all();
}

//---------------------------------------------------------------------------
void reports::Write_Pending(bool All)
{
    while (!Pending.empty())
    {
        auto First = Pending.begin();
        if (!All && First->first != Next)
            break;
        Write(First->second);
        Next = First->first + 1;
        Pending.erase(First);
    }
}

//---------------------------------------------------------------------------
void reports::Write(const item& Item)
{
    if (Item.IsSkipped)
        return;
    if (!Item.Metadata.empty())
    {
        if (Metadata_IsJson)
            Metadata.Write(Metadata_HasFile ? ",\n" : "\n");
        Metadata.Write(Item.Metadata);
        Metadata_HasFile = true;
    }
    if (!Item.Rules.empty())
        Rules.Write(Item.Rules);
    if (!Item.Checksum.empty())
        Checksum.Write(Item.Checksum);
    if (!Sequence.IsOpen)
        return;

    // Numbers following each other
    for (size_t i = 0; i < Column_Max; i++)
    {
        if (!(Item.Has & (1 << i)))
            continue;
        auto& Column = Sequence_Columns[i];
        const auto Number = Item.Numbers[i];
        const auto Expected = Column.HasPrevious ? ("expected " + to_string(Column.Previous + 1) + ", ") : string();
        if (!metadata_rules::Ranges_Add(Column.Seen, Number))
        {
            Sequence_Issue(Item, Reports_Sequence_Columns[i], Column.HasIssue, "Duplicates in Sequence", Expected + "found " + to_string(Number) + " (already found)");
            continue; // The next file is expected after the previous one
        }
        if (Column.HasPrevious && Number != Column.Previous + 1)
            Sequence_Issue(Item, Reports_Sequence_Columns[i], Column.HasIssue, "Break in Sequence", Expected + "found " + to_string(Number));
        Column.Previous = Number;
        Column.HasPrevious = true;
    }

    // Size of the file
    if ((Item.Has & (1 << Column_Max)) && Item.Size_File != Item.Size_Field)
        Sequence_Issue(Item, Reports_Size_Column, Sequence_Size_HasIssue, Item.Size_File < Item.Size_Field ? "Truncated" : "Inflated", "expected " + to_string(Item.Size_Field) + " bytes, found " + to_string(Item.Size_File) + " bytes");
}

//---------------------------------------------------------------------------
void reports::Sequence_Issue(const item& Item, const char* Column, bool& HasIssue, const char* Issue, const string& Description)
{
    if (HasIssue && !Sequence_Full)
        return; // Only the first one of the track for this column
    HasIssue = true;
    string Line;
    Reports_Csv(Line, Item.FileName);
    Line += ',';
    Line += Column;
    Line += ',';
    Line += Issue;
    Line += ',';
    Reports_Csv(Line, Description);
    Line += "\r\n";
    Sequence.Write(Line);
}
