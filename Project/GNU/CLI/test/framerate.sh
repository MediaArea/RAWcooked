#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="framerate"

while read line ; do
    read -r path file rate dummy <<< "${line}"

    if [ ! -e "${files_path}/${path}/${file}" ] ; then
        echo "NOK: ${test}/${file}, file not found" >&${fd}
        status=1
        continue
    fi

    pushd "${files_path}/${path}" >/dev/null 2>&1
        # check framerate in output mkv
        # --check-padding: the files have a flavor with padding bits, refused without a choice about them
        run_rawcooked -framerate ${rate} --check-padding --file "${file}"
        check_success "file rejected at input" "file accepted at input"

        framerate=$(ffmpeg -hide_banner -i "${file}.mkv" 2>&1 </dev/null | tr -d ' ' | grep -m1 'Stream#.\+:.\+:Video:.\+,' | sed -En 's/.*,([0-9]+)fps,.*/\1/p')

        if [ "${framerate}" != "${rate}" ] ; then
            echo "NOK: ${test}/${file}, wrong output framerate, requested: ${rate}, got: ${framerate}" >&${fd}
            status=1
        fi

        clean
    popd >/dev/null 2>&1
done < "${script_path}/framerate.txt"

# frame rate of the video track in the file ${1}, as displayed by FFmpeg, in the variable framerate
read_framerate() {
    framerate=$(ffmpeg -hide_banner -i "${1}" 2>&1 </dev/null | tr -d ' ' | grep -m1 'Stream#.\+:.\+:Video:.\+,' | sed -En 's/.*,([0-9.]+)fps,.*/\1/p')
}

# fraction: same result as its decimal value, 48 frames are coherent with 2 seconds of audio
test="framerate"
dir="framerate_fraction"
pushd "${files_path}" >/dev/null 2>&1
    mkdir "${dir}" || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=64x64:rate=24 -frames:v 48 -pix_fmt rgb24 "${dir}/f_%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i sine=sample_rate=48000 -t 2 -c:a pcm_s16le "${dir}/a.wav" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    while read -r rate want coherency ; do
        file="${dir} ${rate}"
        run_rawcooked -y -framerate ${rate} --coherency --check "${dir}"
        check_success "directory rejected at input" "directory accepted at input" || continue
        result="coherent"
        contains "incoherent A/V sync" "${cmd_stderr}" && result="incoherent"
        read_framerate "${dir}.mkv"
        if [ "${framerate}" == "${want}" ] && [ "${result}" == "${coherency}" ] ; then
            echo "OK: ${test}/${file}, ${framerate} fps, durations are ${result}" >&${fd}
        else
            echo "NOK: ${test}/${file}, wanted: ${want} fps and ${coherency} durations, got: ${framerate} fps and ${result} durations" >&${fd}
            status=1
        fi
    done <<< "23.976024 23.98 coherent
24000/1001 23.98 coherent
30000/1001 29.97 coherent
25/1 25 coherent
10 10 incoherent
10000/1000 10 incoherent"
    clean
popd >/dev/null 2>&1

# AVI alone: -framerate is an option of the image sequences for FFmpeg, not of its AVI demuxer
path="Formats/AVI/Flavors/v210_48000_16_2_S_LE"
file="v210_48000_16_2_S_LE.avi"
pushd "${files_path}/${path}" >/dev/null 2>&1
    while read -r rate want ; do
        test="framerate ${rate}"
        run_rawcooked -y -framerate ${rate} --check "${file}"
        check_success "file rejected at input" "file accepted at input" || continue
        read_framerate "${file}.mkv"
        if [ "${framerate}" != "${want}" ] ; then
            echo "NOK: ${test}/${file}, wrong output framerate, requested: ${rate}, got: ${framerate}" >&${fd}
            status=1
        fi
        run_rawcooked -y "${file}.mkv"
        if check_success "mkv decoding failed" "mkv decoded" ; then
            check_files "${file}" "${file}.mkv.RAWcooked/${file}"
        fi
    done <<< "25 25
24000/1001 23.98"
    clean
popd >/dev/null 2>&1

exit ${status}
