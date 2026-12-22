/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Common/Common.h"
#include <algorithm>
using namespace std;
//---------------------------------------------------------------------------

//***************************************************************************
// Platform specific
//***************************************************************************

//---------------------------------------------------------------------------
void FormatPath(string& s)
{
    string::size_type i = 0;
    while ((i = s.find('\\', i)) != string::npos)
        s[i++] = '/';
}

//---------------------------------------------------------------------------
string QuotedName(const string& Name)
{
    string Result;
    Result.reserve(Name.size() + 2);
    Result += '\"';
    #if defined(_WIN32) || defined(_WINDOWS)
    Result += Name; // Nothing is escaped, % is escaped only when the command is run by cmd (Cmd_PercentEscaped)
    #else
    for (const auto Char : Name)
    {
        if (Char == '\\' || Char == '\"' || Char == '$' || Char == '`')
            Result += '\\';
        Result += Char;
    }
    #endif
    Result += '\"';
    return Result;
}

//---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WINDOWS)
string Cmd_PercentEscaped(const string& Command)
{
    // cmd has no escape for % inside double quotes, ^% is used out of them
    string Result;
    Result.reserve(Command.size());
    bool InQuotes = false;
    size_t i = 0;
    if (!Command.empty() && Command.front() == '\"')
    {
        // The program reads its name until the next quote, a quoted name of the program is kept
        i = Command.find('\"', 1);
        i = i == string::npos ? Command.size() : (i + 1);
        Result.assign(Command, 0, i);
    }
    for (; i < Command.size(); i++)
    {
        const auto Char = Command[i];
        if (Char == '%')
        {
            if (InQuotes)
            {
                Result.append(Result.size() - 1 - Result.find_last_not_of('\\'), '\\'); // The backslashes before a closing quote are doubled, else the program reads \" as a quote
                Result += "\"^%\"";
            }
            else
                Result += "^%";
            continue;
        }
        if (Char == '\"')
            InQuotes = !InQuotes; // As cmd, without escape of quotes
        Result += Char;
    }
    return Result;
}
#endif

//***************************************************************************
// File names
//***************************************************************************

//---------------------------------------------------------------------------
bool FileName_FrameNumber(const string& Name, size_t& Number_Pos, size_t& Number_Size)
{
    // Only digits in the file name part are a frame number, not digits in the folder names
    size_t Name_Pos = Name.find_last_of("/\\") + 1; // 0 if no folder
    size_t After_Pos = Name.find_last_of("0123456789");
    if (After_Pos == (size_t)-1 || After_Pos < Name_Pos)
        return false; // No frame number, single file

    size_t Before_Pos = Name.find_last_not_of("0123456789", After_Pos);
    if (Before_Pos + 9 < After_Pos)
        Before_Pos = After_Pos - 9;
    Number_Pos = Before_Pos + 1; // 0 if all characters before are digits
    Number_Size = After_Pos + 1 - Number_Pos;
    return true;
}

//---------------------------------------------------------------------------
bool FileName_FrameNumber(const string& Name, uint64_t& Number)
{
    size_t Number_Pos, Number_Size;
    if (!FileName_FrameNumber(Name, Number_Pos, Number_Size))
        return false;
    Number = 0;
    for (size_t i = Number_Pos; i < Number_Pos + Number_Size; i++)
        Number = Number * 10 + (Name[i] - '0');
    return true;
}

//---------------------------------------------------------------------------
// Names written by a system or a storage device: nothing in them is made by the user, or it is not in the content of the directory (e.g. deleted files, thumbnails)
const excluded_name Excluded_Default[] =
{
    // Windows
    { "Thumbs.db", false }, // Thumbnails
    { "desktop.ini", false }, // Display of the directory
    { "$RECYCLE.BIN", false }, // Deleted files
    { "System Volume Information", false },
    // macOS
    { ".DS_Store", false }, // Display of the directory
    { "._*", true }, // AppleDouble: extended attributes and resource fork of another file, on a storage without them; the resource fork may be needed (e.g. audio parameters of Sound Designer II), not the one of an image
    { ".apdisk", false }, // Network share
    { ".fseventsd", false }, // Log of the changes of the volume
    { ".DocumentRevisions-V100", false }, // Previous versions of documents, managed and readable only by the system
    { ".Spotlight-V100", false }, // Search index
    { ".TemporaryItems", false },
    { ".Trashes", false }, // Deleted files
    // Linux
    { ".Trash-*", false }, // Deleted files
    { "lost+found", false }, // File system check
    // NAS
    { "@eaDir", false }, // Synology: thumbnails and extended attributes
    { "#recycle", false }, // Synology: deleted files
    { ".@__thumb", false }, // QNAP: thumbnails
    { "@Recycle", false }, // QNAP: deleted files
    { nullptr, false },
};

