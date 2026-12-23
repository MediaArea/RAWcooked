/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef _GNU_SOURCE
    #define _GNU_SOURCE // Needed for ftruncate on GNU compiler
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <fstream>
#include <system_error>
#if defined(_WIN32) || defined(_WINDOWS)
    #include "windows.h"
    #include <winternl.h> // NtCreateFile
    #include <stdio.h>
    #include <fcntl.h>
    #include <io.h> // File existence
    #include <direct.h> // Directory creation
    #include <malloc.h> // _aligned_malloc
    #define access(FileName, Mode) _waccess_s(WideFileName(FileName).c_str(), Mode)
    #define mkdir(FileName) _wmkdir(WideFileName(FileName).c_str())
    #define stat _stat
#else
    #include <cerrno>
    #include <dirent.h>
    #include <fcntl.h>
    #include <glob.h>
    #include <signal.h>
    #include <unistd.h>
    #include <sys/stat.h>
    #include <sys/mman.h>
    #include <sys/time.h>
    #if defined(__APPLE__)
        #include <mach/mach.h> // Available memory
        #include <copyfile.h> // Metadata of a replaced file
        #include <sys/attr.h> // Creation date of a replaced file
    #endif
    #if defined(__linux__)
        #include <sys/xattr.h> // Extended attributes and ACLs of a replaced file
    #endif
#endif
#include "Lib/Utils/FileIO/FileIO.h"
#include "Lib/Utils/CRC32/CRC32C.h"
#if defined(_WIN32) || defined(_WINDOWS)
    #define pclose _pclose
#else
    #define _read read
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
bool IsUTF8(const char* Name, size_t Size)
{
    auto Current = (const uint8_t*)Name;
    auto End = Current + Size;
    while (Current < End)
    {
        auto Value = (uint32_t)*Current++;
        if (Value < 0x80)
            continue;
        size_t Count;
        if ((Value & 0xE0) == 0xC0)
        {
            Count = 1;
            Value &= 0x1F;
        }
        else if ((Value & 0xF0) == 0xE0)
        {
            Count = 2;
            Value &= 0x0F;
        }
        else if ((Value & 0xF8) == 0xF0)
        {
            Count = 3;
            Value &= 0x07;
        }
        else
            return false;
        if ((size_t)(End - Current) < Count)
            return false;
        for (size_t i = 0; i < Count; i++)
        {
            auto Continuation = *Current++;
            if ((Continuation & 0xC0) != 0x80)
                return false;
            Value = (Value << 6) | (Continuation & 0x3F);
        }
        static const uint32_t Minimum[] = { 0x80, 0x800, 0x10000 };
        if (Value < Minimum[Count - 1] || Value > 0x10FFFF || (Value >= 0xD800 && Value <= 0xDFFF))
            return false; // Overlong, out of range or surrogate
    }
    return true;
}

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
// Code page of the ANSI API, UTF-8 with the activeCodePage of the manifest (Windows 10 version 1903 and later)
static UINT FileApisCodePage()
{
    return AreFileApisANSI() ? GetACP() : GetOEMCP();
}

//---------------------------------------------------------------------------
// ANSI code page of the system, code page of the file names in the files created by the versions without the activeCodePage of the manifest
static UINT LegacyCodePage()
{
    static const UINT CodePage = []() -> UINT
    {
        DWORD Value = 0;
        if (!GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, (LPWSTR)&Value, sizeof(Value) / sizeof(WCHAR)) || !Value || Value == CP_UTF8)
            return 1252;
        return (UINT)Value;
    }();
    return CodePage;
}

//---------------------------------------------------------------------------
static wstring ToWide(UINT CodePage, const char* Name, size_t Size)
{
    auto WideSize = MultiByteToWideChar(CodePage, 0, Name, (int)Size, nullptr, 0);
    if (WideSize <= 0)
        return {};
    wstring Result(WideSize, L'\0');
    MultiByteToWideChar(CodePage, 0, Name, (int)Size, &Result[0], WideSize);
    return Result;
}

//---------------------------------------------------------------------------
static string FromWide(UINT CodePage, const wstring& Name)
{
    auto Size = WideCharToMultiByte(CodePage, 0, Name.c_str(), (int)Name.size(), nullptr, 0, nullptr, nullptr);
    if (Size <= 0)
        return {};
    string Result(Size, '\0');
    WideCharToMultiByte(CodePage, 0, Name.c_str(), (int)Name.size(), &Result[0], Size, nullptr, nullptr);
    return Result;
}

//---------------------------------------------------------------------------
// Name in UTF-8 to the code page, each part of the path only if all its characters are in the code page (else kept in UTF-8, as by the previous versions), so the name of a directory is the same for all its files
static string UTF8ToCodePage(UINT CodePage, const string& Name)
{
    string Result;
    size_t Begin = 0;
    for (;;)
    {
        auto End = Name.find_first_of("/\\", Begin);
        if (End == string::npos)
            End = Name.size();
        auto Part = ToWide(CP_UTF8, Name.c_str() + Begin, End - Begin);
        BOOL UsedDefaultChar = FALSE;
        auto Size = Part.empty() ? 0 : WideCharToMultiByte(CodePage, WC_NO_BEST_FIT_CHARS, Part.c_str(), (int)Part.size(), nullptr, 0, nullptr, &UsedDefaultChar);
        string Part_Converted;
        if (Size > 0 && !UsedDefaultChar)
        {
            Part_Converted.resize(Size);
            WideCharToMultiByte(CodePage, WC_NO_BEST_FIT_CHARS, Part.c_str(), (int)Part.size(), &Part_Converted[0], Size, nullptr, nullptr);
        }
        if (!Part_Converted.empty() && Part_Converted.find_first_of("/\\") == string::npos) // A path separator byte is the second byte of a character of a double-byte code page
            Result += Part_Converted;
        else
            Result.append(Name, Begin, End - Begin);
        if (End == Name.size())
            break;
        Result += Name[End];
        Begin = End + 1;
    }
    return Result;
}

//---------------------------------------------------------------------------
static wstring WideName(const char* FileName)
{
    // Same code page as the ANSI API
    auto CodePage = FileApisCodePage();
    auto Size = strlen(FileName);
    if (CodePage == CP_UTF8 && !IsUTF8(FileName, Size))
        CodePage = LegacyCodePage(); // Not UTF-8, e.g. a name from a file created by a previous version, in the ANSI code page
    return ToWide(CodePage, FileName, Size);
}
#else
//---------------------------------------------------------------------------
static string Windows1252ToUTF8(const string& Name)
{
    static const uint16_t Table_80_9F[32] =
    {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    string Result;
    Result.reserve(Name.size() * 2);
    for (auto Char : Name)
    {
        uint32_t Value = (uint8_t)Char;
        if (Value >= 0x80 && Value < 0xA0)
            Value = Table_80_9F[Value - 0x80];
        if (Value < 0x80)
            Result += (char)Value;
        else if (Value < 0x800)
        {
            Result += (char)(0xC0 | (Value >> 6));
            Result += (char)(0x80 | (Value & 0x3F));
        }
        else
        {
            Result += (char)(0xE0 | (Value >> 12));
            Result += (char)(0x80 | ((Value >> 6) & 0x3F));
            Result += (char)(0x80 | (Value & 0x3F));
        }
    }
    return Result;
}
#endif //defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
bool FileName_LegacyToUTF8(string& Name)
{
    if (IsUTF8(Name.c_str(), Name.size()))
        return false;
    #if defined(_WIN32) || defined(_WINDOWS)
        Name = FromWide(CP_UTF8, ToWide(LegacyCodePage(), Name.c_str(), Name.size()));
    #else
        Name = Windows1252ToUTF8(Name);
    #endif
    return true;
}

//---------------------------------------------------------------------------
void FileName_FromStored(string& Name)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        auto CodePage = FileApisCodePage();
        if (CodePage == CP_UTF8)
            FileName_LegacyToUTF8(Name);
        else if (IsUTF8(Name.c_str(), Name.size()))
            Name = UTF8ToCodePage(CodePage, Name); // UTF-8 (e.g. names of attachments written by FFmpeg, file created on Linux, on macOS or on Windows with the UTF-8 code page) to the ANSI code page, else same code page as the previous versions
    #elif defined(__APPLE__)
        FileName_LegacyToUTF8(Name); // Only UTF-8 in the file systems
    #else
        (void)Name; // Any byte sequence is accepted by the file systems, kept as is
    #endif
}

//---------------------------------------------------------------------------
void FileName_Sanitize(string& Name)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        auto IsSeparator = [](char Char) { return Char == '/' || Char == '\\'; };

        // Characters not allowed in file names, and spaces at the beginning or at the end of a part or before a dot
        for (size_t i = 0; i < Name.size(); i++)
        {
            auto& Char = Name[i];
            if (Char == ':'
                || Char == '<'
                || Char == '>'
                || Char == '|'
                || Char == '\"'
                || Char == '?'
                || Char == '*'
                || (Char == ' ' && (i + 1 >= Name.size() || Name[i + 1] == '.' || IsSeparator(Name[i + 1]) || !i || IsSeparator(Name[i - 1]))))
                Char = '_';
        }
    #else
        auto IsSeparator = [](char Char) { return Char == '/'; };
    #endif

    // Parts without the empty ones (leading or repeated path separators), "." and ".." (on Windows any part with only dots, the system removes
    // the trailing dots of a part)
    string Result;
    Result.reserve(Name.size());
    for (size_t Begin = 0; Begin < Name.size();)
    {
        auto End = Begin;
        while (End < Name.size() && !IsSeparator(Name[End]))
            End++;
        auto Size = End - Begin;
        auto IsDotsOnly = Size != 0;
        for (auto i = Begin; i < End && IsDotsOnly; i++)
            if (Name[i] != '.')
                IsDotsOnly = false;
        #if !defined(_WIN32) && !defined(_WINDOWS)
            if (Size > 2)
                IsDotsOnly = false; // Valid name, not a directory traversal
        #endif
        if (Size && !IsDotsOnly)
        {
            if (!Result.empty())
                Result += '/';
            Result.append(Name, Begin, Size);
        }
        Begin = End + 1;
    }
    Name = std::move(Result);
}

#if defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
wstring WideFileName(const char* FileName)
{
    auto Name = WideName(FileName);
    if (Name.empty())
        return {};

    // Already a Win32 file or device namespace name
    if (Name.size() >= 4 && Name[0] == L'\\' && Name[1] == L'\\' && (Name[2] == L'?' || Name[2] == L'.') && Name[3] == L'\\')
        return Name;

    // Full path, the Win32 API would build it (relative path, '/', "..") with the MAX_PATH limitation (MAX_PATH - 12 for directories)
    auto FullSize = GetFullPathNameW(Name.c_str(), 0, nullptr, nullptr);
    if (FullSize < MAX_PATH - 12)
        return Name; // Short enough or not handled (error)
    wstring FullName(FullSize, L'\0');
    FullSize = GetFullPathNameW(Name.c_str(), FullSize, &FullName[0], nullptr);
    if (!FullSize || FullSize >= FullName.size())
        return Name;
    FullName.resize(FullSize);

    // Long path
    if (FullName[0] == L'\\' && FullName[1] == L'\\')
        return L"\\\\?\\UNC" + FullName.substr(1); // UNC path, \\server\share --> \\?\UNC\server\share
    return L"\\\\?\\" + FullName;
}

//---------------------------------------------------------------------------
string NarrowFileName(const wchar_t* FileName)
{
    // Same code page as the ANSI API
    auto CodePage = AreFileApisANSI() ? CP_ACP : CP_OEMCP;
    auto Size = WideCharToMultiByte(CodePage, 0, FileName, -1, nullptr, 0, nullptr, nullptr);
    if (Size <= 1)
        return {};
    string Name(Size, '\0');
    WideCharToMultiByte(CodePage, 0, FileName, -1, &Name[0], Size, nullptr, nullptr);
    Name.resize(Size - 1);
    return Name;
}

//---------------------------------------------------------------------------
// Opens a file from its name relative to a directory, with the same options as CreateFileW() with OPEN_EXISTING and FILE_FLAG_RANDOM_ACCESS
static HANDLE CreateFile_Relative(HANDLE Dir, const char* FileName, DWORD DesiredAccess, DWORD ShareMode)
{
    typedef NTSTATUS (NTAPI* NtCreateFile_Type)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    static const auto NtCreateFile_Ptr = (NtCreateFile_Type)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile"); // Loaded at run time, no need of ntdll.lib
    if (!NtCreateFile_Ptr)
        return INVALID_HANDLE_VALUE;

    auto Name = WideName(FileName);
    auto Name_Size = Name.size() * sizeof(wchar_t);
    if (Name.empty() || Name_Size > 0xFFFE)
        return INVALID_HANDLE_VALUE;
    UNICODE_STRING Name_Unicode;
    Name_Unicode.Length = (USHORT)Name_Size;
    Name_Unicode.MaximumLength = (USHORT)Name_Size;
    Name_Unicode.Buffer = &Name[0];
    OBJECT_ATTRIBUTES Attributes;
    InitializeObjectAttributes(&Attributes, &Name_Unicode, OBJ_CASE_INSENSITIVE, Dir, nullptr);
    IO_STATUS_BLOCK IoStatus;
    HANDLE NewFile;
    const ULONG Disposition_Open = 0x00000001; // FILE_OPEN
    const ULONG Options = 0x00000040 | 0x00000020 | 0x00000800; // FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT (as CreateFileW() without FILE_FLAG_OVERLAPPED) | FILE_RANDOM_ACCESS
    if (NtCreateFile_Ptr(&NewFile, DesiredAccess | SYNCHRONIZE | FILE_READ_ATTRIBUTES, &Attributes, &IoStatus, nullptr, FILE_ATTRIBUTE_NORMAL, ShareMode, Disposition_Open, Options, nullptr, 0) < 0)
        return INVALID_HANDLE_VALUE;
    return NewFile;
}

//---------------------------------------------------------------------------
// File mapping object of a whole file, with the size of the file when the object was created, known without I/O
// No file mapping object for a 0-byte file (not supported by CreateFileMapping), Size is then 0
// Size is (uintmax_t)-1 if not known (error, or should not happen)
static HANDLE CreateFileMapping_Size(HANDLE File, DWORD Protect, uintmax_t& Size)
{
    struct section_basic_information
    {
        PVOID           BaseAddress;
        ULONG           AllocationAttributes;
        LARGE_INTEGER   MaximumSize;
    };
    typedef NTSTATUS (NTAPI* NtQuerySection_Type)(HANDLE, int, PVOID, SIZE_T, PSIZE_T);
    typedef NTSTATUS (NTAPI* RtlGetLastNtStatus_Type)();

    // Loaded at run time, no need of ntdll.lib, and before CreateFileMapping() so its error status is not changed by these calls
    static const auto Ntdll = GetModuleHandleW(L"ntdll.dll");
    static const auto NtQuerySection_Ptr = (NtQuerySection_Type)(void*)GetProcAddress(Ntdll, "NtQuerySection");
    static const auto RtlGetLastNtStatus_Ptr = (RtlGetLastNtStatus_Type)(void*)GetProcAddress(Ntdll, "RtlGetLastNtStatus");

    Size = (uintmax_t)-1;
    auto Mapping = CreateFileMapping(File, 0, Protect, 0, 0, 0);
    if (!Mapping)
    {
        // 0-byte file if the error says it, from the Win32 error and the NT status kept by the thread (no I/O)
        // The Win32 error (ERROR_FILE_INVALID) is not enough, it is also used for other NT statuses (e.g. STATUS_FILE_INVALID, volume externally altered)
        // The NT status is not enough, it is not changed by errors reported only with a Win32 error (e.g. invalid parameter), it may be from a previous error
        const NTSTATUS Status_MappedFileSizeZero = (NTSTATUS)0xC000011EL; // STATUS_MAPPED_FILE_SIZE_ZERO
        if (GetLastError() == ERROR_FILE_INVALID && RtlGetLastNtStatus_Ptr && RtlGetLastNtStatus_Ptr() == Status_MappedFileSizeZero)
            Size = 0;
        return nullptr;
    }

    section_basic_information Info;
    const int SectionBasicInformation = 0;
    if (NtQuerySection_Ptr && NtQuerySection_Ptr(Mapping, SectionBasicInformation, &Info, sizeof(Info), nullptr) >= 0 && Info.MaximumSize.QuadPart >= 0)
        Size = (uintmax_t)Info.MaximumSize.QuadPart;
    return Mapping;
}
#endif //defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
static const char* const PathSeparators = "/\\";
#else //defined(_WIN32) || defined(_WINDOWS)
static const char* const PathSeparators = "/";
#endif //defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
string TempFileName(const string& Prefix, const string& Suffix)
{
    // Temporary directory of the system
    #if defined(_WIN32) || defined(_WINDOWS)
        wchar_t Path[MAX_PATH + 1];
        auto Path_Size = GetTempPathW(MAX_PATH + 1, Path);
        if (!Path_Size || Path_Size > MAX_PATH)
            return {};
        auto Directory = NarrowFileName(Path);
        if (Directory.empty() || WideName(Directory.c_str()) != wstring(Path, Path_Size))
            return {}; // Not representable in the code page of the file names
        auto ProcessId = (unsigned long)GetCurrentProcessId();
    #else
        auto Env = getenv("TMPDIR");
        string Directory = Env && *Env ? Env : "/tmp";
        if (Directory.back() != '/')
            Directory += '/';
        auto ProcessId = (unsigned long)getpid();
    #endif

    // Name not used by another file (e.g. left by a previous process with the same identifier)
    auto Base = Directory + Prefix + '.' + to_string(ProcessId);
    for (int i = 0; i < 100; i++)
    {
        auto Name = Base + (i ? '.' + to_string(i) : string()) + Suffix;
        #if defined(_WIN32) || defined(_WINDOWS)
            auto IsFree = GetFileAttributesW(WideFileName(Name).c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
        #else
            auto IsFree = access(Name.c_str(), F_OK) && errno == ENOENT;
        #endif
        if (IsFree)
            return Name;
    }
    return {};
}

//---------------------------------------------------------------------------
int SystemError()
{
    #if defined(_WIN32) || defined(_WINDOWS)
        return (int)GetLastError();
    #else
        return errno;
    #endif
}

//---------------------------------------------------------------------------
void SystemError_Clear()
{
    #if defined(_WIN32) || defined(_WINDOWS)
        SetLastError(NO_ERROR);
    #else
        errno = 0;
    #endif
}

//---------------------------------------------------------------------------
void SystemError_Set(int Code)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        SetLastError((DWORD)Code);
    #else
        errno = Code;
    #endif
}

