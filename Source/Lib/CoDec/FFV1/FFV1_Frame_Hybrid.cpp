/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include "Lib/CoDec/FFV1/FFV1_Frame_Hybrid.h"
#ifdef RAWCOOKED_FFMPEG
#include "Lib/CoDec/FFV1/FFV1_Frame.h"
#include "Lib/CoDec/FFV1/FFV1_Frame_FFmpeg.h"
#include "Lib/CoDec/FFmpeg_Functions.h"
#include "Lib/CoDec/FFmpeg_Library.h"
#include "Lib/CoDec/Wrapper.h"
#include "Lib/Utils/RawFrame/RawFrame.h"
#include "Lib/Utils/Trace/Trace.h"
#include "ThreadPool.h"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <pthread.h>
#endif
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
extern const state_transitions_struct default_state_transitions;

//---------------------------------------------------------------------------
// Decoders, the last available one is preferred for a keyframe
enum decoder_index : size_t
{
    Decoder_Ours = decoders_stats::Ours,
    Decoder_FFmpeg = decoders_stats::FFmpeg,
    Decoder_Vulkan = decoders_stats::Vulkan, // FFmpeg decoders with Vulkan hardware decoding, up to 8 (e.g. 2 decoders on each of 4 GPUs)
    Decoder_Max = Decoder_Vulkan + 8
};

//---------------------------------------------------------------------------
// Decoder in the stats
static size_t Stats_Index(size_t i)
{
    return i > Decoder_Vulkan ? Decoder_Vulkan : i;
}

//---------------------------------------------------------------------------
// Names of the threads, stages, counters and events of each decoder, for the trace
// Stages and events of FFmpeg decoders with Vulkan have the same names (counted together), threads and counters have their own names
#define VULKAN_NAMES(_NUMBER) { "Vulkan " _NUMBER "decoder", "Vulkan " _NUMBER "pool", "Vulkan decode", "Vulkan warm-up", "Vulkan " _NUMBER "transfer", "Vulkan transfer", "Vulkan " _NUMBER "transfer queue", "Vulkan " _NUMBER "duration (ms)", "To Vulkan" }
struct decoder_names
{
    const char*                 Thread;
    const char*                 Pool;
    const char*                 Decode;
    const char*                 WarmUp;
    const char*                 Transfer_Thread;
    const char*                 Transfer;
    const char*                 Queue;
    const char*                 Duration;
    const char*                 To;
};
static const decoder_names Names[Decoder_Max] =
{
    { "Ours decoder",     "Ours slices",   nullptr,         nullptr,          nullptr,             nullptr,           nullptr,                   "Ours duration (ms)",     "To ours"   },
    { "FFmpeg decoder",   "FFmpeg pool",   "FFmpeg decode", "FFmpeg warm-up", "FFmpeg transfer",   "FFmpeg transfer", "FFmpeg transfer queue",   "FFmpeg duration (ms)",   "To FFmpeg" },
    VULKAN_NAMES(""), VULKAN_NAMES("2 "), VULKAN_NAMES("3 "), VULKAN_NAMES("4 "), VULKAN_NAMES("5 "), VULKAN_NAMES("6 "), VULKAN_NAMES("7 "), VULKAN_NAMES("8 "),
};
#undef VULKAN_NAMES

//---------------------------------------------------------------------------
// Lower priority for the threads of our decoder, so the threads feeding FFmpeg decoders and the output threads are not delayed by our decoder
static void LowPriority()
{
    trace::ThreadName(Names[Decoder_Ours].Pool);
    #if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    #elif defined(__linux__)
        setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    #elif defined(__APPLE__)
        pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    #endif
}

//---------------------------------------------------------------------------
// Start of the threads of the pool of each decoder
template<size_t i>
static void Pool_Start()
{
    trace::ThreadName(Names[i].Pool);
}
static void (* const Pool_Starts[Decoder_Max])() = { LowPriority, Pool_Start<Decoder_FFmpeg>, Pool_Start<Decoder_Vulkan>, Pool_Start<Decoder_Vulkan + 1>, Pool_Start<Decoder_Vulkan + 2>, Pool_Start<Decoder_Vulkan + 3>,
                                                      Pool_Start<Decoder_Vulkan + 4>, Pool_Start<Decoder_Vulkan + 5>, Pool_Start<Decoder_Vulkan + 6>, Pool_Start<Decoder_Vulkan + 7> };

//---------------------------------------------------------------------------
// An FFmpeg decoder with Vulkan which failed to decode a frame can be released, else it is kept until the end of the program
// (before libavcodec 63.8, e.g. FFmpeg 9.0, the release of a frame whose hardware decoding setup failed partway crashes, at the next frame or when the decoder is released,
// and a frame which is not a keyframe crashes after an invalid frame, such frames are not decoded)
static bool Vulkan_FailureIsSafe()
{
    return ffmpeg::avcodec_version() >= ((63 << 16) | (8 << 8));
}

