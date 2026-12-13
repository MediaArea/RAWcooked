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
#include <cstdint>
#include <string>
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

#endif
