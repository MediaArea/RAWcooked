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
    for (size_t i = 0; i < 128; i++)
    {
        Transitions[512 + i * 2] = Transitions[256 + i];
        Transitions[512 + i * 2 + 1] = Transitions[256 + 128 + i];
    }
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

#if (defined(_M_X64) || defined(__x86_64__)) && (!defined(__GNUC__) || defined(__clang__) || __GNUC__ >= 5) // Older versions do not provide all the intrinsics
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define TARGET_AVX2
#define TARGET_AVX512
#else
#define TARGET_AVX2 __attribute__((target("avx2")))
#define TARGET_AVX512 __attribute__((target("avx2,avx512f,avx512bw")))
#endif
#define LANES_AVX2
#if !defined(__GNUC__) || defined(__clang__) || __GNUC__ >= 8
#define LANES_AVX512
#endif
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

#ifdef LANES_AVX2
//***************************************************************************
// Lines of several slices at the same time
//***************************************************************************

// Each 32-bit lane is the decoding of a slice, all lanes decode the same bit of a sample at the same time.
// - Range and Distance are in the high 16 bits, low bits of Distance are the next bytes of the stream, so a renormalization is a shift.
// - States of the contexts (32 bytes per lane) are transposed: register i has the states 4 * i to 4 * i + 3 of all lanes.
// - Lanes with a rare case (exponent more than 9, lot of bytes for a sample) are decoded again by the scalar code from the beginning of the sample.
// - Lanes without enough remaining bytes are decoded by the scalar code up to the end of the line.

//---------------------------------------------------------------------------
alignas(64) static const uint8_t Lanes_Buffer_Unused[64] = {};

//---------------------------------------------------------------------------
// End of the line of a lane with scalar code
void rangecoder::Lanes_Line_End(const range_coder_lanes_line& Line, size_t Lane, size_t x)
{
    const auto Lanes = Line.Lanes;
    auto Width = Line.Width[Lane];
    if (x >= Width)
        return;
    auto Count = Width - x;
    auto Current = Line.Temp + 2;
    auto Top = Current + Count + 2;
    for (ptrdiff_t i = -2; i < (ptrdiff_t)Count; i++)
        Current[i] = Line.Current[((ptrdiff_t)x + i) * (ptrdiff_t)Lanes + (ptrdiff_t)Lane];
    for (ptrdiff_t i = -1; i <= (ptrdiff_t)Count; i++)
        Top[i] = Line.Top[((ptrdiff_t)x + i) * (ptrdiff_t)Lanes + (ptrdiff_t)Lane];

    range_coder_line Scalar;
    Scalar.Contexts = Line.Contexts[Lane];
    Scalar.QuantTables = Line.QuantTables;
    Scalar.Current = Current;
    Scalar.Top = Top;
    Scalar.Width = Count;
    Scalar.Mask = Line.Mask;
    Scalar.Is5 = Line.Is5;
    Scalar.IsOverflow16bit = Line.IsOverflow16bit;
    auto Before = Top + Count + 1; // Content before the decoding, used by contexts
    if (Line.Used[0])
        memcpy(Before, Current, Count * sizeof(int32_t));
    Line.Coders[Lane]->Line(Scalar);
    if (Line.Used[0])
        for (size_t i = 0; i < Count; i++)
        {
            auto Context = Line.Is5
                ? Context_Top<false>(Line.QuantTables, Current + i, Top + i) + Line.QuantTables[4][(Before[i] - Top[i]) & 0xFF] + Context_Left<true>(Line.QuantTables, Current + i, Top + i)
                : Context_Top<false>(Line.QuantTables, Current + i, Top + i) + Context_Left<false>(Line.QuantTables, Current + i, Top + i);
            Line.Used[Lane][(size_t)(Context < 0 ? -Context : Context) * sizeof(states_struct) / range_coder_lanes_line::Used_BlockSize] = 1;
        }

    for (size_t i = 0; i < Count; i++)
        Line.Current[(x + i) * Lanes + Lane] = Current[i];
}

//---------------------------------------------------------------------------
// State of lanes between 2 parts with SIMD, and the parts without SIMD
struct rangecoder::lanes_state
{
    static const size_t         Lanes_Max = range_coder_lanes_line::Lanes_Max;

    alignas(64) uint32_t        R[Lanes_Max];
    alignas(64) uint32_t        D[Lanes_Max];
    alignas(64) const uint8_t*  P[Lanes_Max];
    alignas(64) const uint8_t*  PMax[Lanes_Max];
    states_struct*              Contexts[Lanes_Max];
    uint8_t*                    Used[Lanes_Max];
    const range_coder_lanes_line& Line;
    const uint8_t*              Transitions = nullptr;
    uint32_t                    Active = 0;
    size_t                      Width_Next; // Next end of line of a lane
    uint8_t                     States_Begin[Lanes_Max][sizeof(states_struct)];

    lanes_state(const range_coder_lanes_line& Line_) : Line(Line_)
    {
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
        {
            auto Coder = Line.Coders[Lane];
            if (!Line.Width[Lane])
            {
                Unused(Lane);
                continue;
            }
            Transitions = Coder->Transitions;
            if (Coder->Current >= Coder->Mask || Coder->Buffer_End - Coder->Buffer_Cur < Sample_BytesMax)
            {
                Unused(Lane);
                Lanes_Line_End(Line, Lane, 0);
                continue;
            }
            coder_state C;
            C.Range = Coder->Mask;
            C.Distance = Coder->Mask - 1 - Coder->Current;
            C.Buffer = Coder->Buffer_Cur;
            C.Renorm();
            Active |= 1u << Lane;
            R[Lane] = C.Range << 16;
            D[Lane] = C.Distance << 16;
            P[Lane] = C.Buffer;
            PMax[Lane] = Coder->Buffer_End - Sample_BytesMax;
            Contexts[Lane] = Line.Contexts[Lane];
            Used[Lane] = Line.Used[Lane];
        }
        Width_Next_Compute();
    }

    LINE_INLINE uint8_t* States(size_t Lane, uint32_t Offset)
    {
        return (uint8_t*)Contexts[Lane] + Offset;
    }

    void Unused(size_t Lane)
    {
        Active &= ~(1u << Lane);
        R[Lane] = 0xFF000000;
        D[Lane] = 0;
        P[Lane] = Lanes_Buffer_Unused;
        PMax[Lane] = Lanes_Buffer_Unused;
        Contexts[Lane] = Line.Contexts_Unused;
        Used[Lane] = Line.Used_Unused;
    }

