/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Uncompressed/HashSum/HashSum.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include <algorithm>
using namespace std;
//---------------------------------------------------------------------------

namespace hashes_issue {

namespace undecodable
{

static const char* MessageText[] =
{
    "files from output are not same as files from source",
    "files present but not listed in source",
    "file names listed in source but not present",
};

enum code : uint8_t
{
    FileComparison,
    FileMissing,
    FileExtra,
    Max
};

namespace undecodable { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // undecodable

namespace invalid
{

static const char* MessageText[] =
{
    "computed hashes are not same as hashes in hash files",
    "files present but not listed in hash file",
    "file names listed in hash file but not present",
};

enum code : uint8_t
{
    FileHashComparison,
    FileHashMissing,
    FileHashExtra,
    Max
};

namespace invalid { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // unparsable

const char** ErrorTexts[] =
{
    undecodable::MessageText,
    nullptr,
    nullptr,
    invalid::MessageText,
};

static_assert(error::type_Max == sizeof(ErrorTexts) / sizeof(const char**), IncoherencyMessage);

} // hashes_issue

//***************************************************************************
// Hashes
//***************************************************************************

//---------------------------------------------------------------------------
struct Hash_FileSearch
{
    bool operator() (hashes::value const& v, string const& s) { return v.Name < s; }
    bool operator() (string const& s, hashes::value const& v) { return s < v.Name; }
};

//---------------------------------------------------------------------------
size_t hashes::NewHashFile()
{
    std::lock_guard<std::mutex> lock(DataMutex);
    return List_FromHashFiles.size();
}

//---------------------------------------------------------------------------
void hashes::ResetHashFile(size_t OldSize)
{
    std::lock_guard<std::mutex> lock(DataMutex);
    List_FromHashFiles.resize(OldSize);
}

//---------------------------------------------------------------------------
void hashes::FromHashFile(string const& FileName, md5 const& MD5)
{
    std::lock_guard<std::mutex> lock(DataMutex);
    List_FromHashFiles.emplace_back(FileName, MD5);
}

//---------------------------------------------------------------------------
void hashes::Ignore(string const& FileName)
{
    std::lock_guard<std::mutex> lock(DataMutex);
    HashFiles.push_back(FileName);
}

//---------------------------------------------------------------------------
void hashes::NotSelected(string const& FileName)
{
    std::lock_guard<std::mutex> lock(DataMutex);
    if (!IsSorted)
        return; // Not expected
    auto Files = equal_range(List_FromHashFiles.begin(), List_FromHashFiles.end(), FileName, Hash_FileSearch());
    for (auto File = Files.first; File != Files.second; ++File)
        File->Flags.set(hashes::value::Flag_IsNotSelected);
}

//---------------------------------------------------------------------------
void hashes::RemoveEmptyFiles()
{
    std::lock_guard<std::mutex> lock(DataMutex);
    md5 EmptyMD5 = { 0xd4, 0x1d, 0x8c, 0xd9, 0x8f, 0x00, 0xb2, 0x04, 0xe9, 0x80, 0x09, 0x98, 0xec, 0xf8, 0x42, 0x7e };

    auto List_FromHashFiles_Size = List_FromHashFiles.size();
    for (size_t i = 0; i < List_FromHashFiles_Size; i++)
    {
        if (List_FromHashFiles[i].MD5 == EmptyMD5)
        {
            List_FromHashFiles.erase(List_FromHashFiles.begin() + i);
            List_FromHashFiles_Size--;
        }
    }
}

//---------------------------------------------------------------------------
void hashes::LegacyNamesToUTF8()
{
    std::lock_guard<std::mutex> lock(DataMutex);
    for (auto& HashItem : List_FromHashFiles)
        FileName_LegacyToUTF8(HashItem.Name);
    if (IsSorted)
        sort(List_FromHashFiles.begin(), List_FromHashFiles.end());
}

//---------------------------------------------------------------------------
void hashes::FromFile(string const& FileName, md5 const& MD5)
{
    std::lock_guard<std::mutex> lock(DataMutex);
    FromFile_Internal(FileName, MD5);
}

//---------------------------------------------------------------------------
void hashes::FromFile_Internal(string const& FileName, md5 const& MD5)
{
    // Hash files maybe not yet there, we wait if we don't know that files are not all there
    if (!IsSorted)
    {
        if (find(HashFiles.begin(), HashFiles.end(), FileName) == HashFiles.end())
            List_FromFiles.emplace_back(FileName, MD5);
        return;
    }

    // Coherency
    if (!CheckFromFiles && List_FromHashFiles.empty())
        return;

    auto Files = equal_range(CheckFromFiles ? List_FromFiles.begin() : List_FromHashFiles.begin(), CheckFromFiles ? List_FromFiles.end() : List_FromHashFiles.end(), FileName, Hash_FileSearch());
    if (Files.first == Files.second)
    {
        if (find(HashFiles.begin(), HashFiles.end(), FileName) == HashFiles.end())
        {
            if (NotListed_IsInfo)
                NotListed.push_back(FileName);
            else if (Errors)
                Errors->Error(IO_Hashes, WouldBeError ? error::type::Undecodable : error::type::Invalid, CheckFromFiles ? (error::generic::code)hashes_issue::undecodable::FileMissing : (error::generic::code)hashes_issue::invalid::FileHashMissing, FileName);
        }
    }
    else
    {
        for (auto File = Files.first; File != Files.second; ++File)
        {
            File->Flags.set(hashes::value::Flag_IsFound);
            if (File->MD5 != MD5)
            {
                if (Errors)
                    Errors->Error(IO_Hashes, WouldBeError ? error::type::Undecodable : error::type::Invalid, CheckFromFiles ? (error::generic::code)hashes_issue::undecodable::FileComparison : (error::generic::code)hashes_issue::invalid::FileHashComparison, FileName);
            }
        }
    }
}

//---------------------------------------------------------------------------
void hashes::NoMoreHashFiles_Internal()
{
    std::lock_guard<std::mutex> lock(DataMutex);
    // Coherency
    if (IsSorted || (!CheckFromFiles && List_FromHashFiles.empty()))
        return;
    IsSorted = true;

    // Sort and make unique
    sort(List_FromHashFiles.begin(),List_FromHashFiles.end());
    List_FromHashFiles.erase(unique(List_FromHashFiles.begin(), List_FromHashFiles.end()), List_FromHashFiles.end());
    sort(List_FromFiles.begin(), List_FromFiles.end()); // Not in the order of the names if the files are hashed by several threads, searched by name if CheckFromFiles is set

    // If hash files are present, parse already registered files
    if (!List_FromHashFiles.empty())
    {
        for (auto Value : List_FromFiles)
            FromFile_Internal(Value.Name, Value.MD5);
    }
}

//---------------------------------------------------------------------------
void hashes::Finish()
{
    std::lock_guard<std::mutex> lock(DataMutex);
    // Coherency
    if (!IsSorted || (!CheckFromFiles && List_FromHashFiles.empty()))
        return;

    // Excluded names, stored with the name of the input directory
    auto Patterns = Excluded ? *Excluded : name_patterns();
    string Root;
    const auto IsExcluded = [&](const string& Name)
    {
        const auto Root_Size = Name.find('/') + 1;
        if (Name.compare(0, Root_Size, Root))
        {
            Root = Name.substr(0, Root_Size);
            Patterns = *Excluded;
            Patterns.Root_Remove({ Root });
        }
        const auto Result = Patterns.Match_WithParents(Name, Root_Size);
        if (Result != name_patterns::Match_IfImage)
            return Result == name_patterns::Match_Yes;
        const auto Image = equal_range(List_FromHashFiles.begin(), List_FromHashFiles.end(), name_patterns::AppleDouble_Image(Name), Hash_FileSearch());
        return Image.first != Image.second && Image.first->Flags[hashes::value::Flag_IsFound];
    };

    for (auto HashItem : List_FromHashFiles)
    {
        if (!HashItem.Flags[hashes::value::Flag_IsFound] && !HashItem.Flags[hashes::value::Flag_IsNotSelected] && find(HashFiles.begin(), HashFiles.end(), HashItem.Name) == HashFiles.end())
        {
            if (Excluded && IsExcluded(HashItem.Name))
            {
                if (NotFound_Excluded.empty() || NotFound_Excluded.back() != HashItem.Name)
                    NotFound_Excluded.push_back(HashItem.Name);
                continue;
            }
            if (Errors)
                Errors->Error(IO_Hashes, WouldBeError ? error::type::Undecodable : error::type::Invalid, CheckFromFiles ? (error::generic::code)hashes_issue::undecodable::FileExtra : (error::generic::code)hashes_issue::invalid::FileHashExtra, HashItem.Name);
        }
    }
}

//***************************************************************************
// HashSum
//***************************************************************************

//---------------------------------------------------------------------------
hashsum::hashsum(errors* Errors_Source) :
    input_base_uncompressed(Errors_Source, Parser_HashSum, true)
{
}

//---------------------------------------------------------------------------
void hashsum::ParseBuffer()
{
    size_t OldSize;
    if (List)
        OldSize = List->NewHashFile();
    Buffer_Offset = 0;

    // Handle path and name, remove file name
    FormatPath(HomePath);
    size_t PathSeparatorPos = HomePath.rfind('/');
    if (PathSeparatorPos != (size_t)-1 && PathSeparatorPos + 1 != HomePath.size())
        HomePath.resize(PathSeparatorPos + 1);
    else
        HomePath.clear();

    size_t Lines_End = 0; // End of the last valid line
    while (Buffer_Offset + 32 + 1 <= Buffer.Size())
    {
        string Name;
        md5 MD5;

        // Check BSD format (also used on macOS)
        bool IsBsd;
        array<uint8_t, 5> BsdStringBegin_Md5 = { 'M', 'D', '5', ' ', '(' };
        array<uint8_t, 4> BsdStringEnd = { ')', ' ', '=', ' ' };
        if (!memcmp(Buffer.Data()+Buffer_Offset, BsdStringBegin_Md5.data(), BsdStringBegin_Md5.size()))
        {
            // Name
            Buffer_Offset += BsdStringBegin_Md5.size();
            size_t Begin = Buffer_Offset;
            while (Buffer_Offset < Buffer.Size() && Buffer[Buffer_Offset] != '\r' && Buffer[Buffer_Offset] != '\n')
                Buffer_Offset++;
            if (Buffer_Offset - Begin < BsdStringEnd.size() + 32)
                break; // Not enough place for ") = " + MD5
            Buffer_Offset -= 32;
            if (memcmp(Buffer.Data() + Buffer_Offset - BsdStringEnd.size(), BsdStringEnd.data(), BsdStringEnd.size()))
                break;
            Name.assign((const char*)Buffer.Data() + Begin, Buffer_Offset - BsdStringEnd.size() - Begin);
            IsBsd = true;
        }
        else
            IsBsd = false;

        // MD5
        uint8_t i = 0;
        for (; i < 16; i++)
        {
            char c1 = Buffer[Buffer_Offset++];
            char c2 = Buffer[Buffer_Offset++];
            if (c1 >= '0' && c1 <= '9')
                c1 -= '0';
            else if (c1 >= 'a' && c1 <= 'f')
            {
                c1 -= 'a';
                c1 += 10;
            }
            else if (c1 >= 'A' && c1 <= 'F')
            {
                c1 -= 'A';
                c1 += 10;
            }
            else
                break;
            if (c2 >= '0' && c2 <= '9')
                c2 -= '0';
            else if (c2 >= 'a' && c2 <= 'z')
            {
                c2 -= 'a';
                c2 += 10;
            }
            else if (c2 >= 'A' && c2 <= 'Z')
            {
                c2 -= 'A';
                c2 += 10;
            }
            else
                break;
            MD5[i] = (c1 << 4) | (c2);
        }
        if (i < 16)
            break; // Not a hash

        if (!IsBsd)
        {
            // Separator(s)
            if (Buffer_Offset >= Buffer.Size())
                break;
            if (Buffer[Buffer_Offset++] != ' ')
                break;
            if (Buffer_Offset >= Buffer.Size())
                break;
            uint8_t c = Buffer[Buffer_Offset];
            if (c == ' ' || c == '*' || c == '?') // "?" is found in shasum --portable
                Buffer_Offset++;

            // Name
            size_t Begin = Buffer_Offset;
            while (Buffer_Offset < Buffer.Size() && Buffer[Buffer_Offset] != '\r' && Buffer[Buffer_Offset] != '\n')
                Buffer_Offset++;
            Name.assign((const char*)Buffer.Data() + Begin, Buffer_Offset - Begin);
        }
        
        // Add
        FileName_FromStored(Name); // E.g. hash file created on Windows in the ANSI code page
        if (List)
            List->FromHashFile(HomePath + Name, MD5);
        Names.push_back(Name);

        // End of line, may be missing at the end of the file
        if (Buffer_Offset < Buffer.Size() && Buffer[Buffer_Offset++] == '\r')
        {
            if (Buffer_Offset < Buffer.Size() && Buffer[Buffer_Offset++] != '\n')
                break;
        }
        Lines_End = Buffer_Offset;
    }

    // Integrity test
    if (Lines_End != Buffer.Size())
    {
        if (List)
            List->ResetHashFile(OldSize);
        return;
    }

    // Detected
    SetDetected();
    SetSupported();
    RegisterAsAttachment();
}

//***************************************************************************
// HashFile_Names
//***************************************************************************

//---------------------------------------------------------------------------
// Count of characters of the hash at the start of a text, 0 if there is no hash
static size_t Hash_Size(const string& Text, size_t Begin)
{
    auto HasLetter = false;
    auto End = Begin;
    for (; End < Text.size(); End++)
    {
        const auto c = Text[End];
        if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            HasLetter = true;
        else if (c < '0' || c > '9')
            break;
    }
    switch (End - Begin)
    {
    case 16: // xxHash64
        return HasLetter ? 16 : 0; // Only digits: may be another number, e.g. a size
    case 32: // MD5
    case 40: // SHA-1
    case 64: // SHA-256
    case 96: // SHA-384
    case 128: // SHA-512
        return End - Begin;
    default:
        return 0;
    }
}

//---------------------------------------------------------------------------
vector<string> HashFile_Names(const char* Data, size_t Size)
{
    static const char Blank[] = " \t";
    vector<string> Names;
    size_t OtherLines = 0;
    size_t Pos = Size >= 3 && !memcmp(Data, "\xEF\xBB\xBF", 3) ? 3 : 0; // UTF-8 BOM
    while (Pos < Size)
    {
        // Line
        const auto Begin = Pos;
        while (Pos < Size && Data[Pos] != '\r' && Data[Pos] != '\n')
            Pos++;
        string Line(Data + Begin, Pos - Begin);
        Pos++;
        Line.erase(0, Line.find_first_not_of(Blank));
        Line.erase(Line.find_last_not_of(Blank) + 1);
        if (Line.empty() || Line[0] == '#' || Line[0] == ';')
            continue;

        // Hash then name (GNU, a line with an escaped name begins with a backslash)
        string Name;
        const size_t Hash_Begin = Line[0] == '\\' ? 1 : 0;
        const auto Hash_End = Hash_Begin + Hash_Size(Line, Hash_Begin);
        if (Hash_End != Hash_Begin)
        {
            const auto Name_Begin = Line.find_first_not_of(Blank, Hash_End);
            if (Name_Begin != Hash_End && Name_Begin != string::npos)
                Name = Line.substr(Name_Begin + (Line[Name_Begin] == '*' || Line[Name_Begin] == '?' ? 1 : 0)); // Mark of the mode of the reading
        }

        // Algorithm, name between parentheses, equal sign, hash (BSD)
        else
        {
            const auto Equal = Line.rfind('=');
            const auto Name_Begin = Line.find('(');
            const auto Name_End = Line.rfind(')', Equal);
            if (Equal != string::npos && Name_Begin && Name_Begin != string::npos && Name_End != string::npos && Name_End > Name_Begin && Line.find_first_not_of(Blank, Name_End + 1) == Equal)
            {
                const auto Hash = Line.find_first_not_of(Blank, Equal + 1);
                if (Hash != string::npos && Hash_Size(Line, Hash) == Line.size() - Hash)
                    Name = Line.substr(Name_Begin + 1, Name_End - Name_Begin - 1);
            }
        }

        if (Name.empty())
        {
            OtherLines++;
            continue;
        }
        FileName_FromStored(Name);
        Names.push_back(move(Name));
    }
    if (OtherLines > Names.size())
        Names.clear(); // E.g. notes with the hash of a file
    return Names;
}
