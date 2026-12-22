#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="range"

# range of files at decoding: only the files of the image sequence in the range are written, identical to the source files, the attachments
# are written, the other tracks (e.g. a WAV file) are not written; a refused range writes nothing
# range of files at encoding: the package has only the files of the range and the side files; a refused range writes nothing

output_count=0

# names of the files ${1} (printf format) with the frame numbers ${2}..., in range_names
range_names() {
    local format="${1}" number name
    shift
    range_names=
    for number in "${@}" ; do
        printf -v name "${format}" "${number}"
        range_names="${range_names}${range_names:+ }${name}"
    done
}

# decoding of ${3}.mkv with the options ${4}...: the info line begins with ${1}, the files written are the files ${2} (names in the output
# directory, and in the directory ${source_path} for the source files) and nothing else
check_range() {
    local info="${1}" names="${2}" package="${3}"
    shift 3
    local output="range_output$((++output_count))" issue=
    file="${package}.mkv ${*}"

    run_rawcooked -y "${package}.mkv" -o "${output}" "${@}"
    check_success "range of files rejected" "range of files accepted" || return
    if ! contains "Info: ${info}" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, info line \"${info}\" not found: ${cmd_stdout}" >&${fd}
        issue=1
    fi
    check_written "${names}" "${output}" "${issue}"
}

