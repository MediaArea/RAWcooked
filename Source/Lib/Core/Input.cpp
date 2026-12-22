/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <thread>
#if defined(_WIN32) || defined(_WINDOWS)
    #include "windows.h"
    #include <io.h> // File existence
    #define access(FileName, Mode) _waccess_s(WideFileName(FileName).c_str(), Mode)
    #define stat _stat
    #define	S_ISDIR(m)	((m & 0170000) == 0040000)
#else
    #include <dirent.h>
    #include <fcntl.h>
    #include <glob.h>
    #include <unistd.h>
    #include <sys/stat.h>
    #include <sys/mman.h>
#endif
#include "Lib/Core/Input.h"
#include "Lib/Common/Common.h"
#include "Lib/Utils/FileIO/Input_Base.h"
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Errors

namespace fileinput_issue {

namespace undecodable
{

static const char* MessageText[] =
{
    "file (can not be open)",
    "file names (sequence names e.g. 09 and 9)",
    "file (can not be read)",
    "file (file system metadata can not be read)",
};

enum code : uint8_t
{
    FileCanNotBeOpen,
    FileNameSequence,
    FileCanNotBeRead,
    MetadataCanNotBeRead,
    Max
};

static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage);

} // undecodable

namespace unsupported
{

static const char* MessageText[] =
{
    "flavor (not same as the first file of the sequence)",
    "frame size (not same as the first file of the sequence)",
    "orientation (not same as the first file of the sequence)",
    "file names (gap in file names, rejected due to --no-accept-gaps)",
};

enum code : uint8_t
{
    Flavor,
    FrameSize,
    Orientation,
    FileMissing,
    Max
};

static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage);

} // unsupported

