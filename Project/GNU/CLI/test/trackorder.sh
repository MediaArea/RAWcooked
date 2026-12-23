#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

# Order of the tracks: the video tracks first then the audio tracks, each group in the order of the names of the files

if ! command -v ffmpeg >/dev/null 2>&1 ; then
    echo "SKIP: trackorder, ffmpeg not found" >&${fd}
    exit 0
fi

# directory with a sequence of 6 DPX files, different for each value of the 2nd parameter
images() {
    mkdir -p "${1}"
    ffmpeg -nostdin -v error -f lavfi -i "testsrc=size=64x48:rate=24,hue=h=${2}" -frames:v 6 -pix_fmt rgb24 -start_number 1 "${1}/img_%04d.dpx" || fatal "internal" "ffmpeg command failed"
}

# audio file, different for each value of the 2nd parameter
audio() {
    ffmpeg -nostdin -v error -f lavfi -i "sine=frequency=${2}:sample_rate=48000:duration=0.25" -ac 2 -f wav "${1}" || fatal "internal" "ffmpeg command failed"
}

# names of the inputs of the displayed FFmpeg command, in their order, in inputs
command_inputs() {
    local rest="${cmd_stdout}" pattern=' -i "([^"]*)"(.*)$'
    inputs=""
    while [[ "${rest}" =~ ${pattern} ]] ; do
        rest="${BASH_REMATCH[2]}"
        inputs="${inputs}${inputs:+ }${BASH_REMATCH[1]//\\//}"
    done
}

# types of the audio and video tracks of the Matroska file ${1}, in their order, in tracks
mkv_tracks() {
    local line pattern='Stream #0:[0-9]+.*: (Video|Audio): '
    tracks=""
    while IFS= read -r line ; do
        if [[ "${line}" =~ ${pattern} ]] ; then
            tracks="${tracks}${tracks:+ }${BASH_REMATCH[1]}"
        fi
    done <<< "$(ffmpeg -nostdin -hide_banner -i "${1}" 2>&1)"
}

# package ${1}: expected inputs of FFmpeg ${2}, expected tracks ${3}, then encoding with its check, check and decoding
# with files of the package after them, these files are the input instead of the directory (no check in the same run with several files)
check_package() {
    file="${1}"
    local -a input=("${file}") command_options=(--check-padding) encoding_options=(--all --accept-gaps)
    if [ "${#}" -gt "3" ] ; then
        input=("${@:4}" -o "${file}.mkv")
        command_options=(--check-padding --file)
        encoding_options=("${command_options[@]}")
    fi
    run_rawcooked "${command_options[@]}" -d "${input[@]}"
    if ! check_success "directory rejected at input" "directory accepted at input" ; then
        return
    fi
    command_inputs
    if [ "${inputs}" == "${2}" ] ; then
        echo "OK: ${test}, order of the inputs" >&${fd}
    else
        echo "NOK: ${test}, order of the inputs is ${inputs} instead of ${2}" >&${fd}
        status=1
    fi

    run_rawcooked -y "${encoding_options[@]}" "${input[@]}"
    if ! check_success "encoding failed" "encoded" ; then
        return
    fi
    mkv_tracks "${file}.mkv"
    if [ "${tracks}" == "${3}" ] ; then
        echo "OK: ${test}, order of the tracks" >&${fd}
    else
        echo "NOK: ${test}, order of the tracks is ${tracks} instead of ${3}" >&${fd}
        status=1
    fi

    run_rawcooked -y --check "${file}.mkv"
    check_success "check failed" "checked"
    run_rawcooked -y "${file}.mkv"
    if check_success "mkv decoding failed" "mkv decoded" ; then
        check_directories "${file}" "${file}.mkv.RAWcooked"
    fi
}

work_path="${temp_path}/trackorder"
mkdir -p "${work_path}"
pushd "${work_path}" >/dev/null 2>&1
    test="1 audio file before 1 sequence"
    images "audio_images/images" 0
    audio "audio_images/audio.wav" 440
    check_package "audio_images" "audio_images/images/img_%04d.dpx audio_images/audio.wav" "Video Audio"

    test="2 audio files before 1 sequence"
    images "audio2_images/images" 0
    audio "audio2_images/audio1.WAV" 440
    audio "audio2_images/audio2.wav" 880
    check_package "audio2_images" "audio2_images/images/img_%04d.dpx audio2_images/audio1.WAV audio2_images/audio2.wav" "Video Audio Audio"

    test="audio files between and after 2 sequences, other files"
    images "images_audio_images/a" 0
    audio "images_audio_images/b.wav" 440
    echo "c" > "images_audio_images/c.txt"
    images "images_audio_images/d" 90
    audio "images_audio_images/e.wav" 880
    echo "f" > "images_audio_images/f.txt"
    check_package "images_audio_images" "images_audio_images/a/img_%04d.dpx images_audio_images/d/img_%04d.dpx images_audio_images/b.wav images_audio_images/e.wav" "Video Video Audio Audio"

    test="audio and other files between the files of a sequence"
    images "same_dir" 0
    audio "same_dir/0.wav" 440
    audio "same_dir/img_0003.wav" 880
    echo "4" > "same_dir/img_0004.txt"
    check_package "same_dir" "same_dir/img_%04d.dpx same_dir/0.wav same_dir/img_0003.wav" "Video Audio Audio"

    test="file with an audio extension which is not audio"
    images "not_audio/images" 0
    echo "not audio" > "not_audio/a.wav"
    audio "not_audio/b.wav" 440
    check_package "not_audio" "not_audio/images/img_%04d.dpx not_audio/b.wav" "Video Audio"

    test="audio file and sequence in a directory per reel"
    images "reels/reel1" 0
    audio "reels/reel1/audio.wav" 440
    images "reels/reel2" 90
    audio "reels/reel2/audio.wav" 880
    images "reels/reel3" 180
    audio "reels/reel3/audio.wav" 660
    check_package "reels" "reels/reel1/img_%04d.dpx reels/reel2/img_%04d.dpx reels/reel3/img_%04d.dpx reels/reel1/audio.wav reels/reel2/audio.wav reels/reel3/audio.wav" "Video Video Video Audio Audio Audio"

    test="several files of sequences and an audio file"
    images "files/s" 0
    images "files/t" 90
    audio "files/a.wav" 440
    check_package "files" "files/s/img_%04d.dpx files/t/img_%04d.dpx files/a.wav" "Video Video Audio" files/a.wav files/s/img_0001.dpx files/s/img_0002.dpx files/t/img_0001.dpx

    # Audio track first, as in the packages of the previous versions: the name of the audio file says nothing about its content
    test="audio file without extension before 1 sequence"
    images "unknown_images/images" 0
    audio "unknown_images/audio" 440
    check_package "unknown_images" "unknown_images/audio unknown_images/images/img_%04d.dpx" "Audio Video"
popd >/dev/null 2>&1

exit ${status}
