/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/Utils/Json/Json.h"
#include <cstring>
#include <set>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
const json_value* json_value::Find(const char* Name) const
{
    for (const auto& Member : Members)
        if (Member.first == Name)
            return &Member.second;
    return nullptr;
}

//---------------------------------------------------------------------------
namespace
{

class json_reader
{
public:
    json_reader(const char* Data_, size_t Size_) : Data(Data_), Size(Size_) {}

    bool Parse(json_value& Value, string& Error_Text)
    {
        if (Size >= 3 && !memcmp(Data, "\xEF\xBB\xBF", 3))
            Pos = 3; // BOM
        Spaces();
        if (Pos == Size)
            Error("JSON value expected");
        else if (ParseValue(Value, 0))
        {
            Spaces();
            if (Pos < Size)
                Error("unexpected content after the JSON value");
        }
        if (Message.empty())
            return true;

        // Position of the error, columns are counted in bytes
        size_t Line = 1;
        size_t Line_Begin = 0;
        for (size_t i = 0; i < Error_Pos && i < Size; i++)
            if (Data[i] == '\n')
            {
                Line++;
                Line_Begin = i + 1;
            }
        Error_Text = Message + " at line " + to_string(Line) + ", column " + to_string(Error_Pos - Line_Begin + 1);
        Value = json_value();
        return false;
    }

private:
    const char*                 Data;
    size_t                      Size;
    size_t                      Pos = 0;
    string                      Message;
    size_t                      Error_Pos = 0;
    static const size_t         Depth_Max = 64; // Nested arrays and objects, a crafted text must not exhaust the stack

    bool Error(const char* Text)
    {
        if (Message.empty())
        {
            Message = Text;
            Error_Pos = Pos;
        }
        return false;
    }

    void Spaces()
    {
        while (Pos < Size && (Data[Pos] == ' ' || Data[Pos] == '\t' || Data[Pos] == '\r' || Data[Pos] == '\n'))
            Pos++;
    }

    bool Literal(const char* Text)
    {
        const auto Text_Size = strlen(Text);
        if (Size - Pos < Text_Size || memcmp(Data + Pos, Text, Text_Size))
            return Error("JSON value expected");
        Pos += Text_Size;
        return true;
    }

    bool IsDigit() const
    {
        return Pos < Size && Data[Pos] >= '0' && Data[Pos] <= '9';
    }

    bool ParseNumber(json_value& Value)
    {
        const auto Begin = Pos;
        if (Data[Pos] == '-')
            Pos++;
        if (!IsDigit())
            return Error("digit expected");
        if (Data[Pos] == '0')
            Pos++;
        else
            while (IsDigit())
                Pos++;
        if (IsDigit())
            return Error("number with a leading zero");
        if (Pos < Size && Data[Pos] == '.')
        {
            Pos++;
            if (!IsDigit())
                return Error("digit expected");
            while (IsDigit())
                Pos++;
        }
        if (Pos < Size && (Data[Pos] == 'e' || Data[Pos] == 'E'))
        {
            Pos++;
            if (Pos < Size && (Data[Pos] == '+' || Data[Pos] == '-'))
                Pos++;
            if (!IsDigit())
                return Error("digit expected");
            while (IsDigit())
                Pos++;
        }
        Value.Type = json_value::Number;
        Value.Text.assign(Data + Begin, Pos - Begin);
        return true;
    }

    bool ParseHex4(uint32_t& Code)
    {
        Code = 0;
        for (int i = 0; i < 4; i++, Pos++)
        {
            if (Pos == Size)
                return Error("4 hexadecimal digits expected");
            const auto Char = Data[Pos];
            uint32_t Digit;
            if (Char >= '0' && Char <= '9')
                Digit = (uint32_t)(Char - '0');
            else if (Char >= 'a' && Char <= 'f')
                Digit = (uint32_t)(Char - 'a' + 10);
            else if (Char >= 'A' && Char <= 'F')
                Digit = (uint32_t)(Char - 'A' + 10);
            else
                return Error("4 hexadecimal digits expected");
            Code = (Code << 4) | Digit;
        }
        return true;
    }

    static void AppendUtf8(string& Text, uint32_t Code)
    {
        if (Code < 0x80)
            Text += (char)Code;
        else if (Code < 0x800)
        {
            Text += (char)(0xC0 | (Code >> 6));
            Text += (char)(0x80 | (Code & 0x3F));
        }
        else if (Code < 0x10000)
        {
            Text += (char)(0xE0 | (Code >> 12));
            Text += (char)(0x80 | ((Code >> 6) & 0x3F));
            Text += (char)(0x80 | (Code & 0x3F));
        }
        else
        {
            Text += (char)(0xF0 | (Code >> 18));
            Text += (char)(0x80 | ((Code >> 12) & 0x3F));
            Text += (char)(0x80 | ((Code >> 6) & 0x3F));
            Text += (char)(0x80 | (Code & 0x3F));
        }
    }