//---------------------------------------------------------------------------
struct hybrid_job
{
    AVBufferRef*                Packet = nullptr; // Frame data with FFmpeg padding, shared with FFmpeg decoders
    size_t                      Packet_Size = 0;
    raw_frame*                  Frame = nullptr; // Decoded frame
    raw_frame_ready*            FrameReady = nullptr;
    void*                       Opaque = nullptr;
    bool                        Error = false;
    bool                        WarmUp = false; // Not output, for the initialization of an FFmpeg decoder
    bool                        First = false; // First frame for an FFmpeg decoder, decoded by the fallback decoder if this decoder fails
    bool                        Backup = false; // Keyframe for an FFmpeg decoder, decoded by the fallback decoder (our decoder, or the FFmpeg decoder on CPU for an FFmpeg decoder with Vulkan) if this decoder fails (issue of the decoder)
    size_t                      Backup_Of = (size_t)-1; // FFmpeg decoder which failed to decode this keyframe, decoded by the fallback decoder
    std::string                 Backup_Error; // Message of FFmpeg about this failure
};

//---------------------------------------------------------------------------
struct ffv1_frame_hybrid_private
{
    // Decoders, each one in its own thread with its own thread pool (our decoder: low priority, FFmpeg decoders: transfer to raw frames, else their tasks would wait for the many tasks of our decoder)
    bool                        Used[Decoder_Max] = {};
    size_t                      Fallback = Decoder_Max; // First used decoder (our decoder if used), decodes the first frames that other decoders fail to decode
    ThreadPool*                 Pools[Decoder_Max] = {};
    ffv1_frame*                 Ours = nullptr;
    ffv1_frame_ffmpeg*          FFmpeg[Decoder_Max] = {}; // FFmpeg decoders, each one created in its thread (long initialization)
    uint32_t                    Width = 0;
    uint32_t                    Height = 0;
    std::vector<uint8_t>        Extradata;
    std::thread                 Threads[Decoder_Max];
    std::thread                 Transfer_Threads[Decoder_Max]; // Frames decoded by FFmpeg decoders to raw frames
    hybrid_job*                 Next[Decoder_Max] = {}; // Job to decode
    bool                        Busy[Decoder_Max] = {}; // Stays busy if the decoder is not used
    bool                        Working[Decoder_Max] = {}; // Decoding a frame
    bool                        Pending[Decoder_Max] = {}; // Decoder other than the fallback decoder without frame yet, its first frame is a warm-up or a first frame
    bool                        Disabled[Decoder_Max] = {}; // Decoder can not decode the stream
    bool                        Failed[Decoder_Max] = {}; // FFmpeg decoder with Vulkan failed to decode a frame, not used for next frames and maybe not released (see Vulkan_FailureIsSafe())
    bool                        Backup_Waiting[Decoder_Max] = {}; // FFmpeg decoder with Vulkan failed to decode a keyframe, busy until our decoder decodes it: not used for next frames if our decoder decodes it (issue of the FFmpeg decoder), else used again (issue of the frame)
    double                      Duration[Decoder_Max] = {}; // Average duration of the decoding of a frame, in seconds
    bool                        Ending = false; // No more frames
    size_t                      Last = Decoder_Max; // Decoder of the previous frame
    size_t                      Skip_Decoder = Decoder_Max; // Decoder which decoded an invalid frame, next frames which are not keyframes for this decoder are not decoded
    bool                        Intra = false; // All frames are keyframes
    bool                        SliceCrc = false; // Slices with a CRC, checked by us for frames decoded by FFmpeg decoders (FFmpeg conceals a slice with a wrong CRC, without error)
    std::deque<hybrid_job*>     Redo; // First frames and keyframes for FFmpeg decoders which failed, to be decoded by the fallback decoder
    size_t                      Redo_Pending = 0; // Count of these frames not decoded by FFmpeg decoders, the fallback decoder may have to decode them

    unsigned                    Pool_Count = 0; // Count of threads of the pool of each FFmpeg decoder, created with the decoder

    // FFmpeg decoders with Vulkan: the first one on a device creates the device, the other one uses the same device (frames decoded in parallel by the GPU, the GPU would switch between devices) after the first one decoded a frame
    // (initializations on the same device at the same time may lose the device, seen with NVIDIA RTX 3050 on Windows)
    bool                        Vulkan_Used = false;
    size_t                      Vulkan_Device[Decoder_Max] = {}; // Index of the Vulkan device
    size_t                      Vulkan_First[Decoder_Max] = {}; // First FFmpeg decoder with Vulkan on the same device, itself if it is the first one
    bool                        Vulkan_BigGPU[Decoder_Max] = {}; // Used only if the device is a big GPU
    bool                        Vulkan_Required[Decoder_Max] = {}; // The device must be available
    bool                        Vulkan_Waiting[Decoder_Max] = {}; // Not available until the first decoder on the same device decoded a frame
    bool                        Vulkan_Useful[Decoder_Max] = {}; // Available after the first decoder on the same device decoded a frame
    std::string                 Vulkan_Name[Decoder_Max]; // Name of the device, for the first decoder on the device
    bool                        Vulkan_IsGPU[Decoder_Max] = {}; // Device is a GPU (not a CPU implementation), for the first decoder on the device
    bool                        Vulkan_Announced[Decoder_Max] = {}; // Device announced as selected after the first frame decoded with it (not if the decoder can not use it), by the transfer thread
    bool                        Vulkan_Decoded[Decoder_Max] = {}; // A frame was decoded with the device, for the first decoder on the device, else the device is kept instead of being released (see FFmpeg_Library_VulkanKeep())
    bool                        Vulkan_NoDevice[Decoder_Max] = {}; // The device could not be created
    std::string                 Vulkan_NoDevice_Error[Decoder_Max]; // Message of FFmpeg about it

