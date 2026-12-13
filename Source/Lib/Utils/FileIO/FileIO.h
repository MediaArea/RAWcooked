/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef FileIOH
#define FileIOH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Utils/Errors/Errors.h"
#include "Lib/Utils/RawFrame/RawFrame.h"
#include <functional>
#include <mutex>
#include <set>
using namespace std;
//---------------------------------------------------------------------------

#if defined(_WIN32) || defined(_WINDOWS)
// File name for the wide API, with the \\?\ prefix if the full path is too long for the Win32 API (MAX_PATH)
wstring WideFileName(const char* FileName);
inline wstring WideFileName(const string& FileName) { return WideFileName(FileName.c_str()); }
// File name from the wide API, in the code page of the ANSI API
string NarrowFileName(const wchar_t* FileName);
#endif //defined(_WIN32) || defined(_WINDOWS)

// Text is valid UTF-8 (no overlong form, no surrogate, nothing above U+10FFFF)
bool IsUTF8(const char* Name, size_t Size);

// File names are in UTF-8, except on Linux (any byte sequence) and on Windows versions without the activeCodePage of the manifest (ANSI code page, names in UTF-8 in files converted to it)
// File names in files of previous versions on Windows are in the ANSI code page of Windows
// Name which is not UTF-8 (from a previous version on Windows) converted to UTF-8, false if the name is already UTF-8
bool FileName_LegacyToUTF8(string& Name);
// Name stored in a file (reversibility data, hash file, Matroska attachment) to a file name
void FileName_FromStored(string& Name);
// Name of a file to write from a name stored in a file (reversibility data, Matroska attachment), relative and never out of the directory of the
// package (a crafted file may have absolute names or directory traversals e.g. "../../file", https://snyk.io/research/zip-slip-vulnerability):
// path separators at the beginning, empty, "." and ".." parts removed ("/" and, on Windows, "\\" as path separators), "/" as path separator,
// characters not allowed in file names replaced by "_" on Windows (the name may differ from the source name, a limitation of the platform)
void FileName_Sanitize(string& Name);
// Name of a file which does not exist in the temporary directory of the system (Prefix, identifier of the process, Suffix), empty if no usable temporary directory
string TempFileName(const string& Prefix, const string& Suffix);
// File To replaced by the file From (same directory), in one step: To is the previous file or the new one, whatever happens; not 0 if not done (From is kept)
// Attributes, permissions, owner (if possible), extended attributes and ACLs (Linux, macOS) and creation time (Windows, macOS) of To are kept; refused if File_Replace_Check() refuses To
// 2 if the backup file of the replace (To + ".rawcooked.bak", Windows only) is already there and not empty (not from this run, it is kept) or still open by another program
// InUse: called with To if it can not be replaced because it is used by another program, true if it must be tried again (not done if To changed meanwhile)
int File_Replace(const string& From, const string& To, const function<bool(const string&)>& InUse = {});
// 0 if the file can be replaced, 1 if it is a symbolic link or a reparse point, 2 if it has several hard links (the other names would not be replaced), 3 if not found
// With Target: a symbolic link is resolved, Target is the path of the file it points to (else To) and the result is about this file; 4 if the link can not be resolved (dangling link, loop)
int File_Replace_Check(const string& To, string* Target = nullptr);
// File having several names (hard links) written again in place, its other names see the change: Head, then the bytes of the file from Tail_Offset (e.g. a bigger header before the same content)
// The file is known by its volume and file ID (Windows) or by its device and inode, whatever the name used: one rewrite at a time for a file, when no file map has it open (the ones of the caller
// are closed before the call), and no file map of it is opened meanwhile (the opening waits)
// Rewrites: filemap::Rewrites() of the file map from which Head was computed; a file written again since then through another name is not written again (what was read from it is outdated)
// The file is first copied to Backup (never a file already there), which restores it if something fails; Backup is deleted, except if the file could not be restored
// InUse: called with FileName if the file can not be opened because it is used by another program (nothing is created yet), true if it must be tried again (not done if the file changed meanwhile)
enum class rewrite
{
    Done,                       // Written again, with the same bytes from Tail_Offset (CRC-32C before and after)
    Same,                       // Written again since Rewrites through another name, with this content: nothing to do
    NotDone,                    // The file is as before (not written or restored), e.g. it can not be opened, its size is not File_Size, or it has another content since Rewrites
    NoBackup,                   // Backup can not be created or is already there, the file is as before
    Checksum,                   // The bytes from Tail_Offset were not the same after the rewrite, the file is restored
    NotRestored,                // The file is not as before and not as wanted, its previous content is in Backup
};
struct rewrite_info
{
    bool                        IsChecked = false;      // The CRC-32C values are computed
    uint32_t                    Crc_Before = 0;         // Of the bytes from Tail_Offset
    uint32_t                    Crc_After = 0;
};
rewrite File_Rewrite(const string& FileName, const string& Backup, const uint8_t* Head, size_t Head_Size, size_t Tail_Offset, size_t File_Size, uint64_t Rewrites, rewrite_info& Info, const function<bool(const string&)>& InUse = {});
int File_Delete(const string& FileName); // Not 0 if not done

