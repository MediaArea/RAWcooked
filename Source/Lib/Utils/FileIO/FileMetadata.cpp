/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef _GNU_SOURCE
    #define _GNU_SOURCE // statx() (Linux)
#endif
#if defined(_WIN32) || defined(_WINDOWS)
    #include "windows.h" // Before the headers with "using namespace std" (byte)
#endif
#include "Lib/Utils/FileIO/FileMetadata.h"
#if defined(_WIN32) || defined(_WINDOWS)
    #include "Lib/Utils/FileIO/FileIO.h"
#else
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <unistd.h>
    #if defined(__APPLE__)
        #include <sys/attr.h> // setattrlist()
    #endif
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
static const int64_t NanosecondsPerSecond = 1000000000;
#if defined(_WIN32) || defined(_WINDOWS)
static const uint64_t FileTime_1970 = 116444736000000000ULL; // 100 ns since 1601-01-01
static const DWORD Attributes_Restored = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE; // As unzip
#else
static const uint32_t Attribute_ReadOnly = 0x01; // Windows FILE_ATTRIBUTE_READONLY
#endif

//---------------------------------------------------------------------------
void file_metadata::Set(field Field, uint64_t Value)
{
    switch (Field)
    {
        case ModificationTime:
        case AccessTime:
        case CreationTime:
            Times[Field] = (int64_t)Value;
            break;
        case UserId:
        case GroupId:
        case Attributes:
            if (Value > (uint32_t)-1)
                return; // Out of range, ignored
            (Field == UserId ? UserId_ : Field == GroupId ? GroupId_ : Attributes_) = (uint32_t)Value;
            break;
        case Permissions:
            if (Value > 07777)
                return; // Out of range, ignored
            Permissions_ = (uint32_t)Value;
            break;
        default:
            return;
    }
    Present |= 1 << Field;
}

//---------------------------------------------------------------------------
uint64_t file_metadata::Get(field Field) const
{
    if (!Has(Field))
        return 0;
    switch (Field)
    {
        case ModificationTime:
        case AccessTime:
        case CreationTime:
            return (uint64_t)Times[Field];
        case UserId:            return UserId_;
        case GroupId:           return GroupId_;
        case Permissions:       return Permissions_;
        case Attributes:        return Attributes_;
        default:                return 0;
    }
}

//---------------------------------------------------------------------------
const int64_t file_metadata::Time_Unknown;

#if defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
static bool FileTime_To(const FILETIME& Time, int64_t& Value)
{
    auto Ticks = ((uint64_t)Time.dwHighDateTime << 32) | Time.dwLowDateTime;
    if (!Ticks)
        return false; // Not provided by the file system
    auto Diff = (int64_t)(Ticks - FileTime_1970); // 100 ns since 1970, two's complement
    if (Diff > INT64_MAX / 100 || Diff < INT64_MIN / 100)
        return false; // Not representable
    Value = Diff * 100;
    return true;
}

//---------------------------------------------------------------------------
int64_t file_metadata::Time_FromSystem(uint32_t High, uint32_t Low)
{
    FILETIME Time;
    Time.dwHighDateTime = High;
    Time.dwLowDateTime = Low;
    int64_t Value;
    return FileTime_To(Time, Value) ? Value : Time_Unknown;
}

