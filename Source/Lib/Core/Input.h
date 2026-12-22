/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef InputH
#define InputH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Core/Config.h"
#include "Lib/Core/Global.h"
#include "Lib/Utils/FileIO/FileMetadata.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include <functional>
#include <string>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

// File entry, with the size from the directory listing if available (Windows), else 0: no query of the size of each file, the file map checks it
struct FileEntry
{
    string FileName;
    uintmax_t FileSize;
    bool IsHidden; // From the directory listing: the file, or a sub-directory it is in, is hidden (POSIX: name beginning with a dot)
    int64_t Time; // Modification time as in file_metadata, from the directory listing if available (Windows)

    FileEntry(string FileName_, uintmax_t FileSize_, bool IsHidden_ = false, int64_t Time_ = file_metadata::Time_Unknown) : FileName(std::move(FileName_)), FileSize(FileSize_), IsHidden(IsHidden_), Time(Time_) {}
};

// Directory of the input (the input directory and its sub-directories), with its file system metadata (encoding only)
struct DirEntry
{
    string Name;
    file_metadata Metadata;
    bool IsHidden; // As for a file
};

// Files and directories (with their content) which are not taken from a directory; the name of this directory is not tested
struct directory_exclusion
{
    const name_patterns*        Patterns = nullptr;
    string                      Root; // Directory, with its separator

    // What was not taken by the listing, in the order of FileName_Compare() and with '/' as separator after End()
    vector<string>              Files;
    vector<string>              Directories; // Their names end with a path separator
    vector<bool>                Patterns_Used;

    directory_exclusion() {}
    directory_exclusion(const name_patterns& Patterns, const string& Directory);
    name_patterns::match Match(const string& Name, bool IsDirectory, vector<bool>* Used = nullptr) const; // Name as in the listing, not excluded if it is not in the directory
    bool IsExcluded(const string& Name) const; // Same for a file, which may not have been there during the listing
    bool Contains(string Name) const; // True if the listing did not take this file, or a directory having it; after End()
    bool HasNext(const string& Before, const string& Last, const string& After) const; // True if the listing did not take a file of a sequence with a number after its last one; after End()
    void End();

    // For the listing of a directory: AppleDouble files, excluded only if the image file they describe is in the same directory, so not known before the end
    struct state
    {
        size_t                  Listed;
        size_t                  Files;
        size_t                  AppleDouble;
    };
    vector<FileEntry>           AppleDouble;
    state Directory_Begin(const vector<FileEntry>& Listed) const { return { Listed.size(), Files.size(), AppleDouble.size() }; }
    void Directory_End(vector<FileEntry>& Listed, const state& State);
};

// Names in an info: all the directories, then the files
enum names_shown
{
    Names_Count, // Only the text
    Names_First, // The first files
    Names_All,
};
string Names_Info(const string& Text, const vector<string>& Directories, const vector<string>& Files, names_shown Shown);

// Files of a directory and of its sub-directories, in the order of the system, also the hidden ones (as ZIP archivers), without the RAWcooked reversibility data files
// Directories in Dirs if not nullptr; true if a directory can not be read, SystemError() is then the first error
// Exclusion: what is neither listed nor read, if not nullptr
// The error is displayed, except if Failed is not nullptr: it is then the first directory which can not be read
enum directory_list_flags : uint8_t
{
    DirectoryList_SkipHidden = 1 << 0, // Hidden files and directories not listed (POSIX: names beginning with a dot)
    DirectoryList_AllFiles = 1 << 1, // Also the reversibility data files
    DirectoryList_FollowLinks = 1 << 2, // POSIX: a symbolic link to a directory is a directory
    DirectoryList_Quiet = 1 << 3, // No error displayed
    DirectoryList_InHidden = 1 << 4, // The content of a hidden directory (set by the listing of the sub-directories)
    DirectoryList_NoMetadata = 1 << 5, // Only the names of the directories in Dirs
};
bool Directory_List(const char* Dir_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs = nullptr, uint8_t Flags = 0, string* Failed = nullptr, directory_exclusion* Exclusion = nullptr);
bool IsDir(const char* Name);

// Flavor, frame size and orientation of the first file of a sequence, the other files must have the same ones (FFmpeg would convert their frames)
struct sequence_format
{
    uint64_t Flavor;
    string Flavor_String;
    uint32_t FrameWidth;
    uint32_t FrameHeight;
    uint16_t FrameOrientation;
};

