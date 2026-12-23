/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>
extern "C"
{
#include "md5.h"
}
#include "zlib.h"
#include "Lib/Compressed/Matroska/Matroska.h"
#include "Lib/CoDec/Wrapper.h"
#include "Lib/Utils/Trace/Trace.h"
#include "Lib/Utils/FileIO/FileWriter.h"
#include "Lib/Utils/FileIO/FileChecker.h"
#include "Lib/Compressed/RAWcooked/Reversibility.h"
#include "Lib/Compressed/RAWcooked/Track.h"
#include "Lib/Uncompressed/AVI/AVI.h"
#include "Lib/Uncompressed/HashSum/HashSum.h"
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreorder"
#endif
#include "ThreadPool.h"
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Errors

namespace matroska_issue {

namespace undecodable
{

static const char* MessageText[] =
{
    "file smaller than expected",
    "segment size is set as unknown, maybe due to partial encoding",
    "segment end offset is bigger than file size, maybe due to truncated file",
    "Unreadable output file header",
    "RAWcooked reversibility data (path separator other than / is not supported)",
    "RAWcooked reversibility data (version not supported)",
    "element end offset is bigger than the one of its parent or than file size, maybe due to truncated or corrupted file",
};

enum code : uint8_t
{
    BufferOverflow,
    UnknownSizeSegment,
    BiggerSizeSegment,
    ReversibilityData_UnreadableFrameHeader,
    ReversibilityData_PathSeparator,
    ReversibilityData_Version,
    BiggerSizeElement,
    Max
};

namespace undecodable { static_assert(Max == sizeof(MessageText) / sizeof(const char*), IncoherencyMessage); }

} // unparsable

const char** ErrorTexts[] =
{
    undecodable::MessageText,
    nullptr,
    nullptr,
    nullptr,
};

static_assert(error::type_Max == sizeof(ErrorTexts) / sizeof(const char**), IncoherencyMessage);

} // matroska_issue

using namespace matroska_issue;

//---------------------------------------------------------------------------
// Hash

// Hash of the whole file, in its own thread: the parser gives the frames to the decoders and must not be slowed down by it
struct output_hash {
    // File_ is the memory map of the whole file, opened as long as this object exists
    output_hash(filemap* File_)
        : File(File_)
        , Map(File_->Hold())
        , Map_Data(File_->Data())
    {
        MD5_Init(&MD5);
        if (Map)
            Thread = thread(&output_hash::Run, this);
    }

    // The data not yet hashed is ignored
    ~output_hash()
    {
        End(true);
        if (Map)
            filemap::Release(Map);
    }

    // Next data of the file is at Buffer + Offset, the address of Buffer changes after a remap
    void Update(const uint8_t* Buffer, size_t Size)
    {
        if (!Map)
        {
            Compute(Buffer + Offset, Size);
            Offset += Size;
            return;
        }

        unique_lock<mutex> Lock(Mutex);
        Offset += Size;
        Condition.notify_all();

        // Not too much data late
        auto Offset_Wanted = min(Late_Offsets[Late_Pos], Offset - min(Offset, (uint64_t)Late_Min));
        Late_Offsets[Late_Pos] = Offset;
        Late_Pos = (Late_Pos + 1) % Late_Count;
        if (Offset_Done < Offset_Wanted)
        {
            TRACE_SCOPE("Wait hash file");
            Condition.wait(Lock, [&] { return Offset_Done >= Offset_Wanted; });
        }
    }

    md5 MD5_Final()
    {
        End(false);
        md5 MD5_Result;
        ::MD5_Final(MD5_Result.data(), &MD5);
        return MD5_Result;
    }

    uint64_t Offset = 0; // End of the data given by the parser
    bool Disabled = false;

private:
    static const size_t Block_Size = 0x100000; // Read then hashed while it is in the cache of the CPU
    // Limit of the late data, the biggest of a count of calls of Update() (1 per frame, or per group of small frames) and of a size:
    // enough for all decoders, not more, else if the hash is slower than the decoders they would slow it down by using all the CPU
    static const size_t Late_Count = 8;
    static const uint64_t Late_Min = 0x1000000;

    void Compute(const uint8_t* Data, size_t Size)
    {
        while (Size)
        {
            auto SizeLong = Size >= (unsigned long)-1 ? (unsigned long)-1 : (unsigned long)Size;
            MD5_Update(&MD5, Data, SizeLong);
            Data += SizeLong;
            Size -= SizeLong;
        }
    }

    void Run()
    {
        trace::ThreadName("Hash file");
        vector<uint8_t> Block(Block_Size);
        unique_lock<mutex> Lock(Mutex);
        for (;;)
        {
            Condition.wait(Lock, [&] { return Offset_Done != Offset || IsEnd; });
            if (IsAborted || Offset_Done == Offset)
                return;
            auto Size = (size_t)min(Offset - Offset_Done, (uint64_t)Block_Size);
            Lock.unlock();
            {
                TRACE_SCOPE("Hash file");
                if (File->Read((size_t)Offset_Done, Block.data(), Size)) // Read from the file if possible (faster than the first access to the memory map)
                    Compute(Map_Data + Offset_Done, Size);
                else
                    Compute(Block.data(), Size);
            }
            Lock.lock();
            Offset_Done += Size;
            Condition.notify_all();
        }
    }

    void End(bool Abort)
    {
        if (!Thread.joinable())
            return;
        {
            lock_guard<mutex> Lock(Mutex);
            IsEnd = true;
            IsAborted = Abort;
        }
        Condition.notify_all();
        Thread.join();
    }

    MD5_CTX MD5;
    filemap* File;
    void* Map; // Memory map kept (not changed by a remap), nullptr if it can not be kept: no thread
    const uint8_t* Map_Data;
    thread Thread;
    mutex Mutex;
    condition_variable Condition;
    uint64_t Offset_Done = 0; // Changed only by the thread
    uint64_t Late_Offsets[Late_Count] = {}; // Offset after each of the last calls of Update(), used only by the parser
    size_t Late_Pos = 0; // Oldest one
    bool IsEnd = false;
    bool IsAborted = false;
};

//---------------------------------------------------------------------------
// Matroska parser

#define ELEMENT_BEGIN(_VALUE) \
matroska::call matroska::SubElements_##_VALUE(uint64_t Name) \
{ \
    switch (Name) \
    { \

#define ELEMENT_CASE(_VALUE,_NAME) \
    case 0x##_VALUE:  Levels[Level].SubElements = &matroska::SubElements_##_NAME;  return &matroska::_NAME;

#define ELEMENT_VOID(_VALUE,_NAME) \
    case 0x##_VALUE:  Levels[Level].SubElements = &matroska::SubElements_Void;  return &matroska::_NAME;


#define ELEMENT_END() \
    default:                        return SubElements_Void(Name); \
    } \
} \

ELEMENT_BEGIN(_)
ELEMENT_CASE( 8538067, Segment)
ELEMENT_CASE(    7263, Segment_Attachments_AttachedFile_FileData)
ELEMENT_END()

ELEMENT_BEGIN(Segment)
ELEMENT_CASE( 14D9B74, Segment_SeekHead)
ELEMENT_CASE( 941A469, Segment_Attachments)
ELEMENT_CASE( F43B675, Segment_Cluster)
ELEMENT_CASE( 549A966, Segment_Info)
ELEMENT_CASE( 654AE6B, Segment_Tracks)
ELEMENT_END()

ELEMENT_BEGIN(Segment_SeekHead)
ELEMENT_CASE(     DBB, Segment_SeekHead_Seek)
ELEMENT_END()

ELEMENT_BEGIN(Segment_SeekHead_Seek)
ELEMENT_VOID(    13AB, Segment_SeekHead_Seek_SeekID)
ELEMENT_VOID(    13AC, Segment_SeekHead_Seek_SeekPosition)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments)
ELEMENT_CASE(    21A7, Segment_Attachments_AttachedFile)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile)
ELEMENT_VOID(     66E, Segment_Attachments_AttachedFile_FileName)
ELEMENT_CASE(     65C, Segment_Attachments_AttachedFile_FileData)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData)
ELEMENT_CASE(    7261, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment)
ELEMENT_CASE(    7273, Segment_Attachments_AttachedFile_FileData_RawCookedSegment)
ELEMENT_CASE(    7274, Segment_Attachments_AttachedFile_FileData_RawCookedTrack)
ELEMENT_CASE(    7262, Segment_Attachments_AttachedFile_FileData_RawCookedBlock)
ELEMENT_CASE(    7264, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData_RawCookedAttachment)
ELEMENT_VOID(      20, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileHash)
ELEMENT_VOID(      10, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileName)
ELEMENT_VOID(       5, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_InData)
ELEMENT_VOID(      30, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileSize)
ELEMENT_VOID(      40, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_ModificationTime)
ELEMENT_VOID(      41, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_AccessTime)
ELEMENT_VOID(      42, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_CreationTime)
ELEMENT_VOID(      43, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_UserId)
ELEMENT_VOID(      44, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_GroupId)
ELEMENT_VOID(      45, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_Permissions)
ELEMENT_VOID(      46, Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_Attributes)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData_RawCookedDirectory)
ELEMENT_VOID(      10, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_FileName)
ELEMENT_VOID(      40, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_ModificationTime)
ELEMENT_VOID(      41, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_AccessTime)
ELEMENT_VOID(      42, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_CreationTime)
ELEMENT_VOID(      43, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_UserId)
ELEMENT_VOID(      44, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_GroupId)
ELEMENT_VOID(      45, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_Permissions)
ELEMENT_VOID(      46, Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_Attributes)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData_RawCookedBlock)
ELEMENT_VOID(       2, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_AfterData)
ELEMENT_VOID(       1, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_BeforeData)
ELEMENT_VOID(       5, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_InData)
ELEMENT_VOID(      20, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileHash)
ELEMENT_VOID(      10, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileName)
ELEMENT_VOID(      30, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileSize)
ELEMENT_VOID(      40, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_ModificationTime)
ELEMENT_VOID(      41, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_AccessTime)
ELEMENT_VOID(      42, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_CreationTime)
ELEMENT_VOID(      43, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_UserId)
ELEMENT_VOID(      44, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_GroupId)
ELEMENT_VOID(      45, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_Permissions)
ELEMENT_VOID(      46, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_Attributes)
ELEMENT_VOID(       4, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_MaskAdditionAfterData)
ELEMENT_VOID(       3, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_MaskAdditionBeforeData)
ELEMENT_VOID(      11, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_MaskAdditionFileName)
ELEMENT_VOID(       6, Segment_Attachments_AttachedFile_FileData_RawCookedBlock_MaskAdditionInData)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData_RawCookedSegment)
ELEMENT_VOID(      70, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryName)
ELEMENT_VOID(      71, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryVersion)
ELEMENT_VOID(      72, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_PathSeparator)
ELEMENT_VOID(       5, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_InData)
ELEMENT_VOID(      20, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileHash)
ELEMENT_VOID(      10, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileName)
ELEMENT_VOID(      30, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileSize)
ELEMENT_VOID(      40, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_ModificationTime)
ELEMENT_VOID(      41, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_AccessTime)
ELEMENT_VOID(      42, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_CreationTime)
ELEMENT_VOID(      43, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_UserId)
ELEMENT_VOID(      44, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_GroupId)
ELEMENT_VOID(      45, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_Permissions)
ELEMENT_VOID(      46, Segment_Attachments_AttachedFile_FileData_RawCookedSegment_Attributes)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Attachments_AttachedFile_FileData_RawCookedTrack)
ELEMENT_VOID(       2, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_AfterData)
ELEMENT_VOID(       1, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_BeforeData)
ELEMENT_VOID(       5, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_InData)
ELEMENT_VOID(      20, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_FileHash)
ELEMENT_VOID(      40, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_ModificationTime)
ELEMENT_VOID(      41, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_AccessTime)
ELEMENT_VOID(      42, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_CreationTime)
ELEMENT_VOID(      43, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_UserId)
ELEMENT_VOID(      44, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_GroupId)
ELEMENT_VOID(      45, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_Permissions)
ELEMENT_VOID(      46, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_Attributes)
ELEMENT_VOID(      10, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_FileName)
ELEMENT_VOID(      70, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryName)
ELEMENT_VOID(      71, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryVersion)
ELEMENT_VOID(       4, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_MaskBaseAfterData)
ELEMENT_VOID(       3, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_MaskBaseBeforeData)
ELEMENT_VOID(      11, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_MaskBaseFileName)
ELEMENT_VOID(       6, Segment_Attachments_AttachedFile_FileData_RawCookedTrack_MaskBaseInData)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Cluster)
ELEMENT_CASE(      20, Segment_Cluster_BlockGroup)
ELEMENT_VOID(      23, Segment_Cluster_SimpleBlock)
ELEMENT_VOID(      67, Segment_Cluster_Timestamp)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Cluster_BlockGroup)
ELEMENT_VOID(      21, Segment_Cluster_BlockGroup_Block)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Info)
ELEMENT_VOID(   AD7B1, Segment_Info_TimestampScale)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Tracks)
ELEMENT_CASE(      2E, Segment_Tracks_TrackEntry)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Tracks_TrackEntry)
ELEMENT_VOID(       6, Segment_Tracks_TrackEntry_CodecID)
ELEMENT_VOID(    23A2, Segment_Tracks_TrackEntry_CodecPrivate)
ELEMENT_VOID(   3E383, Segment_Tracks_TrackEntry_DefaultDuration)
ELEMENT_VOID(      57, Segment_Tracks_TrackEntry_TrackNumber)
ELEMENT_CASE(      60, Segment_Tracks_TrackEntry_Video)
ELEMENT_END()

