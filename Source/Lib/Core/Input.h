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
};

// Directory of the input (the input directory and its sub-directories), with its file system metadata (encoding only)
struct DirEntry
{
    string Name;
    file_metadata Metadata;
};

// Files of a directory and of its sub-directories, in the order of the system, also the hidden ones (as ZIP archivers), without the RAWcooked reversibility data files
// Directories in Dirs if not nullptr; true if a directory can not be read (error displayed)
enum directory_list_flags : uint8_t
{
    DirectoryList_SkipHidden = 1 << 0, // Hidden files and directories not listed (POSIX: names beginning with a dot)
    DirectoryList_AllFiles = 1 << 1, // Also the reversibility data files
    DirectoryList_FollowLinks = 1 << 2, // POSIX: a symbolic link to a directory is a directory
    DirectoryList_Quiet = 1 << 3, // No error displayed
};
bool Directory_List(const char* Dir_Name, vector<FileEntry>& Files, vector<DirEntry>* Dirs = nullptr, uint8_t Flags = 0);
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

    // Commands
    int AnalyzeInputs(global& Global);
    void DetectSequence(bool CheckIfFilesExist, bool OnlyListedFiles, size_t AllFiles_Pos, vector<FileEntry>& RemovedFiles, size_t& Path_Pos, string& FileName_Template, string& FileName_StartNumber, string& FileName_EndNumber, string& FileList, bitset<Action_Max> const& Actions, errors* Errors = nullptr);

    // Order of the tracks: the video files before the audio files, from their extensions, each group in the order of the names; to call when Files is sorted by name
    void Files_VideoFirst();

    // Checks
    static void CheckDurations(vector<double> const& Durations, vector<string> const& Durations_FileName, errors* Errors = nullptr);
    static bool CheckFormat(const sequence_format& First, input_base_uncompressed& File, errors* Errors = nullptr); // true if the flavor, the frame size or the orientation is not the one of the first file

    // Order of file names, negative if Left is before Right, positive if Left is after Right, 0 if same
    static int FileName_Compare(const string& Left, const string& Right);

    // I/O
    static bool Tries(int& Code, const function<bool()>& Try, const atomic<bool>* Cancel = nullptr); // Try() (true on success) tried again a few times if it fails with a system error (no new try if Cancel is set), true on failure with the system error in Code (0 if none)
    static bool ReadMetadata(file_metadata& Metadata, const string& Name, errors* Errors, const atomic<bool>* Cancel = nullptr); // File system metadata, tried again a few times if it can not be read, true on failure
    static bool ReadErrors(filemap* FileMap, errors* Errors); // Read errors of the memory map of FileMap (if not null) and of the other memory maps (e.g. network storage unavailable), true if any
    static bool OpenInput(filemap& FileMap, const string& Name, uintmax_t FileSize, errors* Errors, bool AlsoWrite = false, size_t HeaderSize = 0, const directory* Dir = nullptr, const atomic<bool>* Cancel = nullptr, const file_inuse& InUse = {}); // Only the header is read if HeaderSize is not 0, the file is opened relative to Dir if it is directly in it, only for reading if it can not be written, tried again a few times if it can not be open (no new try if Cancel is set); InUse: called (the file is then not open, not tried again before) if it can not be written because it is used by another program, true if the opening for writing must be tried again
};

#endif