namespace incoherent
{

static const char* MessageText[] =
{
    "file names (gap in file names)",
    "A/V sync (durations are different)",
};

enum code : uint8_t
{
    FileMissing,
    Duration,
    Max
};

namespace unsupported { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // incoherent

const char** ErrorTexts[] =
{
    undecodable::MessageText,
    unsupported::MessageText,
    incoherent::MessageText,
    nullptr,
};

static_assert(error::type_Max == sizeof(ErrorTexts) / sizeof(const char**), IncoherencyMessage);

} // fileinput_issue

//---------------------------------------------------------------------------
bool IsDir(const char* Name)
{
    struct stat buffer;
    #if defined(_WIN32) || defined(_WINDOWS)
    int status = _wstat(WideFileName(Name).c_str(), &buffer);
    #else //defined(_WIN32) || defined(_WINDOWS)
    int status = stat(Name, &buffer);
    #endif //defined(_WIN32) || defined(_WINDOWS)
    return (status == 0 && S_ISDIR(buffer.st_mode));
}

//---------------------------------------------------------------------------
void DetectPathPos(const string &Name, size_t& Path_Pos)
{
    string FN(Name);
    string Path;
    string After;
    string Before;
    Path_Pos = FN.find_last_of("/\\");
    if (Path_Pos != (size_t)-1)
    {
        Path_Pos++;
        Path = FN.substr(0, Path_Pos);
        if (Path_Pos > 2)
        {
            size_t Path_Pos2 = FN.find_last_of("/\\", Path_Pos - 2);
            FN.erase(0, Path_Pos);

            if (Path_Pos2 != (size_t)-1)
                Path_Pos = Path_Pos2 + 1;
            else
                Path_Pos = 0;
        }
    }
    else
        Path_Pos = 0;
}

//---------------------------------------------------------------------------
// Natural order (e.g. 9 before 10): numbers are compared by value (any count of digits), a digit is before other characters,
// other characters are compared as unsigned bytes (same order on all platforms), and if all is same except leading zeros,
// the name with fewer leading zeros in the first number having a different count of leading zeros is before
int input::FileName_Compare(const string& Left, const string& Right)
{
    const auto IsDigit = [](char Char) { return Char >= '0' && Char <= '9'; };
    size_t l = 0;
    size_t r = 0;
    int Zeros = 0; // Order from the leading zeros of the first numbers having different counts of leading zeros
    while (l < Left.size() && r < Right.size())
    {
        const auto l_IsDigit = IsDigit(Left[l]);
        const auto r_IsDigit = IsDigit(Right[r]);
        if (l_IsDigit && r_IsDigit)
        {
            // Leading zeros
            const auto l_Zeros = l;
            const auto r_Zeros = r;
            while (l < Left.size() && Left[l] == '0')
                l++;
            while (r < Right.size() && Right[r] == '0')
                r++;
            if (!Zeros && l - l_Zeros != r - r_Zeros)
                Zeros = l - l_Zeros < r - r_Zeros ? -1 : 1;

            // Values, from the count of digits then from the digits
            const auto l_Begin = l;
            const auto r_Begin = r;
            while (l < Left.size() && IsDigit(Left[l]))
                l++;
            while (r < Right.size() && IsDigit(Right[r]))
                r++;
            if (l - l_Begin != r - r_Begin)
                return l - l_Begin < r - r_Begin ? -1 : 1;
            const auto Result = Left.compare(l_Begin, l - l_Begin, Right, r_Begin, r - r_Begin);
            if (Result)
                return Result < 0 ? -1 : 1;
            continue;
        }
        if (l_IsDigit != r_IsDigit)
            return l_IsDigit ? -1 : 1;
        const auto l_Char = (unsigned char)Left[l];
        const auto r_Char = (unsigned char)Right[r];
        if (l_Char != r_Char)
            return l_Char < r_Char ? -1 : 1;
        l++;
        r++;
    }
    if (l < Left.size())
        return 1;
    if (r < Right.size())
        return -1;
    return Zeros;
}

//---------------------------------------------------------------------------
// True if the extension of the file is in the list (any case)
static bool Extension_IsIn(const string& Name, initializer_list<const char*> List)
{
    const auto Pos = Name.find_last_of("./\\");
    if (Pos == string::npos || Name[Pos] != '.')
        return false;
    auto Extension = Name.substr(Pos + 1);
    for (auto& Char : Extension)
        if (Char >= 'A' && Char <= 'Z')
            Char += 'a' - 'A';
    return find(List.begin(), List.end(), Extension) != List.end();
}

//---------------------------------------------------------------------------
void input::Files_VideoFirst()
{
    // Files are not opened: with a misleading extension only the order is less good, the content is detected by the parsing
    const auto IsVideo = [](const FileEntry& File) { return Extension_IsIn(File.FileName, { "dpx", "tif", "tiff", "exr", "psd", "avi" }); };
    const auto IsNotAudio = [](const FileEntry& File) { return !Extension_IsIn(File.FileName, { "wav", "wave", "bwf", "rf64", "aif", "aiff", "aifc" }); };

    // Only the audio files before the last video file are moved, just after it: the other files (e.g. attachments) stay in the order of the names,
    // as needed for the detection of the sequences, and nothing changes if the video files are already before the audio files
    const auto Video_End = find_if(Files.rbegin(), Files.rend(), IsVideo).base();
    stable_partition(Files.begin(), Video_End, IsNotAudio);
}

//---------------------------------------------------------------------------
void input::DetectSequence(bool CheckIfFilesExist, bool OnlyListedFiles, size_t AllFiles_Pos, vector<FileEntry>& RemovedFiles, size_t& Path_Pos, string& FileName_Template, string& FileName_StartNumber, string& FileName_EndNumber, string& FileList, bitset<Action_Max> const& Actions, errors* Errors)
{
    string FN(Files[AllFiles_Pos].FileName);
    string After;
    string Before;

    size_t Number_Pos, Number_Size;
    if (!FileName_FrameNumber(FN, Number_Pos, Number_Size))
        FN.clear(); // No frame number, single file
    else
    {
        After = FN.substr(Number_Pos + Number_Size);
        Before = FN.substr(0, Number_Pos);
        FN = FN.substr(Number_Pos, Number_Size);
    }

    size_t AllFiles_PosToDelete = AllFiles_Pos + 1;
    bool MustCreateFileList = false;
    bool KeepFirst = true;
    if (!FN.empty())
    {
        FileName_StartNumber = FN;
        auto FileSize = Files[AllFiles_Pos].FileSize; // Size of the next file in the sequence, 0 if unknown
        for (;;)
        {
            RemovedFiles.push_back({ Before + FN + After, FileSize });
            FileSize = 0;
            FileName_EndNumber = FN;
            size_t i = FN.size() - 1;
            for (;;)
            {
                if (FN[i] != '9')
                {
                    FN[i]++;
                    break;
                }
                FN[i] = '0';
                if (!i)
                {
                    FN.insert(0, 1, '1');
                    break;
                }
                i--;
            }
            string FullPath = Before + FN + After;

            if (CheckIfFilesExist)
            {
                // File list not available, checking directly if file exists
                if (access(FullPath.c_str(), 0))
                    break;
            }
            else
            {
                // Test from already created files list
                if (AllFiles_PosToDelete >= Files.size() || FullPath != Files[AllFiles_PosToDelete].FileName)
                {
                    // Remove files from the list (except the first one, used for loop increment)
                    Files.erase(Files.begin() + AllFiles_Pos + KeepFirst, Files.begin() + AllFiles_PosToDelete);
                    if (KeepFirst)
                    {
                        AllFiles_Pos++;
                        KeepFirst = false;
                    }

                    // Check if there is more from the sequence
                    while (AllFiles_Pos < Files.size() && FileName_Compare(FullPath, Files[AllFiles_Pos].FileName) > 0)
                    {
                        // Test of unsupported file names e.g. 09 and 9 in the list
                        size_t Pos1 = FN.size();
                        size_t j = Pos1 - 1;
                        for (;;)
                        {
                            switch (FN[j])
                            {
                                case '0':
                                    break;
                                case '1':
                                    Pos1 = j;
                                    break;
                                default:
                                    Pos1 = FN.size();
                                    j = 0;
                            }
                            if (!j)
                                break;
                            j--;
                        }
                        if (Pos1 < FN.size())
                        {
                            string FN2;
                            Pos1++;
                            FN2.resize(Pos1, '0');
                            FN2.resize(FN.size(), '9');
                            auto FN3 = FN2;
                            while (!FN3.empty() && FN3[0] == '0')
                            {
                                FN3.erase(0, 1);
                                if (Before + FN3 + After == Files[AllFiles_Pos].FileName)
                                {
                                    Errors->Error(IO_FileInput, error::type::Incoherent, (error::generic::code)fileinput_issue::undecodable::FileNameSequence, Before.substr(Path_Pos) + FN2 + After);
                                    Errors->Error(IO_FileInput, error::type::Incoherent, (error::generic::code)fileinput_issue::undecodable::FileNameSequence, Before.substr(Path_Pos) + FN3 + After);
                                }
                            }
                        }

                        AllFiles_Pos++; // Skipping files not in the expected order
                    }
                    if (AllFiles_Pos >= Files.size())
                        break;
                    if (FullPath != Files[AllFiles_Pos].FileName)
                    {
                        // Coherency test
                        auto NextFileFound = false;
                        for (auto AllFiles_Pos_Next = AllFiles_Pos; AllFiles_Pos_Next < Files.size(); AllFiles_Pos_Next++)
                        {
                            auto& File2_FileName = Files[AllFiles_Pos_Next].FileName;
                            if (!File2_FileName.compare(0, Before.size(), Before)) // Same start
                            {
                                if (File2_FileName.size() < Before.size() + FN.size() + After.size()) // Not enough characters for storing the expected string
                                    continue;
                                auto End = File2_FileName.size() - After.size();
                                if (File2_FileName.compare(End, After.size(), After)) // Not same end
                                    continue;
                                auto TestDigit = Before.size();
                                do
                                {
                                    const auto& Char = File2_FileName[TestDigit];
                                    if (Char < '0' || Char > '9')
                                        break;
                                    TestDigit++;
                                } while (TestDigit < End);
                                if (TestDigit == End)
                                {
                                    auto Number1 = stoull(FN);
                                    auto Number2 = stoull(File2_FileName.substr(Before.size(), TestDigit - Before.size()));
                                    if (Number1 < Number2)
                                    {
                                        if (Actions[Action_Coherency] && !Actions[Action_AcceptGaps] && Errors)
                                        {
                                            // Error with --no-accept-gaps, else warning (question to the user)
                                            auto Type = Actions[Action_RejectGaps] ? error::type::Unsupported : error::type::Incoherent;
                                            auto Code = Actions[Action_RejectGaps] ? (error::generic::code)fileinput_issue::unsupported::FileMissing : (error::generic::code)fileinput_issue::incoherent::FileMissing;
                                            Errors->Error(IO_FileInput, Type, Code, Before.substr(Path_Pos) + FN + After);
                                            if (Number1 + 1 != Number2)
                                            {
                                                auto FN2 = to_string(Number2 - 1);
                                                if (FN.size() > FN2.size())
                                                    FN2.insert(0, FN.size() - FN2.size(), '0');
                                                if (Number1 + 2 != Number2)
                                                    Errors->Error(IO_FileInput, Type, Code, "...");
                                                Errors->Error(IO_FileInput, Type, Code, Before.substr(Path_Pos) + FN2 + After);
                                            }
                                        }
                                        FN = File2_FileName.substr(Before.size(), TestDigit - Before.size());
                                        NextFileFound = true;
                                        MustCreateFileList = true;
                                        AllFiles_Pos = AllFiles_Pos_Next; // The files before it (e.g. a file of another format in the gap) are kept in the list
                                    }
                                    break;
                                }
                            }
                        }
                        if (!NextFileFound)
                            break;
                    }

                    // Keep checking files in the sequence
                    if (Files[AllFiles_Pos].FileName == Before + FN + After)
                        FileSize = Files[AllFiles_Pos].FileSize;
                    AllFiles_PosToDelete = AllFiles_Pos;
                }
                else
                    FileSize = Files[AllFiles_PosToDelete].FileSize;
                AllFiles_PosToDelete++;
            }
        }

        // FFmpeg would also read the next files of the sequence present on disk
        if (OnlyListedFiles && !access((Before + FN + After).c_str(), 0))
            MustCreateFileList = true;

        // Several input files: the ones which are in this sequence are not the start of another one
        // The input files and the files of the sequence are in the same order (the audio files moved after the video files are not in this sequence), the input files after the sequence are not read
        if (CheckIfFilesExist)
        {
            size_t Sequence_Pos = 0;
            auto Pos = AllFiles_Pos + 1;
            auto Pos_Kept = Pos; // Where the next input file kept in the list goes
            for (; Pos < Files.size() && FileName_Compare(Files[Pos].FileName, RemovedFiles.back().FileName) <= 0; Pos++)
            {
                while (FileName_Compare(RemovedFiles[Sequence_Pos].FileName, Files[Pos].FileName) < 0)
                    Sequence_Pos++;
                if (RemovedFiles[Sequence_Pos].FileName == Files[Pos].FileName)
                    continue;
                if (Pos_Kept != Pos)
                    swap(Files[Pos_Kept], Files[Pos]);
                Pos_Kept++;
            }
            Files.erase(Files.begin() + Pos_Kept, Files.begin() + Pos);
        }
    }

    if (RemovedFiles.empty())
    {
        RemovedFiles.push_back(Files[AllFiles_Pos]);
        FileName_Template = Files[AllFiles_Pos].FileName;
    }
    else
    {
        char Size = '0' + (char)FileName_StartNumber.size();
        FileName_Template = Before + "%0" + Size + "d" + After;
        if (MustCreateFileList && !RemovedFiles.empty())
        {
            FileList.reserve(RemovedFiles.begin()->FileName.size() * RemovedFiles.size());
            for (const auto& File : RemovedFiles)
            {
                FileList += File.FileName;
                FileList += '\n';
            }
        }
    }
}

//---------------------------------------------------------------------------
static bool DetectSequence_FromDir_Sub(string Dir_Name, string File_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs, uint8_t Flags, bool IsDirFromFileRead, uintmax_t FileSize = 0)
{
    if (File_Name != "." && File_Name != "..") // Avoid . and ..
    {
        #if !defined(_WIN32) && !defined(_WINDOWS)
            if ((Flags & DirectoryList_SkipHidden) && File_Name[0] == '.')
                return false;
        #endif //!defined(_WIN32) && !defined(_WINDOWS)
        if (Dir_Name[Dir_Name.size() - 1] != '/' && Dir_Name[Dir_Name.size() - 1] != '\\')
            Dir_Name += PathSeparator;
        string File_Name_Complete = Dir_Name;
        if (Dir_Name[Dir_Name.size() - 1] != PathSeparator)
            Dir_Name += PathSeparator;
        File_Name_Complete += File_Name;
        if (IsDirFromFileRead)
            return Directory_List(File_Name_Complete.c_str(), Files, Dirs, Flags);
        if ((Flags & DirectoryList_AllFiles) || File_Name_Complete.size()<29 || File_Name_Complete.rfind(".rawcooked_reversibility_data")!=File_Name_Complete.size()-29)
            Files.push_back({File_Name_Complete, FileSize});
    }
    return false;
}

//---------------------------------------------------------------------------
bool Directory_List(const char* Dir_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs, uint8_t Flags)
{
    string Dir_Name2 = Dir_Name;
    bool HasError = false; // Of this directory
    bool HasError_Sub = false; // Of a sub-directory

    // Directory, with its file system metadata read before the listing of its content (access time)
    if (Dirs)
    {
        auto Name = Dir_Name2;
        while (Name.size() > 1 && (Name.back() == '/' || Name.back() == PathSeparator))
            Name.pop_back();
        Dirs->push_back({Name, {}});
        int Code;
        if (input::Tries(Code, [&]() { return Dirs->back().Metadata.Read(Name); }))
        {
            cerr << "Error: file system metadata of directory " << Name << " can not be read" << (Code ? (" (" + SystemError_Text(Code) + ')') : string()) << '.' << endl;
            HasError_Sub = true; // Its metadata would be silently missing
        }
    }

    #if defined(_WIN32) || defined(_WINDOWS)
        if (Dir_Name2[Dir_Name2.size() - 1] != '/' && Dir_Name2[Dir_Name2.size() - 1] != '\\')
            Dir_Name2 += PathSeparator;
        WIN32_FIND_DATAW FindFileData;
        HANDLE hFind = FindFirstFileExW(WideFileName(Dir_Name2 + '*').c_str(), FindExInfoBasic, &FindFileData, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
        if (hFind == INVALID_HANDLE_VALUE)
            HasError = GetLastError() != ERROR_FILE_NOT_FOUND; // Not found if the root of a drive is empty, there is at least "." in the other directories
        else
        {
            do {
                if ((Flags & DirectoryList_SkipHidden) && (FindFileData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
                    continue;
                uintmax_t FileSize = ((uintmax_t)FindFileData.nFileSizeHigh << 32) | FindFileData.nFileSizeLow;
                if (DetectSequence_FromDir_Sub(Dir_Name2, NarrowFileName(FindFileData.cFileName), Files, Dirs, Flags, FindFileData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY, FileSize))
                    HasError_Sub = true;
            }
            while (FindNextFileW(hFind, &FindFileData));
            HasError = GetLastError() != ERROR_NO_MORE_FILES;

            FindClose(hFind);
        }
    #else //WINDOWS
        DIR* Dir = opendir(Dir_Name2.c_str());
        if (!Dir)
            HasError = true;
        else
        {
            for (;;)
            {
                errno = 0;
                struct dirent *DirEnt = readdir(Dir);
                if (!DirEnt)
                {
                    HasError = errno != 0;
                    break;
                }

                //A file
                string File_Name(DirEnt->d_name);
                bool isDir;
                const auto FollowLinks = (Flags & DirectoryList_FollowLinks) != 0;
#if defined(DT_DIR)
                if (DirEnt->d_type != DT_UNKNOWN && !(FollowLinks && DirEnt->d_type == DT_LNK)) {
                    isDir = (DirEnt->d_type == DT_DIR);
                }
                else
#endif
                {
                    struct stat Stat;
                    const auto Name = Dir_Name2 + PathSeparator + File_Name;
                    isDir = !(FollowLinks ? stat(Name.c_str(), &Stat) : lstat(Name.c_str(), &Stat)) && S_ISDIR(Stat.st_mode); // A link is not a directory (except with FollowLinks), as when the type is known
                }
                if (DetectSequence_FromDir_Sub(Dir_Name2, File_Name, Files, Dirs, Flags, isDir))
                    HasError_Sub = true;
            }

            closedir(Dir);
        }
    #endif

    if (HasError && !(Flags & DirectoryList_Quiet))
        cerr << "Error: directory " << Dir_Name << " can not be read." << endl;
    return HasError || HasError_Sub;
}

//---------------------------------------------------------------------------
int input::AnalyzeInputs(global& Global)
{
    if (Global.Inputs.empty())
        return 0; // Nothing to do

    Global.HasAtLeastOneDir = false;
    Global.HasAtLeastOneFile = false;
    bool HasMoreThanOneFile = false;
    for (size_t i = 0; i < Global.Inputs.size(); i++)
    {
        if (IsDir(Global.Inputs[i].c_str()))
        {
            if (Global.HasAtLeastOneDir)
            {
                cerr << "Error: input contains several directories, is it intended?\nPlease contact info@mediaarea.net if you want support of such input." << endl;
                return 1;
            }
            Global.HasAtLeastOneDir = true;

            if (Directory_List(Global.Inputs[i].c_str(), Files, Global.Actions[Action_Encode] && !Global.AnalyzeOnly ? &Directories : nullptr))
                return 1; // Its content would be silently missing
        }
        else
        {
            if (Global.HasAtLeastOneFile)
                HasMoreThanOneFile = true;
            Global.HasAtLeastOneFile = true;

            Files.push_back({Global.Inputs[i], 0});
        }
    }
    if (Global.HasAtLeastOneDir && HasMoreThanOneFile)
    {
        cerr << "Error: input contains a mix of directories and files, is it intended?\nPlease contact info@mediaarea.net if you want support of such input." << endl;
        return 1;
    }

    if (Files.empty())
    {
        cerr << "Error: input file names structure is not recognized.\nPlease contact info@mediaarea.net if you want support of such input." << endl;
        return 1;
    }

    if (Global.Actions[Action_Check] && HasMoreThanOneFile)
    {
        cerr << "Error: \" --check\" feature is implemented only for 1 input.\nPlease contact info@mediaarea.net if you want support of such input." << endl;
        return 1;
    }

    // RAWcooked reversibility data file name
    // In the temporary directory of the system (small writes are slow on some network storage, nothing left next to the output if the process is killed),
    // also if the command is only displayed (the file is kept for it), next to the output if there is no usable temporary directory
    if (Global.rawcooked_reversibility_FileName.empty())
    {
        auto Name = Global.OutputFileName.empty() ? string(Global.Inputs[0]) : Global.OutputFileName;
        if (Name.size() > 1 && (Name.back() == '/' || Name.back() == '\\'))
            Name.pop_back();
        auto Name_Pos = Name.find_last_of("/\\");
        Global.rawcooked_reversibility_FileName = TempFileName(Name_Pos == string::npos ? Name : Name.substr(Name_Pos + 1), ".rawcooked_reversibility_data");
        if (Global.rawcooked_reversibility_FileName.empty())
            Global.rawcooked_reversibility_FileName = Name + ".rawcooked_reversibility_data";
    }

    // Global path position
    Global.Path_Pos_Global = (size_t)-1;
    for (size_t i = 0; i < Files.size(); i++)
    {
        size_t Path_Pos;
        DetectPathPos(Files[i].FileName, Path_Pos);
        if (Global.Path_Pos_Global > Path_Pos)
            Global.Path_Pos_Global = Path_Pos;
    }

    // Keeping directory name if a directory is used even if there are subdirs
    if (Global.HasAtLeastOneDir)
    {
        size_t Path_Pos = Global.Inputs[0].size();
        if (Global.Inputs[0][Global.Inputs[0].size() - 1] == '/' || Global.Inputs[0][Global.Inputs[0].size() - 1] == '\\')
            Path_Pos--;
        if (Path_Pos)
            Path_Pos = Global.Inputs[0].find_last_of("/\\", Path_Pos - 1);
        Path_Pos++;

        if (Global.Path_Pos_Global > Path_Pos)
            Global.Path_Pos_Global = Path_Pos;
    }

    return 0;
}

//---------------------------------------------------------------------------
void input::CheckDurations(vector<double> const& Durations, vector<string> const& Durations_FileName, errors* Errors)
{
    if (Durations.empty())
        return;

    auto minmax = minmax_element(Durations.begin(), Durations.end());
    if (*minmax.first + 1 < *minmax.second) // Difference of 1 second, TODO: tweakable value
    {
        if (Errors)
        {
            Errors->Error(IO_FileInput, error::type::Incoherent, (error::generic::code)fileinput_issue::incoherent::Duration, Durations_FileName[minmax.first - Durations.begin()] + " (" + to_string(*minmax.first) + "s)");
            Errors->Error(IO_FileInput, error::type::Incoherent, (error::generic::code)fileinput_issue::incoherent::Duration, Durations_FileName[minmax.second - Durations.begin()] + " (" + to_string(*minmax.second) + "s)");
        }
    }
}

//---------------------------------------------------------------------------
bool input::CheckFormat(const sequence_format& First, input_base_uncompressed& File, errors* Errors)
{
    // A video track has one flavor, one frame size and one orientation, FFmpeg would convert or flip the frame as the first one and the file could not be rebuilt
    auto NotSame = false;
    if (File.Flavor != First.Flavor)
    {
        if (Errors)
            Errors->Error(IO_FileInput, error::type::Unsupported, (error::generic::code)fileinput_issue::unsupported::Flavor, File.FileName + " (" + (File.Flavor == (uint64_t)-1 ? string("unknown") : File.Flavor_String()) + " instead of " + First.Flavor_String + ')'); // Unknown e.g. for a TIFF file smaller than its header
        NotSame = true;
    }
    if (File.FrameWidth != First.FrameWidth || File.FrameHeight != First.FrameHeight)
    {
        if (Errors)
            Errors->Error(IO_FileInput, error::type::Unsupported, (error::generic::code)fileinput_issue::unsupported::FrameSize, File.FileName + " (" + to_string(File.FrameWidth) + 'x' + to_string(File.FrameHeight) + " instead of " + to_string(First.FrameWidth) + 'x' + to_string(First.FrameHeight) + ')');
        NotSame = true;
    }
    if (File.FrameOrientation != First.FrameOrientation)
    {
        if (Errors)
            Errors->Error(IO_FileInput, error::type::Unsupported, (error::generic::code)fileinput_issue::unsupported::Orientation, File.FileName + " (" + to_string(File.FrameOrientation) + " instead of " + to_string(First.FrameOrientation) + ')');
        NotSame = true;
    }
    return NotSame;
}

//---------------------------------------------------------------------------
bool input::ReadErrors(filemap* FileMap, errors* Errors)
{
    auto List = filemap::ReadErrors_Take(Errors);
    if (FileMap)
    {
        auto Current = FileMap->ReadError_Take();
        if (Current.Code)
            List.insert(List.begin(), Current);
    }
    if (Errors)
        for (const auto& Item : List)
            Errors->Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::FileCanNotBeRead, Item.FileName + " (" + SystemError_Text(Item.Code) + ')');
    return !List.empty();
}

//---------------------------------------------------------------------------
bool input::OpenInput(filemap& FileMap, const string& Name, uintmax_t FileSize, errors* Errors, bool AlsoWrite, size_t HeaderSize, const directory* Dir, const atomic<bool>* Cancel, const file_inuse& InUse)
{
    FileMap.ReadErrors_SetOwner(Errors);
    const auto Open = [&](bool Write) { return HeaderSize ? FileMap.Open_HeaderMode(Name, HeaderSize, Write, FileSize, Dir) : FileMap.Open_ReadMode(Name.c_str(), FileSize, {}, {}, {}, Write, Dir); };
    for (;;)
    {
        auto IsInUse = false;
        int Code;
        if (Tries(Code, [&]()
            {
                IsInUse = false;
                if (!Open(AlsoWrite))
                    return true;
                if (AlsoWrite && FileMap.IsInUse() && InUse)
                {
                    // The user is asked below, not tried again here
                    FileMap.Close();
                    IsInUse = true;
                    return true;
                }
                return AlsoWrite && !Open(false); // A file which can not be written is opened for reading only, e.g. a file which is not edited (its format is not known yet)
            }, Cancel))
        {
            if (Errors)
            {
                Errors->Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::FileCanNotBeOpen, Code ? (Name + " (" + SystemError_Text(Code) + ')') : Name);
            }
            return true;
        }
        if (!IsInUse)
            return false;

        // Asked while the file is not open here (it is not held, e.g. for its other names), also if the other program does not let it be read
        auto IsOpen = false;
        if (InUse(Name, [&]() { IsOpen = !Open(true); return IsOpen; }))
        {
            if (IsOpen)
                return false;
            continue;
        }

        // Not edited: opened for reading only, not tried again (the file is used by another program and the user was asked, or it is not edited: a second wait would only delay the answer)
        SystemError_Clear();
        if (!Open(false))
            return false;
        Code = SystemError();
        if (Errors)
        {
            Errors->Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::FileCanNotBeOpen, Code ? (Name + " (" + SystemError_Text(Code) + ')') : Name);
        }
        return true;
    }
}

//---------------------------------------------------------------------------
bool input::ReadMetadata(file_metadata& Metadata, const string& Name, errors* Errors, const atomic<bool>* Cancel)
{
    int Code;
    if (!Tries(Code, [&]() { return Metadata.Read(Name); }, Cancel))
        return false;

    if (Errors)
    {
        Errors->Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::MetadataCanNotBeRead, Code ? (Name + " (" + SystemError_Text(Code) + ')') : Name);
    }
    return true;
}

//---------------------------------------------------------------------------
bool input::Tries(int& Code, const function<bool()>& Try, const atomic<bool>* Cancel)
{
    // A failure may be temporary (e.g. network storage briefly unavailable, file used by another program): tried again after 1, 2 and 4 seconds
    // Not tried again if the file does not exist or if the error is not from the system (e.g. 4+ GiB file in 32-bit mode)
    static const int Tries_Max = 4;
    for (int Try_Pos = 0;; Try_Pos++)
    {
        SystemError_Clear();
        if (Try())
        {
            Code = 0;
            return false;
        }
        Code = SystemError();
        #if defined(_WIN32) || defined(_WINDOWS)
            auto NotFound = Code == ERROR_FILE_NOT_FOUND;
        #else
            auto NotFound = Code == ENOENT;
        #endif
        if (!Code || NotFound || Try_Pos + 1 >= Tries_Max || (Cancel && Cancel->load()))
            return true;
        this_thread::sleep_for(chrono::seconds(1 << Try_Pos));
    }
}