//---------------------------------------------------------------------------
// Usual extensions of the image formats (DPX, TIFF, EXR, PSD), the content is not read for the default excluded names
static const char* const Image_Extensions[] = { "dpx", "tif", "tiff", "exr", "psd" };

//---------------------------------------------------------------------------
static bool IsSeparator(char Char)
{
    #if defined(_WIN32) || defined(_WINDOWS)
        return Char == '/' || Char == '\\';
    #else
        return Char == '/';
    #endif
}

//---------------------------------------------------------------------------
static void LowerCase(string& Value)
{
    for (auto& Char : Value)
        if (Char >= 'A' && Char <= 'Z')
            Char += 'a' - 'A';
}

//---------------------------------------------------------------------------
string Path_Clean(const string& Path)
{
    string Result;
    if (!Path.empty() && IsSeparator(Path[0]))
        Result += '/';
    for (size_t Begin = 0; Begin < Path.size();)
    {
        auto End = Begin;
        while (End < Path.size() && !IsSeparator(Path[End]))
            End++;
        if (End != Begin && Path.compare(Begin, End - Begin, "."))
        {
            if (!Result.empty() && Result.back() != '/')
                Result += '/';
            Result.append(Path, Begin, End - Begin);
        }
        Begin = End + 1;
    }
    return Result;
}

//---------------------------------------------------------------------------
bool name_patterns::Add(const string& Pattern, bool IfImage)
{
    pattern Item{ Pattern, Pattern, false, false, IfImage };
    auto Size = Pattern.size();
    for (; Size && IsSeparator(Pattern[Size - 1]); Size--)
        Item.IsDirectory = true;
    for (size_t i = 0; i < Size && !Item.IsPath; i++)
        Item.IsPath = IsSeparator(Pattern[i]);
    if (Item.IsPath || Item.IsDirectory)
        Item.Value = Path_Clean(Pattern);
    LowerCase(Item.Value);
    if (Item.Value.empty() || Item.Value == "/")
        return true;
    Patterns.push_back(Item);
    return false;
}

//---------------------------------------------------------------------------
bool name_patterns::Add(const string& Pattern)
{
    return Add(Pattern, false);
}

//---------------------------------------------------------------------------
void name_patterns::Add_Default()
{
    for (auto Name = Excluded_Default; Name->Pattern; Name++)
    {
        Add(Name->Pattern, Name->IfImage);
        Patterns.back().Text.clear();
    }
}

//---------------------------------------------------------------------------
void name_patterns::Root_Remove(const vector<string>& Roots)
{
    for (auto& Pattern : Patterns)
    {
        if (!Pattern.IsPath)
            continue;
        for (auto Root : Roots)
        {
            Root = Path_Clean(Root);
            LowerCase(Root);
            if (!Root.empty() && Root.back() != '/')
                Root += '/';
            if (!Root.empty() && Pattern.Value.size() > Root.size() && !Pattern.Value.compare(0, Root.size(), Root))
            {
                Pattern.Value.erase(0, Root.size());
                break;
            }
        }
    }
}

//---------------------------------------------------------------------------
static bool Pattern_Match(const string& Pattern, size_t p, const char* Name, const char* Name_End) // From the position p of the pattern
{
    const auto IsContinuation = [](char Char) { return ((unsigned char)Char & 0xC0) == 0x80; }; // UTF-8
    size_t Star = string::npos; // After the last *
    const char* Star_Name = nullptr; // First character which is not in this *
    while (Name != Name_End)
    {
        if (p < Pattern.size() && Pattern[p] == '*')
        {
            Star = ++p;
            Star_Name = Name;
            continue;
        }
        if (p < Pattern.size())
        {
            auto Char = *Name;
            if (IsSeparator(Char))
                Char = '/';
            else if (Char >= 'A' && Char <= 'Z')
                Char += 'a' - 'A';
            if (Pattern[p] == Char)
            {
                p++;
                Name++;
                continue;
            }
            if (Pattern[p] == '?' && Char != '/')
            {
                p++;
                do
                    Name++;
                while (Name != Name_End && IsContinuation(*Name));
                continue;
            }
        }
        if (Star == string::npos || IsSeparator(*Star_Name))
            return false;
        p = Star;
        Name = ++Star_Name;
    }
    while (p < Pattern.size() && Pattern[p] == '*')
        p++;
    return p == Pattern.size();
}

//---------------------------------------------------------------------------
// Position of the name in a path
static size_t Name_Begin(const string& Path)
{
    auto Pos = Path.size();
    while (Pos && !IsSeparator(Path[Pos - 1]))
        Pos--;
    return Pos;
}