//---------------------------------------------------------------------------
bool SystemError_IsNotFound(int Code)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        return Code == ERROR_FILE_NOT_FOUND || Code == ERROR_PATH_NOT_FOUND;
    #else
        return Code == ENOENT || Code == ENOTDIR;
    #endif
}

//---------------------------------------------------------------------------
string SystemError_Text(int Code)
{
    string Text;
    #if defined(_WIN32) || defined(_WINDOWS)
        wchar_t* Buffer = nullptr;
        if (FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)Code, 0, (LPWSTR)&Buffer, 0, nullptr) && Buffer)
            Text = NarrowFileName(Buffer); // Same code page as the file names
        LocalFree(Buffer);
    #else
        Text = generic_category().message(Code); // Thread safe, unlike strerror()
    #endif
    while (!Text.empty() && (Text.back() == '\n' || Text.back() == '\r' || Text.back() == ' ' || Text.back() == '.'))
        Text.pop_back();
    return "system error " + to_string(Code) + (Text.empty() ? string() : (": " + Text));
}

//---------------------------------------------------------------------------
int directory::Open(const string& Path_)
{
    Close();

    // Name of the directory without the trailing path separator, except for a root directory
    auto Name = Path_;
    if (Name.empty())
        Name = '.';
    else if (Name.size() > 1 && strchr(PathSeparators, Name.back()) && Name[Name.size() - 2] != ':')
        Name.pop_back();

    #if defined(_WIN32) || defined(_WINDOWS)
    auto NewDir = CreateFileW(WideFileName(Name).c_str(), FILE_TRAVERSE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, 0);
    if (NewDir == INVALID_HANDLE_VALUE)
        return 1;
    #else //defined(_WIN32) || defined(_WINDOWS)
    auto NewDir = open(Name.c_str(), O_RDONLY | O_DIRECTORY);
    if (NewDir == -1)
        return 1;
    #endif //defined(_WIN32) || defined(_WINDOWS)
    Private = NewDir;
    Path = Path_;
    return 0;
}

//---------------------------------------------------------------------------
int directory::Open_FromFileName(const string& FileName)
{
    auto Path_Size = FileName.find_last_of(PathSeparators);
    return Open(Path_Size == string::npos ? string() : FileName.substr(0, Path_Size + 1));
}

//---------------------------------------------------------------------------
void directory::Close()
{
    if (!IsOpen())
        return;
    #if defined(_WIN32) || defined(_WINDOWS)
    CloseHandle(Private);
    #else //defined(_WIN32) || defined(_WINDOWS)
    close(Private);
    #endif //defined(_WIN32) || defined(_WINDOWS)
    Private = (decltype(Private))-1;
    Path.clear();
}

//---------------------------------------------------------------------------
const char* directory::RelativeName(const char* FileName) const
{
    if (!IsOpen() || strncmp(FileName, Path.c_str(), Path.size()))
        return nullptr;
    auto Name = FileName + Path.size();
    if (!*Name || strpbrk(Name, PathSeparators))
        return nullptr; // Not a file name or in a subdirectory
    return Name;
}

//---------------------------------------------------------------------------
struct private_buffered
{
    union f
    {
        FILE*           File;
        ifstream*       Ifstream;
        int             Int;
        #if defined(_WIN32) || defined(_WINDOWS)
        HANDLE          Handle;
        #endif
    };
    f                   F;
    size_t              Data_Shift = 0;
    size_t              MaxSize = 0;
};

//---------------------------------------------------------------------------
// Files having several names (hard links), known by their volume and file ID (Windows) or by their device and inode, whatever the name used
// A rewrite in place of such a file (File_Rewrite()) changes what is read through its other names: one rewrite at a time for a file,
// not while a file map has the file open, no file map of the file is opened meanwhile, and a file map knows the count of rewrites of the file when it was opened
// An edit in place (filemap::Edit_Begin()) is done through a file map: one at a time for a file, and the run of the last change of its content is known
struct links_id
{
    uint64_t                    Volume = 0;
    uint64_t                    File = 0;
    uint64_t                    File_High = 0;          // Upper part of a 128-bit identifier

    bool operator<(const links_id& Other) const { return Volume != Other.Volume ? Volume < Other.Volume : File != Other.File ? File < Other.File : File_High < Other.File_High; }
    bool operator!=(const links_id& Other) const { return Volume != Other.Volume || File != Other.File || File_High != Other.File_High; }
    bool IsValid() const { return (File || File_High) && (File != (uint64_t)-1 || (File_High && File_High != (uint64_t)-1)); } // Not the values of a file system without identifiers (all bits clear or set, in 64 or 128 bits)
};
struct links_file
{
    size_t                      Readers = 0;            // File maps having the file open
    size_t                      Waiting = 0;            // Rewrites waiting for the end of another one
    bool                        IsWriting = false;      // A rewrite is in progress or waits for the file maps to be closed
    bool                        IsEditing = false;      // An edit in place is in progress
    bool                        IsBroken = false;       // A rewrite failed and the file is not restored: nothing more is written in it
    uint64_t                    Rewrites = 0;           // Count of rewrites which changed the content of the file
    uint64_t                    Run = 0;                // Run of the last change of the content of the file (rewrite or edit in place), 0 if none
    uint64_t                    Failed = 0;             // Run of the last rewrite which failed, the file being restored, 0 if none
    rewrite_info                Info;                   // Of the last rewrite
};
typedef map<links_id, links_file>::value_type links_node;
struct links
{
    mutex                       Mutex;
    condition_variable          Changed;
    map<links_id, links_file>   Files;
    size_t                      Writers = 0;            // Rewrites in progress
    atomic<uint64_t>            Ended{ 0 };             // Count of finished rewrites
};
static links& Links()
{
    static links* const Value = new links; // Never deleted, file maps may be closed when the program exits
    return *Value;
}

//---------------------------------------------------------------------------
bool Directory_Split(const string& Directory, string& Parent, string& Name)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        const auto Separators = "/\\";
    #else
        const auto Separators = "/";
    #endif
    const auto Split = [&](const string& Path)
    {
        const auto End = Path.find_last_not_of(Separators) + 1; // 0 if there are only path separators
        const auto Begin = End ? (Path.find_last_of(Separators, End - 1) + 1) : 0;
        Parent = Path.substr(0, Begin);
        Name = Path.substr(Begin, End - Begin);
    };

    Split(Directory);
    if (Name != "." && Name != "..")
        return !Name.empty();

    // The name is not in the path
    #if defined(_WIN32) || defined(_WINDOWS)
        const auto Path = WideName(Directory.c_str());
        wstring FullName(GetFullPathNameW(Path.c_str(), 0, nullptr, nullptr), L'\0');
        if (FullName.empty() || GetFullPathNameW(Path.c_str(), (DWORD)FullName.size(), &FullName[0], nullptr) >= FullName.size())
            return false;
        Split(NarrowFileName(FullName.c_str()));
    #else
        const auto FullName = realpath(Directory.c_str(), nullptr);
        if (!FullName)
            return false;
        Split(FullName);
        free(FullName);
    #endif
    return !Name.empty();
}

//---------------------------------------------------------------------------
// Identity of an open file (Windows) or of a file from its status, false if not available (also a file system without identifiers); with SeveralNames, also false if the file has only one name
#if defined(_WIN32) || defined(_WINDOWS)
static bool Links_Id(HANDLE File, links_id& Id, bool SeveralNames)
{
    if (SeveralNames)
    {
        // Known without the other queries
        FILE_STANDARD_INFO Standard;
        if (!GetFileInformationByHandleEx(File, FileStandardInfo, &Standard, sizeof(Standard)) || Standard.NumberOfLinks < 2 || Standard.Directory)
            return false;
    }

    // 128-bit identifier if available (FILE_ID_INFO, not on old versions of Windows), the 64-bit one is not unique on all file systems
    struct
    {
        ULONGLONG   VolumeSerialNumber;
        BYTE        FileId[16];
    } Info128;
    Id = {};
    if (GetFileInformationByHandleEx(File, (FILE_INFO_BY_HANDLE_CLASS)18, &Info128, sizeof(Info128))) // FileIdInfo
    {
        Id.Volume = Info128.VolumeSerialNumber;
        memcpy(&Id.File, Info128.FileId, 8);
        memcpy(&Id.File_High, Info128.FileId + 8, 8);
        return Id.IsValid();
    }
    BY_HANDLE_FILE_INFORMATION Info;
    if (!GetFileInformationByHandle(File, &Info))
        return false;
    Id.Volume = Info.dwVolumeSerialNumber;
    Id.File = ((uint64_t)Info.nFileIndexHigh << 32) | Info.nFileIndexLow;
    return Id.IsValid();
}
#else
static bool Links_Id(const struct stat& Info, links_id& Id, bool SeveralNames)
{
    if (SeveralNames && (Info.st_nlink < 2 || !S_ISREG(Info.st_mode)))
        return false;
    Id = {};
    Id.Volume = (uint64_t)Info.st_dev;
    Id.File = (uint64_t)Info.st_ino;
    return Id.IsValid();
}
#endif