    // Jobs
    std::deque<hybrid_job*>     Transfer_Jobs[Decoder_Max]; // Decoded by FFmpeg decoders, in decoding order
    std::vector<hybrid_job*>    Jobs_Free; // For reuse

    // Synchronization
    bool                        Stop = false;
    std::mutex                  Mutex;
    std::condition_variable     Condition;

    // Keyframe detection
    rangecoder                  E;

    ffv1_frame_hybrid_private(ThreadPool* Pool, bool UseOurDecoder, bool UseFFmpegDecoder, const std::vector<ffv1_frame_hybrid_vulkan>& VulkanDecoders)
    {
        Used[Decoder_Ours] = UseOurDecoder;
        Used[Decoder_FFmpeg] = UseFFmpegDecoder;
        for (size_t i = Decoder_Vulkan; i < Decoder_Max && i - Decoder_Vulkan < VulkanDecoders.size(); i++)
        {
            Used[i] = true;
            Vulkan_Used = true;
            Vulkan_Device[i] = VulkanDecoders[i - Decoder_Vulkan].Device;
            Vulkan_BigGPU[i] = VulkanDecoders[i - Decoder_Vulkan].BigGPU;
            Vulkan_Required[i] = VulkanDecoders[i - Decoder_Vulkan].Required;
            Vulkan_First[i] = i;
            for (size_t j = Decoder_Vulkan; j < i; j++)
                if (Vulkan_Device[j] == Vulkan_Device[i])
                {
                    Vulkan_First[i] = Vulkan_First[j];
                    Vulkan_Waiting[i] = true;
                    break;
                }
        }
        auto Count = std::thread::hardware_concurrency();
        if (!Count)
            Count = 4;
        for (size_t i = 0; i < Decoder_Max; i++)
        {
            if (!Used[i] || Vulkan_Waiting[i])
            {
                Busy[i] = true;
                continue;
            }
            if (Fallback == Decoder_Max)
                Fallback = i;
            else
                Pending[i] = true;
        }
        if (Pool)
        {
            Pool_Count = Count;
            if (UseOurDecoder)
            {
                Pools[Decoder_Ours] = new ThreadPool(Count, Pool_Starts[Decoder_Ours]);
                Pools[Decoder_Ours]->init();
            }
        }
        if (UseOurDecoder)
            Ours = new ffv1_frame(Pools[Decoder_Ours]);
        Last = Fallback;
        E.AssignStateTransitions(default_state_transitions);
    }

    ~ffv1_frame_hybrid_private()
    {
        for (size_t i = 0; i < Decoder_Max; i++)
            if (!Failed[i] || Vulkan_FailureIsSafe())
            {
                Vulkan_Keep(i);
                delete FFmpeg[i];
            }
        delete Ours;
        for (auto Pool : Pools)
            if (Pool)
            {
                Pool->shutdown();
                delete Pool;
            }
    }

    ffv1_frame_ffmpeg* Decoder_New(size_t i);
    void Vulkan_Keep(size_t i);
    size_t Vulkan_Decoders(size_t i);
    ffmpeg_decode_failure Decoder_Failure(size_t i, const hybrid_job* Job, const std::string& Error);
    void Decoder_NotUsed(size_t i, const hybrid_job* Job, const std::string& Error);
    void Backup_End(hybrid_job* Job, bool Error);
    void Run(size_t i);
    void Transfer(size_t i);
    hybrid_job* Job_New();
    void Job_Free(hybrid_job* Job);
};

//---------------------------------------------------------------------------
// FFmpeg decoder, in the thread of the decoder
ffv1_frame_ffmpeg* ffv1_frame_hybrid_private::Decoder_New(size_t i)
{
    if (Pool_Count)
    {
        Pools[i] = new ThreadPool(Pool_Count, Pool_Starts[i]);
        Pools[i]->init();
    }
    if (i < Decoder_Vulkan)
        return new ffv1_frame_ffmpeg(Pools[i], false);

    // Vulkan device, of the first decoder on this device if any
    AVBufferRef* Device = nullptr;
    auto First = Vulkan_First[i];
    if (First != i)
    {
        std::lock_guard<std::mutex> Lock(Mutex); // The first decoder is released after the end of its frames
        if (FFmpeg[First])
            Device = FFmpeg[First]->VulkanDevice();
    }
    if (!Device)
    {
        FFmpeg_Library_LogClear();
        Device = FFmpeg_Library_VulkanDevice(Vulkan_Device[i]);
        if (!Device)
        {
            Vulkan_NoDevice[i] = true;
            Vulkan_NoDevice_Error[i] = FFmpeg_Library_LogError();
        }
    }
    if (!Device && Vulkan_Required[i])
        FFmpeg_Library_SetVulkanMissing(Vulkan_Device[i]); // The caller stops
    auto Decoder = new ffv1_frame_ffmpeg(Pools[i], true, Device);

    // Device selected, the other decoder on this device is used only with a big GPU if requested (not faster with small GPUs, frames wait for the GPU instead of being decoded by our decoder at the end)
    // Device announced after the first frame decoded with it (by the transfer thread)
    if (First == i && Device)
    {
        uint32_t SMCount;
        Vulkan_IsGPU[i] = FFmpeg_Library_VulkanIsGPU(Device, &SMCount, &Vulkan_Name[i]);
        for (size_t j = i + 1; j < Decoder_Max; j++)
            if (Vulkan_First[j] == i)
                Vulkan_Useful[j] = !Vulkan_BigGPU[j] || (Vulkan_IsGPU[i] && SMCount >= 64);
    }

    ffmpeg::av_buffer_unref(&Device);
    return Decoder;
}