    void Width_Next_Compute()
    {
        Width_Next = (size_t)-1;
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
            if (((Active >> Lane) & 1) && Line.Width[Lane] < Width_Next)
                Width_Next = Line.Width[Lane];
    }

    // Lanes at the end of the line or of the buffer
    void Ends(size_t x, uint32_t Buffer_Ends)
    {
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
            if (((Active >> Lane) & 1) && (x == Line.Width[Lane] || ((Buffer_Ends >> Lane) & 1)))
            {
                auto Coder = Line.Coders[Lane];
                Coder->Mask = R[Lane] >> 16;
                Coder->Current = Coder->Mask - 1 - (D[Lane] >> 16);
                Coder->Buffer_Cur = P[Lane];
                Unused(Lane);
                Lanes_Line_End(Line, Lane, x);
            }
        Width_Next_Compute();
    }

    // Lanes with a rare case, before the update of the states in memory
    void Rare_Begin(uint32_t Bads, const uint32_t* Offsets)
    {
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
            if ((Bads >> Lane) & 1)
                memcpy(States_Begin[Lane], States(Lane, Offsets[Lane]), sizeof(states_struct));
    }

    // Lanes with a rare case, sample decoded again from its beginning. Return the lanes with a buggy or unsupported stream
    uint32_t Rare_End(uint32_t Bads, const uint32_t* Offsets, const uint32_t* Begin_R, const uint32_t* Begin_D, const uint8_t* const* Begin_P, uint32_t Negatives, int32_t* Values)
    {
        uint32_t Errors = 0;
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
        {
            if (!((Bads >> Lane) & 1))
                continue;
            memcpy(States(Lane, Offsets[Lane]), States_Begin[Lane], sizeof(states_struct));
            coder_state C;
            C.Range = Begin_R[Lane] >> 16;
            C.Distance = Begin_D[Lane] >> 16;
            C.Buffer = Begin_P[Lane];
            int32_t Result = 0;
            if (Sample(C, States(Lane, Offsets[Lane]), Transitions, Result))
            {
                Errors |= 1u << Lane;
                Result = 0;
            }
            Values[Lane] = ((Negatives >> Lane) & 1) ? -Result : Result;
            R[Lane] = C.Range << 16;
            D[Lane] = C.Distance << 16;
            P[Lane] = C.Buffer;
        }
        return Errors;
    }

    // Lanes with a buggy or unsupported stream at sample x
    void Errors(uint32_t Lanes_Errors, size_t x)
    {
        for (size_t Lane = 0; Lane < Line.Lanes; Lane++)
            if ((Lanes_Errors >> Lane) & 1)
            {
                Line.Coders[Lane]->ForceUnderrun();
                Unused(Lane);
                Lanes_Line_End(Line, Lane, x + 1);
            }
        Width_Next_Compute();
    }
};

#ifdef LANES_AVX512
//---------------------------------------------------------------------------
// AVX-512, 16 lanes
//---------------------------------------------------------------------------
#define ROW(INDEX) _mm512_and_si512(((INDEX) & 3) == 3 ? Y[(INDEX) >> 2] : _mm512_slli_epi32(Y[(INDEX) >> 2], 24 - 8 * ((INDEX) & 3)), C_FF000000)

// K1: lanes with a bit set to 1, K0: lanes with a bit set to 0, only for lanes in ACTIVE
#define STEP(ACTIVE, STATE) \
    { \
        auto Range1 = _mm512_mulhi_epu16(R, STATE); \
        K0 = _mm512_mask_cmpge_epu32_mask(ACTIVE, D, Range1); \
        K1 = _kandn_mask16(K0, ACTIVE); \
        R = _mm512_mask_sub_epi32(R, K0, R, Range1); \
        D = _mm512_mask_sub_epi32(D, K0, D, Range1); \
        R = _mm512_mask_mov_epi32(R, K1, Range1); \
        auto Renorm = _mm512_cmplt_epu32_mask(R, C_01000000); \
        R = _mm512_mask_slli_epi32(R, Renorm, R, 8); \
        D = _mm512_mask_slli_epi32(D, Renorm, D, 8); \
        N = _mm512_mask_add_epi32(N, Renorm, N, C_8); \
    }

// At least every 4 steps, more than 2 bytes in 4 steps is a rare case
#define REFILL() \
    { \
        Bad = _kor_mask16(Bad, _mm512_cmpgt_epu32_mask(N, C_16)); \
        D = _mm512_or_si512(D, _mm512_srlv_epi32(W, _mm512_sub_epi32(C_32, N))); \
        W = _mm512_sllv_epi32(W, N); \
        Total = _mm512_add_epi32(Total, N); \
        N = _mm512_setzero_si512(); \
    }

#define MARK(INDEX, READ, ONE) \
    { \
        Reads[(INDEX) >> 2] = _mm512_mask_or_epi32(Reads[(INDEX) >> 2], READ, Reads[(INDEX) >> 2], C_Byte[(INDEX) & 3]); \
        Ones[(INDEX) >> 2] = _mm512_mask_or_epi32(Ones[(INDEX) >> 2], ONE, Ones[(INDEX) >> 2], C_Byte[(INDEX) & 3]); \
    }

#define EXPONENT(E) \
    { \
        auto State = ROW(1 + (E)); \
        auto Mask_Active = K1; \
        STEP(Mask_Active, State) \
        MARK(1 + (E), Mask_Active, K1) \
        Stops[E] = K0; \
        Continues[E] = K1; \
        State_Sign = _mm512_mask_mov_epi32(State_Sign, K0, ROW(11 + (E))); \
        Value = _mm512_mask_mov_epi32(Value, K0, _mm512_set1_epi32(1 << (E))); \
        Exponent_Last = E; \
        if (!K1) \
            goto Exponent_End; \
    }

#define MANTISSA(I) \
    { \
        auto State = ROW(22 + (I)); \
        auto Mask_Active = Continues[I]; \
        STEP(Mask_Active, State) \
        MARK(22 + (I), Mask_Active, K1) \
        Value = _mm512_mask_or_epi32(Value, K1, Value, _mm512_set1_epi32(1 << (I))); \
    }

// Table: 16-bit items, State & 0x7F, 1st byte if State < 0x80 else 2nd byte
#define LOOKUP(RESULT, INDEX) \
    { \
        auto A = _mm512_permutex2var_epi16(T0, INDEX, T1); \
        auto B = _mm512_permutex2var_epi16(T2, INDEX, T3); \
        A = _mm512_mask_blend_epi16(_mm512_test_epi16_mask(INDEX, C_0040), A, B); \
        RESULT = _mm512_mask_srli_epi16(A, _mm512_test_epi16_mask(INDEX, C_0080), A, 8); \
    }

