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
#include <array>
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
// Directory which holds a directory (Parent, with a path separator at its end, empty for a name in the current directory) and name of the directory in it, from the full path if it is not in
// the path (e.g. "."), false if there is none (e.g. root)
bool Directory_Split(const string& Directory, string& Parent, string& Name);
bool Directory_IsSame(const string& Directory1, const string& Directory2); // Both names are the ones of the same directory, false also if it can not be known
// Name of a file which does not exist in the temporary directory of the system (Prefix, identifier of the process, Suffix), empty if no usable temporary directory
string TempFileName(const string& Prefix, const string& Suffix);
// Files created next to a file written again by an edit, their name is the name of the file and a suffix
// Temporary file: new content of a replaced file, or copy under construction of a file before its rewrite in place; the file itself is not changed while it is there
// Original: complete copy of a file as it was before its rewrite in place, there during the rewrite; still there later: the rewrite was interrupted or could not be undone (the file then
// begins with File_Rewrite_Mark, see below), or this copy could not be deleted (the file is complete)
// Backup: file replaced by File_Replace() on Windows, deleted after the replace; still there later (not empty): it may be the file itself (replace interrupted) or its previous content
static const char* const File_Suffix_Temp = ".rawcooked.tmp";
static const char* const File_Suffix_Original = ".rawcooked.orig";
static const char* const File_Suffix_Backup = ".rawcooked.bak";
bool File_IsLeftover(const string& FileName); // Name with one of these suffixes
bool File_Exists(const string& FileName); // Something has this name (also if it can not be opened)

// First bytes of a file while it is written again in place (File_Rewrite()), instead of its own first bytes, which are written last: a file beginning with them is a file whose rewrite
// was interrupted or could not be undone, whatever the name used for reading it; it is half written, its content before the rewrite is in the file with the Original suffix next to
// the name which was used for the rewrite. Not the signature of a file format, and the same value in both byte orders
static const size_t File_Rewrite_Mark_Size = 4;
static const uint8_t File_Rewrite_Mark[File_Rewrite_Mark_Size] = { 0x7E, 0x52, 0x52, 0x7E }; // ~RR~
bool File_IsRewriteMark(const uint8_t* Data, size_t Size); // Data, the first Size bytes of a file, begins with File_Rewrite_Mark
// A file beginning with File_Rewrite_Mark is taken as a file half written by File_Rewrite() only if it may be one: its name, or the name of the file a symbolic link points to, ends with
// Extension (with its dot, any case), or the backup of File_Rewrite() is next to it; another file is what its content says (e.g. a text beginning with these bytes)
bool File_IsRewriteName(const string& FileName, const char* Extension);

// Size and modification time of a file, for knowing if it was changed by another program since it was read
// Bytes, if set by the caller: first bytes of the file as they were read, they are compared too (a write through a memory map may change neither the size nor the modification time)
struct file_state
{
    bool                        IsKnown = false;
    uint64_t                    Size = 0;
    uint64_t                    Time = 0;
    uint64_t                    Time_Low = 0;
    const uint8_t*              Bytes = nullptr;
    size_t                      Bytes_Size = 0;

    bool                        IsSame(const file_state& Other) const { return Size == Other.Size && Time == Other.Time && Time_Low == Other.Time_Low; }
};

// File which can not be written because it is used by another program: called with its name, true if it must be tried again (e.g. the user was asked to free the file)
// IsFree: the opening tried again, to be called before the user is asked (e.g. after the wait for another question); true if the file is open now: nothing to ask
typedef function<bool(const string& FileName, const function<bool()>& IsFree)> file_inuse;

// Termination of the program asked by the user (e.g. Ctrl+C a second time): a file being written again in place or replaced is not left half done
// File_Critical_Stop(): no such write begins from now (it is refused); true if one is in progress: the caller calls it again later, or returns and File_Critical_AtEnd is called
// File_Critical_AtEnd: if set (before any write), called from the thread of the last write in progress when it ends after File_Critical_Stop()
// File_Critical_Messages(): what the callers of the writes say about them (file_critical_hold::Message()), to be shown to the user before the termination; empty if nothing
// File_Critical_Files(): count of such writes in progress, Name (if not null) gets the file of one of them (e.g. for telling the user what is waited for)
// Only atomic values are read and written by File_Critical_Stop(), it may be called from a signal handler
bool File_Critical_Stop();
extern void (*File_Critical_AtEnd)();
string File_Critical_Messages();
size_t File_Critical_Files(string* Name = nullptr);
// Given to File_Rewrite() or File_Replace(): after the write, the termination still waits until this is deleted, so the caller says first what the user must know about the file
// (e.g. it is not restored); nothing is held if the write did not begin, except if it is refused because of the termination: the caller first deletes what it prepared (e.g. From)
class file_critical_hold
{
public:
                                file_critical_hold() {}
                                ~file_critical_hold();
    void                        Message(const string& Text); // Kept for File_Critical_Messages(), if the write began
    bool                        IsHeld = false;             // Set by the write
    bool                        IsBegun = false;            // Set by the write: it began, else it was refused because of the termination
    string                      Name;                       // Set by the write: its file

private:
                                file_critical_hold(const file_critical_hold&);
    file_critical_hold&         operator=(const file_critical_hold&);
};

