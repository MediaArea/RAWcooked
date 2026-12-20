/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#pragma once
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdint>
#include <cstddef>
#include <string>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Defines the maximum bit size of a pixel
typedef int32_t pixel_t;

//---------------------------------------------------------------------------
// Defines the mode of user interaction

enum user_mode
{
    Ask,
    AlwaysNo,
    AlwaysYes,
};
// Question to the user: may the existing file FileName be overwritten? Returns AlwaysYes (overwrite) or AlwaysNo
// Mode: if not null and not Ask, it is the answer (no question); if Always is true, the answer may be stored there for all the other files
// ExtraText: to be shown after the file name in the question
// ProgressIndicator_IsPaused and ProgressIndicator_IsEnd, if not null: the first one is set then the second one is notified before the question, the first one is reset then the second one is notified after it, so that the progress indicator written by the library does not overwrite the question (not needed if the messages of the library are not shown as they are written)
// Called from the thread of core::Run() or from another thread of the library (e.g. the ones writing the decoded files), one call at a time; the thread of the progress indicator reads ProgressIndicator_IsPaused meanwhile
typedef user_mode(*ask_callback)(user_mode* Mode, const string& FileName, const string& ExtraText, bool Always, atomic<bool>* ProgressIndicator_IsPaused, condition_variable* ProgressIndicator_IsEnd);
typedef bool(*question_callback)(const string& Question); // Question to the user with a yes or no answer, true if yes
// Question to the user: the file FileName, to edit, is used by another program
// All: on input, true if "for all the other files" is proposed as it was answered to the previous question; on output, true if the answer is for all the other files of the run in the same case (not with Abort)
// Called from any thread of the library, one call at a time
enum class inuse_answer
{
    Retry,                      // The file is tried again
    Ignore,                     // This file is not edited
    Abort,                      // The run stops, the files which are not yet edited are left as they are
};
typedef inuse_answer(*inuse_callback)(const string& FileName, bool* All);
// Question to the user: the file FileName is half written by an edit whose rewrite in place was interrupted, Backup is its content before the edit; true if the file must be restored from Backup
// Called from any thread of the library, one call at a time
typedef bool(*restore_callback)(const string& FileName, const string& Backup);
typedef int(*run_callback)(const string& Command, string* Output); // Run of an external program by the user interface instead of the system functions; Output: receives the standard output of the program if not null (else its output is for the user). Returns the exit status of the program (not 0 if it can not be run)


//---------------------------------------------------------------------------
// Progress of the current operation, for user interfaces reading it from another thread
struct progress
{
    atomic<uint64_t>            Current{ 0 };
    atomic<uint64_t>            Total{ 0 }; // 0 if unknown
};

//---------------------------------------------------------------------------
// Hash types
typedef std::array<uint8_t, 16> md5;

//---------------------------------------------------------------------------
// Platform specific
void FormatPath(string& s);
string QuotedName(const string& Name); // Name between double quotes for the command line of an external program; on Unix, with the characters which are special for the shell inside double quotes escaped (a name is never expanded nor run by the shell)
#if defined(_WIN32) || defined(_WINDOWS)
    static const char PathSeparator = '\\';
    string Cmd_PercentEscaped(const string& Command); // Command run by cmd: each % escaped (else %...% is expanded, also inside double quotes); not for a displayed command, which may be run by another shell
#else
    static const char PathSeparator = '/';
#endif

//---------------------------------------------------------------------------
// File names
bool FileName_FrameNumber(const string& Name, size_t& Number_Pos, size_t& Number_Size); // Frame number of a file of a sequence: the last digits (up to 9) of the file name, not of the directory names; Number_Pos is the position of its first digit and Number_Size its count of digits, false if the file name has no digit
bool FileName_FrameNumber(const string& Name, uint64_t& Number); // Same, value of the frame number

// Range of files of an image sequence: its start and its end are a frame number in the file name (see FileName_FrameNumber(), compared as
// numbers) or a time from the start of the stream (position of a file among the files present, from the frame rate), its end may be a count of
// files from the start or a duration
struct file_range
{
    enum unit : uint8_t
    {
        Unit_None,                  // First file, last file
        Unit_Number,                // Frame number, the end is included
        Unit_Time,                  // Microseconds from the start of the stream, the end is excluded
        Unit_Count,                 // Count of files from the start (end only), only the files present (a gap is not counted)
        Unit_Duration,              // Microseconds from the start (end only), the count of files is computed from it and the frame rate
    };
    unit                        Start_Unit = Unit_None;
    unit                        End_Unit = Unit_None;
    uint64_t                    Start = 0;
    uint64_t                    End = 0;
    string                      Start_Option; // Option which sets the start, for the messages
    string                      End_Option; // Option which sets the end
    string                      Options; // Options and values as given on the command line

    bool                        IsSet() const { return Start_Unit != Unit_None || End_Unit != Unit_None; }
};

//---------------------------------------------------------------------------
// Common types
typedef uint8_t bitdepth;
enum class sign : uint8_t
{
    U, // Unsigned
    S, // Signed
    F, // Float
};
enum class endianness : bool
{
    LE, // Little Endian
    BE, // Big Endian
};
enum class colorspace : uint8_t
{
    RGB,
    RGBA,
    Y,
};
typedef uint8_t channels;
enum class samplerate_code : uint8_t
{
    _44100,
    _48000,
    _96000,
};

//---------------------------------------------------------------------------
// Conversions
samplerate_code SampleRate2Code(uint32_t SampleRate);
size_t Colorspace2Count(colorspace ColorSpace);

//---------------------------------------------------------------------------
// Display
const char* Sign_String(sign Sign);
const char* Endianess_String(endianness Endianness);
const char* ColorSpace_String(colorspace ColorSpace);
const char* SamplesPerSec_String(samplerate_code SampleRateCode);
string BitDepth_String(bitdepth BitDepth);
string Channels_String(channels Channels);
string Raw_Flavor_String(bitdepth BitDepth, sign Sign, endianness Endianness, colorspace ColorSpace);
string PCM_Flavor_String(bitdepth BitDepth, sign Sign, endianness Endianness, channels Channels, samplerate_code SamplesPerSecCode);

//---------------------------------------------------------------------------
// Enums
#define ENUM_BEGIN(_NAME) static const size_t __##_NAME##_line = __LINE__; enum class _NAME : uint8_t {
#define ENUM_END(_NAME) }; static const size_t _NAME##_Max = __LINE__ - __##_NAME##_line - 1;