// Last error of the system in this thread (GetLastError() on Windows, errno elsewhere), 0 if none since SystemError_Clear()
int SystemError();
void SystemError_Clear();
// Text of an error of the system, with its code
string SystemError_Text(int Code);

// Directory kept open for opening the files in it from their name (cheaper than from the full path, which is parsed again for each file)
class directory
{
public:
    // Constructor/Destructor
                                ~directory() { Close(); }

    // Actions
    int                         Open(const string& Path); // Path of the directory, with the trailing path separator (or empty for the current directory)
    int                         Open_FromFileName(const string& FileName); // Directory containing the file
    bool                        IsOpen() const { return Private != (decltype(Private))-1; }
    void                        Close();

    // Name of the file relative to the directory (pointer in FileName), nullptr if the file is not directly in the directory
    const char*                 RelativeName(const char* FileName) const;

private:
    #if defined(_WIN32) || defined(_WINDOWS)
    void*                       Private = (void*)-1;
    #else //defined(_WIN32) || defined(_WINDOWS)
    int                         Private = (int)-1;
    #endif //defined(_WIN32) || defined(_WINDOWS)
    string                      Path;

    friend class filemap;
};

class filemap : public buffer_view
{
public:
    // Constructor/Destructor
                                filemap() : buffer_view(nullptr, 0) {}
                                ~filemap() { Close(); Header_Buffer_Free(); }

    // Actions
    enum class method
    {
        mmap,
        fstream,
        fopen,
        open,
        #if defined(_WIN32) || defined(_WINDOWS)
        createfile,
        #endif //defined(_WIN32) || defined(_WINDOWS)
        header, // Internal, set by Open_HeaderMode()
    };
    // FileSize: size of the file if known (e.g. from the directory listing), else 0
    // Memory map: the file is opened relative to Dir if it is directly in it, with random access if Dir is provided; on Windows, FileSize is not used (size from the file mapping object, FileSize may be outdated)
    int                         Open_ReadMode(const char* FileName, uintmax_t FileSize = 0, method NewMethod = {}, size_t Begin = {}, size_t End = {}, bool AlsoWtite_ = false, const directory* Dir = nullptr);
    int                         Open_ReadMode(const string& FileName, uintmax_t FileSize = 0, method NewMethod = {}, size_t Begin = {}, size_t End = {}, bool AlsoWrite_ = false) { return Open_ReadMode(FileName.c_str(), FileSize, NewMethod, Begin, End, AlsoWrite_); }
    // Reads only the first HeaderSize bytes, without memory map (cheaper when only the header is needed, e.g. for editing it): Size() is the file size (FileSize if not 0, not checked), Readable_End() the count of bytes read
    // The file is opened relative to Dir if it is directly in it
    // HeaderSize may be WholeFile: the whole file is read sequentially, without the file cache if possible (cheaper when the whole file is read once, e.g. for hashing it), Size() is the count of bytes read
    // (FileSize may be outdated: read up to the end of a smaller file, a bigger file is memory mapped)
    // Files bigger than WholeFile_Max are memory mapped (memory usage: a buffer per thread), see WholeFile_Max_Set()
    static const size_t         WholeFile = (size_t)-1;
    static size_t               WholeFile_Max;
    static void                 WholeFile_Max_Set(size_t ThreadCount); // From the available memory, for a buffer per thread, to be called before opening files in other threads
    int                         Open_HeaderMode(const string& FileName, size_t HeaderSize, bool AlsoWrite_ = false, uintmax_t FileSize = 0, const directory* Dir = nullptr);
    // Reads more bytes if less than End bytes (or the whole file if it is smaller) were read by Open_HeaderMode(), e.g. a header bigger than expected; Data() may change, not after an error (the bytes already read are kept as they are)
    // Nothing to do with the other methods (not an error)
    int                         Header_Extend(size_t End);
    // Writes the bytes from Begin to End of Data() to the file (needed only if the file is not memory mapped)
    int                         Write(size_t Begin, size_t End);
    bool                        IsOpen() { return Private == (decltype(Private))-1 ? false : true; }
    bool                        IsWritable() { return AlsoWrite; } // Opened also for writing
    bool                        IsInUse() { return InUse; } // The last opening, for writing, failed because the file is used by another program
    uint64_t                    Rewrites() { return Links_Rewrites; } // Count of rewrites (File_Rewrite()) of the file when it was opened, whatever the name used, for File_Rewrite(); before Close()
    int                         Remap(size_t Begin = 0, size_t End = 0);
    int                         Close();