//---------------------------------------------------------------------------
// Vulkan device of an FFmpeg decoder kept instead of being released if no frame was decoded with it (e.g. setup failure), before the release of the decoder
// Mutex must be locked if the threads run
void ffv1_frame_hybrid_private::Vulkan_Keep(size_t i)
{
    if (i >= Decoder_Vulkan && FFmpeg[i] && !Vulkan_Decoded[Vulkan_First[i]])
        FFmpeg_Library_VulkanKeep(Vulkan_Device[i], FFmpeg[i]->VulkanDevice());
}

//---------------------------------------------------------------------------
// Count of FFmpeg decoders with Vulkan used on the device of the decoder, Mutex must be locked
size_t ffv1_frame_hybrid_private::Vulkan_Decoders(size_t i)
{
    size_t Count = 0;
    for (size_t j = Decoder_Vulkan; j < Decoder_Max; j++)
        if (Used[j] && Vulkan_First[j] == Vulkan_First[i] && (Vulkan_First[j] == j || Vulkan_Useful[j]))
            Count++;
    return Count;
}

//---------------------------------------------------------------------------
// Failure of an FFmpeg decoder to decode the frame of the job (Error: message of FFmpeg about it), Mutex must be locked
ffmpeg_decode_failure ffv1_frame_hybrid_private::Decoder_Failure(size_t i, const hybrid_job* Job, const std::string& Error)
{
    ffmpeg_decode_failure Failure;
    Failure.Vulkan = i >= Decoder_Vulkan;
    if (Failure.Vulkan)
    {
        Failure.Device = Vulkan_Device[i];
        Failure.Name = Vulkan_Name[Vulkan_First[i]];
        Failure.IsGPU = Vulkan_IsGPU[Vulkan_First[i]];
        Failure.Decoders = Vulkan_Decoders(i);
    }
    if (Job->Frame)
        Failure.Frame = Job->Frame->Index;
    Failure.ByInternal = Fallback == Decoder_Ours;
    Failure.Error = Error;
    return Failure;
}

//---------------------------------------------------------------------------
// FFmpeg decoder which is not explicitly requested can not decode its first frame, it is not used for the stream: the reason is given to the caller, Mutex must be locked
void ffv1_frame_hybrid_private::Decoder_NotUsed(size_t i, const hybrid_job* Job, const std::string& Error)
{
    if (!DecodersStats.Decoder_NotUsed)
        return;
    auto Failure = Decoder_Failure(i, Job, Error);
    if (Failure.Vulkan)
    {
        Failure.Other = Vulkan_First[i] != i;
        if (Vulkan_NoDevice[i])
        {
            Failure.Reason = ffmpeg_decode_failure::reason::Device;
            Failure.Error = Vulkan_NoDevice_Error[i];
        }
        else if (FFmpeg[i])
            switch (FFmpeg[i]->VulkanIssue())
            {
            case ffv1_frame_ffmpeg::vulkan_issue::Setup: Failure.Reason = ffmpeg_decode_failure::reason::Setup; break;
            case ffv1_frame_ffmpeg::vulkan_issue::Unsupported: Failure.Reason = ffmpeg_decode_failure::reason::Unsupported; break;
            default:;
            }
    }
    DecodersStats.Decoder_NotUsed(Failure);
}

//---------------------------------------------------------------------------
// End of the decoding by the fallback decoder of a keyframe an FFmpeg decoder failed to decode, Mutex must be locked
// Issue of the FFmpeg decoder if the fallback decoder decodes it, the FFmpeg decoder is then not used for next frames, else issue of the frame
void ffv1_frame_hybrid_private::Backup_End(hybrid_job* Job, bool Error)
{
    auto Failed_Decoder = Job->Backup_Of;
    if (Failed_Decoder == (size_t)-1)
        return;
    Job->Backup_Of = (size_t)-1;
    Backup_Waiting[Failed_Decoder] = false;
    if (Error)
    {
        Busy[Failed_Decoder] = false;
        return;
    }
    Disabled[Failed_Decoder] = true; // Stays busy
    if (Failed_Decoder >= Decoder_Vulkan)
        Failed[Failed_Decoder] = true;
    FFmpeg_Library_AddDecoderDisabled(Decoder_Failure(Failed_Decoder, Job, Job->Backup_Error));
}

