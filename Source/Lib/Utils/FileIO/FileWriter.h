/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef FileWriterH
#define FileWriterH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Utils/RawFrame/RawFrame.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include "Lib/Utils/FileIO/FileMetadata.h"
#include <bitset>
#include <memory>
class matroska;
struct file_output;
class input_base_uncompressed_compound;
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
class frame_writer : public raw_frame_process
{
public:
    // Constructor / Destructor
    frame_writer(const string& BaseDirectory_Source, user_mode* UserMode_Soure, ask_callback Ask_Callback_Source, matroska* M_Source, errors* Errors_Source = nullptr) :
        Mode(),
        Compound(nullptr),
        Output(nullptr),
        BaseDirectory(make_shared<string>(BaseDirectory_Source)),
        UserMode(UserMode_Soure),
        Ask_Callback(Ask_Callback_Source),
        M(M_Source),
        Errors(Errors_Source),
        CreatedDirectories(make_shared<created_directories>())
    {
    }
    frame_writer(const frame_writer& Source) :
        Mode(Source.Mode),
        Compound(Source.Compound),
        Output(nullptr),
        BaseDirectory(Source.BaseDirectory),
        UserMode(Source.UserMode),
        Ask_Callback(Source.Ask_Callback),
        M(Source.M),
        Errors(Source.Errors),
        CreatedDirectories(Source.CreatedDirectories),
        SizeOnDisk(Source.SizeOnDisk)
    {
    }
    frame_writer(const frame_writer* Source) :
        frame_writer(*Source)
    {
    }

    virtual ~frame_writer();

    // Config
    enum mode
    {
        IsNotBegin,
        IsNotEnd,
        NoWrite,
        NoOutputCheck,
        RestoreOwner, // User and group of the file system metadata are restored (POSIX)
        mode_Max,
    };
    bitset<mode_Max>            Mode;
    string                      OutputFileName;
    file_metadata               Metadata; // File system metadata restored on the file when it is created (or replaced) and closed by this writer
    input_base_uncompressed_compound* Compound = nullptr;
    size_t                      Hash_Batch = 0; // Count of frames hashed at the same time by other threads, the hash may wait for them (lower CPU usage), 0 if no wait

    // Base directory, also of all the copies of this writer, not changed after the first use of one of them
    const string&               BaseDirectory_Get() const { return *BaseDirectory; }
    void                        BaseDirectory_Set(const string& Value) { *BaseDirectory = Value; }

    // Info
    bool                        IsWritten = false; // The file was created (or replaced) and closed by this writer

    // File system metadata restored on a file created (or replaced) by a writer, with the base directory, the mode and the errors of this writer
    void                        WriteMetadata(const string& FileName, const file_metadata& FileMetadata);

    // Directory and its missing parents in the base directory of this writer, error reported if it can not be created
    bool                        MakeDirectory(const string& Name);

    // True if the directory did not exist: created by this writer or by a writer copied from the same writer
    bool                        IsCreatedDirectory(const string& Name) const;

private:
    // Actions
    void                        FrameCall(raw_frame* RawFrame);

    bool                        WriteFile(raw_frame* RawFrame);
    bool                        CheckFile(raw_frame* RawFrame);
    bool                        CheckMD5(raw_frame* RawFrame);
    file_output*                Output;
    shared_ptr<string>          BaseDirectory; // Shared by the copies of a writer
    user_mode*                  UserMode;
    ask_callback                Ask_Callback;
    matroska*                   M;
    errors*                     Errors;
    shared_ptr<created_directories> CreatedDirectories; // Shared by the copies of a writer
    size_t                      SizeOnDisk;
};

#endif