    // Memory map kept until released, also after a Remap() or a Close() (memory map method only, else nullptr)
    void*                       Hold();
    static void                 Release(void* Map);

    // End of the bytes readable from Data(), offset in the file (more than Size() if bytes after the end of the file are readable)
    size_t                      Readable_End();
    size_t                      Readable_Begin(); // Offset in the file of the first byte readable from Data()

    // Copy of bytes of the file at Offset, read from the file instead of the memory map (no page faults, faster for a copy), true if not possible (memory map method only)
    bool                        Read(size_t Offset, uint8_t* Buffer, size_t Read_Size);

    // Read errors of memory maps (e.g. network storage unavailable while a file is read): no crash, the content of the map becomes zeros and the error is kept
    struct read_error
    {
        string                  FileName;
        int                     Code; // System error
    };
    // Owner of the errors of the next memory maps (e.g. the errors of a run, several runs may be in the same process)
    void                        ReadErrors_SetOwner(const void* Owner) { ReadErrors_Owner = Owner; }
    // Error of the current memory map (Code 0 if none), then reported only by the caller
    read_error                  ReadError_Take();
    // Errors of the other memory maps of this owner (e.g. held for a hash in another thread), when they are released
    static vector<read_error>   ReadErrors_Take(const void* Owner);

private:
    #if defined(_WIN32) || defined(_WINDOWS)
    void*                       Private = (void*)-1;
    #else //defined(_WIN32) || defined(_WINDOWS)
    int                         Private = (int)-1;
    #endif //defined(_WIN32) || defined(_WINDOWS)
    void*                       Private2 = (void*)-1;
    method                      Method = {};
    bool                        AlsoWrite = false;
    bool                        InUse = false;
    void*                       Map = nullptr; // Memory map, with the count of its users
    string                      FileName; // Name of the file of the memory map, for its read errors
    const void*                 ReadErrors_Owner = nullptr;
    void*                       Links_Node = nullptr; // File having several names, see File_Rewrite()
    uint64_t                    Links_Rewrites = 0;
    size_t                      Header_Size = 0; // Count of bytes read in header mode
    uint8_t*                    Header_Buffer = nullptr; // Buffer for header mode, kept for the next files, aligned for reads without the file cache
    size_t                      Header_Buffer_Size = 0;
    void                        Header_Buffer_Free();
};

// Directories created by the writing of files, usable by several threads
class created_directories
{
public:
    void                        Add(const string& Name);
    bool                        Contains(const string& Name) const; // Name with the same base as the created one, the path separator may be different

private:
    set<string>                 Names; // With "/" as path separator
    mutable mutex               Mutex;
};

class file
{
public:
    // Constructor/Destructor
                                ~file() { Close(); }

    // Actions
    enum return_value
    {
        OK = 0,
        Error_CreateDirectory,
        Error_FileCreate,
        Error_FileAlreadyExists,
        Error_FileWrite,
        Error_Seek,
    };
    return_value                Open_WriteMode(const string& BaseDirectory_Source, const string& OutputFileName_Source, bool RejectIfExists = false, bool Truncate = false, created_directories* CreatedDirectories = nullptr, bool CreateMissingDirectories = true, bool IsPrivate = false); // The missing directories are created (if CreateMissingDirectories), and added to CreatedDirectories; IsPrivate: a created file is readable and writable only by the user (permissions, not on Windows), e.g. a temporary copy of a file whose permissions are set later
    static bool                 CreateDirectories(const string& Name, created_directories* CreatedDirectories = nullptr); // Directory and its missing parents (added to CreatedDirectories), true if the directory exists
    bool                        IsOpen() { return Private == (void*)-1 ? false : true; }
    return_value                Write(const uint8_t* Buffer, size_t Size);
    return_value                Write(const buffer_base& Buffer) { return Write(Buffer.Data(), Buffer.Size()); }
    enum seek_value
    {
        Begin,
        Current,
        End,
    };
    return_value                Seek(int64_t Offset, seek_value Method = Begin);
    return_value                SetEndOfFile();
    return_value                Flush(); // Data written to the disk
    return_value                Close();

private:
    void*                       Private = (void*)-1;
    string                      OutputFileName;
};

#endif
