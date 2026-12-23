/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include "Lib/Common/Common.h"
#include "zlib.h"
#include <algorithm>
#include <cstring>
#include <mutex>
using namespace std;
//---------------------------------------------------------------------------

// Library name and version
const char* LibraryName = "RAWcooked";
const char* LibraryVersion = "26.11";

// EBML
static const uint32_t Name_EBML = 0x0A45DFA3;
static const uint32_t Name_EBML_Doctype = 0x0282;
static const uint32_t Name_EBML_DoctypeVersion = 0x0287;
static const uint32_t Name_EBML_DoctypeReadVersion = 0x0285;

// Top level
static const uint32_t Name_RawCooked = 0x7263; // "rc", RAWcooked root
static const uint32_t Name_RawCookedSegment = 0x7273;    // "rs", RAWcooked Segment part
static const uint32_t Name_RawCookedAttachment = 0x7261; // "ra" RAWcooked Attachment part
static const uint32_t Name_RawCookedTrack = 0x7274;      // "rt", RAWcooked Track part
static const uint32_t Name_RawCookedBlock = 0x7262;      // "rb", RAWcooked BlockGroup part
static const uint32_t Name_RawCookedDirectory = 0x7264;  // "rd", RAWcooked Directory part

// File data
static const uint32_t Name_RawCooked_BeforeData = 0x01;
static const uint32_t Name_RawCooked_AfterData = 0x02;
static const uint32_t Name_RawCooked_MaskBaseBeforeData = 0x03;     // In Track only, mask
static const uint32_t Name_RawCooked_MaskBaseAfterData = 0x04;      // In Track only, mask
static const uint32_t Name_RawCooked_MaskAdditionBeforeData = 0x03; // In BlockGroup only, addition to the mask
static const uint32_t Name_RawCooked_MaskAdditionAfterData = 0x04;  // In BlockGroup only, addition to the mask
static const uint32_t Name_RawCooked_InData = 0x05;
static const uint32_t Name_RawCooked_MaskBaseInData = 0x06;         // In Track only, mask
static const uint32_t Name_RawCooked_MaskAdditionInData = 0x06;     // In BlockGroup only, addition to the mask
// File text metadata
static const uint32_t Name_RawCooked_FileName = 0x10;
static const uint32_t Name_RawCooked_MaskBaseFileName = 0x11;     // In Track only, mask
static const uint32_t Name_RawCooked_MaskAdditionFileName = 0x11; // In BlockGroup only, addition to the mask
// File stats
static const uint32_t Name_RawCooked_FileHash = 0x20;
// File number metadata
static const uint32_t Name_RawCooked_FileSize = 0x30;
static const uint32_t Name_RawCooked_MaskBaseFileSize = 0x31;     // In Track only, mask (not used)
static const uint32_t Name_RawCooked_MaskAdditionFileSize = 0x31; // In BlockGroup only, addition to the mask (not used)
// File system metadata, Name_RawCooked_FileSystem + file_metadata::field
static const uint32_t Name_RawCooked_FileSystem = 0x40;
// Global information
static const uint32_t Name_RawCooked_LibraryName = 0x70;
static const uint32_t Name_RawCooked_LibraryVersion = 0x71;
static const uint32_t Name_RawCooked_PathSeparator = 0x72;
// Parameters
static const char* DocType = "rawcooked";
static const uint8_t DocTypeVersion = 1;
static const uint8_t DocTypeReadVersion = 1;

//---------------------------------------------------------------------------
enum hashformat
{
    HashFormat_MD5,
};

//---------------------------------------------------------------------------
static size_t Size_EB(uint64_t Value)
{
    size_t S_l = 1;
    while (Value >> (S_l * 7))
        S_l++;
    if (Value == (uint64_t)-1 >> ((sizeof(Value) - S_l) * 8 + S_l))
        S_l++;
    return S_l;
}

//---------------------------------------------------------------------------
static size_t Size_Number(uint64_t Value)
{
    size_t S_l = 1;
    while (Value >> (S_l * 8))
        S_l++;
    return S_l;
}

//---------------------------------------------------------------------------
class compressed_buffer : public buffer_base
{
public:
    compressed_buffer() : buffer_base() {}
    compressed_buffer(const buffer_base& Content, const buffer_base& Mask = buffer()) : buffer_base() { if (Content) Assign(Content, Mask); }
    ~compressed_buffer();

