/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Utils/Errors/Errors.h"
#include "Lib/Utils/FileIO/FileChecker.h"
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
namespace filechecker_issue {

    namespace undecodable
    {

        static const char* MessageText[] =
        {
            "files are not same",
            "missing attachments in compressed file",
            "extra attachments in compressed file",
            "missing attachments in source (extra attachments in compressed file)",
            "extra attachments in source (missing attachments in compressed file)",
            "missing frame in compressed file",
            "extra frame in compressed file",
            "frame (encoder can not decode it)",
            "missing frame in source (extra frames in compressed file)",
            "extra frame in source (missing frames in compressed file)",
            "track format (unsupported)",
            "audio size not same as in the file header (missing or extra audio in compressed file)",
            "frame not at the time of its file (missing or extra frames before it in compressed file)",
            "track, the source files can not be restored (the pixel format is not the one of the source files, e.g. not kept by the FFmpeg used for the encoding)",
            "reversibility data of the file (damaged, or not enough memory)",
            "reversibility data shared by the files of the track (damaged, or not enough memory)",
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

} // filechecker_issue
