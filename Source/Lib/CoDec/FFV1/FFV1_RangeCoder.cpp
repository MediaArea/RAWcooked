/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */


//---------------------------------------------------------------------------
#include "Lib/CoDec/FFV1/FFV1_RangeCoder.h"
using namespace std;
//---------------------------------------------------------------------------

#define min(a,b) (((a)<(b))?(a):(b))

//---------------------------------------------------------------------------
rangecoder::rangecoder(const uint8_t* Buffer, size_t Buffer_Size, const state_transitions_struct& state_transitions)
{
    AssignBuffer(Buffer, Buffer_Size);
    AssignStateTransitions(state_transitions);
}

void rangecoder::AssignBuffer(const uint8_t* Buffer, size_t Buffer_Size)
{
    // Assign buffer
    Buffer_Beg = Buffer;
    Buffer_Cur = Buffer;
    Buffer_End = Buffer + Buffer_Size;

    //Init
    if (Buffer_Size)
        Current = *Buffer_Cur;
    Mask = 0xFF;
    Buffer_Cur++;
}

void rangecoder::AssignStateTransitions(const state_transitions_struct& new_state_transitions)
{
    memcpy(Transitions + state_transitions_struct_size, new_state_transitions.States, state_transitions_struct_size);
    Transitions[0] = 0;
    for (size_t i = 1; i<state_transitions_struct_size; i++)
        Transitions[i] = -new_state_transitions.States[state_transitions_struct_size - i];
}

//---------------------------------------------------------------------------
void rangecoder::ReduceBuffer(size_t Buffer_Size)
{
    Buffer_End = Buffer_Beg + Buffer_Size;
}

//---------------------------------------------------------------------------
size_t rangecoder::BytesUsed()
{
    if (Buffer_Cur>Buffer_End)
        return Buffer_End - Buffer_Beg;
    return Buffer_Cur - Buffer_Beg - (Mask<0x100 ? 0 : 1);
}

//---------------------------------------------------------------------------
bool rangecoder::IsUnderrun()
{
    return (Buffer_Cur - (Mask<0x100 ? 0 : 1)>Buffer_End) ? true : false;
}

//---------------------------------------------------------------------------
bool rangecoder::NextByte()
{
    return false;
}

//---------------------------------------------------------------------------
bool rangecoder::b(uint8_t& State)
{
    // Next byte
    if (Mask<0x100)
    {
        Current <<= 8;

        // If more, underrun, we return 0
        // If equal, last byte assumed to be 0x00
        // If less, consume the next byte
        if (Buffer_Cur>Buffer_End)
            return false;
        if (Buffer_Cur<Buffer_End)
            Current |= *Buffer_Cur;

        Mask <<= 8;
        Buffer_Cur++;
    }

    //Range Coder boolean value computing
    uint32_t Mask2 = (Mask*State) >> 8;
    Mask -= Mask2;
    if (Current<Mask)
    {
        State = Transitions[State];
        return false;
    }
    Current -= Mask;
    Mask = Mask2;
    State = Transitions[state_transitions_struct_size + State];
    return true;
}

//---------------------------------------------------------------------------
uint32_t rangecoder::u(states_struct& States)
{
    if (b(States.States [0]))
        return 0;

    int e = 0;
    while (b(States.States [1 + min(e, 9)])) // 1..10
    {
        e++;
        if (e > 31)
        {
            ForceUnderrun(); // stream is buggy or unsupported, we disable it completely and we indicate that it is NOK
            return 0;
        }
    }

    uint32_t a = 1;
    int i = e - 1;
    while (i >= 0)
    {
        a <<= 1;
        if (b(States.States [ 22 + min(i, 9)]))  // 22..31
            ++a;
        i--;
    }

    return a;
}