// Value identifying a run for the edits (File_Rewrite(), filemap::Edit_End()), never 0
uint64_t File_Run_New();

// File To replaced by the file From (same directory), in one step: To is the previous file or the new one, whatever happens (From is kept if not done)
// Attributes, permissions, owner (if possible), extended attributes and ACLs (Linux, macOS) and creation time (Windows, macOS) of To are kept; refused if File_Replace_Check() refuses To
// State, if known: size, modification time and first bytes of To when From was computed from it, checked just before the replace (on Windows other programs can not write in To from this check)
// InUse: called with To if it can not be replaced because it is used by another program
// Hold: see file_critical_hold
// IsStopped: if set, called before the replace and before a new try of it; true if a stop is requested, To is then left as it is
enum class file_replace
{
    Done,
    DoneBackupLeft,             // Done, but the backup file of the replace (Windows only), which is the previous file, could not be deleted
    NotDone,                    // To is as before
    Stopped,                    // IsStopped said to stop before the replace: To is as before
    Changed,                    // To has not the size, the modification time or the first bytes of State: not replaced
    BackupThere,                // The backup file of the replace (Windows only) is already there and not empty (not from this run, it is kept) or still open by another program; To is as before
    InBackup,                   // The replace failed and To could not get its name back (Windows only): it has the name of the backup file
};
file_replace File_Replace(const string& From, const string& To, const file_state& State = {}, const file_inuse& InUse = {}, file_critical_hold* Hold = nullptr, const function<bool()>& IsStopped = {});
// 0 if the file can be replaced, 1 if it is a symbolic link or a reparse point, 2 if it has several hard links (the other names would not be replaced), 3 if not found
// With Target: a symbolic link is resolved, Target is the path of the file it points to (else To) and the result is about this file; 4 if the link can not be resolved (dangling link, loop)
int File_Replace_Check(const string& To, string* Target = nullptr);
// File having several names (hard links) written again in place, its other names see the change: Head, then the bytes of the file from Tail_Offset (e.g. a bigger header before the same content)
// The file is known by its volume and file ID (Windows) or by its device and inode, whatever the name used: one rewrite at a time for a file, when no file map has it open (the ones of the caller
// are closed before the call), and no file map of it is opened meanwhile (the opening waits); refused for a file without such an identity
// Rewrites: filemap::Rewrites() of the file map from which Head was computed; a file written again since then through another name is not written again (what was read from it is outdated)
// Run: the content of a file is changed once in a run, whatever the name used (see also filemap::Edit_Begin()); 0: not checked
// State, if known: filemap::State() of this file map (with the first bytes of the file Head was computed from, if set), the file is not written if it has another size, modification
// time or first bytes when it is opened for the rewrite (changed by another program)
// The file is first copied to Temp (never a file already there), which gets the name Backup (never a file already there) when it is complete, on the disk and compared: Backup is there only
// while the file is written and it restores the file if something fails; it is deleted, except if the file could not be restored (or if the rewrite is interrupted)
// A restored file gets its modification time back (if possible), and it is not written again in this run through another name (Run)
// While it is written, the file begins with File_Rewrite_Mark, on the disk before anything else is written; its first bytes are written last, when the rest is on the disk and read back:
// a file which does not begin with the mark is complete (the previous content or the new one), with or without Backup next to it, and a file which begins with it is half written
// InUse: called with FileName if the file can not be opened because it is used by another program (nothing is created yet)
// Hold: see file_critical_hold
enum class rewrite
{
    Done,                       // Written again, with the same bytes from Tail_Offset (CRC-32C before and after)
    Same,                       // Already changed through another name (since Rewrites, or in this run), with this content: nothing to do
    NotDone,                    // The file is as before (not written or restored), e.g. it can not be opened, its size is not File_Size, or it has another content since Rewrites
    OtherValue,                 // Already changed in this run through another name, with another content: not changed again
    Changed,                    // The file has not the size, the modification time or the first bytes of State: not written
    Interrupted,                // The file begins with File_Rewrite_Mark (a previous rewrite was interrupted or not undone, the file is half written): not written
    BackupThere,                // Backup is already there (from a previous rewrite) and the file is complete: not written, Backup must be deleted first
    TempThere,                  // Temp is already there (not from this run, it is kept), the file is as before
    Stopped,                    // Content.IsStopped said to stop before the file was changed: the file is as before, nothing is left
    NoBackup,                   // Temp or Backup can not be created, the file is as before
    Checksum,                   // The bytes from Tail_Offset were not the same after the rewrite, the file is restored
    NotRestored,                // The file is not as before and not as wanted (it begins with File_Rewrite_Mark), its previous content is in Backup
    Failed,                     // A rewrite through another name failed in this run and the file was restored: not tried again, the file is as before
};
struct rewrite_info
{
    bool                        IsChecked = false;      // The CRC-32C values are computed
    uint32_t                    Crc_Before = 0;         // Of the bytes from Tail_Offset
    uint32_t                    Crc_After = 0;
    bool                        IsBackupLeft = false;   // Backup could not be deleted after the rewrite (Done) or after the file was restored (NotDone, Checksum): the file is complete
};
struct rewrite_file
{
    const uint8_t*              Head = nullptr;
    size_t                      Head_Size = 0;
    size_t                      Tail_Offset = 0;
    size_t                      File_Size = 0;          // Size of the file when Head was computed
    file_state                  State;
    uint64_t                    Rewrites = 0;
    uint64_t                    Run = 0;
    function<bool()>            IsStopped;              // If set, called before the copy of the file and before the file is changed: true if a stop is requested, the file is then left as it is
};
rewrite File_Rewrite(const string& FileName, const string& Temp, const string& Backup, const rewrite_file& Content, rewrite_info& Info, const file_inuse& InUse = {}, file_critical_hold* Hold = nullptr);
// File half written by an interrupted File_Rewrite() (it begins with File_Rewrite_Mark) written again in place with the content of Backup (the copy of the file before the rewrite),
// as File_Rewrite() restores a file: the mark stays until the rest is on the disk and compared with Backup, the first bytes last; then Backup is deleted
// Same rules as File_Rewrite() for the other names of the file, the termination of the program (Hold) and a file used by another program (InUse); Backup is never written
enum class restore
{
    Done,                       // Restored, Backup is deleted (or IsBackupLeft)
    NotHalfWritten,             // The file does not begin with File_Rewrite_Mark (e.g. restored meanwhile through another name): nothing is done
    NotDone,                    // Not restored: the file still begins with the mark (half written, e.g. a write failed) and Backup is kept
};
restore File_Restore(const string& FileName, const string& Backup, bool& IsBackupLeft, const file_inuse& InUse = {}, file_critical_hold* Hold = nullptr);
int File_Delete(const string& FileName); // Not 0 if not done; a file briefly open by another program (e.g. an antivirus) is tried again for a while