// If 0: -Table[-State]
#define UPDATE(I) \
    { \
        auto Zeros = _mm512_xor_si512(Ones[I], C_FFFFFFFF); \
        auto Index = _mm512_sub_epi8(_mm512_xor_si512(Y[I], Zeros), Zeros); \
        auto Index_Even = _mm512_and_si512(Index, C_00FF); \
        auto Index_Odd = _mm512_srli_epi16(Index, 8); \
        __m512i Even, Odd; \
        LOOKUP(Even, Index_Even) \
        LOOKUP(Odd, Index_Odd) \
        auto Next = _mm512_ternarylogic_epi32(Even, _mm512_slli_epi16(Odd, 8), C_00FF, 0xE4 /* C ? A : B */); \
        Next = _mm512_sub_epi8(_mm512_xor_si512(Next, Zeros), Zeros); \
        Y[I] = _mm512_ternarylogic_epi32(Next, Y[I], Reads[I], 0xE4 /* C ? A : B */); \
    }

// Transposition of 4 registers
#define TRANSPOSE4(A, B, C, D) \
    { \
        auto T_0 = _mm512_unpacklo_epi32(A, B); \
        auto T_1 = _mm512_unpackhi_epi32(A, B); \
        auto T_2 = _mm512_unpacklo_epi32(C, D); \
        auto T_3 = _mm512_unpackhi_epi32(C, D); \
        A = _mm512_unpacklo_epi64(T_0, T_2); \
        B = _mm512_unpackhi_epi64(T_0, T_2); \
        C = _mm512_unpacklo_epi64(T_1, T_3); \
        D = _mm512_unpackhi_epi64(T_1, T_3); \
    }