    bool ParseString(string& Text)
    {
        Pos++; // Quote
        Text.clear();
        for (;;)
        {
            if (Pos == Size)
                return Error("end of the string not found");
            const auto Char = Data[Pos];
            if (Char == '"')
            {
                Pos++;
                return true;
            }
            if ((unsigned char)Char < 0x20)
                return Error("control character in a string");
            if (Char != '\\')
            {
                Text += Char;
                Pos++;
                continue;
            }
            Pos++;
            if (Pos == Size)
                return Error("end of the string not found");
            switch (Data[Pos++])
            {
            case '"': Text += '"'; break;
            case '\\': Text += '\\'; break;
            case '/': Text += '/'; break;
            case 'b': Text += '\b'; break;
            case 'f': Text += '\f'; break;
            case 'n': Text += '\n'; break;
            case 'r': Text += '\r'; break;
            case 't': Text += '\t'; break;
            case 'u':
            {
                uint32_t Code;
                if (!ParseHex4(Code))
                    return false;
                if (Code >= 0xDC00 && Code <= 0xDFFF)
                {
                    Pos -= 6;
                    return Error("invalid escape sequence (surrogate alone)");
                }
                if (Code >= 0xD800 && Code <= 0xDBFF)
                {
                    // High surrogate, followed by a low surrogate
                    uint32_t Low;
                    if (Size - Pos < 2 || Data[Pos] != '\\' || Data[Pos + 1] != 'u')
                        return Error("invalid escape sequence (surrogate alone)");
                    Pos += 2;
                    if (!ParseHex4(Low))
                        return false;
                    if (Low < 0xDC00 || Low > 0xDFFF)
                    {
                        Pos -= 6;
                        return Error("invalid escape sequence (surrogate alone)");
                    }
                    Code = 0x10000 + ((Code - 0xD800) << 10) + (Low - 0xDC00);
                }
                AppendUtf8(Text, Code);
                break;
            }
            default:
                Pos--;
                return Error("invalid escape sequence");
            }
        }
    }

    bool ParseValue(json_value& Value, size_t Depth)
    {
        // Pos is at the first character of the value
        Value = json_value();
        switch (Data[Pos])
        {
        case '{':
        {
            if (Depth >= Depth_Max)
                return Error("too many nested values");
            Value.Type = json_value::Object;
            Pos++;
            Spaces();
            if (Pos < Size && Data[Pos] == '}')
            {
                Pos++;
                return true;
            }
            set<string> Names; // Not a search in the members, quadratic with many members
            for (;;)
            {
                if (Pos == Size || Data[Pos] != '"')
                    return Error("name of a member (string) expected");
                const auto Name_Pos = Pos;
                string Name;
                if (!ParseString(Name))
                    return false;
                if (!Names.insert(Name).second)
                {
                    Pos = Name_Pos;
                    return Error("duplicate name in an object");
                }
                Spaces();
                if (Pos == Size || Data[Pos] != ':')
                    return Error("':' expected");
                Pos++;
                Spaces();
                if (Pos == Size)
                    return Error("JSON value expected");
                Value.Members.emplace_back(std::move(Name), json_value());
                if (!ParseValue(Value.Members.back().second, Depth + 1))
                    return false;
                Spaces();
                if (Pos < Size && Data[Pos] == '}')
                {
                    Pos++;
                    return true;
                }
                if (Pos == Size || Data[Pos] != ',')
                    return Error("',' or '}' expected");
                Pos++;
                Spaces();
            }
        }
        case '[':
        {
            if (Depth >= Depth_Max)
                return Error("too many nested values");
            Value.Type = json_value::Array;
            Pos++;
            Spaces();
            if (Pos < Size && Data[Pos] == ']')
            {
                Pos++;
                return true;
            }
            for (;;)
            {
                if (Pos == Size)
                    return Error("JSON value expected");
                Value.Items.emplace_back();
                if (!ParseValue(Value.Items.back(), Depth + 1))
                    return false;
                Spaces();
                if (Pos < Size && Data[Pos] == ']')
                {
                    Pos++;
                    return true;
                }
                if (Pos == Size || Data[Pos] != ',')
                    return Error("',' or ']' expected");
                Pos++;
                Spaces();
            }
        }
        case '"':
            Value.Type = json_value::String;
            return ParseString(Value.Text);
        case 't':
            Value.Type = json_value::Bool;
            Value.Bool_Value = true;
            return Literal("true");
        case 'f':
            Value.Type = json_value::Bool;
            return Literal("false");
        case 'n':
            return Literal("null");
        default:
            if (Data[Pos] == '-' || IsDigit())
                return ParseNumber(Value);
            return Error("JSON value expected");
        }
    }
};

}

//---------------------------------------------------------------------------
bool Json_Parse(const char* Data, size_t Size, json_value& Value, string& Error)
{
    Error.clear();
    Value = json_value();
    return json_reader(Data, Size).Parse(Value, Error);
}
