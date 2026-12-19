/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef FFV1_RangeCoderH
#define FFV1_RangeCoderH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <cstdint>
#include <cstring>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// By FFV1 bitstream design
const size_t state_transitions_struct_size = 256;
const size_t states_default = 128;
const size_t states_end = 129;
const size_t states_size = 32;

//---------------------------------------------------------------------------
struct states_struct
{
    uint8_t States[states_size];

    states_struct()
    {
    }

    states_struct(uint8_t Value)
    {
        memset(States, Value, states_size);
    }
};

struct state_transitions_struct
{
    uint8_t States[state_transitions_struct_size];
};

//---------------------------------------------------------------------------
// Line of samples to decode
struct range_coder_line
{
    states_struct*              Contexts;
    const int32_t             (*QuantTables)[256];
    int32_t*                    Current; // Content is the line before Top, with access to the 2 samples on the left
    const int32_t*              Top; // With access to 1 sample on the left and on the right
    size_t                      Width;
    int32_t                     Mask;
    bool                        Is5; // 5 context inputs, else 3
    bool                        IsOverflow16bit;
};

//---------------------------------------------------------------------------
// Line of samples to decode for several slices, a lane per slice, sample x of a lane is at [x * Lanes + Lane]
class rangecoder;
struct range_coder_lanes_line
{
    static const size_t         Lanes_Max = 16;

    size_t                      Lanes; // rangecoder::Lanes_Count()

    rangecoder*                 Coders[Lanes_Max];
    states_struct*              Contexts[Lanes_Max];
    size_t                      Width[Lanes_Max]; // 0 if the lane is not used
    states_struct*              Contexts_Unused; // For lanes not used, same size as the contexts of a lane
    uint8_t*                    Used[Lanes_Max]; // Set to 1 for each block of contexts with modified states, not used if nullptr for the first lane
    uint8_t*                    Used_Unused; // For lanes not used
    static const size_t         Used_BlockSize = 256; // In bytes
    int32_t*                    Temp; // 3 * (Width + 3) items
    const int32_t             (*QuantTables)[256];
    int32_t*                    Current; // Same as for range_coder_line
    const int32_t*              Top; // Same as for range_coder_line
    int32_t                     Mask;
    bool                        Is5;
    bool                        IsOverflow16bit;
};

//---------------------------------------------------------------------------
class rangecoder
{
public:
    rangecoder() {}
    rangecoder(const uint8_t* Buffer, size_t Buffer_Size, const state_transitions_struct& state_transitions);

    // Init
    void                        AssignBuffer(const uint8_t* Buffer, size_t Buffer_Size);
    void                        AssignStateTransitions(const state_transitions_struct& new_state_transitions);
    void                        ReduceBuffer(size_t Buffer_Size); //Adapt the buffer limit

    // Run
    bool                        b(states_struct& States) { return b(States.States[0]); }
    bool                        b(uint8_t& State); // For quick access to bool with only 1 State value
    uint32_t                    u(states_struct& States);
    int32_t                     s(states_struct& States);
    void                        Line(const range_coder_line& Line); // All samples of a line

    // Run for several slices at the same time
    static size_t               Lanes_Count(); // Depends on the CPU, if 1 next functions must not be called
    static void                 Lanes_Line(const range_coder_lanes_line& Line);
    static void                 Lanes_Transpose(const int32_t* In, int32_t* const* Out, size_t Width); // Samples of a lane are consecutive in the output, access up to the next multiple of 16 samples

    // Info
    size_t                      BytesUsed();
    bool                        IsUnderrun();

private:
    uint32_t                    Current;
    uint32_t                    Mask;

    const uint8_t*              Buffer_Beg;
    const uint8_t*              Buffer_Cur;
    const uint8_t*              Buffer_End;

    uint8_t                     Transitions[3 * state_transitions_struct_size]; // If 0, if 1, then if 1 in the order used by AVX-512

    bool                        NextByte();
    void                        ForceUnderrun();

    // Lines
    template<bool Is5, bool IsOverflow16bit> void Line_Slow(const range_coder_line& Line, size_t x);
    template<bool Is5, bool IsOverflow16bit> size_t Line_Fast(const range_coder_line& Line); // Return the count of decoded samples
    template<bool Is5, bool IsOverflow16bit> void Line_Run(const range_coder_line& Line);
    struct lanes_state;
    static void                 Lanes_Line_End(const range_coder_lanes_line& Line, size_t Lane, size_t x);
    template<bool Is5, bool IsOverflow16bit, bool HasUsed> static void Lanes_Line_AVX512(const range_coder_lanes_line& Line);
    template<bool Is5, bool IsOverflow16bit, bool HasUsed> static void Lanes_Line_AVX2(const range_coder_lanes_line& Line);
    static void                 Lanes_Transpose_AVX512(const int32_t* In, int32_t* const* Out, size_t Width);
    static void                 Lanes_Transpose_AVX2(const int32_t* In, int32_t* const* Out, size_t Width);
};

#endif