    void                        Assign(const buffer_base& Content, const buffer_base& Mask = buffer());

    bool                        IsUsingMask() const;
    size_t                      UncompressedSize() const;

private:
    buffer                      Masked; // Size is the max size
    buffer                      Compressed; // Size is the max size
    uLongf                      UncompressedSize_ = 0;
    bool                        IsUsingMask_ = false;
};

//---------------------------------------------------------------------------
compressed_buffer::~compressed_buffer()
{
}

//---------------------------------------------------------------------------
void compressed_buffer::Assign(const buffer_base& Content, const buffer_base& Mask)
{
    // If empty
    if (!Content)
    {
        ClearBase();
        UncompressedSize_ = 0;
        IsUsingMask_ = false;
        return;
    }

    // Mask
    auto Content_Size = Content.Size();
    const uint8_t* Temp;
    if (!Mask.Empty())
    {
        if (Content_Size > Masked.Size())
            Masked.Create(Content_Size);
        for (size_t i = 0; i < Content_Size && i < Mask.Size(); i++)
            Masked[i] = Content[i] - Mask[i]; // Inverse apply mask
        if (Content_Size > Mask.Size())
            memcpy(Masked.Data() + Mask.Size(), Content.Data() + Mask.Size(), Content_Size - Mask.Size());
        Temp = Masked.Data();
        IsUsingMask_ = true;
    }
    else
    {
        Temp = Content.Data();
        IsUsingMask_ = false;
    }

    // Compression
    if (Content_Size > (uLongf)-1) // Unlikely
    {
        AssignBase(Content);
        UncompressedSize_ = 0;
        return;
    }
    if (Content_Size > Compressed.Size())
        Compressed.Create(Content_Size);
    UncompressedSize_ = (uLongf)Content_Size;
    auto dest = (Bytef*)Compressed.Data();
    auto destLen = UncompressedSize_;
    auto src = (const Bytef*)Temp;
    auto srcLen = (uLong)Content.Size();
    if (compress2(dest, &destLen, src, srcLen, 1) < 0)
    {
        // Uncompressed
        AssignBase(src, srcLen);
        UncompressedSize_ = 0;
        return;
    }
    AssignBase(dest, destLen); // External size is the compressed size, not the maximal buffer size
    UncompressedSize_ = srcLen;
}

//---------------------------------------------------------------------------
bool compressed_buffer::IsUsingMask() const
{
    return IsUsingMask_;
}

//---------------------------------------------------------------------------
size_t compressed_buffer::UncompressedSize() const
{
    return UncompressedSize_;
}

//---------------------------------------------------------------------------
class ebml_writer
{
public:
    // Constructor / Destructor
    ~ebml_writer();

    // Types
    void EB(uint64_t Size);
    void Block(uint32_t Name, uint64_t Size, const uint8_t* Data);
    void BlockHeaderOnly(uint32_t Name, size_t Size);
    void String(uint32_t Name, const char* Data);
    void Number(uint32_t Name, uint64_t Number);
    void SignedNumber(uint32_t Name, int64_t Number);
    void DataWithEncodedPrefix(uint32_t Name, uint64_t Prefix, const buffer_base& Data);
    void CompressableData(uint32_t Name, const compressed_buffer& Buffer);

    // Blocks
    void Block_Begin(uint32_t Name);
    void Block_End(size_t Extra = 0);

    // Buffer
    void Set1stPass();
    void Set2ndPass();
    uint8_t* GetBuffer();
    size_t GetBufferSize();

private:
    struct block
    {
        size_t HeaderNameSize = 0;
        size_t HeaderSizeSize = 0;
        size_t ContentSize = 0;
        std::vector<block> Blocks;
        size_t GetSize(bool Full = false) const
        {
            size_t Temp = +ContentSize;
            if (Full)
                Temp += HeaderNameSize + HeaderSizeSize;
            for (const auto& Block : Blocks)
                Temp += Block.GetSize(true);
            return Temp;
        }
        void Reverse()
        {
            for (auto& Block : Blocks)
                Block.Reverse();
            reverse(Blocks.begin(), Blocks.end()); // We'll decrement size for keeping track about where we are
        }
    };
    std::vector<block> Blocks;
    size_t Blocks_Level = 0;
    std::vector<block>* Blocks_Current()
    {
        std::vector<block>* Current = &Blocks;
        for (size_t i = 1; i < Blocks_Level; i++)
        {
            Current = &(*Current)[Current->size() - 1].Blocks;
        }
        return Current;
    }
    void Blocks_New()
    {
        auto Current = Blocks_Current();
        Current->resize(Current->size() + 1);
    }
    uint8_t* Buffer = nullptr;
    size_t Buffer_PreviousOffset = 0;
    size_t Buffer_Offset = 0;
    size_t Buffer_MaxSize = 0;
    bool   IsSecondPass_ = false;
};

