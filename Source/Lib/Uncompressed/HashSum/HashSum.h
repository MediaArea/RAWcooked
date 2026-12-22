/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef HashSumH
#define HashSumH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/CoDec/FFV1/FFV1_Frame.h"
#include "Lib/Utils/FileIO/Input_Base.h"
#include <vector>
#include <mutex>
//---------------------------------------------------------------------------

class hashes
{
public:
    hashes(errors* Errors_Source = nullptr) :
        Errors(Errors_Source)
    {
    }

    // Options
    bool                        CheckFromFiles = false;
    bool                        WouldBeError = false;
    bool                        NotListed_IsInfo = false; // Files without hash are listed in NotListed, not an error (e.g. attachments added by another tool after the encoding)
    std::vector<string>         NotListed;
    const name_patterns*        Excluded = nullptr; // Names not taken from an input directory: in NotFound_Excluded if they are listed in a hash file and not found, not an error
    std::vector<string>         NotFound_Excluded;

    // Structs
    struct value
    {
        // Constructor / Destructor
        value() {}
        value(string const& Name_Source, md5 const& MD5_Source) : Name(Name_Source), MD5(MD5_Source) {}

        // Data
        string                  Name;
        md5                     MD5;
        enum flags
        {
            Flag_IsFound,
            Flag_IsDifferent,
            Flag_IsNotSelected, // Not an error if the file is not found, see NotSelected()
            Flag_Max,
        };
        std::bitset<Flag_Max>   Flags;

        // Operators
        friend bool operator < (value const& l, value const& r) { return l.Name < r.Name || (l.Name == r.Name && l.MD5 < r.MD5); }
        friend bool operator == (value const& l, value const& r) { return l.Name == r.Name && l.MD5 == r.MD5; }
    };
    typedef std::vector<value>  list;

    // Actions
    size_t                      NewHashFile(); // Indicate that a new hash file is tentatively parsed
    void                        ResetHashFile(size_t OldSize); // Indicate that the new hash file is buggy, discard its content, use value from NewHashFile()
    void                        FromHashFile(string const& FileName, md5 const& MD5);
    void                        FromHashFile(buffer_base const& FileName, md5 const& MD5) { FromHashFile(string((const char*)FileName.Data(), FileName.Size()), MD5); }
    void                        Ignore(string const& FileName);
    void                        NotSelected(string const& FileName); // File not decoded (e.g. out of a range of files), not an error if it is not found; after NoMoreHashFiles()
    void                        RemoveEmptyFiles();
    void                        LegacyNamesToUTF8(); // Names not in UTF-8 converted from the ANSI code page of a previous version on Windows
    bool                        NoMoreHashFiles() { if (!IsSorted) NoMoreHashFiles_Internal(); return !List_FromHashFiles.empty(); } // Return true if Hashes are useful
    void                        FromFile(string const& FileName, md5 const& MD5);
    void                        Finish();

    // Info
    size_t                      HashFiles_Count() { return HashFiles.size(); }

private:
    // Internal
    void                        NoMoreHashFiles_Internal();
    void                        FromFile_Internal(string const& FileName, md5 const& MD5);

    // Data
    mutable std::mutex          DataMutex;
    list                        List_FromHashFiles;
    list                        List_FromFiles;
    std::vector<string>         HashFiles;
    bool                        IsSorted = false;

    // Errors
    errors*                     Errors = nullptr;
};

class hashsum : public input_base_uncompressed
{
public:
    hashsum(errors* Errors = nullptr);

    string                      HomePath;

    // Data
    hashes*                     List = nullptr;
    std::vector<string>         Names; // As listed, relative to HomePath

private:
    string                      Flavor_String() { return string(); } /// Not used
    void                        ParseBuffer();
    void                        BufferOverflow() {}; // Not used
};

//---------------------------------------------------------------------------
// Names of the files listed in a checksum file, more tolerant than hashsum (which must understand the whole file and knows only MD5): also with
// the hashes of the other common algorithms, empty lines, comments. Empty if most of the lines are not the ones of a checksum file
vector<string> HashFile_Names(const char* Data, size_t Size);

//---------------------------------------------------------------------------
#endif
