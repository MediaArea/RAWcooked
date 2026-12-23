/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Compressed/RAWcooked/IntermediateWrite.h"
#include "Lib/Common/Common.h"
using namespace std;

//---------------------------------------------------------------------------
// Errors

namespace intermediatewrite_issue {

namespace undecodable
{

static const char* MessageText[] =
{
    "cannot create directory",
    "cannot create file",
    "file already exists",
    "cannot write to the file",
    "cannot remove file",
    "file is becoming too big",
    "reversibility data file (can not be read, or its size changed)",
};

enum code : uint8_t
{
    CreateDirectory,
    FileCreate,
    FileAlreadyExists,
    FileWrite,
    FileRemove,
    FileBecomingTooBig,
    ReversibilityFileRead,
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

} // intermediatewrite_issue

//---------------------------------------------------------------------------
intermediate_write::intermediate_write()
{
}

//---------------------------------------------------------------------------
intermediate_write::~intermediate_write()
{
    Close();
}

//---------------------------------------------------------------------------
bool intermediate_write::Close()
{
    if (!File.IsOpen())
        return false;
    Flush();
    auto SetEndOfFile_Result = File.SetEndOfFile();
    if (File.Close() || SetEndOfFile_Result) // Some write errors are known only when the file is closed (e.g. network storage)
    {
        if (Errors)
            Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileWrite, FileName);
        return true;
    }

    return false;
}

//---------------------------------------------------------------------------
bool intermediate_write::Delete()
{
    if (!File_WasCreated)
        return true;

    // Delete the temporary file
    #if defined(_WIN32) || defined(_WINDOWS)
    int Result = _wremove(WideFileName(FileName).c_str());
    #else //defined(_WIN32) || defined(_WINDOWS)
    int Result = remove(FileName.c_str());
    #endif //defined(_WIN32) || defined(_WINDOWS)
    if (Result)
    {
        if (Errors)
            Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileRemove, FileName);
        return true;
    }

    return false;
}

//---------------------------------------------------------------------------
bool intermediate_write::Rename(const string& NewFileName)
{
    if (!File_WasCreated)
        return true;

    // Delete the temporary file
    #if defined(_WIN32) || defined(_WINDOWS)
    int Result = _wrename(WideFileName(FileName).c_str(), WideFileName(NewFileName).c_str());
    #else //defined(_WIN32) || defined(_WINDOWS)
    int Result = rename(FileName.c_str(), NewFileName.c_str());
    #endif //defined(_WIN32) || defined(_WINDOWS)
    if (Result)
    {
        if (Errors)
            Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileRemove, FileName);
        return true;
    }

    FileName = NewFileName;
    return false;
}

//---------------------------------------------------------------------------
void intermediate_write::SetErrorFileBecomingTooBig()
{
    if (Errors)
    {
        Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileBecomingTooBig, FileName);
    }
}

//---------------------------------------------------------------------------
void intermediate_write::SetErrorFileWrite()
{
    if (Errors)
        Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileWrite, FileName);
}

//---------------------------------------------------------------------------
void intermediate_write::SetErrorReversibilityFileRead()
{
    if (Errors)
        Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::ReversibilityFileRead, FileName);
}

//---------------------------------------------------------------------------
void intermediate_write::WriteToDisk(const uint8_t* Buffer, size_t Buffer_Size)
{
    if (!File_WasCreated)
    {
        bool RejectIfExists = (Mode && *Mode == AlwaysYes) ? false : true;
        if (file::return_value Result = File.Open_WriteMode(string(), FileName, RejectIfExists))
        {
            if (RejectIfExists && Result == file::Error_FileAlreadyExists && Mode && *Mode == Ask && Ask_Callback)
            {
                user_mode NewMode = Ask_Callback(Mode, FileName, string(), false, ProgressIndicator_IsPaused, ProgressIndicator_IsEnd);
                if (NewMode == AlwaysYes)
                    Result = File.Open_WriteMode(string(), FileName, false);
            }

            if (Result)
            {
                if (Errors)
                    switch (Result)
                    {
                        case file::Error_CreateDirectory:       Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::CreateDirectory, FileName); break;
                        case file::Error_FileCreate:            Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileCreate, FileName); break;
                        case file::Error_FileAlreadyExists:     Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileAlreadyExists, FileName); break;
                        default:                                Errors->Error(IO_IntermediateWriter, error::type::Undecodable, (error::generic::code)intermediatewrite_issue::undecodable::FileWrite, FileName); break;
                    }
                return;
            }
        }

        File_WasCreated = true;
    }

    Pending.insert(Pending.end(), Buffer, Buffer + Buffer_Size);
    if (Pending.size() >= 4 * 1024 * 1024)
        Flush();
}

//---------------------------------------------------------------------------
void intermediate_write::Flush()
{
    if (Pending.empty())
        return;
    if (File.Write(Pending.data(), Pending.size()))
        SetErrorFileWrite();
    else
        Written_Size += Pending.size();
    Pending.clear();
}