//---------------------------------------------------------------------------
static bool IsImageName(const string& Path)
{
    const auto Pos = Path.rfind('.');
    if (Pos == string::npos)
        return false;
    auto Extension = Path.substr(Pos + 1);
    LowerCase(Extension);
    return find(begin(Image_Extensions), end(Image_Extensions), Extension) != end(Image_Extensions);
}

//---------------------------------------------------------------------------
name_patterns::match name_patterns::Match(const string& Path, size_t Root_Size, bool IsDirectory, vector<bool>* Used) const
{
    const auto End = Path.data() + Path.size();
    const auto Name = Path.data() + Name_Begin(Path);
    const auto Relative = Path.data() + min(Root_Size, Path.size());
    if (Used)
        Used->resize(Patterns.size());
    auto Result = Match_No;
    for (size_t i = 0; i < Patterns.size(); i++)
    {
        const auto& Pattern = Patterns[i];
        if (Result == Match_Yes && (!Used || Pattern.Text.empty() || (*Used)[i]))
            continue; // Nothing more to know
        if ((Pattern.IsDirectory && !IsDirectory) || (Pattern.IfImage && (IsDirectory || !IsImageName(Path))))
            continue;
        if (!Pattern_Match(Pattern.Value, Pattern.Value[0] == '/' ? 1 : 0, Pattern.IsPath ? Relative : Name, End)) // '/' is the root directory
            continue;
        if (Used)
            (*Used)[i] = true;
        if (!Pattern.IfImage)
            Result = Match_Yes;
        else if (Result == Match_No)
            Result = Match_IfImage;
    }
    return Result;
}

//---------------------------------------------------------------------------
name_patterns::match name_patterns::Match_WithParents(const string& Path, size_t Root_Size) const
{
    for (auto i = Root_Size; i < Path.size(); i++)
        if (IsSeparator(Path[i]) && Match(Path.substr(0, i), Root_Size, true) == Match_Yes)
            return Match_Yes;
    return Match(Path, Root_Size, false);
}

//---------------------------------------------------------------------------
vector<string> name_patterns::NotUsed(const vector<bool>& Used) const
{
    vector<string> List;
    for (size_t i = 0; i < Patterns.size(); i++)
        if (!Patterns[i].Text.empty() && (i >= Used.size() || !Used[i]))
            List.push_back(Patterns[i].Text);
    return List;
}

//---------------------------------------------------------------------------
string name_patterns::AppleDouble_Image(const string& Path)
{
    return string(Path).erase(Name_Begin(Path), 2); // "._"
}

//---------------------------------------------------------------------------
string FileName_FrameNumber_Text(const string& Name)
{
    size_t Number_Pos, Number_Size;
    if (!FileName_FrameNumber(Name, Number_Pos, Number_Size))
        return Name;
    return Name.substr(Number_Pos, Number_Size);
}

//***************************************************************************
// Range of files
//***************************************************************************

//---------------------------------------------------------------------------
// A time of a range of files selects the file displayed at this time, or the next file if the time is 1/Range_TimeRounding of a frame or
// less before it (rounding error, e.g. a time with 3 decimals)
static const uint64_t Range_TimeRounding = 16;

//---------------------------------------------------------------------------
string file_range::Time_Option() const
{
    if (Start_Unit == Unit_Time)
        return Start_Option;
    if (End_Unit == Unit_Time || End_Unit == Unit_Duration)
        return End_Option;
    return string();
}

//---------------------------------------------------------------------------
void file_range::Select(size_t Count, uint64_t FrameDuration, const function<string(size_t)>& Name, const function<void(size_t)>& Selected) const
{
    // Times: positions among the files present, from the frame rate
    auto Position = [&](uint64_t Time) // Microseconds to the position of the file at this time, floor(time / frame duration + 1 / Range_TimeRounding)
    {
        const auto Time_ns = Time * 1000;
        auto Result = Time_ns / FrameDuration;
        if (FrameDuration - Time_ns % FrameDuration <= FrameDuration / Range_TimeRounding)
            Result++; // Rounding error, next file
        return Result;
    };

    // The end is a time (excluded) or a count of files, -t is from the time of -ss if any
    const auto Start_IsTime = Start_Unit == Unit_Time;
    const uint64_t Begin_Pos = Start_IsTime ? Position(Start) : 0;
    const uint64_t End_Pos = End_Unit == Unit_Time ? Position(End) : (End_Unit == Unit_Duration && Start_IsTime) ? Position(Start + End) : (uint64_t)-1; // Excluded
    const uint64_t Max = End_Unit == Unit_Count ? End : (End_Unit == Unit_Duration && !Start_IsTime) ? Position(End) : (uint64_t)-1;
    const auto HasNumbers = Start_Unit == Unit_Number || End_Unit == Unit_Number;
    uint64_t Selected_Count = 0;
    for (size_t i = (size_t)min<uint64_t>(Begin_Pos, Count); i < Count && i < End_Pos && Selected_Count < Max; i++)
    {
        if (HasNumbers)
        {
            uint64_t Number;
            if (!FileName_FrameNumber(Name(i), Number)
             || (Start_Unit == Unit_Number && Number < Start)
             || (End_Unit == Unit_Number && Number > End))
                continue;
        }
        Selected(i);
        Selected_Count++;
    }
}