# the files of the directory ${2} are the files ${1} (names in this directory, and in the directory ${source_path} for the source files) and
# nothing else; ${3} is not empty if there is already an issue
check_written() {
    local names="${1}" output="${2}" issue="${3}" name count i written=0 dummy
    local -a sources outputs

    for name in ${names} ; do
        sources[${#sources[@]}]="${source_path}/${name}"
        outputs[${#outputs[@]}]="${output}/${name}"
    done
    count="${#sources[@]}"
    if ! compute_checksums "${sources[@]}" "${outputs[@]}" ; then
        echo "NOK: ${test}/${file}, files of the range not written" >&${fd}
        status=1
        return
    fi
    for ((i = 0; i < count; i++)) ; do
        if [ "${checksums[i]}" != "${checksums[i + count]}" ] ; then
            echo "NOK: ${test}/${file}, ${outputs[i]} not same as the source file" >&${fd}
            issue=1
        fi
    done

    find "${output}" -type f >"${temp_path}/written"
    while read -r dummy ; do
        written=$((written + 1))
    done <"${temp_path}/written"
    if [ "${written}" -ne "${count}" ] ; then
        echo "NOK: ${test}/${file}, ${written} files written instead of ${count}" >&${fd}
        issue=1
    fi

    if [ -n "${issue}" ] ; then
        status=1
    else
        echo "OK: ${test}/${file}, ${count} files written" >&${fd}
    fi
}

# encoding of ${3} with the options ${4}...: the info line begins with ${1}, the package has the files ${2} (names in the output directory of a
# decoding, and in the directory ${source_path} for the source files) and nothing else; the package is ${package}.mkv
check_encode() {
    local info="${1}" names="${2}" input="${3}" issue=
    shift 3
    package="range_encoded$((++output_count))"
    file="${input} ${*}"

    run_rawcooked "${input}" -o "${package}.mkv" "${@}"
    check_success "encoding of the range of files rejected" "encoding of the range of files accepted" || return
    if ! contains "Info: ${info}" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, info line \"${info}\" not found: ${cmd_stdout}" >&${fd}
        issue=1
    fi
    run_rawcooked --check "${package}.mkv"
    check_success "check of the encoded range of files failed" "check of the encoded range of files succeeded" || return
    run_rawcooked -y "${package}.mkv" -o "${package}"
    check_success "decoding of the encoded range of files failed" "decoding of the encoded range of files succeeded" || return
    check_written "${names}" "${package}" "${issue}"
}

# command displayed for the encoding of ${3} with the options ${4}...: it contains ${1} and not ${2}
check_command() {
    local expected="${1}" unexpected="${2}" input="${3}"
    shift 3
    file="${input} -d ${*}"
    run_rawcooked -d "${input}" -o range_command.mkv "${@}"
    check_success "display of the command failed" "display of the command succeeded" || return
    if ! contains "${expected}" "${cmd_stdout}" || contains "${unexpected}" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, \"${expected}\" not found or \"${unexpected}\" found: ${cmd_stdout}" >&${fd}
        status=1
    else
        echo "OK: ${test}/${file}, ${expected}" >&${fd}
    fi
}

# decodings of ${2}.mkv with consecutive ranges of files, the options of a range in each of ${3}...: each file of the directory ${1} (image
# sequence) written by only one range, once
check_chain() {
    local directory="${1}" package="${2}" options output duplicates=
    shift 2
    file="${package}.mkv ${*}"
    : >"${temp_path}/chain" || fatal "internal" "write failed"
    for options in "${@}" ; do
        output="range_output$((++output_count))"
        run_rawcooked -y "${package}.mkv" -o "${output}" ${options}
        check_success "range of files ${options} rejected" "range of files accepted" || return
        if [ -d "${output}/${directory}" ] ; then
            find "${output}/${directory}" -type f >>"${temp_path}/chain"
        fi
    done
    sed "s|^range_output[0-9]*/||" "${temp_path}/chain" | sort >"${temp_path}/chain_written"
    find "${directory}" -type f | sort >"${temp_path}/chain_source"
    duplicates="$(uniq -d "${temp_path}/chain_written")"
    if [ -n "${duplicates}" ] ; then
        echo "NOK: ${test}/${file}, files written more than once: ${duplicates}" >&${fd}
        status=1
    elif ! cmp -s "${temp_path}/chain_written" "${temp_path}/chain_source" ; then
        echo "NOK: ${test}/${file}, not the files of ${directory} written" >&${fd}
        status=1
    else
        echo "OK: ${test}/${file}, each file written once" >&${fd}
    fi
}

# decoding or encoding of ${2} with the options ${3}...: refused with a message containing ${1}, nothing written
check_refused() {
    local message="${1}" input="${2}"
    shift 2
    file="${input} ${*}"

    run_rawcooked -y "${input}" -o range_refused "${@}"
    if ! check_failure "range of files rejected" "range of files accepted" ; then
        :
    elif ! contains "${message}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, message \"${message}\" not found: ${cmd_stderr}" >&${fd}
        status=1
    elif [ -e range_refused ] ; then
        echo "NOK: ${test}/${file}, file written" >&${fd}
        status=1
    else
        echo "OK: ${test}/${file}, refused" >&${fd}
    fi
    if [ -e range_refused ] ; then
        rm -fr range_refused
    fi
}

# run with the options ${3}...: exit code 1, the errors contain each line of ${1} and not ${2} (if not empty)
check_errors() {
    local messages="${1}" unexpected="${2}" message
    shift 2
    file="${*}"

    run_rawcooked "${@}"
    check_failure "error without message" "error not detected" || return
    while IFS= read -r message ; do
        if ! contains "${message}" "${cmd_stderr}" ; then
            echo "NOK: ${test}/${file}, message \"${message}\" not found: ${cmd_stderr}" >&${fd}
            status=1
            return
        fi
    done <<< "${messages}"
    if [ -n "${unexpected}" ] && contains "${unexpected}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, \"${unexpected}\" found: ${cmd_stderr}" >&${fd}
        status=1
        return
    fi
    echo "OK: ${test}/${file}, exit code ${cmd_status}" >&${fd}
}

# check of ${3}.mkv with the options ${4}...: exit code ${1}, the output contains each line of ${2}
check_check() {
    local expected="${1}" messages="${2}" package="${3}" message
    shift 3
    file="${package}.mkv --check ${*}"

    run_rawcooked --check "${package}.mkv" "${@}"
    if [ "${expected}" -eq "0" ] ; then
        check_success "check of the range of files failed" "check of the range of files succeeded" || return
    else
        check_failure "check of the range of files failed" "check of the range of files succeeded" || return
    fi
    while IFS= read -r message ; do
        if ! contains "${message}" "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, message \"${message}\" not found: ${cmd_stdout}" >&${fd}
            status=1
            return
        fi
    done <<< "${messages}"
    echo "OK: ${test}/${file}, exit code ${cmd_status}" >&${fd}
}

# files ${1}... (glob patterns) present, in present_files (no pattern kept when nothing matches)
present() {
    shopt -s nullglob
    present_files=(${@})
    shopt -u nullglob
}

# edit of a copy of the directory range with the edit options ${edit_options[@]} and the options ${3}...: the info line begins with ${1},
# the image files having the frame numbers ${2} are the files of the edit of all the files (range_edit_all), the other files (all in
# ${edit_sources[@]}) are the source files and are not newer than ${temp_path}/edit_time, nothing else is written (e.g. backup files)
check_edit() {
    local info="${1}" numbers=" ${2} " name number i issue=
    local -a names outputs
    shift 2
    file="range --edit ${*}"
    rm -fr range_edit && mkdir range_edit && cp -R range range_edit/ || fatal "internal" "cp command failed"
    touch -t 202001010000 "${edit_sources[@]/#/range_edit/}" || fatal "internal" "touch command failed"
    rawcooked "${edit_options[@]}" range_edit/range "${@}" </dev/null >/dev/null 2>"${temp_path}/stderr"
    cmd_status="${?}"
    read_file cmd_stderr "${temp_path}/stderr"
    check_success "edit of the range of files failed" "edit of the range of files succeeded" || return
    if ! contains "Info: ${info}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, info line \"${info}\" not found: ${cmd_stderr}" >&${fd}
        issue=1
    fi

    compute_checksums "${edit_sources[@]}" "${edit_sources[@]/#/range_edit/}" "${edit_sources[@]/#/range_edit_all/}" || fatal "internal" "md5 command failed"
    for ((i = 0; i < edit_count; i++)) ; do
        name="${edit_sources[i]}"
        number="${name##*/f_}"
        number="${number%.dpx}"
        if [ "${number}" != "${name}" ] && [[ "${numbers}" == *" $((10#${number})) "* ]] ; then
            if [ "${checksums[i + edit_count]}" != "${checksums[i + edit_count * 2]}" ] ; then
                echo "NOK: ${test}/${file}, ${name} not as with an edit of all the files" >&${fd}
                issue=1
            fi
        elif [ "${checksums[i + edit_count]}" != "${checksums[i]}" ] ; then
            echo "NOK: ${test}/${file}, ${name} out of the range changed" >&${fd}
            issue=1
        elif [ "range_edit/${name}" -nt "${temp_path}/edit_time" ] ; then
            echo "NOK: ${test}/${file}, ${name} out of the range written" >&${fd}
            issue=1
        fi
    done

    present range_edit/range/* range_edit/range/images/*
    if [ "${#present_files[@]}" -ne "$((edit_count + 1))" ] ; then
        echo "NOK: ${test}/${file}, ${#present_files[@]} files instead of $((edit_count + 1))" >&${fd}
        issue=1
    fi

    if [ -n "${issue}" ] ; then
        status=1
    else
        echo "OK: ${test}/${file}, edited" >&${fd}
    fi
}

# edit of ${2} with the edit options ${edit_options[@]} and the options ${3}...: refused with a message containing ${1}, no file of ${2} or
# of its subdirectories newer than ${temp_path}/edit_time
check_edit_refused() {
    local message="${1}" input="${2}" name
    shift 2
    file="${input} --edit ${*}"
    present "${input}/*.*" "${input}/*/*"
    touch -t 202001010000 "${present_files[@]}" || fatal "internal" "touch command failed"
    rawcooked "${edit_options[@]}" "${input}" "${@}" </dev/null >/dev/null 2>"${temp_path}/stderr"
    cmd_status="${?}"
    read_file cmd_stderr "${temp_path}/stderr"
    check_failure "range of files rejected" "range of files accepted" || return
    if ! contains "${message}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, message \"${message}\" not found: ${cmd_stderr}" >&${fd}
        status=1
        return
    fi
    present "${input}/*.*" "${input}/*/*"
    for name in "${present_files[@]}" ; do
        if [ "${name}" -nt "${temp_path}/edit_time" ] ; then
            echo "NOK: ${test}/${file}, ${name} written" >&${fd}
            status=1
            return
        fi
    done
    echo "OK: ${test}/${file}, refused" >&${fd}
}

# offset in the Matroska file ${1} of the data of the frame ${2} (0 for the first frame) of the video track, in frame_offset
find_frame() {
    local LC_ALL=C hex pos=0 end id size length byte i count=0 number= track=
    hex="$(xxd -p "${1}")" || fatal "internal" "xxd command failed"
    hex="${hex//$'\n'/}"
    end="${#hex}"
    while ((pos < end)) ; do
        # element ID (with its length marker) and size, positions in hexadecimal digits
        byte=$((0x${hex:pos:2}))
        for ((length = 1; length < 8 && !(byte & (0x80 >> (length - 1))); length++)) ; do : ; done
        id="${hex:pos:length * 2}"
        pos=$((pos + length * 2))
        byte=$((0x${hex:pos:2}))
        for ((length = 1; length < 8 && !(byte & (0x80 >> (length - 1))); length++)) ; do : ; done
        size=$((byte & (0xFF >> length)))
        for ((i = 1; i < length; i++)) ; do
            size=$((size * 256 + 0x${hex:pos + i * 2:2}))
        done
        pos=$((pos + length * 2))
        case "${id}" in
            18538067|1654ae6b|ae|1f43b675|a0) # segment, tracks, track entry, cluster, block group: their elements
                continue
                ;;
            d7) # track number (before the track type)
                number="${hex:pos:2}"
                ;;
            83) # track type, 1 for video
                if [ "${hex:pos:2}" = "01" ] ; then
                    track=$((0x${number} | 0x80))
                fi
                ;;
            a1|a3) # block, simple block: track number, timestamp, flags, frame
                if [ "$((0x${hex:pos:2}))" = "${track}" ] ; then
                    if [ "${count}" -eq "${2}" ] ; then
                        frame_offset=$((pos / 2 + 4))
                        return
                    fi
                    count=$((count + 1))
                fi
                ;;
        esac
        pos=$((pos + size * 2))
    done
    fatal "internal" "frame ${2} not found in ${1}"
}