//---------------------------------------------------------------------------
int32_t rangecoder::s(states_struct& States)
{

    // First version is rolled version, from specs
    // Second version is unrolled, need some advances benches but a first test shows 3-4% overal decode improvement with a complex 10-bit file

#if 0

    if (b(States.States[0]))
        return 0;

    int e = 0;
    while (b(States.States[1 + min(e, 9)])) // 1..10
    {
        e++;
        if (e > 31)
        {
            ForceUnderrun(); // stream is buggy or unsupported, we disable it completely and we indicate that it is NOK
            return 0;
        }
    }

    int32_t a = 1;
    int i = e - 1;
    while (i >= 0)
    {
        a <<= 1;
        if (b(States.States[22 + min(i, 9)]))  // 22..31
            ++a;
        i--;
    }

    if (b(States.States[11 + min(e, 10)])) // 11..21
        return -a;
    else
        return a;

#else

    if (b(States.States[0]))
        return 0;

    int e;
    int32_t a = 1;
    if (b(States.States[1])) // 1..10
    {
        if (b(States.States[2])) // 1..10
        {
            if (b(States.States[3])) // 1..10
            {
                if (b(States.States[4])) // 1..10
                {
                    if (b(States.States[5])) // 1..10
                    {
                        if (b(States.States[6])) // 1..10
                        {
                            if (b(States.States[7])) // 1..10
                            {
                                if (b(States.States[8])) // 1..10
                                {
                                    if (b(States.States[9])) // 1..10
                                    {
                                        e = 9;
                                        while (b(States.States[10])) // 1..10
                                        {
                                            e++;
                                            if (e > 31)
                                            {
                                                ForceUnderrun(); // stream is buggy or unsupported, we disable it completely and we indicate that it is NOK
                                                return 0;
                                            }
                                        }
                                        int i = e - 10;
                                        while (i >= 0)
                                        {
                                            a <<= 1;
                                            if (b(States.States[31]))  // 22..31
                                                ++a;
                                            i--;
                                        }
                                        a <<= 1;
                                        if (b(States.States[30]))  // 22..31
                                            ++a;
                                    }
                                    else
                                        e = 8;
                                    a <<= 1;
                                    if (b(States.States[29]))  // 22..31
                                        ++a;
                                }
                                else
                                    e = 7;
                                a <<= 1;
                                if (b(States.States[28]))  // 22..31
                                    ++a;
                            }
                            else
                                e = 6;
                            a <<= 1;
                            if (b(States.States[27]))  // 22..31
                                ++a;
                        }
                        else
                            e = 5;
                        a <<= 1;
                        if (b(States.States[26]))  // 22..31
                            ++a;
                    }
                    else
                        e = 4;
                    a <<= 1;
                    if (b(States.States[25]))  // 22..31
                        ++a;
                }
                else
                    e = 3;
                a <<= 1;
                if (b(States.States[24]))  // 22..31
                    ++a;
            }
            else
            {
                if (b(States.States[23]))  // 22..31
                    a = 6;
                else
                    a = 4;
                if (b(States.States[22]))  // 22..31
                    ++a;
                if (b(States.States[13])) // 11..21
                    return -a;
                else
                    return a;
            }
            a <<= 1;
            if (b(States.States[23]))  // 22..31
                ++a;
        }
        else
        {
            if (b(States.States[22]))  // 22..31
            {
                if (b(States.States[12])) // 11..21
                    return -3;
                else
                    return 3;
            }
            else
            {
                if (b(States.States[12])) // 11..21
                    return -2;
                else
                    return 2;
            }
        }
        a <<= 1;
        if (b(States.States[22]))  // 22..31
            ++a;
        if (b(States.States[11 + min(e, 10)])) // 11..21
            return -a;
        else
            return a;
    }
    else
    {
        if (b(States.States[11])) // 11..21
            return -1;
        else
            return 1;
    }
#endif
}

//---------------------------------------------------------------------------
void rangecoder::ForceUnderrun()
{
    Mask = 0;
    Buffer_Cur = Buffer_End + 1;
}

//***************************************************************************
// Lines
//***************************************************************************

// Same result as the functions above, sample by sample, with:
// - the state of the range coder in registers,
// - Distance = Mask - 1 - Current instead of Current: not modified by a bit set to 1,
// - no branch depending on the value of the bits after the exponent, as they are not predictable.

#if defined(_MSC_VER) && !defined(__clang__)
#define LINE_INLINE __forceinline
#else
#define LINE_INLINE inline __attribute__((always_inline))
#endif

//---------------------------------------------------------------------------
// Max count of bytes used by a sample: exponent not more than 31, so 1 + 32 + 31 + 1 bits, not more than 1 byte per bit, + 1 for the first one
static const ptrdiff_t Sample_BytesMax = 66;

// Exponents decoded without loop, each state is used not more than 1 time
static const int Exponent_Max = 9;

//---------------------------------------------------------------------------
struct coder_state
{
    uint32_t                    Distance;
    uint32_t                    Range;
    const uint8_t*              Buffer;

    LINE_INLINE void Renorm()
    {
        if (Range < 0x100)
        {
            Range <<= 8;
            Distance = (Distance << 8) | (uint8_t)~*Buffer;
            Buffer++;
        }
    }

