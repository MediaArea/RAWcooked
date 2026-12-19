/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

 //---------------------------------------------------------------------------
#ifndef ErrorsH
#define ErrorsH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Common/Common.h"
#include <bitset>
#include <cstdint>
#include <string>
#include <vector>
#include <atomic>
#include <mutex>
using namespace std;
class rawcooked;
class filemap;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Parser codes

enum parser
{
    Parser_DPX,
    Parser_TIFF,
    Parser_EXR,
    Parser_WAV,
    Parser_AIFF,
    Parser_AVI,
    Parser_PSD, // After the audio and compound parsers, for keeping the license flags of the previous parsers
    Uncompressed_Max, // After this line, this isn't parsers of uncompressed data
    Parser_Matroska = Uncompressed_Max,
    Parser_ReversibilityData,
    Parser_HashSum,
    Parser_License,
    Parser_Unknown,
    Parser_Max, // After this line, parsers are not really parsers and must be specifically handled
    IO_IntermediateWriter = Parser_Max,
    IO_FileWriter,
    IO_FileChecker,
    IO_FileInput,
    IO_Hashes,
    IO_Max,
};
const char* ParserName(parser ParserCode); // Parsers only (before Parser_Max)

namespace error
{
    ENUM_BEGIN(type)
        Undecodable,
        Unsupported,
        Incoherent,
        Invalid,
    ENUM_END(type)

    namespace common
    {
        enum code : uint8_t;
        extern const char* MessageText[];
    }
    namespace undecodable
    {
        enum code : uint8_t;
    }
    namespace unsupported
    {
        enum code : uint8_t;
    }
    namespace incoherent
    {
        enum code : uint8_t;
    }
    namespace invalid
    {
        enum code : uint8_t;
    }
    namespace generic
    {
        enum code : uint8_t;
    }
    extern const char*** ErrorTexts[];
}

//---------------------------------------------------------------------------
// Helpers

#define IncoherencyMessage "Incoherency between enums and message strings"

//---------------------------------------------------------------------------
class errors
{
public:
    // Constructor / Destructor
    ~errors()                   { DeleteStrings(); }

    // Error message read
    string                      ErrorMessage(); // A copy, the message may be built again by another thread

    // Error message write
    void                        Error(parser Parser, error::type Type, error::generic::code Code);
    void                        Error(parser Parser, error::type Type, error::generic::code Code, const string& String);
    bool                        HasErrors() { return HasErrors_Value.load(); }
    bool                        HasWarnings() { return HasWarnings_Value.load(); }
    size_t                      ErrorCount() { return ErrorCount_Value.load(); } // Errors set since the creation, also after ClearErrors(): a run can know whether new ones came
    void                        ClearErrors() { DeleteStrings(); }

private:
    struct per_parser
    {
        struct info
        {
            size_t              Count = 0; // Parsers
            std::vector<string>*StringList = nullptr; // IO, and parsers for e.g. the names of the files having the error
        };
        std::vector<info>       Codes[error::type_Max];
    };
    std::vector<per_parser>     Parsers;
    string                      ErrorMessageCache;
    void                        DeleteStrings();
    std::atomic<bool>           HasErrors_Value { false };
    std::atomic<bool>           HasWarnings_Value { false };
    std::atomic<size_t>         ErrorCount_Value { 0 };
    std::mutex                  Mutex;
};

#endif
