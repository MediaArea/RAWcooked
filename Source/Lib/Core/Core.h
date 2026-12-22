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
#include <map>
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

    // Files excluded from the input and listed in its hash files
    vector<string>              Excluded_InHashFiles;

    // Parsing of the inputs
    bool                        ParseFile_Input(input_base& SingleFile, filemap& FileMap, input_info* InputInfo, bool OverrideCheckPadding = false);
    bool                        ParseFile_AdditionalInput(input_base_uncompressed& S, filemap& FileMap, vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, size_t HeaderSize, const directory* Dir, size_t i, const sequence_format* First, const track_analysis& Analysis);
    bool                        ParseFile_AdditionalInputs(input_base_uncompressed& SingleFile, filemap& FileMap, vector<FileEntry>& RemovedFiles, bool OverrideCheckPadding, const track_analysis& Analysis, size_t Files_Begin = 1, size_t Files_End = (size_t)-1); // Files from the position Files_Begin (not 0, the first file is already parsed) to before Files_End
    int                         ParseFile_Uncompressed(parse_info& ParseInfo, size_t Files_Pos);
    int                         ParseFile_Compressed(parse_info& ParseInfo, const string* FileOpenName);
    int                         ParseFile(size_t Files_Pos);
    bool                        ParseFile_Open(filemap& FileMap, file_metadata& FileMetadata, size_t Files_Pos); // File of the input opened, after the reading of its file system metadata if they are stored; true if it can not be used (the error is set)

    // Range of files to encode (see global::Range): the files of the image sequence out of the range are removed from the input before the parsing,
    // true if the range is refused (the message is shown, nothing is written)
    bool                        Range_Encode();
    size_t                      Range_Encode_Count = 0; // Files in the range
    string                      Range_Encode_Info; // Files encoded and not encoded
    map<string, file_metadata>  Range_Encode_Metadata; // File system metadata of the files opened by Range_Encode(), before their reading (access time)
    // File just opened in FileMap, half written by an edit whose rewrite in place was interrupted, with its backup next to it: restored if the user accepts (see global::Restore_Ask()),
    // then opened again with Open (true if it can not be opened, the error is set); true if FileMap is not usable
    bool                        Restore_Interrupted(filemap& FileMap, const string& Name, const function<bool()>& Open);
    friend struct parse_info;
};

//---------------------------------------------------------------------------
int Help_Edit(); // List of the edit keys of all formats (used by the command line management)
int Help_Rules(); // List of the rules about the metadata of all formats, per rule set (used by the command line management)

//---------------------------------------------------------------------------
// True if this value of a field (name as for an edit) of a format violates a rule of these rule sets, Rule is then the first rule violated (the one of the first rule set)
// No file is needed (e.g. value of an edit, of a template, or typed in a user interface); rules about the file (its name, its size) are checked only with what is known in File
// Custom: rules of the user, checked if their rule set is in RuleSets; Exceptions: exceptions to the rules
bool Rules_CheckValue(parser ParserCode, const string& Name, const string& Value, rule_sets RuleSets, metadata_rule& Rule, const rule_file* File = nullptr, const shared_ptr<const custom_rules>& Custom = nullptr, rule_exceptions Exceptions = 0);

//---------------------------------------------------------------------------
// Rules of the user from a JSON text (--rules-file), in the format of the conformance input of embARC:
// {"Rules": [{"Column": "CREATOR", "Operator": "STARTS_WITH", "Value": "US, "}]}
// Column: column of embARC (e.g. COPYRIGHT_STATEMENT) or name of a field (as for an edit, e.g. Copyright)
// Operator: MIN, MAX (Value is a number), EQUALS, NOT_EQUALS, CONTAINS, STARTS_WITH, ENDS_WITH, NOT_EMPTY (Value is not used)
// Value: string or number. A "Name" string next to "Rules" is the name of the rule set (not in embARC), other members are ignored
// False if the text is not valid (JSON, column, operator, value), Error is then the message, with the line and column or the position of the rule
bool Rules_Parse(const char* Data, size_t Size, custom_rules& Rules, string& Error);
bool Rules_Load(const string& FileName, custom_rules& Rules, string& Error); // Same from a file, false also if the file can not be read

#endif
