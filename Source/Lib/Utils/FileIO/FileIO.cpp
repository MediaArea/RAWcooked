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
#include <cstdlib>
#include <cstring>
#include <iostream>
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
    #if defined(__APPLE__)
        #include <mach/mach.h> // Available memory
        #include <copyfile.h> // Metadata of a replaced file
        #include <sys/time.h>
    #endif
    #if defined(__linux__)
        #include <sys/xattr.h> // Extended attributes and ACLs of a replaced file
    #endif
#endif
#include "Lib/Utils/FileIO/FileIO.h"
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
int filemap::Open_ReadMode(const char* FileName, uintmax_t FileSize, method NewStyle, size_t Begin, size_t End, bool AlsoWrite_, const directory* Dir)
{
    Close();

    AlsoWrite = AlsoWrite_;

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
    auto NewFile = FileName_Relative ? CreateFile_Relative(Dir->Private, FileName_Relative, DesiredAccess[AlsoWrite], ShareMode[AlsoWrite]) : INVALID_HANDLE_VALUE;
    if (NewFile == INVALID_HANDLE_VALUE)
        NewFile = CreateFileW(WideFileName(FileName).c_str(), DesiredAccess[AlsoWrite], ShareMode[AlsoWrite], 0, OPEN_EXISTING, Dir ? (FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS) : Flags[AlsoWrite], 0);
    if (NewFile == INVALID_HANDLE_VALUE)
        return 1;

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
        CloseHandle(NewFile);
        return 1;
    }
    Private = NewFile;
    if (NewMapping)
        Private2 = NewMapping;
    // Else 0-byte file (CreateFileMapping does not support 0-byte files), so we will map manually to nullptr