//---------------------------------------------------------------------------
// Decoder thread
void ffv1_frame_hybrid_private::Run(size_t i)
{
    if (i == Decoder_Ours)
        LowPriority();
    trace::ThreadName(Names[i].Thread);

    std::unique_lock<std::mutex> Lock(Mutex);
    for (;;)
    {
        Condition.wait(Lock, [&] { return Next[i] || (i == Fallback && !Redo.empty()) || Stop || (i == Decoder_Ours && Ending && Ours && !Redo_Pending); });
        auto Job = Next[i];
        if (Job)
            Next[i] = nullptr;
        else if (i == Fallback && !Redo.empty())
        {
            Job = Redo.front();
            Redo.pop_front();
        }
        if (!Job)
        {
            if (Stop)
                return;

            // No more frames, our decoder is released during the output of last frames
            auto Ours_Old = Ours;
            auto Pool_Old = Pools[i];
            Ours = nullptr;
            Pools[i] = nullptr;
            Lock.unlock();
            delete Ours_Old;
            if (Pool_Old)
            {
                Pool_Old->shutdown();
                delete Pool_Old;
            }
            Lock.lock();
            continue;
        }
        Working[i] = true;
        Lock.unlock();

        auto Start = std::chrono::steady_clock::now();
        if (i == Decoder_Ours)
        {
            // Decoding of the end of the frame during the decoding of the next frame, the job is released at the end of its decoding
            Ours->RawFrame = Job->Frame;
            Ours->Process(Job->Packet->data, Job->Packet_Size, [this, Job, Start](bool Error)
            {
                ffmpeg::av_buffer_unref(&Job->Packet);
                Job->FrameReady->Ready(Job->Opaque, Error);
                DecodersStats.Frames[decoders_stats::Ours]++;
                auto Job_Duration = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
                std::lock_guard<std::mutex> Lock_(Mutex);
                Duration[Decoder_Ours] = Duration[Decoder_Ours] ? (Duration[Decoder_Ours] * 3 + Job_Duration) / 4 : Job_Duration;
                trace::Counter(Names[Decoder_Ours].Duration, (int64_t)(Duration[Decoder_Ours] * 1000));
                Backup_End(Job, Error);
                Job_Free(Job);
                Condition.notify_all();
            });

            Lock.lock();
            Working[i] = false;
            Busy[i] = !Redo.empty(); // Fallback decoder is not available for a new frame until the first frames for FFmpeg decoders which failed are decoded
            Condition.notify_all();
            continue;
        }

        // FFmpeg decoder
        auto& Decoder = FFmpeg[i];
        bool Error;
        bool Missing; // Vulkan device requested and not available, the frame is not decoded again and the caller stops
        bool Redo_; // First frame for this FFmpeg decoder, it can not decode the stream, the frame is decoded by the fallback decoder
        auto Crc_Error = false; // A slice has a wrong CRC (issue of the frame, not of the decoder)
        bool Invalid; // Issue of the frame (invalid content, or wrong slice CRC), not of the decoder: the frame is reported and this decoder decodes next frames
        bool Backup; // Keyframe this FFmpeg decoder failed to decode (issue of the decoder), the frame is decoded by the fallback decoder and this decoder is not used for next frames if the fallback decoder decodes it
        std::string Error_Text; // Message of FFmpeg about the failure, if its log is quiet
        {
            TRACE_SCOPE(Job->WarmUp ? Names[i].WarmUp : Names[i].Decode, Job->Frame ? Job->Frame->Index : (size_t)-1);
            if (!Decoder)
            {
                Decoder = Decoder_New(i);
                Decoder->SetWidth(Width);
                Decoder->SetHeight(Height);
                if (!Extradata.empty())
                    Decoder->OutOfBand(Extradata.data(), Extradata.size());
            }
            Decoder->RawFrame_Index = Job->Frame ? Job->Frame->Index : (size_t)-1;
            FFmpeg_Library_LogClear();
            Error = Decoder->Decode(Job->Packet, Job->Packet_Size);
            if (Error)
                Error_Text = FFmpeg_Library_LogError();
            if (Error && Vulkan_Required[i])
            {
                // Explicitly requested, the caller stops if hardware decoding with Vulkan is not possible (issue of the decoder, not of the frame), else our decoder decodes the frames
                auto Issue = Decoder->VulkanIssue();
                if (Issue != ffv1_frame_ffmpeg::vulkan_issue::None)
                    FFmpeg_Library_SetVulkanSetupFailed(Vulkan_Device[i], Vulkan_Name[Vulkan_First[i]], Vulkan_IsGPU[Vulkan_First[i]], Issue == ffv1_frame_ffmpeg::vulkan_issue::Unsupported);
            }
            if (SliceCrc && !Job->WarmUp)
                Crc_Error = ffv1_frame::SliceCrc_Error(Job->Packet->data, Job->Packet_Size, Pools[i]); // Checked by us, FFmpeg conceals a slice with a wrong CRC (decoded frame without error)
            Missing = Error && FFmpeg_Library_VulkanMissing() != (size_t)-1;
            Redo_ = Job->First && Error && !Missing && !Vulkan_Required[i] && !Crc_Error; // An explicitly requested decoder decodes the frame, a frame it can not decode has an issue (unless another decoder can decode it again)
            Invalid = (Error || Crc_Error) && !Missing && !Redo_ && !Job->WarmUp && (Crc_Error || Decoder->InvalidData());
            Backup = Error && !Missing && !Redo_ && !Invalid && Job->Backup;
            if (Job->WarmUp || Redo_ || Backup)
                Decoder->Discard(); // Not output
            if (!Redo_ && !Backup)
                ffmpeg::av_buffer_unref(&Job->Packet); // FFmpeg has its own reference if needed, else the packet is kept for the fallback decoder
        }
        auto Job_Duration = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();

        Lock.lock();
        Working[i] = false;
        if (Job->First || Job->Backup)
            Redo_Pending--;
        if (Error && !Backup && !Invalid && i >= Decoder_Vulkan)
            Failed[i] = true; // Not used for next frames (also if it is a warm-up or a first frame)
        if (Invalid && !Intra)
            Skip_Decoder = i; // Next frames which are not keyframes depend on this frame, they are not decoded (no decoder can decode them, and this decoder may crash with them)
        if (Error && !Missing && !Redo_ && !Backup && !Invalid && !Job->WarmUp)
        {
            // Issue of the decoder with a frame which can not be decoded again by another decoder (not a keyframe, or no fallback decoder for it), the caller stops (e.g. the check is done again with less FFmpeg decoders with Vulkan)
            FFmpeg_Library_SetDecodeFailed(Decoder_Failure(i, Job, Error_Text));
            Missing = true;
        }
        Backup_End(Job, Error || Crc_Error); // If this decoder is the fallback decoder of an FFmpeg decoder with Vulkan which failed to decode this frame
        if (!Job->WarmUp && !Job->First)
        {
            Duration[i] = Duration[i] ? (Duration[i] * 3 + Job_Duration) / 4 : Job_Duration; // Duration of the first frame includes the initialization
            trace::Counter(Names[i].Duration, (int64_t)(Duration[i] * 1000));
        }
        if (i >= Decoder_Vulkan && !Error)
            Vulkan_Decoded[Vulkan_First[i]] = true;
        if (i >= Decoder_Vulkan && Vulkan_First[i] == i && !Error)
            for (size_t j = i + 1; j < Decoder_Max; j++)
                if (Vulkan_Waiting[j] && Vulkan_First[j] == i)
                {
                    // First FFmpeg decoder with Vulkan on this device initialized, the other one can initialize
                    Vulkan_Waiting[j] = false;
                    if (Vulkan_Useful[j])
                    {
                        Busy[j] = false;
                        Pending[j] = true;
                    }
                    else
                        Disabled[j] = true; // Stays busy
                }
        if (Redo_ || Backup)
        {
            // FFmpeg decoder can not decode the stream or failed to decode a keyframe, the frame is decoded by the fallback decoder
            if (Backup)
            {
                // FFmpeg decoder stays busy until the fallback decoder decodes the frame (then not used for next frames if the fallback decoder decodes it)
                Job->Backup_Of = i;
                Job->Backup_Error = Error_Text;
                Backup_Waiting[i] = true;
            }
            else
            {
                Disabled[i] = true; // FFmpeg decoder stays busy
                Decoder_NotUsed(i, Job, Error_Text);
            }
            Job->First = false;
            Job->Backup = false;
            Redo.push_back(Job);
            Busy[Fallback] = true;
            if (Last == i)
                Last = Fallback; // Next frames which are not keyframes need the decoding states of this frame
        }
        else if (Job->WarmUp)
        {
            if (Error)
            {
                Disabled[i] = true; // FFmpeg decoder stays busy
                if (!Missing)
                    Decoder_NotUsed(i, Job, Error_Text);
            }
            else
                Busy[i] = false;
            Job_Free(Job);
        }
        else
        {
            Job->Error = Error || Crc_Error;
            Transfer_Jobs[i].push_back(Job);
            trace::Counter(Names[i].Queue, (int64_t)Transfer_Jobs[i].size());
            if (Missing)
                Disabled[i] = true; // FFmpeg decoder stays busy
            Busy[i] = Missing || (i == Fallback && !Redo.empty()); // Fallback decoder is not available for a new frame until the first frames for other FFmpeg decoders which failed are decoded
        }
        Condition.notify_all();
    }
}