ELEMENT_BEGIN(Segment_Tracks_TrackEntry_Video)
ELEMENT_VOID(      30, Segment_Tracks_TrackEntry_Video_PixelWidth)
ELEMENT_VOID(      3A, Segment_Tracks_TrackEntry_Video_PixelHeight)
ELEMENT_END()

//---------------------------------------------------------------------------
// Glue
void matroska_ProgressIndicator_Show(matroska* M)
{
    M->ProgressIndicator_Show();
}

//---------------------------------------------------------------------------
matroska::matroska(const string& OutputDirectoryName, user_mode* Mode, ask_callback Ask_Callback, ThreadPool* Pool, errors* Errors_Source) :
    input_base(Errors_Source, Parser_Matroska),
    FramesPool(Pool),
    FrameWriter_Template(new frame_writer(OutputDirectoryName, Mode, Ask_Callback, this, Errors_Source))
{
}

//---------------------------------------------------------------------------
matroska::~matroska()
{
    Shutdown();
    if (FileMap2 && FileMap != FileMap2)
        delete FileMap; // File map of the clusters with a buffered read, see Segment_Cluster()
    delete Hashes_FromRAWcooked;
    delete Hashes_FromAttachments;
    delete FrameWriter_Template;
    delete ReversibilityData;
}

//---------------------------------------------------------------------------
void matroska::Shutdown()
{
    if (Shutdown_IsDone)
        return; // Already done, e.g. before the destructor for getting the results of the checks
    Shutdown_IsDone = true;

    // Range of files without a frame in the file (e.g. truncated file), or no reversibility data for finding the directory of the files, the attachments are written
    if (Attachments_Wait && (Decoding_IsInit || !Range) && !Decoders_AreMissing && !IsRejected)
        Attachments_Write();

    // Tracks
    for (size_t i = 0; i < TrackInfo.size(); i++)
    {
        track_info* TrackInfo_Current = TrackInfo[i];
        if (Decoders_AreMissing || IsRejected)
        {
            // Parsing stopped, no check of the frames
            TrackInfo_Current->Output_End();
            TrackInfo_Current->Output_Wait();
        }
        else
            TrackInfo_Current->End(i);
        delete TrackInfo_Current;
    }
    TrackInfo.clear();
    if (!IsRejected)
        End();

    // Hashes, not checked if parsing is stopped
    if ((Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch]) && Hashes_FromRAWcooked && !Decoders_AreMissing && !IsRejected)
    {
        if (ReversibilityCompat > Compat_18_10_1)
            Hashes_FromRAWcooked->RemoveEmptyFiles();
        Hashes_FromRAWcooked->Finish();
    }
    if (Actions[Action_Conch] && Hashes_FromAttachments && !Decoders_AreMissing && !IsRejected)
    {
        Hashes_FromAttachments->RemoveEmptyFiles(); // Attachments don't have files with a size of 0
        Hashes_FromAttachments->Finish();
    }
    delete OutputHash;
    OutputHash = nullptr;

    // Threads
    if (FramesPool)
    {
        FramesPool->shutdown();
        FramesPool = nullptr;
    }

    // Check, not done if the reversibility data is rejected (the attachments are not all known)
    if (Errors && !IsRejected)
    {
        // Name not in UTF-8 in the reversibility data (ANSI code page of a previous version on Windows) and in UTF-8 in the attachment, if the attachment is after the reversibility data (else already done during the parsing)
        for (auto AttachedFile = AttachedFiles.begin(); AttachedFile != AttachedFiles.end();)
        {
            if (AttachedFile->second.Flags[ReversibilityFileHasName] && !AttachedFile->second.Flags[IsInFromAttachments])
            {
                auto Name = AttachedFile->first;
                if (FileName_LegacyToUTF8(Name))
                {
                    auto Attachment = AttachedFiles.find(Name);
                    if (Attachment != AttachedFiles.end() && Attachment->second.Flags[IsInFromAttachments] && !Attachment->second.Flags[ReversibilityFileHasName])
                    {
                        Attachment->second.Flags |= AttachedFile->second.Flags;
                        Attachment->second.FileSizeFromReversibilityFile = AttachedFile->second.FileSizeFromReversibilityFile;
                        AttachedFile = AttachedFiles.erase(AttachedFile);
                        continue;
                    }
                }
            }
            ++AttachedFile;
        }

        bool ReversibilityFileHasNames = false;
        for (const auto& AttachedFile : AttachedFiles)
        {
            if (AttachedFile.second.Flags[ReversibilityFileHasName])
            {
                if (ReversibilityCompat >= Compat_18_10_1 && !AttachedFile_FileNames_IsHash.empty()) // In previous versions hash files were not listed in reversibility file
                {
                    for (const auto& Name : AttachedFile_FileNames_IsHash)
                        AttachedFiles[Name].Flags.set(ReversibilityFileHasName); // Fake
                    AttachedFile_FileNames_IsHash.clear();
                }

                ReversibilityFileHasNames = true;
            }
        }

        for (const auto& AttachedFile : AttachedFiles)
        {
            if (AttachedFile.second.Flags[ReversibilityFileHasName])
            {
                if (AttachedFile.second.Flags[IsInFromAttachments])
                {
                    if (AttachedFile.second.Flags[ReversibilityFileHasSize] && AttachedFile.second.FileSizeFromReversibilityFile != AttachedFile.second.FileSizeFromAttachments)
                        Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)(filechecker_issue::undecodable::FileComparison), AttachedFile.first);
                }
                else
                {
                    if (AttachedFile.second.Flags[ReversibilityFileHasSize] && AttachedFile.second.FileSizeFromReversibilityFile) // If no size info it is impossible to know if attachment should be present (size of 0) or not (size not of 0)
                        Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)(filechecker_issue::undecodable::Attachment_Compressed_Missing), AttachedFile.first);
                }
            }
            else
            {
                if (AttachedFile.second.Flags[IsInFromAttachments])
                {
                    if (ReversibilityFileHasNames)
                        Attachments_NotListed.push_back(AttachedFile.first); // Not checked (e.g. added by another tool after the encoding), shown as info
                }
                else
                {
                    // Should never happen
                    Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)(filechecker_issue::undecodable::Attachment_Compressed_Missing), AttachedFile.first);
                    Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)(filechecker_issue::undecodable::Attachment_Compressed_Extra), AttachedFile.first);
                }
            }
        }
    }
}

//---------------------------------------------------------------------------
matroska::call matroska::SubElements_Void(uint64_t /*Name*/)
{
    Levels[Level].SubElements = &matroska::SubElements_Void; return &matroska::Void;
}

//---------------------------------------------------------------------------
void matroska::ParseBuffer()
{
    if (Buffer.Size() < 4 || Buffer[0] != 0x1A || Buffer[1] != 0x45 || Buffer[2] != 0xDF || Buffer[3] != 0xA3)
        return;
                                                                                                    
    Buffer_Offset = 0;
    Level = 0;
    if (IsQuickCheck())
    {
        // Nothing about the content of the files
        Actions.set(Action_Conch, false);
        Actions.set(Action_Coherency, false);
    }
    if ((Actions[Action_Decode] || Actions[Action_Check]) && Actions[Action_ComputeOutputHash])
        OutputHash = new output_hash(FileMap);

    // Progress indicator
    Cluster_Timestamp = 0;
    ProgressIndicator_Total = Buffer.Size(); // Size is kept by remaps
    ProgressIndicator_Offset = 0;
    ProgressIndicator_Timestamp = 0;
    if (Progress)
    {
        Progress->Current = 0;
        Progress->Total = Buffer.Size();
    }
    thread* ProgressIndicator_Thread = {};
    if (!Quiet)
        ProgressIndicator_Thread=new thread(matroska_ProgressIndicator_Show, this);
    
    // Config
    if (!Actions[Action_Decode])
        FrameWriter_Template->Mode.set(frame_writer::NoWrite);
    if (NoOutputCheck)
        FrameWriter_Template->Mode.set(frame_writer::NoOutputCheck);
    if (RestoreOwner)
        FrameWriter_Template->Mode.set(frame_writer::RestoreOwner);
    if (Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch] || Actions[Action_Info])
        Hashes_FromRAWcooked = new hashes(Errors);
    if (Actions[Action_Conch] || Actions[Action_Info])
    {
        Hashes_FromAttachments = new hashes(Errors);
        Hashes_FromAttachments->Excluded = Excluded;
    }
    if (OutputDirectory_MayBeTop)
        OutputDirectory_MayBeTop = Actions[Action_Check] && !Actions[Action_Decode] && !NoOutputCheck && Directory_Split(FrameWriter_Template->BaseDirectory_Get(), OutputDirectory_Parent, OutputDirectory_Name);
    if (Range && (Actions[Action_Decode] || Actions[Action_Check]))
        Attachments_Wait = true; // Nothing is written or checked before the checks of the range of files
    else
        Range = nullptr;

    Levels[Level].Offset_End = Buffer.Size();
    Levels[Level].SubElements = &matroska::SubElements__;
    Level++;

    size_t Buffer_Offset_LowerLimit = 0; // Used for indicating the system that we'll not need anymore memory below this value 

    while (Buffer_Offset < Buffer.Size())
    {
        Element_Begin_Offset = Buffer_Offset;
        uint64_t Name = Get_EB();
        uint64_t Size = Get_EB();
        if (Buffer_Offset > Levels[Level - 1].Offset_End)
        {
            // Element header (ID and size) beyond the end of its parent: corrupted, ignored
            uint64_t Header_End = Buffer_Offset;
            Buffer_Offset = Levels[Level - 1].Offset_End;
            Name = 0;
            Size = 0;
            BiggerSize(Header_End, true);
        }
        Element_IsTruncated = false;
        if (Size <= Levels[Level - 1].Offset_End - Buffer_Offset)
            Levels[Level].Offset_End = Buffer_Offset + Size;
        else if (UnknownSize(Name, Size))
            break; // Problem, we stop
        else
            Element_IsTruncated = true;
        call Call = (this->*Levels[Level - 1].SubElements)(Name);
        if (Element_IsTruncated && Levels[Level].SubElements == &matroska::SubElements_Void && Call != &matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_InData)
        {
            // Value or data not complete (e.g. the first bytes of a name, of a time or of a frame): not used, a partial value would be used as a
            // valid one (e.g. a directory created with a part of its name or with wrong permissions); the content of an attachment is an exception,
            // its available part is written
            if (Size == (uint64_t)-1)
                BiggerSize(Size); // Unknown size, not valid for an element without sub-elements
            Call = &matroska::Void;
        }
        if (Call != &matroska::Segment_Cluster && Call != &matroska::Segment_Cluster_Timestamp && Call != &matroska::Segment_Cluster_SimpleBlock && Call != &matroska::Segment_Cluster_BlockGroup && Call != &matroska::Segment_Cluster_BlockGroup_Block && Call != &matroska::Void)
            Output_Wait(); // Only blocks are parsed during the output of a frame in another thread
        IsList = false;
        (this->*Call)();
        if (Decoders_AreMissing || IsRejected)
        {
            // Parsing stopped, the rest of the file is not read (no remap, no hash of the file)
            Actions[Action_Hash] = false;
            delete OutputHash;
            OutputHash = nullptr;
            break;
        }
        if (Range_IsDone)
            break; // Last frame of the range of files, the rest of the file is not needed
        if (!IsList)
            Buffer_Offset = Levels[Level].Offset_End;
        if (Buffer_Offset <= Element_Begin_Offset)
        {
            // Element header (ID and size) not complete at the end of the buffer (truncated or corrupted file, the error is reported), nothing
            // is read: end of the readable content, else the same element would be parsed again forever
            Buffer_Offset = Buffer.Size();
        }
        if (Buffer_Offset < Levels[Level].Offset_End)
            Level++;
        else
        {
            while (Level && Buffer_Offset >= Levels[Level - 1].Offset_End)
            {
                Levels[Level].SubElements = nullptr;
                Level--;
            }
        }

        auto NeedRemap = Buffer_Offset - Buffer_Offset_LowerLimit >= 0x100000; // TODO: when multi-threaded frame decoding is implemented, we need to check that all thread don't need anymore memory below this value 
        
        // Compute MD5 of the whole file
        if (OutputHash && !OutputHash->Disabled)
        {
            auto Hash_Size = Buffer_Offset - OutputHash->Offset;
            if (NeedRemap || Hash_Size >= 0x100000)
            {
                OutputHash->Update(Buffer.Data(), Hash_Size);
            }
        }

        // Check if we can indicate the system that we'll not need anymore memory below this value, without indicating it too much
        if (NeedRemap)
        {
            TRACE_SCOPE("Remap");
            FileMap->Remap(Buffer_Offset, Buffer_Offset + 256 * 1024 * 1024);
            Buffer = *FileMap;
            if (!FileMap2 || FileMap == FileMap2) // Reversibility data is in this file map (the file map of the clusters is another one with a buffered read, see Segment_Cluster())
            {
            if (ReversibilityData)
                ReversibilityData->SetBaseData(Buffer.Data());
            for (const auto& TrackInfo_Current : TrackInfo)
                if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
                    TrackInfo_Current->ReversibilityData->SetBaseData(Buffer.Data());
            }
            Buffer_Offset_LowerLimit = Buffer_Offset;
        }

        if (Cluster_Level != (size_t)-1 && Buffer_Offset >= Buffer.Size() && Cluster_Offset != (size_t)-1 && !RAWcooked_LibraryName.empty())
        {
            memcpy(Levels, Cluster_Levels, sizeof(Levels));
            Level = Cluster_Level;
            Buffer_Offset = Cluster_Offset;
            Cluster_Level = (size_t)-1;
            if (OutputHash)
                OutputHash->Disabled = false;

            FileMap->Remap(Buffer_Offset, 256 * 1024 * 1024);
            Buffer = *FileMap;
            if (ReversibilityData)
                ReversibilityData->SetBaseData(Buffer.Data());
            for (const auto& TrackInfo_Current : TrackInfo)
                if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
                    TrackInfo_Current->ReversibilityData->SetBaseData(Buffer.Data());
            Buffer_Offset_LowerLimit = Buffer_Offset;
        }

        // Progress indicator
        ProgressIndicator_Offset.store(Buffer_Offset, std::memory_order_relaxed);
        if (Progress)
            Progress->Current.store(Buffer_Offset, std::memory_order_relaxed);
    }

    // No Cluster (e.g. all blocks removed by a remux): same init as before the first block, so the parts of the files stored in the reversibility data are output (e.g. the header of a WAV file) and the missing content is detected
    // The reversibility data is still in the buffer: the whole file is mapped until the first Cluster (the buffered read of --io starts there)
    if (!Decoding_IsInit && !RAWcooked_LibraryName.empty() && !Decoders_AreMissing && !IsRejected && !Shutdown_IsDone)
        Decoding_Init();

    // End of the outputs of frames decoded in other threads, so all errors are known at the end of the parsing
    for (auto TrackInfo_Current : TrackInfo)
        TrackInfo_Current->Output_End();
    Output_Wait();
    if (Decoders_Check && !Decoders_Check() && !Decoders_AreMissing)
    {
        Decoders_AreMissing = true; // A decoder may know that it can not be used only during the decoding of the last frames (e.g. Vulkan setup failure), after the parsing of the last block
        Decoders_AreMissing_Progress = 1;
    }

    // Clean up
    if (RAWcooked_LibraryName.empty())
    {
        if (Hashes_FromRAWcooked)
        {
            delete Hashes_FromRAWcooked;
            Hashes_FromRAWcooked = nullptr;
        }
        if (Hashes_FromAttachments)
        {
            delete Hashes_FromAttachments;
            Hashes_FromAttachments = nullptr;
        }
    }

    // Progress indicator
    Buffer_Offset = Buffer.Size();
    {
        lock_guard<mutex> Lock(ProgressIndicator_Mutex); // The thread is waiting or will see the end before a wait
        ProgressIndicator_Offset.store(Buffer_Offset, std::memory_order_relaxed);
    }
    if (Progress)
        Progress->Current.store(Buffer_Offset, std::memory_order_relaxed);
    if (ProgressIndicator_Thread)
    {
        ProgressIndicator_IsEnd.notify_one();
        ProgressIndicator_Thread->join();
        delete ProgressIndicator_Thread;
    }

    // Show MD5
    if (OutputHash && !OutputHash->Disabled)
    {
        OutputHash->Update(Buffer.Data(), Buffer_Offset - OutputHash->Offset);
        auto MD5_Result = OutputHash->MD5_Final();
        std::cout << "\nInfo: Output file MD5 is ";
        for (size_t i = 0; i < MD5_Result.size(); i++)
            std::cout << std::hex << std::setw(2) << std::setfill('0') << (int)MD5_Result[i];
        std::cout << '.' << std::endl;
    }
}