#else
    static const int oflag[2] = { O_RDONLY, O_RDWR };
    auto fd = FileName_Relative ? openat(Dir->Private, FileName_Relative, oflag[AlsoWrite], 0) : -1;
    if (fd == -1)
        fd = open(FileName, oflag[AlsoWrite], 0);
    if (fd == -1)
        return 1;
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
        struct stat Fstat;
        if (fstat(fd, &Fstat))
        {
            close(fd);
            return 1;
        }
        FileSize = Fstat.st_size;
    }
    if (sizeof(size_t) < 8 && FileSize >> 32) // Mapping 4+ GiB files is not supported in 32-bit mode
    {
        close(fd);
        return 1;
    }
    Private = fd;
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
    auto NewFile = FileName_Relative ? CreateFile_Relative(Dir->Private, FileName_Relative, DesiredAccess[AlsoWrite], ShareMode[AlsoWrite]) : INVALID_HANDLE_VALUE;
    if (NewFile == INVALID_HANDLE_VALUE)
        NewFile = CreateFileW(WideFileName(FileName).c_str(), DesiredAccess[AlsoWrite], ShareMode[AlsoWrite], 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | (IsWholeFile ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN) : FILE_FLAG_RANDOM_ACCESS), 0);
    if (NewFile == INVALID_HANDLE_VALUE)
    {
        Close();
        return 1;
    }
    Private = NewFile;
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
    auto fd = FileName_Relative ? openat(Dir->Private, FileName_Relative, oflag[AlsoWrite], 0) : -1;
    #if defined(O_DIRECT)
        if (fd == -1 && IsWholeFile)
            fd = open(FileName.c_str(), oflag[AlsoWrite] | O_DIRECT, 0); // Linux and others, may be not supported by the file system
    #endif
    if (fd == -1)
        fd = open(FileName.c_str(), oflag[AlsoWrite], 0);
    if (fd == -1)
    {
        Close();
        return 1;
    }
    Private = fd;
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
        struct stat Fstat;
        if (fstat(fd, &Fstat))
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
int filemap::Write(size_t Begin, size_t End)
{
    // Memory map, data is already in the file
    if (Method != method::header)
        return AlsoWrite && Method == method::mmap ? 0 : 1;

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
    return 0;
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

    // Close file
    if (Private != (decltype(Private))-1)
    {
#if defined(_WIN32) || defined(_WINDOWS)
            if (CloseHandle(Private) == NULL)
            {
                Private = (decltype(Private))-1;
                return 1;
            }
#else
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

file::return_value file::Open_WriteMode(const string& BaseDirectory, const string& OutputFileName_Source, bool RejectIfExists, bool Truncate, created_directories* CreatedDirectories, bool CreateMissingDirectories)
{
    Close();

    string FullName = BaseDirectory + OutputFileName_Source;

#if defined(_WIN32) || defined(_WINDOWS)
    HANDLE& P = (HANDLE&)Private;
    DWORD CreationDisposition = Truncate ? (RejectIfExists ? TRUNCATE_EXISTING : CREATE_ALWAYS) : (RejectIfExists ? CREATE_NEW : OPEN_ALWAYS);
    P = CreateFileW(WideFileName(FullName).c_str(), GENERIC_WRITE, 0, 0, CreationDisposition, FILE_ATTRIBUTE_NORMAL, 0);
    if (P == INVALID_HANDLE_VALUE)
#else
    int& P = (int&)Private;
    const int flags = O_WRONLY | O_CREAT | (RejectIfExists ? O_EXCL : 0) | (Truncate ? O_TRUNC : 0);
    const mode_t Mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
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
            // Also the creation date and the flags, but the modification time is the one of the new content
            fcopyfile(From_Handle, To_Handle, nullptr, COPYFILE_METADATA | COPYFILE_STAT);
            futimes(To_Handle, nullptr);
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
int File_WriteInPlace(const string& FileName, const uint8_t* Data1, size_t Size1, const uint8_t* Data2, size_t Size2)
{
    const uint8_t* const Datas[2] = { Data1, Data2 };
    const size_t Sizes[2] = { Size1, Size2 };
    static const size_t Chunk = 1 << 30;
    auto IsOk = true;
#if defined(_WIN32) || defined(_WINDOWS)
    const auto FileName_W = WideFileName(FileName);
    HANDLE Handle;
    for (int i = 0;; i++)
    {
        Handle = CreateFileW(FileName_W.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle != INVALID_HANDLE_VALUE)
            break;

        // The file may be briefly open by another program (e.g. an antivirus)
        const auto Error = GetLastError();
        if (i >= 40 || (Error != ERROR_SHARING_VIOLATION && Error != ERROR_LOCK_VIOLATION))
            return 1;
        Sleep(25);
    }
    for (int i = 0; i < 2; i++)
        for (size_t Pos = 0; IsOk && Pos < Sizes[i];)
        {
            const auto Size = (DWORD)min(Sizes[i] - Pos, Chunk);
            DWORD Written;
            IsOk = WriteFile(Handle, Datas[i] + Pos, Size, &Written, nullptr) && Written == Size;
            Pos += Size;
        }
    IsOk = IsOk && SetEndOfFile(Handle) && FlushFileBuffers(Handle);
    if (!CloseHandle(Handle))
        IsOk = false;
#else
    const auto Handle = open(FileName.c_str(), O_WRONLY);
    if (Handle == -1)
        return 1;
    for (int i = 0; i < 2; i++)
        for (size_t Pos = 0; IsOk && Pos < Sizes[i];)
        {
            const auto Written = write(Handle, Datas[i] + Pos, min(Sizes[i] - Pos, Chunk));
            if (Written == -1 && errno == EINTR)
                continue;
            IsOk = Written > 0;
            if (IsOk)
                Pos += (size_t)Written;
        }
    IsOk = IsOk && !ftruncate(Handle, (off_t)(Size1 + Size2)) && !fsync(Handle);
    if (close(Handle))
        IsOk = false;
#endif
    return IsOk ? 0 : 1;
}

//---------------------------------------------------------------------------
int File_Replace(const string& From, const string& To)
{
    if (File_Replace_Check(To))
        return 1;

#if defined(_WIN32) || defined(_WINDOWS)
    // ReplaceFileW keeps the attributes, the security descriptor and the creation time of the replaced file
    // With a backup file, the replaced file is never lost after a partial failure: it keeps its name or it is the backup file
    const auto From_W = WideFileName(From);
    const auto To_W = WideFileName(To);
    const auto Backup_W = WideFileName(To + ".rawcooked.bak");
    for (int i = 0;; i++)
    {
        const auto Handle = CreateFileW(Backup_W.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
            return 1; // A file with this name is not from this run, it is kept
        CloseHandle(Handle);
        if (ReplaceFileW(To_W.c_str(), From_W.c_str(), Backup_W.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
        {
            DeleteFileW(Backup_W.c_str());
            return 0;
        }
        const auto Error = GetLastError();
        if (GetFileAttributesW(To_W.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            // The replaced file is the backup file, it gets its name back
            if (!MoveFileExW(Backup_W.c_str(), To_W.c_str(), MOVEFILE_WRITE_THROUGH))
                return 1;
        }
        else
            DeleteFileW(Backup_W.c_str()); // The empty file created above

        // The file may be briefly open by another program (e.g. an antivirus) after it was written or closed
        if (i >= 40 || (Error != ERROR_SHARING_VIOLATION && Error != ERROR_ACCESS_DENIED && Error != ERROR_LOCK_VIOLATION && Error != ERROR_UNABLE_TO_REMOVE_REPLACED))
            return 1;
        Sleep(25);
    }
#else
    // Same extended attributes and ACLs (before the permissions, which may forbid it), owner, group (if allowed) and permissions as the replaced file
    struct stat Info;
    if (lstat(To.c_str(), &Info))
        return 1;
    #if defined(__linux__) || defined(__APPLE__)
        File_CopyMetadata(To, From);
    #endif
    if (chown(From.c_str(), Info.st_uid, Info.st_gid) && chown(From.c_str(), (uid_t)-1, Info.st_gid))
    {
    }
    chmod(From.c_str(), Info.st_mode & 07777);
    if (rename(From.c_str(), To.c_str()))
        return 1;

    // The new name is on the disk
    const auto Separator = To.rfind('/');
    const auto Directory = Separator == string::npos ? string(".") : Separator ? To.substr(0, Separator) : string("/");
    const auto Handle = open(Directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (Handle != -1)
    {
        fsync(Handle);
        close(Handle);
    }
    return 0;
#endif
}

//---------------------------------------------------------------------------
int File_Delete(const string& FileName)
{
#if defined(_WIN32) || defined(_WINDOWS)
    return DeleteFileW(WideFileName(FileName).c_str()) ? 0 : 1;
#else
    return unlink(FileName.c_str()) ? 1 : 0;
#endif
}
