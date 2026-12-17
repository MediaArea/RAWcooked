/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef FFmpeg_LibraryH
#define FFmpeg_LibraryH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <string>
#include <vector>
//---------------------------------------------------------------------------

//***************************************************************************
// FFmpeg binary
//***************************************************************************

// Path of ffmpeg-ma binary (ffmpeg-ma package) in the directory of the executable, in its ffmpeg, ffmpeg/lib or ffmpeg/bin subdirectory
// (FFmpeg package next to the executable, same directories as the first ones for the libraries) or in PATH,
// else of ffmpeg binary in the directory of the executable or in its subdirectories
// Empty if not found (ffmpeg in PATH is used), except on Windows if the ffmpeg binary found by cmd in the current directory or in PATH is in a directory with ';' (path of this binary)
std::string FFmpeg_Binary();

//***************************************************************************
// FFmpeg libraries (libavcodec and libavutil), available if RAWCOOKED_FFMPEG is defined
// Loaded at run time on Windows and macOS (or if RAWCOOKED_FFMPEG_DYNAMIC is defined) so they are optional, linked on other platforms
// Functions of the libraries are in FFmpeg_Functions.h
//***************************************************************************

// Use this libavcodec (and the libavutil it uses) instead of searching for the libraries, if FileName is the name of a libavcodec library (false if not), before the libraries are loaded
bool FFmpeg_Library_SetPath(const std::string& FileName);

// Load the libraries if not already done, false if they are not available (Error is set to the reason)
bool FFmpeg_Library_Load(std::string* Error = nullptr);

// Before another run in the same process: the library of FFmpeg_Library_SetPath() and a failed load are forgotten (the libraries are searched again when needed), loaded libraries are kept (another library provided later is not used)
void FFmpeg_Library_Reset();

// Indexes of the Vulkan devices to use if libraries are available: all discrete GPUs, else the first GPU, else the device used by default by FFmpeg if AllowCPU (a CPU implementation e.g. lavapipe), FFmpeg log is quiet after this call
// Not needed if Vulkan is explicitly requested, any Vulkan device is used in that case
// A failed detection (no Vulkan device) is not kept, the next calls try again a few times per run (see FFmpeg_Library_Reset()), with a wait between the tries if AllowCPU (Vulkan is wanted, e.g. the encoder just used it)
std::vector<size_t> FFmpeg_Library_Vulkan(bool AllowCPU = false);

// Reason why FFmpeg_Library_Vulkan() returned no device (FFmpeg libraries not available, no Vulkan device, or CPU implementations only), for messages
std::string FFmpeg_Library_VulkanNoGPU();

// Last message of FFmpeg with the error level in the current thread, since the last call or FFmpeg_Library_LogClear(), empty if none
// Available when FFmpeg log is quiet (see FFmpeg_Library_Vulkan()), else FFmpeg shows its messages itself
void FFmpeg_Library_LogClear();
std::string FFmpeg_Library_LogError();

// Vulkan device explicitly requested and not available (e.g. no device with this index), known when the decoder which needs it creates it, (size_t)-1 if none
void FFmpeg_Library_SetVulkanMissing(size_t Device);
size_t FFmpeg_Library_VulkanMissing();

// Vulkan device explicitly requested and available, but the FFmpeg decoder can not set up the hardware decoding with it (issue of the decoder, e.g. of the GPU or of its driver, not of the file)
// or does not support it with this stream (Unsupported, e.g. FFV1 version 0 or 1), FFmpeg_Library_VulkanMissing() is then also set
// FFmpeg_Library_VulkanSetupFailed() returns false if it is not the reason of FFmpeg_Library_VulkanMissing(), else sets Name (name of the device, maybe empty), IsGPU (false if it is a CPU implementation) and Unsupported
void FFmpeg_Library_SetVulkanSetupFailed(size_t Device, const std::string& Name, bool IsGPU, bool Unsupported);
bool FFmpeg_Library_VulkanSetupFailed(std::string& Name, bool& IsGPU, bool& Unsupported);

// FFmpeg decoder failed (issue of the decoder, not of the frame) to decode a frame that another decoder can not decode again (not a keyframe, or no other decoder for it), FFmpeg_Library_VulkanMissing() is then also set (the caller stops)
// FFmpeg_Library_DecodeFailed() returns false if it is not the reason of FFmpeg_Library_VulkanMissing(), else sets the values
struct ffmpeg_decode_failure
{
    bool                        Vulkan = true; // FFmpeg decoder with Vulkan, else FFmpeg decoder on CPU (the values of the device are not used)
    size_t                      Device = 0;
    std::string                 Name; // Name of the device, maybe empty
    bool                        IsGPU = true; // False if it is a CPU implementation
    size_t                      Decoders = 1; // Count of FFmpeg decoders with Vulkan used on this device
    size_t                      Frame = 0; // Index of the frame in its track
    bool                        ByInternal = true; // Decoder which decoded the frame again (FFmpeg_Library_AddDecoderDisabled()): our decoder, else the FFmpeg decoder on CPU
    std::string                 Error; // Message of FFmpeg about the failure, maybe empty
    enum class reason : unsigned char // For decoders_stats::Decoder_NotUsed
    {
        Frame,                  // Failed to decode its first frame
        Setup,                  // Hardware decoding can not be set up on the device
        Unsupported,            // Hardware decoding is not supported for this stream
        Device,                 // Vulkan device not available (no decoder at all if Decoders is 0: the detection of the devices failed)
    };
    reason                      Reason = reason::Frame;
    bool                        Other = false; // Another FFmpeg decoder with Vulkan is used on this device
};
void FFmpeg_Library_SetDecodeFailed(const ffmpeg_decode_failure& Failure);
bool FFmpeg_Library_DecodeFailed(ffmpeg_decode_failure& Failure);
std::string FFmpeg_Library_DecoderName(const ffmpeg_decode_failure& Failure); // e.g. "the FFmpeg ffv1_vulkan decoder on <device>" ("the second..." if Other), for messages

// FFmpeg decoders which failed (issue of the decoder) to decode a keyframe, decoded again by another decoder, these FFmpeg decoders are not used for next frames
// FFmpeg_Library_DecodersDisabled() returns them and forgets them
void FFmpeg_Library_AddDecoderDisabled(const ffmpeg_decode_failure& Failure);
std::vector<ffmpeg_decode_failure> FFmpeg_Library_DecodersDisabled();

// Vulkan issues forgotten, before a new decoding of the same content (e.g. with less FFmpeg decoders with Vulkan after a failure)
void FFmpeg_Library_ResetVulkanIssues();

// Name of the Vulkan device used by default by FFmpeg (detected if not already done, the device is then kept for the decoder), empty if not available
// IsGPU: set to true if the device is a GPU, false if it is a CPU implementation (e.g. lavapipe) or if not available
std::string FFmpeg_Library_VulkanName(bool* IsGPU = nullptr);

//---------------------------------------------------------------------------
#endif
