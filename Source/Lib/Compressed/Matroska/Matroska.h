/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef MatroskaH
#define MatroskaH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Compressed/RAWcooked/Reversibility.h"


#include "Lib/CoDec/FFV1/FFV1_Frame.h"
#include "Lib/Utils/FileIO/Input_Base.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include <atomic>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

namespace matroska_issue
{
    namespace undecodable { enum code : uint8_t; }
    namespace unsupported { enum code : uint8_t; }
}

class matroska;
class matroska_mapping;
class ThreadPool;
class hashes;
class track_info;
class frame_writer;
class block_pool;
struct output_hash;

class matroska : public input_base
{
public:
    matroska(const string& OutputDirectoryName, user_mode* Mode, ask_callback Ask_Callback, ThreadPool* Pool, errors* Errors = nullptr);
    ~matroska();

    void                        Shutdown(); // End of the outputs and checks, done only once (it may be called before the destructor for getting the results of the checks)

    bool                        Quiet = false;
    bool                        NoOutputCheck = false;
    bool                        OutputDirectory_MayBeTop = false; // The output directory may also be the top directory of the files instead of the directory which holds it (only without decoding), see OutputDirectory_Find()
    string                      OutputDirectory_Top; // Output directory (without a path separator at its end) if it is the top directory of the files, else empty; known at the end of the reversibility data parsing
    const std::atomic<bool>*    Cancel = nullptr; // Tested where Decoders_Check is not called during a long time
    bool                        RestoreOwner = false; // User and group of the created files restored from the file system metadata (POSIX)
    std::function<bool()>       Decoders_Check; // Called when the format is detected, before any decoding, and before each block (a decoder may know later that it is not available e.g. a Vulkan device), parsing is stopped if it returns false
    bool                        Decoders_AreMissing = false;
    float                       Decoders_AreMissing_Progress = 0; // Position of the parsing in the file (from 0 to 1) when it is stopped because a decoder is missing
    hashes*                     Hashes_FromRAWcooked = nullptr;
    hashes*                     Hashes_FromAttachments = nullptr;
    const name_patterns*        Excluded = nullptr; // Names which may be in the hash files of the attachments and not in the file, not an error, see hashes
    output_hash*                OutputHash = nullptr;
    uint64_t                    Decoded_Size = 0; // Size of the files that a decoding writes, known at the end of the parsing if the content is not decoded (--info), 0 if unknown
    struct decoded_files
    {
        string                  FirstName;
        string                  LastName; // Empty if only one file
        size_t                  Count = 0;
    };
    vector<decoded_files>       Decoded_Files; // Names of the files that a decoding writes (tracks, then attachments), known at the end of the reversibility data parsing (--info)
    vector<string>              Attachments_NotListed; // Attachments not in the reversibility data (e.g. added by another tool after the encoding), not checked, filled by Shutdown()
    const file_range*           Range = nullptr; // Range of files of the image sequence which are decoded, the other tracks are not decoded; nullptr if all files are decoded
    string                      Range_Error; // Range of files refused (e.g. no file in it), before anything is written: the parsing is stopped
    string                      Range_Info; // Range of files decoded or checked, with the counts of files decoded or checked and not decoded or checked
    size_t                      Range_Count = 0; // Files of the image sequence in the range of files

    // Theading relating functions
    void                        ProgressIndicator_Show();
    condition_variable          ProgressIndicator_IsEnd;
    atomic<bool>                ProgressIndicator_IsPaused{ false }; // Written by the question callback, without ProgressIndicator_Mutex
    bool                        ProgressIndicator_Summary = true; // Speed shown at the end, else the progress indicator is erased
    bool                        ProgressIndicator_Shares = false; // Share of each decoder shown, if several decoders are used in parallel
    progress*                   Progress = nullptr; // If set, receives the progress (bytes of the file)

    // Enums
    enum class type
    {
        Block_,
        Block_MaskAddition,
        Track_,
        Track_MaskBase,
        Segment_,
        Attachment_,
        Directory_,
    };

    // Size of the files written or checked, for the statistics
    atomic<uint64_t>            Output_Size{ 0 }; // Filled by the frame writers, except if there is one file for all the tracks
    uint64_t                    Output_Size_Get(); // To be called after Shutdown(), 0 if unknown