//---------------------------------------------------------------------------
string file_range::CountText(size_t Count, const char* Name)
{
    return to_string(Count) + ' ' + Name + (Count > 1 ? "s" : "");
}

//---------------------------------------------------------------------------
string file_range::NoFileText(size_t Count, const string& Name_First, const string& Name_Last) const
{
    auto Text = "no file in the range of files " + Options + ", the image sequence has " + CountText(Count, "file") + ", " + FileName_FrameNumber_Text(Name_First);
    if (Count > 1)
        Text += " to " + FileName_FrameNumber_Text(Name_Last);
    return Text;
}

//***************************************************************************
// Conversions
//***************************************************************************

//---------------------------------------------------------------------------
samplerate_code SampleRate2Code(uint32_t SampleRate)
{
    switch (SampleRate)
    {
    case 44100: return samplerate_code::_44100; break;
    case 48000: return samplerate_code::_48000; break;
    case 96000: return samplerate_code::_96000; break;
    default   : return (samplerate_code)-1;
    }
}

//---------------------------------------------------------------------------
size_t Colorspace2Count(colorspace ColorSpace)
{
    switch (ColorSpace)
    {
    case colorspace::RGB:
        return 3;
    case colorspace::RGBA:
        return 4;
    case colorspace::Y:
        return 1;
    default: return (size_t)-1;
    }
}

//***************************************************************************
// Display
//***************************************************************************

//---------------------------------------------------------------------------
const char* Sign_String(sign Sign)
{
    switch (Sign)
    {
    case sign::S: return "S";
    case sign::U: return "U";
    case sign::F: return "F";
    default: return nullptr;
    }
}

//---------------------------------------------------------------------------
const char* Endianess_String(endianness Endianness)
{
    switch (Endianness)
    {
    case endianness::LE: return "LE";
    case endianness::BE: return "BE";
    default: return nullptr;
    }
}

//---------------------------------------------------------------------------
const char* ColorSpace_String(colorspace ColorSpace)
{
    switch (ColorSpace)
    {
    case colorspace::RGB: return "RGB";
    case colorspace::RGBA: return "RGBA";
    case colorspace::Y: return "Y";
    default: return nullptr;
    }
}

//---------------------------------------------------------------------------
const char* SamplesPerSec_String(samplerate_code SampleRateCode)
{
    switch (SampleRateCode)
    {
    case samplerate_code::_44100: return "44";
    case samplerate_code::_48000: return "48";
    case samplerate_code::_96000: return "96";
    default: return nullptr;
    }
}

//---------------------------------------------------------------------------
string BitDepth_String(bitdepth BitDepth)
{
    return to_string((int)BitDepth);
}

//---------------------------------------------------------------------------
string Channels_String(channels Channels)
{
    return to_string((int)Channels);
}

//---------------------------------------------------------------------------
string Raw_Flavor_String(bitdepth BitDepth, sign Sign, endianness Endianness, colorspace ColorSpace)
{
    string ToReturn("Raw/");
    ToReturn += ColorSpace_String(ColorSpace);
    ToReturn += '/';
    ToReturn += BitDepth_String(BitDepth);
    ToReturn += "bit/";
    ToReturn += Sign_String(Sign);
    if (BitDepth >= 8)
    {
        ToReturn += '/';
        ToReturn += Endianess_String(Endianness);
    }
    return ToReturn;
}

//---------------------------------------------------------------------------
string PCM_Flavor_String(bitdepth BitDepth, sign Sign, endianness Endianness, channels Channels, samplerate_code SamplesPerSecCode)
{
    string ToReturn("PCM/");
    ToReturn += SamplesPerSec_String(SamplesPerSecCode);
    ToReturn += "kHz/";
    ToReturn += BitDepth_String(BitDepth);
    ToReturn += "bit/";
    ToReturn += Channels_String(Channels);
    ToReturn += "ch/";
    ToReturn += Sign_String(Sign);
    if (BitDepth >= 8)
    {
        ToReturn += '/';
        ToReturn += Endianess_String(Endianness);
    }
    return ToReturn;
}