//---------------------------------------------------------------------------
bool file_metadata::Read_SizeAndTime(const string& FileName, uintmax_t& Size, int64_t& Time)
{
    const auto Handle = CreateFileW(WideFileName(FileName).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION Data;
    const auto IsOK = GetFileInformationByHandle(Handle, &Data);
    const auto Error = GetLastError();
    CloseHandle(Handle);
    if (!IsOK)
    {
        SetLastError(Error);
        return false;
    }
    Size = ((uintmax_t)Data.nFileSizeHigh << 32) | Data.nFileSizeLow;
    Time = Time_FromSystem(Data.ftLastWriteTime.dwHighDateTime, Data.ftLastWriteTime.dwLowDateTime);
    return true;
}

//---------------------------------------------------------------------------
static bool FileTime_From(int64_t Value, FILETIME& Time)
{
    auto Ticks = Value / 100;
    if (Value % 100 < 0)
        Ticks--; // Floor
    if (Ticks < -(int64_t)FileTime_1970)
        return false; // Before 1601
    auto Ticks_1601 = (uint64_t)Ticks + FileTime_1970;
    if (Ticks_1601 >= 0x8000000000000000ULL)
        return false; // Not accepted by the API
    Time.dwLowDateTime = (DWORD)Ticks_1601;
    Time.dwHighDateTime = (DWORD)(Ticks_1601 >> 32);
    return true;
}

//---------------------------------------------------------------------------
bool file_metadata::Read(const string& FileName)
{
    Clear();

    // From a handle, the target of a symbolic link as its content (opening without reading does not change the access time)
    auto Handle = CreateFileW(WideFileName(FileName).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (Handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION Data;
    auto IsOK = GetFileInformationByHandle(Handle, &Data);
    CloseHandle(Handle);
    if (!IsOK)
        return false;

    if (FileTime_To(Data.ftLastWriteTime, Times[ModificationTime]))
        Present |= 1 << ModificationTime;
    if (FileTime_To(Data.ftLastAccessTime, Times[AccessTime]))
        Present |= 1 << AccessTime;
    if (FileTime_To(Data.ftCreationTime, Times[CreationTime]))
        Present |= 1 << CreationTime;
    Set(Attributes, Data.dwFileAttributes & Attributes_Restored);
    return true;
}

//---------------------------------------------------------------------------
bool file_metadata::Write(const string& FileName, bool /*RestoreOwner*/) const
{
    // User and group: not available on Windows
    bool IsOK = true;
    auto Name = WideFileName(FileName);

    // Times (before the attributes, a read-only file can not be opened for writing)
    FILETIME Time[3];
    bool HasTime[3];
    for (size_t i = 0; i < 3; i++)
        HasTime[i] = Has((field)i) && FileTime_From(Times[i], Time[i]);
    if (HasTime[ModificationTime] || HasTime[AccessTime] || HasTime[CreationTime])
    {
        auto Handle = CreateFileW(Name.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
            IsOK = false;
        else
        {
            if (!SetFileTime(Handle, HasTime[CreationTime] ? &Time[CreationTime] : nullptr, HasTime[AccessTime] ? &Time[AccessTime] : nullptr, HasTime[ModificationTime] ? &Time[ModificationTime] : nullptr))
                IsOK = false;
            CloseHandle(Handle);
        }
    }

    // Attributes, from the Windows attributes or from the write permission of the owner
    if (Has(Attributes) || (Has(Permissions) && !(Permissions_ & 0200)))
    {
        auto Current = GetFileAttributesW(Name.c_str());
        if (Current == INVALID_FILE_ATTRIBUTES)
            IsOK = false;
        else
        {
            auto New = Current;
            if (Has(Attributes))
                New = (New & ~Attributes_Restored) | (Attributes_ & Attributes_Restored);
            else
                New |= FILE_ATTRIBUTE_READONLY;
            New &= ~FILE_ATTRIBUTE_NORMAL;
            if (!New)
                New = FILE_ATTRIBUTE_NORMAL;
            if (New != Current && !SetFileAttributesW(Name.c_str(), New))
                IsOK = false;
        }
    }

    return IsOK;
}

#else //defined(_WIN32) || defined(_WINDOWS)

//---------------------------------------------------------------------------
static bool TimeSpec_To(const struct timespec& Time, int64_t& Value)
{
    if (Time.tv_sec > INT64_MAX / NanosecondsPerSecond - 1 || Time.tv_sec < INT64_MIN / NanosecondsPerSecond + 1)
        return false; // Not representable
    Value = (int64_t)Time.tv_sec * NanosecondsPerSecond + Time.tv_nsec;
    return true;
}

//---------------------------------------------------------------------------
bool file_metadata::Read_SizeAndTime(const string& FileName, uintmax_t& Size, int64_t& Time)
{
    struct stat Stat;
    if (stat(FileName.c_str(), &Stat))
        return false;
    Size = (uintmax_t)Stat.st_size;
    #if defined(__APPLE__)
        const auto& Time_System = Stat.st_mtimespec;
    #else
        const auto& Time_System = Stat.st_mtim;
    #endif
    if (!TimeSpec_To(Time_System, Time))
        Time = Time_Unknown;
    return true;
}

//---------------------------------------------------------------------------
static bool TimeSpec_From(int64_t Value, struct timespec& Time)
{
    auto Seconds = Value / NanosecondsPerSecond;
    auto Nanoseconds = Value % NanosecondsPerSecond;
    if (Nanoseconds < 0)
    {
        Seconds--; // Floor
        Nanoseconds += NanosecondsPerSecond;
    }
    Time.tv_sec = (time_t)Seconds;
    if ((int64_t)Time.tv_sec != Seconds)
        return false; // Not representable (32-bit time_t)
    Time.tv_nsec = (long)Nanoseconds;
    return true;
}

#if defined(__APPLE__)
//---------------------------------------------------------------------------
static bool SetAttributes(const string& FileName, attrgroup_t Attributes, const struct timespec* Time, size_t Count)
{
    struct attrlist List = {};
    List.bitmapcount = ATTR_BIT_MAP_COUNT;
    List.commonattr = Attributes;
    return !setattrlist(FileName.c_str(), &List, (void*)Time, Count * sizeof(struct timespec), 0);
}
#endif

//---------------------------------------------------------------------------
bool file_metadata::Read(const string& FileName)
{
    Clear();
    struct stat Stat;
    if (stat(FileName.c_str(), &Stat))
        return false;

    #if defined(__APPLE__)
        if (TimeSpec_To(Stat.st_mtimespec, Times[ModificationTime]))
            Present |= 1 << ModificationTime;
        if (TimeSpec_To(Stat.st_atimespec, Times[AccessTime]))
            Present |= 1 << AccessTime;
        if (TimeSpec_To(Stat.st_birthtimespec, Times[CreationTime]) && Stat.st_birthtimespec.tv_sec > 0)
            Present |= 1 << CreationTime;
    #else
        if (TimeSpec_To(Stat.st_mtim, Times[ModificationTime]))
            Present |= 1 << ModificationTime;
        if (TimeSpec_To(Stat.st_atim, Times[AccessTime]))
            Present |= 1 << AccessTime;
        #if defined(STATX_BTIME)
            struct statx StatX;
            if (!statx(AT_FDCWD, FileName.c_str(), 0, STATX_BTIME, &StatX) && (StatX.stx_mask & STATX_BTIME))
            {
                struct timespec Birth;
                Birth.tv_sec = (time_t)StatX.stx_btime.tv_sec;
                Birth.tv_nsec = (long)StatX.stx_btime.tv_nsec;
                if (TimeSpec_To(Birth, Times[CreationTime]))
                    Present |= 1 << CreationTime;
            }
        #endif
    #endif
    Set(UserId, Stat.st_uid);
    Set(GroupId, Stat.st_gid);
    Set(Permissions, Stat.st_mode & 07777);
    return true;
}

//---------------------------------------------------------------------------
bool file_metadata::Write(const string& FileName, bool RestoreOwner) const
{
    // Creation time: settable on macOS only
    bool IsOK = true;

    // User and group, on request only (before the permissions, a change of owner may remove the set-user-ID and set-group-ID bits)
    if (RestoreOwner && Has(UserId) && Has(GroupId))
    {
        if (chown(FileName.c_str(), (uid_t)UserId_, (gid_t)GroupId_))
            IsOK = false;
    }

    // Permissions, without the set-user-ID, set-group-ID and sticky bits, or from the read-only attribute of Windows
    if (Has(Permissions))
    {
        if (chmod(FileName.c_str(), (mode_t)(Permissions_ & 0777)))
            IsOK = false;
    }
    else if (Has(Attributes) && (Attributes_ & Attribute_ReadOnly))
    {
        struct stat Stat;
        if (stat(FileName.c_str(), &Stat) || chmod(FileName.c_str(), Stat.st_mode & 0777 & ~0222))
            IsOK = false;
    }

    // Times
    #if defined(__APPLE__)
        // setattrlist() on all macOS versions (utimensat() since macOS 10.13 only), with the creation time
        // Modification and access times first, the system may move the creation time before the modification time
        struct timespec Time[2]; // Values in the order of the attribute bits
        attrgroup_t Attributes = 0;
        size_t Count = 0;
        if (Has(ModificationTime))
        {
            if (TimeSpec_From(Times[ModificationTime], Time[Count]))
            {
                Attributes |= ATTR_CMN_MODTIME;
                Count++;
            }
            else
                IsOK = false;
        }
        if (Has(AccessTime))
        {
            if (TimeSpec_From(Times[AccessTime], Time[Count]))
            {
                Attributes |= ATTR_CMN_ACCTIME;
                Count++;
            }
            else
                IsOK = false;
        }
        if (Attributes && !SetAttributes(FileName, Attributes, Time, Count))
            IsOK = false;
        if (Has(CreationTime))
        {
            if (!TimeSpec_From(Times[CreationTime], Time[0]) || !SetAttributes(FileName, ATTR_CMN_CRTIME, Time, 1))
                IsOK = false;
        }
    #else
        if (Has(ModificationTime) || Has(AccessTime))
        {
            struct timespec Time[2]; // Access, modification
            Time[0].tv_sec = 0;
            Time[0].tv_nsec = UTIME_OMIT;
            Time[1] = Time[0];
            if (Has(AccessTime) && !TimeSpec_From(Times[AccessTime], Time[0]))
                IsOK = false;
            if (Has(ModificationTime) && !TimeSpec_From(Times[ModificationTime], Time[1]))
                IsOK = false;
            if ((Time[0].tv_nsec != UTIME_OMIT || Time[1].tv_nsec != UTIME_OMIT) && utimensat(AT_FDCWD, FileName.c_str(), Time, 0))
                IsOK = false;
        }
    #endif

    return IsOK;
}

#endif //defined(_WIN32) || defined(_WINDOWS)
