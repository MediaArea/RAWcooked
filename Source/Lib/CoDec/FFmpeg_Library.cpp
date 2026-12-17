/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/CoDec/FFmpeg_Library.h"
#ifdef RAWCOOKED_FFMPEG
#include "Lib/CoDec/FFmpeg_Functions.h"
#include "Lib/Utils/Trace/Trace.h"
#if (defined(_WIN32) || defined(__APPLE__)) && !defined(RAWCOOKED_FFMPEG_DYNAMIC)
    #define RAWCOOKED_FFMPEG_DYNAMIC
#endif
#endif //RAWCOOKED_FFMPEG
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <climits>
    #include <cstdlib>
    #include <sys/stat.h>
    #include <unistd.h>
    #if defined(__APPLE__)
        #include <mach-o/dyld.h>
    #endif
    #ifdef RAWCOOKED_FFMPEG_DYNAMIC
        #include <dlfcn.h>
    #endif
#endif
using namespace std;
//---------------------------------------------------------------------------

//***************************************************************************
// FFmpeg package next to the executable
//***************************************************************************

//---------------------------------------------------------------------------
#if defined(_WIN32)
typedef wstring path;
static const wchar_t* const Package_Subdirectories[] = { L"", L"\\ffmpeg", L"\\ffmpeg\\lib", L"\\ffmpeg\\bin" };
#else
typedef string path;
static const char* const Package_Subdirectories[] = { "", "/ffmpeg", "/ffmpeg/lib", "/ffmpeg/bin" };
#endif

//---------------------------------------------------------------------------
// Directories where the binary and the libraries of FFmpeg are searched first, in priority order:
// directory of the executable and its ffmpeg, ffmpeg/lib and ffmpeg/bin subdirectories (FFmpeg package next to the executable)
// Real directory of the executable if it is called through a link, except on Windows
static vector<path> Package_Directories()
{
    vector<path> Directories;

    // Path of the executable
    #if defined(_WIN32)
    wstring Path(MAX_PATH, L'\0');
    for (;;)
    {
        auto Size = GetModuleFileNameW(nullptr, &Path[0], (DWORD)Path.size());
        if (!Size)
            return Directories;
        if (Size < Path.size())
        {
            Path.resize(Size);
            break;
        }
        Path.resize(Path.size() * 2);
    }
    auto Separator = Path.find_last_of(L"\\/");
    #else
    string Path;
    #if defined(__APPLE__)
    uint32_t Size = 0;
    _NSGetExecutablePath(nullptr, &Size);
    Path.resize(Size);
    if (_NSGetExecutablePath(&Path[0], &Size))
        Path.clear();
    Path.resize(strlen(Path.c_str()));
    #else
    char Link[PATH_MAX];
    auto Size = readlink("/proc/self/exe", Link, sizeof(Link) - 1);
    if (Size > 0)
        Path.assign(Link, (size_t)Size);
    #endif
    char Real[PATH_MAX];
    if (!Path.empty() && realpath(Path.c_str(), Real))
        Path = Real;
    auto Separator = Path.rfind('/');
    #endif
    if (Separator == path::npos)
        return Directories;

    Path.resize(Separator); // Empty for the root directory on Unix-like systems
    for (const auto& Subdirectory : Package_Subdirectories)
        Directories.push_back(Path + Subdirectory);
    return Directories;
}

//---------------------------------------------------------------------------
// Absolute directories in PATH, in priority order
static vector<path> Path_Directories()
{
    vector<path> Directories;

    #if defined(_WIN32)
    auto Env_Size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    wstring Env(Env_Size, L'\0');
    if (!Env_Size || (Env_Size = GetEnvironmentVariableW(L"PATH", &Env[0], Env_Size)) >= Env.size())
        return Directories;
    Env.resize(Env_Size);
    const auto Separator = L';';
    #else
    auto Env_Value = getenv("PATH");
    if (!Env_Value)
        return Directories;
    string Env(Env_Value);
    const auto Separator = ':';
    #endif
    for (size_t Begin = 0; Begin < Env.size();)
    {
        #if defined(_WIN32)
        // Quotes are removed, a separator between quotes is part of the directory (e.g. a directory with ';', quoted in PATH), as with cmd
        path Directory;
        for (auto InQuotes = false; Begin < Env.size() && (InQuotes || Env[Begin] != Separator); Begin++)
        {
            if (Env[Begin] == L'"')
                InQuotes = !InQuotes;
            else
                Directory += Env[Begin];
        }
        Begin++;
        if (!((Directory.size() >= 3 && Directory[1] == L':' && (Directory[2] == L'\\' || Directory[2] == L'/')) || (Directory.size() >= 2 && Directory[0] == L'\\' && Directory[1] == L'\\')))
            continue;
        while (!Directory.empty() && (Directory.back() == L'\\' || Directory.back() == L'/'))
            Directory.pop_back();
        if (Directory.empty())
            continue; // Only separators (e.g. "\\")
        #else
        auto End = Env.find(Separator, Begin);
        if (End == path::npos)
            End = Env.size();
        auto Directory = Env.substr(Begin, End - Begin);
        Begin = End + 1;
        if (Directory.empty() || Directory.front() != '/')
            continue;
        while (Directory.size() > 1 && Directory.back() == '/')
            Directory.pop_back();
        if (Directory == "/")
            Directory.clear(); // Root directory
        #endif
        Directories.push_back(Directory);
    }

    return Directories;
}