//---------------------------------------------------------------------------
// Transfer thread, frames decoded by an FFmpeg decoder to raw frames
void ffv1_frame_hybrid_private::Transfer(size_t i)
{
    trace::ThreadName(Names[i].Transfer_Thread);
    auto& Jobs = Transfer_Jobs[i];
    std::unique_lock<std::mutex> Lock(Mutex);
    for (;;)
    {
        Condition.wait(Lock, [&] { return !Jobs.empty() || Stop || (Ending && !Next[i] && !Working[i] && !Backup_Waiting[i] && (i != Fallback || (Redo.empty() && !Redo_Pending)) && FFmpeg[i]); });
        if (Jobs.empty())
        {
            if (Stop)
                return;

            // No more frames, FFmpeg decoder is released during the output of last frames
            auto Decoder_Old = Failed[i] && !Vulkan_FailureIsSafe() ? nullptr : FFmpeg[i];
            if (Decoder_Old)
                Vulkan_Keep(i);
            auto Pool_Old = Pools[i];
            FFmpeg[i] = nullptr;
            Pools[i] = nullptr;
            Lock.unlock();
            delete Decoder_Old;
            if (Pool_Old)
            {
                Pool_Old->shutdown();
                delete Pool_Old;
            }
            Lock.lock();
            continue;
        }
        auto Job = Jobs.front();
        Jobs.pop_front();
        trace::Counter(Names[i].Queue, (int64_t)Jobs.size());
        auto Decoder = FFmpeg[i];
        Lock.unlock();

        Decoder->RawFrame = Job->Frame;
        TRACE_SCOPE(Names[i].Transfer, Job->Frame->Index);
        auto Error = Decoder->Output() || Job->Error;
        if (!Error && i >= Decoder_Vulkan && Vulkan_First[i] == i && !Vulkan_Announced[i])
        {
            // Device announced after the first frame decoded with it (not if the decoder can not use it)
            Vulkan_Announced[i] = true;
            if (DecodersStats.Vulkan_Selected)
                DecodersStats.Vulkan_Selected(Vulkan_Device[i], Vulkan_Name[i], Vulkan_IsGPU[i]);
        }
        Job->FrameReady->Ready(Job->Opaque, Error);
        DecodersStats.Frames[Stats_Index(i)]++;

        Lock.lock();
        Job_Free(Job);
    }
}

