/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef ReversibilityDataH
#define ReversibilityDataH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Utils/Buffer/Buffer.h"
#include "Lib/Utils/FileIO/FileMetadata.h"
#include <vector>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Data with its uncompressed size in EBML style (0 if not compressed) then zlib content, empty output and true if not readable
bool UncompressBounded(const uint8_t* Data, size_t Size, buffer& Out);

//---------------------------------------------------------------------------
class reversibility
{
public:
    // Enums
    ENUM_BEGIN(element)
        FileName,
        BeforeData,
        AfterData,
        InData,
    ENUM_END(element)

    // Options
    bool                        FileNames_AreLegacy = false; // Names in the ANSI code page of a previous version on Windows, converted to UTF-8 also where names are kept as is (Linux)

    // Actions - Storing
    void                        SetBaseData(const uint8_t* BaseData);
    void                        SetUnique();
    void                        NewFrame();
    void                        SetDataMask(element Element, const buffer_view& Buffer);
    void                        SetData(element Element, size_t Offset, size_t Size, bool AddMask);
    void                        SetFileSize(uint64_t Value);
    void                        SetFileMetadata(file_metadata::field Field, uint64_t Value);

    // Actions - Parsing
    void                        StartParsing(const uint8_t* BaseData);
    void                        NextFrame();

    // Data
    enum class issue : uint8_t
    {
        None,
        File, // Data of the file not readable
        Common, // Data shared by the files not readable
    };
    buffer                      Data(element Element) const;
    buffer                      Data(element Element, issue& Issue) const; // Issue is changed only if the data is not readable
    buffer                      Data(element Element, size_t Pos, issue* Issue = nullptr) const;

    // Info
    bool                        Unique() const;
    size_t                      Pos() const;
    size_t                      Count() const;
    size_t                      RemainingCount() const;
    size_t                      ExtraCount() const;
    uint64_t                    FileSize() const;
    uint64_t                    FileSize(size_t Pos) const { return FileSize_.Data(Pos); }
    file_metadata               FileMetadata() const { return FileMetadata(Pos_); } // File system metadata of the current frame, empty if none
    file_metadata               FileMetadata(size_t Pos) const;

private:
    struct data
    {
        ~data();

        // Set
        void                    SetDataMask(const buffer_view& Buffer);
        void                    SetData(size_t Pos, size_t Offset, size_t Size, bool AddMask);

        // Get
        buffer                  Data(const uint8_t* BaseData, size_t Pos, issue* Issue) const;

    private:
        buffer                  Mask_;
        struct offset_size
        {
            size_t              Offset;
            size_t              Size;
            bool                AddMask;
        };
        offset_size*            Content_;
        size_t                  MaxCount_ = 0;
    };
    data                        Data_[element_Max];

    struct filesize
    {
        ~filesize();

        // Set
        void                    SetData(size_t Pos, uint64_t Value);

        // Get
        uint64_t                Data(size_t Pos) const;

    private:
        uint64_t*               Content_ = nullptr;
        size_t                  MaxCount_ = 0;
    };
    filesize                    FileSize_;
    std::vector<file_metadata>  FileMetadata_; // Empty if no frame has file system metadata

    size_t                      Pos_ = 0;
    size_t                      Count_ = 0;
    const uint8_t*              BaseData_ = nullptr;
    bool                        Unique_ = false;
};

#endif