//---------------------------------------------------------------------------
template<bool Is5, bool IsOverflow16bit, bool HasUsed>
TARGET_AVX512 void rangecoder::Lanes_Line_AVX512(const range_coder_lanes_line& Line)
{
    static const size_t Lanes = 16;
    lanes_state S(Line);
    if (!S.Active)
        return;

    // Constants
    const auto C_FF000000 = _mm512_set1_epi32((int)0xFF000000);
    const auto C_01000000 = _mm512_set1_epi32(0x01000000);
    const auto C_FFFF0000 = _mm512_set1_epi32((int)0xFFFF0000);
    const auto C_FFFFFFFF = _mm512_set1_epi32(-1);
    const auto C_FF = _mm512_set1_epi32(0xFF);
    const auto C_00FF = _mm512_set1_epi16(0x00FF);
    const auto C_0040 = _mm512_set1_epi16(0x0040);
    const auto C_0080 = _mm512_set1_epi16(0x0080);
    const auto C_8 = _mm512_set1_epi32(8);
    const auto C_16 = _mm512_set1_epi32(16);
    const auto C_32 = _mm512_set1_epi32(32);
    const auto C_48 = _mm512_set1_epi32(48);
    const auto Samples_Mask = _mm512_set1_epi32(Line.Mask);
    const __m512i C_Byte[4] = { _mm512_set1_epi32(0xFF), _mm512_set1_epi32(0xFF00), _mm512_set1_epi32(0xFF0000), _mm512_set1_epi32((int)0xFF000000) };
    const auto Bytes_Order = _mm512_broadcast_i32x4(_mm_setr_epi8(1, 0, -1, -1, 5, 4, 3, 2, 9, 8, -1, -1, 13, 12, 11, 10)); // 2 bytes, then 4 bytes, in big endian
    const auto Items_Even = _mm512_setr_epi32(0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
    const auto Items_Odd = _mm512_setr_epi32(1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
    const auto Blocks_Low = _mm512_setr_epi64(0, 1, 8, 9, 2, 3, 10, 11);
    const auto Blocks_High = _mm512_setr_epi64(4, 5, 12, 13, 6, 7, 14, 15);
    const auto T0 = _mm512_loadu_si512(S.Transitions + 512);
    const auto T1 = _mm512_loadu_si512(S.Transitions + 512 + 64);
    const auto T2 = _mm512_loadu_si512(S.Transitions + 512 + 128);
    const auto T3 = _mm512_loadu_si512(S.Transitions + 512 + 192);
    const auto QuantTables = Line.QuantTables;

    // State
    __m512i R, D, P_0, P_1, PMax_0, PMax_1;
    #define LANES_STORE() \
        { _mm512_store_si512(S.R, R); _mm512_store_si512(S.D, D); _mm512_store_si512(S.P, P_0); _mm512_store_si512(S.P + 8, P_1); }
    #define LANES_LOAD() \
        { R = _mm512_load_si512(S.R); D = _mm512_load_si512(S.D); P_0 = _mm512_load_si512(S.P); P_1 = _mm512_load_si512(S.P + 8); PMax_0 = _mm512_load_si512(S.PMax); PMax_1 = _mm512_load_si512(S.PMax + 8); }
    LANES_LOAD()

    for (size_t x = 0;; x++)
    {
        // Lanes at the end of the line or of the buffer
        auto Buffer_Ends = (uint32_t)_mm512_cmpgt_epu64_mask(P_0, PMax_0) | ((uint32_t)_mm512_cmpgt_epu64_mask(P_1, PMax_1) << 8);
        if (x == S.Width_Next || Buffer_Ends)
        {
            LANES_STORE()
            S.Ends(x, Buffer_Ends);
            if (!S.Active)
                return;
            LANES_LOAD()
        }

        // Samples around
        auto Current = Line.Current + x * Lanes;
        auto Top = Line.Top + x * Lanes;
        auto L = _mm512_load_si512(Current - Lanes);
        auto LT = _mm512_load_si512(Top - Lanes);
        auto T = _mm512_load_si512(Top);
        auto RT = _mm512_load_si512(Top + Lanes);

        // Context
        auto Context = _mm512_add_epi32(_mm512_add_epi32(
            _mm512_i32gather_epi32(_mm512_and_si512(_mm512_sub_epi32(LT, T), C_FF), QuantTables[1], 4),
            _mm512_i32gather_epi32(_mm512_and_si512(_mm512_sub_epi32(T, RT), C_FF), QuantTables[2], 4)),
            _mm512_i32gather_epi32(_mm512_and_si512(_mm512_sub_epi32(L, LT), C_FF), QuantTables[0], 4));
        if (Is5)
            Context = _mm512_add_epi32(Context, _mm512_add_epi32(
                _mm512_i32gather_epi32(_mm512_and_si512(_mm512_sub_epi32(_mm512_load_si512(Current - 2 * Lanes), L), C_FF), QuantTables[3], 4),
                _mm512_i32gather_epi32(_mm512_and_si512(_mm512_sub_epi32(_mm512_load_si512(Current), T), C_FF), QuantTables[4], 4)));
        auto Context_Negative = _mm512_cmplt_epi32_mask(Context, _mm512_setzero_si512());
        alignas(64) uint32_t Contexts_Offset[Lanes];
        _mm512_store_si512(Contexts_Offset, _mm512_slli_epi32(_mm512_abs_epi32(Context), 5));
        if (HasUsed)
        {
            alignas(64) uint32_t Blocks[Lanes];
            _mm512_store_si512(Blocks, _mm512_srli_epi32(_mm512_abs_epi32(Context), 3));
            #define USED4(LANE) S.Used[LANE][Blocks[LANE]] = 1; S.Used[LANE + 1][Blocks[LANE + 1]] = 1; S.Used[LANE + 2][Blocks[LANE + 2]] = 1; S.Used[LANE + 3][Blocks[LANE + 3]] = 1;
            USED4(0) USED4(4) USED4(8) USED4(12)
            #undef USED4
        }
        #define STATES(LANE) S.States(LANE, Contexts_Offset[LANE])

        // States
        __m512i Y[8];
        {
            #define LOAD2(A, B) _mm512_inserti64x4(_mm512_castsi256_si512(_mm256_loadu_si256((const __m256i*)STATES(A))), _mm256_loadu_si256((const __m256i*)STATES(B)), 1)
            auto A0 = LOAD2(0, 4);
            auto A1 = LOAD2(1, 5);
            auto A2 = LOAD2(2, 6);
            auto A3 = LOAD2(3, 7);
            auto B0 = LOAD2(8, 12);
            auto B1 = LOAD2(9, 13);
            auto B2 = LOAD2(10, 14);
            auto B3 = LOAD2(11, 15);
            #undef LOAD2
            TRANSPOSE4(A0, A1, A2, A3)
            TRANSPOSE4(B0, B1, B2, B3)
            Y[0] = _mm512_shuffle_i32x4(A0, B0, 0x88);
            Y[1] = _mm512_shuffle_i32x4(A1, B1, 0x88);
            Y[2] = _mm512_shuffle_i32x4(A2, B2, 0x88);
            Y[3] = _mm512_shuffle_i32x4(A3, B3, 0x88);
            Y[4] = _mm512_shuffle_i32x4(A0, B0, 0xDD);
            Y[5] = _mm512_shuffle_i32x4(A1, B1, 0xDD);
            Y[6] = _mm512_shuffle_i32x4(A2, B2, 0xDD);
            Y[7] = _mm512_shuffle_i32x4(A3, B3, 0xDD);
        }

        // Next bytes: 2 in the low bits of D, 4 in W
        const auto R_Begin = R;
        const auto D_Begin = D;
        auto Q_0 = _mm512_shuffle_epi8(_mm512_xor_si512(_mm512_i64gather_epi64(P_0, nullptr, 1), C_FFFFFFFF), Bytes_Order);
        auto Q_1 = _mm512_shuffle_epi8(_mm512_xor_si512(_mm512_i64gather_epi64(P_1, nullptr, 1), C_FFFFFFFF), Bytes_Order);
        D = _mm512_or_si512(D, _mm512_permutex2var_epi32(Q_0, Items_Even, Q_1));
        auto W = _mm512_permutex2var_epi32(Q_0, Items_Odd, Q_1);
        auto N = _mm512_setzero_si512();
        auto Total = _mm512_setzero_si512();
        __mmask16 Bad = 0;

        // Bits
        auto Value = _mm512_setzero_si512();
        auto State_Sign = _mm512_setzero_si512();
        __m512i Reads[8], Ones[8];
        for (size_t i = 0; i < 8; i++)
        {
            Reads[i] = _mm512_setzero_si512();
            Ones[i] = _mm512_setzero_si512();
        }
        __mmask16 K0, K1, Stops[10], Continues[10];
        int Exponent_Last = -1;
        {
            auto State = ROW(0);
            STEP((__mmask16)S.Active, State)
        }
        __mmask16 NotZeros = K0;
        MARK(0, (__mmask16)S.Active, K1)
        if (NotZeros)
        {
            K1 = K0;
            EXPONENT(0)
            EXPONENT(1)
            EXPONENT(2)
            REFILL()
            EXPONENT(3)
            EXPONENT(4)
            EXPONENT(5)
            EXPONENT(6)
            REFILL()
            EXPONENT(7)
            EXPONENT(8)
            EXPONENT(9)
            Bad = _kor_mask16(Bad, K1); // Not supported here
        Exponent_End:
            REFILL()
            switch (Exponent_Last)
            {
                case 9: MANTISSA(8) // Fall through
                case 8: MANTISSA(7) // Fall through
                case 7: MANTISSA(6) // Fall through
                case 6: MANTISSA(5) // Fall through
                        REFILL()    // Fall through
                case 5: MANTISSA(4) // Fall through
                case 4: MANTISSA(3) // Fall through
                case 3: MANTISSA(2) // Fall through
                case 2: MANTISSA(1) // Fall through
                        REFILL()    // Fall through
                case 1: MANTISSA(0) // Fall through
                default:;
            }
            STEP(NotZeros, State_Sign)
            for (int i = 0; i <= Exponent_Last; i++)
                MARK(11 + i, Stops[i], _kand_mask16(Stops[i], K1))
            Value = _mm512_mask_sub_epi32(Value, _kxor_mask16(K1, Context_Negative), _mm512_setzero_si512(), Value);
        }
        Total = _mm512_add_epi32(Total, N);
        Bad = _kor_mask16(Bad, _kor_mask16(_mm512_cmpgt_epu32_mask(N, C_16), _mm512_cmpgt_epu32_mask(Total, C_48)));
        D = _mm512_and_si512(D, C_FFFF0000);
        Total = _mm512_srli_epi32(Total, 3);
        const auto P_0_Begin = P_0;
        const auto P_1_Begin = P_1;
        P_0 = _mm512_add_epi64(P_0, _mm512_cvtepu32_epi64(_mm512_castsi512_si256(Total)));
        P_1 = _mm512_add_epi64(P_1, _mm512_cvtepu32_epi64(_mm512_extracti64x4_epi64(Total, 1)));

        // Update of states
        UPDATE(0)
        if (NotZeros)
        {
            if (Exponent_Last >= 3)
                UPDATE(1)
            UPDATE(2)
            if (Exponent_Last >= 1)
            {
                UPDATE(3)
                if (Exponent_Last >= 5)
                    UPDATE(4)
                UPDATE(5)
                if (Exponent_Last >= 3)
                    UPDATE(6)
                if (Exponent_Last >= 7)
                    UPDATE(7)
            }
        }
        const auto Bads = (uint32_t)Bad & S.Active;
        if (Bads)
            S.Rare_Begin(Bads, Contexts_Offset);
        {
            auto A0 = _mm512_permutex2var_epi64(Y[0], Blocks_Low, Y[4]);
            auto A1 = _mm512_permutex2var_epi64(Y[1], Blocks_Low, Y[5]);
            auto A2 = _mm512_permutex2var_epi64(Y[2], Blocks_Low, Y[6]);
            auto A3 = _mm512_permutex2var_epi64(Y[3], Blocks_Low, Y[7]);
            auto B0 = _mm512_permutex2var_epi64(Y[0], Blocks_High, Y[4]);
            auto B1 = _mm512_permutex2var_epi64(Y[1], Blocks_High, Y[5]);
            auto B2 = _mm512_permutex2var_epi64(Y[2], Blocks_High, Y[6]);
            auto B3 = _mm512_permutex2var_epi64(Y[3], Blocks_High, Y[7]);
            TRANSPOSE4(A0, A1, A2, A3)
            TRANSPOSE4(B0, B1, B2, B3)
            #define STORE2(A, B, VALUE) \
                _mm256_storeu_si256((__m256i*)STATES(A), _mm512_castsi512_si256(VALUE)); \
                _mm256_storeu_si256((__m256i*)STATES(B), _mm512_extracti64x4_epi64(VALUE, 1));
            STORE2(0, 4, A0)
            STORE2(1, 5, A1)
            STORE2(2, 6, A2)
            STORE2(3, 7, A3)
            STORE2(8, 12, B0)
            STORE2(9, 13, B1)
            STORE2(10, 14, B2)
            STORE2(11, 15, B3)
            #undef STORE2
        }

        // Rare cases
        uint32_t Errors = 0;
        if (Bads)
        {
            LANES_STORE()
            alignas(64) uint32_t Begin_R[Lanes], Begin_D[Lanes];
            alignas(64) int32_t Values[Lanes];
            alignas(64) const uint8_t* Begin_P[Lanes];
            _mm512_store_si512(Begin_R, R_Begin);
            _mm512_store_si512(Begin_D, D_Begin);
            _mm512_store_si512(Begin_P, P_0_Begin);
            _mm512_store_si512(Begin_P + 8, P_1_Begin);
            _mm512_store_si512(Values, Value);
            Errors = S.Rare_End(Bads, Contexts_Offset, Begin_R, Begin_D, Begin_P, (uint32_t)Context_Negative, Values);
            LANES_LOAD()
            Value = _mm512_load_si512(Values);
        }

        // Prediction: median of Left, Top, Left + Top - LeftTop
        if (IsOverflow16bit)
        {
            L = _mm512_srai_epi32(_mm512_slli_epi32(L, 16), 16);
            LT = _mm512_srai_epi32(_mm512_slli_epi32(LT, 16), 16);
            T = _mm512_srai_epi32(_mm512_slli_epi32(T, 16), 16);
        }
        auto Gradient = _mm512_sub_epi32(_mm512_add_epi32(L, T), LT);
        auto Predicted = _mm512_min_epi32(_mm512_max_epi32(T, _mm512_min_epi32(L, Gradient)), _mm512_max_epi32(L, Gradient));
        _mm512_mask_store_epi32(Current, (__mmask16)S.Active, _mm512_and_si512(_mm512_add_epi32(Predicted, Value), Samples_Mask));

        if (Errors)
        {
            LANES_STORE()
            S.Errors(Errors, x);
            if (!S.Active)
                return;
            LANES_LOAD()
        }
    }

    #undef LANES_STORE
    #undef LANES_LOAD
    #undef STATES
}

//---------------------------------------------------------------------------
TARGET_AVX512 void rangecoder::Lanes_Transpose_AVX512(const int32_t* In, int32_t* const* Out, size_t Width)
{
    for (size_t x = 0; x < Width; x += 16)
    {
        __m512i V[16];
        for (size_t i = 0; i < 16; i++)
            V[i] = _mm512_load_si512(In + (x + i) * 16);
        for (size_t i = 0; i < 16; i += 4)
            TRANSPOSE4(V[i], V[i + 1], V[i + 2], V[i + 3])
        for (size_t i = 0; i < 4; i++)
        {
            auto A = _mm512_shuffle_i32x4(V[i], V[i + 4], 0x88);
            auto B = _mm512_shuffle_i32x4(V[i + 8], V[i + 12], 0x88);
            auto C = _mm512_shuffle_i32x4(V[i], V[i + 4], 0xDD);
            auto E = _mm512_shuffle_i32x4(V[i + 8], V[i + 12], 0xDD);
            _mm512_storeu_si512(Out[i] + x, _mm512_shuffle_i32x4(A, B, 0x88));
            _mm512_storeu_si512(Out[i + 8] + x, _mm512_shuffle_i32x4(A, B, 0xDD));
            _mm512_storeu_si512(Out[i + 4] + x, _mm512_shuffle_i32x4(C, E, 0x88));
            _mm512_storeu_si512(Out[i + 12] + x, _mm512_shuffle_i32x4(C, E, 0xDD));
        }
    }
}

#undef ROW
#undef STEP
#undef REFILL
#undef MARK
#undef EXPONENT
#undef MANTISSA
#undef LOOKUP
#undef UPDATE
#undef TRANSPOSE4
#endif //LANES_AVX512

//---------------------------------------------------------------------------
// AVX2, 8 lanes: same method, with masks in registers having all bits of a lane set, and states updated just after their use
#define ROW(INDEX) _mm256_and_si256(((INDEX) & 3) == 3 ? Y[(INDEX) >> 2] : _mm256_slli_epi32(Y[(INDEX) >> 2], 24 - 8 * ((INDEX) & 3)), C_FF000000)

// K1: lanes with a bit set to 1, K0: lanes with a bit set to 0, only for lanes in ACTIVE
#define STEP(ACTIVE, STATE) \
    { \
        auto Range1 = _mm256_mulhi_epu16(R, STATE); \
        auto IsZero = _mm256_cmpeq_epi32(_mm256_max_epu32(D, Range1), D); \
        K0 = _mm256_and_si256(IsZero, ACTIVE); \
        K1 = _mm256_andnot_si256(IsZero, ACTIVE); \
        auto Range1_Zero = _mm256_and_si256(Range1, K0); \
        D = _mm256_sub_epi32(D, Range1_Zero); \
        R = _mm256_blendv_epi8(_mm256_sub_epi32(R, Range1_Zero), Range1, K1); \
        auto Renorm = _mm256_and_si256(_mm256_cmpeq_epi32(_mm256_and_si256(R, C_FF000000), _mm256_setzero_si256()), C_8); \
        R = _mm256_sllv_epi32(R, Renorm); \
        D = _mm256_sllv_epi32(D, Renorm); \
        N = _mm256_add_epi32(N, Renorm); \
    }

// At least every 4 steps, more than 2 bytes in 4 steps is a rare case
#define REFILL() \
    { \
        Bad = _mm256_or_si256(Bad, _mm256_cmpgt_epi32(N, C_16)); \
        D = _mm256_or_si256(D, _mm256_srlv_epi32(W, _mm256_sub_epi32(C_32, N))); \
        W = _mm256_sllv_epi32(W, N); \
        Total = _mm256_add_epi32(Total, N); \
        N = _mm256_setzero_si256(); \
    }

// State of the lanes in READ replaced by the next one
#define NEXT(STATE) _mm256_i32gather_epi32((const int*)S.Transitions, _mm256_or_si256(_mm256_srli_epi32(STATE, 24), _mm256_and_si256(K1, C_100)), 1)
#define UPDATE(INDEX, READ, VALUE) \
    Y[(INDEX) >> 2] = _mm256_blendv_epi8(Y[(INDEX) >> 2], VALUE, _mm256_and_si256(READ, C_Byte[(INDEX) & 3]));

#define EXPONENT(E) \
    { \
        auto State = ROW(1 + (E)); \
        auto Mask_Active = K1; \
        STEP(Mask_Active, State) \
        UPDATE(1 + (E), Mask_Active, _mm256_slli_epi32(NEXT(State), 8 * ((1 + (E)) & 3))) \
        Stops[E] = K0; \
        Continues[E] = K1; \
        State_Sign = _mm256_blendv_epi8(State_Sign, ROW(11 + (E)), K0); \
        Value = _mm256_or_si256(Value, _mm256_and_si256(K0, _mm256_set1_epi32(1 << (E)))); \
        Exponent_Last = E; \
        if (_mm256_testz_si256(K1, K1)) \
            goto Exponent_End; \
    }

#define MANTISSA(I) \
    { \
        auto State = ROW(22 + (I)); \
        auto Mask_Active = Continues[I]; \
        STEP(Mask_Active, State) \
        UPDATE(22 + (I), Mask_Active, _mm256_slli_epi32(NEXT(State), 8 * ((22 + (I)) & 3))) \
        Value = _mm256_or_si256(Value, _mm256_and_si256(K1, _mm256_set1_epi32(1 << (I)))); \
    }

//---------------------------------------------------------------------------
// Transposition of 8 registers, it is its own inverse
static TARGET_AVX2 LINE_INLINE void Transpose8(__m256i* V)
{
    __m256i T[8];
    for (size_t i = 0; i < 8; i += 4)
    {
        auto T_0 = _mm256_unpacklo_epi32(V[i], V[i + 1]);
        auto T_1 = _mm256_unpackhi_epi32(V[i], V[i + 1]);
        auto T_2 = _mm256_unpacklo_epi32(V[i + 2], V[i + 3]);
        auto T_3 = _mm256_unpackhi_epi32(V[i + 2], V[i + 3]);
        T[i] = _mm256_unpacklo_epi64(T_0, T_2);
        T[i + 1] = _mm256_unpackhi_epi64(T_0, T_2);
        T[i + 2] = _mm256_unpacklo_epi64(T_1, T_3);
        T[i + 3] = _mm256_unpackhi_epi64(T_1, T_3);
    }
    for (size_t i = 0; i < 4; i++)
    {
        V[i] = _mm256_permute2x128_si256(T[i], T[i + 4], 0x20);
        V[i + 4] = _mm256_permute2x128_si256(T[i], T[i + 4], 0x31);
    }
}

//---------------------------------------------------------------------------
template<bool Is5, bool IsOverflow16bit, bool HasUsed>
TARGET_AVX2 void rangecoder::Lanes_Line_AVX2(const range_coder_lanes_line& Line)
{
    static const size_t Lanes = 8;
    lanes_state S(Line);
    if (!S.Active)
        return;

    // Constants
    const auto C_FF000000 = _mm256_set1_epi32((int)0xFF000000);
    const auto C_FFFF0000 = _mm256_set1_epi32((int)0xFFFF0000);
    const auto C_FF = _mm256_set1_epi32(0xFF);
    const auto C_8 = _mm256_set1_epi32(8);
    const auto C_16 = _mm256_set1_epi32(16);
    const auto C_32 = _mm256_set1_epi32(32);
    const auto C_48 = _mm256_set1_epi32(48);
    const auto Samples_Mask = _mm256_set1_epi32(Line.Mask);
    const __m256i C_Byte[4] = { _mm256_set1_epi32(0xFF), _mm256_set1_epi32(0xFF00), _mm256_set1_epi32(0xFF0000), _mm256_set1_epi32((int)0xFF000000) };
    const auto Bytes_Order = _mm256_broadcastsi128_si256(_mm_setr_epi8(1, 0, -1, -1, 5, 4, 3, 2, 9, 8, -1, -1, 13, 12, 11, 10)); // 2 bytes, then 4 bytes, in big endian
    const auto Lanes_Bits = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
    const auto C_100 = _mm256_set1_epi32(0x100);
    const auto Bytes_Same = _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 0, 0, 0, 4, 4, 4, 4, 8, 8, 8, 8, 12, 12, 12, 12));
    const auto QuantTables = Line.QuantTables;

    // State
    __m256i R, D, P_0, P_1, PMax_0, PMax_1, Active;
    #define LANES_STORE() \
        { _mm256_store_si256((__m256i*)S.R, R); _mm256_store_si256((__m256i*)S.D, D); _mm256_store_si256((__m256i*)S.P, P_0); _mm256_store_si256((__m256i*)(S.P + 4), P_1); }
    #define LANES_LOAD() \
        { \
            R = _mm256_load_si256((const __m256i*)S.R); \
            D = _mm256_load_si256((const __m256i*)S.D); \
            P_0 = _mm256_load_si256((const __m256i*)S.P); \
            P_1 = _mm256_load_si256((const __m256i*)(S.P + 4)); \
            PMax_0 = _mm256_load_si256((const __m256i*)S.PMax); \
            PMax_1 = _mm256_load_si256((const __m256i*)(S.PMax + 4)); \
            Active = _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32((int)S.Active), Lanes_Bits), Lanes_Bits); \
        }
    LANES_LOAD()

    for (size_t x = 0;; x++)
    {
        // Lanes at the end of the line or of the buffer
        auto Buffer_Ends = (uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpgt_epi64(P_0, PMax_0))) | ((uint32_t)_mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpgt_epi64(P_1, PMax_1))) << 4);
        _mm256_store_si256((__m256i*)S.P, P_0);
        _mm256_store_si256((__m256i*)(S.P + 4), P_1);
        if (x == S.Width_Next || Buffer_Ends)
        {
            LANES_STORE()
            S.Ends(x, Buffer_Ends);
            if (!S.Active)
                return;
            LANES_LOAD()
        }

        // Samples around
        auto Current = Line.Current + x * Lanes;
        auto Top = Line.Top + x * Lanes;
        #define LOAD(ADDRESS) _mm256_load_si256((const __m256i*)(ADDRESS))
        auto L = LOAD(Current - Lanes);
        auto LT = LOAD(Top - Lanes);
        auto T = LOAD(Top);
        auto RT = LOAD(Top + Lanes);
        auto Before = LOAD(Current);

        // Context
        #define QUANT(INDEX, A, B) _mm256_i32gather_epi32(QuantTables[INDEX], _mm256_and_si256(_mm256_sub_epi32(A, B), C_FF), 4)
        auto Context = _mm256_add_epi32(_mm256_add_epi32(QUANT(1, LT, T), QUANT(2, T, RT)), QUANT(0, L, LT));
        if (Is5)
            Context = _mm256_add_epi32(Context, _mm256_add_epi32(QUANT(3, LOAD(Current - 2 * Lanes), L), QUANT(4, Before, T)));
        #undef QUANT
        #undef LOAD
        auto Context_Negative = _mm256_srai_epi32(Context, 31);
        auto Context_Abs = _mm256_abs_epi32(Context);
        alignas(32) uint32_t Contexts_Offset[Lanes];
        _mm256_store_si256((__m256i*)Contexts_Offset, _mm256_slli_epi32(Context_Abs, 5));
        if (HasUsed)
            for (size_t Lane = 0; Lane < Lanes; Lane++)
                S.Used[Lane][Contexts_Offset[Lane] / range_coder_lanes_line::Used_BlockSize] = 1;

        // States
        __m256i Y[8];
        for (size_t Lane = 0; Lane < Lanes; Lane++)
            Y[Lane] = _mm256_loadu_si256((const __m256i*)S.States(Lane, Contexts_Offset[Lane]));
        Transpose8(Y);

        // Next bytes: 2 in the low bits of D, 4 in W
        #define BYTES(A, B) _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)S.P[A]), _mm_loadl_epi64((const __m128i*)S.P[B]))
        const auto R_Begin = R;
        const auto D_Begin = D;
        const auto C_FFFFFFFF = _mm256_set1_epi32(-1);
        auto Q_0 = _mm256_shuffle_epi8(_mm256_xor_si256(_mm256_inserti128_si256(_mm256_castsi128_si256(BYTES(0, 1)), BYTES(4, 5), 1), C_FFFFFFFF), Bytes_Order);
        auto Q_1 = _mm256_shuffle_epi8(_mm256_xor_si256(_mm256_inserti128_si256(_mm256_castsi128_si256(BYTES(2, 3)), BYTES(6, 7), 1), C_FFFFFFFF), Bytes_Order);
        #undef BYTES
        D = _mm256_or_si256(D, _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(Q_0), _mm256_castsi256_ps(Q_1), 0x88)));
        auto W = _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(Q_0), _mm256_castsi256_ps(Q_1), 0xDD));
        auto N = _mm256_setzero_si256();
        auto Total = _mm256_setzero_si256();
        auto Bad = _mm256_setzero_si256();

        // Bits
        auto Value = _mm256_setzero_si256();
        auto State_Sign = _mm256_setzero_si256();
        __m256i K0, K1, Stops[10], Continues[10];
        int Exponent_Last = -1;
        {
            auto State = ROW(0);
            STEP(Active, State)
            UPDATE(0, Active, NEXT(State))
        }
        const auto NotZeros = K0;
        const bool HasNotZeros = !_mm256_testz_si256(K0, K0);
        if (HasNotZeros)
        {
            K1 = K0;
            EXPONENT(0)
            EXPONENT(1)
            EXPONENT(2)
            REFILL()
            EXPONENT(3)
            EXPONENT(4)
            EXPONENT(5)
            EXPONENT(6)
            REFILL()
            EXPONENT(7)
            EXPONENT(8)
            EXPONENT(9)
            Bad = _mm256_or_si256(Bad, K1); // Not supported here
        Exponent_End:
            REFILL()
            switch (Exponent_Last)
            {
                case 9: MANTISSA(8) // Fall through
                case 8: MANTISSA(7) // Fall through
                case 7: MANTISSA(6) // Fall through
                case 6: MANTISSA(5) // Fall through
                        REFILL()    // Fall through
                case 5: MANTISSA(4) // Fall through
                case 4: MANTISSA(3) // Fall through
                case 3: MANTISSA(2) // Fall through
                case 2: MANTISSA(1) // Fall through
                        REFILL()    // Fall through
                case 1: MANTISSA(0) // Fall through
                default:;
            }
            STEP(NotZeros, State_Sign)
            const auto Sign_Next = _mm256_shuffle_epi8(NEXT(State_Sign), Bytes_Same);
            for (int i = 0; i <= Exponent_Last; i++)
                UPDATE(11 + i, Stops[i], Sign_Next)
            auto Negative = _mm256_xor_si256(K1, Context_Negative);
            Value = _mm256_sub_epi32(_mm256_xor_si256(Value, Negative), Negative);
        }
        Total = _mm256_add_epi32(Total, N);
        Bad = _mm256_or_si256(Bad, _mm256_or_si256(_mm256_cmpgt_epi32(N, C_16), _mm256_cmpgt_epi32(Total, C_48)));
        D = _mm256_and_si256(D, C_FFFF0000);
        Total = _mm256_srli_epi32(Total, 3);
        P_0 = _mm256_add_epi64(P_0, _mm256_cvtepu32_epi64(_mm256_castsi256_si128(Total)));
        P_1 = _mm256_add_epi64(P_1, _mm256_cvtepu32_epi64(_mm256_extracti128_si256(Total, 1)));

        // States in memory
        auto Bads = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(Bad)) & S.Active;
        if (Bads)
            S.Rare_Begin(Bads, Contexts_Offset);
        Transpose8(Y);
        for (size_t Lane = 0; Lane < Lanes; Lane++)
            _mm256_storeu_si256((__m256i*)S.States(Lane, Contexts_Offset[Lane]), Y[Lane]);

        // Rare cases
        uint32_t Errors = 0;
        if (Bads)
        {
            alignas(32) uint32_t Begin_R[Lanes], Begin_D[Lanes];
            alignas(32) int32_t Values[Lanes];
            alignas(32) const uint8_t* Begin_P[Lanes];
            memcpy(Begin_P, S.P, sizeof(Begin_P));
            LANES_STORE()
            _mm256_store_si256((__m256i*)Begin_R, R_Begin);
            _mm256_store_si256((__m256i*)Begin_D, D_Begin);
            _mm256_store_si256((__m256i*)Values, Value);
            Errors = S.Rare_End(Bads, Contexts_Offset, Begin_R, Begin_D, Begin_P, (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(Context_Negative)), Values);
            LANES_LOAD()
            Value = _mm256_load_si256((const __m256i*)Values);
        }

        // Prediction: median of Left, Top, Left + Top - LeftTop
        if (IsOverflow16bit)
        {
            L = _mm256_srai_epi32(_mm256_slli_epi32(L, 16), 16);
            LT = _mm256_srai_epi32(_mm256_slli_epi32(LT, 16), 16);
            T = _mm256_srai_epi32(_mm256_slli_epi32(T, 16), 16);
        }
        auto Gradient = _mm256_sub_epi32(_mm256_add_epi32(L, T), LT);
        auto Predicted = _mm256_min_epi32(_mm256_max_epi32(T, _mm256_min_epi32(L, Gradient)), _mm256_max_epi32(L, Gradient));
        _mm256_store_si256((__m256i*)Current, _mm256_blendv_epi8(Before, _mm256_and_si256(_mm256_add_epi32(Predicted, Value), Samples_Mask), Active));

        if (Errors)
        {
            LANES_STORE()
            S.Errors(Errors, x);
            if (!S.Active)
                return;
            LANES_LOAD()
        }
    }

    #undef LANES_STORE
    #undef LANES_LOAD
}