    // Bit without branch
    LINE_INLINE uint32_t Bit(uint32_t State)
    {
        uint32_t Range1 = (Range * State) >> 8;
        uint32_t Range0 = Range - Range1;
        uint32_t Distance0 = Distance - Range1;
        bool Value = Distance < Range1;
        Range = Value ? Range1 : Range0;
        Distance = Value ? Distance : Distance0;
        Renorm();
        return Value;
    }
};

//---------------------------------------------------------------------------
static LINE_INLINE void State_Update(uint8_t* States, size_t i, uint32_t Value, const uint8_t* Transitions)
{
    States[i] = Transitions[(Value << 8) | States[i]];
}

//---------------------------------------------------------------------------
// After the exponent
template<int e>
static LINE_INLINE int32_t Sample_Tail(coder_state& C, uint8_t* States, const uint8_t* Transitions)
{
    uint32_t Value = 1;
    for (int i = e - 1; i >= 0; i--)
    {
        auto Bit = C.Bit(States[22 + i]);
        State_Update(States, 22 + i, Bit, Transitions);
        Value = (Value << 1) | Bit;
    }
    auto Sign = C.Bit(States[11 + e]);
    State_Update(States, 11 + e, Sign, Transitions);

    return (int32_t)((Value ^ (0 - Sign)) + Sign);
}

//---------------------------------------------------------------------------
// Exponent more than Exponent_Max, states are used several times
static bool Sample_Big(coder_state& C, uint8_t* States, const uint8_t* Transitions, int32_t& Result)
{
    #define BIT(VALUE, INDEX) \
        { VALUE = C.Bit(States[INDEX]); States[INDEX] = Transitions[(VALUE << 8) | States[INDEX]]; }

    int e = Exponent_Max;
    uint32_t Bit;
    for (;;)
    {
        BIT(Bit, 10);
        if (!Bit)
            break;
        e++;
        if (e > 31)
            return true;
    }
    uint32_t Value = 1;
    for (int i = e - 1; i >= 0; i--)
    {
        BIT(Bit, 22 + (i < 9 ? i : 9));
        Value = (Value << 1) | Bit;
    }
    BIT(Bit, 11 + (e < 10 ? e : 10));
    Result = (int32_t)((Value ^ (0 - Bit)) + Bit);
    return false;

    #undef BIT
}

//---------------------------------------------------------------------------
// Exponent, the only part with branches depending on the content
template<int e>
struct sample_exponent
{
    static LINE_INLINE bool Decode(coder_state& C, uint8_t* States, const uint8_t* Transitions, int32_t& Result)
    {
        uint32_t State = States[1 + e];
        uint32_t Range1 = (C.Range * State) >> 8;
        if (C.Distance >= Range1)
        {
            C.Range -= Range1;
            C.Distance -= Range1;
            C.Renorm();
            State_Update(States, 1 + e, 0, Transitions);
            Result = Sample_Tail<e>(C, States, Transitions);
            return false;
        }
        C.Range = Range1;
        C.Renorm();
        State_Update(States, 1 + e, 1, Transitions);
        return sample_exponent<e + 1>::Decode(C, States, Transitions, Result);
    }
};
template<>
struct sample_exponent<Exponent_Max>
{
    static LINE_INLINE bool Decode(coder_state& C, uint8_t* States, const uint8_t* Transitions, int32_t& Result)
    {
        auto C_Temp = C; // Keep C in registers
        int32_t Result_Temp = 0;
        auto IsNOK = Sample_Big(C_Temp, States, Transitions, Result_Temp);
        C = C_Temp;
        Result = Result_Temp;
        return IsNOK;
    }
};

//---------------------------------------------------------------------------
// Return true if the stream is buggy or unsupported
static LINE_INLINE bool Sample(coder_state& C, uint8_t* States, const uint8_t* Transitions, int32_t& Result)
{
    uint32_t State = States[0];
    uint32_t Range1 = (C.Range * State) >> 8;
    if (C.Distance < Range1)
    {
        C.Range = Range1;
        C.Renorm();
        States[0] = Transitions[0x100 | State];
        Result = 0;
        return false;
    }
    C.Range -= Range1;
    C.Distance -= Range1;
    C.Renorm();
    State_Update(States, 0, 0, Transitions);
    return sample_exponent<0>::Decode(C, States, Transitions, Result);
}

//---------------------------------------------------------------------------
template<bool Is5>
static LINE_INLINE int32_t Context_Top(const int32_t (*QuantTables)[256], const int32_t* Current, const int32_t* Top)
{
    auto Value = QuantTables[1][(Top[-1] - Top[0]) & 0xFF] + QuantTables[2][(Top[0] - Top[1]) & 0xFF];
    if (Is5)
        Value += QuantTables[4][(Current[0] - Top[0]) & 0xFF];
    return Value;
}

