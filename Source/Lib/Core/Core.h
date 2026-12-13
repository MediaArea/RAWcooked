/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef CoreH
#define CoreH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Core/Config.h"
#include "Lib/Core/Global.h"
#include "Lib/Core/Input.h"
#include "Lib/Core/Output.h"
#include "Lib/Compressed/RAWcooked/RAWcooked.h"
#include <string>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
struct parse_info;
struct track_analysis;
class reports;

//---------------------------------------------------------------------------
class core
{
public:
    // Configuration (callbacks and options not from the command line are set before Run()) and results
    global                      Global;
    input                       Input;
    output                      Output;

    // Commands
    // One run at a time in a process: the decoders and their statistics, the FFmpeg libraries, the hash engine and the messages (std::cout, std::cerr) are process-wide
    // Runs one after the other (a core per run, a core runs once) are independent, except that the FFmpeg libraries stay loaded: another libavcodec library provided to a later run is not used
    // Run() may throw (e.g. std::invalid_argument or std::out_of_range for the value of an option which is not the expected number, std::bad_alloc)
    int                         Run(const char* argv[], int argc); // Whole processing; options and inputs as in a command line, argv[0] is the name of the program. Returns the exit code

private:
    bool                        HasRun = false; // A core runs once

    // Reversibility data, after Global (so destroyed before it): it has pointers to members of Global
    rawcooked                   RAWcooked;

    // Reports written during the analysis of the files, if requested
    shared_ptr<reports>         Reports;

    // Parsing of the inputs
    bool                        ParseFile_Input(input_base& SingleFile, filemap& FileMap, input_info* InputInfo, bool OverrideCheckPadding = false);
    bool                        ParseFile_AdditionalInput(input_base_uncompressed& S, filemap& FileMap, const vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, size_t HeaderSize, const directory* Dir, size_t i, const sequence_format* First, const track_analysis& Analysis);
    bool                        ParseFile_AdditionalInputs(input_base_uncompressed& SingleFile, filemap& FileMap, const vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, const track_analysis& Analysis);
    int                         ParseFile_Uncompressed(parse_info& ParseInfo, size_t Files_Pos);
    int                         ParseFile_Compressed(parse_info& ParseInfo, const string* FileOpenName);
    int                         ParseFile(size_t Files_Pos);
    friend struct parse_info;
};

//---------------------------------------------------------------------------
int Help_Edit(); // List of the edit keys of all formats (used by the command line management)
int Help_Rules(); // List of the rules about the metadata of all formats, per rule set (used by the command line management)

//---------------------------------------------------------------------------
// True if this value of a field (name as for an edit) of a format violates a rule of these rule sets, Rule is then the first rule violated (the one of the first rule set)
// No file is needed (e.g. value of an edit, of a template, or typed in a user interface); rules about the file (its name, its size) are checked only with what is known in File
bool Rules_CheckValue(parser ParserCode, const string& Name, const string& Value, rule_sets RuleSets, metadata_rule& Rule, const rule_file* File = nullptr);

#endif