//---------------------------------------------------------------------------
TARGET_AVX2 void rangecoder::Lanes_Transpose_AVX2(const int32_t* In, int32_t* const* Out, size_t Width)
{
    for (size_t x = 0; x < Width; x += 8)
    {
        __m256i V[8];
        for (size_t i = 0; i < 8; i++)
            V[i] = _mm256_load_si256((const __m256i*)(In + (x + i) * 8));
        Transpose8(V);
        for (size_t i = 0; i < 8; i++)
            _mm256_storeu_si256((__m256i*)(Out[i] + x), V[i]);
    }
}

#undef ROW
#undef STEP
#undef REFILL
#undef NEXT
#undef UPDATE
#undef EXPONENT
#undef MANTISSA

//---------------------------------------------------------------------------
void rangecoder::Lanes_Line(const range_coder_lanes_line& Line)
{
    #define LANES_LINE_2(NAME, HAS_USED) \
        if (Line.IsOverflow16bit) \
            Line.Is5 ? NAME<true, true, HAS_USED>(Line) : NAME<false, true, HAS_USED>(Line); \
        else \
            Line.Is5 ? NAME<true, false, HAS_USED>(Line) : NAME<false, false, HAS_USED>(Line);
    #define LANES_LINE(NAME) \
        if (Line.Used[0]) \
        { \
            LANES_LINE_2(NAME, true) \
        } \
        else \
        { \
            LANES_LINE_2(NAME, false) \
        }

    #ifdef LANES_AVX512
    if (Line.Lanes == 16)
    {
        LANES_LINE(Lanes_Line_AVX512)
        return;
    }
    #endif
    LANES_LINE(Lanes_Line_AVX2)

    #undef LANES_LINE
    #undef LANES_LINE_2
}