template<bool Is5>
static LINE_INLINE int32_t Context_Left(const int32_t (*QuantTables)[256], const int32_t* Current, const int32_t* Top)
{
    auto Value = QuantTables[0][(Current[-1] - Top[-1]) & 0xFF];
    if (Is5)
        Value += QuantTables[3][(Current[-2] - Current[-1]) & 0xFF];
    return Value;
}

template<bool IsOverflow16bit>
static LINE_INLINE int32_t Cast(int32_t Value)
{
    return IsOverflow16bit ? (int16_t)Value : Value;
}

template<bool IsOverflow16bit>
static LINE_INLINE int32_t Predict(const int32_t* Current, const int32_t* Top)
{
    // Median of Left, Top, Left + Top - LeftTop
    auto Left = Cast<IsOverflow16bit>(Current[-1]);
    auto T = Cast<IsOverflow16bit>(Top[0]);
    auto Gradient = Left + T - Cast<IsOverflow16bit>(Top[-1]);
    auto Min = Left < Gradient ? Left : Gradient;
    auto Max = Left < Gradient ? Gradient : Left;
    T = T < Min ? Min : T;
    return T > Max ? Max : T;
}

//---------------------------------------------------------------------------
template<bool Is5, bool IsOverflow16bit>
LINE_INLINE size_t rangecoder::Line_Fast(const range_coder_line& Line)
{
    coder_state C;
    C.Range = Mask;
    C.Distance = Mask - 1 - Current;
    C.Buffer = Buffer_Cur;
    auto Transitions_Local = Transitions;
    const auto Buffer_Max = Buffer_End - Sample_BytesMax;
    const auto QuantTables = Line.QuantTables;
    const auto Contexts = Line.Contexts;
    const auto Samples = Line.Current;
    const auto Top = Line.Top;
    const auto Width = Line.Width;
    const auto Samples_Mask = Line.Mask;

    if (C.Buffer <= Buffer_Max)
        C.Renorm();
    size_t x = 0;
    for (; x < Width && C.Buffer <= Buffer_Max; x++)
    {
        int32_t Context = Context_Top<Is5>(QuantTables, Samples + x, Top + x) + Context_Left<Is5>(QuantTables, Samples + x, Top + x);
        int32_t Context_Sign = Context >> 31;
        Context = (Context ^ Context_Sign) - Context_Sign;
        int32_t Delta;
        if (Sample(C, Contexts[Context].States, Transitions_Local, Delta))
        {
            Samples[x] = Predict<IsOverflow16bit>(Samples + x, Top + x) & Samples_Mask;
            ForceUnderrun();
            return x + 1;
        }
        Samples[x] = (int32_t)((uint32_t)Predict<IsOverflow16bit>(Samples + x, Top + x) + (uint32_t)((Delta ^ Context_Sign) - Context_Sign)) & Samples_Mask;
    }

    Mask = C.Range;
    Current = C.Range - 1 - C.Distance;
    Buffer_Cur = C.Buffer;
    return x;
}

//---------------------------------------------------------------------------
template<bool Is5, bool IsOverflow16bit>
void rangecoder::Line_Slow(const range_coder_line& Line, size_t x)
{
    for (; x < Line.Width; x++)
    {
        auto Samples = Line.Current + x;
        auto Top = Line.Top + x;
        auto Context = Context_Top<Is5>(Line.QuantTables, Samples, Top) + Context_Left<Is5>(Line.QuantTables, Samples, Top);
        auto Value = (uint32_t)Predict<IsOverflow16bit>(Samples, Top);
        if (Context >= 0)
            Value += s(Line.Contexts[Context]);
        else
            Value -= s(Line.Contexts[-Context]);
        *Samples = (int32_t)Value & Line.Mask;
    }
}

//---------------------------------------------------------------------------
template<bool Is5, bool IsOverflow16bit>
void rangecoder::Line_Run(const range_coder_line& Line)
{
    size_t x = 0;
    if (Current < Mask && Buffer_End - Buffer_Cur >= Sample_BytesMax) // Current can be more than Mask only if the stream is buggy
        x = Line_Fast<Is5, IsOverflow16bit>(Line);
    Line_Slow<Is5, IsOverflow16bit>(Line, x);
}

//---------------------------------------------------------------------------
void rangecoder::Line(const range_coder_line& Line)
{
    if (Line.IsOverflow16bit)
        Line.Is5 ? Line_Run<true, true>(Line) : Line_Run<false, true>(Line);
    else
        Line.Is5 ? Line_Run<true, false>(Line) : Line_Run<false, false>(Line);
}