//---------------------------------------------------------------------------
hybrid_job* ffv1_frame_hybrid_private::Job_New()
{
    std::lock_guard<std::mutex> Lock(Mutex);
    if (Jobs_Free.empty())
        return new hybrid_job;
    auto Job = Jobs_Free.back();
    Jobs_Free.pop_back();
    return Job;
}

//---------------------------------------------------------------------------
// Mutex must be locked
void ffv1_frame_hybrid_private::Job_Free(hybrid_job* Job)
{
    Job->Frame = nullptr;
    Job->FrameReady = nullptr;
    Job->Opaque = nullptr;
    Job->Error = false;
    Job->WarmUp = false;
    Job->First = false;
    Job->Backup = false;
    Job->Backup_Of = (size_t)-1;
    Job->Backup_Error.clear();
    Jobs_Free.push_back(Job);
}

//---------------------------------------------------------------------------
static void Packet_Release(void* Holder, uint8_t*)
{
    ((data_holder*)Holder)->Release();
}

//---------------------------------------------------------------------------
// Frame data kept as long as the decoders need it, with FFmpeg padding, in allocated memory if Vulkan imports it in GPU memory space
static AVBufferRef* Packet_New(size_t Buffer_Size, data_holder* Holder, bool Allocated)
{
    auto Data = Holder->Hold(Allocated);
    auto Packet = ffmpeg::av_buffer_create(const_cast<uint8_t*>(Data), Buffer_Size + AV_INPUT_BUFFER_PADDING_SIZE, Packet_Release, Holder, AV_BUFFER_FLAG_READONLY);
    if (!Packet)
        Holder->Release();
    return Packet;
}

//***************************************************************************
// Constructor/Destructor
//***************************************************************************

//---------------------------------------------------------------------------
ffv1_frame_hybrid::ffv1_frame_hybrid(ThreadPool* Pool, bool UseOurDecoder, bool UseFFmpegDecoder, const std::vector<ffv1_frame_hybrid_vulkan>& VulkanDecoders) :
    RawFrame(nullptr),
    FrameReady(nullptr),
    Remaining((size_t)-1),
    P(new ffv1_frame_hybrid_private(Pool, UseOurDecoder, UseFFmpegDecoder, VulkanDecoders))
{
    for (size_t i = 0; i < Decoder_Max; i++)
        if (P->Used[i])
        {
            P->Threads[i] = std::thread(&ffv1_frame_hybrid_private::Run, P, i);
            if (i != Decoder_Ours)
                P->Transfer_Threads[i] = std::thread(&ffv1_frame_hybrid_private::Transfer, P, i);
        }
}

//---------------------------------------------------------------------------
ffv1_frame_hybrid::~ffv1_frame_hybrid()
{
    // End of threads, after the end of their current job (the caller waited for the decoded frames)
    {
        std::lock_guard<std::mutex> Lock(P->Mutex);
        P->Stop = true;
    }
    P->Condition.notify_all();
    for (auto Threads : { P->Threads, P->Transfer_Threads })
        for (size_t i = 0; i < Decoder_Max; i++)
            if (Threads[i].joinable())
                Threads[i].join();

    for (auto Job : P->Jobs_Free)
        delete Job;
    delete P;
}

//***************************************************************************
// External metadata
//***************************************************************************

//---------------------------------------------------------------------------
void ffv1_frame_hybrid::SetWidth(uint32_t width)
{
    if (P->Ours)
        P->Ours->SetWidth(width);
    P->Width = width;
}

//---------------------------------------------------------------------------
void ffv1_frame_hybrid::SetHeight(uint32_t height)
{
    if (P->Ours)
        P->Ours->SetHeight(height);
    P->Height = height;
}

//***************************************************************************
// Actions
//***************************************************************************

//---------------------------------------------------------------------------
bool ffv1_frame_hybrid::OutOfBand(const uint8_t* Buffer, size_t Buffer_Size)
{
    auto Result = false;
    if (P->Ours)
    {
        P->Ours->RawFrame = RawFrame;
        Result = P->Ours->OutOfBand(Buffer, Buffer_Size);
        P->Intra = P->Ours->Intra();
        P->SliceCrc = P->Ours->SliceCrc();
    }
    else
    {
        // Parsing by our decoder (not used for decoding), for knowing if all frames are keyframes and if slices have a CRC
        ffv1_frame Parser(nullptr);
        Parser.OutOfBand(Buffer, Buffer_Size);
        P->Intra = Parser.Intra();
        P->SliceCrc = Parser.SliceCrc();
    }
    P->Extradata.assign(Buffer, Buffer + Buffer_Size);
    return Result;
}

//---------------------------------------------------------------------------
size_t ffv1_frame_hybrid::Padding()
{
    return ffv1_frame_ffmpeg::Padding();
}