//---------------------------------------------------------------------------
void ebml_writer::EB(uint64_t Size)
{
    size_t S_l = Size_EB(Size);

    if (IsSecondPass_)
    {
        uint64_t S2 = Size | (((uint64_t)1) << (S_l * 7));
        while (S_l)
        {
            Buffer[Buffer_Offset] = (uint8_t)(S2 >> ((S_l - 1) * 8));
            Buffer_Offset++;
            S_l--;
        }

    }
    else
        Buffer_Offset += S_l;
}

//---------------------------------------------------------------------------
void ebml_writer::Block(uint32_t Name, uint64_t Size, const uint8_t* Data)
{
    EB(Name);
    EB(Size);

    if (IsSecondPass_)
    {
        memcpy(Buffer + Buffer_Offset, Data, Size);
    }
    Buffer_Offset += Size;
}

//---------------------------------------------------------------------------
void ebml_writer::BlockHeaderOnly(uint32_t Name, size_t Size)
{
    EB(Name);
    EB(Size);
}

//---------------------------------------------------------------------------
void ebml_writer::String(uint32_t Name, const char* Data)
{
    Block(Name, strlen(Data), reinterpret_cast<const uint8_t*>(Data));
}

//---------------------------------------------------------------------------
void ebml_writer::Number(uint32_t Name, uint64_t Number)
{
    EB(Name);
    size_t S_l = Size_Number(Number);
    EB(S_l);

    if (IsSecondPass_)
    {
        while (S_l)
        {
            Buffer[Buffer_Offset] = (uint8_t)(Number >> ((S_l - 1) * 8));
            Buffer_Offset++;
            S_l--;
        }
    }
    else
        Buffer_Offset += S_l;
}

//---------------------------------------------------------------------------
void ebml_writer::SignedNumber(uint32_t Name, int64_t Number)
{
    EB(Name);
    size_t S_l = 1;
    while (S_l < 8 && (Number < -((int64_t)1 << (S_l * 8 - 1)) || Number >= ((int64_t)1 << (S_l * 8 - 1))))
        S_l++;
    EB(S_l);

    if (IsSecondPass_)
    {
        while (S_l)
        {
            Buffer[Buffer_Offset] = (uint8_t)((uint64_t)Number >> ((S_l - 1) * 8));
            Buffer_Offset++;
            S_l--;
        }
    }
    else
        Buffer_Offset += S_l;
}

//---------------------------------------------------------------------------
void ebml_writer::DataWithEncodedPrefix(uint32_t Name, uint64_t Prefix, const buffer_base& Data)
{
    EB(Name);
    EB(Size_EB(Prefix) + Data.Size());
    EB(Prefix);

    if (IsSecondPass_)
    {
        memcpy(Buffer + Buffer_Offset, Data.Data(), Data.Size());
    }
    Buffer_Offset += Data.Size();
}

//---------------------------------------------------------------------------
void ebml_writer::CompressableData(uint32_t Name, const compressed_buffer& Data)
{
    if (!Data)
        return;
    DataWithEncodedPrefix(Name, Data.UncompressedSize(), Data);
}

//---------------------------------------------------------------------------
void ebml_writer::Block_Begin(uint32_t Name)
{
    size_t Temp = Buffer_Offset;
    EB(Name);
    if (IsSecondPass_)
    {
        EB(Blocks_Current()->back().GetSize());
        if (Blocks_Current()->back().Blocks.empty())
        {
            Blocks_Current()->pop_back();
            auto Blocks_Level_Save = Blocks_Level;
            while (Blocks_Level)
            {
                Blocks_Level--;
                if (!Blocks_Current()->back().Blocks.empty())
                    break;
                Blocks_Current()->pop_back();
            }
            Blocks_Level = Blocks_Level_Save;
        }
    }
    else
    {
        Buffer_PreviousOffset = Buffer_Offset;
        Blocks_New();
        Blocks_Current()->back().HeaderNameSize = Buffer_Offset - Temp;
    }
    Blocks_Level++;
}