class input
{
public:
    vector<FileEntry>           Files;
    vector<DirEntry>            Directories; // Directories of the input directory, stored as ZIP archivers do (encoding only)
    bool                        Sequence_HasMoreFiles = false; // Range of files to encode: files of the image sequence after the last one of Files are present, FFmpeg must not read them
    function<bool(const string&)> IsOutOfRange; // Range of files to encode: files of the image sequence which are not selected by the range, not a change of the input if they are added or removed during the encoding

    directory_exclusion         Exclusion; // Of the input directory

    // Commands
    int AnalyzeInputs(global& Global);
    void DetectSequence(bool CheckIfFilesExist, bool OnlyListedFiles, size_t AllFiles_Pos, vector<FileEntry>& RemovedFiles, size_t& Path_Pos, string& FileName_Template, string& FileName_StartNumber, string& FileName_EndNumber, string& FileList, bitset<Action_Max> const& Actions, errors* Errors = nullptr);

    // Order of the tracks: the video files before the audio files, from their extensions, each group in the order of the names; to call when Files is sorted by name
    void Files_VideoFirst();

    // Checks
    static void CheckDurations(vector<double> const& Durations, vector<string> const& Durations_FileName, errors* Errors = nullptr);
    static bool CheckFormat(const sequence_format& First, input_base_uncompressed& File, errors* Errors = nullptr); // true if the flavor, the frame size or the orientation is not the one of the first file

    // Change of the input during the encoding: what is read by the analysis is compared with what is there after the encoding
    // Input directory: its files and its empty directories; input files: these files, the files of their sequences and the next file of each sequence (FFmpeg may read it)
    // Changes: added, removed, other size, or other modification time if it is after the start of the run; the ones of hidden files and of files written by this run are ignored
    enum comparison { Comparison_Same, Comparison_Changed, Comparison_Failed };
    void Analyzed_File(const string& FileName, uintmax_t FileSize, int64_t Time); // File as it was when it was read by the analysis, (uintmax_t)-1 and Time_Unknown if they must not be compared
    void Analyzed_Sequence(const string& LastFileName); // Sequence whose next file did not exist
    comparison Analyzed_Compare(global& Global, int64_t Start, const file_identities& Outputs, const vector<string>& Outputs_Directories); // Outputs: files and directories written by this run; the errors are set (not after a cancellation, Comparison_Failed is then returned)

    // Files and directories of the input directory which are not input, for the user; empty if none
    string Exclusion_Info(size_t Path_Pos, names_shown Shown) const;

    // Order of file names, negative if Left is before Right, positive if Left is after Right, 0 if same
    static int FileName_Compare(const string& Left, const string& Right);
    static void Sort(vector<FileEntry>& Files, size_t Begin = 0); // In this order, from the index Begin

    // I/O
    static bool Tries(int& Code, const function<bool()>& Try, const atomic<bool>* Cancel = nullptr); // Try() (true on success) tried again a few times if it fails with a system error (no new try if Cancel is set), true on failure with the system error in Code (0 if none)
    static bool ReadMetadata(file_metadata& Metadata, const string& Name, errors* Errors, const atomic<bool>* Cancel = nullptr); // File system metadata, tried again a few times if it can not be read, true on failure
    static bool ReadErrors(filemap* FileMap, errors* Errors); // Read errors of the memory map of FileMap (if not null) and of the other memory maps (e.g. network storage unavailable), true if any
    static bool OpenInput(filemap& FileMap, const string& Name, uintmax_t FileSize, errors* Errors, bool AlsoWrite = false, size_t HeaderSize = 0, const directory* Dir = nullptr, const atomic<bool>* Cancel = nullptr, const file_inuse& InUse = {}); // Only the header is read if HeaderSize is not 0, the file is opened relative to Dir if it is directly in it, only for reading if it can not be written, tried again a few times if it can not be open (no new try if Cancel is set); InUse: called (the file is then not open, not tried again before) if it can not be written because it is used by another program, true if the opening for writing must be tried again

private:
    bool                        Analyzed_IsNeeded = false; // Encoding only
    string                      Listed_Directory; // Input directory
    vector<FileEntry>           Listed; // Its files, in the order of FileName_Compare(), with the size and the time when they were read
    vector<FileEntry>           NotListed; // Files which are not in the input directory (input files, files of their sequences)
    vector<string>              NotListed_Sequences; // Last file of their sequences
};

#endif