//---------------------------------------------------------------------------
// Path of the binary if it is an executable file, as a string usable in a command line
static bool Binary_Path(const path& Directory, const char* Name, string& Result)
{
    #if defined(_WIN32)
    auto Path = Directory + L'\\' + wstring(Name, Name + strlen(Name)) + L".exe";
    auto Attributes = GetFileAttributesW(Path.c_str());
    if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;

    // Command lines are in the ANSI code page, the path is ignored if it can not be represented in it
    // UTF-8 code page (activeCodePage of the manifest): any path, WC_NO_BEST_FIT_CHARS and UsedDefaultChar are invalid with UTF-8
    auto IsUTF8 = GetACP() == CP_UTF8;
    DWORD Flags = IsUTF8 ? 0 : WC_NO_BEST_FIT_CHARS;
    BOOL UsedDefaultChar = FALSE;
    auto Size = WideCharToMultiByte(CP_ACP, Flags, Path.c_str(), (int)Path.size(), nullptr, 0, nullptr, IsUTF8 ? nullptr : &UsedDefaultChar);
    if (!Size || UsedDefaultChar)
        return false;
    Result.assign(Size, '\0');
    WideCharToMultiByte(CP_ACP, Flags, Path.c_str(), (int)Path.size(), &Result[0], Size, nullptr, nullptr);
    #else
    auto Path = Directory + '/' + Name;
    struct stat Stat;
    if (stat(Path.c_str(), &Stat) || !S_ISREG(Stat.st_mode) || access(Path.c_str(), X_OK))
        return false;
    Result = Path;
    #endif
    return true;
}

//---------------------------------------------------------------------------
string FFmpeg_Binary()
{
    string Result;

    // ffmpeg-ma (FFmpeg build of MediaArea, with -ma suffix) next to the executable then in PATH,
    // then ffmpeg next to the executable (ffmpeg in PATH is found by the system, except on Windows if its directory has ';')
    auto Directories = Package_Directories();
    auto Package_Count = Directories.size();
    for (auto& Directory : Path_Directories())
        Directories.push_back(move(Directory));
    for (const auto& Directory : Directories)
        if (Binary_Path(Directory, "ffmpeg-ma", Result))
            return Result;
    for (size_t i = 0; i < Package_Count; i++)
        if (Binary_Path(Directories[i], "ffmpeg", Result))
            return Result;

    #if defined(_WIN32)
    // ffmpeg run by cmd from its name: a directory with ';' breaks the search of the libraries of the binary, so its path is provided in this case, for the short path (8.3)
    // Same search as cmd: current directory (except if NoDefaultCurrentDirectoryInExePath is set) then PATH, with the extensions in PATHEXT order in each directory
    vector<path> Cmd_Directories;
    if (NeedCurrentDirectoryForExePathW(L"ffmpeg"))
    {
        auto Size = GetCurrentDirectoryW(0, nullptr);
        path Directory(Size, L'\0');
        if (Size && (Size = GetCurrentDirectoryW(Size, &Directory[0])) && Size < Directory.size())
        {
            Directory.resize(Size);
            while (!Directory.empty() && (Directory.back() == L'\\' || Directory.back() == L'/'))
                Directory.pop_back(); // Root directory
            Cmd_Directories.push_back(Directory);
        }
    }
    Cmd_Directories.insert(Cmd_Directories.end(), Directories.begin() + Package_Count, Directories.end());
    while (!Cmd_Directories.empty() && Cmd_Directories.back().find(L';') == path::npos)
        Cmd_Directories.pop_back(); // Only directories up to the last one with ';' are useful
    wstring Extensions(L".COM;.EXE;.BAT;.CMD"); // Default of cmd if PATHEXT is not set
    if (auto Size = GetEnvironmentVariableW(L"PATHEXT", nullptr, 0))
    {
        wstring Value(Size, L'\0');
        if ((Size = GetEnvironmentVariableW(L"PATHEXT", &Value[0], Size)) && Size < Value.size())
            Extensions = Value.substr(0, Size);
    }
    for (const auto& Directory : Cmd_Directories)
        for (size_t Begin = 0; Begin < Extensions.size();)
        {
            auto End = Extensions.find(L';', Begin);
            if (End == path::npos)
                End = Extensions.size();
            auto Extension = Extensions.substr(Begin, End - Begin);
            Begin = End + 1;
            if (Extension.empty())
                continue;
            auto Attributes = GetFileAttributesW((Directory + L"\\ffmpeg" + Extension).c_str());
            if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            if (Directory.find(L';') != path::npos && !_wcsicmp(Extension.c_str(), L".exe") && Binary_Path(Directory, "ffmpeg", Result))
                return Result;
            return string(); // Found by cmd, run from its name
        }
    #endif

    return string();
}

//---------------------------------------------------------------------------
static string Library_Path_Provided; // libavcodec provided by the user, used instead of the search

//---------------------------------------------------------------------------
bool FFmpeg_Library_SetPath(const string& FileName)
{
    // File name of libavcodec, any version (an incompatible version is rejected when loaded)
    #if defined(_WIN32)
    auto Separator = FileName.find_last_of("\\/");
    #else
    auto Separator = FileName.rfind('/');
    #endif
    auto Name = FileName.substr(Separator == string::npos ? 0 : (Separator + 1));
    #if defined(_WIN32)
    for (auto& Char : Name)
        if (Char >= 'A' && Char <= 'Z')
            Char += 'a' - 'A';
    auto IsLibrary = !Name.compare(0, 7, "avcodec") && Name.size() > 11 && !Name.compare(Name.size() - 4, 4, ".dll");
    #elif defined(__APPLE__)
    auto IsLibrary = !Name.compare(0, 10, "libavcodec") && Name.size() > 16 && !Name.compare(Name.size() - 6, 6, ".dylib");
    #else
    auto IsLibrary = !Name.compare(0, 10, "libavcodec") && Name.find(".so", 10) != string::npos;
    #endif
    if (!IsLibrary)
        return false;
    Library_Path_Provided = FileName;
    return true;
}

#ifdef RAWCOOKED_FFMPEG
//***************************************************************************
// Functions
//***************************************************************************

//---------------------------------------------------------------------------
namespace ffmpeg
{
    #ifdef RAWCOOKED_FFMPEG_DYNAMIC
        #define FFMPEG_FUNCTION_DEFINE(_LIBRARY, _NAME) decltype(&::_NAME) _NAME = nullptr;
    #else
        #define FFMPEG_FUNCTION_DEFINE(_LIBRARY, _NAME) decltype(&::_NAME) _NAME = &::_NAME;
    #endif
    FFMPEG_FUNCTIONS(FFMPEG_FUNCTION_DEFINE)
    #undef FFMPEG_FUNCTION_DEFINE
}