//---------------------------------------------------------------------------
void ebml_writer::Block_End(size_t Extra)
{
    if (IsSecondPass_)
    {
    }
    else
    {
        if (Blocks_Current()->back().Blocks.empty())
            Blocks_Current()->back().ContentSize = Buffer_Offset - Buffer_PreviousOffset + Extra;
        size_t Temp = Buffer_Offset;
        EB(Blocks_Current()->back().GetSize(true) + Extra);
        Blocks_Current()->back().HeaderSizeSize += Buffer_Offset - Temp;
    }
    Blocks_Level--;
}

//---------------------------------------------------------------------------
void ebml_writer::Set1stPass()
{
    Blocks.clear();
    Blocks_Level = 0;
    Buffer_PreviousOffset = 0;
    Buffer_Offset = 0;
    IsSecondPass_ = false;
}

//---------------------------------------------------------------------------
void ebml_writer::Set2ndPass()
{
    for (auto& Block : Blocks)
        Block.Reverse();
    reverse(Blocks.begin(), Blocks.end()); // We'll decrement size for keeping track about where we are
    if (Buffer_Offset > Buffer_MaxSize)
    {
        delete[] Buffer;
        Buffer = new uint8_t[Buffer_Offset];
        Buffer_MaxSize = Buffer_Offset;
    }
    Buffer_PreviousOffset = 0;
    Buffer_Offset = 0;
    IsSecondPass_ = true;
}

//---------------------------------------------------------------------------
uint8_t* ebml_writer::GetBuffer()
{
    return Buffer;
}

//---------------------------------------------------------------------------
size_t ebml_writer::GetBufferSize()
{
    return Buffer_Offset;
}

//---------------------------------------------------------------------------
ebml_writer::~ebml_writer()
{
    delete[] Buffer;
}

//---------------------------------------------------------------------------
ENUM_BEGIN(element)
MaskFileName,
MaskBefore,
MaskAfter,
FileName,
Before,
After,
In,
ENUM_END(element)

//---------------------------------------------------------------------------
class rawcooked::private_data
{
public:
    // First frame info
    buffer                      FirstFrame[3];

    // Analysis
    long long                   TotalSize = 0;

    // Info
    bool                        IsNotFirstFrame = false;
    bool                        HasInData = false;

    // Thread synchronization
    std::mutex                  ParseMutex;
    std::condition_variable     ParseCondition;
    uint64_t                    NextIndex = 0;
    bool                        Aborted = false;
};

//---------------------------------------------------------------------------
rawcooked::rawcooked() :
    Data_(new private_data)
{
}

//---------------------------------------------------------------------------
rawcooked::~rawcooked()
{
    Close();
    delete Data_;
}