# timestamps of the frames of the video track of the Matroska file ${1} increased by ${2} (in TimestampScale units)
shift_frames() {
    local LC_ALL=C hex pos=0 end id size length byte i value number= track= patch=
    hex="$(xxd -p "${1}")" || fatal "internal" "xxd command failed"
    hex="${hex//$'\n'/}"
    end="${#hex}"
    while ((pos < end)) ; do
        # element ID (with its length marker) and size, positions in hexadecimal digits
        byte=$((0x${hex:pos:2}))
        for ((length = 1; length < 8 && !(byte & (0x80 >> (length - 1))); length++)) ; do : ; done
        id="${hex:pos:length * 2}"
        pos=$((pos + length * 2))
        byte=$((0x${hex:pos:2}))
        for ((length = 1; length < 8 && !(byte & (0x80 >> (length - 1))); length++)) ; do : ; done
        size=$((byte & (0xFF >> length)))
        for ((i = 1; i < length; i++)) ; do
            size=$((size * 256 + 0x${hex:pos + i * 2:2}))
        done
        pos=$((pos + length * 2))
        case "${id}" in
            18538067|1654ae6b|ae|1f43b675|a0) # segment, tracks, track entry, cluster, block group: their elements
                continue
                ;;
            d7) # track number (before the track type)
                number="${hex:pos:2}"
                ;;
            83) # track type, 1 for video
                if [ "${hex:pos:2}" = "01" ] ; then
                    track=$((0x${number} | 0x80))
                fi
                ;;
            a1|a3) # block, simple block: track number, 16-bit timestamp (signed, positive here), flags, frame
                if [ "$((0x${hex:pos:2}))" = "${track}" ] ; then
                    value=$((0x${hex:pos + 2:4} + ${2}))
                    if ((value > 0x7FFF)) ; then
                        fatal "internal" "frame timestamp too big"
                    fi
                    printf -v patch "%s%08x: %04x\n" "${patch}" $((pos / 2 + 1)) ${value}
                fi
                ;;
        esac
        pos=$((pos + size * 2))
    done
    printf "%s" "${patch}" | xxd -r - "${1}" || fatal "internal" "file patching failed"
}

# the byte at the offset ${2} in the file ${1} is changed
damage() {
    local byte
    byte="$(xxd -p -s ${2} -l 1 "${1}")" || fatal "internal" "xxd command failed"
    printf -v byte '%02x' $((0x${byte} ^ 0xFF))
    echo "${byte}" | xxd -r -p -l 1 -s ${2} - "${1}" || fatal "internal" "file patching failed"
}

# encoding of ${1} with the options ${2}... in ${1##*/}${package_suffix}.mkv
encode() {
    local input="${1}"
    shift
    file="${input}"
    run_rawcooked -y --accept-gaps "${@}" "${input}" -o "${input##*/}${package_suffix}.mkv"
    check_success "encoding failed" "encoding succeeded" || fatal "${test}" "encoding of ${input} failed"
}