//---------------------------------------------------------------------------
void matroska::BufferOverflow()
{
    Undecodable(undecodable::BufferOverflow);
}

//---------------------------------------------------------------------------
void matroska::Void()
{
}

//---------------------------------------------------------------------------
void matroska::Segment()
{
    SetDetected();
    IsList = true;
    if (Segment_Offset == (size_t)-1)
        Segment_Offset = Buffer_Offset;

    // If decoders are not available
    if (Decoders_Check && !Decoders_Check())
        Decoders_AreMissing = true; // Before any decoding, Decoders_AreMissing_Progress is 0
    if (Decoders_AreMissing)
    {
        Buffer_Offset = Buffer.Size();
        Shutdown();
    }
}

//---------------------------------------------------------------------------
void matroska::Segment_SeekHead()
{
    IsList = true;
    SeekHead_IsParsed = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_SeekHead_Seek()
{
    IsList = true;
    Seek_ID = 0;
    Seek_Position = (uint64_t)-1;
}

//---------------------------------------------------------------------------
static uint64_t Get_UInt(const uint8_t* Data, size_t Size)
{
    uint64_t Value = 0;
    for (size_t i = 0; i < Size && i < 8; i++)
        Value = (Value << 8) | Data[i];
    return Value;
}

//---------------------------------------------------------------------------
void matroska::Segment_SeekHead_Seek_SeekID()
{
    Seek_ID = Get_UInt(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    Seek_Set();
}

//---------------------------------------------------------------------------
void matroska::Segment_SeekHead_Seek_SeekPosition()
{
    Seek_Position = Get_UInt(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    Seek_Set();
}

//---------------------------------------------------------------------------
void matroska::Seek_Set()
{
    switch (Seek_ID)
    {
        case 0x114D9B74: // SeekHead
            SeekHead_HasSeekHead = true;
            break;
        case 0x1941A469: // Attachments
            if (Seek_Position != (uint64_t)-1 && SeekHead_Attachments == (uint64_t)-1)
                SeekHead_Attachments = Seek_Position;
            break;
    }
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments()
{
    IsList = true;
    Attachments_IsParsed = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile()
{
    IsList = true;

    AttachedFile_FileName.clear();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileName()
{
    AttachedFile_FileName.assign((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    FileName_FromStored(AttachedFile_FileName); // UTF-8 from FFmpeg, except e.g. a name not in UTF-8 on Linux (same bytes as in the reversibility data)
    FormatPath(AttachedFile_FileName);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData()
{
    if (Cluster_Offset != (size_t)-1 && Cluster_Level == (size_t)-1)
        return; // After the clusters, already parsed before the parsing of the clusters
    if (Cluster_Offset != (size_t)-1 && Level == 1)
    {
        // RAWcooked element after the Segment (attachments after the clusters, in the Segment, are tested below as the ones before the clusters)
        // This is a RAWcooked file, not intended to be demuxed
        IsList = true;
        TrackInfo_Pos = (size_t)-1;
        if (ReversibilityData)
            ReversibilityData->SetBaseData(Buffer.Data());
        for (const auto& TrackInfo_Current : TrackInfo)
            if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
                TrackInfo_Current->ReversibilityData->SetBaseData(Buffer.Data());

        return;
    }

    bool IsAlpha2, IsEBML;
    if (Levels[Level].Offset_End - Buffer_Offset < 3 || Buffer[Buffer_Offset + 0] != 0x20 || Buffer[Buffer_Offset + 1] != 0x72 || (Buffer[Buffer_Offset + 2] != 0x62 && Buffer[Buffer_Offset + 2] != 0x74))
        IsAlpha2 = false;
    else
        IsAlpha2 = true;
    if (Levels[Level].Offset_End - Buffer_Offset < 4 || Buffer[Buffer_Offset + 0] != 0x1A || Buffer[Buffer_Offset + 1] != 0x45 || Buffer[Buffer_Offset + 2] != 0xDF || Buffer[Buffer_Offset + 3] != 0xA3)
        IsEBML = false;
    else
        IsEBML = true;
    if (IsAlpha2 || IsEBML)
    {
        // This is a RAWcooked file, not intended to be demuxed
        IsList = true;
        TrackInfo_Pos = (size_t)-1;
        if (ReversibilityData)
            ReversibilityData->SetBaseData(Buffer.Data());
        for (const auto& TrackInfo_Current : TrackInfo)
            if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
                TrackInfo_Current->ReversibilityData->SetBaseData(Buffer.Data());

        return;
    }

    if (IsQuickCheck())
        return; // Not needed

    // Test if it is hash file, not if its content is not complete (the error is reported, the available part is written), the hashes of a part
    // of a hash file would be used as valid ones
    if (!Element_IsTruncated)
    //if (!Hashes) // If hashes are provided from elsewhere, they were already tests, not doing the test twice. TODO: test is removed because we need to know if hte file is an hash for older versions, in the future it should be set back for performance
    {
        hashsum HashSum;
        HashSum.HomePath = AttachedFile_FileName;
        HashSum.List = Hashes_FromAttachments;
        HashSum.Parse(buffer_view(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset));
        if (HashSum.IsDetected())
        {
            if (Hashes_FromAttachments)
                Hashes_FromAttachments->Ignore(AttachedFile_FileName);
            AttachedFile_FileNames_IsHash.insert(AttachedFile_FileName);
        }
    }

    // Output file
    if (Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch])
        AttachedFile_Write(AttachedFile_FileName, buffer_view(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset));

    auto& AttachedFile = AttachedFiles[AttachedFile_FileName];
    AttachedFile.FileSizeFromAttachments = Levels[Level].Offset_End - Buffer_Offset;
    AttachedFile.Flags.set(IsInFromAttachments);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment()
{
    if (IsQuickCheck())
        return; // Not needed
    IsList = true;
    AttachedFile_FileName.clear();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedDirectory()
{
    IsList = true;
    Directories.emplace_back();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedDirectory_FileName()
{
    if (Directories.empty())
        return; // Should not happen
    buffer Output;
    Uncompress(Output);
    auto& Name = Directories.back().Name;
    Name.assign((const char*)Output.Data(), Output.Size());
    FileName_FromStored(Name); // Written only by versions storing the names in UTF-8
    FileName_Sanitize(Name);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileHash()
{
    if (!Hashes_FromRAWcooked)
        return; // Not needed
    if (AttachedFile_FileName.empty())
        return; // File name should come first. TODO: support when file name comes after
    if (Levels[Level].Offset_End - Buffer_Offset != 17 || Buffer[Buffer_Offset] != 0x80)
        return; // MD5 support only
    Buffer_Offset++;

    array<uint8_t, 16> Hash;
    memcpy(Hash.data(), Buffer.Data() + Buffer_Offset, Hash.size());
    Hashes_FromRAWcooked->FromHashFile(AttachedFile_FileName, Hash);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileName()
{
    buffer Output;
    Uncompress(Output); // TODO: avoid new/delete
    AttachedFile_FileName.assign((char*)Output.Data(), Output.Size());
    if (AttachedFile_FileName.empty())
        return; // Not valid, ignoring
    FileName_FromStored(AttachedFile_FileName);

    // Name still not in UTF-8 (Linux) and in UTF-8 in the attachment (converted by FFmpeg): file created on Windows by a previous version, all names are in the ANSI code page and are converted to UTF-8 as the names of the attachments, so names of files in a same directory and hashes match
    auto Name = AttachedFile_FileName;
    if (FileName_LegacyToUTF8(Name))
    {
        if (!FileNames_AreLegacy && AttachedFiles.find(AttachedFile_FileName) == AttachedFiles.end())
        {
            auto Attachment = AttachedFiles.find(Name);
            if (Attachment != AttachedFiles.end() && Attachment->second.Flags[IsInFromAttachments] && !Attachment->second.Flags[ReversibilityFileHasName])
            {
                FileNames_AreLegacy = true;
                if (ReversibilityData)
                    ReversibilityData->FileNames_AreLegacy = true;
                for (const auto& TrackInfo_Current : TrackInfo)
                    if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
                        TrackInfo_Current->ReversibilityData->FileNames_AreLegacy = true;
                if (Hashes_FromRAWcooked)
                    Hashes_FromRAWcooked->LegacyNamesToUTF8(); // Hashes already registered
            }
        }
        if (FileNames_AreLegacy)
            AttachedFile_FileName = Name;
    }

    auto& AttachedFile = AttachedFiles[AttachedFile_FileName];
    AttachedFile.Flags.set(ReversibilityFileHasName);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_FileSize()
{
    if (AttachedFile_FileName.empty())
        return; // File name should come first. TODO: support when file name comes after
    uint64_t Size = Levels[Level].Offset_End - Buffer_Offset;
    if (Size > 8)
        return; // Not supported

    uint64_t FileSize = 0;
    for (; Size; Size--)
    {
        FileSize <<= 8;
        FileSize |= Buffer[Buffer_Offset++];
    }
    auto& AttachedFile = AttachedFiles[AttachedFile_FileName];
    AttachedFile.FileSizeFromReversibilityFile = FileSize;
    AttachedFile.Flags.set(ReversibilityFileHasSize);

    // File with a size of 0 are not in attachment, it is created here
    if (!FileSize)
    {
        auto Name = AttachedFile_FileName;
        if (!FileNames_AreLegacy && FileName_LegacyToUTF8(Name))
        {
            AttachedFile_FileNames_Empty.push_back(AttachedFile_FileName); // Name still not in UTF-8 (Linux), created when it is known if names are in the ANSI code page of a previous version on Windows
            return;
        }

        if (Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch])
            AttachedFile_Write(AttachedFile_FileName, buffer_view(), true);
    }
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedAttachment_InData()
{
    buffer Output;
    auto IsNotReadable = Uncompress(Output); // TODO: avoid new/delete
    if (Element_IsTruncated && IsNotReadable)
        return; // Compressed content not complete (the error is reported), nothing readable

    // Test if it is hash file, not if its content is not complete (the error is reported, the available part is written), the hashes of a part
    // of a hash file would be used as valid ones
    if (!Element_IsTruncated)
    //if (!Hashes) // If hashes are provided from elsewhere, they were already tests, not doing the test twice. TODO: test is removed because we need to know if hte file is an hash for older versions, in the future it should be set back for performance
    {
        hashsum HashSum;
        HashSum.HomePath = AttachedFile_FileName;
        HashSum.List = Hashes_FromAttachments;
        HashSum.Parse(buffer_view(Output.Data(), Output.Size()));
        if (HashSum.IsDetected())
        {
            if (Hashes_FromAttachments)
                Hashes_FromAttachments->Ignore(AttachedFile_FileName);
            AttachedFile_FileNames_IsHash.insert(AttachedFile_FileName);
        }
    }

    // Output file
    if (Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch])
        AttachedFile_Write(AttachedFile_FileName, buffer_view(Output.Data(), Output.Size()));

    auto& AttachedFile = AttachedFiles[AttachedFile_FileName];
    AttachedFile.FileSizeFromAttachments = Output.Size();
    AttachedFile.Flags.set(IsInFromAttachments);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedBlock()
{
    IsList = true;

    TrackInfo[TrackInfo_Pos]->ReversibilityData->NewFrame();
    RAWcooked_FileNameIsValid = false;
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileHash()
{
    if (!Hashes_FromRAWcooked)
        return; // Not needed
    if (!RAWcooked_FileNameIsValid)
        return; // File name should come first. TODO: support when file name comes after
    if (Levels[Level].Offset_End - Buffer_Offset != 17 || Buffer[Buffer_Offset] != 0x80)
        return; // MD5 support only
    Buffer_Offset++;

    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];

    array<uint8_t, 16> Hash;
    memcpy(Hash.data(), Buffer.Data() + Buffer_Offset, Hash.size());
    Hashes_FromRAWcooked->FromHashFile(TrackInfo_Current->ReversibilityData->Data(reversibility::element::FileName, TrackInfo_Current->ReversibilityData->Count() - 1), Hash);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedBlock_FileSize()
{
    uint64_t Value = 0;
    for (uint64_t Size = Levels[Level].Offset_End - Buffer_Offset; Size; Size--)
    {
        Value <<= 8;
        Value |= Buffer[Buffer_Offset++];
    }

    TrackInfo[TrackInfo_Pos]->ReversibilityData->SetFileSize(Value);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment()
{
    IsList = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryName()
{
    RAWcooked_LibraryName = string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    RejectIncompatibleVersions();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment_LibraryVersion()
{
    RAWcooked_LibraryVersion = string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    RejectIncompatibleVersions();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment_PathSeparator()
{
    string RAWcooked_PathSeparator = string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    if (RAWcooked_PathSeparator != "/")
        Reject(undecodable::ReversibilityData_PathSeparator);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileHash()
{
    if (!Hashes_FromRAWcooked)
        return; // Not needed
    if (!RAWcooked_FileNameIsValid)
        return; // File name should come first. TODO: support when file name comes after
    if (Levels[Level].Offset_End - Buffer_Offset != 17 || Buffer[Buffer_Offset] != 0x80)
        return; // MD5 support only
    Buffer_Offset++;

    if (!ReversibilityData)
    {
        ReversibilityData = new reversibility();
        ReversibilityData->SetBaseData(Buffer.Data());
    }

    array<uint8_t, 16> Hash;
    memcpy(Hash.data(), Buffer.Data() + Buffer_Offset, Hash.size());
    if (NoOutputCheck) // TODO: remove check when hash and output check at same time is supported for Compound output
        Hashes_FromRAWcooked->FromHashFile(ReversibilityData->Data(reversibility::element::FileName, 0), Hash); //TODO: correclty manage hashes
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedSegment_FileSize()
{
    uint64_t Value = 0;
    for (uint64_t Size = Levels[Level].Offset_End - Buffer_Offset; Size; Size--)
    {
        Value <<= 8;
        Value |= Buffer[Buffer_Offset++];
    }

    if (!ReversibilityData)
    {
        ReversibilityData = new reversibility();
        ReversibilityData->SetBaseData(Buffer.Data());
    }

    ReversibilityData->SetFileSize(Value);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedTrack()
{
    IsList = true;

    TrackInfo_Pos++;
    if (TrackInfo_Pos >= TrackInfo.size())
        TrackInfo.push_back(new track_info(FrameWriter_Template, Actions, Errors, FramesPool));
}


//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedTrack_FileHash()
{
    if (!Hashes_FromRAWcooked)
        return; // Not needed
    if (!RAWcooked_FileNameIsValid)
        return; // File name should come first. TODO: support when file name comes after
    if (Levels[Level].Offset_End - Buffer_Offset != 17 || (Buffer[Buffer_Offset] != 0x00 && Buffer[Buffer_Offset] != 0x80)) // Is expected to be EBML encoded but some older version writes only 0x00
        return; // MD5 support only
    Buffer_Offset++;

    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];

    array<uint8_t, 16> Hash;
    memcpy(Hash.data(), Buffer.Data() + Buffer_Offset, Hash.size());
    Hashes_FromRAWcooked->FromHashFile(TrackInfo_Current->ReversibilityData->Data(reversibility::element::FileName), Hash);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryName()
{
    // Note: LibraryName in RawCookedTrack is out of spec (alpha 1&2)
    RAWcooked_LibraryName = string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    RejectIncompatibleVersions();
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedTrack_LibraryVersion()
{
    // Note: LibraryVersion in RawCookedTrack is out of spec (alpha 1&2)
    RAWcooked_LibraryVersion = string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
    RejectIncompatibleVersions();
}

//--------------------------------- ------------------------------------------
void matroska::Segment_Cluster()
{
    if (RAWcooked_LibraryName.empty())
    {
        // No reversibility data before the clusters, it may be after them (e.g. attachments added by another tool): clusters are skipped, and parsed after the reversibility data
        if (Cluster_Offset != (size_t)-1)
            return; // Next clusters, skipped
        memcpy(Cluster_Levels, Levels, sizeof(Levels));
        Cluster_Offset = Element_Begin_Offset;
        Cluster_Level = Level;
        if (OutputHash) {
            OutputHash->Update(Buffer.Data(), Buffer_Offset - OutputHash->Offset);
            OutputHash->Disabled = true;
        }

        // Attachments after the clusters: directly at their position from the SeekHead, else no attachments after the clusters if attachments are already parsed (only 1 Attachments element) or if the SeekHead is complete without attachments, else (no or outdated SeekHead) all clusters are skipped one by one
        auto Segment_End = Levels[Level - 1].Offset_End;
        if (!Attachments_IsParsed && SeekHead_Attachments != (uint64_t)-1 && SeekHead_Attachments < Segment_End - Segment_Offset && Segment_Offset + SeekHead_Attachments > Element_Begin_Offset)
            Levels[Level].Offset_End = Segment_Offset + SeekHead_Attachments;
        else if (Attachments_IsParsed || (SeekHead_Attachments == (uint64_t)-1 && SeekHead_IsParsed && !SeekHead_HasSeekHead))
            Levels[Level].Offset_End = Segment_End;
        return;
    }
    if (Cluster_Level != (size_t)-1)
        return; // Reversibility data after the clusters, clusters are parsed after the end of the parsing of the reversibility data

    IsList = true;

    if (Decoding_Init()) // No file parsing requested, we stop now
    {
        Buffer_Offset = Buffer.Size();
        return;
    }

    Actions[Action_Hash] = false;

    if (!FileMap2)
    {
        // Clusters in another file map with a buffered read (the reversibility data stays in the memory map of the whole file), deleted by the destructor
        FileMap2 = FileMap;
        if (OpenStyle != filemap::method::mmap && !FileName.empty())
        {
            FileMap = new filemap;
            FileMap->Open_ReadMode(FileName, 0, OpenStyle, 0, 256 * 1024 * 1024);
            Buffer = *FileMap;
        }
    }
}

//---------------------------------------------------------------------------
// Init of the outputs and checks, before the first block, or at the end of the parsing if there is no Cluster
// Returns true if no file parsing is requested
bool matroska::Decoding_Init()
{
    const auto IsFirst = !Decoding_IsInit; // This function is called at each cluster
    Decoding_IsInit = true;
    if (IsQuickCheck())
    {
        QuickCheck();
        return true;
    }

    // Attachments with a size of 0 and a name not in UTF-8, names of all attachments are known
    for (auto& Name : AttachedFile_FileNames_Empty)
    {
        auto Name_Stored = Name;
        if (FileNames_AreLegacy)
            FileName_LegacyToUTF8(Name);
        auto AttachedFile = AttachedFiles.find(Name_Stored);
        if (AttachedFile != AttachedFiles.end() && Name != Name_Stored)
            AttachedFiles[Name].Metadata = AttachedFile->second.Metadata; // Metadata stored with the name before its conversion
        if (Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch])
            AttachedFile_Write(Name, buffer_view(), true);
    }
    AttachedFile_FileNames_Empty.clear();

    // All the names are known, no file is compared yet; with a range of files, after its init
    if (!Range)
        OutputDirectory_Find();

    // Check if Hashes check is useful
    if (Hashes_FromRAWcooked)
    {
        if (ReversibilityCompat >= Compat_18_10_1 && !AttachedFile_FileNames_IsHash.empty()) // In previous versions hash files were not listed in reversibility file
        {
            for (const auto& Name : AttachedFile_FileNames_IsHash)
                Hashes_FromRAWcooked->Ignore(Name);
        }

        Hashes_FromRAWcooked->WouldBeError = true;
        Hashes_FromRAWcooked->NotListed_IsInfo = true; // Files not in the reversibility data are not checked (e.g. attachments added by another tool), they are shown as info
        if (!(Actions[Action_Decode] || Actions[Action_Check] || Actions[Action_Conch] || Actions[Action_Info]) || !Hashes_FromRAWcooked->NoMoreHashFiles()) // Kept with --info alone for showing that hashes are present
        {
            delete Hashes_FromRAWcooked;
            Hashes_FromRAWcooked = nullptr;
        }
    }
    if (Actions[Action_Conch] && Hashes_FromAttachments)
    {
        if (!Hashes_FromAttachments->NoMoreHashFiles())
        {
            delete Hashes_FromAttachments;
            Hashes_FromAttachments = nullptr;
        }
    }

    if (Actions[Action_Info])
        Decoded_Files_Compute();
    if (!Actions[Action_Decode] && !Actions[Action_Check] && !Actions[Action_Conch])
    {
        if (Actions[Action_Info])
            Decoded_Size_Compute();
        if (Actions[Action_QuickCheckAfterEncode])
            QuickCheck();
        return true;
    }

    // Range of files, once (this function is called at each cluster)
    if (Range && !Range_Track && Range_Init())
        return true;
    if (Range)
        OutputDirectory_Find();

    // Init
    for (const auto& TrackInfo_Current : TrackInfo)
        if (TrackInfo_Current && !TrackInfo_Current->IsNotDecoded && TrackInfo_Current->Init(Buffer.Data()))
            Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)filechecker_issue::undecodable::Format_Undetected, string());
    if (ReversibilityData && !FrameWriter_Template->Compound)
        InitOutput_Find();

    // Format of the streams
    if (IsFirst)
        for (size_t i = 0; i < TrackInfo.size(); i++)
            if (!TrackInfo[i]->IsNotDecoded && Format_Check(i))
                NotRestorable(TrackInfo[i]);

    return false;
}

//---------------------------------------------------------------------------
// Quick check after an encoding: only the format of the streams, nothing is decoded, no other file is read
void matroska::QuickCheck()
{
    // The errors are for the decoding
    auto Errors_Saved = Errors;
    Errors = nullptr;
    for (const auto& TrackInfo_Current : TrackInfo)
        TrackInfo_Current->Flavor_Init(Buffer.Data());
    if (ReversibilityData)
        InitOutput_Find();
    Errors = Errors_Saved;

    for (size_t i = 0; i < TrackInfo.size(); i++)
        Format_Check(i);
}

//---------------------------------------------------------------------------
// Format of the stream of a track, before the first block
bool matroska::Format_Check(size_t TrackPos)
{
    const auto TrackInfo_Current = TrackInfo[TrackPos];
    const uint8_t* Data = nullptr;
    size_t Size = 0;
    if (TrackInfo_Current->Format_IsPending())
        FirstBlock_Find(TrackPos, Data, Size);
    return TrackInfo_Current->Format_Check(ReversibilityData, Data, Size);
}

//---------------------------------------------------------------------------
// Content of the first block of a track, from the current position (first Cluster), Data is not changed if there is none
void matroska::FirstBlock_Find(size_t TrackPos, const uint8_t*& Data, size_t& Size)
{
    const auto End = min(Buffer.Size(), FileMap ? FileMap->Readable_End() : Buffer.Size());
    auto Pos = Buffer_Offset;
    auto Get = [&](uint64_t& Value) // EBML variable-size integer without its size marker
    {
        if (Pos >= End || !Buffer[Pos])
            return false;
        size_t Value_Size = 1;
        while (!(Buffer[Pos] & (0x80 >> (Value_Size - 1))))
            Value_Size++;
        if (Value_Size > End - Pos)
            return false;
        Value = Buffer[Pos] & (0xFF >> Value_Size);
        for (size_t i = 1; i < Value_Size; i++)
            Value = (Value << 8) | Buffer[Pos + i];
        Pos += Value_Size;
        return true;
    };
    uint64_t Name, Element_Size;
    while (Get(Name) && Get(Element_Size))
    {
        if (Name == 0xF43B675 || Name == 0x20) // Cluster, BlockGroup
            continue; // Its content, the size may be unknown
        if (Element_Size > End - Pos)
            return;
        const auto Element_End = Pos + (size_t)Element_Size;
        uint64_t TrackNumber;
        if ((Name == 0x21 || Name == 0x23) && Get(TrackNumber) && TrackNumber_Find(TrackNumber) == TrackPos && Element_End > Pos + 3) // Block, SimpleBlock
        {
            Pos += 3; // Timestamp, flags
            Data = Buffer.Data() + Pos;
            Size = Element_End - Pos;
            return;
        }
        Pos = Element_End;
    }
}

//---------------------------------------------------------------------------
void matroska::NotRestorable(track_info* Track)
{
    // Not also missing files in the check of the hashes
    auto NotSelected = [&](const reversibility* Data)
    {
        if (!Data || (!Hashes_FromRAWcooked && !Hashes_FromAttachments))
            return;
        const auto Count = Data->Unique() ? 1 : Data->Count();
        for (size_t i = 0; i < Count; i++)
        {
            string Name = Data->Data(reversibility::element::FileName, i);
            if (Hashes_FromRAWcooked)
                Hashes_FromRAWcooked->NotSelected(Name);
            FormatPath(Name);
            if (Hashes_FromAttachments)
                Hashes_FromAttachments->NotSelected(Name);
        }
    };

    Track->IsNotDecoded = true;
    NotSelected(Track->ReversibilityData);
    if (FrameWriter_Template->Compound)
    {
        // The other tracks are in the same file
        for (const auto& TrackInfo_Current : TrackInfo)
            TrackInfo_Current->IsNotDecoded = true;
        NotSelected(ReversibilityData);
        Compound_IsNotDecoded = true;
    }
    if (Track == Range_Track)
    {
        // No file is decoded
        Range_Info.clear();
        Range_Count = 0;
        Range_IsDone = Range_CanStop;
    }
}

//---------------------------------------------------------------------------
// Frame number of a file as in its name (e.g. 0086000), or its name if it has no frame number
static string Range_NumberText(const string& Name)
{
    size_t Number_Pos, Number_Size;
    if (!FileName_FrameNumber(Name, Number_Pos, Number_Size))
        return Name;
    return Name.substr(Number_Pos, Number_Size);
}

//---------------------------------------------------------------------------
// A time of a range of files selects the file displayed at this time, or the next file if the time is 1/Range_TimeRounding of a frame or
// less before it (rounding error, e.g. a time with 3 decimals)
static const uint64_t Range_TimeRounding = 16;

//---------------------------------------------------------------------------
static string Range_CountText(size_t Count, const char* Name)
{
    return to_string(Count) + ' ' + Name + (Count > 1 ? "s" : "");
}

//---------------------------------------------------------------------------
// Frames of the image sequence in the range of files, the other tracks are not decoded; before the init of the tracks
// Returns true if the range is refused (nothing is written)
bool matroska::Range_Init()
{
    // Track of the image sequence, only one
    size_t ImageSequences = 0;
    for (const auto& TrackInfo_Current : TrackInfo)
    {
        if (!TrackInfo_Current)
            continue;
        if (TrackInfo_Current->ReversibilityData)
            TrackInfo_Current->ReversibilityData->SetBaseData(Buffer.Data());
        if (TrackInfo_Current->IsImageSequence())
        {
            Range_Track = TrackInfo_Current;
            ImageSequences++;
        }
    }
    if (ReversibilityData || !ImageSequences) // Reversibility data of the container: a file for all the tracks (e.g. AVI)
    {
        Range_Refuse("option " + (Range->Start_Option.empty() ? Range->End_Option : Range->Start_Option) + " needs an image sequence, the file has none");
        return true;
    }
    if (ImageSequences > 1)
    {
        Range_Refuse("option " + (Range->Start_Option.empty() ? Range->End_Option : Range->Start_Option) + " needs only one image sequence, the file has " + to_string(ImageSequences));
        return true;
    }
    const auto& Data = *Range_Track->ReversibilityData;
    const auto Count = Data.Count();

    // Times: positions among the files present, from the frame rate
    const auto DefaultDuration = Range_Track->DefaultDuration;
    const auto& Time_Option = Range->Start_Unit == file_range::Unit_Time ? Range->Start_Option : (Range->End_Unit == file_range::Unit_Time || Range->End_Unit == file_range::Unit_Duration) ? Range->End_Option : string();
    if (!Time_Option.empty() && !DefaultDuration)
    {
        Range_Refuse("option " + Time_Option + " needs the frame rate, it is not in the file, use " + (Time_Option == "-t" ? "--count" : "--start, --end or --count") + " instead");
        return true;
    }
    auto Position = [&](uint64_t Time) // Microseconds to the position of the file at this time, floor(time / frame duration + 1 / Range_TimeRounding)
    {
        const auto Time_ns = Time * 1000;
        auto Result = Time_ns / DefaultDuration;
        if (DefaultDuration - Time_ns % DefaultDuration <= DefaultDuration / Range_TimeRounding)
            Result++; // Rounding error, next file
        return Result;
    };

    // Files in the range, in the order of the frames; the end is a time (excluded) or a count of files, -t is from the time of -ss if any
    const auto Start_IsTime = Range->Start_Unit == file_range::Unit_Time;
    const uint64_t Begin = Start_IsTime ? Position(Range->Start) : 0;
    const uint64_t End = Range->End_Unit == file_range::Unit_Time ? Position(Range->End) : (Range->End_Unit == file_range::Unit_Duration && Start_IsTime) ? Position(Range->Start + Range->End) : (uint64_t)-1; // Excluded
    const uint64_t Max = Range->End_Unit == file_range::Unit_Count ? Range->End : (Range->End_Unit == file_range::Unit_Duration && !Start_IsTime) ? Position(Range->End) : (uint64_t)-1;
    const auto HasNumbers = Range->Start_Unit == file_range::Unit_Number || Range->End_Unit == file_range::Unit_Number;
    Range_IsSelected.assign(Count, false);
    size_t First = (size_t)-1;
    size_t Selected = 0;
    for (size_t i = (size_t)min<uint64_t>(Begin, Count); i < Count && i < End && Selected < Max; i++)
    {
        if (HasNumbers)
        {
            uint64_t Number;
            if (!FileName_FrameNumber(Data.Data(reversibility::element::FileName, i), Number)
             || (Range->Start_Unit == file_range::Unit_Number && Number < Range->Start)
             || (Range->End_Unit == file_range::Unit_Number && Number > Range->End))
                continue;
        }
        Range_IsSelected[i] = true;
        if (First == (size_t)-1)
            First = i;
        Range_Last = i;
        Selected++;
    }
    if (!Selected)
    {
        auto Sequence = Range_NumberText(Data.Data(reversibility::element::FileName, 0));
        if (Count > 1)
            Sequence += " to " + Range_NumberText(Data.Data(reversibility::element::FileName, Count - 1));
        Range_Refuse("no file in the range of files " + Range->Options + ", the image sequence has " + Range_CountText(Count, "file") + ", " + Sequence);
        return true;
    }
    const auto Times_AreChecked = DefaultDuration >= 2 * TimestampScale; // Else rounded timestamps can not tell the frames apart
    if (Times_AreChecked)
    {
        // Each frame of the range is checked against the time of its file (see ProcessBlock()), else a missing or an extra frame anywhere could
        // put the frames of the range under the names of other files and the frames of the whole track are counted, as without a range of files
        Range_Track->Range_Begin = First;
        Range_Track->Range_End = Range_Last + 1;
    }
    Range_Count = Selected;
    Range_CanStop = Times_AreChecked && !OutputHash && (Cluster_Offset != (size_t)-1 || Attachments_IsParsed); // All the attachments are known

    // Files not decoded, not missing
    if (Hashes_FromRAWcooked)
        for (size_t i = 0; i < Count; i++)
            if (!Range_IsSelected[i])
                Hashes_FromRAWcooked->NotSelected(Data.Data(reversibility::element::FileName, i));
    size_t Audio_NotDecoded = 0;
    size_t Other_NotDecoded = 0;
    for (const auto& TrackInfo_Current : TrackInfo)
    {
        if (!TrackInfo_Current || TrackInfo_Current == Range_Track)
            continue;
        TrackInfo_Current->IsNotDecoded = true;
        auto Track_Data = TrackInfo_Current->ReversibilityData;
        if (!Track_Data)
            continue;
        if (Track_Data->Unique())
        {
            (TrackInfo_Current->IsAudio() ? Audio_NotDecoded : Other_NotDecoded)++;
            if (Hashes_FromRAWcooked)
                Hashes_FromRAWcooked->NotSelected(Track_Data->Data(reversibility::element::FileName)); // As registered
        }
        else
        {
            Other_NotDecoded += Track_Data->Count();
            if (Hashes_FromRAWcooked)
                for (size_t i = 0; i < Track_Data->Count(); i++)
                    Hashes_FromRAWcooked->NotSelected(Track_Data->Data(reversibility::element::FileName, i));
        }
    }

    // Info
    Range_Info = "range of files " + Range_NumberText(Data.Data(reversibility::element::FileName, First));
    if (Range_Last != First)
        Range_Info += " to " + Range_NumberText(Data.Data(reversibility::element::FileName, Range_Last));
    const auto Action = Actions[Action_Decode] ? " decoded" : " checked";
    Range_Info += ", " + Range_CountText(Selected, "file") + Action;
    vector<string> NotDecoded;
    if (Count - Selected)
        NotDecoded.push_back(Range_CountText(Count - Selected, "image file"));
    if (Audio_NotDecoded)
        NotDecoded.push_back(Range_CountText(Audio_NotDecoded, "audio file"));
    if (Other_NotDecoded)
        NotDecoded.push_back(Range_CountText(Other_NotDecoded, "other file"));
    for (size_t i = 0; i < NotDecoded.size(); i++)
        Range_Info += (i ? (i + 1 == NotDecoded.size() ? " and " : ", ") : ", ") + NotDecoded[i];
    if (!NotDecoded.empty())
        Range_Info += string(" not") + Action;

    return false;
}

//---------------------------------------------------------------------------
// Range of files refused: nothing is written, the parsing is stopped
void matroska::Range_Refuse(const string& Message)
{
    Range_Error = Message;
    Range_Info.clear();
    Range_Count = 0;
    Attachments_Waiting.clear();
    SetDetected();
    IsRejected = true;
    IsList = true;
    Buffer_Offset = Buffer.Size();
}

//---------------------------------------------------------------------------
void matroska::Attachments_Write()
{
    Attachments_Wait = false;
    OutputDirectory_MayBeTop = false; // Not kept again
    for (const auto& Attachment : Attachments_Waiting)
        AttachedFile_Write(Attachment.Name, buffer_view(Attachment.Content.Data(), Attachment.Content.Size()), Attachment.IsEmpty);
    Attachments_Waiting.clear();
}

//---------------------------------------------------------------------------
bool matroska::OutputDirectory_IsTopOf(const string& Name) const
{
    const auto Size = OutputDirectory_Name.size();
    if (Name.size() <= Size || Name[Size] != '/')
        return false;
    #if defined(_WIN32) || defined(_WINDOWS)
        for (size_t i = 0; i < Size; i++)
            if (tolower((unsigned char)Name[i]) != tolower((unsigned char)OutputDirectory_Name[i]))
                return false;
        return true;
    #else
        return !Name.compare(0, Size, OutputDirectory_Name);
    #endif
}

//---------------------------------------------------------------------------
// The names of the files begin with their top directory, so the output directory is the directory which holds it. Comparison only: the output directory may also be
// the top directory itself, if all the names begin with the name of the output directory, if no file is found from the output directory and if a file is found from
// the directory which holds it (with a range of files, a file to check)
void matroska::OutputDirectory_Find()
{
    if (!OutputDirectory_MayBeTop)
        return;
    OutputDirectory_MayBeTop = false; // Once

    // Names as the frame writer uses them, until Test returns true; with OnlyChecked, not the names of the files out of the range of files
    const auto Names_Test = [&](const function<bool(const string&)>& Test, bool OnlyChecked)
    {
        const auto Data_Test = [&](const reversibility* Data, bool IsRange)
        {
            if (!Data)
                return false;
            auto Count = Data->Count();
            if (!Count && Data->Unique())
                Count = 1;
            for (size_t i = 0; i < Count; i++)
            {
                if (IsRange && !Range_IsSelected[i])
                    continue;
                string Name = Data->Data(reversibility::element::FileName, i);
                FormatPath(Name);
                FileName_Sanitize(Name);
                if (!Name.empty() && Test(Name)) // Empty e.g. for the tracks of a file for all the tracks
                    return true;
            }
            return false;
        };
        if (Data_Test(ReversibilityData, false))
            return true;
        for (const auto& TrackInfo_Current : TrackInfo)
            if (TrackInfo_Current && !(OnlyChecked && TrackInfo_Current->IsNotDecoded) && Data_Test(TrackInfo_Current->ReversibilityData, OnlyChecked && Range && TrackInfo_Current == Range_Track))
                return true;
        for (const auto& AttachedFile : AttachedFiles)
        {
            auto Name = AttachedFile.first;
            if (FileNames_AreLegacy)
                FileName_LegacyToUTF8(Name);
            FileName_Sanitize(Name);
            if (!Name.empty() && Test(Name))
                return true;
        }
        return false;
    };

    string Top;
    const auto IsOther = Names_Test([&](const string& Name)
    {
        if (Top.empty() && OutputDirectory_IsTopOf(Name))
            Top = Name.substr(0, OutputDirectory_Name.size() + 1);
        return Top.empty() || Name.compare(0, Top.size(), Top);
    }, false);
    const auto IsCancelled = [&]() { return Cancel && *Cancel; };
    if (!IsOther && !Top.empty())
    {
        const auto IsFoundIn = [&](const string& Directory, bool OnlyChecked)
        {
            return Names_Test([&](const string& Name) { return IsCancelled() || File_Exists(Directory + Name); }, OnlyChecked);
        };
        Top.pop_back();
        const auto& Directory = FrameWriter_Template->BaseDirectory_Get();
        const auto Output = OutputDirectory_Parent + OutputDirectory_Name;
        if ((Top == OutputDirectory_Name || Directory_IsSame(Output, OutputDirectory_Parent + Top)) // The files are read with the stored name, it may be another directory if only the case differs
         && !(File_Exists(Directory + Top) && IsFoundIn(Directory, false)) // Any file, also out of the range of files
         && IsFoundIn(OutputDirectory_Parent, true) && !IsCancelled())
        {
            FrameWriter_Template->BaseDirectory_Set(OutputDirectory_Parent);
            OutputDirectory_Top = Output;
        }
    }
    if (IsCancelled())
    {
        // The directory is not known, no attachment is compared; the parsing is stopped at the next test of the cancellation and the run fails
        Attachments_Wait = false;
        Attachments_Waiting.clear();
        return;
    }

    // Attachments kept until now, or until the checks of the range of files
    if (Attachments_Wait && !Range)
        Attachments_Write();
}

//---------------------------------------------------------------------------
void matroska::Decoded_Files_Compute()
{
    // Names as the decoding writes them (sanitized, '/' as separator), first and last ones of each sequence
    auto Name_Get = [](const reversibility* Data, size_t Pos)
    {
        string Name = Data->Data(reversibility::element::FileName, Pos);
        FileName_Sanitize(Name);
        FormatPath(Name);
        return Name;
    };
    auto Files_Add = [&](const reversibility* Data)
    {
        auto Count = Data->Count();
        if (!Count && Data->Unique())
            Count = 1;
        if (!Count)
            return;
        decoded_files Files;
        Files.FirstName = Name_Get(Data, 0);
        if (Files.FirstName.empty())
            return; // E.g. tracks of a file for all the tracks
        if (Count > 1)
            Files.LastName = Name_Get(Data, Count - 1);
        Files.Count = Count;
        Decoded_Files.push_back(move(Files));
    };

    Decoded_Files.clear();
    if (ReversibilityData)
        Files_Add(ReversibilityData);
    for (const auto& TrackInfo_Current : TrackInfo)
        if (TrackInfo_Current && TrackInfo_Current->ReversibilityData)
            Files_Add(TrackInfo_Current->ReversibilityData);
    set<string> Names; // Sorted, without the names before their conversion
    for (const auto& AttachedFile : AttachedFiles)
    {
        if (!AttachedFile.second.Flags[IsInFromAttachments] && !(AttachedFile.second.Flags[ReversibilityFileHasSize] && !AttachedFile.second.FileSizeFromReversibilityFile))
            continue; // Missing attachment, not written
        auto Name = AttachedFile.first;
        if (FileNames_AreLegacy)
            FileName_LegacyToUTF8(Name);
        FileName_Sanitize(Name);
        FormatPath(Name);
        if (!Name.empty())
            Names.insert(Name);
    }
    for (const auto& Name : Names)
    {
        decoded_files Files;
        Files.FirstName = Name;
        Files.Count = 1;
        Decoded_Files.push_back(move(Files));
    }
}

//---------------------------------------------------------------------------
void matroska::Decoded_Size_Compute()
{
    // The content is in the files of the tracks, or in one file for all the tracks
    uint64_t Content_Size = ReversibilityData ? ReversibilityData->FileSize(0) : 0;
    if (!Content_Size || Content_Size == (uint64_t)-1)
    {
        Content_Size = 0;
        for (const auto& TrackInfo_Current : TrackInfo)
        {
            if (!TrackInfo_Current || !TrackInfo_Current->ReversibilityData)
                continue;
            auto Track_Size = TrackInfo_Current->Decoded_Size(Buffer.Data());
            if (!Track_Size)
                return; // Not known
            Content_Size += Track_Size;
        }
    }
    for (const auto& AttachedFile : AttachedFiles)
        Content_Size += AttachedFile.second.Flags[IsInFromAttachments] ? AttachedFile.second.FileSizeFromAttachments : AttachedFile.second.FileSizeFromReversibilityFile;
    Decoded_Size = Content_Size;
}

//---------------------------------------------------------------------------
uint64_t matroska::Output_Size_Get()
{
    uint64_t Size = Output_Size;
    if (FrameWriter_Template->Compound)
    {
        const auto File_Size = ReversibilityData->FileSize(0);
        if (!File_Size || File_Size == (uint64_t)-1)
            return 0; // Not known
        Size += File_Size;
    }
    return Size;
}

//---------------------------------------------------------------------------
void matroska::Segment_Cluster_BlockGroup()
{
    IsList = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_Cluster_BlockGroup_Block()
{
    ProcessBlock();
}

//---------------------------------------------------------------------------
void matroska::Segment_Cluster_SimpleBlock()
{
    ProcessBlock();
}

//---------------------------------------------------------------------------
// Buffers for copies of frame data, reused (no new memory pages and no new imports in GPU memory space for each frame)
class block_pool
{
public:
    ~block_pool()
    {
        for (const auto& Item : Free)
            delete[] Item.Data;
    }

    uint8_t* Get(size_t Size, size_t& Capacity)
    {
        {
            std::lock_guard<std::mutex> Lock(Mutex);
            while (!Free.empty())
            {
                auto Item = Free.back();
                Free.pop_back();
                if (Item.Capacity >= Size)
                {
                    Capacity = Item.Capacity;
                    return Item.Data;
                }
                delete[] Item.Data; // Smaller than next frames
            }
        }
        Capacity = Size * 5 / 4; // Some room for bigger next frames
        return new uint8_t[Capacity];
    }

    void Put(uint8_t* Data, size_t Capacity)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        Free.push_back({ Data, Capacity });
    }

private:
    struct item
    {
        uint8_t*                Data;
        size_t                  Capacity;
    };
    std::mutex                  Mutex;
    std::vector<item>           Free;
};

//---------------------------------------------------------------------------
// Data of a block given to a decoder: in the file map (kept as long as the decoder needs it), or a copy if the padding requested by the decoder
// is not readable after the block (end of the file), if the file map can not be kept (methods other than memory map) or if the decoder needs allocated memory
class block_data : public data_holder
{
public:
    block_data(filemap* FileMap_, const shared_ptr<block_pool>& Pool_, const uint8_t* Data_, size_t Size_, size_t Padding_, bool IsPadded) :
        Data(Data_),
        FileMap(FileMap_),
        Pool(Pool_),
        Size(Size_),
        Padding(Padding_)
    {
        if (!IsPadded)
            Copy();
    }

    const uint8_t* Hold(bool Allocated)
    {
        if (!Buffer)
        {
            if (!Allocated && !Map && FileMap)
                Map = FileMap->Hold(); // Memory map kept until the release
            if (Allocated || !Map)
                Copy();
        }
        Count++;
        return Data;
    }

    void Release()
    {
        if (!--Count)
            delete this;
    }

    const uint8_t*              Data;

private:
    ~block_data()
    {
        if (Map)
            filemap::Release(Map);
        if (Buffer)
            Pool->Put(Buffer, Buffer_Capacity);
    }

    void Copy()
    {
        TRACE_SCOPE("Copy block");
        Buffer = Pool->Get(Size + Padding, Buffer_Capacity);
        auto Offset = (uintptr_t)Data - (uintptr_t)(FileMap ? FileMap->Data() : nullptr); // Data is in the current memory map during the call of the holder
        if (!FileMap || (uintptr_t)Data < (uintptr_t)FileMap->Data() || FileMap->Read(Offset, Buffer, Size)) // Read from the file if possible (faster than the first access to the memory map)
            memcpy(Buffer, Data, Size);
        memset(Buffer + Size, 0, Padding);
        Data = Buffer;
    }

    filemap*                    FileMap;
    shared_ptr<block_pool>      Pool; // Kept until the release of the buffer
    size_t                      Size;
    size_t                      Padding;
    void*                       Map = nullptr;
    uint8_t*                    Buffer = nullptr;
    size_t                      Buffer_Capacity = 0;
    std::atomic<size_t>         Count{ 1 }; // Parser and holders
};

//---------------------------------------------------------------------------
void matroska::ProcessBlock()
{
    if (Decoders_Check && !Decoders_Check())
    {
        Decoders_AreMissing = true;
        Decoders_AreMissing_Progress = Buffer.Size() ? (float)Buffer_Offset / Buffer.Size() : 1; // Size is kept by remaps
        IsList = true;
        Buffer_Offset = Buffer.Size();
        return;
    }

    // Track number (EBML variable-size integer, 1 to 8 bytes), 16-bit timestamp, flags
    auto Block_Size = Levels[Level].Offset_End - Buffer_Offset;
    if (!Block_Size)
        return; // Problem
    uint8_t TrackID_First = Buffer[Buffer_Offset];
    if (!TrackID_First)
        return; // Problem (invalid size marker)
    size_t TrackID_Size = 1;
    while (!(TrackID_First & (0x80 >> (TrackID_Size - 1))))
        TrackID_Size++;
    if (Block_Size > TrackID_Size + 3)
    {
        uint64_t TrackID = TrackID_First & (0xFF >> TrackID_Size);
        for (size_t i = 1; i < TrackID_Size; i++)
            TrackID = (TrackID << 8) | Buffer[Buffer_Offset + i];
        auto TrackPos = TrackNumber_Find(TrackID);
        if (TrackPos == (size_t)-1)
            return; // Problem
        TrackInfo_Pos = TrackPos;
        track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];

        // Timestamp
        int16_t Block_Timestamp = ((Buffer[Buffer_Offset + TrackID_Size] << 8) | Buffer[Buffer_Offset + TrackID_Size + 1]);
        ProgressIndicator_Timestamp.store(Cluster_Timestamp + Block_Timestamp, std::memory_order_relaxed);
        if (TrackInfo_Current->IsNotDecoded)
            return;

        // Parsing
        auto CurrentBufferOffset = Buffer_Offset + TrackID_Size + 3;
        auto CurrentBufferData = Buffer.Data() + CurrentBufferOffset;
        auto CurrentBufferSize = Levels[Level].Offset_End - CurrentBufferOffset;

        // Range of files: only the frames of the image sequence in the range, the first one of the range (or after frames out of the range) must
        // be decodable without the previous frames
        size_t Range_Pos = (size_t)-1;
        if (Range)
        {
            if (TrackInfo_Current != Range_Track)
                return; // Not decoded
            Range_Pos = TrackInfo_Current->ReversibilityData->Pos();
            const auto DefaultDuration = TrackInfo_Current->DefaultDuration;
            const auto Time_Delta = ((int64_t)Cluster_Timestamp + Block_Timestamp) * (int64_t)TimestampScale - (int64_t)(Range_Pos * DefaultDuration); // From the time of the file
            const auto Time_IsWrong = Time_Delta > (int64_t)(DefaultDuration / 2) || Time_Delta < -(int64_t)(DefaultDuration / 2);
            if (!Range_Pos && Time_Delta && TrackInfo_Current->Range_End != (size_t)-1)
            {
                // First frame not at time 0: a track starting later (by any value, timestamps are rounded) or frames missing at the start, which
                // can not be told apart, so the times are not checked and the frames of the whole track are counted, as without a range of files
                TrackInfo_Current->Range_Begin = 0;
                TrackInfo_Current->Range_End = (size_t)-1;
                Range_CanStop = false;
            }
            if (Range_Pos >= Range_IsSelected.size() || !Range_IsSelected[Range_Pos])
            {
                TrackInfo_Current->ReversibilityData->NextFrame(); // Next file for the next frame
                return;
            }
            if (Time_IsWrong && TrackInfo_Current->Range_End != (size_t)-1) // Times are checked, see Range_Init()
            {
                // Frame not at the time of its file: a missing or an extra frame before it (e.g. damaged block) would put the frames under the
                // names of other files, the frames are not decoded from this one
                string FileName = TrackInfo_Current->ReversibilityData->Data(reversibility::element::FileName);
                FormatPath(FileName);
                Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)filechecker_issue::undecodable::Frame_Compressed_Time, FileName);
                if (Range_Last > Range_Pos)
                {
                    if (Range_Last > Range_Pos + 1)
                        Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)filechecker_issue::undecodable::Frame_Compressed_Time, "...");
                    string FileName2 = TrackInfo_Current->ReversibilityData->Data(reversibility::element::FileName, Range_Last);
                    FormatPath(FileName2);
                    Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)filechecker_issue::undecodable::Frame_Compressed_Time, FileName2);
                }
                Range_IsSelected.clear(); // The next frames are skipped
                TrackInfo_Current->Range_End = Range_Pos; // Not also missing frames
                Range_IsDone = Range_CanStop;
                return;
            }
            if ((!Range_Pos || !Range_IsSelected[Range_Pos - 1]) && !TrackInfo_Current->IsKeyFrame(CurrentBufferData, CurrentBufferSize))
            {
                string FileName = TrackInfo_Current->ReversibilityData->Data(reversibility::element::FileName);
                FormatPath(FileName);
                Range_Refuse("the range of files can not start with " + FileName + ", its frame is not a keyframe (package encoded with -g more than 1)");
                return;
            }
            if (Attachments_Wait)
                Attachments_Write();
        }

        // Format of the stream, if it is not yet known (first block not readable)
        if (TrackInfo_Current->Format_Check(ReversibilityData, CurrentBufferData, CurrentBufferSize))
        {
            NotRestorable(TrackInfo_Current);
            return;
        }

        if (Output_Track && Output_Track != TrackInfo_Current && (Output_Track->Output_IsShared() || TrackInfo_Current->Output_IsShared()))
            Output_Wait(); // Outputs of different tracks may share data (e.g. compound file)
        Output_Track = TrackInfo_Current;
        auto Padding = TrackInfo_Current->Padding();
        auto Readable_End = FileMap ? FileMap->Readable_End() : Buffer.Size();
        if (!Block_Pool)
            Block_Pool = make_shared<block_pool>();
        TRACE_SCOPE("Block");
        auto Data = new block_data(FileMap, Block_Pool, CurrentBufferData, CurrentBufferSize, Padding, Levels[Level].Offset_End + Padding <= Readable_End);
        TrackInfo_Current->Process(Data->Data, CurrentBufferSize, Data);
        Data->Release();

        if (Range_Pos == Range_Last && Range_CanStop)
            Range_IsDone = true; // Last frame of the range of files, the parsing is stopped
    }
}

//---------------------------------------------------------------------------
void matroska::Output_Wait()
{
    if (!Output_Track)
        return;
    for (auto TrackInfo_Current : TrackInfo)
        TrackInfo_Current->Output_Wait();
    Output_Track = nullptr;
}

//---------------------------------------------------------------------------
void matroska::Segment_Cluster_Timestamp()
{
    Cluster_Timestamp = 0;
    while (Buffer_Offset < Levels[Level].Offset_End)
    {
        Cluster_Timestamp <<= 8;
        Cluster_Timestamp |= Buffer[Buffer_Offset];
        Buffer_Offset++;
    }
}

//---------------------------------------------------------------------------
void matroska::Segment_Info()
{
    IsList = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_Info_TimestampScale()
{
    // Unsigned integer of 1 to 8 bytes, in nanoseconds
    auto Size = Levels[Level].Offset_End - Buffer_Offset;
    if (!Size || Size > 8)
        return; // Invalid, default value
    uint64_t Value = 0;
    for (size_t i = 0; i < Size; i++)
        Value = (Value << 8) | Buffer[Buffer_Offset + i];
    if (Value)
        TimestampScale = Value;
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks()
{
    IsList = true;

    TrackInfo_Pos = (size_t)-1;
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry()
{
    IsList = true;

    TrackInfo_Pos++;
    if (TrackInfo_Pos >= TrackInfo.size())
        TrackInfo.push_back(new track_info(FrameWriter_Template, Actions, Errors, FramesPool));
    if (TrackInfo_Pos >= TrackInfo_Numbers.size())
        TrackInfo_Numbers.resize(TrackInfo_Pos + 1);
    TrackInfo_Numbers[TrackInfo_Pos] = TrackInfo_Pos + 1; // Until the TrackNumber element is read (it is mandatory, the position is used if it is missing)
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_TrackNumber()
{
    // Unsigned integer of 1 to 8 bytes, not 0
    auto Size = Levels[Level].Offset_End - Buffer_Offset;
    if (!Size || Size > 8)
        return; // Invalid, the position is kept
    uint64_t Value = 0;
    for (size_t i = 0; i < Size; i++)
        Value = (Value << 8) | Buffer[Buffer_Offset + i];
    if (!Value)
        return; // Invalid, the position is kept
    TrackInfo_Numbers[TrackInfo_Pos] = Value;
    if (Value != TrackInfo_Pos + 1)
        TrackNumbers_ArePositions = false;
}

//---------------------------------------------------------------------------
size_t matroska::TrackNumber_Find(uint64_t TrackNumber) const
{
    if (!TrackNumber)
        return (size_t)-1;

    // Usual case: all track numbers are the positions + 1 (no duplicate possible)
    if (TrackNumbers_ArePositions)
        return TrackNumber <= TrackInfo_Numbers.size() ? (size_t)TrackNumber - 1 : (size_t)-1;

    // Other numbers: first track entry with this number (a duplicated number is invalid, the next entries with it get no block)
    // Note: RawCookedTrack elements describe the track entries by position, whatever their track numbers
    for (size_t i = 0; i < TrackInfo_Numbers.size(); i++)
        if (TrackInfo_Numbers[i] == TrackNumber)
            return i;
    return (size_t)-1;
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_Video()
{
    IsList = true;
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_CodecID()
{
    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];
    TrackInfo_Current->SetFormat(string((const char*)Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset).c_str());
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_CodecPrivate()
{
    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];
    if (TrackInfo_Current->OutOfBand(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset))
        Errors->Error(IO_FileChecker, error::type::Undecodable, (error::generic::code)filechecker_issue::undecodable::Format_Undetected, string());
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_DefaultDuration()
{
    // Unsigned integer of 1 to 8 bytes, in nanoseconds
    auto Size = Levels[Level].Offset_End - Buffer_Offset;
    if (!Size || Size > 8)
        return; // Invalid, unknown
    uint64_t Value = 0;
    for (size_t i = 0; i < Size; i++)
        Value = (Value << 8) | Buffer[Buffer_Offset + i];
    TrackInfo[TrackInfo_Pos]->DefaultDuration = Value;
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_Video_PixelWidth()
{
    uint32_t Data = 0;
    if (Levels[Level].Offset_End - Buffer_Offset == 1)
        Data = ((uint32_t)Buffer[Buffer_Offset]);
    if (Levels[Level].Offset_End - Buffer_Offset == 2)
        Data = (((uint32_t)Buffer[Buffer_Offset]) << 8) | ((uint32_t)Buffer[Buffer_Offset + 1]);

    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];
    TrackInfo_Current->SetWidth(Data);
}

//---------------------------------------------------------------------------
void matroska::Segment_Tracks_TrackEntry_Video_PixelHeight()
{
    uint32_t Data = 0;
    if (Levels[Level].Offset_End - Buffer_Offset == 1)
        Data = ((uint32_t)Buffer[Buffer_Offset]);
    if (Levels[Level].Offset_End - Buffer_Offset == 2)
        Data = (((uint32_t)Buffer[Buffer_Offset]) << 8) | ((uint32_t)Buffer[Buffer_Offset + 1]);

    track_info* TrackInfo_Current = TrackInfo[TrackInfo_Pos];
    TrackInfo_Current->SetHeight(Data);
}

//***************************************************************************
// Utils
//***************************************************************************

static void ShowByteRate(float ByteRate)
{
    if (ByteRate < 1024)
        cerr << ByteRate << " B/s";
    else if (ByteRate < 1024 * 1024)
        cerr << setprecision(ByteRate > 10 * 1024 ? 1 : 0) << ByteRate / 1024 << " KiB/s";
    else if (ByteRate < 1024 * 1024 * 1024)
        cerr << setprecision(ByteRate < 10LL * 1024 * 1024 ? 1 : 0) << ByteRate / 1024 / 1024 << " MiB/s";
    else
        cerr << setprecision(ByteRate < 10LL * 1024 * 1024 * 1024 ? 1 : 0) << ByteRate / 1024 / 1024 / 1024 << " GiB/s";
}
static void ShowRealTime(float RealTime)
{
    cerr << setprecision(RealTime < 0.1 ? 3 : 2) << RealTime << "x realtime";
}

//---------------------------------------------------------------------------
void matroska::ProgressIndicator_Show()
{
    trace::ThreadName("Progress");
    // Configure progress indicator precision
    size_t ProgressIndicator_Value = (size_t)-1;
    size_t ProgressIndicator_Frequency = 100;
    streamsize Precision = 0;
    cerr.setf(ios::fixed, ios::floatfield);
    
    // Configure benches
    using namespace chrono;
    steady_clock::time_point Clock_Init = steady_clock::now();
    steady_clock::time_point Clock_Previous = Clock_Init;
    uint64_t Buffer_Offset_Previous = 0;
    uint64_t Timestamp_Previous = 0;
    size_t Frames_Init[decoders_stats::Max];
    for (size_t i = 0; i < decoders_stats::Max; i++)
        Frames_Init[i] = DecodersStats.Frames[i];

    // Show progress indicator at a specific frequency
    const chrono::seconds Frequency = chrono::seconds(1);
    size_t StallDetection = 0;
    unique_lock<mutex> Lock(ProgressIndicator_Mutex);
    do
    {
        if (ProgressIndicator_IsPaused)
            continue;

        size_t Offset = ProgressIndicator_Offset.load(std::memory_order_relaxed);
        size_t ProgressIndicator_New = (size_t)(((float)Offset) * ProgressIndicator_Frequency / ProgressIndicator_Total);
        if (ProgressIndicator_New == ProgressIndicator_Value)
        {
            StallDetection++;
            if (StallDetection >= 4)
            {
                while (ProgressIndicator_New == ProgressIndicator_Value && ProgressIndicator_Frequency < 10000)
                {
                    ProgressIndicator_Frequency *= 10;
                    ProgressIndicator_Value *= 10;
                    Precision++;
                    ProgressIndicator_New = (size_t)(((float)Offset) * ProgressIndicator_Frequency / ProgressIndicator_Total);
                }
            }
        }
        else
            StallDetection = 0;
        if (ProgressIndicator_New != ProgressIndicator_Value)
        {
            uint64_t Timestamp = ProgressIndicator_Timestamp.load(std::memory_order_relaxed);
            float ByteRate = 0, RealTime = 0;
            if (ProgressIndicator_Value != (size_t)-1)
            {
                steady_clock::time_point Clock_Current = steady_clock::now();
                steady_clock::duration Duration = Clock_Current - Clock_Previous;
                ByteRate = (float)(Offset - Buffer_Offset_Previous) * 1000 / duration_cast<milliseconds>(Duration).count();
                RealTime = (float)(Timestamp - Timestamp_Previous) / duration_cast<milliseconds>(Duration).count();
                Clock_Previous = Clock_Current;
                Buffer_Offset_Previous = Offset;
                Timestamp_Previous = Timestamp;
            }
            Timestamp /= 1000;
            cerr << '\r';
            cerr << "Time=" << (Timestamp / 36000) % 6 << (Timestamp / 3600) % 10 << ':' << (Timestamp / 600) % 6 << (Timestamp / 60) % 10 << ':' << (Timestamp / 10) % 6 << Timestamp % 10;
            cerr << " (" << setprecision(Precision) << ((float)ProgressIndicator_New) * 100 / ProgressIndicator_Frequency << "%)";
            if (ByteRate)
            {
                cerr << ", ";
                ShowByteRate(ByteRate);
            }
            if (RealTime)
            {
                cerr << ", ";
                ShowRealTime(RealTime);
            }
            if (ProgressIndicator_Shares)
            {
                size_t Frames[decoders_stats::Max];
                for (size_t i = 0; i < decoders_stats::Max; i++)
                    Frames[i] = DecodersStats.Frames[i] - Frames_Init[i];
                auto Shares = DecodersStats.Shares(Frames);
                if (!Shares.empty())
                    cerr << " (" << Shares << ')';
            }
            cerr << "    "; // Clean up in case there is less content outputted than the previous time

            ProgressIndicator_Value = ProgressIndicator_New;
        }
    }
    while (ProgressIndicator_Offset.load(std::memory_order_relaxed) != ProgressIndicator_Total // No wait if the parsing is already finished, its notification is lost if sent before the wait
        && ProgressIndicator_IsEnd.wait_for(Lock, Frequency) == cv_status::timeout && ProgressIndicator_Offset.load(std::memory_order_relaxed) != ProgressIndicator_Total);

    // Show summary
    if (!ProgressIndicator_Summary)
    {
        cerr << "\r                                                                                                    \r"; // Clean up
        return;
    }
    steady_clock::time_point Clock_Current = steady_clock::now();
    auto Duration = IsQuickCheck() ? 0 : duration_cast<milliseconds>(Clock_Current - Clock_Init).count(); // The content is not read by the quick check
    float ByteRate = Duration ? (float)(ProgressIndicator_Total) * 1000 / Duration : 0; // No rate if the duration is too short for being measured
    uint64_t Timestamp = ProgressIndicator_Timestamp.load(std::memory_order_relaxed);
    float RealTime = Duration ? (float)(Timestamp) / Duration : 0;
    cerr << '\r';
    if (ByteRate)
    {
        ShowByteRate(ByteRate);
    }
    if (ByteRate && RealTime)
        cerr << ", ";
    if (RealTime)
    {
        ShowRealTime(RealTime);
    }
    cerr << "                              \n"; // Clean up in case there is less content outputted than the previous time
}

//---------------------------------------------------------------------------
bool track_info::ParseDecodedFrame(input_base_uncompressed* Parser)
{
    bool ParseResult;
    auto FrameParser = Parser ? Parser : DecodedFrameParser;
    if (!FrameParser)
        return true;
    auto FileSize = ReversibilityData->FileSize();
    if (FileSize && FileSize != (uint64_t)-1)
    {
        auto Pre_Size = RawFrame->Pre().Size();
        auto Post_Size = RawFrame->Post().Size();
        auto Post_Offset = FileSize - Post_Size;
        if (Pre_Size >= FileSize || Post_Size >= FileSize || Pre_Size >= Post_Offset)
            return true; // Overlaps detected
        buffer Frame_Buffer;
        Frame_Buffer.Create(FileSize); // TODO: more optimal method without allocation of the full file size and without new/delete
        Frame_Buffer.CopyLimit(RawFrame->Pre());
        Frame_Buffer.SetZero(Pre_Size, Post_Offset - Pre_Size);
        Frame_Buffer.CopyLimit(Post_Offset, RawFrame->Post());
        ParseResult = FrameParser->Parse(Frame_Buffer);
    }
    else
    {
        ParseResult = FrameParser->Parse(RawFrame->Pre(), Parser ? (decltype(RawFrame->TotalSize()))-1 : RawFrame->TotalSize());
    }
    return ParseResult;
}

//---------------------------------------------------------------------------
bool track_info::ParseDecodedFrame(const buffer& BeforeData, const buffer& AfterData, uint64_t FileSize)
{
    if (!DecodedFrameParser)
        return true;
    auto Pre_Size = BeforeData.Size();
    auto Post_Size = AfterData.Size();
    auto Post_Offset = FileSize - Post_Size;
    if (Pre_Size >= FileSize || Post_Size >= FileSize || Pre_Size >= Post_Offset)
        return true; // Overlaps detected

    // Same content as the full frame with zeroes instead of the decoded content, only the parts before and after the decoded content are modified between frames
    auto& Frame_Buffer = ParseDecodedFrame_Buffer;
    if (Frame_Buffer.Size() != FileSize)
    {
        Frame_Buffer.Create(FileSize);
        Frame_Buffer.SetZero(0, FileSize);
    }
    else
    {
        Frame_Buffer.SetZero(0, ParseDecodedFrame_BeforeSize);
        Frame_Buffer.SetZero(FileSize - ParseDecodedFrame_AfterSize, ParseDecodedFrame_AfterSize);
    }
    Frame_Buffer.CopyLimit(BeforeData);
    Frame_Buffer.CopyLimit(Post_Offset, AfterData);
    ParseDecodedFrame_BeforeSize = Pre_Size;
    ParseDecodedFrame_AfterSize = Post_Size;
    return DecodedFrameParser->Parse(Frame_Buffer);
}

//---------------------------------------------------------------------------
bool matroska::Uncompress(buffer& Output)
{
    // Same bounded reader as the reversibility data (no allocation above the maximal deflate ratio, no exception), empty if not readable
    if (Buffer_Offset > Levels[Level].Offset_End || Levels[Level].Offset_End > Buffer.Size())
    {
        Output.Clear();
        return true;
    }
    return UncompressBounded(Buffer.Data() + Buffer_Offset, (size_t)(Levels[Level].Offset_End - Buffer_Offset), Output);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedxxx_yyy(reversibility::element Element, type Type)
{
    auto& Data = TrackInfo_Pos==(size_t)-1 ? ReversibilityData : TrackInfo[TrackInfo_Pos]->ReversibilityData;
    if (!Data)
    {
        Data = new reversibility();
        Data->SetBaseData(Buffer.Data());
        Data->FileNames_AreLegacy = FileNames_AreLegacy; // Reversibility data of attachments may be before the one of tracks
    }

    switch (Element)
    {
        case reversibility::element::FileName:
            RAWcooked_FileNameIsValid = true;
            break;
        default:;
    }

    switch (Type)
    {
        case type::Track_MaskBase:
            Data->SetDataMask(Element, buffer_view(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset));
            return;
        case type::Segment_:
        case type::Track_:
            Data->SetUnique();
            break;
        default:;
    }

    Data->SetData(Element, Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset, Type == type::Block_MaskAddition);
}

//---------------------------------------------------------------------------
void matroska::Segment_Attachments_AttachedFile_FileData_RawCookedxxx_FileSystem(file_metadata::field Field, type Type)
{
    // Integer, signed for the times
    auto Size = Levels[Level].Offset_End - Buffer_Offset;
    if (!Size || Size > 8 || Levels[Level].Offset_End > Buffer.Size())
        return; // Not supported, ignored
    uint64_t Value = 0;
    for (auto i = Size; i; i--)
    {
        Value <<= 8;
        Value |= Buffer[Buffer_Offset++];
    }
    if (file_metadata::IsSigned(Field) && Size < 8 && (Value >> (Size * 8 - 1)))
        Value |= (uint64_t)-1 << (Size * 8); // Sign extension

    // Directories
    if (Type == type::Directory_)
    {
        if (!Directories.empty())
            Directories.back().Metadata.Set(Field, Value);
        return;
    }

    // Attachments
    if (Type == type::Attachment_)
    {
        if (AttachedFile_FileName.empty())
            return; // File name should come first
        AttachedFiles[AttachedFile_FileName].Metadata.Set(Field, Value);
        return;
    }

    // Tracks and container
    auto& Data = TrackInfo_Pos == (size_t)-1 ? ReversibilityData : TrackInfo[TrackInfo_Pos]->ReversibilityData;
    if (!Data)
    {
        Data = new reversibility();
        Data->SetBaseData(Buffer.Data());
        Data->FileNames_AreLegacy = FileNames_AreLegacy;
    }
    if (Type == type::Segment_ || Type == type::Track_)
        Data->SetUnique();
    Data->SetFileMetadata(Field, Value);
}

//---------------------------------------------------------------------------
void matroska::AttachedFile_Write(const string& Name, const buffer_view& Content, bool IsEmpty)
{
    // The output directory may be the top directory of the files: known when all the names are known, not if the name of this file is not in a directory with this name
    if (OutputDirectory_MayBeTop && !Attachments_Wait)
    {
        auto Name_Sanitized = Name;
        FileName_Sanitize(Name_Sanitized);
        OutputDirectory_MayBeTop = OutputDirectory_IsTopOf(Name_Sanitized);
        Attachments_Wait = OutputDirectory_MayBeTop;
    }

    if (Attachments_Wait)
    {
        // Written after the checks of the range of files, or when the directory of the files is known
        waiting_attachment Attachment;
        Attachment.Name = Name;
        if (!IsEmpty)
            Attachment.Content.Create(Content.Data(), Content.Size());
        Attachment.IsEmpty = IsEmpty;
        Attachments_Waiting.push_back(move(Attachment));
        return;
    }

    raw_frame RawFrame;
    if (!IsEmpty)
        RawFrame.SetPre(Content);

    // File system metadata, the reversibility data of the attachment may come after its content (attachment of the container)
    frame_writer FrameWriter(FrameWriter_Template);
    FrameWriter.OutputFileName = Name;
    auto AttachedFile = AttachedFiles.find(Name);
    if (AttachedFile != AttachedFiles.end())
        FrameWriter.Metadata = AttachedFile->second.Metadata;
    RawFrame.FrameProcess = &FrameWriter;
    RawFrame.Process();
    if (FrameWriter.IsWritten && !FrameWriter.Metadata)
        AttachedFiles[Name].IsWrittenWithoutMetadata = true;
}

//---------------------------------------------------------------------------
void matroska::StoreFromCurrentToEndOfElement(buffer &Output)
{
    Output.Create(Buffer.Data() + Buffer_Offset, Levels[Level].Offset_End - Buffer_Offset);
}

//---------------------------------------------------------------------------
void matroska::RejectIncompatibleVersions()
{
    if ((RAWcooked_LibraryName == "__RAWCooked__" || RAWcooked_LibraryName == "__RAWcooked__")  && RAWcooked_LibraryVersion == "__NOT FOR PRODUCTION Alpha 1__") // RAWcooked Alpha 1 is not supported
        Reject(undecodable::ReversibilityData_Version);

    if (RAWcooked_LibraryName == "RAWcooked" && !RAWcooked_LibraryVersion.empty())
    {
        if (RAWcooked_LibraryVersion < "18.10.1.20200219")
            ReversibilityCompat = Compat_18_10_1;
    }
}

//---------------------------------------------------------------------------
// Reversibility data is not supported: error, and parsing is stopped as when decoders are missing
void matroska::Reject(undecodable::code Code)
{
    SetDetected(); // Else the error is ignored if the reversibility data is before any segment
    Undecodable(Code);
    IsRejected = true;
    IsList = true;
    Buffer_Offset = Buffer.Size();
}

//---------------------------------------------------------------------------
bool matroska::UnknownSize(uint64_t Name, uint64_t Size)
{
    if (Name == 0x8538067) // Segment
    {
        SetDetected(); // Not yet parsed, else the error is ignored
        if (Size == (uint64_t)-1)
            Undecodable(undecodable::UnknownSizeSegment);
        else
        {
            Undecodable(undecodable::BiggerSizeSegment, "end offset " + to_string(Buffer_Offset + Size) + ", file size " + to_string(Buffer.Size()));
            BiggerSize_IsReported = true; // Its last elements are also truncated, reported only once
        }
        if (Actions[Action_QuickCheckAfterEncode]) // Quick check after encoding
        {
            Buffer_Offset = Buffer.Size();
            return true;
        }
    }
    else if (Size != (uint64_t)-1)
        BiggerSize(Buffer_Offset + Size);

    // Continue
    Levels[Level].Offset_End = Levels[Level - 1].Offset_End;
    return false;
}

//---------------------------------------------------------------------------
// Element not complete in its parent (or in the file), reported only once: its last sub-elements are also not complete
// End is the end offset of the element (or of its header if IsHeader), -1 if its size is unknown
void matroska::BiggerSize(uint64_t End, bool IsHeader)
{
    if (BiggerSize_IsReported || !IsDetected()) // The error is ignored if not detected
        return;
    BiggerSize_IsReported = true;
    string Detail = "element at offset " + to_string(Element_Begin_Offset) + ", ";
    if (End == (uint64_t)-1)
        Detail += "unknown size";
    else
        Detail += (IsHeader ? "header end offset " : "end offset ") + to_string(End);
    Detail += Level > 1 ? ", parent end offset " : ", file size ";
    Detail += to_string(Levels[Level - 1].Offset_End);
    Undecodable(undecodable::BiggerSizeElement, Detail);
}

//---------------------------------------------------------------------------
void matroska::End()
{
    if (!Actions[Action_Decode] && !Actions[Action_Check])
    {
        return;
    }

    // File system metadata of the attachments created before their reversibility data was parsed
    for (auto& AttachedFile : AttachedFiles)
        if (AttachedFile.second.IsWrittenWithoutMetadata && AttachedFile.second.Metadata)
        {
            FrameWriter_Template->WriteMetadata(AttachedFile.first, AttachedFile.second.Metadata);
            AttachedFile.second.IsWrittenWithoutMetadata = false;
        }

    // Write end of the file if the file is unique per track
    if (ReversibilityData && ReversibilityData->Unique() && !Compound_IsNotDecoded)
    {
        FrameWriter_Template->OutputFileName = ReversibilityData->Data(reversibility::element::FileName, 0);
        FrameWriter_Template->Metadata = ReversibilityData->FileMetadata(0);
        FrameWriter_Template->Mode[frame_writer::IsNotBegin] = true;
        FrameWriter_Template->Mode[frame_writer::IsNotEnd] = false;
        raw_frame RawFrame;
        RawFrame.FrameProcess = FrameWriter_Template;
        if (NoOutputCheck) // TODO: remove check when hash and output check at same time is supported for Compound output
            RawFrame.Process();
    }

    // Directories, as unzip: created if missing (e.g. empty directories), file system metadata restored only on the created ones,
    // after the creation of their content and the deepest first (the restored modification time is not changed by the creation of
    // a sub-directory, a read-only directory does not block the creation)
    if (!Directories.empty() && !FrameWriter_Template->Mode[frame_writer::NoWrite])
    {
        for (const auto& Directory : Directories)
            if (!Directory.Name.empty())
                FrameWriter_Template->MakeDirectory(Directory.Name);
        sort(Directories.begin(), Directories.end(), [](const directory& l, const directory& r) { return l.Name > r.Name; }); // A sub-directory before its parent
        for (const auto& Directory : Directories)
            if (!Directory.Name.empty() && Directory.Metadata && FrameWriter_Template->IsCreatedDirectory(Directory.Name))
                FrameWriter_Template->WriteMetadata(Directory.Name, Directory.Metadata);
        Directories.clear();
    }
}

//---------------------------------------------------------------------------
#define TEST_OUTPUT(_NAME, _FLAVOR) { if (auto Parser = InitOutput(new _NAME(Errors), raw_frame::flavor::_FLAVOR)) return Parser; }
input_base_uncompressed_compound* matroska::InitOutput_Find()
{
    if (!ReversibilityData)
        return nullptr;

    TEST_OUTPUT(avi, AVI);

    return nullptr;
}

//---------------------------------------------------------------------------
input_base_uncompressed_compound* matroska::InitOutput(input_base_uncompressed_compound* PotentialParser, raw_frame::flavor Flavor)
{
    PotentialParser->Actions.set(Action_Encode);
    PotentialParser->Actions.set(Action_AcceptTruncated);
    if (ReversibilityData->Unique())
    {
        // The begin of the content will not be parsed again, checking now
        if (Actions[Action_Conch])
            PotentialParser->Actions.set(Action_Conch);
        if (Actions[Action_Coherency])
            PotentialParser->Actions.set(Action_Coherency);
    }
    if (PotentialParser->Parse(ReversibilityData->Data(reversibility::element::InData)))
    {
        delete PotentialParser;
        return nullptr;
    }

    if (!PotentialParser->IsSupported())
    {
        delete PotentialParser;
        Undecodable(matroska_issue::undecodable::ReversibilityData_UnreadableFrameHeader);
        return nullptr;
    }

    if (!ReversibilityData->Unique())
    {
        // The begin of the content will be checked by frame
        if (Actions[Action_Conch])
            PotentialParser->Actions.set(Action_Conch);
        if (Actions[Action_Coherency])
            PotentialParser->Actions.set(Action_Coherency);
    }

    FrameWriter_Template->Compound = PotentialParser;
    for (auto TrackInfo_Item : TrackInfo)
        TrackInfo_Item->UpdateReversibility(ReversibilityData, FrameWriter_Template->Compound, Flavor);

    return PotentialParser;
}