// Last error of the system in this thread (GetLastError() on Windows, errno elsewhere), 0 if none since SystemError_Clear()
int SystemError();
void SystemError_Clear();
void SystemError_Set(int Code);
bool SystemError_IsNotFound(int Code); // The file or its directory does not exist
// Text of an error of the system, with its code
string SystemError_Text(int Code);

// Files recognized whatever the name used (e.g. relative and absolute names, other case), from their identity in the file system, or from the text of their name if there is none
class file_identities
{
public:
    void                        Add(const string& FileName); // Ignored if empty
    void                        Add_StandardOutputs(); // Files where the standard output and the standard error of the program are redirected, if any
    bool                        Contains(const string& FileName) const; // Usable by several threads

private:
    vector<string>              Names;
    vector<array<uint64_t, 3>>  Ids;
};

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
    // Writes in place (changes of Data() of a memory map, Write()) which are not cut by the termination of the program asked by the user (see File_Critical_Stop())
    // Write_Begin(): before the first one, FileName is the name of the file; false if the program is being terminated: nothing must be written
    // Write_End(): after the last one; if something was written, the modification time of the file is set here (by Close() for writes without Write_Begin())
    bool                        Write_Begin(const string& FileName);
    void                        Write_End();
    bool                        IsOpen() { return Private == (decltype(Private))-1 ? false : true; }
    bool                        IsWritable() { return AlsoWrite; } // Opened also for writing
    bool                        IsInUse() { return InUse; } // The last opening failed because the file is used by another program
    uint64_t                    Rewrites() { return Links_Rewrites; } // Count of rewrites (File_Rewrite()) of the file when it was opened, whatever the name used, for File_Rewrite(); before Close()
    // Size and modification time of the file, for File_Rewrite() and File_Replace(), not known if the file is not open; to be read before the content of the file used for the new content
    // (the state when the file was opened, or the current one if this would be a request more for each opened file)
    file_state                  State();
    // Edit in place of a file having several names (hard links, see File_Rewrite()): one edit at a time for a file whatever the name used, and its content is changed once in a run
    // Nothing to do for a file having one name
    // Edit_Begin(): before the content of the file is compared with the wanted content, then Data() is the current content of the file (read again if it is not memory mapped); false if not possible, nothing begins
    // Edit_IsDone(): after Edit_Begin(), the content of the file was already changed in this run through any of its names: another content is not written
    // Edit_End(): after the writes, IsChanged if the content of the file is changed
    bool                        Edit_Begin();
    bool                        Edit_IsDone(uint64_t Run);
    void                        Edit_End(uint64_t Run, bool IsChanged);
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
    bool                        IsWritten = false; // Something was written with Write(), see Close()
    bool                        IsWriting = false; // Between Write_Begin() and Write_End()
    file_state                  State_;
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