//---------------------------------------------------------------------------
// Identity of a file from its name, also while the file is open without sharing; with AlsoDirectory, also of a directory
static bool Links_Id(const string& FileName, links_id& Id, bool AlsoDirectory = false)
{
#if defined(_WIN32) || defined(_WINDOWS)
    const auto Handle = CreateFileW(WideFileName(FileName).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, AlsoDirectory ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return false;
    const auto IsOk = Links_Id(Handle, Id, false);
    CloseHandle(Handle);
    return IsOk;
#else
    (void)AlsoDirectory; // Always
    struct stat Info;
    return !stat(FileName.c_str(), &Info) && Links_Id(Info, Id, false);
#endif
}

//---------------------------------------------------------------------------
// Text of a file name for the comparison of names
static string Name_Normalized(string Name)
{
#if defined(_WIN32) || defined(_WINDOWS)
    replace(Name.begin(), Name.end(), '\\', '/');
#endif
    return Name;
}

//---------------------------------------------------------------------------
void file_identities::Add(const string& FileName)
{
    if (FileName.empty())
        return;
    Names.push_back(Name_Normalized(FileName));
    links_id Id;
    if (Links_Id(FileName, Id))
        Ids.push_back({ { Id.Volume, Id.File, Id.File_High } });
}

//---------------------------------------------------------------------------
void file_identities::Add_StandardOutputs()
{
#if !defined(_WIN32) && !defined(_WINDOWS) // On Windows, a file where they are redirected can not be opened by the analysis if it is in the input
    for (const auto Output : { STDOUT_FILENO, STDERR_FILENO })
    {
        struct stat Info;
        links_id Id;
        if (!fstat(Output, &Info) && S_ISREG(Info.st_mode) && Links_Id(Info, Id, false))
            Ids.push_back({ { Id.Volume, Id.File, Id.File_High } });
    }
#endif
}

//---------------------------------------------------------------------------
bool file_identities::Contains(const string& FileName) const
{
    if (find(Names.begin(), Names.end(), Name_Normalized(FileName)) != Names.end())
        return true;
    links_id Id;
    return !Ids.empty() && Links_Id(FileName, Id) && find(Ids.begin(), Ids.end(), array<uint64_t, 3>{ { Id.Volume, Id.File, Id.File_High } }) != Ids.end();
}

//---------------------------------------------------------------------------
bool Directory_IsSame(const string& Directory1, const string& Directory2)
{
    links_id Id1, Id2;
    return Links_Id(Directory1, Id1, true) && Links_Id(Directory2, Id2, true) && !(Id1 != Id2);
}

//---------------------------------------------------------------------------
// Size and modification time of an open file (Windows) or of a file from its status
#if defined(_WIN32) || defined(_WINDOWS)
static bool File_State(HANDLE File, file_state& State)
{
    State = {};
    BY_HANDLE_FILE_INFORMATION Info;
    if (!GetFileInformationByHandle(File, &Info))
        return false;
    State.IsKnown = true;
    State.Size = ((uint64_t)Info.nFileSizeHigh << 32) | Info.nFileSizeLow;
    State.Time = Info.ftLastWriteTime.dwHighDateTime;
    State.Time_Low = Info.ftLastWriteTime.dwLowDateTime;
    return true;
}
#else
static bool File_State(const struct stat& Info, file_state& State)
{
    State = {};
    State.IsKnown = true;
    State.Size = (uint64_t)Info.st_size;
    #if defined(__APPLE__)
        State.Time = (uint64_t)Info.st_mtimespec.tv_sec;
        State.Time_Low = (uint64_t)Info.st_mtimespec.tv_nsec;
    #else
        State.Time = (uint64_t)Info.st_mtim.tv_sec;
        State.Time_Low = (uint64_t)Info.st_mtim.tv_nsec;
    #endif
    return true;
}
#endif

//---------------------------------------------------------------------------
// The other names of a file matter only when files are written: no request about them in a run which only reads files
static bool Links_IsWanted(bool AlsoWrite)
{
    static atomic<bool> IsUsed{ false };
    if (AlsoWrite)
        IsUsed = true;
    return AlsoWrite || IsUsed;
}

//---------------------------------------------------------------------------
// A file map has the file open; true if the file is being rewritten: it must be closed, then opened again after Links_Wait()
static bool Links_Add(const links_id& Id, void*& Node, uint64_t& Rewrites)
{
    auto& L = Links();
    lock_guard<mutex> Lock(L.Mutex);
    const auto File = L.Files.emplace(Id, links_file()).first;
    if (File->second.IsWriting)
        return true;
    File->second.Readers++;
    Node = &*File;
    Rewrites = File->second.Rewrites;
    return false;
}

//---------------------------------------------------------------------------
// Nothing is kept about a file which is not in use and was not changed
static void Links_Forget(links& L, links_node* Node)
{
    const auto& File = Node->second;
    if (!File.Readers && !File.Waiting && !File.IsWriting && !File.IsEditing && !File.Rewrites && !File.Run && !File.Failed)
        L.Files.erase(Node->first);
}

//---------------------------------------------------------------------------
// The file map closed the file
static void Links_Remove(void* Node_)
{
    auto& L = Links();
    const auto Node = (links_node*)Node_;
    lock_guard<mutex> Lock(L.Mutex);
    if (--Node->second.Readers)
        return;
    const auto IsWaitedFor = Node->second.IsWriting;
    Links_Forget(L, Node);
    if (IsWaitedFor)
        L.Changed.notify_all();
}

//---------------------------------------------------------------------------
// Waits for the end of a rewrite; false if no rewrite is in progress and none ended since Ended was read
static bool Links_Wait(uint64_t Ended)
{
    auto& L = Links();
    unique_lock<mutex> Lock(L.Mutex);
    if (L.Ended == Ended && !L.Writers)
        return false;
    L.Changed.wait(Lock, [&] { return L.Ended != Ended; });
    return true;
}

//---------------------------------------------------------------------------
int filemap::Open_ReadMode(const char* FileName, uintmax_t FileSize, method NewStyle, size_t Begin, size_t End, bool AlsoWrite_, const directory* Dir)
{
    Close();

    AlsoWrite = AlsoWrite_;
    InUse = false;
    State_ = {};

    if (NewStyle != method::mmap)
    {
        Method = NewStyle;
        private_buffered* P = new private_buffered;
        P->MaxSize = End - Begin;

        switch (Method)
        {
        default: // case style::fstream:
        {
            auto Flags = ios::binary;
            if (!FileSize)
            {
                Flags |= ios::ate;
            }
            #if defined(_WIN32) || defined(_WINDOWS)
            auto F = new ifstream(WideFileName(FileName).c_str(), Flags);
            #else //defined(_WIN32) || defined(_WINDOWS)
            auto F = new ifstream(FileName, Flags);
            #endif //defined(_WIN32) || defined(_WINDOWS)
            if (!F->is_open())
            {
                delete F;
                delete P;
                return 1;
            }
            auto ShallSeek = !FileSize || Begin;
            if (!FileSize)
            {
                FileSize = F->tellg();
            }
            if (ShallSeek)
            {
                F->seekg(Begin, F->beg);
                if (!F->good())
                {
                    delete F;
                    delete P;
                    return 1;
                }
            }
            P->F.Ifstream = F;
            break;
        }
        case method::fopen:
        {
            #if defined(_WIN32) || defined(_WINDOWS)
            FILE* F = _wfopen(WideFileName(FileName).c_str(), L"rb");
            #else //defined(_WIN32) || defined(_WINDOWS)
            FILE* F = fopen(FileName, "rb");
            #endif //defined(_WIN32) || defined(_WINDOWS)
            if (!F)
            {
                delete P;
                return 1;
            }
            if (!FileSize)
            {
                #if defined(_WIN32) || defined(_WINDOWS)
                struct _stat64i32 Fstat;
                if (_fstat(_fileno(F), &Fstat))
                #else
                struct stat Fstat;
                if (fstat(fileno(F), &Fstat))
                #endif
                {
                    fclose(F);
                    delete P;
                    return 1;
                }
                FileSize = Fstat.st_size;
            }
            P->F.File = F;
            break;
        }
        case method::open:
        {
            #if defined(_WIN32) || defined(_WINDOWS)
            auto F = _wopen(WideFileName(FileName).c_str(), _O_BINARY | _O_RDONLY | _O_SEQUENTIAL, _S_IREAD);
            #else //defined(_WIN32) || defined(_WINDOWS)
            auto F = open(FileName, O_RDONLY);
            #endif //defined(_WIN32) || defined(_WINDOWS)
            if (F == -1)
            {
                delete P;
                return 1;
            }
            if (!FileSize)
            {
                #if defined(_WIN32) || defined(_WINDOWS)
                struct _stat64i32 Fstat;
                if (_fstat(F, &Fstat))
                #else
                struct stat Fstat;
                if (fstat(F, &Fstat))
                #endif
                {
                    #if defined(_WIN32) || defined(_WINDOWS)
                    _close(F);
                    #else
                    close(F);
                    #endif
                    delete P;
                    return 1;
                }
                FileSize = Fstat.st_size;
            }
            P->F.Int = F;
            break;
        }
        #if defined(_WIN32) || defined(_WINDOWS)
        case method::createfile:
        {
            auto NewFile = CreateFileW(WideFileName(FileName).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, 0);
            if (NewFile == INVALID_HANDLE_VALUE)
            {
                delete P;
                return 1;
            }
            if (!FileSize)
            {
                DWORD FileSizeHigh;
                auto FileSizeLow = GetFileSize(NewFile, &FileSizeHigh);
                if ((FileSizeLow != INVALID_FILE_SIZE || GetLastError() == NO_ERROR) // If no error (special case with 32-bit max value)
                    && (!FileSizeHigh || sizeof(size_t) >= 8)) // Mapping 4+ GiB files is not supported in 32-bit mode
                {
                    FileSize = ((size_t)FileSizeHigh) << 32 | FileSizeLow;
                }
                else
                {
                    CloseHandle(NewFile);
                    delete P;
                    return 1;
                }
            }
            if (Begin)
            {
                LARGE_INTEGER GoTo;
                GoTo.QuadPart = Begin;
                if (!SetFilePointerEx(NewFile, GoTo, nullptr, 0))
                {
                    CloseHandle(NewFile);
                    delete P;
                    return 1;
                }
                P->Data_Shift = Begin;
            }
            P->F.Handle = NewFile;
            break;
        }
        #endif //defined(_WIN32) || defined(_WINDOWS)
        }

        auto Buffer = new uint8_t[P->MaxSize];
        P->Data_Shift -= P->MaxSize;
        AssignBase(Buffer - P->Data_Shift, FileSize);
        Private2 = (decltype(Private2))P;

        return Remap(Begin, End);
    }

    this->FileName = FileName;

    // Open, relative to the directory if possible
    // Random access if a directory is provided (only the beginning of the files is needed): no read-ahead of the rest of the files
    auto FileName_Relative = Dir ? Dir->RelativeName(FileName) : nullptr;
#if defined(_WIN32) || defined(_WINDOWS)
    static const DWORD DesiredAccess[2] = { GENERIC_READ, GENERIC_READ | GENERIC_WRITE };
    static const DWORD ShareMode[2] = { FILE_SHARE_READ, FILE_SHARE_READ | FILE_SHARE_WRITE };
    static const DWORD Flags[2] = { FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, FILE_ATTRIBUTE_NORMAL };
    HANDLE NewFile;
    for (;;)
    {
        const uint64_t Rewrites_Ended = Links().Ended;
        NewFile = FileName_Relative ? CreateFile_Relative(Dir->Private, FileName_Relative, DesiredAccess[AlsoWrite], ShareMode[AlsoWrite]) : INVALID_HANDLE_VALUE;
        if (NewFile == INVALID_HANDLE_VALUE)
            NewFile = CreateFileW(WideFileName(FileName).c_str(), DesiredAccess[AlsoWrite], ShareMode[AlsoWrite], 0, OPEN_EXISTING, Dir ? (FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS) : Flags[AlsoWrite], 0);
        if (NewFile == INVALID_HANDLE_VALUE)
        {
            // A file being rewritten through another of its names is opened without sharing, it is opened after the rewrite
            const auto Error = GetLastError();
            if (Error == ERROR_SHARING_VIOLATION && Links_Wait(Rewrites_Ended))
                continue;
            InUse = Error == ERROR_SHARING_VIOLATION || Error == ERROR_LOCK_VIOLATION;
            return 1;
        }
        links_id Id;
        if (!Links_IsWanted(AlsoWrite) || !Links_Id(NewFile, Id, true) || !Links_Add(Id, Links_Node, Links_Rewrites))
            break;
        CloseHandle(NewFile);
        Links_Wait(Rewrites_Ended);
    }

    // Size of the file from the file mapping object (known without I/O), FileSize is not used: it may be outdated
    // (e.g. size from the directory listing, the directory entry of a hard link keeps the old size after a change of the file through another link)
    static const DWORD Protects[2] = { PAGE_READONLY, PAGE_READWRITE };
    auto NewMapping = CreateFileMapping_Size(NewFile, Protects[AlsoWrite], FileSize);
    if (FileSize == (uintmax_t)-1)
    {
        // From the file if the size is not known from CreateFileMapping (error, or should not happen), without file mapping object only a 0-byte file is accepted
        LARGE_INTEGER FileSize_Temp;
        if (GetFileSizeEx(NewFile, &FileSize_Temp) && (NewMapping || !FileSize_Temp.QuadPart))
            FileSize = (uintmax_t)FileSize_Temp.QuadPart;
    }
    if (FileSize == (uintmax_t)-1 || (sizeof(size_t) < 8 && FileSize >> 32)) // Error, or mapping 4+ GiB files is not supported in 32-bit mode
    {
        if (NewMapping)
            CloseHandle(NewMapping);
        Private = NewFile;
        Close();
        return 1;
    }
    Private = NewFile;
    if (NewMapping)
        Private2 = NewMapping;
    // Else 0-byte file (CreateFileMapping does not support 0-byte files), so we will map manually to nullptr
#else
    static const int oflag[2] = { O_RDONLY, O_RDWR };
    int fd;
    struct stat Fstat;
    bool HasStat;
    for (;;)
    {
        const uint64_t Rewrites_Ended = Links().Ended;
        fd = FileName_Relative ? openat(Dir->Private, FileName_Relative, oflag[AlsoWrite], 0) : -1;
        if (fd == -1)
            fd = open(FileName, oflag[AlsoWrite], 0);
        if (fd == -1)
        {
            InUse = errno == ETXTBSY || errno == EBUSY;
            return 1;
        }

        // A file being rewritten through another of its names is opened after the rewrite
        HasStat = (Links_IsWanted(AlsoWrite) || !FileSize) && !fstat(fd, &Fstat);
        links_id Id;
        if (!HasStat || !Links_Id(Fstat, Id, true) || !Links_Add(Id, Links_Node, Links_Rewrites))
            break;
        close(fd);
        Links_Wait(Rewrites_Ended);
    }
    Private = fd;
    if (HasStat)
        File_State(Fstat, State_);
    if (Links_Node)
        FileSize = Fstat.st_size; // The known size may be outdated, the file may be changed through another of its names
    if (Dir)
    {
        #if defined(POSIX_FADV_RANDOM)
            posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM); // Linux and others
        #elif defined(F_RDAHEAD)
            fcntl(fd, F_RDAHEAD, 0); // macOS
        #endif
    }
    if (!FileSize)
    {
        if (!HasStat)
        {
            Close();
            return 1;
        }
        FileSize = Fstat.st_size;
    }
    if (sizeof(size_t) < 8 && FileSize >> 32) // Mapping 4+ GiB files is not supported in 32-bit mode
    {
        Close();
        return 1;
    }
#endif

    AssignKeepDataBase(FileSize); // Intermediate, Remap() will set the data pointer
    return Remap();
}

//---------------------------------------------------------------------------
// Available physical memory, 0 if unknown
static uint64_t AvailableMemory()
{
    #if defined(_WIN32) || defined(_WINDOWS)
        MEMORYSTATUSEX Status;
        Status.dwLength = sizeof(Status);
        if (GlobalMemoryStatusEx(&Status))
            return Status.ullAvailPhys;
    #elif defined(__APPLE__)
        vm_statistics64_data_t Stats;
        mach_msg_type_number_t Count = HOST_VM_INFO64_COUNT;
        vm_size_t PageSize;
        if (host_page_size(mach_host_self(), &PageSize) == KERN_SUCCESS && host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&Stats, &Count) == KERN_SUCCESS)
            return ((uint64_t)Stats.free_count + Stats.inactive_count + Stats.purgeable_count) * PageSize; // Inactive and purgeable pages can be reused
    #else
        // MemAvailable includes the file cache which can be freed (Linux)
        if (auto File = fopen("/proc/meminfo", "r"))
        {
            char Line[256];
            unsigned long long Value = 0;
            while (fgets(Line, sizeof(Line), File))
                if (sscanf(Line, "MemAvailable: %llu kB", &Value) == 1)
                    break;
            fclose(File);
            if (Value)
                return (uint64_t)Value * 1024;
        }
        #if defined(_SC_AVPHYS_PAGES) && defined(_SC_PAGESIZE)
            auto Pages = sysconf(_SC_AVPHYS_PAGES);
            auto PageSize = sysconf(_SC_PAGESIZE);
            if (Pages > 0 && PageSize > 0)
                return (uint64_t)Pages * PageSize;
        #endif
    #endif
    return 0;
}

//---------------------------------------------------------------------------
size_t filemap::WholeFile_Max = 128 * 1024 * 1024; // Default if the available memory is unknown

//---------------------------------------------------------------------------
void filemap::WholeFile_Max_Set(size_t ThreadCount)
{
    // Up to a quarter of the available memory for the buffers of all threads (bigger files are memory mapped, without committed memory)
    // Up to 1 GiB per file (single read call)
    auto Memory = AvailableMemory();
    if (!Memory || !ThreadCount)
        return;
    auto Max = Memory / 4 / ThreadCount;
    const uint64_t Max_Max = 1024 * 1024 * 1024;
    if (Max > Max_Max)
        Max = Max_Max;
    WholeFile_Max = (size_t)Max;
}

//---------------------------------------------------------------------------
int filemap::Open_HeaderMode(const string& FileName, size_t HeaderSize, bool AlsoWrite_, uintmax_t FileSize, const directory* Dir)
{
    Close();

    AlsoWrite = AlsoWrite_;
    InUse = false;
    State_ = {};
    Method = method::header;
    auto IsWholeFile = HeaderSize == WholeFile;

    // Open, relative to the directory if possible
    // Header: random access, no read-ahead of the content after the header
    // Whole file: sequential access, without the file cache on Windows (memory map and file cache cost a lot of CPU when the whole file is read once)
    auto FileName_Relative = Dir && !IsWholeFile ? Dir->RelativeName(FileName.c_str()) : nullptr;
    static const size_t SectorSize = 4096; // Alignment needed without the file cache, 4096 is a multiple of all usual sector sizes
#if defined(_WIN32) || defined(_WINDOWS)
    static const DWORD DesiredAccess[2] = { GENERIC_READ, GENERIC_READ | GENERIC_WRITE };
    static const DWORD ShareMode[2] = { FILE_SHARE_READ, FILE_SHARE_READ | FILE_SHARE_WRITE };
    HANDLE NewFile;
    for (;;)
    {
        const uint64_t Rewrites_Ended = Links().Ended;
        NewFile = FileName_Relative ? CreateFile_Relative(Dir->Private, FileName_Relative, DesiredAccess[AlsoWrite], ShareMode[AlsoWrite]) : INVALID_HANDLE_VALUE;
        if (NewFile == INVALID_HANDLE_VALUE)
            NewFile = CreateFileW(WideFileName(FileName).c_str(), DesiredAccess[AlsoWrite], ShareMode[AlsoWrite], 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | (IsWholeFile ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN) : FILE_FLAG_RANDOM_ACCESS), 0);
        if (NewFile == INVALID_HANDLE_VALUE)
        {
            // As in Open_ReadMode()
            const auto Error = GetLastError();
            if (Error == ERROR_SHARING_VIOLATION && Links_Wait(Rewrites_Ended))
                continue;
            Close();
            InUse = Error == ERROR_SHARING_VIOLATION || Error == ERROR_LOCK_VIOLATION;
            return 1;
        }
        links_id Id;
        if (!Links_IsWanted(AlsoWrite) || !Links_Id(NewFile, Id, true) || !Links_Add(Id, Links_Node, Links_Rewrites))
            break;
        CloseHandle(NewFile);
        Links_Wait(Rewrites_Ended);
    }
    Private = NewFile;
    if (Links_Node)
        FileSize = 0; // The known size may be outdated, the file may be changed through another of its names
    if (!FileSize)
    {
        LARGE_INTEGER FileSize_Temp;
        if (!GetFileSizeEx(NewFile, &FileSize_Temp))
        {
            Close();
            return 1;
        }
        FileSize = FileSize_Temp.QuadPart;
    }
#else
    static const int oflag[2] = { O_RDONLY, O_RDWR };
    int fd;
    struct stat Fstat;
    bool HasStat;
    for (;;)
    {
        const uint64_t Rewrites_Ended = Links().Ended;
        fd = FileName_Relative ? openat(Dir->Private, FileName_Relative, oflag[AlsoWrite], 0) : -1;
        #if defined(O_DIRECT)
            if (fd == -1 && IsWholeFile)
                fd = open(FileName.c_str(), oflag[AlsoWrite] | O_DIRECT, 0); // Linux and others, may be not supported by the file system
        #endif
        if (fd == -1)
            fd = open(FileName.c_str(), oflag[AlsoWrite], 0);
        if (fd == -1)
        {
            const auto Error = errno;
            Close();
            InUse = Error == ETXTBSY || Error == EBUSY;
            return 1;
        }

        // As in Open_ReadMode()
        HasStat = (Links_IsWanted(AlsoWrite) || !FileSize) && !fstat(fd, &Fstat);
        links_id Id;
        if (!HasStat || !Links_Id(Fstat, Id, true) || !Links_Add(Id, Links_Node, Links_Rewrites))
            break;
        close(fd);
        Links_Wait(Rewrites_Ended);
    }
    Private = fd;
    if (HasStat)
        File_State(Fstat, State_);
    if (Links_Node)
        FileSize = Fstat.st_size; // The known size may be outdated, the file may be changed through another of its names
    if (IsWholeFile)
    {
        #if defined(F_NOCACHE)
            fcntl(fd, F_NOCACHE, 1); // macOS
        #elif defined(POSIX_FADV_SEQUENTIAL)
            posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL); // Without O_DIRECT
        #endif
    }
    else
    {
        #if defined(POSIX_FADV_RANDOM)
            posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM); // Linux and others
        #elif defined(F_RDAHEAD)
            fcntl(fd, F_RDAHEAD, 0); // macOS
        #endif
    }
    if (!FileSize)
    {
        if (!HasStat)
        {
            Close();
            return 1;
        }
        FileSize = Fstat.st_size;
    }
#endif
    // Whole file: memory map if the file is big (memory usage), also for 4+ GiB in 32-bit mode (the memory map checks the size of the file, FileSize may be outdated)
    if (IsWholeFile && FileSize > WholeFile_Max)
    {
        Close();
        return Open_ReadMode(FileName.c_str(), FileSize, {}, {}, {}, AlsoWrite_);
    }

    if (sizeof(size_t) < 8 && FileSize >> 32) // Files of 4+ GiB are not supported in 32-bit mode
    {
        Close();
        return 1;
    }

    // Read
    if (HeaderSize > FileSize)
        HeaderSize = (size_t)FileSize;
    if (!HeaderSize)
        return 0; // Special case for 0-byte files
    auto ReadSize = HeaderSize;
    if (IsWholeFile)
        ReadSize = (ReadSize / SectorSize + 1) * SectorSize; // Without the file cache, the size is a multiple of the sector size, and at least 1 byte more than FileSize for detecting a bigger file without querying its size (FileSize may be outdated, e.g. from the directory listing)
    if (ReadSize > Header_Buffer_Size) // Reuse of the buffer of the previous file if big enough
    {
        Header_Buffer_Free();
        #if defined(_WIN32) || defined(_WINDOWS)
            Header_Buffer = (uint8_t*)_aligned_malloc(ReadSize, SectorSize);
        #else //defined(_WIN32) || defined(_WINDOWS)
            void* Temp;
            Header_Buffer = posix_memalign(&Temp, SectorSize, ReadSize) ? nullptr : (uint8_t*)Temp;
        #endif //defined(_WIN32) || defined(_WINDOWS)
        if (!Header_Buffer)
        {
            Close();
            return 1;
        }
        Header_Buffer_Size = ReadSize;
    }
    auto Header = Header_Buffer;
