/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef EmbarcH
#define EmbarcH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Names and formats of embARC (https://github.com/LibraryOfCongress/embARC), for the exchange of files with it

//---------------------------------------------------------------------------
// DPX field (name as for an edit) of a column of embARC (name in its JSON files, e.g. COPYRIGHT_STATEMENT)
enum class embarc_column : uint8_t
{
    Unknown,        // Not a column of embARC
    NotSupported,   // Column of embARC without field (e.g. reserved bytes, several fields in a column)
    Field,
};
embarc_column Embarc_Column(const string& Column, string& FieldName, bool* IsEditable = nullptr); // IsEditable (if not null): if embARC edits the column

//---------------------------------------------------------------------------
// Edits of a file of changes of embARC (-applyChangesFromJSON): a JSON object with a text per column, e.g. {"CREATOR": "US, Library", "PROJECT_NAME": ""}
// The edits are the ones of an --edit option each (name of field, value); a name which is not a column of embARC is kept, as a name of field
bool Embarc_Edits_IsJson(const char* Data, size_t Size); // The content begins as a JSON object (after a BOM and spaces)
bool Embarc_Edits_Parse(const char* Data, size_t Size, vector<pair<string, string>>& Edits, string& Error); // False if the content is not such JSON object, Error is then the message (with the place of a syntax error) and Edits is empty
bool Embarc_Edits_Load(const string& FileName, vector<pair<string, string>>& Edits, string& Error); // Same with the content of a file

#endif