pushd "${files_path}" >/dev/null 2>&1
    # image sequence 86 to 115 without 96 and 97 (gap, 28 files), a WAV file and an attachment
    mkdir -p range/images range_two/a range_two/b range_wav || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16:rate=24 -frames:v 30 -pix_fmt rgb48le -start_number 86 range/images/f_%06d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i sine=sample_rate=48000:duration=1 -c:a pcm_s16le range/audio.wav >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    rm range/images/f_000096.dpx range/images/f_000097.dpx || fatal "internal" "rm command failed"
    echo "range" >range/notes.txt

    # frame rate 24000/1001, versions 1 and 2 of the reversibility data, with and without the hashes of the source files
    for version in 1 2 ; do
        package_suffix="_v${version}"
        encode range --output-version ${version} -framerate 24000/1001
        package_suffix="_v${version}h"
        encode range --output-version ${version} -framerate 24000/1001 --hash
    done
    package_suffix=

    source_path="."
    for package in range_v1 range_v1h range_v2 range_v2h ; do
        # in the middle and across the gap, at the start, at the end
        range_names "range/images/f_%06d.dpx" 90 91 92 93 94 95 98 99
        check_range "range of files 000090 to 000099, 8 files decoded, 20 image files and 1 audio file not decoded" "${range_names} range/notes.txt" ${package} --start 90 --end 99
        range_names "range/images/f_%06d.dpx" 86 87
        check_range "range of files 000086 to 000087, 2 files decoded, 26 image files and 1 audio file not decoded" "${range_names} range/notes.txt" ${package} --end 87
        range_names "range/images/f_%06d.dpx" 114 115
        check_range "range of files 000114 to 000115, 2 files decoded, 26 image files and 1 audio file not decoded" "${range_names} range/notes.txt" ${package} --start 114

        # count of files across the gap (only the files present are counted)
        range_names "range/images/f_%06d.dpx" 90 91 92 93 94 95 98 99
        check_range "range of files 000090 to 000099, 8 files decoded" "${range_names} range/notes.txt" ${package} --start 000090 --count 8

        # times with the frame rate: position floor(time x 24000/1001 + 1/16) among the files present, -to excluded
        range_names "range/images/f_%06d.dpx" 100 101 102 103 104 105
        check_range "range of files 000100 to 000105, 6 files decoded" "${range_names} range/notes.txt" ${package} -ss 0.5 -t 0.25
        check_range "range of files 000100 to 000105, 6 files decoded" "${range_names} range/notes.txt" ${package} -ss 0.5 -to 00:00:00.75
        range_names "range/images/f_%06d.dpx" 92 93 94 95 98 99
        check_range "range of files 000092 to 000099, 6 files decoded" "${range_names} range/notes.txt" ${package} -ss 250ms -t 0.25
    done

    # bounds in the gap of the names (96 and 97, not counted in the times): consecutive ranges write each file once
    check_chain range/images range_v1 "--end 96" "--start 97"
    check_chain range/images range_v1 "-to 0.417" "-ss 00:00:00.417"
    range_names "range/images/f_%06d.dpx" 98 99 100 101 102 103
    check_range "range of files 000098 to 000103, 6 files decoded" "${range_names} range/notes.txt" range_v1 -start_number 96 -t 0.25
    check_range "range of files 000098 to 000103, 6 files decoded" "${range_names} range/notes.txt" range_v1 -ss 0.417 -t 0.25

    # times: the file displayed at this time, or the next file if the time is 1/16 of a frame or less before it (rounding error), e.g. 503.9
    # and 503.999 frames at 24000/1001; the end is the time of -to, or the time of -ss plus -t, excluded; 5 s at 24 fps are 120 files
    mkdir -p range_time/images range_24/images || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=8x8:rate=24 -frames:v 510 -pix_fmt rgb24 range_time/images/f_%04d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=8x8:rate=24 -frames:v 150 -pix_fmt rgb24 range_24/images/f_%04d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    encode range_time -framerate 24000/1001
    encode range_24 -framerate 24
    check_range "range of files 0504, 1 file decoded" "range_time/images/f_0504.dpx" range_time -ss 21.017 -frames:v 1
    check_range "range of files 0505, 1 file decoded" "range_time/images/f_0505.dpx" range_time -ss 21.020792 -frames:v 1
    range_names "range_time/images/f_%04d.dpx" 502 503
    check_range "range of files 0502 to 0503, 2 files decoded" "${range_names}" range_time -ss 20.9 -to 21.017
    range_names "range_time/images/f_%04d.dpx" 502 503 504
    check_range "range of files 0502 to 0504, 3 files decoded" "${range_names}" range_time -ss 20.9 -to 21.020792
    range_names "range_time/images/f_%04d.dpx" {1..119}
    check_range "range of files 0001 to 0119, 119 files decoded" "${range_names}" range_time -t 5
    range_names "range_24/images/f_%04d.dpx" {1..120}
    check_range "range of files 0001 to 0120, 120 files decoded" "${range_names}" range_24 -t 5
    range_names "range_24/images/f_%04d.dpx" {25..144}
    check_range "range of files 0025 to 0144, 120 files decoded" "${range_names}" range_24 -ss 1 -t 5
    check_refused "no file in the range of files -ss 21.020792 -to 21.017" range_time.mkv -ss 21.020792 -to 21.017

    # frame duration less than 2 units of the timestamps (1 ms): the times can not tell the frames apart, they are not checked
    mkdir -p range_fast/images || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=8x8:rate=24 -frames:v 60 -pix_fmt rgb24 range_fast/images/f_%04d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    encode range_fast -framerate 1200
    range_names "range_fast/images/f_%04d.dpx" {2..30}
    check_range "range of files 0002 to 0030, 29 files decoded" "${range_names}" range_fast --start 2 --end 30

    # consecutive ranges covering the whole image sequence write each file once: bounds at the time of a file with 3 decimals (truncated) or
    # as hh:mm:ss.fff (rounded), with -to or with -t; -t from -ss is not a count of files (1.5 s is 35.964 frames: 36 from 0, 35 from 36)
    bounds=(1 37 100 101 255 256 333 479 503 504)
    chain_to=()
    chain_t=()
    previous=0
    previous_text=
    for ((i = 0; i < ${#bounds[@]}; i++)) ; do
        bound="${bounds[i]}"
        if ((i % 2)) ; then
            ms=$(((bound * 1001 + 12) / 24))
            printf -v text "%02d:%02d:%02d.%03d" $((ms / 3600000)) $((ms / 60000 % 60)) $((ms / 1000 % 60)) $((ms % 1000))
        else
            ms=$((bound * 1001 / 24))
            printf -v text "%d.%03d" $((ms / 1000)) $((ms % 1000))
        fi
        printf -v duration "%d.%03d" $(((ms - previous) / 1000)) $(((ms - previous) % 1000))
        chain_to[i]="${previous_text:+-ss ${previous_text} }-to ${text}"
        chain_t[i]="${previous_text:+-ss ${previous_text} }-t ${duration}"
        previous="${ms}"
        previous_text="${text}"
    done
    chain_to[i]="-ss ${previous_text}"
    chain_t[i]="-ss ${previous_text}"
    check_chain range_time/images range_time "${chain_to[@]}"
    check_chain range_time/images range_time "${chain_t[@]}"
    chain_t=("-t 1.5")
    for ((i = 1; i < 15; i++)) ; do
        chain_t[i]="-ss $((i * 3 / 2)).$((i % 2 * 5)) -t 1.5"
    done
    check_chain range_time/images range_time "${chain_t[@]}"

    # FFmpeg names, same files as the own options
    range_names "range/images/f_%06d.dpx" 90 91 92 93 94 95 98 99
    check_range "range of files 000090 to 000099, 8 files decoded" "${range_names} range/notes.txt" range_v1 -start_number 90 --end 99
    for option in -frames:v -vframes -frames ; do
        check_range "range of files 000090 to 000099, 8 files decoded" "${range_names} range/notes.txt" range_v1 --start 90 ${option} 8
    done
    range_names "range/images/f_%06d.dpx" 100 101 102 103 104 105
    check_range "range of files 000100 to 000105, 6 files decoded" "${range_names} range/notes.txt" range_v1 --start 100 --end 105

    # check of a range of files: only the files of the range are checked, with the hashes in the package or with the files of a directory
    # where the files out of the range may be missing or different, the audio file is not checked; a package with a damaged frame (file 98)
    mkdir -p range_check/range/images || fatal "internal" "mkdir command failed"
    cp range/notes.txt range_check/range/ || fatal "internal" "cp command failed"
    cp range/images/f_0000[89]9.dpx range/images/f_00009[0-5].dpx range/images/f_000098.dpx range_check/range/images/ || fatal "internal" "cp command failed"
    damage range_check/range/images/f_000089.dpx 2100
    for package in range_v1 range_v1h range_v2 range_v2h ; do
        checked="Decoding"
        if [ "${package%h}" != "${package}" ] ; then
            checked="Reversibility"
        fi
        check_check 0 "Info: range of files 000090 to 000099, 8 files checked, 20 image files and 1 audio file not checked.
Info: ${checked} was checked for the range of files only (8 files), no issue detected." ${package} --start 90 --end 99
        check_check 0 "Info: range of files 000090 to 000099, 8 files checked, 20 image files and 1 audio file not checked.
Info: Reversibility was checked for the range of files only (8 files), no issue detected." ${package} -o range_check --start 90 --end 99
        check_check 1 "Info: Reversibility was checked for the range of files only (2 files), issues detected" ${package} -o range_check --start 89 --end 90
        check_check 1 "Info: Reversibility was checked for the range of files only (3 files), issues detected" ${package} -o range_check --start 99 --end 101

        cp "${package}.mkv" "${package}_bad.mkv" || fatal "internal" "cp command failed"
        find_frame "${package}_bad.mkv" 10
        damage "${package}_bad.mkv" $((frame_offset + 100))
        check_check 1 "was checked for the range of files only (8 files), issues detected" ${package}_bad --start 90 --end 99
        check_check 1 "Info: Reversibility was checked for the range of files only (6 files), issues detected" ${package}_bad -o range_check -ss 0.25 -t 0.25
        check_check 0 "Info: range of files 000100 to 000115, 16 files checked, 12 image files and 1 audio file not checked.
Info: ${checked} was checked for the range of files only (16 files), no issue detected." ${package}_bad --start 100
        check_check 0 "Info: range of files 000090 to 000094, 5 files checked, 23 image files and 1 audio file not checked.
Info: Reversibility was checked for the range of files only (5 files), no issue detected." ${package}_bad -o range_check -start_number 90 -to 0.4
    done
    damage range_check/range/images/f_000092.dpx 2100
    check_check 1 "Info: Reversibility was checked for the range of files only (8 files), issues detected" range_v2h -o range_check --start 90 --end 99
    check_check 0 "Info: Reversibility was checked for the range of files only (2 files), no issue detected" range_v2h -o range_check --start 93 --end 94

    # a frame missing before the range (its block is for another track): the frames would be under the names of other files, they are not
    # decoded; without the frame rate in the package, the frames of the whole track are counted; truncated before the range: the files missing
    # are the files of the range
    cp range_v1.mkv range_v1_drop.mkv || fatal "internal" "cp command failed"
    find_frame range_v1_drop.mkv 5
    echo "89" | xxd -r -p -l 1 -s $((frame_offset - 4)) - range_v1_drop.mkv || fatal "internal" "file patching failed"
    cp range_v1_drop.mkv range_v1_nodd.mkv || fatal "internal" "cp command failed"
    hex="$(xxd -p range_v1_nodd.mkv)" || fatal "internal" "xxd command failed"
    hex="${hex//$'\n'/}"
    before="${hex%%23e38384027c6b2d*}" # DefaultDuration of the video track (24000/1001) replaced by an unknown ID
    if [ "${before}" = "${hex}" ] || ((${#before} % 2)) ; then
        fatal "internal" "DefaultDuration not found"
    fi
    echo "84" | xxd -r -p -l 1 -s $((${#before} / 2 + 2)) - range_v1_nodd.mkv || fatal "internal" "file patching failed"
    find_frame range_v1.mkv 6
    head -c $((frame_offset - 4)) range_v1.mkv >range_v1_trunc.mkv || fatal "internal" "head command failed"
    check_errors "frame not at the time of its file
range/images/f_000100.dpx
range/images/f_000105.dpx" "" -y range_v1_drop.mkv -o range_drop --start 100 --end 105
    if [ -e range_drop/range/images/f_000100.dpx ] || [ -e range_drop/range/images/f_000105.dpx ] ; then
        echo "NOK: ${test}/range_v1_drop.mkv, files of the range written" >&${fd}
        status=1
    fi
    check_errors "frame not at the time of its file" "" --check range_v1_drop.mkv --start 100 --end 105
    check_check 0 "no issue detected" range_v1_drop --start 86 --end 90
    check_errors "missing frame in compressed file" "" -y range_v1_nodd.mkv -o range_nodd --start 100 --end 105
    check_errors "missing frame in compressed file" "" --check range_v1_nodd.mkv --start 100 --end 105
    check_errors "missing frame in compressed file
range/images/f_000100.dpx
range/images/f_000102.dpx" "f_000092" -y range_v1_trunc.mkv -o range_trunc --start 100 --end 102
    check_errors "missing frame in compressed file
range/images/f_000100.dpx
range/images/f_000102.dpx" "f_000092" --check range_v1_trunc.mkv --start 100 --end 102

    # first frame of the image sequence not at time 0 (track starting later, or frames missing at the start): the times are not checked and
    # the frames of the whole track are counted, as without a range of files
    cp range_v1.mkv range_v1_late.mkv && cp range_v1_drop.mkv range_v1_late_drop.mkv || fatal "internal" "cp command failed"
    shift_frames range_v1_late.mkv 200
    shift_frames range_v1_late_drop.mkv 200
    range_names "range/images/f_%06d.dpx" 100 101 102 103 104 105
    check_range "range of files 000100 to 000105, 6 files decoded" "${range_names} range/notes.txt" range_v1_late --start 100 --end 105
    check_range "range of files 000100 to 000105, 6 files decoded" "${range_names} range/notes.txt" range_v1_late -ss 0.5 -t 0.25
    check_check 0 "no issue detected" range_v1_late --start 100 --end 105
    check_errors "missing frame in compressed file" "frame not at the time of its file" -y range_v1_late_drop.mkv -o range_late_drop --start 100 --end 105
    check_errors "missing frame in compressed file" "frame not at the time of its file" --check range_v1_late_drop.mkv --start 100 --end 105

    # same with a first frame later by less than half a frame (timestamps rounded to 1 ms put later frames more than half a frame away)
    mkdir -p range_60/images || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=8x8:rate=24 -frames:v 60 -pix_fmt rgb24 range_60/images/f_%04d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    encode range_60 -framerate 60000/1001
    shift_frames range_60.mkv 8
    range_names "range_60/images/f_%04d.dpx" {5..20}
    check_range "range of files 0005 to 0020, 16 files decoded" "${range_names}" range_60 --start 5 --end 20
    check_check 0 "no issue detected" range_60 --start 5 --end 20
    check_check 0 "no issue detected" range_fast --start 2 --end 30

    # refused, nothing written
    check_refused "invalid --start value" range_v1.mkv --start 9a
    check_refused "invalid --count value" range_v1.mkv --count 0
    check_refused "invalid -t value" range_v1.mkv -t 0
    check_refused "invalid -ss value" range_v1.mkv -ss 1:60
    check_refused "option --count can not be used with --end, both set the end" range_v1.mkv --end 99 --count 2
    check_refused "option -ss can not be used with --start, both set the start" range_v1.mkv --start 90 -ss 1
    check_refused "option -frames:v can not be used with -t, both set the end" range_v1.mkv -t 1 -frames:v 2
    check_refused "no file in the range of files --start 96 --end 97, the image sequence has 28 files, 000086 to 000115" range_v1.mkv --start 96 --end 97
    check_refused "no file in the range of files -ss 2, the image sequence has 28 files" range_v2.mkv -ss 2
    check_refused "option --start is only for the decoding or the check" range_v1.mkv --start 90 --info
    check_refused "option --start is only for the decoding or the check" range_v1.mkv --start 90 --all
    check_refused "option --start can be used with only one input" range_v1.mkv --start 90 range_v2.mkv
    check_refused "option -ss can not be used with a file to encode" range/images/f_000090.dpx -ss 1
    check_errors "option -t is only for the decoding or the check" "invalid" --info range_v1.mkv -t abc

    # options after the output file name of the form "-i input output": also a range of files, never for FFmpeg
    file="-i range_v1.mkv range_output_i --start 114"
    run_rawcooked -y -i range_v1.mkv range_output_i --start 114
    if check_success "range of files rejected" "range of files accepted" ; then
        if [ ! -e range_output_i/range/images/f_000114.dpx ] || [ ! -e range_output_i/range/images/f_000115.dpx ] || [ -e range_output_i/range/images/f_000113.dpx ] ; then
            echo "NOK: ${test}/${file}, not the image files of the range written" >&${fd}
            status=1
        else
            echo "OK: ${test}/${file}, 2 image files written" >&${fd}
        fi
    fi

    # no image sequence, more than one image sequence
    cp range/audio.wav range_wav/ || fatal "internal" "cp command failed"
    cp range/images/f_00008[6-9].dpx range_two/a/ || fatal "internal" "cp command failed"
    cp range/images/f_00009[0-3].dpx range_two/b/ || fatal "internal" "cp command failed"
    encode range_wav
    encode range_two
    check_refused "option --count needs an image sequence, the file has none" range_wav.mkv --count 1
    check_refused "option --start needs only one image sequence, the file has 2" range_two.mkv --start 86

    # encoding of a range of files: a name with digits which is not an image, an empty directory, the gap (96 and 97) not in the range
    source_path="."
    mkdir -p range_enc/empty || fatal "internal" "mkdir command failed"
    cp -R range/images range_enc/ || fatal "internal" "cp command failed"
    echo "notes" >range_enc/notes_000092.txt
    range_names "range_enc/images/f_%06d.dpx" 90 91 92 93 94
    for options in "" "--check" "--hash" "--output-version 2" "--output-version 2 --hash --check" "--all" ; do
        check_encode "range of files 000090 to 000094, 5 files encoded, 23 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc --start 90 --count 5 ${options}
        if [ ! -d "${package}/range_enc/empty" ] ; then
            echo "NOK: ${test}/${file}, empty directory not decoded" >&${fd}
            status=1
        fi
    done
    check_encode "range of files 000090 to 000094, 5 files encoded, 23 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc -start_number 90 --end 94 --framemd5 --framemd5-name range_enc.framemd5
    count=0
    while IFS= read -r line ; do
        if [[ "${line}" == [0-9]* ]] ; then
            count=$((count + 1))
        fi
    done <range_enc.framemd5
    if [ "${count}" -ne 5 ] ; then
        echo "NOK: ${test}/${file}, ${count} frames in the framemd5 file instead of 5" >&${fd}
        status=1
    fi
    for option in -frames:v -vframes -frames ; do
        check_encode "range of files 000090 to 000094, 5 files encoded" "${range_names} range_enc/notes_000092.txt" range_enc --start 000090 ${option} 5
    done
    range_names "range_enc/images/f_%06d.dpx" 92 93
    check_range "range of files 000092 to 000093, 2 files decoded, 3 image files not decoded" "${range_names} range_enc/notes_000092.txt" ${package} --start 92 --count 2

    # start, end, only one file, the whole image sequence; a list of files for FFmpeg only if there are files after the end
    range_names "range_enc/images/f_%06d.dpx" 86 87
    check_encode "range of files 000086 to 000087, 2 files encoded, 26 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc --end 87
    range_names "range_enc/images/f_%06d.dpx" 114 115
    check_encode "range of files 000114 to 000115, 2 files encoded, 26 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc --start 114
    check_encode "range of files 000099, 1 file encoded, 27 image files not encoded" "range_enc/images/f_000099.dpx range_enc/notes_000092.txt" range_enc --start 99 --count 1
    range_names "range_enc/images/f_%06d.dpx" {86..95} {98..115}
    check_encode "range of files 000086 to 000115, 28 files encoded" "${range_names} range_enc/notes_000092.txt" range_enc --accept-gaps --start 1 --end 1000
    check_command "-f concat" "-start_number" range_enc --end 87
    check_command "-start_number 000098" "-f concat" range_enc --start 98

    # gap: just after the range (FFmpeg would read after it), in the range
    range_names "range_enc/images/f_%06d.dpx" 90 91 92 93 94 95
    check_encode "range of files 000090 to 000095, 6 files encoded, 22 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc --start 90 --end 95
    range_names "range_enc/images/f_%06d.dpx" 90 91 92 93 94 95 98 99
    check_encode "range of files 000090 to 000099, 8 files encoded, 20 image files not encoded" "${range_names} range_enc/notes_000092.txt" range_enc --accept-gaps --start 90 --count 8
    check_errors "gap in file names" "" range_enc -o range_gap.mkv --start 90 --count 8
    check_errors "rejected due to --no-accept-gaps" "" -y range_enc -o range_gap.mkv --no-accept-gaps --start 90 --count 8
    if [ -e range_gap.mkv ] ; then
        echo "NOK: ${test}/${file}, file written" >&${fd}
        status=1
    fi

    # times, same files as at decoding: with -framerate, else with the frame rate of the files or 24
    range_names "range_enc/images/f_%06d.dpx" 100 101 102 103 104 105
    check_encode "range of files 000100 to 000105, 6 files encoded" "${range_names} range_enc/notes_000092.txt" range_enc -framerate 24 -ss 0.5 -t 0.25
    check_encode "range of files 000100 to 000105, 6 files encoded" "${range_names} range_enc/notes_000092.txt" range_enc -framerate 24000/1001 -ss 0.5 -to 00:00:00.75
    range_names "range_enc/images/f_%06d.dpx" 98 99 100 101 102 103
    check_encode "range of files 000098 to 000103, 6 files encoded" "${range_names} range_enc/notes_000092.txt" range_enc --start 96 -t 0.25
    range_names "range_time/images/f_%04d.dpx" 502 503
    check_encode "range of files 0502 to 0503, 2 files encoded" "${range_names}" range_time -framerate 24000/1001 -ss 20.9 -to 21.017
    range_names "range_time/images/f_%04d.dpx" 502 503 504
    check_encode "range of files 0502 to 0504, 3 files encoded" "${range_names}" range_time -framerate 24000/1001 -ss 20.9 -to 21.020792
    check_encode "range of files 0502 to 0504, 3 files encoded" "${range_names}" range_time -framerate 24 -ss 20.9 -to 21.017
    check_encode "range of files 0502 to 0504, 3 files encoded" "${range_names}" range_time -ss 20.9 -to 21.017
    range_names "range_time/images/f_%04d.dpx" {1..119}
    check_encode "range of files 0001 to 0119, 119 files encoded, 391 image files not encoded" "${range_names}" range_time -framerate 24000/1001 -t 5
    range_names "range_time/images/f_%04d.dpx" 48 49
    check_range "range of files 0048 to 0049, 2 files decoded" "${range_names}" ${package} -ss 1.961 -to 2.044

    # times, frame rate of the files: the one of the first file of the image sequence, also if it is out of the range
    mkdir -p range_rate/images || fatal "internal" "mkdir command failed"
    cp range_time/images/f_00[0-3]?.dpx range_rate/images/ || fatal "internal" "cp command failed"
    rawcooked -y --file --edit "Frame rate of original=25" range_rate/images/f_0001.dpx </dev/null >/dev/null 2>&1 || fatal "internal" "edit failed"
    range_names "range_rate/images/f_%04d.dpx" 11 12 13 14 15
    check_encode "range of files 0011 to 0015, 5 files encoded, 34 image files not encoded" "${range_names}" range_rate -ss 0.4 -t 0.2
    check_command "-r 25" "-r 24" range_rate -ss 0.4 -t 0.2
    rawcooked -y --edit "Frame rate of original=30" range_rate </dev/null >/dev/null 2>&1 || fatal "internal" "edit failed"
    range_names "range_rate/images/f_%04d.dpx" 16 17 18 19 20 21
    check_encode "range of files 0016 to 0021, 6 files encoded, 33 image files not encoded" "${range_names}" range_rate -ss 0.5 -t 0.2
    check_command "-r 30" "-r 24" range_rate --start 16 --count 6
    range_names "range_rate/images/f_%04d.dpx" 18 19
    check_range "range of files 0018 to 0019, 2 files decoded, 4 image files not decoded" "${range_names}" ${package} -ss 0.067 -to 0.133
    range_names "range_rate/images/f_%04d.dpx" {1..15}
    check_encode "range of files 0001 to 0015, 15 files encoded, 24 image files not encoded" "${range_names}" range_rate -t 0.5
    range_names "range_rate/images/f_%04d.dpx" 13 14 15 16
    check_encode "range of files 0013 to 0016, 4 files encoded, 35 image files not encoded" "${range_names}" range_rate -framerate 24 -ss 0.5 -t 0.2

    # TIFF, and EXR if the FFmpeg version encodes it without loss: end before the last file, so with a list of files for FFmpeg
    mkdir -p range_tif range_exr || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16:rate=25 -frames:v 12 -pix_fmt rgb48le -compression_algo raw range_tif/f_%04d.tif >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    range_names "range_tif/f_%04d.tif" 3 4 5 6 7
    check_encode "range of files 0003 to 0007, 5 files encoded, 7 image files not encoded" "${range_names}" range_tif --start 3 --count 5 --check
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16:rate=25 -frames:v 12 -pix_fmt gbrpf32le -compression none -format half range_exr/f_%04d.exr >/dev/null 2>&1
    run_rawcooked --check range_exr -o range_exr.mkv
    if [ "${cmd_status}" -eq "0" ] ; then
        range_names "range_exr/f_%04d.exr" 3 4 5 6 7
        check_encode "range of files 0003 to 0007, 5 files encoded, 7 image files not encoded" "${range_names}" range_exr --start 3 --count 5 --check
    fi

    # the files out of the range are not read, except the first one
    mkdir -p range_unread || fatal "internal" "mkdir command failed"
    cp -R range_enc/images range_unread/ || fatal "internal" "cp command failed"
    for number in 87 89 95 98 115 ; do
        range_names "range_unread/images/f_%06d.dpx" ${number}
        echo "SDPX" >"${range_names}"
    done
    range_names "range_unread/images/f_%06d.dpx" 90 91 92 93 94
    check_encode "range of files 000090 to 000094, 5 files encoded, 23 image files not encoded" "${range_names}" range_unread --start 90 --end 94

    # form "-i input output": only with a directory as input
    file="-i range_enc range_i.mkv --start 90 --count 3"
    run_rawcooked -i range_enc range_i.mkv --start 90 --count 3
    if check_success "range of files rejected" "range of files accepted" ; then
        run_rawcooked -y range_i.mkv -o range_i
        range_names "range_enc/images/f_%06d.dpx" 90 91 92
        check_written "${range_names} range_enc/notes_000092.txt" range_i
    fi
    check_errors "option --start can not be used with a file to encode" "" -y -i range_enc/images/f_000088.dpx range_i_file.mkv --start 90 --count 3

    # checksum file: refused if it lists files of the image sequence out of the range, also without end of the last line and in BSD format
    mkdir -p range_sum/images || fatal "internal" "mkdir command failed"
    cp range/images/f_00009[0-5].dpx range_sum/images/ && cp range/notes.txt range_sum/ || fatal "internal" "cp command failed"
    pushd range_sum >/dev/null 2>&1
        ${md5cmd} notes.txt images/f_00009[1-3].dpx >../range_sum.md5 || fatal "internal" "md5 command failed"
    popd >/dev/null 2>&1
    cp range_sum.md5 range_sum/sum.md5 || fatal "internal" "cp command failed"
    range_names "range_sum/images/f_%06d.dpx" 91 92 93
    check_encode "range of files 000091 to 000093, 3 files encoded, 3 image files not encoded" "${range_names} range_sum/notes.txt range_sum/sum.md5" range_sum --start 91 --end 93
    check_encode "range of files 000091 to 000093, 3 files encoded, 3 image files not encoded" "${range_names} range_sum/notes.txt range_sum/sum.md5" range_sum --start 91 --end 93 --all
    message="the checksum file range_sum/sum.md5 does not match the range of files, it lists files of the image sequence out of the range"
    check_refused "${message} (e.g. images/f_000091.dpx), this is not supported" range_sum --start 92
    check_refused "${message} (e.g. images/f_000093.dpx), this is not supported" range_sum --end 92
    check_refused "${message}" range_sum --end 92 --all
    read_file sums range_sum.md5
    printf '%s' "${sums}" >range_sum/sum.md5
    check_refused "${message} (e.g. images/f_000093.dpx)" range_sum --end 92
    echo "MD5 (images/f_000095.dpx) = 00112233445566778899aabbccddeeff" >range_sum/sum.md5
    check_refused "${message} (e.g. images/f_000095.dpx)" range_sum --end 92

    # same with empty lines, comments, UTF-8 BOM, CR LF, other algorithms
    hash="00112233445566778899aabbccddeeff"
    for sums in \
        "${hash}  images/f_000091.dpx\n\n${hash}  images/f_000095.dpx\n\n" \
        "# comment\n${hash} *images/f_000095.dpx" \
        "; comment\n\n${hash} *images\\\\f_000095.dpx\n" \
        "Title\n${hash}  f_000095.dpx\n" \
        "\xEF\xBB\xBF${hash}  f_000095.dpx\n" \
        "${hash}  notes.txt\r\n\r\n${hash}  f_000095.dpx\r\n" \
        "MD5 (images/f_000095.dpx) = ${hash}\n\n" \
        "00112233AABBCCDD  f_000095.dpx\n" \
        "${hash}01234567  f_000095.dpx\n" \
        "${hash}${hash}  f_000095.dpx\n" \
        "${hash}${hash}${hash}${hash}  f_000095.dpx\n" \
        "SHA1 (f_000095.dpx) = ${hash}01234567\n" \
        "SHA256(f_000095.dpx)= ${hash}${hash}\n" ; do
        printf "${sums}" >range_sum/sum.md5 || fatal "internal" "write failed"
        check_refused "${message} (e.g. " range_sum --start 91 --end 93
    done

    # text files which are not a checksum file for the image sequence out of the range: attached
    range_names "range_sum/images/f_%06d.dpx" 91 92 93
    for sums in \
        "\n# comment\n${hash}  f_000092.dpx\n\n${hash}  other_000095.dpx\n${hash}  f_000095.tif\n" \
        "f_000095.dpx\n${hash}\n" \
        "0000000000001536  f_000095.dpx\n1536  f_000094.dpx\n${hash}0  f_000094.dpx\n" \
        "The file f_000095.dpx is damaged, its MD5 is\n${hash}  f_000095.dpx\ninstead of the one in the list\n" ; do
        printf "${sums}" >range_sum/sum.md5 || fatal "internal" "write failed"
        check_encode "range of files 000091 to 000093, 3 files encoded, 3 image files not encoded" "${range_names} range_sum/notes.txt range_sum/sum.md5" range_sum --start 91 --end 93
    done

    # encoding of a range of files refused, nothing written
    mkdir -p range_text range_mkv || fatal "internal" "mkdir command failed"
    echo "text" >range_text/notes.txt
    cp -R range_enc/images range_mkv/ && cp range_24.mkv range_mkv/a.mkv || fatal "internal" "cp command failed"
    check_refused "option --start can not be used with the audio file range/audio.wav, an audio file is not cut" range --start 90
    check_refused "option --start can not be used with the audio file range/audio.wav" range --start 90 --check
    check_refused "option -t can not be used with the audio file range/audio.wav" range -t 1
    check_refused "option --start needs an image sequence to encode, the input has none" range_wav --start 90
    check_refused "option --count needs only one image sequence to encode, range_two/b/f_000090.dpx is another file to encode" range_two --count 1
    check_refused "option --count needs only one image sequence to encode, range_mkv/a.mkv is a Matroska file" range_mkv --count 1
    check_refused "option --count needs an image sequence to encode, the input has none" range_text --count 1
    check_refused "no file in the range of files --start 96 --end 97, the image sequence has 28 files, 000086 to 000115" range_enc --start 96 --end 97
    check_refused "no file in the range of files -ss 2, the image sequence has 28 files" range_enc -ss 2
    check_refused "option --count can not be used with a file to encode" range_enc/images/f_000090.dpx --count 2
    check_refused "option --count can not be used with a file to encode" range_enc/images/f_000090.dpx --file --count 2
    check_refused "option --count can be used with only one input" range_enc --count 2 range_two
    check_refused "option --count can be used only for the encoding" range_enc --count 2 --info
    check_refused "option --count can be used only for the encoding" range_enc --count 2 --no-encode
    check_refused "option -t can be used only for the encoding" range_enc -t 1 --no-encode
    check_refused "option -frames:v can be used with only one input" range_enc -frames:v 2 range_two
    check_refused "invalid -t value" range_enc -t abc
    check_refused "option -ss can not be used with -ss, both set the start" range_enc -ss 1 -ss 2

    # edit of a range of files: the files of the range are the files of an edit of all the files, the other files are the source files and
    # are not newer than them, nothing else is written (e.g. backup files of the files written again); a refused edit writes nothing
    edit_options=(-y --edit "Project name=%FramePosition%/%FrameCount%" --edit "User defined data=%FileName%")
    mkdir -p range_edit_all || fatal "internal" "mkdir command failed"
    cp -R range range_edit_all/ || fatal "internal" "cp command failed"
    rawcooked "${edit_options[@]}" range_edit_all/range </dev/null >/dev/null 2>&1 || fatal "internal" "edit of all the files failed"
    touch -t 202001010000 "${temp_path}/edit_time" || fatal "internal" "touch command failed"
    edit_sources=(range/audio.wav range/notes.txt range/images/*.dpx)
    edit_count="${#edit_sources[@]}"
    check_edit "range of files 000090 to 000099, 8 files edited, 20 image files not edited" "90 91 92 93 94 95 98 99" --start 90 --count 8
    check_edit "range of files 000086 to 000087, 2 files edited, 26 image files not edited" "86 87" --end 87
    check_edit "range of files 000100 to 000105, 6 files edited, 22 image files not edited" "100 101 102 103 104 105" -start_number 100 --end 105
    for option in -frames:v -vframes -frames ; do
        check_edit "range of files 000114 to 000115, 2 files edited, 26 image files not edited" "114 115" --start 114 ${option} 5
    done
    rm -fr range_edit
    mkdir -p range_edit && cp -R range range_edit/ || fatal "internal" "cp command failed"
    check_edit_refused "no file in the range of files --start 96 --end 97, the image sequence has 28 files, 000086 to 000115" range_edit/range --start 96 --end 97
    check_edit_refused "option -ss can not be used with --edit, the frame rate of the files is not known, use --start instead" range_edit/range -ss 1
    check_edit_refused "option -t can not be used with --edit, the frame rate of the files is not known, use --count instead" range_edit/range --start 90 -t 1
    check_edit_refused "option -to can not be used with --edit, the frame rate of the files is not known, use --end or --count instead" range_edit/range -to 1
    check_edit_refused "option --count can not be used with --end, both set the end" range_edit/range --end 99 --count 2
    check_edit_refused "option --start can be used with --edit only if the files are only edited" range_edit/range --start 90 --conch
    check_edit_refused "option --start can be used with only one input" range_edit/range --start 90 range_two
    check_edit_refused "option --end needs only one image sequence to edit" range_two --end 90
    compute_checksums "${edit_sources[@]}" "${edit_sources[@]/#/range_edit/}" || fatal "internal" "md5 command failed"
    for ((i = 0; i < edit_count; i++)) ; do
        if [ "${checksums[i]}" != "${checksums[i + edit_count]}" ] ; then
            echo "NOK: ${test}/range --edit, ${edit_sources[i]} changed by a refused edit" >&${fd}
            status=1
        fi
    done

    # a DPX file half written by an interrupted edit, restored from its backup only when it is read: in another directory (another file to
    # edit), or in the image sequence and out of the range
    mkdir -p range_half/z range_half_seq || fatal "internal" "mkdir command failed"
    cp -R range/images range_half/ && cp -R range/images range_half_seq/ || fatal "internal" "cp command failed"
    cp range/images/f_000086.dpx range_half/z/b.dpx.rawcooked.orig && cp range/images/f_000086.dpx range_half/z/b.dpx || fatal "internal" "cp command failed"
    cp range/images/f_000100.dpx range_half_seq/images/f_000100.dpx.rawcooked.orig || fatal "internal" "cp command failed"
    echo "7e52527e" | xxd -r -p - range_half/z/b.dpx || fatal "internal" "file patching failed"
    echo "7e52527e" | xxd -r -p - range_half_seq/images/f_000100.dpx || fatal "internal" "file patching failed"
    check_edit_refused "b.dpx is another file to edit" range_half --start 90 --end 91
    check_edit_refused "f_000100.dpx is half written by an interrupted edit and is out of the range of files" range_half_seq --start 90 --end 91

    # same at encoding: restored as without a range of files if it is in the range or if it is the first file, else refused
    check_refused "range_half_seq/images/f_000100.dpx is half written by an interrupted edit and is out of the range of files" range_half_seq --start 90 --end 91
    check_errors "is half written" "is another file to encode" -n range_half_seq -o range_half_seq.mkv --start 99 --count 3
    if [ ! -e range_half_seq/images/f_000100.dpx.rawcooked.orig ] || [ -e range_half_seq.mkv ] ; then
        echo "NOK: ${test}/${file}, backup file deleted or file written" >&${fd}
        status=1
    fi
    range_names "range_half_seq/images/f_%06d.dpx" 99 100 101
    check_encode "range of files 000099 to 000101, 3 files encoded, 25 image files not encoded" "${range_names}" range_half_seq -y --start 99 --count 3
    cp range/images/f_000086.dpx range_half_seq/images/f_000086.dpx.rawcooked.orig || fatal "internal" "cp command failed"
    echo "7e52527e" | xxd -r -p - range_half_seq/images/f_000086.dpx || fatal "internal" "file patching failed"
    check_errors "range_half_seq/images/f_000086.dpx is half written by an interrupted edit and is not restored" "" -n range_half_seq -o range_half_seq.mkv --start 99 --count 3
    check_encode "range of files 000099 to 000101, 3 files encoded, 25 image files not encoded" "${range_names}" range_half_seq -y --start 99 --count 3
    for number in 86 100 ; do
        printf -v name "images/f_%06d.dpx" ${number}
        if ! cmp -s "range/${name}" "range_half_seq/${name}" || [ -e "range_half_seq/${name}.rawcooked.orig" ] ; then
            echo "NOK: ${test}/${file}, ${name} not restored" >&${fd}
            status=1
        fi
    done
    check_refused "range_half/z/b.dpx is another file to encode" range_half --start 90 --end 91
    if ! contains "restored from its backup" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, restored file not listed: ${cmd_stderr}" >&${fd}
        status=1
    fi

    # first file of the range not a keyframe; decoders
    package_suffix="_gop"
    encode range/images -g 5
    package_suffix=
    check_refused "the range of files can not start with images/f_000087.dpx, its frame is not a keyframe" images_gop.mkv --start 87
    source_path="range"
    range_names "images/f_%06d.dpx" 91 92 93 94 95 98 99
    decoders="internal"
    run_rawcooked --decoder ffmpeg --version
    if [ "${cmd_status}" -eq "0" ] ; then
        decoders="${decoders} ffmpeg internal+ffmpeg"
    fi
    for decoder in ${decoders} ; do
        check_range "range of files 000091 to 000099, 7 files decoded, 21 image files not decoded" "${range_names}" images_gop --decoder ${decoder} --start 91 --count 7
    done

    # frame numbers with more digits (9 to 10)
    mkdir -p range_digits || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16:rate=24 -frames:v 5 -pix_fmt rgb24 -start_number 8 range_digits/frame%d.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    encode range_digits
    source_path="."
    check_range "range of files 9 to 10, 2 files decoded, 3 image files not decoded" "range_digits/frame9.dpx range_digits/frame10.dpx" range_digits --start 9 --end 10
    range_names "range_digits/frame%d.dpx" 10 11 12
    check_encode "range of files 10 to 12, 3 files encoded, 2 image files not encoded" "${range_names}" range_digits --start 10
    range_names "range_digits/frame%d.dpx" 9 10
    check_encode "range of files 9 to 10, 2 files encoded, 3 image files not encoded" "${range_names}" range_digits --start 9 --count 2
    range_names "range_digits/frame%d.dpx" 9 10 11 12
    check_encode "range of files 9 to 12, 4 files encoded, 1 image file not encoded" "${range_names}" range_digits --start 9
    check_encode "range of files 8 to 9, 2 files encoded, 3 image files not encoded" "range_digits/frame8.dpx range_digits/frame9.dpx" range_digits --end 9

    # package of a previous version
    source_path="BuggyPackages/CompatibleVersion/RAWcooked_18.10.1"
    check_range "range of files 1, 1 file decoded" "directory/1.dpx directory/a directory/empty directory/hashes.md5" "${source_path}/18.10.1.20200219all" --start 1

    clean
popd >/dev/null 2>&1

exit ${status}
