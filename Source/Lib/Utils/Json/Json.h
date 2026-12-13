/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef JsonH
#define JsonH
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
// Value of a JSON text
struct json_value
{
    enum type : uint8_t
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object,
    };
    type                        Type = Null;
    bool                        Bool_Value = false;
    string                      Text;       // String: the text (UTF-8, escape sequences replaced); Number: the number as it is written
    vector<json_value>          Items;      // Array
    vector<pair<string, json_value>> Members; // Object, in the order of the text

    const json_value*           Find(const char* Name) const; // Member of an object having this name, nullptr if none
};

//---------------------------------------------------------------------------
// Strict reader of a JSON text (RFC 8259, UTF-8 with or without BOM): no comment, no trailing comma, no control character in a string, no duplicate name in an object, nothing after the value
// False if the text is not valid, Error is then the message with the line and the column
bool Json_Parse(const char* Data, size_t Size, json_value& Value, string& Error);

#endif