#if defined(_WIN32) || defined(_WINDOWS)
    DWORD BytesRead;
    if (ReadSize > (DWORD)-1 || !ReadFile(Private, Header, (DWORD)ReadSize, &BytesRead, nullptr))
    {
        Close();
        if (IsWholeFile)
            return Open_ReadMode(FileName.c_str(), FileSize, {}, {}, {}, AlsoWrite_); // E.g. file system not supporting reads without the file cache
        return 1;
    }
    Header_Size = BytesRead;
#else
    auto ReadError = false;
    while (Header_Size < HeaderSize) // Up to the needed bytes, no additional call for detecting the end of the file
    {
        auto BytesRead = read(Private, Header + Header_Size, ReadSize - Header_Size); // Size rounded up as needed without the file cache
        if (BytesRead <= 0)
        {
            ReadError = BytesRead < 0; // Else end of a smaller file
            break;
        }
        Header_Size += BytesRead;
    }
    if (IsWholeFile && ReadError)
    {
        Close();
        return Open_ReadMode(FileName.c_str(), FileSize, {}, {}, {}, AlsoWrite_); // E.g. file system not supporting reads without the file cache
    }
#endif
    if (IsWholeFile && Header_Size > HeaderSize)
    {
        // The file is bigger than FileSize, which was outdated: memory map with the size of the file
        Close();
        return Open_ReadMode(FileName.c_str(), 0, {}, {}, {}, AlsoWrite_);
    }
    // If the file is smaller than FileSize, Size() is the count of bytes read (end of the file)
    AssignBase(Header, IsWholeFile ? Header_Size : (size_t)FileSize);

    return 0;
}

//---------------------------------------------------------------------------
int filemap::Header_Extend(size_t End)
{
    if (Method != method::header)
        return 0; // Not limited to a header
    if (End > Size())
        End = Size();
    if (End <= Header_Size)
        return 0;

    // Bigger buffer, with the bytes already read (they may be modified)
    // The current buffer is replaced only when all is read: it is still the one in use after a failure
    uint8_t* NewBuffer = nullptr;
    size_t NewSize = 0;
    if (End > Header_Buffer_Size)
    {
        static const size_t SectorSize = 4096; // As in Open_HeaderMode()
        NewSize = (End / SectorSize + 1) * SectorSize;
        #if defined(_WIN32) || defined(_WINDOWS)
            NewBuffer = (uint8_t*)_aligned_malloc(NewSize, SectorSize);
        #else //defined(_WIN32) || defined(_WINDOWS)
            void* Temp;
            NewBuffer = posix_memalign(&Temp, SectorSize, NewSize) ? nullptr : (uint8_t*)Temp;
        #endif //defined(_WIN32) || defined(_WINDOWS)
        if (!NewBuffer)
            return 1;
        memcpy(NewBuffer, Header_Buffer, Header_Size);
    }

    // Read, from the end of the bytes already read
    const auto Read_Buffer = NewBuffer ? NewBuffer : Header_Buffer;
    auto Read_Size = Header_Size;
    while (Read_Size < End)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Read_Size;
        Overlapped.OffsetHigh = (DWORD)((uint64_t)Read_Size >> 32);
        DWORD BytesRead = 0;
        const auto ReadSize = End - Read_Size;
        if (!ReadFile(Private, Read_Buffer + Read_Size, ReadSize < 0x40000000 ? (DWORD)ReadSize : 0x40000000, &BytesRead, &Overlapped) || !BytesRead)
            break;
#else
        auto BytesRead = pread(Private, Read_Buffer + Read_Size, End - Read_Size, (off_t)Read_Size);
        if (BytesRead <= 0)
        {
            if (BytesRead && errno == EINTR)
                continue;
            break;
        }
#endif
        Read_Size += (size_t)BytesRead;
    }
    if (Read_Size < End)
    {
        // Nothing changes
        #if defined(_WIN32) || defined(_WINDOWS)
            _aligned_free(NewBuffer);
        #else //defined(_WIN32) || defined(_WINDOWS)
            free(NewBuffer);
        #endif //defined(_WIN32) || defined(_WINDOWS)
        return 1;
    }
    if (NewBuffer)
    {
        Header_Buffer_Free();
        Header_Buffer = NewBuffer;
        Header_Buffer_Size = NewSize;
        AssignKeepSizeBase(Header_Buffer);
    }
    Header_Size = Read_Size;
    return 0;
}

//---------------------------------------------------------------------------
bool filemap::Edit_Begin()
{
    if (!Links_Node)
        return true;
    auto& L = Links();
    auto& File = ((links_node*)Links_Node)->second;
    {
        unique_lock<mutex> Lock(L.Mutex);
        L.Changed.wait(Lock, [&] { return !File.IsEditing; });
        if (File.IsBroken)
            return false;
        File.IsEditing = true;
    }
    if (Method != method::header || !Header_Size)
        return true; // Memory map: the content of the file

    // What was read may be outdated (edit through another name since then)
    size_t Read_Size = 0;
    while (Read_Size < Header_Size)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Read_Size;
        Overlapped.OffsetHigh = (DWORD)((uint64_t)Read_Size >> 32);
        DWORD BytesRead = 0;
        const auto ReadSize = Header_Size - Read_Size;
        if (!ReadFile(Private, Header_Buffer + Read_Size, ReadSize < 0x40000000 ? (DWORD)ReadSize : 0x40000000, &BytesRead, &Overlapped) || !BytesRead)
            break;
#else
        auto BytesRead = pread(Private, Header_Buffer + Read_Size, Header_Size - Read_Size, (off_t)Read_Size);
        if (BytesRead <= 0)
        {
            if (BytesRead && errno == EINTR)
                continue;
            break;
        }
#endif
        Read_Size += (size_t)BytesRead;
    }
    if (Read_Size < Header_Size)
    {
        Edit_End(0, false);
        return false;
    }
    return true;
}

//---------------------------------------------------------------------------
bool filemap::Edit_IsDone(uint64_t Run)
{
    if (!Links_Node || !Run)
        return false;
    lock_guard<mutex> Lock(Links().Mutex);
    return ((links_node*)Links_Node)->second.Run == Run;
}

//---------------------------------------------------------------------------
void filemap::Edit_End(uint64_t Run, bool IsChanged)
{
    if (!Links_Node)
        return;
    auto& L = Links();
    auto& File = ((links_node*)Links_Node)->second;
    lock_guard<mutex> Lock(L.Mutex);
    if (IsChanged)
        File.Run = Run;
    File.IsEditing = false;
    L.Changed.notify_all();
}

//---------------------------------------------------------------------------
file_state filemap::State()
{
#if defined(_WIN32) || defined(_WINDOWS)
    // Read when asked for, it would be a request more for each opened file
    file_state State;
    if (Private != (decltype(Private))-1 && (Method == method::mmap || Method == method::header))
        File_State(Private, State);
    return State;
#else
    return State_; // Known from the opening
#endif
}

//---------------------------------------------------------------------------
int filemap::Write(size_t Begin, size_t End)
{
    // Memory map, data is already in the file
    if (Method != method::header)
    {
        if (!AlsoWrite || Method != method::mmap)
            return 1;
        IsWritten = true;
        return 0;
    }

    if (!AlsoWrite || Begin > End || End > Header_Size)
        return 1;
    auto Size = End - Begin;
#if defined(_WIN32) || defined(_WINDOWS)
    // Memory map of the beginning of the file, quicker than WriteFile() when the file is closed just after (antivirus software
    // e.g. Windows Defender scans the file when it is closed after a WriteFile(), not after a write in a memory map)
    auto Mapping = CreateFileMapping(Private, 0, PAGE_READWRITE, 0, 0, 0);
    if (!Mapping)
        return 1;
    auto View = (uint8_t*)MapViewOfFile(Mapping, FILE_MAP_WRITE, 0, 0, End);
    if (!View)
    {
        CloseHandle(Mapping);
        return 1;
    }
    memcpy(View + Begin, Data() + Begin, Size);
    UnmapViewOfFile(View);
    CloseHandle(Mapping);
#else
    if (pwrite(Private, Data() + Begin, Size, Begin) != (ssize_t)Size)
        return 1;
#endif
    IsWritten = true;
    return 0;
}

//---------------------------------------------------------------------------
// Writes which are not cut by the termination of the program, see File_Critical_Stop()
static bool Critical_Enter(const string& Name, const void* Owner = nullptr);
static void Critical_Leave();
static void Critical_Leave(const void* Owner);

//---------------------------------------------------------------------------
bool filemap::Write_Begin(const string& FileName)
{
    if (IsWriting)
        return true;
    if (!Critical_Enter(FileName, this))
    {
        Critical_Leave();
        return false;
    }
    IsWriting = true;
    return true;
}