//---------------------------------------------------------------------------
void ffv1_frame_hybrid::Decode(const uint8_t* Buffer, size_t Buffer_Size, data_holder* Holder, raw_frame* Frame, void* Opaque)
{
    // A keyframe can be decoded by any decoder, other frames need the decoding states of the previous frame
    P->E.AssignBuffer(Buffer, Buffer_Size);
    uint8_t State = states_default;
    auto KeyFrame = P->E.b(State);

    // Job, with the frame data
    auto Packet = Packet_New(Buffer_Size, Holder, P->Vulkan_Used);
    if (!Packet)
    {
        FrameReady->Ready(Opaque, true);
        return;
    }
    auto Job = P->Job_New();
    Job->Packet = Packet;
    Job->Packet_Size = Buffer_Size;
    Job->Frame = Frame;
    Job->FrameReady = FrameReady;
    Job->Opaque = Opaque;

    // First frame for each FFmpeg decoder other than the fallback decoder, if all frames are keyframes: a keyframe decoded by this FFmpeg decoder during its initialization (long) while other decoders decode next frames,
    // else (the fallback decoder may have to decode this frame before next frames) first keyframe decoded by the fallback decoder and also by these FFmpeg decoders for their initialization without delaying the output
    hybrid_job* WarmUp_Jobs[Decoder_Max] = {};
    auto WarmUp = false;
    if (KeyFrame && !P->Intra)
        for (size_t i = 0; i < Decoder_Max; i++)
            if (P->Pending[i])
            {
                P->Pending[i] = false;
                if (auto WarmUp_Packet = ffmpeg::av_buffer_ref(Packet))
                {
                    auto WarmUp_Job = P->Job_New();
                    WarmUp_Job->Packet = WarmUp_Packet;
                    WarmUp_Job->Packet_Size = Buffer_Size;
                    WarmUp_Job->WarmUp = true;
                    WarmUp_Jobs[i] = WarmUp_Job;
                    WarmUp = true;
                }
            }

    // At the end of the stream, a decoder is not used if another decoder would decode this frame and the next frames before this decoder decodes this frame
    auto Remaining_ = Remaining;
    auto Allowed = [&](size_t i)
    {
        if (Remaining_ == (size_t)-1 || !P->Duration[i])
            return true;
        for (size_t j = 0; j < Decoder_Max; j++)
            if (j != i && !P->Disabled[j] && P->Duration[j] && P->Duration[i] >= (Remaining_ + 2) * P->Duration[j]) // Other decoder: end of the current frame, this frame, next frames
                return false;
        return true;
    };

    // Decoder of the previous frame if it is not a keyframe, fallback decoder if FFmpeg decoders warm up, else first available decoder (Vulkan decoder first, then FFmpeg decoder, then our decoder)
    std::unique_lock<std::mutex> Lock(P->Mutex);
    TRACE_SCOPE("Wait decoder", Frame->Index);
    size_t i = Decoder_Max;
    P->Condition.wait(Lock, [&]
    {
        if (FFmpeg_Library_VulkanMissing() != (size_t)-1)
        {
            i = Decoder_Max; // Vulkan device requested and not available, the caller stops
            return true;
        }
        if (WarmUp)
        {
            for (size_t j = 0; j < Decoder_Max; j++)
                if (WarmUp_Jobs[j] && P->Busy[j])
                    return false;
            i = P->Fallback;
        }
        else if (!KeyFrame)
        {
            i = P->Last;
            if (i == P->Skip_Decoder)
            {
                i = Decoder_Max; // Previous frame is invalid, this frame depends on it
                return true;
            }
        }
        else
        {
            for (size_t j = Decoder_Max; j-- > 0;)
                if (!P->Busy[j] && Allowed(j))
                {
                    i = j;
                    return true;
                }
            return false;
        }
        return !P->Busy[i];
    });
    if (i == Decoder_Max)
    {
        // Frame not decoded (an issue of the decoder or of the previous frame)
        for (auto WarmUp_Job : WarmUp_Jobs)
            if (WarmUp_Job)
            {
                ffmpeg::av_buffer_unref(&WarmUp_Job->Packet);
                P->Job_Free(WarmUp_Job);
            }
        ffmpeg::av_buffer_unref(&Job->Packet);
        P->Job_Free(Job);
        Lock.unlock();
        FrameReady->Ready(Opaque, true);
        return;
    }
    if (P->Pending[i])
    {
        // First frame for this FFmpeg decoder (all frames are keyframes)
        P->Pending[i] = false;
        Job->First = true;
    }
    if (KeyFrame && i == P->Skip_Decoder)
        P->Skip_Decoder = Decoder_Max; // Next frames depend on this keyframe
    Job->Backup = KeyFrame && i != Decoder_Ours && P->Fallback < i && P->Fallback < Decoder_Vulkan; // The fallback decoder (our decoder, or the FFmpeg decoder on CPU for an FFmpeg decoder with Vulkan) decodes it if this FFmpeg decoder fails
    if (Job->First || Job->Backup)
        P->Redo_Pending++;
    for (size_t j = 0; j < Decoder_Max; j++)
        if (WarmUp_Jobs[j])
        {
            P->Busy[j] = true;
            P->Next[j] = WarmUp_Jobs[j];
        }
    P->Busy[i] = true;
    P->Next[i] = Job;
    P->Last = i;
    trace::Instant(Names[i].To, Frame->Index);
    P->Condition.notify_all();
}

//---------------------------------------------------------------------------
size_t ffv1_frame_hybrid::Depth()
{
    return 8; // Several frames from the faster decoders during the decoding of a frame by the slower decoder
}

//---------------------------------------------------------------------------
void ffv1_frame_hybrid::End()
{
    {
        std::lock_guard<std::mutex> Lock(P->Mutex);
        P->Ending = true;
    }
    P->Condition.notify_all();
}

#endif //RAWCOOKED_FFMPEG
