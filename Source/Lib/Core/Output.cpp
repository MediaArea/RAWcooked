/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Core/Output.h"
#include "Lib/Compressed/RAWcooked/IntermediateWrite.h"
#include <cmath>
#include <iostream>
#include <sstream>
#if defined(_WIN32) || defined(_WINDOWS)
#include <direct.h>
#define getcwd _getcwd
#else
#include <unistd.h>
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Template of the names of a sequence, for FFmpeg: a % of the names is doubled, else FFmpeg takes it as the start of a pattern
// The pattern of the number (%0Nd) contains the last digit of the template (the names have no digit after their number), its % is the last one before this digit
static string FFmpeg_Template(const string& Template)
{
    const auto Pattern_End = Template.find_last_of("0123456789");
    const auto Pattern_Begin = Pattern_End == string::npos ? string::npos : Template.rfind('%', Pattern_End);
    string Result;
    Result.reserve(Template.size());
    for (size_t i = 0; i < Template.size(); i++)
    {
        Result += Template[i];
        if (Template[i] == '%' && i != Pattern_Begin)
            Result += '%';
    }
    return Result;
}

//---------------------------------------------------------------------------
// True if FFmpeg takes the name of a file as the pattern of a sequence: each % is followed by another % or by digits then d, the latter once in the name
static bool FFmpeg_IsPattern(const string& Name)
{
    size_t Count = 0;
    for (size_t i = 0; i < Name.size(); i++)
    {
        if (Name[i] != '%')
            continue;
        i++;
        while (i < Name.size() && Name[i] >= '0' && Name[i] <= '9')
            i++;
        if (i >= Name.size())
            return false;
        if (Name[i] == 'd')
            Count++;
        else if (Name[i] != '%')
            return false;
    }
    return Count == 1;
}

//---------------------------------------------------------------------------
// Name of a file in a list of files for FFmpeg: between single quotes, a ' of the name is put out of the quotes and escaped (e.g. it's becomes 'it'\''s')
static string FFmpeg_ListName(const string& Name)
{
    string Result;
    Result.reserve(Name.size() + 2);
    Result += '\'';
    for (const auto Char : Name)
    {
        if (Char == '\'')
            Result += "'\\''";
        else
            Result += Char;
    }
    Result += '\'';
    return Result;
}

//---------------------------------------------------------------------------
int output::Process(global& Global, bool IgnoreReversibilityFile)
{
    if (!Streams.empty())
        return FFmpeg_Command(Global.Inputs[0].c_str(), Global, IgnoreReversibilityFile);
    else if (!Attachments.empty())
    {
        cerr << "Error: no A/V content detected.\nPlease contact info@mediaarea.net if you want support of such content." << endl;
        return 1;
    } 

    return 0;
}