    // Info
    string                      RAWcooked_LibraryNameVersion_Get() { if (RAWcooked_LibraryName.empty()) return string(); return RAWcooked_LibraryName + ' ' + RAWcooked_LibraryVersion; }
    uint64_t                    Timestamp_Get() { return ProgressIndicator_Timestamp.load(std::memory_order_relaxed); } // Timestamp of the last parsed block, in ms

private:
    void                        ParseBuffer();
    void                        BufferOverflow();
    void                        Undecodable(matroska_issue::undecodable::code Code) { input_base::Undecodable((error::undecodable::code)Code); }
    void                        Undecodable(matroska_issue::undecodable::code Code, const string& Detail) { input_base::Undecodable((error::undecodable::code)Code, Detail); }
    void                        Unsupported(matroska_issue::unsupported::code Code) { input_base::Unsupported((error::unsupported::code)Code); }

    typedef void (matroska::*call)();
    typedef call(matroska::*name)(uint64_t);

    static const size_t Levels_Max = 16;
    struct levels_struct
    {
        name SubElements;
        uint64_t Offset_End;
    };
    levels_struct Levels[Levels_Max];
    size_t Level;
    bool IsList;

    levels_struct Cluster_Levels[Levels_Max];
    size_t Cluster_Level = (size_t)-1;
    size_t Cluster_Offset = (size_t)-1;
    size_t Element_Begin_Offset;
    bool Element_IsTruncated = false; // Content of the current element not complete (truncated or corrupted file, the error is reported)
    bool Decoding_IsInit = false; // Init done at the first Cluster, else at the end of the parsing (no Cluster)
    bool Decoding_Init();
    void QuickCheck();
    bool Format_Check(size_t TrackPos); // Returns true if the source files can not be restored from the stream
    void FirstBlock_Find(size_t TrackPos, const uint8_t*& Data, size_t& Size);
    void NotRestorable(track_info* Track); // The source files of the track can not be restored from it (the error is already reported), they are not decoded
    bool Compound_IsNotDecoded = false; // Same, file with the content of all the tracks
    void Decoded_Size_Compute();
    void Decoded_Files_Compute();
    string OutputDirectory_Parent; // Directory which holds the output directory (with a path separator at its end, empty for the current directory), if OutputDirectory_MayBeTop
    string OutputDirectory_Name; // Name of the output directory, if OutputDirectory_MayBeTop
    bool OutputDirectory_IsTopOf(const string& Name) const; // True if the first directory of the file name has the name of the output directory
    void OutputDirectory_Find();

    // SeekHead, for finding the attachments after the clusters (e.g. added by another tool)
    size_t Segment_Offset = (size_t)-1; // Start of the Segment content, SeekHead positions are relative to it
    bool Attachments_IsParsed = false;
    bool SeekHead_IsParsed = false;
    bool SeekHead_HasSeekHead = false; // Another SeekHead is referenced, so the list of elements may be incomplete
    uint64_t SeekHead_Attachments = (uint64_t)-1; // Position of the attachments
    uint64_t Seek_ID = 0;
    uint64_t Seek_Position = (uint64_t)-1;
    void Seek_Set();

    #define MATROSKA_ELEMENT(_NAME) \
        void _NAME(); \
        call SubElements_##_NAME(uint64_t Name);

    #define MATROSKA_ELEM_XY(_NAME, _X, _Y) \
        void _NAME##_X##_Y() { Segment_Attachments_AttachedFile_FileData_RawCookedxxx_yyy(reversibility::element::_Y, type::_X); } \
        call SubElements_##_NAME##_X##_Y(uint64_t Name);

    #define MATROSKA_ELEM_FS(_NAME, _X, _Y) \
        void _NAME##_X##_Y() { Segment_Attachments_AttachedFile_FileData_RawCookedxxx_FileSystem(file_metadata::_Y, type::_X); } \
        call SubElements_##_NAME##_X##_Y(uint64_t Name);
    #define MATROSKA_ELEM_FS_ALL(_NAME, _X) \
        MATROSKA_ELEM_FS(_NAME, _X, ModificationTime) \
        MATROSKA_ELEM_FS(_NAME, _X, AccessTime) \
        MATROSKA_ELEM_FS(_NAME, _X, CreationTime) \
        MATROSKA_ELEM_FS(_NAME, _X, UserId) \
        MATROSKA_ELEM_FS(_NAME, _X, GroupId) \
        MATROSKA_ELEM_FS(_NAME, _X, Permissions) \
        MATROSKA_ELEM_FS(_NAME, _X, Attributes)