//---------------------------------------------------------------------------
void rangecoder::Lanes_Transpose(const int32_t* In, int32_t* const* Out, size_t Width)
{
    #ifdef LANES_AVX512
    if (Lanes_Count() == 16)
        return Lanes_Transpose_AVX512(In, Out, Width);
    #endif
    Lanes_Transpose_AVX2(In, Out, Width);
}

//---------------------------------------------------------------------------
size_t rangecoder::Lanes_Count()
{
    static const size_t Value = []() -> size_t
    {
        #if defined(_MSC_VER)
            int Info[4];
            __cpuid(Info, 0);
            if (Info[0] < 7)
                return 1;
            __cpuid(Info, 1);
            if (!(Info[2] & (1 << 27)) || !(Info[2] & (1 << 28))) // OSXSAVE, AVX
                return 1;
            const auto Xcr0 = _xgetbv(0);
            __cpuidex(Info, 7, 0);
            if ((Xcr0 & 0x06) != 0x06 || !(Info[1] & (1 << 5))) // XMM and YMM states, AVX2
                return 1;
            const bool HasAvx512 = (Xcr0 & 0xE6) == 0xE6 && (Info[1] & (1 << 16)) && (Info[1] & (1 << 30)); // ZMM states, AVX512F, AVX512BW
        #else
            __builtin_cpu_init();
            if (!__builtin_cpu_supports("avx2"))
                return 1;
            #ifdef LANES_AVX512
            const bool HasAvx512 = __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw");
            #else
            const bool HasAvx512 = false;
            #endif
        #endif
        return HasAvx512 ? 16 : 8;
    }();
    return Value;
}
#else //LANES_AVX2
size_t rangecoder::Lanes_Count() { return 1; }
void rangecoder::Lanes_Line(const range_coder_lanes_line&) {}
void rangecoder::Lanes_Transpose(const int32_t*, int32_t* const*, size_t) {}
#endif //LANES_AVX2