//---------------------------------------------------------------------------
int output::FFmpeg_Command(const char* FileName, global& Global, bool IgnoreReversibilityFile)
{
    // Without encoding, FFmpeg is run for the framemd5 file only: same inputs, nothing about the Matroska file
    const auto FrameMd5Only = Global.FrameMd5Only();

    // The reversibility data of a container is not per track, the one of another file would be used for a track of the container
    if (Streams.size() > 1)
        for (const auto& Stream : Streams)
            if (Stream.IsContainer)
            {
                cerr << "Error: " << Stream.FileName << " (" << Stream.Flavor << ") with other video or audio files is not supported.\nPlease contact info@mediaarea.net if you want support of such content." << endl;
                return 1;
            }

    // Defaults
    if (!FrameMd5Only)
        if (int Value = Global.SetDefaults())
            return Value;
    if (!FrameMd5Only && Global.OutputOptions.find("slices") == Global.OutputOptions.end())
    {
        // Slice count depends on frame size, 0 for the encoder default
        string Slices;
        for (size_t i = 0; i < Streams.size(); i++)
        {
            if (Slices.empty() && !Streams[i].Slices.empty())
                Slices = Streams[i].Slices;
            if (!Streams[i].Slices.empty() && Streams[i].Slices != Slices)
            {
                cerr << "Error: untested multiple slices counts.\nPlease contact info@mediaarea.net if you want support of such file." << endl;
                return 1;
            }
        }
        if (!Slices.empty() && Slices != "0")
            Global.OutputOptions["slices"] = Slices;
    }
    if ((Streams.size() != 1 || !Streams[0].IsContainer) && Global.VideoInputOptions.find("framerate") == Global.VideoInputOptions.end())
    {
        // Looking if any video stream has a frame rate
        string FrameRate;
        for (size_t i = 0; i < Streams.size(); i++)
        {
            if (FrameRate.empty() && !Streams[i].FrameRate.empty())
                FrameRate = Streams[i].FrameRate;
            if (!Streams[i].Slices.empty() && !Streams[i].FrameRate.empty() && Streams[i].FrameRate != FrameRate) // Note: Slices part is used here for detecting video streams. TODO: more explicit track type flagging
            {
                cerr << "Error: untested multiple frame rates.\nPlease contact info@mediaarea.net if you want support of such file" << endl;
                return 1;
            }
        }
        if (!FrameRate.empty())
            Global.VideoInputOptions["framerate"] = FrameRate;
        else
            Global.VideoInputOptions["framerate"] = "24"; // Forcing framerate to 24 in case nothing is available in the input files and command line. TODO: find some autodetect of frame rate based on audio duration
    }
    auto FrameRate = Global.VideoInputOptions.find("framerate");
    if (FrameRate != Global.VideoInputOptions.end())
        Global.VideoInputOptions["r"] = FrameRate->second;

    string Command;
    Command += Global.BinName;
    Command += " -xerror";

    // Disable stdin for ffmpeg
    if (Global.OutputOptions.find("n") != Global.OutputOptions.end() && Global.OutputOptions.find("y") != Global.OutputOptions.end())
        Command += " -nostdin";

    // Info
    bool Problem = false;

    if (Streams.size() > 2 && Global.Actions[Action_Encode] && !Global.License.IsSupported(feature::MultipleTracks))
    {
        if (!Global.Quiet)
            cerr << "*** More than 2 tracks is not supported by the current license key. ***" << endl;
        Problem = true;
    }

    // Input
    vector<intermediate_write*> FilesToRemove;
    for (size_t i = 0; i < Streams.size(); i++)
    {
        if (Streams[i].Problem)
            Problem = true;

        if (Streams[i].FileList.empty()) //Check if it is a template
        {
            // Input options
            if (!Streams[i].Slices.empty())
            {
                for (map<string, string>::iterator Option = Global.VideoInputOptions.begin(); Option != Global.VideoInputOptions.end(); Option++)
                {
                    if (Option->first == "framerate" && Streams.size() == 1 && Streams[i].IsContainer)
                        continue; // Unknown by the demuxer of the container, the frame rate is set by -r
                    Command += " -" + Option->first + ' ' + Option->second;
                }
            }

            // Force input format
            if (!Streams[i].Flavor.compare(0, 4, "DPX/"))
                Command += " -f image2 -c:v dpx";
            if (!Streams[i].Flavor.compare(0, 5, "TIFF/"))
                Command += " -f image2 -c:v tiff";
            if (!Streams[i].Flavor.compare(0, 4, "PSD/"))
                Command += " -f image2 -c:v psd";
            if (!Streams[i].Flavor.compare(0, 4, "EXR/"))
            {
                Command += " -f image2 -c:v exr -consider_float16_as_uint16 1";
                Global.OutputOptions["metadata:s:v"] = "WARNING=\"Pixel content is IEEE 754 floating-point format\"";
            }

            // FileName_StartNumber (if needed)
            if (!Streams[i].FileName_StartNumber.empty())
            {
                Command += " -start_number ";
                Command += Streams[i].FileName_StartNumber;
            }

            // FileName_Template (is the file name if no sequence detected)
            // A % of the names is not the start of a pattern: doubled in a template, and no pattern in the name of a single image
            const auto IsTemplate = !Streams[i].FileName_Template.empty();
            const auto IsImage = !Streams[i].Flavor.compare(0, 4, "DPX/") || !Streams[i].Flavor.compare(0, 5, "TIFF/") || !Streams[i].Flavor.compare(0, 4, "EXR/") || !Streams[i].Flavor.compare(0, 4, "PSD/");
            if (!IsTemplate && IsImage && Streams[i].FileName.find('%') != string::npos)
                Command += " -pattern_type none";
            Command += " -i ";
            Command += QuotedName(IsTemplate ? FFmpeg_Template(Streams[i].FileName_Template) : Streams[i].FileName);
        }
        else // It is a list of files
        {
            // Input options
            if (!Streams[i].Slices.empty())
            {
                for (map<string, string>::iterator Option = Global.VideoInputOptions.begin(); Option != Global.VideoInputOptions.end(); Option++)
                {
                    if (Option->first == "framerate")
                    {
                        Command += " -r " + Option->second;

                        char* FrameRate_End;
                        auto FrameRate_Num = strtod(Option->second.c_str(), &FrameRate_End);
                        decltype(FrameRate_Num) FrameRate_Den;
                        if (FrameRate_End != Option->second.c_str() && *FrameRate_End == '/')
                            FrameRate_Den = strtod(FrameRate_End + 1, &FrameRate_End);
                        else
                            FrameRate_Den = 1;
                        if (!FrameRate_Num || !FrameRate_Den || FrameRate_Num / FrameRate_Den <= 0.5 || FrameRate_Num / FrameRate_Den > 1000 || FrameRate_End != Option->second.c_str() + Option->second.size())
                        {
                            cerr << "Error: issue with frame rate " << Option->second << ".\nPlease contact info@mediaarea.net if you want support of such content." << endl;
                            return 1;
                        }
                        { // Also at the default frame rate of the list reader (25): its list needs the "file" keyword
                            int FrameTimeStamp_Stored = 0;
                            decltype(FrameRate_Num) FrameTimeStamp_Num = 0;

                            auto& FileList = Streams[i].FileList;
                            decltype(Streams[i].FileList) FileList_Temp;
                            FileList_Temp.reserve(FileList.size());
                            char* CurrentPath = nullptr;
                            for (size_t i = 0; i < FileList.size();)
                            {
                                auto j = FileList.find('\n', i);
                                if (j == string::npos)
                                    j = FileList.size();
#if defined(_WIN32) || defined(_WINDOWS)
                                if (i + 2 < FileList.size() && (FileList[i + 1] != ':' || FileList[i + 2] != PathSeparator) && !CurrentPath)
#else
                                if (FileList[i] != PathSeparator && !CurrentPath)
#endif
                                {
                                    CurrentPath = new char[FILENAME_MAX];
                                    if (!getcwd(CurrentPath, FILENAME_MAX))
                                    {
                                        delete[] CurrentPath;
                                        CurrentPath = nullptr;
                                    }
                                }
                                string Name;
                                if (CurrentPath)
                                {
                                    Name.append(CurrentPath);
                                    Name.append(1, PathSeparator);
                                }
                                Name.append(FileList, i, j - i);
                                i = j + 1;
                                FileList_Temp += "file ";
                                FileList_Temp += FFmpeg_ListName(Name);
                                FileList_Temp += '\n';
                                if (FFmpeg_IsPattern(Name)) // FFmpeg would read a sequence from such a name
                                    FileList_Temp += "option pattern_type none\n";
                                FileList_Temp += "duration ";

                                FrameTimeStamp_Num += FrameRate_Den;
                                auto Duration_Temp = int(round(FrameTimeStamp_Num / FrameRate_Num * 1000000)) - FrameTimeStamp_Stored;
                                FileList_Temp += '0' + Duration_Temp / 1000000;
                                FileList_Temp += '.';
                                FileList_Temp += '0' + (Duration_Temp / 100000) % 10;
                                FileList_Temp += '0' + (Duration_Temp / 10000) % 10;
                                FileList_Temp += '0' + (Duration_Temp / 1000) % 10;
                                FileList_Temp += '0' + (Duration_Temp / 100) % 10;
                                FileList_Temp += '0' + (Duration_Temp / 10) % 10;
                                FileList_Temp += '0' + Duration_Temp % 10;
                                FileList_Temp += '\n';

                                FrameTimeStamp_Stored += Duration_Temp;
                                if (FrameTimeStamp_Stored >= 1000000)
                                {
                                    FrameTimeStamp_Stored -= 1000000;
                                    FrameTimeStamp_Num -= FrameRate_Num;
                                }
                            }
                            delete[] CurrentPath;
                            FileList = FileList_Temp;
                        }
                    }
                    else
                        Command += " -" + Option->first + ' ' + Option->second;
                }
            }

            // Force input format
            Command += " -f concat -safe 0";
            if (!Streams[i].Flavor.compare(0, 4, "DPX/"))
                Command += " -c:v dpx";
            if (!Streams[i].Flavor.compare(0, 5, "TIFF/"))
                Command += " -c:v tiff";
            if (!Streams[i].Flavor.compare(0, 4, "PSD/"))
                Command += " -c:v psd";
            if (!Streams[i].Flavor.compare(0, 4, "EXR/"))
                Command += " -c:v exr -consider_float16_as_uint16 1";

            // Write the list of files
            auto FileList_File = new intermediate_write;
            FileList_File->FileName = Global.rawcooked_reversibility_FileName;
            FileList_File->FileName += '.';
            FileList_File->FileName += to_string(i);
            FileList_File->FileName += ".FileList.txt";
            FileList_File->Errors = &Global.Errors;
            FileList_File->Mode = &Global.Mode;
            FileList_File->Ask_Callback = Global.Ask_Callback;
            FileList_File->WriteToDisk((const uint8_t*)Streams[i].FileList.c_str(), Streams[i].FileList.size());
            FileList_File->Close();
            FilesToRemove.push_back(FileList_File);

            Command += " -i ";
            Command += QuotedName(FileList_File->FileName);
        }

        if (Global.Errors.HasErrors())
            return 1;
    }

    // Map when there are several streams
    size_t MapPos = 0;
    if (Streams.size()>1 && !FrameMd5Only) // Streams of the framemd5 file are chosen by FFmpeg, as during an encoding
    {
        for (size_t i = 0; i < Streams.size(); i++)
        {
            stringstream t;
            t << MapPos++;
            Command += " -map ";
            Command += t.str();
        }
    }
    else
        MapPos += Streams.front().StreamCountMinus1 + 1;

    // Tags of the audio files (e.g. INFO and bext chunks): by default FFmpeg copies the ones of the first input to the whole Matroska file, here each audio
    // file gives its tags to its own track only. Not for a container, its tags are about the whole content.
    if (!FrameMd5Only)
    {
        string MapMetadata;
        for (size_t i = 0; i < Streams.size(); i++)
            if (Streams[i].Slices.empty() && !Streams[i].IsContainer) // Audio, one stream per input
                MapMetadata += " -map_metadata:s:" + to_string(i) + ' ' + to_string(i) + ":g";
        if (!MapMetadata.empty())
        {
            Command += " -map_metadata:g -1" + MapMetadata;

            // Tags about the audio file itself or its own timeline, or with another meaning in Matroska (ISRC is the source in INFO) or a value which may be
            // invalid in Matroska (free text for the language): wrong for the track, they are only in the reversibility data
            for (const auto Tag : { "coding_history", "encoded_by", "isrc", "language", "time_reference", "timecode", "track", "umid" })
                Command += string(" -metadata:s:a ") + Tag + '=';

            // Software name of the audio file, it did not encode the track. Not with an encoding by a recent FFmpeg, it would remove the name of the FFmpeg encoder
            const auto Codec = Global.OutputOptions.find("c:a");
            if ((Codec != Global.OutputOptions.end() && Codec->second == "copy") || Global.FFmpeg_EncoderTagIsKept())
                Command += " -metadata:s:a encoder=";
        }
    }

    // Output
    for (map<string, string>::iterator Option = Global.OutputOptions.begin(); Option != Global.OutputOptions.end(); Option++)
    {
        if (FrameMd5Only && Option->first != "n" && Option->first != "y" && Option->first != "loglevel")
            continue; // The other options are for the Matroska file
        Command += " -" + Option->first;
        if (!Option->second.empty())
            Command += ' ' + Option->second;
    }
    for (size_t i = 0; i < Attachments.size(); i++)
    {
        if (!Global.Actions[Action_Version2] && !FrameMd5Only)
        {
            stringstream t;
            t << MapPos++;
            Command += " -attach " + QuotedName(Attachments[i].FileName_In) + " -metadata:s:" + t.str() + " mimetype=application/octet-stream -metadata:s:" + t.str() + ' ' + QuotedName("filename=" + Attachments[i].FileName_Out);
        }
    }
    stringstream t;
    t << MapPos++;
    if (!IgnoreReversibilityFile && !FrameMd5Only)
        Command += " -attach " + QuotedName(Global.rawcooked_reversibility_FileName) + " -metadata:s:" + t.str() + " mimetype=application/octet-stream -metadata:s:" + t.str() + " \"filename=RAWcooked reversibility data\" ";
    if (Global.OutputFileName.empty() && !FrameMd5Only)
    {
        Global.OutputFileName = FileName;
        if (Global.OutputFileName.back() == '/'
        #if defined(_WIN32) || defined(_WINDOWS)
            || Global.OutputFileName.back() == '\\'
        #endif // defined(_WIN32) || defined(_WINDOWS)
            )
            Global.OutputFileName.pop_back();
        Global.OutputFileName += ".mkv";
    }
    if (!FrameMd5Only)
    {
        Command += " -f matroska ";
        Command += QuotedName(Global.OutputFileName);
    }
    for (const auto& Option : Global.MoreOutputOptions)
    {
        Command += ' ';
        Command += Option;
    }

    if (Global.Actions[Action_FrameMd5])
    {
        if (Global.FrameMd5FileName.empty())
        {
            Global.FrameMd5FileName = FileName;
            if (Global.FrameMd5FileName.back() == '/'
            #if defined(_WIN32) || defined(_WINDOWS)
                || Global.FrameMd5FileName.back() == '\\'
            #endif // defined(_WIN32) || defined(_WINDOWS)
                )
                Global.FrameMd5FileName.pop_back();
            Global.FrameMd5FileName += ".framemd5";
        }
        if (Global.Actions[Action_FrameMd5An])
        {
            Command += " -an";
        }
        Command += " -f framemd5 ";
        Command += QuotedName(Global.FrameMd5FileName);
    }

    // Info
    if (Problem)
    {
        cerr << "\nOne or more requested features are not supported with the current license key.\n";
        cerr << "Please contact info@mediaarea.net for a quote or a temporary key." << endl;
        if (!Global.IgnoreLicenseKey)
            return 1;
        cerr << "Ignoring the license for the moment." << endl;
    }
    if (!Global.Quiet || Problem)
    {
        cerr << endl;
    }

    if (Global.DisplayCommand)
    {
        cout << Command;
        if (Global.Actions[Action_Version2] && !FrameMd5Only)
            cout << " && cat " << QuotedName(Global.rawcooked_reversibility_FileName) << " >> " << QuotedName(Global.OutputFileName);

        // Temporary files deleted by the displayed command after their use
        if (!FrameMd5Only)
            cout << " && rm " << QuotedName(Global.rawcooked_reversibility_FileName);
        else if (!FilesToRemove.empty())
            cout << " && rm";
        for (auto FileToRemove : FilesToRemove)
        {
            cout << ' ' << QuotedName(FileToRemove->FileName);
            delete FileToRemove;
        }
        FilesToRemove.clear();
    }
    else
    {
        int Value;
        if (Global.Run_Callback)
            Value = Global.Run_Callback(Command, nullptr);
        else
        {
            #if defined(_WIN32) || defined(_WINDOWS)
            Command = Cmd_PercentEscaped(Command);
            if (Command.front() == '\"')
                Command = '\"' + Command + '\"'; // cmd /c removes the first and last quotes of the command if it starts with a quote
            #endif
            Value = system(Command.c_str());
            #if !(defined(_WIN32) || defined(_WINDOWS))
            if (Value > 0xFF && !(Value & 0xFF))
                    Value++; // On Unix-like systems, exit status code is sometimes casted to 8-bit long, and system() returns a value multiple of 0x100 when e.g. the command does not exist. We increment the value by 1 in order to have cast to 8-bit not 0 (which can be considered as "OK" by some commands e.g. appending " && echo OK")
            #endif
        }

        // Delete temporary files
        for (auto FileToRemove: FilesToRemove)
        {
            if (FileToRemove->Delete())
            {
                if (!Value) // Prioritizing FFmpeg error code
                    Value = 1;
            }
            delete FileToRemove;
        }
        FilesToRemove.clear();
    
        return Value;
    }

    return 0;
}