    MATROSKA_ELEMENT(_);
    MATROSKA_ELEMENT(Segment);
    MATROSKA_ELEMENT(Segment_Attachments);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileName);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedDirectory);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_FileName);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileHash);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileName);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileSize);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_InData);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedBlock);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_, FileName);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_, AfterData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_, BeforeData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_, InData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_MaskAddition, FileName);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_MaskAddition, AfterData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_MaskAddition, BeforeData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_MaskAddition, InData);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileHash);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileSize);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryName);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryVersion);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment_PathSeparator);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileHash);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileSize);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Segment_, FileName);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Segment_, InData);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedTrack);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_, FileName);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_, AfterData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_, BeforeData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_, InData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_MaskBase, AfterData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_MaskBase, BeforeData);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_MaskBase, FileName);
    MATROSKA_ELEM_XY(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_MaskBase, InData);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedTrack_FileHash);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryName);
    MATROSKA_ELEMENT(Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryVersion);
    MATROSKA_ELEM_FS_ALL(Segment_Attachments_AttachedFile_FileData_RawCooked, Attachment_)
    MATROSKA_ELEM_FS_ALL(Segment_Attachments_AttachedFile_FileData_RawCooked, Directory_)
    MATROSKA_ELEM_FS_ALL(Segment_Attachments_AttachedFile_FileData_RawCooked, Block_)
    MATROSKA_ELEM_FS_ALL(Segment_Attachments_AttachedFile_FileData_RawCooked, Segment_)
    MATROSKA_ELEM_FS_ALL(Segment_Attachments_AttachedFile_FileData_RawCooked, Track_)
    MATROSKA_ELEMENT(Segment_SeekHead);
    MATROSKA_ELEMENT(Segment_SeekHead_Seek);
    MATROSKA_ELEMENT(Segment_SeekHead_Seek_SeekID);
    MATROSKA_ELEMENT(Segment_SeekHead_Seek_SeekPosition);
    MATROSKA_ELEMENT(Segment_Cluster);
    MATROSKA_ELEMENT(Segment_Cluster_BlockGroup);
    MATROSKA_ELEMENT(Segment_Cluster_BlockGroup_Block);
    MATROSKA_ELEMENT(Segment_Cluster_SimpleBlock);
    MATROSKA_ELEMENT(Segment_Cluster_Timestamp);
    MATROSKA_ELEMENT(Segment_Info);
    MATROSKA_ELEMENT(Segment_Info_TimestampScale);
    MATROSKA_ELEMENT(Segment_Tracks);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_CodecID);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_CodecPrivate);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_DefaultDuration);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_TrackNumber);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_Video);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_Video_PixelWidth);
    MATROSKA_ELEMENT(Segment_Tracks_TrackEntry_Video_PixelHeight);
    MATROSKA_ELEMENT(Void);

    string                      RAWcooked_LibraryName;
    string                      RAWcooked_LibraryVersion;
    reversibility*              ReversibilityData = nullptr;
    vector<track_info*>         TrackInfo;
    size_t                      TrackInfo_Pos;
    track_info*                 Output_Track = nullptr; // Track with a possible frame output in another thread
    shared_ptr<block_pool>      Block_Pool; // Buffers for copies of frame data
    void                        Output_Wait();
    vector<uint64_t>            TrackInfo_Numbers; // TrackNumber declared by each TrackEntry (same index as TrackInfo), the position + 1 if not declared
    bool                        TrackNumbers_ArePositions = true; // All declared track numbers are the positions + 1 (fast path)
    size_t                      TrackNumber_Find(uint64_t TrackNumber) const; // Index in TrackInfo, or SIZE_MAX
    string                      AttachedFile_FileName;
    enum flags
    {
        IsInFromAttachments, // Has both name and size
        ReversibilityFileHasName,
        ReversibilityFileHasSize,
        ReversibilityFileHasContent, // Content expected in the reversibility data (version 2), not in an attachment
        Flags_Max
    };
    struct attached_file
    {
        uint64_t                FileSizeFromReversibilityFile = 0;
        uint64_t                FileSizeFromAttachments = 0;
        bitset<Flags_Max>       Flags;
        file_metadata           Metadata; // File system metadata from the reversibility data
        bool                    IsWrittenWithoutMetadata = false; // Created by the decoding before its file system metadata was known (restored at the end)
    };
    map<string, attached_file>  AttachedFiles;
    struct directory
    {
        string                  Name; // Sanitized, empty if not valid
        file_metadata           Metadata; // File system metadata from the reversibility data
    };
    vector<directory>           Directories; // Directories of the encoded directory, created (also if empty) by the decoding with their file system metadata, as ZIP archivers do
    set<string>                 AttachedFile_FileNames_IsHash; // Store the files detected as being hash file
    bool                        FileNames_AreLegacy = false; // Names in the ANSI code page of a previous version on Windows, detected from the names of attachments
    vector<string>              AttachedFile_FileNames_Empty; // Files with a size of 0 and a name not in UTF-8, created after the parsing of the names of all attachments
    enum reversibility_compat
    {
        Compat_Modern,
        Compat_21_09, // DPX with 8-bit or 16-bit components: the content is without the padding of the lines
        Compat_18_10_1,
    };
    reversibility_compat        ReversibilityCompat = Compat_Modern;
    bool                        IsRejected = false; // Reversibility data is not supported, parsing is stopped and there is no final check
    ThreadPool*                 FramesPool = nullptr;
    frame_writer*               FrameWriter_Template;
    bool                        RAWcooked_FileNameIsValid;
    uint64_t                    Cluster_Timestamp;
    uint64_t                    TimestampScale = 1000000; // Nanoseconds per unit of the timestamps
    bool                        Shutdown_IsDone = false;

    // Range of files: frames of the image sequence out of the range are skipped (the reversibility data goes to the next frame), the other
    // tracks are not decoded, the attachments are written after the check of the first frame of the range
    track_info*                 Range_Track = nullptr; // Track of the image sequence
    vector<bool>                Range_IsSelected; // Frames of the image sequence in the range, by position
    size_t                      Range_Last = 0; // Position of the last frame in the range
    bool                        Range_CanStop = false; // The rest of the file is not needed after the last frame in the range
    bool                        Range_IsDone = false; // Last frame in the range parsed, the parsing is stopped
    bool                        Attachments_Wait = false; // Attachments are kept until the check of the first frame in the range of files, or until OutputDirectory_Find()
    struct waiting_attachment
    {
        string                  Name;
        buffer                  Content;
        bool                    IsEmpty;
    };
    vector<waiting_attachment>  Attachments_Waiting;
    bool                        Range_Init(); // Frames in the range, true if the range is refused
    void                        Range_Refuse(const string& Message);
    void                        Attachments_Write();

    // Progress indicator, values published by the parser for the progress indicator thread
    size_t                      ProgressIndicator_Total = 0; // Not modified during the life of the thread
    std::atomic<size_t>         ProgressIndicator_Offset{ 0 };
    std::atomic<uint64_t>       ProgressIndicator_Timestamp{ 0 };
    std::mutex                  ProgressIndicator_Mutex; // The end is notified under it, the thread tests the end under it before a wait (else it could start a wait after the notification)

    //Utils
    void                        ProcessBlock();
    bool                        Uncompress(buffer& Buffer); // true if not readable
    void                        Segment_Attachments_AttachedFile_FileData_RawCookedxxx_yyy(reversibility::element Element, type Type);
    void                        Segment_Attachments_AttachedFile_FileData_RawCookedxxx_FileSystem(file_metadata::field Field, type Type);
    void                        AttachedFile_Write(const string& Name, const buffer_view& Content, bool IsEmpty = false); // Writes or checks the file of an attachment, with its file system metadata if known
    void                        StoreFromCurrentToEndOfElement(buffer& Output);
    void                        RejectIncompatibleVersions();
    void                        Reject(matroska_issue::undecodable::code Code);
    bool                        UnknownSize(uint64_t Name, uint64_t Size);
    void                        BiggerSize(uint64_t End, bool IsHeader = false);
    bool                        BiggerSize_IsReported = false;
    void                        End();
    input_base_uncompressed_compound* InitOutput_Find();
    input_base_uncompressed_compound* InitOutput(input_base_uncompressed_compound* PotentialParser, raw_frame::flavor Flavor);
};

//---------------------------------------------------------------------------
#endif
