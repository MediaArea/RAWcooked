/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef IntermediateWriteH
#define IntermediateWriteH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Utils/Errors/Errors.h"
#include "Lib/Utils/FileIO/FileIO.h"
#include <condition_variable>
#include <cstdint>
#include <vector>
#include <cstddef>
#include <string>
using namespace std;
//---------------------------------------------------------------------------

class intermediate_write
{
public:
                                intermediate_write();
                                ~intermediate_write();

    bool                        Close();
    bool                        Delete();
    bool                        Rename(const string& NewwFileName);

    string                      FileName;

    // Errors
    user_mode*                  Mode = nullptr;
    ask_callback                Ask_Callback = nullptr;
    atomic<bool>*               ProgressIndicator_IsPaused = nullptr;
    condition_variable*         ProgressIndicator_IsEnd = nullptr;
    errors*                     Errors = nullptr;
    void                        SetErrorFileBecomingTooBig();
    void                        SetErrorFileWrite();
    void                        SetErrorReversibilityFileRead();

    // File IO
    void WriteToDisk(const uint8_t* Buffer, size_t Buffer_Size); // Written by big blocks, small writes are slow on some network storage
    void Flush(); // Pending data written to the file
    uint64_t                    WrittenSize() const { return Written_Size; } // Without the pending data

protected:
    // File IO
    file                        File;
    bool                        File_WasCreated = false;
    vector<uint8_t>             Pending;
    uint64_t                    Written_Size = 0;
};

//---------------------------------------------------------------------------
#endif