//***************************************************************************
// Load
//***************************************************************************

#ifdef RAWCOOKED_FFMPEG_DYNAMIC
//---------------------------------------------------------------------------
// Library file names, with the major version of the headers (same ABI)
enum library_id
{
    Library_avutil,
    Library_avcodec,
    Library_Max
};
#if defined(_WIN32)
static const char* const Library_Names[Library_Max] = { "avutil-" AV_STRINGIFY(LIBAVUTIL_VERSION_MAJOR) ".dll", "avcodec-" AV_STRINGIFY(LIBAVCODEC_VERSION_MAJOR) ".dll" };
static const char* const Library_Locations = "the directory of the executable, in its ffmpeg, ffmpeg\\lib or ffmpeg\\bin subdirectory or in PATH";
typedef HMODULE library;
#define FFMPEG_SYMBOL(_LIBRARY, _NAME) GetProcAddress(_LIBRARY, _NAME)
#else
#if defined(__APPLE__)
#define LIBRARY_NAME(_NAME, _SUFFIX, _MAJOR) "lib" _NAME _SUFFIX "." AV_STRINGIFY(_MAJOR) ".dylib"
static const char* const Library_Locations = "the directory of the executable, in its ffmpeg, ffmpeg/lib or ffmpeg/bin subdirectory, in /opt/homebrew/lib, /usr/local/lib or /opt/local/lib";
#else
#define LIBRARY_NAME(_NAME, _SUFFIX, _MAJOR) "lib" _NAME _SUFFIX ".so." AV_STRINGIFY(_MAJOR)
static const char* const Library_Locations = "the directory of the executable, in its ffmpeg, ffmpeg/lib or ffmpeg/bin subdirectory or in the library paths of the system";
#endif
static const char* const Library_Names[Library_Max] = { LIBRARY_NAME("avutil", "", LIBAVUTIL_VERSION_MAJOR), LIBRARY_NAME("avcodec", "", LIBAVCODEC_VERSION_MAJOR) };
static const char* const Library_Names_MA[Library_Max] = { LIBRARY_NAME("avutil", "-ma", LIBAVUTIL_VERSION_MAJOR), LIBRARY_NAME("avcodec", "-ma", LIBAVCODEC_VERSION_MAJOR) }; // ffmpeg-ma package (FFmpeg build of MediaArea, with -ma suffix)
#undef LIBRARY_NAME
typedef void* library;
#define FFMPEG_SYMBOL(_LIBRARY, _NAME) dlsym(_LIBRARY, _NAME)
#endif

//---------------------------------------------------------------------------
#if defined(_WIN32)
static string Path_ToString(const wstring& Path)
{
    auto Size = WideCharToMultiByte(CP_UTF8, 0, Path.c_str(), (int)Path.size(), nullptr, 0, nullptr, nullptr);
    string Result(Size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, Path.c_str(), (int)Path.size(), &Result[0], Size, nullptr, nullptr);
    return Result;
}
#else
static const string& Path_ToString(const string& Path)
{
    return Path;
}
#endif

//---------------------------------------------------------------------------
#if defined(_WIN32)
// Directories where the libraries are searched, the current directory is not used
static vector<path> Library_Directories()
{
    // FFmpeg package next to the executable, then absolute directories in PATH
    auto Directories = Package_Directories();
    for (auto& Directory : Path_Directories())
        Directories.push_back(move(Directory));
    return Directories;
}
#else
// Paths of libavcodec, in priority order, the current directory is not used:
// libraries of the ffmpeg-ma package, then other FFmpeg libraries, each in the directory of the executable
// and its ffmpeg, ffmpeg/lib and ffmpeg/bin subdirectories (FFmpeg package next to the executable) then in the system
// A file name without directory means the default search of the system
static vector<path> Library_Paths()
{
    vector<path> Paths;

    // ffmpeg-ma package, then other FFmpeg libraries, next to the executable then in the system
    auto Directories = Package_Directories();
    for (const auto& Names : { Library_Names_MA, Library_Names })
    {
        for (const auto& Directory : Directories)
            Paths.push_back(Directory + '/' + Names[Library_avcodec]);
        #if defined(__APPLE__)
        // Usual locations (Homebrew Apple silicon, ffmpeg-ma package and Homebrew Intel, MacPorts)
        for (const auto& Directory : { "/opt/homebrew/lib", "/usr/local/lib", "/opt/local/lib" })
            Paths.push_back(string(Directory) + '/' + Names[Library_avcodec]);
        #else
        Paths.push_back(Names[Library_avcodec]);
        #endif
    }

    return Paths;
}
#endif

//---------------------------------------------------------------------------
static void Library_Functions_Clear()
{
    #define FFMPEG_FUNCTION_CLEAR(_LIBRARY, _NAME) ffmpeg::_NAME = nullptr;
    FFMPEG_FUNCTIONS(FFMPEG_FUNCTION_CLEAR)
    #undef FFMPEG_FUNCTION_CLEAR
}