//---------------------------------------------------------------------------
void filemap::Write_End()
{
    if (!IsWriting)
        return;

    // The modification time as Close() sets it, here: before the end of the write
    if (IsWritten && Private != (decltype(Private))-1)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        FILETIME Now;
        GetSystemTimeAsFileTime(&Now);
        SetFileTime(Private, nullptr, nullptr, &Now);
#else
        if (Method == method::mmap) // Not after pwrite()
            futimes(Private, nullptr);
#endif
    }
    IsWritten = false;
    IsWriting = false;
    Critical_Leave(this);
}

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
#else
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
inline int munmap_const(const void* addr, size_t length)
{
    return munmap((void*)addr, length);
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif
#endif

//---------------------------------------------------------------------------
// Memory map, unmapped when the file map and the users who held it released it
struct filemap_map
{
    const uint8_t*              Data;
    size_t                      Size;
    std::atomic<size_t>         Count; // File map and holders
    string                      FileName;
    const void*                 Owner; // Owner of the errors
    std::atomic<int>            Error{ 0 }; // System error of a read of the map, 0 if none
    std::atomic<bool>           Reported{ false }; // Error reported by the user of the file map
    std::atomic<bool>           Replaced{ false }; // Content replaced by zeros after a read error
    std::atomic<int>            Replacement{ 0 }; // Replacement done (1) or not possible (-1)
    filemap_map(const uint8_t* Data_, size_t Size_, const string& FileName_, const void* Owner_) : Data(Data_), Size(Size_), Count(1), FileName(FileName_), Owner(Owner_) {}
};

//---------------------------------------------------------------------------
// Memory maps found from an address by the handler of the read errors (signal or exception handler: no lock, no allocation)
static const size_t MapSlots_Size = 4096;
static std::atomic<filemap_map*> MapSlots[MapSlots_Size];
static void MapSlots_Add(filemap_map* Map)
{
    for (auto& Slot : MapSlots)
    {
        filemap_map* Expected = nullptr;
        if (Slot.compare_exchange_strong(Expected, Map))
            return;
    }
    // All the slots are used: a read error of this map is not handled
}
static void MapSlots_Remove(filemap_map* Map)
{
    for (auto& Slot : MapSlots)
    {
        auto Expected = Map;
        if (Slot.compare_exchange_strong(Expected, nullptr))
            return;
    }
}
static filemap_map* MapSlots_Find(uintptr_t Address)
{
    for (auto& Slot : MapSlots)
    {
        auto Map = Slot.load();
        if (Map && Address >= (uintptr_t)Map->Data && Address - (uintptr_t)Map->Data < Map->Size)
            return Map;
    }
    return nullptr;
}

//---------------------------------------------------------------------------
// Read errors of the memory maps, kept when the maps are released
static mutex ReadErrors_Mutex;
struct read_error_owned
{
    filemap::read_error         Error;
    const void*                 Owner;
};
static vector<read_error_owned> ReadErrors;

//---------------------------------------------------------------------------
// Handler of the read errors of memory maps (e.g. network storage unavailable): the content of the map becomes zeros instead of a crash, the error is kept
// Other faults are handled as before (default: crash)
#if defined(_WIN32) || defined(_WINDOWS)
typedef ULONG (NTAPI* RtlNtStatusToDosError_Type)(NTSTATUS);
static RtlNtStatusToDosError_Type RtlNtStatusToDosError_Ptr = nullptr;
static LONG CALLBACK ReadError_Handler(EXCEPTION_POINTERS* Info)
{
    auto Record = Info->ExceptionRecord;
    auto IsInPageError = Record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR;
    if ((!IsInPageError && Record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) || Record->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    auto Address = (uintptr_t)Record->ExceptionInformation[1];
    auto Map = MapSlots_Find(Address);
    if (!Map)
        return EXCEPTION_CONTINUE_SEARCH;
    if (IsInPageError)
    {
        // System error from the NT status of the read
        int Code = ERROR_READ_FAULT;
        if (Record->NumberParameters >= 3 && RtlNtStatusToDosError_Ptr)
        {
            auto Code_FromStatus = RtlNtStatusToDosError_Ptr((NTSTATUS)Record->ExceptionInformation[2]);
            if (Code_FromStatus && Code_FromStatus != ERROR_MR_MID_NOT_FOUND)
                Code = (int)Code_FromStatus;
        }
        int Expected = 0;
        Map->Error.compare_exchange_strong(Expected, Code);

        // The view is replaced by memory reserved at the same address, committed (zeros) when accessed
        if (!Map->Replaced.exchange(true))
            Map->Replacement = UnmapViewOfFile(Map->Data) && VirtualAlloc((void*)Map->Data, Map->Size, MEM_RESERVE, PAGE_READWRITE) == Map->Data ? 1 : -1;
    }
    else if (!Map->Replaced)
        return EXCEPTION_CONTINUE_SEARCH; // Not after a read error
    while (!Map->Replacement)
        SwitchToThread(); // Replacement by another thread
    if (Map->Replacement < 0)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t Chunk = 64 * 1024; // The view starts at a multiple of the allocation granularity
    auto Begin = Address & ~(Chunk - 1);
    auto End = (uintptr_t)Map->Data + Map->Size;
    if (End - Begin > Chunk)
        End = Begin + Chunk;
    if (VirtualAlloc((void*)Begin, End - Begin, MEM_COMMIT, PAGE_READWRITE) != (void*)Begin)
        return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#else
static struct sigaction ReadError_Previous;
static void ReadError_Handler(int, siginfo_t* Info, void*)
{
    if (auto Map = MapSlots_Find((uintptr_t)Info->si_addr))
    {
        int Expected = 0;
        Map->Error.compare_exchange_strong(Expected, EIO); // The system error of the read is not provided
        if (!Map->Replaced.exchange(true))
        {
            int Flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED;
            #if defined(MAP_NORESERVE)
                Flags |= MAP_NORESERVE;
            #endif
            Map->Replacement = mmap(const_cast<uint8_t*>(Map->Data), Map->Size, PROT_READ | PROT_WRITE, Flags, -1, 0) == MAP_FAILED ? -1 : 1;
        }
        while (!Map->Replacement)
            ; // Replacement by another thread
        if (Map->Replacement > 0)
            return; // The read is done again, from the zeros
    }
    sigaction(SIGBUS, &ReadError_Previous, nullptr); // Not a read error of a memory map: previous handler when the instruction is run again
}
#endif
static void ReadError_Install()
{
    static once_flag Once;
    call_once(Once, []() {
        #if defined(_WIN32) || defined(_WINDOWS)
            RtlNtStatusToDosError_Ptr = (RtlNtStatusToDosError_Type)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlNtStatusToDosError");
            AddVectoredExceptionHandler(1, ReadError_Handler);
        #else
            struct sigaction Action = {};
            Action.sa_sigaction = ReadError_Handler;
            Action.sa_flags = SA_SIGINFO;
            sigemptyset(&Action.sa_mask);
            sigaction(SIGBUS, &Action, &ReadError_Previous);
        #endif
    });
}

//---------------------------------------------------------------------------
filemap::read_error filemap::ReadError_Take()
{
    auto M = (filemap_map*)Map;
    if (!M)
        return {};
    auto Code = M->Error.load();
    if (!Code)
        return {};
    M->Reported = true;
    return { M->FileName, Code };
}

//---------------------------------------------------------------------------
vector<filemap::read_error> filemap::ReadErrors_Take(const void* Owner)
{
    lock_guard<mutex> Lock(ReadErrors_Mutex);
    vector<read_error> ToReturn;
    vector<read_error_owned> Others;
    for (auto& Item : ReadErrors)
    {
        if (Item.Owner == Owner)
            ToReturn.push_back(std::move(Item.Error));
        else
            Others.push_back(std::move(Item));
    }
    ReadErrors.swap(Others);
    return ToReturn;
}

//---------------------------------------------------------------------------
void* filemap::Hold()
{
    if (!Map)
        return nullptr;
    ((filemap_map*)Map)->Count++;
    return Map;
}

//---------------------------------------------------------------------------
void filemap::Release(void* Map_)
{
    auto Map = (filemap_map*)Map_;
    if (--Map->Count)
        return;
    MapSlots_Remove(Map);
    if (auto Code = Map->Error.load())
        if (!Map->Reported)
        {
            lock_guard<mutex> Lock(ReadErrors_Mutex);
            ReadErrors.push_back({ { Map->FileName, Code }, Map->Owner });
        }
#if defined(_WIN32) || defined(_WINDOWS)
    if (!Map->Replaced)
        UnmapViewOfFile(Map->Data);
    else if (Map->Replacement > 0)
        VirtualFree((void*)Map->Data, 0, MEM_RELEASE);
#else
    munmap_const(Map->Data, Map->Size); // Also the zeros of a replacement
#endif
    delete Map;
}

//---------------------------------------------------------------------------
size_t filemap::Readable_End()
{
    if (Method == method::header)
        return Header_Size;
    if (Method != method::mmap)
    {
        auto P = (private_buffered*)Private2;
        return P->Data_Shift + P->MaxSize;
    }
    return Size();
}

//---------------------------------------------------------------------------
size_t filemap::Readable_Begin()
{
    if (Method == method::header || Method == method::mmap)
        return 0;
    auto P = (private_buffered*)Private2;
    return P->Data_Shift;
}

//---------------------------------------------------------------------------
bool filemap::Read(size_t Offset, uint8_t* Buffer, size_t Read_Size)
{
    if (Method != method::mmap || Private == (decltype(Private))-1 || Offset > Size() || Read_Size > Size() - Offset)
        return true;
    while (Read_Size)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Offset;
        Overlapped.OffsetHigh = (DWORD)((uint64_t)Offset >> 32);
        DWORD BytesRead = 0;
        if (!ReadFile(Private, Buffer, Read_Size < 0x40000000 ? (DWORD)Read_Size : 0x40000000, &BytesRead, &Overlapped) || !BytesRead)
            return true;
#else
        auto BytesRead = pread(Private, Buffer, Read_Size, (off_t)Offset);
        if (BytesRead <= 0)
        {
            if (BytesRead && errno == EINTR)
                continue;
            return true;
        }
#endif
        Offset += (size_t)BytesRead;
        Buffer += (size_t)BytesRead;
        Read_Size -= (size_t)BytesRead;
    }
    return false;
}

//---------------------------------------------------------------------------
int filemap::Remap(size_t Begin, size_t End)
{
    // Special case for 0-byte files
    if (Empty())
        return 0;

    if (Method == method::header)
        return 1; // Not supported

    if (Method != method::mmap)
    {
        auto P = (private_buffered*)Private2;
        auto Buffer = Data() + P->Data_Shift;
        auto Buffer_MaxSize = P->MaxSize;
        Begin -= P->Data_Shift;
        if (!End)
            End = Size();
        End -= P->Data_Shift;
        auto Buffer_Middle = Buffer + Begin;
        auto Buffer_Middle_Size = Buffer_MaxSize - Begin;
        if (Buffer_Middle_Size < Buffer_MaxSize)
        {
            memmove(const_cast<uint8_t*>(Buffer), const_cast<uint8_t*>(Buffer_Middle), Buffer_Middle_Size);
        }
        P->Data_Shift += Begin;
        AssignKeepSizeBase(Buffer - P->Data_Shift);
        Buffer += Buffer_Middle_Size;
        Buffer_MaxSize -= Buffer_Middle_Size;

        switch (Method)
        {
        default: // case style::fstream:
        {
            auto F = P->F.Ifstream;
            F->read((char*)const_cast<uint8_t*>(Buffer), Buffer_MaxSize);
            break;
        }
        case method::fopen:
        {
            auto F = P->F.File;
            if (fread((char*)const_cast<uint8_t*>(Buffer), 1, Buffer_MaxSize, F) != Buffer_MaxSize)
                return 1;
            break;
        }
        case method::open:
        {
            auto F = P->F.Int;
            if (Buffer_MaxSize >= (unsigned int)-1)
                return 1;
            if (_read(F, const_cast<uint8_t*>(Buffer), (unsigned int)Buffer_MaxSize) == -1)
                return 1;
            break;
        }
        #if defined(_WIN32) || defined(_WINDOWS)
        case method::createfile:
        {
            auto F = P->F.Handle;
            DWORD BytesRead = 0;
            if (!ReadFile(F, (LPVOID)Buffer, (DWORD)Buffer_MaxSize, &BytesRead, nullptr) || BytesRead == 0)
                return 1;
            break;
        }
        #endif //defined(_WIN32) || defined(_WINDOWS)
        }

        return 0;
    }

    // Close previous map, kept by its users if any
    if (Data())
    {
        Release(Map);
        Map = nullptr;
        ClearKeepSizeBase(); // Intermediate, size is needed later
    }

    // New map
#if defined(_WIN32) || defined(_WINDOWS)
    static const DWORD DesiredAccess[2] = { FILE_MAP_READ, FILE_MAP_READ | FILE_MAP_WRITE };
    auto NewData = MapViewOfFile(Private2, DesiredAccess[AlsoWrite], 0, 0, 0);
    const decltype(NewData) NewData_Fail = NULL;
#else
    static const int prot[2] = { PROT_READ, PROT_READ | PROT_WRITE };
    static const int flags[2] = { MAP_PRIVATE, MAP_SHARED };
    auto NewData = mmap(nullptr, Size(), prot[AlsoWrite], flags[AlsoWrite], Private, 0);
    const decltype(NewData) NewData_Fail = MAP_FAILED;
#endif

    // Assign
    if (NewData == NewData_Fail)
    {
        Close();
        return 1;
    }
    AssignKeepSizeBase((const uint8_t*)NewData);
    ReadError_Install();
    auto NewMap = new filemap_map((const uint8_t*)NewData, Size(), FileName, ReadErrors_Owner);
    MapSlots_Add(NewMap);
    Map = NewMap;
    return 0;
}

//---------------------------------------------------------------------------
void filemap::Header_Buffer_Free()
{
    #if defined(_WIN32) || defined(_WINDOWS)
        _aligned_free(Header_Buffer);
    #else //defined(_WIN32) || defined(_WINDOWS)
        free(Header_Buffer);
    #endif //defined(_WIN32) || defined(_WINDOWS)
    Header_Buffer = nullptr;
    Header_Buffer_Size = 0;
}

//---------------------------------------------------------------------------
int filemap::Close()
{
    Write_End(); // If the caller did not end it

    // Written through a memory map: the system may leave the modification time of the file as it is, it is the time of the edit
    #if defined(_WIN32) || defined(_WINDOWS)
    const auto SetTime = IsWritten;
    #else
    const auto SetTime = IsWritten && Method == method::mmap; // Not after pwrite()
    #endif
    IsWritten = false;

    // Close header copy, buffer kept for the next file
    if (Method == method::header)
    {
        ClearBase();
        Header_Size = 0;
        Method = {};
    }

    // Close buffered read: buffer, file, and their info (not a memory map, nor a mapping handle)
    else if (Method != method::mmap)
    {
        if (Private2 != (decltype(Private2))-1)
        {
            auto P = (private_buffered*)Private2;
            if (Data())
                delete[] (Data() + P->Data_Shift); // Start of the buffer, see Remap()
            switch (Method)
            {
            default: // case style::fstream:
                delete P->F.Ifstream;
                break;
            case method::fopen:
                fclose(P->F.File);
                break;
            case method::open:
                #if defined(_WIN32) || defined(_WINDOWS)
                _close(P->F.Int);
                #else //defined(_WIN32) || defined(_WINDOWS)
                close(P->F.Int);
                #endif //defined(_WIN32) || defined(_WINDOWS)
                break;
            #if defined(_WIN32) || defined(_WINDOWS)
            case method::createfile:
                CloseHandle(P->F.Handle);
                break;
            #endif //defined(_WIN32) || defined(_WINDOWS)
            }
            delete P;
            Private2 = (decltype(Private2))-1;
        }
        ClearBase();
        Method = {};
    }

    // Close map, kept by its users if any
    else if (Map)
    {
        Release(Map);
        Map = nullptr;
        ClearBase();
    }
    else if (Data())
    {
#if defined(_WIN32) || defined(_WINDOWS)
            UnmapViewOfFile(Data());
#else
            munmap_const(Data(), Size());
#endif
        ClearBase();
    }

    // Close intermediate
#if defined(_WIN32) || defined(_WINDOWS)
    if (Private2 != (decltype(Private2))-1)
    {
        CloseHandle(Private2);
        Private2 = (decltype(Private))-1;
    }
#endif

    // No more a user of a file having several names, once the file is closed
    struct links_remove
    {
        void*& Node;
        uint64_t& Rewrites;
        ~links_remove()
        {
            if (Node)
                Links_Remove(Node);
            Node = nullptr;
            Rewrites = 0;
        }
    } Links_Remove_AtEnd{ Links_Node, Links_Rewrites };

    // Close file
    if (Private != (decltype(Private))-1)
    {
#if defined(_WIN32) || defined(_WINDOWS)
            if (SetTime)
            {
                FILETIME Now;
                GetSystemTimeAsFileTime(&Now);
                SetFileTime(Private, nullptr, nullptr, &Now);
            }
            if (CloseHandle(Private) == NULL)
            {
                Private = (decltype(Private))-1;
                return 1;
            }
#else
            if (SetTime)
                futimes(Private, nullptr);
            if (close(Private))
            {
                Private = (decltype(Private))-1;
                return 1;
            }
#endif
        Private = (decltype(Private))-1;;
    }

    return 0;
}

//---------------------------------------------------------------------------
// created_directories

static string CreatedDirectory_Key(string Name)
{
    #if defined(_WIN32) || defined(_WINDOWS)
    replace(Name.begin(), Name.end(), '\\', '/');
    #endif
    return Name;
}
void created_directories::Add(const string& Name)
{
    lock_guard<mutex> Lock(Mutex);
    Names.insert(CreatedDirectory_Key(Name));
}
bool created_directories::Contains(const string& Name) const
{
    lock_guard<mutex> Lock(Mutex);
    return Names.find(CreatedDirectory_Key(Name)) != Names.end();
}

//---------------------------------------------------------------------------
// Parent directories of Name (the parts before each path separator), true if they exist
static bool CreateParentDirectories(const string& Name, created_directories* CreatedDirectories)
{
    size_t i = 0;
    #if defined(_WIN32) || defined(_WINDOWS)
    // Root of UNC and Win32 namespace paths (\\server\share, \\?\C:, \\?\UNC\server\share) is not a directory to create, the creation starts after it
    auto IsSeparator = [&](size_t Pos) { return Name[Pos] == '\\' || Name[Pos] == '/'; };
    if (Name.size() > 4 && IsSeparator(0) && IsSeparator(1))
    {
        size_t Root_Count;
        if ((Name[2] == '?' || Name[2] == '.') && IsSeparator(3))
        {
            i = 3;
            Root_Count = (Name.size() > 7 && !_strnicmp(Name.c_str() + 4, "UNC", 3) && IsSeparator(7)) ? 3 : 1; // \\?\UNC\server\share or \\?\C:
        }
        else
        {
            i = 1;
            Root_Count = 2; // \\server\share
        }
        while (Root_Count-- && i != (size_t)-1)
            i = Name.find_first_of("/\\", i + 1);
        if (i == (size_t)-1)
            i = Name.size(); // Only the root, nothing to create
    }
    #endif
    for (;;)
    {
        i = Name.find_first_of("/\\", i + 1);
        if (i == (size_t)-1)
            break;
        string t = Name.substr(0, i);
        if (access(t.c_str(), 0))
        {
            #if defined(_WIN32) || defined(_WINDOWS)
            bool IsCreated = !mkdir(t.c_str());
            #else
            bool IsCreated = !mkdir(t.c_str(), S_IRUSR | S_IWUSR | S_IXUSR | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH);
            #endif
            if (!IsCreated && access(t.c_str(), 0)) // Directory may be created by another thread in the meantime
                return false;
            if (IsCreated && CreatedDirectories)
                CreatedDirectories->Add(t);
        }
    }
    return true;
}

//---------------------------------------------------------------------------
bool file::CreateDirectories(const string& Name, created_directories* CreatedDirectories)
{
    return CreateParentDirectories(Name + '/', CreatedDirectories);
}

//---------------------------------------------------------------------------
// file

file::return_value file::Open_WriteMode(const string& BaseDirectory, const string& OutputFileName_Source, bool RejectIfExists, bool Truncate, created_directories* CreatedDirectories, bool CreateMissingDirectories, bool IsPrivate)
{
    Close();

    string FullName = BaseDirectory + OutputFileName_Source;

#if defined(_WIN32) || defined(_WINDOWS)
    (void)IsPrivate; // The file has the permissions of its directory
    HANDLE& P = (HANDLE&)Private;
    DWORD CreationDisposition = Truncate ? (RejectIfExists ? TRUNCATE_EXISTING : CREATE_ALWAYS) : (RejectIfExists ? CREATE_NEW : OPEN_ALWAYS);
    P = CreateFileW(WideFileName(FullName).c_str(), GENERIC_WRITE, 0, 0, CreationDisposition, FILE_ATTRIBUTE_NORMAL, 0);
    if (P == INVALID_HANDLE_VALUE)
#else
    int& P = (int&)Private;
    const int flags = O_WRONLY | O_CREAT | (RejectIfExists ? O_EXCL : 0) | (Truncate ? O_TRUNC : 0);
    const mode_t Mode = IsPrivate ? (S_IRUSR | S_IWUSR) : (S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    P = open(FullName.c_str(), flags, Mode);
    if (P == -1)
#endif
    {
        if (!CreateMissingDirectories)
        {
            Private = (void*)-1;
            return Error_FileCreate;
        }
        if (!CreateParentDirectories(FullName, CreatedDirectories))
        {
            Private = (void*)-1;
            return Error_CreateDirectory;
        }
#if defined(_WIN32) || defined(_WINDOWS)
        P = CreateFileW(WideFileName(FullName).c_str(), GENERIC_WRITE, 0, 0, CreationDisposition, FILE_ATTRIBUTE_NORMAL, 0);
        if (P == INVALID_HANDLE_VALUE)
#else
        P = open(FullName.c_str(), flags, Mode);
        if (P == -1)
#endif
        {
            Private = (void*)-1;
            return (access(FullName.c_str(), 0)) ? (RejectIfExists ? Error_FileCreate : Error_FileWrite) : Error_FileAlreadyExists;
        }
    }

    OutputFileName = OutputFileName_Source;
    return OK;
}

//---------------------------------------------------------------------------
// file

file::return_value file::Write(const uint8_t* Data, size_t Size)
{
    // Handle size of 0
    if (!Size)
        return OK;

    // Check that a file is open
    size_t Offset = 0;
#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    BOOL Result;
    while (Offset < Size)
    {
        DWORD BytesWritten;
        DWORD Size_Temp;
        if (Size - Offset >= (DWORD)-1) // WriteFile() accepts only DWORDs
            Size_Temp = (DWORD)-1;
        else
            Size_Temp = (DWORD)(Size - Offset);
        Result = WriteFile(P, Data + Offset, Size_Temp, &BytesWritten, nullptr);
        if (BytesWritten == 0 || Result == FALSE)
            break;
        Offset += BytesWritten;
    }
    if (Result == FALSE || Offset < Size)
#else
    int& P = (int&)Private;
    ssize_t BytesWritten;
    while (Offset < Size)
    {
        size_t Size_Temp = Size - Offset;
        BytesWritten = write(P, Data + Offset, Size_Temp);
        if (BytesWritten == 0 || BytesWritten == -1)
            break;
        Offset += (size_t)BytesWritten;
    }
    if (BytesWritten == -1 || Offset < Size)
#endif
    {
        return Error_FileWrite;
    }

    return OK;
}

//---------------------------------------------------------------------------
// file

file::return_value file::Seek(int64_t Offset, seek_value Method)
{
    if (Private == (void*)-1)
        return Error_FileCreate;
        
#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    LARGE_INTEGER Offset2;
    Offset2.QuadPart = Offset;
    if (SetFilePointerEx(P, Offset2, nullptr, Method) == 0)
#else
    int& P = (int&)Private;
    int whence;
    switch (Method)
    {
        case Begin   : whence =SEEK_SET; break;
        case Current : whence =SEEK_CUR; break;
        case End     : whence =SEEK_END; break;
        default      : whence =ios_base::beg;
    }
    if (lseek(P, Offset, whence) == (off_t)-1)
#endif
    {
        return Error_Seek;
    }

    return OK;
}

//---------------------------------------------------------------------------
// file

file::return_value file::SetEndOfFile()
{
    if (Private == (void*)-1)
        return Error_FileCreate;

#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    if (!::SetEndOfFile(P))
#else
    int& P = (int&)Private;
    off_t length = lseek(P, 0, SEEK_CUR);
    if (length == (off_t)-1)
    {
        return Error_FileWrite;
    }
    if (ftruncate(P, length))
#endif
    {
        return Error_FileWrite;
    }

    return OK;
}

//---------------------------------------------------------------------------
// file

file::return_value file::Flush()
{
    if (Private == (void*)-1)
        return Error_FileWrite;

#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    if (!FlushFileBuffers(P))
#else
    int& P = (int&)Private;
    if (fsync(P))
#endif
    {
        return Error_FileWrite;
    }

    return OK;
}

//---------------------------------------------------------------------------
// file

file::return_value file::Close()
{
    if (Private == (void*)-1)
        return OK;
        
#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    if (CloseHandle(P) == 0)
#else
    int& P = (int&)Private;
    if (close(P))
#endif
    {
        Private = (void*)-1;
        OutputFileName.clear();
        return Error_FileWrite;
    }

    Private = (void*)-1;
    OutputFileName.clear();
    return OK;
}

//---------------------------------------------------------------------------
int File_Replace_Check(const string& To, string* Target)
{
#if defined(_WIN32) || defined(_WINDOWS)
    const auto To_W = WideFileName(To);
    const auto Attributes = GetFileAttributesW(To_W.c_str());
    if (Attributes == INVALID_FILE_ATTRIBUTES)
        return 3;
    auto IsLink = false;
    if (Attributes & FILE_ATTRIBUTE_REPARSE_POINT)
    {
        // Only a symbolic link is resolved, other reparse points are refused
        WIN32_FIND_DATAW Find;
        const auto Find_Handle = FindFirstFileW(To_W.c_str(), &Find);
        if (Find_Handle == INVALID_HANDLE_VALUE)
            return 3;
        FindClose(Find_Handle);
        if (!Target || Find.dwReserved0 != IO_REPARSE_TAG_SYMLINK)
            return 1;
        IsLink = true;
    }
    const DWORD Share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto Handle = CreateFileW(To_W.c_str(), FILE_READ_ATTRIBUTES, Share, nullptr, OPEN_EXISTING, IsLink ? 0 : FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return IsLink ? 4 : 3;
    BY_HANDLE_FILE_INFORMATION Info;
    auto IsOk = GetFileInformationByHandle(Handle, &Info) != 0;
    wstring Final;
    if (IsOk && IsLink)
    {
        // Path of the file the link points to
        auto Size = GetFinalPathNameByHandleW(Handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (Size)
        {
            Final.resize(Size);
            Size = GetFinalPathNameByHandleW(Handle, &Final[0], Size, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        }
        if (!Size || Size >= Final.size())
            IsOk = false;
        else
            Final.resize(Size);
    }
    CloseHandle(Handle);
    if (!IsOk)
        return IsLink ? 4 : 3;
    if (Info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        return 1;
    if (Target)
    {
        if (IsLink)
        {
            // The name in the code page of the ANSI API must open the same file
            *Target = NarrowFileName(Final.c_str());
            const auto Handle2 = CreateFileW(WideFileName(*Target).c_str(), FILE_READ_ATTRIBUTES, Share, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (Handle2 == INVALID_HANDLE_VALUE)
                return 4;
            BY_HANDLE_FILE_INFORMATION Info2;
            const auto IsOk2 = GetFileInformationByHandle(Handle2, &Info2);
            CloseHandle(Handle2);
            if (!IsOk2 || Info2.dwVolumeSerialNumber != Info.dwVolumeSerialNumber || Info2.nFileIndexHigh != Info.nFileIndexHigh || Info2.nFileIndexLow != Info.nFileIndexLow)
                return 4;
        }
        else
            *Target = To;
    }
    return Info.nNumberOfLinks > 1 ? 2 : 0;
#else
    struct stat Info;
    if (lstat(To.c_str(), &Info))
        return 3;
    if (S_ISLNK(Info.st_mode))
    {
        if (!Target)
            return 1;
        auto Resolved = realpath(To.c_str(), nullptr);
        if (!Resolved)
            return 4;
        *Target = Resolved;
        free(Resolved);
        if (lstat(Target->c_str(), &Info))
            return 4;
    }
    else if (Target)
        *Target = To;
    if (!S_ISREG(Info.st_mode))
        return 1;
    return Info.st_nlink > 1 ? 2 : 0;
#endif
}

//---------------------------------------------------------------------------
#if defined(__linux__) || defined(__APPLE__)
// Extended attributes and ACLs of From copied to To, best effort (an attribute refused by the file system or not allowed is not an error)
static void File_CopyMetadata(const string& From, const string& To)
{
    const auto From_Handle = open(From.c_str(), O_RDONLY);
    if (From_Handle == -1)
        return;
    const auto To_Handle = open(To.c_str(), O_RDONLY);
    if (To_Handle != -1)
    {
        #if defined(__APPLE__)
            // Also the flags, but the modification time is the one of the new content
            fcopyfile(From_Handle, To_Handle, nullptr, COPYFILE_METADATA | COPYFILE_STAT);
            futimes(To_Handle, nullptr);

            // Creation date, not copied by fcopyfile(); after the other times (a modification time before the creation date changes it)
            struct attrlist Attributes;
            memset(&Attributes, 0, sizeof(Attributes));
            Attributes.bitmapcount = ATTR_BIT_MAP_COUNT;
            Attributes.commonattr = ATTR_CMN_CRTIME;
            struct
            {
                u_int32_t       Size;
                struct timespec Time;
            } __attribute__((aligned(4), packed)) Created;
            if (!fgetattrlist(From_Handle, &Attributes, &Created, sizeof(Created), 0) && Created.Size == sizeof(Created))
            {
                struct timespec Time = Created.Time;
                fsetattrlist(To_Handle, &Attributes, &Time, sizeof(Time), 0);
            }
        #else
            // POSIX ACLs are the system.posix_acl_* attributes
            auto Size = flistxattr(From_Handle, nullptr, 0);
            if (Size > 0)
            {
                string Names((size_t)Size, '\0');
                Size = flistxattr(From_Handle, &Names[0], Names.size());
                string Value;
                for (ssize_t Pos = 0; Size > 0 && Pos < Size; Pos += strlen(&Names[Pos]) + 1)
                {
                    const auto Name = &Names[Pos];
                    auto Value_Size = fgetxattr(From_Handle, Name, nullptr, 0);
                    if (Value_Size < 0)
                        continue;
                    Value.resize((size_t)Value_Size + 1);
                    Value_Size = fgetxattr(From_Handle, Name, &Value[0], Value.size());
                    if (Value_Size >= 0)
                        fsetxattr(To_Handle, Name, Value.data(), (size_t)Value_Size, 0);
                }
            }
        #endif
        close(To_Handle);
    }
    close(From_Handle);
}
#endif

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
// File deleted, it may be briefly open by another program (e.g. an antivirus); false if it is still there
static bool File_Delete_Retry(const wstring& Name)
{
    for (int i = 0;; i++)
    {
        if (DeleteFileW(Name.c_str()))
            return true;
        const auto Error = GetLastError();
        if (Error == ERROR_FILE_NOT_FOUND)
            return true;
        if (i >= 40 || (Error != ERROR_SHARING_VIOLATION && Error != ERROR_ACCESS_DENIED && Error != ERROR_LOCK_VIOLATION))
            return false;
        Sleep(25);
    }
}
#endif

//---------------------------------------------------------------------------
bool File_IsLeftover(const string& FileName)
{
    for (const auto Suffix : { File_Suffix_Temp, File_Suffix_Original, File_Suffix_Backup })
    {
        const auto Size = strlen(Suffix);
        if (FileName.size() > Size && !FileName.compare(FileName.size() - Size, Size, Suffix))
            return true;
    }
    return false;
}

//---------------------------------------------------------------------------
bool File_Exists(const string& FileName)
{
#if defined(_WIN32) || defined(_WINDOWS)
    if (GetFileAttributesW(WideFileName(FileName).c_str()) != INVALID_FILE_ATTRIBUTES)
        return true;
    const auto Error = GetLastError();
    return Error == ERROR_ACCESS_DENIED || Error == ERROR_SHARING_VIOLATION; // E.g. being deleted; another error: it is not there or nothing can have this name (e.g. name too long)
#else
    struct stat Info;
    return !lstat(FileName.c_str(), &Info);
#endif
}

//---------------------------------------------------------------------------
bool File_IsRewriteMark(const uint8_t* Data, size_t Size)
{
    return Size >= File_Rewrite_Mark_Size && !memcmp(Data, File_Rewrite_Mark, File_Rewrite_Mark_Size);
}

//---------------------------------------------------------------------------
bool File_IsRewriteName(const string& FileName, const char* Extension)
{
    const auto Size = strlen(Extension);
    const auto HasExtension = [&](const string& Name)
    {
        if (Name.size() < Size)
            return false;
        for (size_t i = 0; i < Size; i++)
            if (tolower((unsigned char)Name[Name.size() - Size + i]) != tolower((unsigned char)Extension[i]))
                return false;
        return true;
    };
    string Target;
    File_Replace_Check(FileName, &Target);
    if (Target.empty())
        Target = FileName;
    return HasExtension(FileName) || HasExtension(Target) || File_Exists(Target + File_Suffix_Original);
}

//---------------------------------------------------------------------------
// The first Size bytes of an open file are Data, false also if they can not be read
#if defined(_WIN32) || defined(_WINDOWS)
static bool File_HasBytes(HANDLE File, const uint8_t* Data, size_t Size)
#else
static bool File_HasBytes(int File, const uint8_t* Data, size_t Size)
#endif
{
    static const size_t Buffer_Size = 65536;
    uint8_t Buffer[Buffer_Size];
    for (size_t Pos = 0; Pos < Size;)
    {
        const auto Count = min(Buffer_Size, Size - Pos);
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Pos;
        Overlapped.OffsetHigh = (DWORD)((uint64_t)Pos >> 32);
        DWORD Done = 0;
        if (!ReadFile(File, Buffer, (DWORD)Count, &Done, &Overlapped) || !Done)
            return false;
#else
        const auto Done = pread(File, Buffer, Count, (off_t)Pos);
        if (Done <= 0)
        {
            if (Done && errno == EINTR)
                continue;
            return false;
        }
#endif
        if (memcmp(Buffer, Data + Pos, (size_t)Done))
            return false;
        Pos += (size_t)Done;
    }
    return true;
}

//---------------------------------------------------------------------------
uint64_t File_Run_New()
{
    static atomic<uint64_t> Last{ 0 };
    return ++Last;
}

//---------------------------------------------------------------------------
// Writes which are not left half done by the termination of the program asked by the user, see File_Critical_Stop()
static atomic<size_t> Critical_Count{ 0 };
static atomic<bool> Critical_IsStopped{ false };
void (*File_Critical_AtEnd)() = nullptr;
struct critical_file
{
    const void*                 Owner; // Of the write, if it is how the write is found at its end (else its name is)
    string                      Name;
};
struct critical_messages
{
    mutex                       Mutex;
    string                      Text;
    vector<critical_file>       Files; // Of the writes in progress
};
static critical_messages& Critical_Messages()
{
    static critical_messages* const Value = new critical_messages; // Never deleted, as Links()
    return *Value;
}

bool File_Critical_Stop()
{
    Critical_IsStopped = true;
    return Critical_Count != 0;
}

string File_Critical_Messages()
{
    auto& Messages = Critical_Messages();
    lock_guard<mutex> Lock(Messages.Mutex);
    return Messages.Text;
}

size_t File_Critical_Files(string* Name)
{
    auto& Messages = Critical_Messages();
    lock_guard<mutex> Lock(Messages.Mutex);
    if (Name)
        *Name = Messages.Files.empty() ? string() : Messages.Files.front().Name;
    return Messages.Files.size();
}

// Beginning of a write: counted and listed with its file in one step, File_Critical_Files() never says that there is none while one begins
// False if the program is being terminated: the write must not begin, it is not listed; it is still counted, up to Critical_Leave() without name
// The lock is taken for each file edited in place, by all threads: nothing is allocated or freed with it, the write of such a file is found by its owner
static bool Critical_Enter(const string& Name, const void* Owner)
{
    critical_file File{ Owner, Name };
    auto& Messages = Critical_Messages();
    lock_guard<mutex> Lock(Messages.Mutex);
    Critical_Count++; // Before the test, see File_Critical_Stop()
    if (Critical_IsStopped)
        return false;
    Messages.Files.push_back(std::move(File));
    return true;
}

// End of a write, or of what its caller says about it
static void Critical_Leave()
{
    if (!--Critical_Count && Critical_IsStopped && File_Critical_AtEnd)
        File_Critical_AtEnd();
}
static void Critical_Leave(const string* Name, const void* Owner)
{
    critical_file Old;
    {
        auto& Messages = Critical_Messages();
        lock_guard<mutex> Lock(Messages.Mutex);
        const auto File = find_if(Messages.Files.begin(), Messages.Files.end(), [&](const critical_file& File) { return Owner ? File.Owner == Owner : (!File.Owner && File.Name == *Name); });
        if (File != Messages.Files.end())
        {
            Old = std::move(*File);
            Messages.Files.erase(File);
        }
    }
    Critical_Leave();
}
static void Critical_Leave(const string& Name)
{
    Critical_Leave(&Name, nullptr);
}
static void Critical_Leave(const void* Owner)
{
    Critical_Leave(nullptr, Owner);
}

class critical
{
public:
    explicit critical(const string& Name_) : IsAllowed(Critical_Enter(Name_)), Name(Name_) {}
    ~critical()
    {
        // A write which is not allowed is counted up to here: the program is terminated after what was prepared for the write is deleted (e.g. the copy of the file)
        if (IsKept)
            return;
        if (IsAllowed)
            Critical_Leave(Name);
        else
            Critical_Leave();
    }

    // The end of the write is the one of the hold, if there is one; also for a write which is not allowed, if its caller has something to delete
    void Keep(file_critical_hold* Hold)
    {
        if (IsKept || !Hold || Hold->IsHeld)
            return;
        Hold->IsHeld = true;
        Hold->IsBegun = IsAllowed;
        Hold->Name = Name;
        IsKept = true;
    }

    bool                        IsAllowed; // False: the program is being terminated, the write must not begin

private:
    const string&               Name; // File of the write
    bool                        IsKept = false;
};

file_critical_hold::~file_critical_hold()
{
    if (!IsHeld)
        return;
    if (IsBegun)
        Critical_Leave(Name);
    else
        Critical_Leave();
}

void file_critical_hold::Message(const string& Text)
{
    if (!IsBegun)
        return;
    auto& Messages = Critical_Messages();
    lock_guard<mutex> Lock(Messages.Mutex);
    Messages.Text += Text;
}

//---------------------------------------------------------------------------
// File read and written at any offset; opened for writing, nothing else can open it on Windows (no sharing)
class file_rw
{
public:
    enum mode
    {
        Mode_Read,
        Mode_ReadWrite,
        Mode_Create,                 // New file, never a file already there, readable and writable only by the user (permissions, not on Windows)
    };

                                ~file_rw() { Close(); }

    bool                        Open(const string& Name, mode Mode, bool Wait = true); // Wait: a file briefly open by another program (e.g. an antivirus) is tried again for a while (Windows)
    bool                        Id(links_id& Id);
    bool                        Size(uint64_t& Size);
    bool                        State(file_state& State);
    bool                        SetTime(const file_state& State); // Modification time of State, after the last write
    bool                        HasBytes(const uint8_t* Data, size_t Size) { return File_HasBytes(Handle, Data, Size); } // The file begins with them
    bool                        Read(uint64_t Offset, uint8_t* Data, size_t Size);
    bool                        Write(uint64_t Offset, const uint8_t* Data, size_t Size);
    bool                        Resize(uint64_t Size);
    bool                        Flush(); // Written to the disk
    bool                        Rename(const string& Name); // New name in the same directory, never the one of a file already there (Mode_Create only); the file stays open
    void                        Close();
    bool                        Delete(); // Closed, and no more in its directory
    bool                        IsInUse = false; // Not opened for writing because the file is used by another program
    bool                        IsThere = false; // Not created or not renamed because a file with this name is already there

private:
    #if defined(_WIN32) || defined(_WINDOWS)
    HANDLE                      Handle = INVALID_HANDLE_VALUE;
    wstring                     Name;
    #else
    int                         Handle = -1;
    string                      Name;
    #endif
};

//---------------------------------------------------------------------------
bool file_rw::Open(const string& Name_, mode Mode, bool Wait)
{
    Close();
    IsInUse = false;
    IsThere = false;
#if defined(_WIN32) || defined(_WINDOWS)
    Name = WideFileName(Name_);
    static const DWORD Access[] = { GENERIC_READ, GENERIC_READ | GENERIC_WRITE, GENERIC_READ | GENERIC_WRITE | DELETE };
    static const DWORD Share[] = { FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, 0 };
    for (int i = 0;; i++)
    {
        Handle = CreateFileW(Name.c_str(), Access[Mode], Share[Mode], nullptr, Mode == Mode_Create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle != INVALID_HANDLE_VALUE)
            return true;

        // The file may be briefly open by another program (e.g. an antivirus)
        const auto Error = GetLastError();
        const auto IsUsed = Error == ERROR_SHARING_VIOLATION || Error == ERROR_LOCK_VIOLATION;
        if (Mode != Mode_ReadWrite || !Wait || i >= 40 || !IsUsed)
        {
            IsInUse = Mode == Mode_ReadWrite && IsUsed;
            IsThere = Mode == Mode_Create && (Error == ERROR_FILE_EXISTS || Error == ERROR_ALREADY_EXISTS || File_Exists(Name_));
            return false;
        }
        Sleep(25);
    }
#else
    (void)Wait;
    Name = Name_;
    static const int Flags[] = { O_RDONLY, O_RDWR, O_RDWR | O_CREAT | O_EXCL };
    Handle = open(Name.c_str(), Flags[Mode], S_IRUSR | S_IWUSR);
    IsInUse = Handle == -1 && Mode == Mode_ReadWrite && (errno == ETXTBSY || errno == EBUSY);
    IsThere = Handle == -1 && Mode == Mode_Create && errno == EEXIST;
    return Handle != -1;
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Id(links_id& Id)
{
#if defined(_WIN32) || defined(_WINDOWS)
    return Links_Id(Handle, Id, false);
#else
    struct stat Info;
    return !fstat(Handle, &Info) && Links_Id(Info, Id, false);
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Size(uint64_t& Size)
{
#if defined(_WIN32) || defined(_WINDOWS)
    LARGE_INTEGER Value;
    if (!GetFileSizeEx(Handle, &Value))
        return false;
    Size = (uint64_t)Value.QuadPart;
#else
    struct stat Info;
    if (fstat(Handle, &Info))
        return false;
    Size = (uint64_t)Info.st_size;
#endif
    return true;
}

//---------------------------------------------------------------------------
bool file_rw::State(file_state& State)
{
#if defined(_WIN32) || defined(_WINDOWS)
    return File_State(Handle, State);
#else
    struct stat Info;
    return !fstat(Handle, &Info) && File_State(Info, State);
#endif
}

//---------------------------------------------------------------------------
bool file_rw::SetTime(const file_state& State)
{
#if defined(_WIN32) || defined(_WINDOWS)
    FILETIME Time;
    Time.dwHighDateTime = (DWORD)State.Time;
    Time.dwLowDateTime = (DWORD)State.Time_Low;
    return SetFileTime(Handle, nullptr, nullptr, &Time) != 0;
#else
    struct timespec Time;
    Time.tv_sec = (time_t)State.Time;
    Time.tv_nsec = (long)State.Time_Low;
    #if defined(__APPLE__)
        struct attrlist Attributes;
        memset(&Attributes, 0, sizeof(Attributes));
        Attributes.bitmapcount = ATTR_BIT_MAP_COUNT;
        Attributes.commonattr = ATTR_CMN_MODTIME;
        return !fsetattrlist(Handle, &Attributes, &Time, sizeof(Time), 0);
    #else
        struct timespec Times[2]; // Access, modification
        Times[0].tv_sec = 0;
        Times[0].tv_nsec = UTIME_OMIT;
        Times[1] = Time;
        return !futimens(Handle, Times);
    #endif
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Read(uint64_t Offset, uint8_t* Data, size_t Size)
{
    while (Size)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Offset;
        Overlapped.OffsetHigh = (DWORD)(Offset >> 32);
        DWORD Done = 0;
        if (!ReadFile(Handle, Data, Size < 0x40000000 ? (DWORD)Size : 0x40000000, &Done, &Overlapped) || !Done)
            return false;
#else
        const auto Done = pread(Handle, Data, Size, (off_t)Offset);
        if (Done <= 0)
        {
            if (Done && errno == EINTR)
                continue;
            return false; // Also the end of the file, all the bytes are expected
        }
#endif
        Offset += (size_t)Done;
        Data += (size_t)Done;
        Size -= (size_t)Done;
    }
    return true;
}

//---------------------------------------------------------------------------
bool file_rw::Write(uint64_t Offset, const uint8_t* Data, size_t Size)
{
    while (Size)
    {
#if defined(_WIN32) || defined(_WINDOWS)
        OVERLAPPED Overlapped = {};
        Overlapped.Offset = (DWORD)Offset;
        Overlapped.OffsetHigh = (DWORD)(Offset >> 32);
        DWORD Done = 0;
        if (!WriteFile(Handle, Data, Size < 0x40000000 ? (DWORD)Size : 0x40000000, &Done, &Overlapped) || !Done)
            return false;
#else
        const auto Done = pwrite(Handle, Data, Size, (off_t)Offset);
        if (Done <= 0)
        {
            if (Done && errno == EINTR)
                continue;
            return false;
        }
#endif
        Offset += (size_t)Done;
        Data += (size_t)Done;
        Size -= (size_t)Done;
    }
    return true;
}

//---------------------------------------------------------------------------
bool file_rw::Resize(uint64_t Size)
{
#if defined(_WIN32) || defined(_WINDOWS)
    LARGE_INTEGER Value;
    Value.QuadPart = (LONGLONG)Size;
    return SetFilePointerEx(Handle, Value, nullptr, FILE_BEGIN) && SetEndOfFile(Handle);
#else
    return !ftruncate(Handle, (off_t)Size);
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Flush()
{
#if defined(_WIN32) || defined(_WINDOWS)
    return FlushFileBuffers(Handle) != 0;
#else
    return !fsync(Handle);
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Rename(const string& Name_)
{
    IsThere = false;
#if defined(_WIN32) || defined(_WINDOWS)
    // From the handle: the file stays open, nothing else opens it meanwhile
    const auto Name_New = WideFileName(Name_);
    const auto Name_Size = Name_New.size() * sizeof(wchar_t);
    vector<uint8_t> Buffer(sizeof(FILE_RENAME_INFO) + Name_Size); // With the null character at the end of the name
    const auto Info = (FILE_RENAME_INFO*)Buffer.data();
    Info->ReplaceIfExists = FALSE;
    Info->RootDirectory = nullptr;
    Info->FileNameLength = (DWORD)Name_Size;
    memcpy(Info->FileName, Name_New.c_str(), Name_Size);
    if (Handle == INVALID_HANDLE_VALUE || !SetFileInformationByHandle(Handle, FileRenameInfo, Info, (DWORD)Buffer.size()))
    {
        const auto Error = GetLastError();
        IsThere = Error == ERROR_ALREADY_EXISTS || Error == ERROR_FILE_EXISTS;
        return false;
    }
    Name = Name_New;
#else
    // A second name then the first one is removed: it fails if the new name is already there (rename() would replace the file having it)
    if (link(Name.c_str(), Name_.c_str()))
    {
        if (errno == EEXIST)
        {
            IsThere = true;
            return false;
        }

        // File system without hard links
        struct stat Info;
        if (!lstat(Name_.c_str(), &Info))
        {
            IsThere = true;
            return false;
        }
        if (errno != ENOENT || rename(Name.c_str(), Name_.c_str()))
            return false;
    }
    else if (unlink(Name.c_str()))
    {
        unlink(Name_.c_str());
        return false;
    }
    Name = Name_;
#endif
    return true;
}

//---------------------------------------------------------------------------
void file_rw::Close()
{
#if defined(_WIN32) || defined(_WINDOWS)
    if (Handle != INVALID_HANDLE_VALUE)
        CloseHandle(Handle);
    Handle = INVALID_HANDLE_VALUE;
#else
    if (Handle != -1)
        close(Handle);
    Handle = -1;
#endif
}

//---------------------------------------------------------------------------
bool file_rw::Delete()
{
#if defined(_WIN32) || defined(_WINDOWS)
    // From the handle: nothing else has the file open, it is no more there when the handle is closed
    FILE_DISPOSITION_INFO Info;
    Info.DeleteFile = TRUE;
    const auto IsDeleted = Handle != INVALID_HANDLE_VALUE && SetFileInformationByHandle(Handle, FileDispositionInfo, &Info, sizeof(Info));
    Close();
    return IsDeleted || File_Delete_Retry(Name);
#else
    const auto IsDeleted = !unlink(Name.c_str());
    Close();
    return IsDeleted;
#endif
}

//---------------------------------------------------------------------------
// The directory of the file is written to the disk (e.g. a new name in it), not on Windows
static void Directory_Flush(const string& FileName)
{
#if defined(_WIN32) || defined(_WINDOWS)
    (void)FileName;
#else
    const auto Separator = FileName.rfind('/');
    const auto Directory = Separator == string::npos ? string(".") : Separator ? FileName.substr(0, Separator) : string("/");
    const auto Handle = open(Directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (Handle != -1)
    {
        fsync(Handle);
        close(Handle);
    }
#endif
}

//---------------------------------------------------------------------------
// One rewrite at a time for a file having several names
class links_rewrite
{
public:
    links_rewrite(const links_id& Id) : L(Links()), Lock(L.Mutex)
    {
        Node = &*L.Files.emplace(Id, links_file()).first;
        auto& File = Node->second;
        File.Waiting++;
        L.Changed.wait(Lock, [&] { return !File.IsWriting; });
        File.Waiting--;
        File.IsWriting = true; // From now no file map opens the file
        L.Writers++;
    }

    ~links_rewrite()
    {
        if (!Lock.owns_lock())
            Lock.lock();
        Node->second.IsWriting = false;
        L.Writers--;
        L.Ended++;
        Links_Forget(L, Node);
        L.Changed.notify_all();
    }

    // Until the first Unlock(), nothing else reads or changes this
    links_file&                 File() { return Node->second; }

    // The file maps having the file open are closed; false if they are still open after a while (e.g. the one of a file whose parsing is finished)
    bool                        WaitReaders() { return L.Changed.wait_for(Lock, chrono::seconds(10), [&] { return !Node->second.Readers; }); }

    void                        Unlock() { Lock.unlock(); }

    // The content of the file is changed, in this run; IsBroken: it is not the wanted content and the previous one is not restored
    void                        Rewritten(const rewrite_info& Info, uint64_t Run, bool IsBroken = false)
    {
        lock_guard<mutex> Lock_Temp(L.Mutex);
        Node->second.Rewrites++;
        Node->second.Run = Run;
        Node->second.IsBroken = IsBroken;
        Node->second.Info = Info;
    }

    // The rewrite failed and the file is restored, in this run
    void                        Failed(uint64_t Run)
    {
        lock_guard<mutex> Lock_Temp(L.Mutex);
        Node->second.Failed = Run;
    }

    // The file half written by a previous rewrite is restored from its backup: what was read from it is outdated
    void                        Restored()
    {
        lock_guard<mutex> Lock_Temp(L.Mutex);
        Node->second.Rewrites++;
    }

private:
    links&                      L;
    unique_lock<mutex>          Lock;
    links_node*                 Node;
};

//---------------------------------------------------------------------------
// The first Size bytes of the files are the same (from Begin), false also if they can not be read; Buffer: 2 * Buffer_Size bytes
static bool Rewrite_IsSame(file_rw& A, file_rw& B, uint64_t Size, uint8_t* Buffer, size_t Buffer_Size, uint64_t Begin = 0)
{
    for (uint64_t Pos = Begin; Pos < Size;)
    {
        const auto Count = (size_t)min<uint64_t>(Buffer_Size, Size - Pos);
        if (!A.Read(Pos, Buffer, Count) || !B.Read(Pos, Buffer + Buffer_Size, Count) || memcmp(Buffer, Buffer + Buffer_Size, Count))
            return false;
        Pos += Count;
    }
    return true;
}

//---------------------------------------------------------------------------
// Size bytes from From_Offset in From to To_Offset in To; false if not done; Crc, if not null: CRC-32C of the bytes from Crc_Offset in From
static bool Rewrite_Copy(file_rw& From, uint64_t From_Offset, file_rw& To, uint64_t To_Offset, uint64_t Size, uint8_t* Buffer, size_t Buffer_Size, uint32_t* Crc = nullptr, uint64_t Crc_Offset = 0)
{
    for (uint64_t Pos = 0; Pos < Size;)
    {
        const auto Count = (size_t)min<uint64_t>(Buffer_Size, Size - Pos);
        if (!From.Read(From_Offset + Pos, Buffer, Count) || !To.Write(To_Offset + Pos, Buffer, Count))
            return false;
        if (Crc && From_Offset + Pos + Count > Crc_Offset)
        {
            const auto Skip = Crc_Offset > From_Offset + Pos ? (size_t)(Crc_Offset - (From_Offset + Pos)) : 0;
            *Crc = CRC32C(Buffer + Skip, Count - Skip, *Crc);
        }
        Pos += Count;
    }
    return true;
}

//---------------------------------------------------------------------------
// File written again with the Size bytes of Backup, false if not done: the mark first (the file is half written until the end), the first bytes last, when the rest is on the disk
// and compared; Buffer: 2 * Buffer_Size bytes
static bool Rewrite_FromBackup(file_rw& File, file_rw& Backup, uint64_t Size, uint8_t* Buffer, size_t Buffer_Size)
{
    static const auto Mark_Size = File_Rewrite_Mark_Size;
    uint8_t First[Mark_Size];
    uint64_t Size_After;
    return File.Write(0, File_Rewrite_Mark, Mark_Size) && File.Flush()
        && Rewrite_Copy(Backup, Mark_Size, File, Mark_Size, Size - Mark_Size, Buffer, Buffer_Size) && File.Resize(Size) && File.Flush()
        && File.Size(Size_After) && Size_After == Size && Rewrite_IsSame(File, Backup, Size, Buffer, Buffer_Size, Mark_Size)
        && Backup.Read(0, First, Mark_Size) && File.Write(0, First, Mark_Size) && File.Flush() && File.HasBytes(First, Mark_Size);
}

//---------------------------------------------------------------------------
rewrite File_Rewrite(const string& FileName, const string& Temp_Name, const string& Backup_Name, const rewrite_file& Content, rewrite_info& Info, const file_inuse& InUse, file_critical_hold* Hold)
{
    Info = {};
    const auto Head = Content.Head;
    const auto Head_Size = Content.Head_Size;
    const auto Tail_Offset = Content.Tail_Offset;
    const auto File_Size = Content.File_Size;
    static const auto Mark_Size = File_Rewrite_Mark_Size;
    if (Tail_Offset > File_Size || File_Size < Mark_Size || Head_Size < Mark_Size || File_IsRewriteMark(Head, Head_Size)) // Not a content which would be read as a file being written
        return rewrite::NotDone;
    const uint64_t Tail_Size = File_Size - Tail_Offset;
    const uint64_t New_Size = Head_Size + Tail_Size;
    static const size_t Buffer_Size = 4 * 1024 * 1024;
    const unique_ptr<uint8_t[]> Buffer_Memory(new (nothrow) uint8_t[2 * Buffer_Size]);
    const auto Buffer = Buffer_Memory.get();
    if (!Buffer)
        return rewrite::NotDone;

    // The file, whatever the name used
    links_id Id;
    if (!Links_Id(FileName, Id))
        return rewrite::NotDone;
    links_rewrite Rewrite(Id);
    file_rw File; // Closed before the end of the rewrite is known
    uint64_t Size;
    uint8_t First[File_Rewrite_Mark_Size];
    for (auto IsWaited = false;; IsWaited = true)
    {
        if (Rewrite.File().IsBroken)
            return rewrite::NotDone; // A rewrite failed and the file is not restored, nothing more is written in it
        if (Content.Run && Rewrite.File().Failed == Content.Run)
            return rewrite::Failed; // A rewrite failed in this run and the file is restored: not tried again through another name
        const auto IsOutdated = Rewrite.File().Rewrites != Content.Rewrites;
        const auto IsChanged = Content.Run && Rewrite.File().Run == Content.Run;
        if (IsOutdated || IsChanged)
        {
            // Changed through another name since it was read (what was read is outdated) or in this run: not changed again; nothing to do if it has the wanted content
            const auto Info_Last = Rewrite.File().Info;
            Rewrite.Unlock();
            if (!File.Open(FileName, file_rw::Mode_Read) || !File.Size(Size))
                return rewrite::NotDone;
            auto IsSame = Size == New_Size;
            for (size_t Pos = 0; IsSame && Pos < Head_Size;)
            {
                const auto Count = min(Buffer_Size, Head_Size - Pos);
                if (!File.Read(Pos, Buffer, Count))
                    return rewrite::NotDone;
                IsSame = !memcmp(Buffer, Head + Pos, Count);
                Pos += Count;
            }
            if (!IsSame)
                return IsChanged ? rewrite::OtherValue : rewrite::NotDone;
            Info = Info_Last;
            return rewrite::Same;
        }
        if (IsWaited)
            break;

        // Then checked again: an edit through another name may end during the wait
        if (!Rewrite.WaitReaders())
            return rewrite::NotDone;
    }
    Rewrite.Unlock();

    // The backup of a previous rewrite is still there, it is kept: nothing is written; the file says if it is half written
    if (File_Exists(Backup_Name))
        return File.Open(FileName, file_rw::Mode_Read) && File.Read(0, First, Mark_Size) && File_IsRewriteMark(First, Mark_Size) ? rewrite::Interrupted : rewrite::BackupThere;

    // Opened before anything is created: nothing is done for a file which can not be written
    // Used by another program: it may be tried again, the other names of the file are not opened meanwhile
    auto IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite);
    while (!IsOpen)
    {
        if (!File.IsInUse || !InUse || !InUse(FileName, [&]() { IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite, false); return IsOpen; }))
            return rewrite::NotDone;
        if (!IsOpen)
            IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite);
    }
    links_id Id_Open;
    if (!File.Id(Id_Open) || Id_Open != Id || !File.Size(Size))
        return rewrite::NotDone;

    // A previous rewrite, through any name of the file, was interrupted or not undone: the file is half written, nothing more is written in it
    if (Size >= Mark_Size)
    {
        if (!File.Read(0, First, Mark_Size))
            return rewrite::NotDone;
        if (File_IsRewriteMark(First, Mark_Size))
            return rewrite::Interrupted;
    }

    // Changed by another program since it was read (nothing else has it open now): what was read is outdated
    file_state State;
    const auto HasState = File.State(State); // Its modification time is also the one of the file if it is restored
    if (Size != File_Size || (Content.State.IsKnown && (!HasState || !State.IsSame(Content.State))) || Content.State.Bytes_Size > File_Size || !File.HasBytes(Content.State.Bytes, Content.State.Bytes_Size))
        return rewrite::Changed;

    // Copy of the file, on the disk and compared with the file; not begun after a stop request
    if (Content.IsStopped && Content.IsStopped())
        return rewrite::Stopped;
    file_rw Backup;
    if (!Backup.Open(Temp_Name, file_rw::Mode_Create))
        return Backup.IsThere ? rewrite::TempThere : rewrite::NoBackup; // A file with this name is not from this run, it is kept
    uint32_t Crc_Before = 0;
    if (!Rewrite_Copy(File, 0, Backup, 0, File_Size, Buffer, Buffer_Size, &Crc_Before, Tail_Offset) || !Backup.Flush() || !Rewrite_IsSame(File, Backup, File_Size, Buffer, Buffer_Size))
    {
        Backup.Delete();
        return rewrite::NotDone;
    }

    // Stop requested during the copy: the file is not changed
    if (Content.IsStopped && Content.IsStopped())
    {
        Backup.Delete();
        return rewrite::Stopped;
    }

    // From now up to the end, not cut by the termination of the program asked by the user
    // The copy gets the name of the backup only now: a backup is always complete, and it is there only while the file is written
    critical Critical(FileName);
    if (!Critical.IsAllowed)
    {
        Backup.Delete();
        return rewrite::NotDone;
    }
    Critical.Keep(Hold);
    if (!Backup.Rename(Backup_Name) || !Backup.Flush())
    {
        const auto IsThere = Backup.IsThere;
        Backup.Delete();
        return IsThere ? rewrite::BackupThere : rewrite::NoBackup;
    }
    Directory_Flush(Backup_Name);

    // The mark first, on the disk before anything else is written: until its own first bytes are written, the file says that it is half written, whatever the name used for reading it
    // Then the new content, the bytes after the head are read from the backup (in the file, they are overwritten)
    auto IsWritten = File.Write(0, File_Rewrite_Mark, Mark_Size) && File.Flush()
        && File.Write(Mark_Size, Head + Mark_Size, Head_Size - Mark_Size) && Rewrite_Copy(Backup, Tail_Offset, File, Head_Size, Tail_Size, Buffer, Buffer_Size) && File.Resize(New_Size) && File.Flush();

    // What is written is read back: the head as it was given (after the mark) and the same bytes after it (CRC-32C before and after)
    auto IsSameTail = true;
    if (IsWritten)
    {
        IsWritten = File.Size(Size) && Size == New_Size && File.Read(0, First, Mark_Size) && File_IsRewriteMark(First, Mark_Size);
        for (size_t Pos = Mark_Size; IsWritten && Pos < Head_Size;)
        {
            const auto Count = min(Buffer_Size, Head_Size - Pos);
            IsWritten = File.Read(Pos, Buffer, Count) && !memcmp(Buffer, Head + Pos, Count);
            Pos += Count;
        }
        uint32_t Crc_After = 0;
        for (uint64_t Pos = 0; IsWritten && Pos < Tail_Size;)
        {
            const auto Count = (size_t)min<uint64_t>(Buffer_Size, Tail_Size - Pos);
            IsWritten = File.Read(Head_Size + Pos, Buffer, Count);
            Crc_After = CRC32C(Buffer, Count, Crc_After);
            Pos += Count;
        }
        if (IsWritten)
        {
            Info.IsChecked = true;
            Info.Crc_Before = Crc_Before;
            Info.Crc_After = Crc_After;
            IsSameTail = Crc_Before == Crc_After;
        }
    }

    // The first bytes last, instead of the mark: the file is complete
    if (IsWritten && IsSameTail)
        IsWritten = File.Write(0, Head, Mark_Size) && File.Flush() && File.Read(0, First, Mark_Size) && !memcmp(First, Head, Mark_Size);
    if (IsWritten && IsSameTail)
    {
        Rewrite.Rewritten(Info, Content.Run);
        File.Close();
        Info.IsBackupLeft = !Backup.Delete();
        return rewrite::Done;
    }

    // Restored from the backup, if the file is not as before (e.g. nothing was written); the backup is kept only if the file is not as before after that
    // As for the new content: the mark first (the last write may have replaced it), the first bytes last, when the rest is on the disk and compared
    auto IsRestored = File.Size(Size) && Size == File_Size && Rewrite_IsSame(File, Backup, File_Size, Buffer, Buffer_Size);
    if (!IsRestored)
        IsRestored = Rewrite_FromBackup(File, Backup, File_Size, Buffer, Buffer_Size);
    if (IsRestored)
    {
        // As before, also its modification time (if possible): the file is not seen as changed by another program
        if (HasState)
            File.SetTime(State);
        Rewrite.Failed(Content.Run);
        File.Close();
        Info.IsBackupLeft = !Backup.Delete();
        return IsSameTail ? rewrite::NotDone : rewrite::Checksum;
    }
    Rewrite.Rewritten(rewrite_info(), Content.Run, true);
    return rewrite::NotRestored;
}

//---------------------------------------------------------------------------
restore File_Restore(const string& FileName, const string& Backup_Name, bool& IsBackupLeft, const file_inuse& InUse, file_critical_hold* Hold)
{
    IsBackupLeft = false;
    static const auto Mark_Size = File_Rewrite_Mark_Size;
    static const size_t Buffer_Size = 4 * 1024 * 1024;
    const unique_ptr<uint8_t[]> Buffer_Memory(new (nothrow) uint8_t[2 * Buffer_Size]);
    const auto Buffer = Buffer_Memory.get();
    if (!Buffer)
        return restore::NotDone;

    // The file, whatever the name used: no file map has it open, as for a rewrite
    links_id Id;
    if (!Links_Id(FileName, Id))
        return restore::NotDone;
    links_rewrite Rewrite(Id);
    if (Rewrite.File().IsBroken || !Rewrite.WaitReaders())
        return restore::NotDone; // A rewrite of this run failed and the file is not restored: nothing more is written in it
    Rewrite.Unlock();

    // The backup, never half written itself
    file_rw Backup;
    uint64_t Size;
    uint8_t First[Mark_Size];
    if (!Backup.Open(Backup_Name, file_rw::Mode_Read) || !Backup.Size(Size) || Size < Mark_Size || !Backup.Read(0, First, Mark_Size) || File_IsRewriteMark(First, Mark_Size))
        return restore::NotDone;

    // Opened before anything is written; used by another program: it may be tried again, the other names of the file are not opened meanwhile
    file_rw File;
    auto IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite);
    while (!IsOpen)
    {
        if (!File.IsInUse || !InUse || !InUse(FileName, [&]() { IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite, false); return IsOpen; }))
            return restore::NotDone;
        if (!IsOpen)
            IsOpen = File.Open(FileName, file_rw::Mode_ReadWrite);
    }
    links_id Id_Open;
    uint64_t File_Size;
    if (!File.Id(Id_Open) || Id_Open != Id || !File.Size(File_Size))
        return restore::NotDone;
    if (File_Size < Mark_Size || !File.Read(0, First, Mark_Size) || !File_IsRewriteMark(First, Mark_Size))
        return restore::NotHalfWritten;

    // From now up to the end, not cut by the termination of the program asked by the user; until the first bytes are written, the file still begins with the mark
    critical Critical(FileName);
    if (!Critical.IsAllowed)
        return restore::NotDone;
    Critical.Keep(Hold);
    if (!Rewrite_FromBackup(File, Backup, Size, Buffer, Buffer_Size))
        return restore::NotDone;
    Rewrite.Restored();
    File.Close();
    IsBackupLeft = !Backup.Delete();
    return restore::Done;
}

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
// The file is open by another program which does not let it be renamed or deleted
static bool File_IsInUse(const wstring& Name)
{
    const auto Handle = CreateFileW(Name.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(Handle);
    return false;
}

// File deleted if it is empty and not open by another program; false if it is still there
static bool Backup_DeleteIfEmpty(const wstring& Name)
{
    const auto Handle = CreateFileW(Name.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION Info;
    FILE_DISPOSITION_INFO Disposition;
    Disposition.DeleteFile = TRUE;
    const auto IsDeleted = GetFileInformationByHandle(Handle, &Info) && !(Info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && !Info.nFileSizeHigh && !Info.nFileSizeLow
        && SetFileInformationByHandle(Handle, FileDispositionInfo, &Disposition, sizeof(Disposition));
    CloseHandle(Handle);
    return IsDeleted;
}

// Empty file created with the name of the backup file of a replace; Done if created
static file_replace Backup_Create(const wstring& Name)
{
    for (int i = 0;; i++)
    {
        const auto Handle = CreateFileW(Name.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(Handle);
            return file_replace::Done;
        }

        // A file with this name is not from this run, it is kept, except if it is empty (nothing is lost, e.g. from a replace which was interrupted)
        // The one of a previous replace is there until the other programs having it open close it
        const auto Error = GetLastError();
        WIN32_FILE_ATTRIBUTE_DATA Data;
        const auto HasData = GetFileAttributesExW(Name.c_str(), GetFileExInfoStandard, &Data) != 0;
        const auto IsThere = HasData || GetLastError() == ERROR_ACCESS_DENIED; // Access denied: being deleted
        if (Error != ERROR_FILE_EXISTS && (Error != ERROR_ACCESS_DENIED || !IsThere))
            return file_replace::NotDone;
        if (i >= 40 || (HasData && (Data.nFileSizeHigh || Data.nFileSizeLow)))
            return file_replace::BackupThere;
        if (!Backup_DeleteIfEmpty(Name))
            Sleep(25);
    }
}
#endif

//---------------------------------------------------------------------------
file_replace File_Replace(const string& From, const string& To, const file_state& State, const file_inuse& InUse, file_critical_hold* Hold, const function<bool()>& IsStopped)
{
    if (File_Replace_Check(To))
        return file_replace::NotDone;

#if defined(_WIN32) || defined(_WINDOWS)
    // ReplaceFileW keeps the attributes, the security descriptor and the creation time of the replaced file
    // With a backup file, the replaced file is never lost after a partial failure: it keeps its name or it is the backup file
    const auto From_W = WideFileName(From);
    const auto To_W = WideFileName(To);
    const auto Backup_W = WideFileName(To + File_Suffix_Backup);
    const auto IsUsed = [](DWORD Error) { return Error == ERROR_SHARING_VIOLATION || Error == ERROR_ACCESS_DENIED || Error == ERROR_LOCK_VIOLATION; };
    for (int i = 0;; i++)
    {
        // Not begun and not tried again after a stop request: nothing is changed yet
        if (IsStopped && IsStopped())
            return file_replace::Stopped;

        // Handle of the replaced file kept up to the replace: no other program writes in the file from now (the ones reading it are not disturbed)
        struct guard
        {
            HANDLE Handle = INVALID_HANDLE_VALUE;
            ~guard() { Close(); }
            bool Open(const wstring& Name)
            {
                Close();
                Handle = CreateFileW(Name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                return Handle != INVALID_HANDLE_VALUE;
            }
            void Close()
            {
                if (Handle != INVALID_HANDLE_VALUE)
                    CloseHandle(Handle);
                Handle = INVALID_HANDLE_VALUE;
            }
        } Guard;
        if (!Guard.Open(To_W))
        {
            // The file may be briefly open by another program (e.g. an antivirus), else it may be tried again
            const auto Error = GetLastError();
            if (Error != ERROR_SHARING_VIOLATION && Error != ERROR_LOCK_VIOLATION)
                return file_replace::NotDone;
            if (i < 40)
            {
                Sleep(25);
                continue;
            }
            auto IsOpen = false;
            if (!InUse || !InUse(To, [&]() { IsOpen = Guard.Open(To_W); return IsOpen; }))
                return file_replace::NotDone;
            i = -1;
            if (!IsOpen)
                continue;
        }

        // Changed by another program since it was read: what replaces it is outdated
        file_state State_Now;
        if ((State.IsKnown && (!File_State(Guard.Handle, State_Now) || !State_Now.IsSame(State))) || !File_HasBytes(Guard.Handle, State.Bytes, State.Bytes_Size))
            return file_replace::Changed;

        const auto Backup_Result = Backup_Create(Backup_W);
        if (Backup_Result != file_replace::Done)
            return Backup_Result;
        DWORD Error;
        {
            // Not cut by the termination of the program asked by the user
            critical Critical(To);
            if (!Critical.IsAllowed)
            {
                Backup_DeleteIfEmpty(Backup_W);
                Critical.Keep(Hold); // The caller deletes From before the termination
                return file_replace::NotDone;
            }
            if (IsStopped && IsStopped())
            {
                Backup_DeleteIfEmpty(Backup_W);
                return file_replace::Stopped;
            }
            if (ReplaceFileW(To_W.c_str(), From_W.c_str(), Backup_W.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
            {
                Guard.Close();
                Critical.Keep(Hold);
                return File_Delete_Retry(Backup_W) ? file_replace::Done : file_replace::DoneBackupLeft; // The previous file
            }
            Error = GetLastError();
            if (GetFileAttributesW(To_W.c_str()) == INVALID_FILE_ATTRIBUTES && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) // Another error: it still has its name
            {
                // The replaced file is the backup file if this one is not the empty file created above (else the file is not there anymore for another reason, e.g. renamed by another program)
                WIN32_FILE_ATTRIBUTE_DATA Data;
                const auto HasData = GetFileAttributesExW(Backup_W.c_str(), GetFileExInfoStandard, &Data) != 0;
                if (HasData ? (!Data.nFileSizeHigh && !Data.nFileSizeLow) : (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND))
                {
                    Backup_DeleteIfEmpty(Backup_W);
                    Critical.Keep(Hold);
                    return file_replace::NotDone;
                }

                // It gets its name back; it may be briefly open by another program
                for (int j = 0; !MoveFileExW(Backup_W.c_str(), To_W.c_str(), MOVEFILE_WRITE_THROUGH); j++)
                {
                    if (j >= 40 || !IsUsed(GetLastError()))
                    {
                        Critical.Keep(Hold);
                        return file_replace::InBackup;
                    }
                    Sleep(25);
                }
            }
            else
                Backup_DeleteIfEmpty(Backup_W); // The empty file created above
        }
        Guard.Close();

        // The file may be briefly open by another program (e.g. an antivirus) after it was written or closed
        if (i >= 40 || (!IsUsed(Error) && Error != ERROR_UNABLE_TO_REMOVE_REPLACED))
        {
            // Still open by another program which does not let it be replaced: it may be tried again
            if (!InUse || !File_IsInUse(To_W) || !InUse(To, [&]() { return !File_IsInUse(To_W); }))
                return file_replace::NotDone;
            i = -1;
            continue;
        }
        Sleep(25);
    }
#else
    (void)Hold; // The replace is one step
    if (IsStopped && IsStopped())
        return file_replace::Stopped;
    // Same extended attributes and ACLs (before the permissions, which may forbid it), owner, group (if allowed) and permissions as the replaced file
    struct stat Info;
    if (lstat(To.c_str(), &Info))
        return file_replace::NotDone;
    #if defined(__linux__) || defined(__APPLE__)
        File_CopyMetadata(To, From);
    #endif
    if (chown(From.c_str(), Info.st_uid, Info.st_gid) && chown(From.c_str(), (uid_t)-1, Info.st_gid))
    {
    }
    chmod(From.c_str(), Info.st_mode & 07777);
    for (;;)
    {
        // Changed by another program since it was read: what replaces it is outdated
        file_state State_Now;
        if (State.IsKnown && (stat(To.c_str(), &Info) || !File_State(Info, State_Now) || !State_Now.IsSame(State)))
            return file_replace::Changed;
        if (State.Bytes_Size)
        {
            const auto Handle = open(To.c_str(), O_RDONLY);
            const auto IsSame = Handle != -1 && File_HasBytes(Handle, State.Bytes, State.Bytes_Size);
            if (Handle != -1)
                close(Handle);
            if (!IsSame)
                return file_replace::Changed;
        }
        if (!rename(From.c_str(), To.c_str()))
            break;
        if ((errno != EBUSY && errno != ETXTBSY) || !InUse || !InUse(To, {}))
            return file_replace::NotDone;
    }

    // The new name is on the disk
    Directory_Flush(To);
    return file_replace::Done;
#endif
}

//---------------------------------------------------------------------------
int File_Delete(const string& FileName)
{
#if defined(_WIN32) || defined(_WINDOWS)
    return File_Delete_Retry(WideFileName(FileName)) ? 0 : 1;
#else
    return unlink(FileName.c_str()) ? 1 : 0;
#endif
}