//---------------------------------------------------------------------------
void rawcooked::Parse(const parse_params& Params, uint64_t Index)
{
    // Cross-platform support
    // RAWcooked file format supports setting of the path separator but
    // we currently set all to "/", which is supported by both Windows and Unix based platforms
    // On Windows, we convert "\" to "/" as both are considered as path separators and Unix-based systems don't consider "\" as a path separator
    // If not doing this, files are not considered as in a sub-directory when encoded with a Windows platform then decoded with a Unix-based platform.
    // FormatPath(OutputFileName); // Already done elsewhere

    // FileName
    auto FileNameData = (const uint8_t*)Params.InputFile_Name.c_str();
    auto FileNameData_Size = Params.InputFile_Name.size();

    // Create mask when needed (no need of thread fence as first frame is always single thread)
    auto& FirstFrame = Data_->FirstFrame;
    auto IsNotFirstFrame = Data_->IsNotFirstFrame;
    if (!Params.Unique && !IsNotFirstFrame)
    {
        Data_->IsNotFirstFrame = true; // We do not update IsNotFirstFrame because we need to keep this parsing as first frame parsing
        Data_->HasInData = Params.InData_Size;
        FirstFrame[(size_t)element::MaskFileName].Create(FileNameData, FileNameData_Size);
        FirstFrame[(size_t)element::MaskBefore].Create(Params.BeforeData, Params.BeforeData_Size);
        FirstFrame[(size_t)element::MaskAfter].Create(Params.AfterData, Params.AfterData_Size);
    }

    // Apply mask and/or compress when useful
    compressed_buffer TempBuffers[element_Max];
    TempBuffers[(size_t)element::MaskFileName].Assign(Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskFileName]));
    TempBuffers[(size_t)element::MaskBefore].Assign(Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskBefore]));
    TempBuffers[(size_t)element::MaskAfter].Assign(Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskAfter]));
    TempBuffers[(size_t)element::FileName].Assign(buffer_view(FileNameData, FileNameData_Size), Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskFileName]));
    TempBuffers[(size_t)element::Before].Assign(buffer_view(Params.BeforeData, Params.BeforeData_Size), Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskBefore]));
    TempBuffers[(size_t)element::After].Assign(buffer_view(Params.AfterData, Params.AfterData_Size), Params.Unique ? buffer_view() : buffer_view(FirstFrame[(size_t)element::MaskAfter]));
    TempBuffers[(size_t)element::In].Assign(buffer_view(Params.InData, Params.InData_Size));

    ebml_writer Writer;
    Writer.Set1stPass();
    for (uint8_t Pass = 0; Pass < 2; Pass++)
    {
        // EBML header
        if (!File.IsOpen())
        {
            Writer.Block_Begin(Name_EBML);
            Writer.String(Name_EBML_Doctype, DocType);
            Writer.Number(Name_EBML_DoctypeVersion, ReversibilityFile ? 2 : 1);
            Writer.Number(Name_EBML_DoctypeReadVersion, ReversibilityFile ? 2 : 1);
            Writer.Block_End();
        }

        if (ReversibilityFile)
        {
            auto Start = Writer.GetBufferSize();
            Writer.Block_Begin(Name_RawCooked);

            if (!Pass)
            {
                Writer.Block_End(ReversibilityFile->Size() - Start);

                // Init 2nd pass
                Writer.Set2ndPass();
            }
            else
            {
                // Copy content
                Flush();
                File_WasCreated = true;
                if (File.Open_WriteMode(string(), FileName))
                {
                    SetErrorFileBecomingTooBig(); //TODO: dedicated error
                    return;
                }
                if (File.Seek(0, file::End))
                {
                    SetErrorFileBecomingTooBig(); //TODO: dedicated error
                    return;
                }
                WriteToDisk(Writer.GetBuffer(), Writer.GetBufferSize());

                size_t CopySize = 1024 * 1024;
                auto End = ReversibilityFile->Size();
                for (size_t Offset = Start; Offset < End; Offset += CopySize)
                {
                    auto CopySize_Max = End - Offset;
                    if (CopySize > CopySize_Max)
                        CopySize = CopySize_Max;
                    WriteToDisk(ReversibilityFile->Data() + Offset, CopySize);
                    ReversibilityFile->Remap();
                }

                return;
            }

            continue;
        }

        // Segment, also for a container after other files: its data is in a segment
        if (!File.IsOpen() || Params.IsContainer)
        {
            Writer.Block_Begin(Name_RawCookedSegment);
            Writer.String(Name_RawCooked_LibraryName, LibraryName);
            Writer.String(Name_RawCooked_LibraryVersion, LibraryVersion);
            if (!Params.IsContainer)
                Writer.Block_End();
        }

        // Track (or attachment) only
        if (!IsNotFirstFrame && !Params.IsContainer)
        {
            Writer.Block_Begin(Params.IsDirectory ? Name_RawCookedDirectory : Params.IsAttachment ? Name_RawCookedAttachment : Name_RawCookedTrack);
            if (!Params.Unique && FirstFrame[(size_t)element::MaskFileName])
                Writer.CompressableData(Name_RawCooked_MaskBaseFileName, TempBuffers[(size_t)element::MaskFileName]);
            if (!Params.Unique && FirstFrame[(size_t)element::MaskBefore])
                Writer.CompressableData(Name_RawCooked_MaskBaseBeforeData, TempBuffers[(size_t)element::MaskBefore]);
            if (!Params.Unique && FirstFrame[(size_t)element::MaskAfter])
                Writer.CompressableData(Name_RawCooked_MaskBaseAfterData, TempBuffers[(size_t)element::MaskAfter]);
            if (!Params.Unique)
                Writer.Block_End();
        }

        // Block only
        if (IsNotFirstFrame || !Params.Unique)
            Writer.Block_Begin(Name_RawCookedBlock);

        // Common to track and block parts
        Writer.CompressableData(TempBuffers[(size_t)element::FileName].IsUsingMask() ? Name_RawCooked_MaskAdditionFileName : Name_RawCooked_FileName, TempBuffers[(size_t)element::FileName]);
        if (Params.InputFile_Metadata)
        {
            // File system metadata, just after the file name: known when the content is written by a decoder (e.g. attachments)
            const auto& Metadata = *Params.InputFile_Metadata;
            for (uint8_t i = 0; i < file_metadata::field_Max; i++)
            {
                auto Field = (file_metadata::field)i;
                if (!Metadata.Has(Field))
                    continue;
                if (file_metadata::IsSigned(Field))
                    Writer.SignedNumber(Name_RawCooked_FileSystem + i, (int64_t)Metadata.Get(Field));
                else
                    Writer.Number(Name_RawCooked_FileSystem + i, Metadata.Get(Field));
            }
        }
        Writer.CompressableData(TempBuffers[(size_t)element::Before].IsUsingMask() ? Name_RawCooked_MaskAdditionBeforeData : Name_RawCooked_BeforeData, TempBuffers[(size_t)element::Before]);
        Writer.CompressableData(TempBuffers[(size_t)element::After].IsUsingMask() ? Name_RawCooked_MaskAdditionAfterData : Name_RawCooked_AfterData, TempBuffers[(size_t)element::After]);
        Writer.CompressableData(Name_RawCooked_InData, TempBuffers[(size_t)element::In]);
        if (Params.HashValue)
            Writer.DataWithEncodedPrefix(Name_RawCooked_FileHash, HashFormat_MD5, buffer_view(Params.HashValue->data(), Params.HashValue->size()));
        if (Params.InputFile_Size != (uint64_t)-1)
            Writer.Number(Name_RawCooked_FileSize, Params.InputFile_Size);
        Writer.Block_End();

        // Init 2nd pass
        if (!Pass)
            Writer.Set2ndPass();
    }

    // Thread fence: ensure sequential execution in order of Index
    if (!Params.IsAttachment && !Params.IsDirectory)
    {
        std::unique_lock<std::mutex> lock(Data_->ParseMutex);
        Data_->ParseCondition.wait(lock, [this, Index]() { return Data_->NextIndex == Index || Data_->Aborted; });
        if (Data_->Aborted)
            return; // A previous file may never come, the encoding stops so the reversibility data is not needed
    }

    // Write
    WriteToDisk(Writer.GetBuffer(), Writer.GetBufferSize());

    // Handle too big output files
    Data_->TotalSize += Writer.GetBufferSize();
    if (Data_->TotalSize > 0x10000000) // TODO: add an option for avoiding this hard coded value; this value is from FFmpeg (prevent read by FFmpeg, with >= 0x40000000 older FFmpeg create invalid files)
    {
        if (Version == version::mini)
            Version = version::v2;
        if (Version != version::v2)
            SetErrorFileBecomingTooBig();
    }

    // Thread fence: increment NextIndex and notify waiting threads
    if (!Params.IsAttachment && !Params.IsDirectory)
    {
        {
            std::unique_lock<std::mutex> lock(Data_->ParseMutex);
            Data_->NextIndex++;
        }
        Data_->ParseCondition.notify_all();
    }
}

//---------------------------------------------------------------------------
void rawcooked::Abort()
{
    {
        std::unique_lock<std::mutex> lock(Data_->ParseMutex);
        Data_->Aborted = true;
    }
    Data_->ParseCondition.notify_all();
}

//---------------------------------------------------------------------------
void rawcooked::ResetTrack()
{
    Data_->IsNotFirstFrame = 0;
    Data_->NextIndex = 0;
    Data_->Aborted = false;
}

//---------------------------------------------------------------------------
bool rawcooked::HasInData()
{
    return Data_->HasInData;
}