//---------------------------------------------------------------------------
static bool Library_Functions(library Libraries[Library_Max], const path& Path, string& Error)
{
    const char* Missing = nullptr;
    #define FFMPEG_FUNCTION_LOAD(_LIBRARY, _NAME) \
        if (!(ffmpeg::_NAME = reinterpret_cast<decltype(ffmpeg::_NAME)>(FFMPEG_SYMBOL(Libraries[Library_##_LIBRARY], #_NAME)))) \
            Missing = #_NAME;
    FFMPEG_FUNCTIONS(FFMPEG_FUNCTION_LOAD)
    #undef FFMPEG_FUNCTION_LOAD
    if (Missing)
        Error = "FFmpeg library " + Path_ToString(Path) + " has no function " + Missing;
    else if ((ffmpeg::avutil_version() >> 16) != LIBAVUTIL_VERSION_MAJOR || (ffmpeg::avcodec_version() >> 16) != LIBAVCODEC_VERSION_MAJOR)
        Error = "FFmpeg library " + Path_ToString(Path) + " has an incompatible version";
    else
        return true;
    Library_Functions_Clear();
    return false;
}

//---------------------------------------------------------------------------
static bool Library_Load(string& Error)
{
    Error.clear();

    #if defined(_WIN32)
    wstring Names[Library_Max];
    for (size_t i = 0; i < Library_Max; i++)
        Names[i].assign(Library_Names[i], Library_Names[i] + strlen(Library_Names[i]));
    vector<path> Paths;
    if (!Library_Path_Provided.empty())
    {
        auto Size = MultiByteToWideChar(CP_ACP, 0, Library_Path_Provided.c_str(), (int)Library_Path_Provided.size(), nullptr, 0); // Command line is in the ANSI code page
        wstring Path(Size, L'\0');
        MultiByteToWideChar(CP_ACP, 0, Library_Path_Provided.c_str(), (int)Library_Path_Provided.size(), &Path[0], Size);
        Paths.push_back(Path);
    }
    else
        for (const auto& Directory : Library_Directories())
            Paths.push_back(Directory + L'\\' + Names[Library_avcodec]);
    DWORD ErrorMode;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &ErrorMode); // No message box from the system if a library is invalid
    auto Loaded = false;
    for (const auto& Path : Paths)
    {
        if (GetFileAttributesW(Path.c_str()) == INVALID_FILE_ATTRIBUTES)
            continue;
        library Libraries[Library_Max];
        auto Path_Load = Path;
        if (Path.find(L';') != wstring::npos)
        {
            // A directory with ';' breaks the search of the dependencies, the short path (8.3) is used if available
            auto Size = GetShortPathNameW(Path.c_str(), nullptr, 0);
            wstring Path_Short(Size, L'\0');
            if (Size)
                Size = GetShortPathNameW(Path.c_str(), &Path_Short[0], Size);
            if (Size && Size < Path_Short.size())
            {
                Path_Short.resize(Size);
                if (Path_Short.find(L';') == wstring::npos)
                    Path_Load = Path_Short;
            }
        }
        Libraries[Library_avcodec] = LoadLibraryExW(Path_Load.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS); // Dependencies are searched in the directory of the library, of the executable and of the system, not in the current directory
        if (!Libraries[Library_avcodec])
        {
            string Reason;
            switch (auto Code = GetLastError())
            {
                case ERROR_MOD_NOT_FOUND: Reason = "a library it depends on is not found in the same directory"; break;
                case ERROR_PROC_NOT_FOUND: Reason = "a library it depends on is incompatible"; break;
                case ERROR_BAD_EXE_FORMAT: Reason = "not a library for this platform"; break;
                default: Reason = "error " + to_string(Code);
            }
            Error = "FFmpeg library " + Path_ToString(Path) + " can not be loaded, " + Reason;
            continue;
        }
        Libraries[Library_avutil] = GetModuleHandleW(Names[Library_avutil].c_str()); // Loaded as a dependency of libavcodec
        if (!Libraries[Library_avutil])
            Error = "FFmpeg library " + Path_ToString(Path) + " does not use " + Library_Names[Library_avutil];
        else if (Library_Functions(Libraries, Path, Error))
        {
            Loaded = true;
            break;
        }
        FreeLibrary(Libraries[Library_avcodec]);
    }
    SetThreadErrorMode(ErrorMode, nullptr);
    if (Loaded)
        return true;
    #else
    auto Paths = Library_Path_Provided.empty() ? Library_Paths() : vector<path>{ Library_Path_Provided };
    for (const auto& Path : Paths)
    {
        auto HasDirectory = Path.find('/') != string::npos;
        if (HasDirectory && access(Path.c_str(), F_OK))
            continue;
        library Libraries[Library_Max];
        Libraries[Library_avcodec] = dlopen(Path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!Libraries[Library_avcodec])
        {
            auto Reason = dlerror();
            if (HasDirectory)
                Error = "FFmpeg library " + Path + " can not be loaded, " + (Reason ? Reason : "unknown error");
            continue;
        }
        Libraries[Library_avutil] = Libraries[Library_avcodec]; // Symbols of libavutil are found in the dependencies of libavcodec
        if (Library_Functions(Libraries, Path, Error))
            return true;
        dlclose(Libraries[Library_avcodec]);
    }
    #endif

    if (Error.empty() && !Library_Path_Provided.empty())
        Error = "FFmpeg library " + Library_Path_Provided + " is not found";
    if (Error.empty())
    {
        Error = string("FFmpeg libraries ") + Library_Names[Library_avcodec] + " and " + Library_Names[Library_avutil];
        #if !defined(_WIN32)
        Error += string(" (or ") + Library_Names_MA[Library_avcodec] + " and " + Library_Names_MA[Library_avutil] + " of ffmpeg-ma)";
        #endif
        Error += string(" are not found in ") + Library_Locations;
    }
    return false;
}
#else //RAWCOOKED_FFMPEG_DYNAMIC
//---------------------------------------------------------------------------
static bool Library_Load(string& Error)
{
    if (!Library_Path_Provided.empty())
    {
        Error = "FFmpeg libraries are linked in this build, FFmpeg library " + Library_Path_Provided + " can not be used";
        return false;
    }
    return true; // Linked
}
#endif //RAWCOOKED_FFMPEG_DYNAMIC

//---------------------------------------------------------------------------
static mutex Load_Mutex;
static bool Load_IsDone = false;
static bool Load_Result = false;
static string Load_Error;

//---------------------------------------------------------------------------
bool FFmpeg_Library_Load(string* Error)
{
    lock_guard<mutex> Lock(Load_Mutex);
    if (!Load_IsDone) // Once, thread safe
    {
        TRACE_SCOPE("FFmpeg load");
        Load_Result = Library_Load(Load_Error);
        Load_IsDone = true;
    }
    if (!Load_Result && Error)
        *Error = Load_Error;
    return Load_Result;
}

//---------------------------------------------------------------------------
static void Vulkan_Detect_Reset();

//---------------------------------------------------------------------------
void FFmpeg_Library_Reset()
{
    {
        lock_guard<mutex> Lock(Load_Mutex);
        Library_Path_Provided.clear();
        Load_IsDone = Load_Result; // A failed load is not kept, loaded libraries can not be replaced
    }
    Vulkan_Detect_Reset(); // A failed detection of the Vulkan devices is not kept either
}

//***************************************************************************
// Log
//***************************************************************************

//---------------------------------------------------------------------------
// FFmpeg log when it is quiet: nothing is shown, the last message with the error level of each thread is kept for our own messages
// (a message may be sent in several parts, the last part ends with a new line)
static thread_local string Log_Error;
static void Log_Callback(void*, int Level, const char* Format, va_list Args)
{
    if (Level > AV_LOG_ERROR || !Format)
        return;
    char Buffer[1024];
    auto Size = vsnprintf(Buffer, sizeof(Buffer), Format, Args);
    if (Size <= 0)
        return;
    if ((size_t)Size >= sizeof(Buffer))
        Size = (int)sizeof(Buffer) - 1;
    if (!Log_Error.empty() && Log_Error.back() == '\n')
        Log_Error.clear();
    Log_Error.append(Buffer, (size_t)Size);
}

//---------------------------------------------------------------------------
void FFmpeg_Library_LogClear()
{
    Log_Error.clear();
}

//---------------------------------------------------------------------------
string FFmpeg_Library_LogError()
{
    string Result;
    Result.swap(Log_Error);
    while (!Result.empty() && (Result.back() == '\n' || Result.back() == '\r' || Result.back() == ' ' || Result.back() == '.' || Result.back() == '!'))
        Result.pop_back();
    return Result;
}

//***************************************************************************
// Vulkan
//***************************************************************************

//---------------------------------------------------------------------------
// Begin of AVVulkanDeviceContext (libavutil/hwcontext_vulkan.h) and of VkPhysicalDeviceProperties (Vulkan 1.0 ABI, frozen), so Vulkan headers are not needed
#if defined(_WIN32)
    #define VULKAN_CALL __stdcall
#else
    #define VULKAN_CALL
#endif
typedef void (VULKAN_CALL* vulkan_void_function)();
typedef vulkan_void_function (VULKAN_CALL* vulkan_get_instance_proc_addr)(void* Instance, const char* Name);
typedef void (VULKAN_CALL* vulkan_get_physical_device_properties)(void* PhysicalDevice, void* Properties);
typedef int32_t (VULKAN_CALL* vulkan_enumerate_device_extension_properties)(void* PhysicalDevice, const char* LayerName, uint32_t* Count, void* Properties);
typedef int32_t (VULKAN_CALL* vulkan_enumerate_physical_devices)(void* Instance, uint32_t* Count, void** PhysicalDevices);
struct vulkan_device_context
{
    const void*                     alloc;
    vulkan_get_instance_proc_addr   get_proc_addr;
    void*                           inst;
    void*                           phys_dev;
};
struct vulkan_physical_device_properties
{
    uint32_t                        apiVersion;
    uint32_t                        driverVersion;
    uint32_t                        vendorID;
    uint32_t                        deviceID;
    uint32_t                        deviceType;
    char                            deviceName[256];
    uint64_t                        Others[128]; // pipelineCacheUUID, limits, sparseProperties (548 bytes)
};
static const uint32_t Vulkan_PhysicalDeviceType_DiscreteGpu = 2; // VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
static const uint32_t Vulkan_PhysicalDeviceType_Cpu = 4; // VK_PHYSICAL_DEVICE_TYPE_CPU
struct vulkan_physical_device_properties2 // Vulkan 1.1
{
    uint32_t                        sType;
    void*                           pNext;
    vulkan_physical_device_properties properties;
};
static const uint32_t Vulkan_StructureType_PhysicalDeviceProperties2 = 1000059001; // VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2
struct vulkan_physical_device_shader_sm_builtins_properties // VK_NV_shader_sm_builtins
{
    uint32_t                        sType;
    void*                           pNext;
    uint32_t                        shaderSMCount;
    uint32_t                        shaderWarpsPerSM;
};
static const uint32_t Vulkan_StructureType_PhysicalDeviceShaderSMBuiltinsProperties = 1000154001; // VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SM_BUILTINS_PROPERTIES_NV
struct vulkan_extension_properties
{
    char                            extensionName[256];
    uint32_t                        specVersion;
};

//---------------------------------------------------------------------------
// Count of streaming multiprocessors of an NVIDIA GPU, 0 if unknown
static uint32_t Vulkan_SMCount(const vulkan_device_context* Vulkan)
{
    auto EnumerateDeviceExtensionProperties = (vulkan_enumerate_device_extension_properties)Vulkan->get_proc_addr(Vulkan->inst, "vkEnumerateDeviceExtensionProperties");
    auto GetPhysicalDeviceProperties2 = (vulkan_get_physical_device_properties)Vulkan->get_proc_addr(Vulkan->inst, "vkGetPhysicalDeviceProperties2");
    uint32_t Count = 0;
    if (!EnumerateDeviceExtensionProperties || !GetPhysicalDeviceProperties2 || EnumerateDeviceExtensionProperties(Vulkan->phys_dev, nullptr, &Count, nullptr) < 0)
        return 0;
    vector<vulkan_extension_properties> Extensions(Count);
    if (!Count || EnumerateDeviceExtensionProperties(Vulkan->phys_dev, nullptr, &Count, Extensions.data()) < 0)
        return 0;
    for (uint32_t i = 0; i < Count; i++)
        if (!strcmp(Extensions[i].extensionName, "VK_NV_shader_sm_builtins"))
        {
            vulkan_physical_device_shader_sm_builtins_properties SM = { Vulkan_StructureType_PhysicalDeviceShaderSMBuiltinsProperties, nullptr, 0, 0 };
            vulkan_physical_device_properties2 Properties = { Vulkan_StructureType_PhysicalDeviceProperties2, &SM, {} };
            GetPhysicalDeviceProperties2(Vulkan->phys_dev, &Properties);
            return SM.shaderSMCount;
        }
    return 0;
}

//---------------------------------------------------------------------------
// Vulkan device is a GPU, not a CPU implementation (e.g. lavapipe), and its name
static bool Vulkan_IsGPU(AVBufferRef* Device, string& Name)
{
    auto Vulkan = (const vulkan_device_context*)((AVHWDeviceContext*)Device->data)->hwctx;
    auto GetPhysicalDeviceProperties = Vulkan->get_proc_addr ? (vulkan_get_physical_device_properties)Vulkan->get_proc_addr(Vulkan->inst, "vkGetPhysicalDeviceProperties") : nullptr;
    if (!GetPhysicalDeviceProperties)
        return false;
    vulkan_physical_device_properties Properties;
    GetPhysicalDeviceProperties(Vulkan->phys_dev, &Properties);
    Name.assign(Properties.deviceName, strnlen(Properties.deviceName, sizeof(Properties.deviceName)));
    return Properties.deviceType != Vulkan_PhysicalDeviceType_Cpu;
}

//---------------------------------------------------------------------------
static atomic<AVBufferRef*> Vulkan_Device(nullptr); // Default device created by Vulkan_Detect(), until a decoder uses it

//---------------------------------------------------------------------------
// Vulkan device of FFmpeg (Index: index of the device in the list of devices, 0 for the default device), with imports of host memory for the downloads of decoded frames (no copy from an intermediate buffer):
// FFmpeg avoids them by default with the NVIDIA driver as they are slow in some environments, but with frames reused by the decoder they are faster
// (measured with NVIDIA RTX 3050 on Windows, 6464x4852 RGB 16-bit: GPU time per frame 266 ms instead of 284 ms, no CPU copy)
// Error: set if the creation fails, to the message of FFmpeg if its log is quiet, else to its error code
static AVBufferRef* Vulkan_Device_Create(size_t Index, string* Error = nullptr)
{
    TRACE_SCOPE("Vulkan device creation");
    AVBufferRef* Device = nullptr;
    AVDictionary* Options = nullptr;
    ffmpeg::av_dict_set(&Options, "avoid_host_import", "0", 0);
    auto Index_String = to_string(Index);
    FFmpeg_Library_LogClear();
    auto Result = ffmpeg::av_hwdevice_ctx_create(&Device, AV_HWDEVICE_TYPE_VULKAN, Index ? Index_String.c_str() : nullptr, Options, 0);
    if (Result < 0)
    {
        Device = nullptr;
        if (Error)
        {
            *Error = FFmpeg_Library_LogError();
            if (Error->empty())
                *Error = "FFmpeg error " + to_string(Result);
        }
    }
    ffmpeg::av_dict_free(&Options);
    return Device;
}

//---------------------------------------------------------------------------
struct vulkan_device_info
{
    string                          Name;
    uint32_t                        Type; // VkPhysicalDeviceType
};

//---------------------------------------------------------------------------
static vulkan_device_info Vulkan_Info(vulkan_get_physical_device_properties GetPhysicalDeviceProperties, void* PhysicalDevice)
{
    vulkan_physical_device_properties Properties;
    GetPhysicalDeviceProperties(PhysicalDevice, &Properties);
    return { string(Properties.deviceName, strnlen(Properties.deviceName, sizeof(Properties.deviceName))), Properties.deviceType };
}

//---------------------------------------------------------------------------
// Vulkan devices, in the order of their index for FFmpeg, listed with the instance of the default device, this device is kept for the decoder (device creation is long)
// Empty if the default device can not be created (Error is then set), or if it can not be queried (Error and Final are then set, another try would not change that)
static vector<vulkan_device_info> Vulkan_Detect_Once(string& Error, bool& Final)
{
    vector<vulkan_device_info> Result;

    // Default device, same as the one created by the decoder
    auto Device = Vulkan_Device_Create(0, &Error);
    if (!Device)
        return Result;
    Error.clear();
    Vulkan_Device = Device;
    auto Vulkan = (const vulkan_device_context*)((AVHWDeviceContext*)Device->data)->hwctx;
    auto GetPhysicalDeviceProperties = Vulkan->get_proc_addr ? (vulkan_get_physical_device_properties)Vulkan->get_proc_addr(Vulkan->inst, "vkGetPhysicalDeviceProperties") : nullptr;
    if (!GetPhysicalDeviceProperties)
    {
        Error = "Vulkan functions not found";
        Final = true;
        return Result;
    }

    // All devices
    auto EnumeratePhysicalDevices = (vulkan_enumerate_physical_devices)Vulkan->get_proc_addr(Vulkan->inst, "vkEnumeratePhysicalDevices");
    uint32_t Count = 0;
    if (EnumeratePhysicalDevices && EnumeratePhysicalDevices(Vulkan->inst, &Count, nullptr) >= 0 && Count)
    {
        vector<void*> PhysicalDevices(Count);
        if (EnumeratePhysicalDevices(Vulkan->inst, &Count, PhysicalDevices.data()) >= 0)
            for (uint32_t i = 0; i < Count; i++)
                Result.push_back(Vulkan_Info(GetPhysicalDeviceProperties, PhysicalDevices[i]));
    }
    if (Result.empty())
        Result.push_back(Vulkan_Info(GetPhysicalDeviceProperties, Vulkan->phys_dev)); // Default device only
    return Result;
}

//---------------------------------------------------------------------------
// Detected Vulkan devices, never modified once there is a device
// A failed detection is not kept (the default device may be available later, e.g. the driver was busy), it is done again by the next calls, up to a count of tries per run (a failing creation may be long)
static mutex Vulkan_Detect_Mutex;
static vector<vulkan_device_info>& Vulkan_Devices = *new vector<vulkan_device_info>; // Not destroyed, used until the end
static string& Vulkan_Detect_Error = *new string; // Of the last failed detection
static size_t Vulkan_Detect_Tries = 0;
static const size_t Vulkan_Detect_Tries_Max = 4;

//---------------------------------------------------------------------------
static void Vulkan_Detect_Reset()
{
    lock_guard<mutex> Lock(Vulkan_Detect_Mutex);
    Vulkan_Detect_Tries = 0;
}

//---------------------------------------------------------------------------
// Vulkan devices (empty if Vulkan is not available), detected if not already done
// Wait: all the remaining tries are done now if the detection fails, with a wait before each of them
static const vector<vulkan_device_info>& Vulkan_Detect(bool Wait = false)
{
    static const vector<vulkan_device_info> None;
    if (!FFmpeg_Library_Load())
        return None; // Not kept, the libraries may be loaded later (see FFmpeg_Library_Reset())
    lock_guard<mutex> Lock(Vulkan_Detect_Mutex);
    for (;;)
    {
        if (!Vulkan_Devices.empty())
            return Vulkan_Devices;
        if (Vulkan_Detect_Tries >= Vulkan_Detect_Tries_Max)
            return None;
        if (Wait && Vulkan_Detect_Tries)
            this_thread::sleep_for(chrono::milliseconds(125 << Vulkan_Detect_Tries));
        Vulkan_Detect_Tries++;
        auto Final = false;
        Vulkan_Devices = Vulkan_Detect_Once(Vulkan_Detect_Error, Final);
        if (Final)
            Vulkan_Detect_Tries = Vulkan_Detect_Tries_Max;
        if (!Wait && Vulkan_Devices.empty())
            return None;
    }
}

//---------------------------------------------------------------------------
string FFmpeg_Library_VulkanNoGPU()
{
    string Error;
    if (!FFmpeg_Library_Load(&Error))
        return "FFmpeg libraries not available: " + Error;
    lock_guard<mutex> Lock(Vulkan_Detect_Mutex);
    string Result = "Vulkan device not available";
    if (Vulkan_Devices.empty())
        return Vulkan_Detect_Error.empty() ? Result : (Result + ": " + Vulkan_Detect_Error);
    Result = "no GPU in the Vulkan devices: ";
    for (const auto& Device : Vulkan_Devices)
        Result += (&Device == &Vulkan_Devices.front() ? "" : ", ") + (Device.Name.empty() ? string("unknown device") : Device.Name);
    return Result;
}

//---------------------------------------------------------------------------
vector<size_t> FFmpeg_Library_Vulkan(bool AllowCPU)
{
    if (!FFmpeg_Library_Load())
        return vector<size_t>(); // Nothing is done once without the libraries, they may be loaded later (see FFmpeg_Library_Reset())
    static const bool Quiet = [] // Once, before the detection
    {
        ffmpeg::av_log_set_level(AV_LOG_QUIET); // No message if Vulkan is not available, or if the decoding fails later (the caller falls back to our decoder)
        ffmpeg::av_log_set_callback(Log_Callback); // Errors are kept for our messages
        return true;
    }();
    (void)Quiet;

    // All discrete GPUs, else the first GPU (e.g. an integrated GPU, sharing the memory and the power with the CPU), else the default device if a CPU implementation is allowed
    const auto& Devices = Vulkan_Detect(AllowCPU);
    vector<size_t> Result;
    for (size_t i = 0; i < Devices.size(); i++)
        if (Devices[i].Type == Vulkan_PhysicalDeviceType_DiscreteGpu)
            Result.push_back(i);
    for (size_t i = 0; Result.empty() && i < Devices.size(); i++)
        if (Devices[i].Type != Vulkan_PhysicalDeviceType_Cpu)
            Result.push_back(i);
    if (Result.empty() && !Devices.empty() && AllowCPU)
        Result.push_back(0);
    if (Result.empty() || Result[0])
        if (auto Device = Vulkan_Device.exchange(nullptr))
            ffmpeg::av_buffer_unref(&Device); // Not used
    return Result;
}

//---------------------------------------------------------------------------
string FFmpeg_Library_VulkanName(bool* IsGPU)
{
    const auto& Devices = Vulkan_Detect();
    if (IsGPU)
        *IsGPU = !Devices.empty() && Devices[0].Type != Vulkan_PhysicalDeviceType_Cpu;
    return Devices.empty() ? string() : Devices[0].Name;
}

//---------------------------------------------------------------------------
// Vulkan devices on which no frame could be decoded, with their index, never released (see FFmpeg_Library_VulkanKeep()) and reused by the next decoders on the same device
static mutex Vulkan_Kept_Mutex;
static vector<pair<size_t, AVBufferRef*>>& Vulkan_Kept = *new vector<pair<size_t, AVBufferRef*>>; // Not destroyed, the devices stay referenced until the end

//---------------------------------------------------------------------------
AVBufferRef* FFmpeg_Library_VulkanDevice(size_t Index)
{
    {
        lock_guard<mutex> Lock(Vulkan_Kept_Mutex);
        for (const auto& Kept : Vulkan_Kept)
            if (Kept.first == Index)
                return ffmpeg::av_buffer_ref(Kept.second);
    }
    if (!Index)
        if (auto Device = Vulkan_Device.exchange(nullptr))
            return Device;
    return Vulkan_Device_Create(Index);
}

//---------------------------------------------------------------------------
void FFmpeg_Library_VulkanKeep(size_t Index, AVBufferRef* Device)
{
    if (!Device)
        return;
    lock_guard<mutex> Lock(Vulkan_Kept_Mutex);
    for (const auto& Kept : Vulkan_Kept)
        if (Kept.second->data == Device->data)
        {
            ffmpeg::av_buffer_unref(&Device); // Already kept, the device is not released
            return;
        }
    Vulkan_Kept.emplace_back(Index, Device);
}

//---------------------------------------------------------------------------
bool FFmpeg_Library_VulkanIsGPU(AVBufferRef* Device, uint32_t* SMCount, string* Name)
{
    string Name_;
    auto IsGPU = Vulkan_IsGPU(Device, Name_);
    if (SMCount)
        *SMCount = IsGPU ? Vulkan_SMCount((const vulkan_device_context*)((AVHWDeviceContext*)Device->data)->hwctx) : 0;
    if (Name)
        *Name = Name_;
    return IsGPU;
}

#endif //RAWCOOKED_FFMPEG

//---------------------------------------------------------------------------
static atomic<size_t> Vulkan_Missing((size_t)-1);
static mutex Vulkan_SetupFailed_Mutex;
static bool Vulkan_SetupFailed = false;
static string Vulkan_SetupFailed_Name;
static bool Vulkan_SetupFailed_IsGPU = true;
static bool Vulkan_SetupFailed_Unsupported = false;

//---------------------------------------------------------------------------
void FFmpeg_Library_SetVulkanMissing(size_t Device)
{
    if (Device == (size_t)-1)
    {
        lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
        Vulkan_SetupFailed = false; // Reason of a previous run in the same process
    }
    Vulkan_Missing = Device;
}

//---------------------------------------------------------------------------
size_t FFmpeg_Library_VulkanMissing()
{
    return Vulkan_Missing;
}

//---------------------------------------------------------------------------
void FFmpeg_Library_SetVulkanSetupFailed(size_t Device, const string& Name, bool IsGPU, bool Unsupported)
{
    {
        lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
        if (Vulkan_Missing != (size_t)-1)
            return; // First reason only
        Vulkan_SetupFailed = true;
        Vulkan_SetupFailed_Name = Name;
        Vulkan_SetupFailed_IsGPU = IsGPU;
        Vulkan_SetupFailed_Unsupported = Unsupported;
    }
    FFmpeg_Library_SetVulkanMissing(Device);
}

//---------------------------------------------------------------------------
bool FFmpeg_Library_VulkanSetupFailed(string& Name, bool& IsGPU, bool& Unsupported)
{
    lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
    if (!Vulkan_SetupFailed)
        return false;
    Name = Vulkan_SetupFailed_Name;
    IsGPU = Vulkan_SetupFailed_IsGPU;
    Unsupported = Vulkan_SetupFailed_Unsupported;
    return true;
}

//---------------------------------------------------------------------------
static bool Decode_Failed = false;
static ffmpeg_decode_failure Decode_Failed_Info;
static vector<ffmpeg_decode_failure> Decoders_Disabled;

//---------------------------------------------------------------------------
void FFmpeg_Library_SetDecodeFailed(const ffmpeg_decode_failure& Failure)
{
    {
        lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
        if (Vulkan_Missing != (size_t)-1)
            return; // First reason only
        Decode_Failed = true;
        Decode_Failed_Info = Failure;
    }
    FFmpeg_Library_SetVulkanMissing(Failure.Device);
}

//---------------------------------------------------------------------------
bool FFmpeg_Library_DecodeFailed(ffmpeg_decode_failure& Failure)
{
    lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
    if (!Decode_Failed)
        return false;
    Failure = Decode_Failed_Info;
    return true;
}

//---------------------------------------------------------------------------
string FFmpeg_Library_DecoderName(const ffmpeg_decode_failure& Failure)
{
    if (!Failure.Vulkan)
        return "the FFmpeg ffv1 decoder";
    return string(Failure.Other ? "the second" : "the") + " FFmpeg ffv1_vulkan decoder on " + (Failure.Name.empty() ? "the Vulkan device with index " + to_string(Failure.Device) : Failure.Name);
}

//---------------------------------------------------------------------------
void FFmpeg_Library_AddDecoderDisabled(const ffmpeg_decode_failure& Failure)
{
    lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
    Decoders_Disabled.push_back(Failure);
}

//---------------------------------------------------------------------------
vector<ffmpeg_decode_failure> FFmpeg_Library_DecodersDisabled()
{
    lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
    vector<ffmpeg_decode_failure> Result;
    Result.swap(Decoders_Disabled);
    return Result;
}

//---------------------------------------------------------------------------
void FFmpeg_Library_ResetVulkanIssues()
{
    lock_guard<mutex> Lock(Vulkan_SetupFailed_Mutex);
    Vulkan_Missing = (size_t)-1;
    Vulkan_SetupFailed = false;
    Vulkan_SetupFailed_Name.clear();
    Vulkan_SetupFailed_IsGPU = true;
    Vulkan_SetupFailed_Unsupported = false;
    Decode_Failed = false;
    Decode_Failed_Info = ffmpeg_decode_failure();
    Decoders_Disabled.clear();
}

#ifndef RAWCOOKED_FFMPEG

//---------------------------------------------------------------------------
bool FFmpeg_Library_Load(std::string* Error)
{
    if (Error)
        *Error = "FFmpeg is not supported in this build";
    return false;
}

//---------------------------------------------------------------------------
void FFmpeg_Library_Reset()
{
    Library_Path_Provided.clear();
}

//---------------------------------------------------------------------------
vector<size_t> FFmpeg_Library_Vulkan(bool)
{
    return vector<size_t>();
}

//---------------------------------------------------------------------------
string FFmpeg_Library_VulkanNoGPU()
{
    return "FFmpeg is not supported in this build";
}

//---------------------------------------------------------------------------
void FFmpeg_Library_LogClear()
{
}

//---------------------------------------------------------------------------
string FFmpeg_Library_LogError()
{
    return string();
}

//---------------------------------------------------------------------------
string FFmpeg_Library_VulkanName(bool* IsGPU)
{
    if (IsGPU)
        *IsGPU = false;
    return string();
}

#endif //RAWCOOKED_FFMPEG
