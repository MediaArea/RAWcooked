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
#include <mutex>
#include <set>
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
    "directory (can not be read again after the encoding)",
};

enum code : uint8_t
{
    FileCanNotBeOpen,
    FileNameSequence,
    FileCanNotBeRead,
    MetadataCanNotBeRead,
    DirectoryCanNotBeRead,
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
    "change of the input during the encoding (file added)",
    "change of the input during the encoding (file removed)",
    "change of the input during the encoding (file size)",
    "change of the input during the encoding (file modified, same size)",
    "change of the input during the encoding (directory added)",
    "change of the input during the encoding (directory removed)",
};

enum code : uint8_t
{
    Flavor,
    FrameSize,
    Orientation,
    FileMissing,
    Changed_Added,
    Changed_Removed,
    Changed_Size,
    Changed_Time,
    Changed_DirectoryAdded,
    Changed_DirectoryRemoved,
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
void input::Sort(vector<FileEntry>& Files, size_t Begin)
{
    const auto Less = [](const FileEntry& l, const FileEntry& r) {return FileName_Compare(l.FileName, r.FileName) < 0; };
    if (!is_sorted(Files.begin() + Begin, Files.end(), Less)) // Often already in order (e.g. NTFS), a sort would compare the names again
        sort(Files.begin() + Begin, Files.end(), Less);
}

//---------------------------------------------------------------------------
static void FrameNumber_Increment(string& FN)
{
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
            FrameNumber_Increment(FN);
            string FullPath = Before + FN + After;

            if (CheckIfFilesExist)
            {
                // File list not available, checking directly if file exists
                if (access(FullPath.c_str(), 0) || Exclusion.IsExcluded(FullPath))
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
        // FFmpeg would also search the next files of the sequence after a missing one, or read a file which is created before it starts
        // (with a range of files, also after a gap: FFmpeg does not test each number when it searches for the last file)
        if (Sequence_HasMoreFiles || (OnlyListedFiles && !access((Before + FN + After).c_str(), 0)) || Exclusion.IsExcluded(Before + FN + After) || Exclusion.HasNext(Before, FileName_EndNumber, After))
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
directory_exclusion::directory_exclusion(const name_patterns& Patterns_, const string& Directory) :
    Patterns(&Patterns_),
    Root(Directory)
{
    if (!Root.empty() && Root.back() != '/' && Root.back() != '\\')
        Root += PathSeparator; // As Directory_List()
}

//---------------------------------------------------------------------------
name_patterns::match directory_exclusion::Match(const string& Name, bool IsDirectory, vector<bool>* Used) const
{
    return Patterns && Name.size() > Root.size() && !Name.compare(0, Root.size(), Root) ? Patterns->Match(Name, Root.size(), IsDirectory, Used) : name_patterns::Match_No;
}

//---------------------------------------------------------------------------
bool directory_exclusion::IsExcluded(const string& Name) const
{
    const auto Result = Match(Name, false);
    return Result == name_patterns::Match_Yes || (Result == name_patterns::Match_IfImage && !access(name_patterns::AppleDouble_Image(Name).c_str(), 0));
}

//---------------------------------------------------------------------------
static bool FileName_Less(const string& l, const string& r)
{
    return input::FileName_Compare(l, r) < 0;
}

//---------------------------------------------------------------------------
bool directory_exclusion::Contains(string Name) const
{
    FormatPath(Name);
    for (auto i = Name.find('/'); i != string::npos && !Directories.empty(); i = Name.find('/', i + 1))
        if (binary_search(Directories.begin(), Directories.end(), Name.substr(0, i + 1), FileName_Less))
            return true;
    return binary_search(Files.begin(), Files.end(), Name, FileName_Less);
}

//---------------------------------------------------------------------------
bool directory_exclusion::HasNext(const string& Before, const string& Last, const string& After) const
{
    auto Start = Before;
    FormatPath(Start);
    for (auto File = upper_bound(Files.begin(), Files.end(), Start + Last + After, FileName_Less); File != Files.end(); ++File)
    {
        const auto Order = input::FileName_Compare(File->substr(0, Start.size()), Start);
        if (Order > 0)
            break; // No more file of the sequence
        if (!Order && File->size() > Start.size() + After.size() && !File->compare(File->size() - After.size(), After.size(), After)
         && File->find_first_not_of("0123456789", Start.size()) >= File->size() - After.size())
            return true;
    }
    return false;
}

//---------------------------------------------------------------------------
void directory_exclusion::End()
{
    for (auto List : { &Files, &Directories })
    {
        for (auto& Name : *List)
            FormatPath(Name);
        if (!is_sorted(List->begin(), List->end(), FileName_Less))
            sort(List->begin(), List->end(), FileName_Less);
    }
}

//---------------------------------------------------------------------------
void directory_exclusion::Directory_End(vector<FileEntry>& Listed, const state& State)
{
    if (AppleDouble.size() == State.AppleDouble)
        return;

    // Image files which are in this directory, also if they are excluded
    set<string> Images;
    for (auto i = State.AppleDouble; i < AppleDouble.size(); i++)
        Images.insert(name_patterns::AppleDouble_Image(AppleDouble[i].FileName));
    set<string> Found;
    for (auto i = State.Listed; i < Listed.size(); i++)
        if (Images.count(Listed[i].FileName))
            Found.insert(Listed[i].FileName);
    for (auto i = State.Files; i < Files.size(); i++)
        if (Images.count(Files[i]))
            Found.insert(Files[i]);

    for (auto i = State.AppleDouble; i < AppleDouble.size(); i++)
        if (Found.count(name_patterns::AppleDouble_Image(AppleDouble[i].FileName)))
            Files.push_back(AppleDouble[i].FileName);
        else
            Listed.push_back(AppleDouble[i]);
    AppleDouble.erase(AppleDouble.begin() + State.AppleDouble, AppleDouble.end());
}

//---------------------------------------------------------------------------
string Names_Info(const string& Text, const vector<string>& Directories, const vector<string>& Files, names_shown Shown)
{
    auto Info = "\nInfo: " + Text;
    if (Shown == Names_Count)
        return Info + '.';
    Info += ':';
    for (const auto& Name : Directories)
        Info += "\n      " + Name;
    const auto Count = Shown == Names_All ? Files.size() : min<size_t>(Files.size(), 10);
    for (size_t i = 0; i < Count; i++)
        Info += "\n      " + Files[i];
    if (Count < Files.size())
        Info += "\n      ...";
    return Info;
}

//---------------------------------------------------------------------------
string input::Exclusion_Info(size_t Path_Pos, names_shown Shown) const
{
    string Info;
    auto Files = Exclusion.Files;
    auto Directories = Exclusion.Directories;
    if (!Files.empty() || !Directories.empty())
    {
        string Text;
        if (!Directories.empty())
            Text += to_string(Directories.size()) + (Directories.size() > 1 ? " directories (with their content)" : " directory (with its content)");
        if (!Files.empty())
            Text += (Text.empty() ? "" : " and ") + to_string(Files.size()) + (Files.size() > 1 ? " files" : " file");
        const auto IsStored = Path_Pos < Exclusion.Root.size() && Exclusion.Root.find_first_of("/\\", Path_Pos) + 1 == Exclusion.Root.size(); // From the name of the directory, as the other names; else (Path_Pos is from an input file) the whole path
        if (IsStored)
            for (auto List : { &Files, &Directories })
                for (auto& Name : *List)
                    Name.erase(0, Path_Pos);
        Info += Names_Info(Text + " excluded from the input (see --exclude and --no-exclude)", Directories, Files, Shown);
    }
    if (Exclusion.Patterns && Shown != Names_Count)
        for (const auto& Pattern : Exclusion.Patterns->NotUsed(Exclusion.Patterns_Used))
            Info += "\nInfo: nothing in the input directory matches --exclude \"" + Pattern + "\".";
    return Info;
}

//---------------------------------------------------------------------------
static bool DetectSequence_FromDir_Sub(string Dir_Name, string File_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs, uint8_t Flags, string* Failed, directory_exclusion* Exclusion, bool IsDirFromFileRead, bool IsHidden, uintmax_t FileSize = 0, int64_t Time = file_metadata::Time_Unknown)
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
        IsHidden = IsHidden || (Flags & DirectoryList_InHidden);
        if (Exclusion)
            switch (Exclusion->Match(File_Name_Complete, IsDirFromFileRead, &Exclusion->Patterns_Used))
            {
                case name_patterns::Match_Yes:
                    if (IsDirFromFileRead)
                        Exclusion->Directories.push_back(File_Name_Complete + PathSeparator);
                    else
                        Exclusion->Files.push_back(File_Name_Complete);
                    return false;
                case name_patterns::Match_IfImage:
                    Exclusion->AppleDouble.push_back({File_Name_Complete, FileSize, IsHidden, Time});
                    return false;
                default:;
            }
        if (IsDirFromFileRead)
            return Directory_List(File_Name_Complete.c_str(), Files, Dirs, IsHidden ? (uint8_t)(Flags | DirectoryList_InHidden) : Flags, Failed, Exclusion);
        if ((Flags & DirectoryList_AllFiles) || File_Name_Complete.size()<29 || File_Name_Complete.rfind(".rawcooked_reversibility_data")!=File_Name_Complete.size()-29)
            Files.push_back({File_Name_Complete, FileSize, IsHidden, Time});
    }
    return false;
}

//---------------------------------------------------------------------------
bool Directory_List(const char* Dir_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs, uint8_t Flags, string* Failed, directory_exclusion* Exclusion)
{
    string Dir_Name2 = Dir_Name;
    bool HasError = false; // Of this directory
    bool HasError_Sub = false; // Of a sub-directory
    const auto Exclusion_State = Exclusion ? Exclusion->Directory_Begin(Files) : directory_exclusion::state();
    int Error_First = 0;
    const auto SetError = [&](bool& Value)
    {
        if (!HasError && !HasError_Sub)
            Error_First = SystemError();
        Value = true;
    };

    // Directory, with its file system metadata read before the listing of its content (access time)
    if (Dirs)
    {
        auto Name = Dir_Name2;
        while (Name.size() > 1 && (Name.back() == '/' || Name.back() == PathSeparator))
            Name.pop_back();
        Dirs->push_back({Name, {}, (Flags & DirectoryList_InHidden) != 0});
        int Code;
        if (!(Flags & DirectoryList_NoMetadata) && input::Tries(Code, [&]() { return Dirs->back().Metadata.Read(Name); }))
        {
            SetError(HasError_Sub);
            cerr << "Error: file system metadata of directory " << Name << " can not be read" << (Code ? (" (" + SystemError_Text(Code) + ')') : string()) << '.' << endl; // Its metadata would be silently missing
        }
    }

    #if defined(_WIN32) || defined(_WINDOWS)
        if (Dir_Name2[Dir_Name2.size() - 1] != '/' && Dir_Name2[Dir_Name2.size() - 1] != '\\')
            Dir_Name2 += PathSeparator;
        WIN32_FIND_DATAW FindFileData;
        HANDLE hFind = FindFirstFileExW(WideFileName(Dir_Name2 + '*').c_str(), FindExInfoBasic, &FindFileData, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
        if (hFind == INVALID_HANDLE_VALUE)
        {
            if (GetLastError() != ERROR_FILE_NOT_FOUND)
                SetError(HasError); // Not found if the root of a drive is empty, there is at least "." in the other directories
        }
        else
        {
            do {
                if ((Flags & DirectoryList_SkipHidden) && (FindFileData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
                    continue;
                uintmax_t FileSize = ((uintmax_t)FindFileData.nFileSizeHigh << 32) | FindFileData.nFileSizeLow;
                if (DetectSequence_FromDir_Sub(Dir_Name2, NarrowFileName(FindFileData.cFileName), Files, Dirs, Flags, Failed, Exclusion, FindFileData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY, (FindFileData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0, FileSize, file_metadata::Time_FromSystem(FindFileData.ftLastWriteTime.dwHighDateTime, FindFileData.ftLastWriteTime.dwLowDateTime)))
                    SetError(HasError_Sub);
            }
            while (FindNextFileW(hFind, &FindFileData));
            if (GetLastError() != ERROR_NO_MORE_FILES)
                SetError(HasError);

            FindClose(hFind);
        }
    #else //WINDOWS
        DIR* Dir = opendir(Dir_Name2.c_str());
        if (!Dir)
            SetError(HasError);
        else
        {
            for (;;)
            {
                errno = 0;
                struct dirent *DirEnt = readdir(Dir);
                if (!DirEnt)
                {
                    if (errno)
                        SetError(HasError);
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
                if (DetectSequence_FromDir_Sub(Dir_Name2, File_Name, Files, Dirs, Flags, Failed, Exclusion, isDir, File_Name[0] == '.'))
                    SetError(HasError_Sub);
            }

            closedir(Dir);
        }
    #endif

    if (Exclusion)
        Exclusion->Directory_End(Files, Exclusion_State);

    if (HasError && Failed)
    {
        if (Failed->empty())
            *Failed = Dir_Name;
    }
    else if (HasError && !(Flags & DirectoryList_Quiet))
        cerr << "Error: directory " << Dir_Name << " can not be read." << endl;
    if (!HasError && !HasError_Sub)
        return false;
    SystemError_Set(Error_First);
    return true;
}

//---------------------------------------------------------------------------
// The patterns may begin with the input directory: its absolute path, its path as provided, or its name (as it is shown to the user), except if
// the input directory has a directory with this path
static void Exclusion_Root(name_patterns& Patterns, const string& Root)
{
    vector<string> Roots;
    #if defined(_WIN32) || defined(_WINDOWS)
        string Absolute(GetFullPathNameA(Root.c_str(), 0, nullptr, nullptr), '\0');
        Absolute.resize(Absolute.empty() ? 0 : GetFullPathNameA(Root.c_str(), (DWORD)Absolute.size(), &Absolute[0], nullptr));
    #else
        string Absolute;
        if (Root[0] == '/')
            Absolute = Root;
        else if (auto Current = getcwd(nullptr, 0)) // Allocated
        {
            Absolute = string(Current) + '/' + Root;
            free(Current);
        }
    #endif
    Absolute = Path_Clean(Absolute);
    if (!Absolute.empty())
        Roots.push_back(Absolute);
    for (const auto& Name : { Path_Clean(Root), Absolute.substr(Absolute.rfind('/') + 1) })
        if (!Name.empty() && !IsDir((Root + Name).c_str()))
            Roots.push_back(Name);
    Patterns.Root_Remove(Roots);
}

//---------------------------------------------------------------------------
int input::AnalyzeInputs(global& Global)
{
    if (Global.Inputs.empty())
        return 0; // Nothing to do

    Global.HasAtLeastOneDir = false;
    Global.HasAtLeastOneFile = false;
    bool HasMoreThanOneFile = false;
    Analyzed_IsNeeded = Global.Actions[Action_Encode] && !Global.AnalyzeOnly && !Global.DisplayCommand;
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

            const auto Files_Begin = Files.size();
            Exclusion = directory_exclusion(Global.Excluded, Global.Inputs[i]);
            Exclusion_Root(Global.Excluded, Exclusion.Root);
            if (Directory_List(Global.Inputs[i].c_str(), Files, Global.Actions[Action_Encode] && !Global.AnalyzeOnly ? &Directories : nullptr, 0, nullptr, &Exclusion))
                return 1; // Its content would be silently missing
            Exclusion.End();

            // Listed again after the encoding
            if (Analyzed_IsNeeded)
            {
                Sort(Files, Files_Begin);
                Listed_Directory = Global.Inputs[i];
                Listed.assign(Files.begin() + Files_Begin, Files.end());
                for (auto& File : Listed)
                {
                    // Not the ones of the listing, they may be outdated (e.g. file being written)
                    File.FileSize = (uintmax_t)-1;
                    File.Time = file_metadata::Time_Unknown;
                }
            }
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

    if (Files.empty() && (!Exclusion.Files.empty() || !Exclusion.Directories.empty()))
    {
        cerr << "Error: all files of the input are excluded (see --exclude and --no-exclude)." << endl;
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
void input::Analyzed_File(const string& FileName, uintmax_t FileSize, int64_t Time)
{
    if (!Analyzed_IsNeeded)
        return;
    const auto File = lower_bound(Listed.begin(), Listed.end(), FileName, [](const FileEntry& l, const string& r) {return FileName_Compare(l.FileName, r) < 0; });
    if (File == Listed.end() || File->FileName != FileName)
    {
        NotListed.push_back({ FileName, FileSize, false, Time });
        return;
    }
    File->FileSize = FileSize;
    File->Time = Time;
}

//---------------------------------------------------------------------------
void input::Analyzed_Sequence(const string& LastFileName)
{
    if (Analyzed_IsNeeded && !binary_search(Listed.begin(), Listed.end(), FileEntry(LastFileName, 0), [](const FileEntry& l, const FileEntry& r) {return FileName_Compare(l.FileName, r.FileName) < 0; }))
        NotListed_Sequences.push_back(LastFileName);
}

//---------------------------------------------------------------------------
// Position of the last path separator, string::npos if none
static size_t Path_End(const string& Name)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        return Name.find_last_of("/\\");
    #else
        return Name.rfind('/');
    #endif
}

//---------------------------------------------------------------------------
// Empty directories (or with only hidden content) of a listing which are not in another listing; the other directories are known by their files
static vector<string> Directories_EmptyAndNotIn(const vector<DirEntry>& Directories, const vector<FileEntry>& Files, const vector<DirEntry>& Others)
{
    set<string> Names;
    for (const auto& Directory : Directories)
        if (!Directory.IsHidden)
            Names.insert(Directory.Name);
    for (const auto& Other : Others)
        Names.erase(Other.Name);
    const auto Parent_Erase = [&](const string& Name)
    {
        const auto End = Path_End(Name);
        if (End != string::npos)
            Names.erase(Name.substr(0, End));
    };
    for (size_t i = 0; i < Files.size() && !Names.empty(); i++)
        if (!Files[i].IsHidden)
            Parent_Erase(Files[i].FileName);
    for (size_t i = 0; i < Directories.size() && !Names.empty(); i++)
        if (!Directories[i].IsHidden)
            Parent_Erase(Directories[i].Name);
    return vector<string>(Names.begin(), Names.end());
}

//---------------------------------------------------------------------------
input::comparison input::Analyzed_Compare(global& Global, int64_t Start, const file_identities& Outputs, const vector<string>& Outputs_Directories)
{
    // Listing of the input directory, tried again as the other accesses to the storage
    vector<FileEntry> Current;
    vector<DirEntry> Current_Directories;
    if (!Listed_Directory.empty())
    {
        string Failed;
        int Code;
        if (Tries(Code, [&]()
            {
                Current.clear();
                Current_Directories.clear();
                Failed.clear();
                auto Current_Exclusion = directory_exclusion(Global.Excluded, Listed_Directory); // As the first listing
                return !Directory_List(Listed_Directory.c_str(), Current, &Current_Directories, DirectoryList_NoMetadata, &Failed, &Current_Exclusion);
            }, &Global.Cancel))
        {
            if (!Global.Cancel)
                Global.Errors.Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::DirectoryCanNotBeRead, Code ? (Failed + " (" + SystemError_Text(Code) + ')') : Failed);
            return Comparison_Failed;
        }
        Sort(Current);
    }

    // Files written by this run in the input
    const auto IsDecoded = [&](const string& Name)
    {
        for (const auto& Directory : Outputs_Directories)
            if (!Name.compare(0, Directory.size(), Directory) && (Name.size() == Directory.size() || Path_End(Name.substr(0, Directory.size() + 1)) == Directory.size()))
                return true;
        return false;
    };
    const auto IsOutput = [&](const string& Name)
    {
        return IsDecoded(Name)
            || (Global.Edits_Enabled && File_IsLeftover(Name)) // Backup which could not be deleted
            || Outputs.Contains(Name);
    };

    // Changes
    vector<pair<string, string>> Changes[fileinput_issue::unsupported::Max]; // Name and details
    const auto Add = [&](fileinput_issue::unsupported::code Code, const string& Name, const string& Details = string())
    {
        Changes[Code].push_back(make_pair(Name, Details));
    };
    const auto Add_Removed = [&](const string& Name)
    {
        if (!Global.Restore_IsDeleted(Name) && !IsDecoded(Name) && !(IsOutOfRange && IsOutOfRange(Name))) // Not the backup of a file restored by this run
            Add(fileinput_issue::unsupported::Changed_Removed, Name);
    };

    // Names of the input directory, and files which need a request to the file system
    struct request
    {
        const FileEntry* Before; // nullptr if the file is added
        const FileEntry* After; // nullptr if the file is not in the input directory
        uintmax_t FileSize;
        enum { NotDone, Same, Added, Removed, Size, Time } Result;
    };
    vector<request> Requests;
    const auto Time_IsChanged = [&](int64_t Before, int64_t After) { return After > Start && After != Before; }; // Same as at the analysis: not changed, also if the clock of the storage is ahead
    auto Before = Listed.cbegin();
    auto After = Current.cbegin();
    while (Before != Listed.cend() || After != Current.cend())
    {
        const auto Order = Before == Listed.cend() ? 1 : After == Current.cend() ? -1 : FileName_Compare(Before->FileName, After->FileName);
        if (Order < 0)
        {
            if (!Before->IsHidden)
                Add_Removed(Before->FileName);
            Before++;
            continue;
        }
        if (Order > 0)
        {
            if (!After->IsHidden)
                Requests.push_back({ nullptr, &*After, 0, request::NotDone });
            After++;
            continue;
        }

        // From the listing if it has them, the file system is asked only if they are not the expected ones (a listing may be outdated)
        #if defined(_WIN32) || defined(_WINDOWS)
        const auto IsKnown = After->FileSize == Before->FileSize && !Time_IsChanged(Before->Time, After->Time);
        #else
        const auto IsKnown = false;
        #endif
        if (!IsKnown && Before->FileSize != (uintmax_t)-1 && !Before->IsHidden && !After->IsHidden)
            Requests.push_back({ &*Before, &*After, 0, request::NotDone });
        Before++;
        After++;
    }
    stable_partition(Requests.begin(), Requests.end(), [](const request& Request) { return !Request.Before; }); // The added files are known even if the storage is not available for the other requests

    // Input files and files of their sequences
    Sort(NotListed);
    NotListed.erase(unique(NotListed.begin(), NotListed.end(), [](const FileEntry& l, const FileEntry& r) { return l.FileName == r.FileName; }), NotListed.end()); // The same file may be given twice
    for (const auto& File : NotListed)
        Requests.push_back({ &File, nullptr, 0, request::NotDone });

    // Size and modification time of a file, true on failure (error set)
    // The file is missing only if the file system says it and if its directory is there, else the storage may be unavailable
    mutex Mutex;
    atomic<bool> HasFailed{ false };
    const auto Ask = [&](const string& Name, const string& Directory, uintmax_t& FileSize, int64_t& Time, bool& IsMissing)
    {
        int Code;
        IsMissing = false;
        if (!Tries(Code, [&]()
            {
                if (file_metadata::Read_SizeAndTime(Name, FileSize, Time))
                    return true;
                const auto Error = SystemError();
                IsMissing = SystemError_IsNotFound(Error) && IsDir(Directory.c_str());
                SystemError_Set(Error);
                return IsMissing;
            }, &Global.Cancel))
            return false;
        lock_guard<mutex> Lock(Mutex);
        if (!HasFailed && !Global.Cancel) // The first one only, the other files are not asked
            Global.Errors.Error(IO_FileInput, error::type::Undecodable, (error::generic::code)fileinput_issue::undecodable::MetadataCanNotBeRead, Code ? (Name + " (" + SystemError_Text(Code) + ')') : Name);
        HasFailed = true;
        return true;
    };
    const auto Directory_Of = [](const string& Name)
    {
        const auto End = Path_End(Name);
        return End == string::npos ? string(".") : Name.substr(0, End + 1);
    };

    // Requests, with the threads used by the analysis
    atomic<size_t> Requests_Pos{ 0 };
    const auto Work = [&]()
    {
        while (!Global.Cancel && !HasFailed)
        {
            const auto i = Requests_Pos++;
            if (i >= Requests.size())
                break;
            auto& Request = Requests[i];
            const auto& Name = Request.Before ? Request.Before->FileName : Request.After->FileName;
            if (!Request.Before)
            {
                Request.Result = IsOutput(Name) || (IsOutOfRange && IsOutOfRange(Name)) ? request::Same : request::Added;
                continue;
            }
            int64_t Time;
            bool IsMissing;
            if (Ask(Name, Request.After ? Listed_Directory : Directory_Of(Name), Request.FileSize, Time, IsMissing))
                break;
            Request.Result = request::Same;
            if (IsMissing)
                Request.Result = request::Removed;
            else if (Request.Before->FileSize == (uintmax_t)-1) // Not comparable
                ;
            else if (Request.FileSize != Request.Before->FileSize)
                Request.Result = request::Size;
            else if (Time_IsChanged(Request.Before->Time, Time))
                Request.Result = request::Time;
            if ((Request.Result == request::Size || Request.Result == request::Time) && IsOutput(Name))
                Request.Result = request::Same;
        }
    };
    vector<thread> Threads(min(Global.IoThreads, (Requests.size() + 15) / 16)); // At least 16 files per thread
    for (size_t i = 1; i < Threads.size(); i++) // The current thread is also a worker
        Threads[i] = thread(Work);
    Work();
    for (auto& Thread : Threads)
        if (Thread.joinable())
            Thread.join();
    for (const auto& Request : Requests)
        switch (Request.Result)
        {
            case request::Added: Add(fileinput_issue::unsupported::Changed_Added, Request.After->FileName); break;
            case request::Removed: Add_Removed(Request.Before->FileName); break;
            case request::Size: Add(fileinput_issue::unsupported::Changed_Size, Request.Before->FileName, " (" + to_string(Request.FileSize) + " bytes instead of " + to_string(Request.Before->FileSize) + ')'); break;
            case request::Time: Add(fileinput_issue::unsupported::Changed_Time, Request.Before->FileName); break;
            default:;
        }

    // Next files of the sequences of the input files
    for (const auto& Last : NotListed_Sequences)
    {
        size_t Number_Pos, Number_Size;
        if (!FileName_FrameNumber(Last, Number_Pos, Number_Size))
            continue;
        auto Number = Last.substr(Number_Pos, Number_Size);
        while (!Global.Cancel && !HasFailed)
        {
            FrameNumber_Increment(Number);
            const auto Name = Last.substr(0, Number_Pos) + Number + Last.substr(Number_Pos + Number_Size);
            uintmax_t FileSize;
            int64_t Time;
            bool IsMissing;
            if (Ask(Name, Directory_Of(Name), FileSize, Time, IsMissing) || IsMissing)
                break;
            if (!IsOutput(Name))
                Add(fileinput_issue::unsupported::Changed_Added, Name);
        }
    }
    if (Global.Cancel)
        return Comparison_Failed;

    // Empty directories, they are stored as the files
    for (const auto& Name : Directories_EmptyAndNotIn(Current_Directories, Current, Directories))
        if (!IsDecoded(Name))
            Add(fileinput_issue::unsupported::Changed_DirectoryAdded, Name);
    for (const auto& Name : Directories_EmptyAndNotIn(Directories, Listed, Current_Directories))
        if (!IsDecoded(Name))
            Add(fileinput_issue::unsupported::Changed_DirectoryRemoved, Name);

    // Errors, with the first names
    static const size_t Names_Max = 10;
    auto Result = HasFailed ? Comparison_Failed : Comparison_Same;
    for (size_t Code = 0; Code < fileinput_issue::unsupported::Max; Code++)
    {
        auto& List = Changes[Code];
        if (List.empty())
            continue;
        Result = Comparison_Changed;
        sort(List.begin(), List.end(), [](const pair<string, string>& l, const pair<string, string>& r) { return FileName_Compare(l.first, r.first) < 0; });
        for (size_t i = 0; i < List.size() && i < Names_Max; i++)
        {
            string Name;
            if (i + 1 == Names_Max && List.size() > Names_Max)
                Name = "... (" + to_string(List.size()) + (Code == fileinput_issue::unsupported::Changed_DirectoryAdded || Code == fileinput_issue::unsupported::Changed_DirectoryRemoved ? " directories)" : " files)");
            else
            {
                Name = List[i].first;
                FormatPath(Name);
                const auto Pos = Global.Path_Pos_Global;
                if (Pos && Pos < Name.size() && Name[Pos - 1] == '/') // Else the whole name, a file which was not there at the analysis may have a shorter path than the other ones
                    Name.erase(0, Pos);
                Name += List[i].second;
            }
            Global.Errors.Error(IO_FileInput, error::type::Unsupported, (error::generic::code)Code, Name);
        }
    }
    return Result;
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
