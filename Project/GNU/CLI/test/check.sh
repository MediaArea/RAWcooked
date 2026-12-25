#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="check"

# local helper functions
# size as in the statistics
size_text() {
    awk -v size="${1}" 'BEGIN {
        if (size < 1024) {
            printf("%d %s", size, size == 1 ? "byte" : "bytes")
            exit
        }
        split("KiB MiB GiB TiB PiB", units, " ")
        value = size / 1024
        for (unit = 1; value >= 999.5 && unit < 5; unit++)
            value /= 1024
        printf("%.*f %s", value < 9.995 ? 2 : (value < 99.95 ? 1 : 0), value, units[unit])
    }'
}

# sizes in the statistics: first name, first size, second name, second size, size of the compressed file, size of the uncompressed files
check_sizes() {
    local expected="Info: ${1} size: $(size_text ${2}), ${3} size: $(size_text ${4}), compression ratio: $(awk -v a="${5}" -v b="${6}" 'BEGIN { printf("%.1f", a / b * 100) }')%."
    if ! [[ "${cmd_stdout}" == *"${expected}"* ]] || [[ "${cmd_stdout#*compression ratio}" == *"compression ratio"* ]] ; then
        echo "NOK: ${test}/${file}, sizes not as expected in the statistics (${expected}): ${cmd_stdout}" >&${fd}
        status=1
    fi
}

check_no_sizes() {
    if [[ "${cmd_stdout}${cmd_stderr}" == *"compression ratio"* ]] ; then
        echo "NOK: ${test}/${file}, unexpected sizes: ${cmd_stdout}${cmd_stderr}" >&${fd}
        status=1
    fi
}

find() {
    local old="${1}" len="$((${#1} / 2))" file="${2}" size="$(${fsize} ${2})" occurence="${3}" chunk_size=256 pos=0 found=0
    while ((pos < size)) ; do
        local chunk="$(xxd -u -p -c ${chunk_size} -l ${chunk_size} -s ${pos} ${file})"
        local prefix="${chunk%%${old}*}"

        if ((${#prefix} < ${#chunk})) ; then
            ((pos += ${#prefix} / 2))
            ((found += 1))
            if ((found == occurence)) ; then
                break
            fi
            ((pos += len))
            continue
        fi
        ((pos += chunk_size - len + 1))
    done

    ((found == occurence)) && return 0

    return 1
}

find_and_replace() {
    local old="${1}" new="${2}" len="$((${#1} / 2))" file="${3}" size="$(${fsize} ${3})" occurence="${4}" chunk_size=256 pos=0 found=0
    while ((pos < size)) ; do
        local chunk="$(xxd -u -p -c ${chunk_size} -l ${chunk_size} -s ${pos} ${file})"
        local prefix="${chunk%%${old}*}"

        if ((${#prefix} < ${#chunk})) ; then
            ((pos += ${#prefix} / 2))
            ((found += 1))
            if ((found == occurence)) ; then
                break
            fi
            ((pos += len))
            continue
        fi
        ((pos += chunk_size - len + 1))
    done

    ((found == occurence)) || fatal "internal" "pattern not found"

    (echo "${new}" | xxd -r -p -l ${len} -s ${pos} - ${file}) || fatal "internal" "file patching failed"
}

find_and_truncate() {
    local pattern="${1}" len="$((${#1} / 2))" file="${2}" size="$(${fsize} ${2})" occurence="${3}" chunk_size=256 pos=0 found=0
    while ((pos < size)) ; do
        local chunk="$(xxd -u -p -c ${chunk_size} -l ${chunk_size} -s ${pos} ${file})"
        local prefix="${chunk%%${pattern}*}"

        if ((${#prefix} < ${#chunk})) ; then
            ((pos += ${#prefix} / 2))
            ((found += 1))
            if ((found == occurence)) ; then
                break
            fi
            ((pos += len))
            continue
        fi
        ((pos += chunk_size - len + 1))
    done

    ((found == occurence)) || fatal "internal" "pattern not found"
    head -c ${pos} "${file}" >"${file}.new" || fatal "internal" "head command failed"
    mv -f "${file}.new" "${file}" || fatal "internal" "mv command failed"
}

pushd "${files_path}" >/dev/null 2>&1
    # conformance check alone, checksum file with the audio files or the AVI (each one is a file for a whole track or for all the tracks)
    file="check_conch"
    mkdir -p "${file}_audio" "${file}_avi" || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -r 1 -t 2 -start_number 1 "${file}_audio/%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i sine=duration=1 -write_peak on "${file}_audio/audio.wav" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i sine=duration=1 "${file}_audio/audio.aiff" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    cp "Formats/AVI/Flavors/v210_48000_16_1_S_LE/v210_48000_16_1_S_LE.avi" "${file}_avi/video.avi" || fatal "internal" "cp command failed"
    for source in "${file}_audio" "${file}_avi" ; do
        pushd "${source}" >/dev/null 2>&1
            ${md5cmd} * > "${temp_path}/conch.md5" || fatal "internal" "md5 command failed"
        popd >/dev/null 2>&1
        for hash in "--no-hash" "--hash" ; do
            # right checksums
            cp "${temp_path}/conch.md5" "${source}/video.md5" || fatal "internal" "cp command failed"
            run_rawcooked -y ${hash} "${source}" -o "${file}.mkv"
            check_success "failed to generate mkv from ${source}" "mkv generated from ${source}"
            run_rawcooked --conch "${file}.mkv"
            rm -f "${file}.mkv"
            check_success "conformance check of ${source} (${hash}) failed" "conformance check of ${source} (${hash}) succeeded"

            # wrong checksums and a missing file
            sed -E 's/^[0-9a-f]{32}/00000000000000000000000000000000/' "${temp_path}/conch.md5" > "${source}/video.md5"
            echo "00000000000000000000000000000000  missing.wav" >> "${source}/video.md5"
            run_rawcooked -y ${hash} "${source}" -o "${file}.mkv"
            check_success "failed to generate mkv from ${source}" "mkv generated from ${source}"
            run_rawcooked --conch "${file}.mkv"
            rm -f "${file}.mkv"
            if check_failure "wrong checksums of ${source} (${hash}) rejected" "wrong checksums of ${source} (${hash}) accepted" ; then
                for name in $(sed -E 's/^[0-9a-f]{32} [ *]?//' "${temp_path}/conch.md5") ; do
                    if ! contains "${source}/${name}" "${cmd_stderr%%listed in hash file but not present*}" ; then
                        echo "NOK: ${test}/${source} (${hash}), wrong checksum of ${name} not reported: ${cmd_stderr}" >&${fd}
                        status=1
                    fi
                done
                if ! contains "listed in hash file but not present"$'.\n'"       ${source}/missing.wav" "${cmd_stderr}" ; then
                    echo "NOK: ${test}/${source} (${hash}), only missing.wav should be reported as missing: ${cmd_stderr}" >&${fd}
                    status=1
                fi
            fi
        done
    done

    directory="${test}"
    file="${test}.mkv"

    mkdir "${directory}"|| fatal "internal" "mkdir command failed"

    # generate SD frame
    ffmpeg -nostdin -f lavfi -i color=c=black:size=360x4 -vframes 1 -start_number 0 "${directory}/sd.dpx" >/dev/null 2>&1|| fatal "internal" "ffmpeg command failed"

    run_rawcooked -y -level 0 "${directory}"
    check_failure "options rejected" "options accepted"
    run_rawcooked -y -level 0 -slices 1 "${directory}"
    check_success "options rejected" "options accepted"
    run_rawcooked -y -level 0 -slices 4 "${directory}"
    check_failure "options rejected" "options accepted"
    run_rawcooked -y -level 3 "${directory}"
    check_success "options rejected" "options accepted"
    run_rawcooked -y -level 3 -slices 1 "${directory}"
    check_failure "options rejected" "options accepted"
    run_rawcooked -y -level 3 -slices 4 "${directory}"
    check_success "options rejected" "options accepted"

    # check after encoding of a file with a directory in its name
    run_rawcooked -y --check --file "${directory}/sd.dpx"
    check_success "test failed on file with relative path" "test succeeded on file with relative path"
    run_rawcooked -y --check --file "${files_path}/${directory}/sd.dpx"
    check_success "test failed on file with absolute path" "test succeeded on file with absolute path"

    # offset to data of the image element not same as offset to image data, accepted only with the check after encoding
    offset="00070000" # Little endian
    if [ "$(xxd -p -l 4 "${directory}/sd.dpx")" == "53445058" ] ; then
        offset="00000700" # Big endian
    fi
    (echo "${offset}" | xxd -r -p -l 4 -s 808 - "${directory}/sd.dpx") || fatal "internal" "file patching failed"
    run_rawcooked -y --file "${directory}/sd.dpx"
    check_failure "file with incoherent offsets to data rejected without check" "file with incoherent offsets to data accepted without check"
    run_rawcooked -y --check --file "${directory}/sd.dpx"
    check_success "file with incoherent offsets to data rejected with check" "file with incoherent offsets to data accepted with check"

    rm -r "${directory}"|| fatal "internal" "rm command failed"

    mkdir "${directory}"|| fatal "internal" "mkdir command failed"

    # generate video and attachment source directory
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -t 1 -start_number 0 "${directory}/%03d.dpx" >/dev/null 2>&1|| fatal "internal" "ffmpeg command failed"
    echo "a" > "${directory}/attachment"

    run_rawcooked -y "${directory}"
    check_success "failed to generate mkv" "mkv generated"

    cp -f "${file}" "${file}.orig" || fatal "internal" "cp command failed"

    # valid mkv with each io method
    io_methods="mmap fstream fopen open"
    if [ -n "${WINDOWS}" ] ; then
        io_methods+=" createfile"
    fi
    for io in ${io_methods} ; do
        run_rawcooked --io ${io} --check "${file}"
        check_success "test failed on valid mkv with --io ${io}" "test succeeded on valid mkv with --io ${io}"
    done
    run_rawcooked --io unknown --check "${file}"
    check_failure "unknown io value rejected" "unknown io value accepted"

    # valid mkv
    run_rawcooked --check "${file}" -o ./
    check_success "test failed on valid mkv with output set to source directory" "test succeeded on valid mkv with output set to source directory"
    run_rawcooked --check "${file}"
    check_success "test failed on valid mkv" "test succeeded on valid mkv"

    # output set to the directory of the source files itself, instead of the directory which contains it
    top_info="Info: Files are compared with the ones in "
    for output in ./ "${directory}" "${directory}/" "./${directory}//" "${files_path}/${directory}" "${directory}/." ; do
        run_rawcooked --check "${file}" -o "${output}"
        check_success "test failed on valid mkv with output set to ${output}" "test succeeded on valid mkv with output set to ${output}"
        if [ "${output}" == "./" ] ; then
            if contains "${top_info}" "${cmd_stdout}" ; then
                echo "NOK: ${test}/${file}, unexpected directory with output set to ${output}: ${cmd_stdout}" >&${fd}
                status=1
            fi
        elif ! contains "${top_info}" "${cmd_stdout}" || ! contains "${directory} itself, as it is the top directory of the stored names." "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, compared directory is not shown with output set to ${output}: ${cmd_stdout}" >&${fd}
            status=1
        fi
    done

    # only the missing files are reported
    mv "${directory}/003.dpx" "${directory}/attachment" ./ || fatal "internal" "mv command failed"
    run_rawcooked --check "${file}" -o "${directory}"
    check_failure "test failed on missing files with output set to the source directory itself" "test succeeded on missing files with output set to the source directory itself"
    if ! contains "${directory}/003.dpx" "${cmd_stderr}" || ! contains "${directory}/attachment" "${cmd_stderr}" || contains "000.dpx" "${cmd_stderr}" || ! contains "${top_info}" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, wrong list of missing files or directory not shown: ${cmd_stdout} ${cmd_stderr}" >&${fd}
        status=1
    fi
    mv 003.dpx attachment "${directory}/" || fatal "internal" "mv command failed"

    # only the modified file is reported (same size), also with the other version of the output and with a range of files
    run_rawcooked -y --output-version 2 "${directory}" -o "${test}_v2.mkv"
    check_success "failed to generate mkv with --output-version 2" "mkv generated with --output-version 2"
    # result expected with the options, "" if there is no issue, else the name of the only file reported
    check_top() {
        local name="${1}"
        shift
        run_rawcooked --check "${@}" -o "${directory}"
        if [ -z "${name}" ] ; then
            check_success "test failed on valid source files with ${*} and output set to the source directory itself" "test succeeded on valid source files with ${*} and output set to the source directory itself"
        else
            check_failure "test failed on modified ${name} with ${*} and output set to the source directory itself" "test succeeded on modified ${name} with ${*} and output set to the source directory itself"
            if ! contains "${directory}/${name}" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, modified ${name} not reported with ${*}: ${cmd_stderr}" >&${fd}
                status=1
            fi
        fi
        local other
        for other in 000.dpx 003.dpx 004.dpx attachment ; do
            if [ "${other}" != "${name}" ] && contains "${directory}/${other}" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, ${other} reported with ${*}: ${cmd_stderr}" >&${fd}
                status=1
            fi
        done
        if ! contains "${top_info}" "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, compared directory is not shown with ${*}: ${cmd_stdout}" >&${fd}
            status=1
        fi
    }
    check_top "" "${test}_v2.mkv"
    check_top "" "${file}" --start 3 --end 5
    mv "${directory}/003.dpx" "${directory}/attachment" ./ || fatal "internal" "mv command failed"
    cp attachment "${directory}/" || fatal "internal" "cp command failed"
    cp 003.dpx "${directory}/" || fatal "internal" "cp command failed"
    pos="$(($(${fsize} 003.dpx) - 100))" # In the image content
    byte="00"
    if [ "$(xxd -p -s "${pos}" -l 1 003.dpx)" == "00" ] ; then
        byte="01"
    fi
    (echo "${byte}" | xxd -r -p -l 1 -s "${pos}" - "${directory}/003.dpx") || fatal "internal" "file patching failed"
    check_top 003.dpx "${file}"
    check_top 003.dpx "${test}_v2.mkv"
    check_top 003.dpx "${file}" --start 3 --end 5
    check_top "" "${file}" --start 4 --end 5
    cp 003.dpx "${directory}/" || fatal "internal" "cp command failed"
    echo "b" > "${directory}/attachment"
    check_top attachment "${file}"
    check_top attachment "${test}_v2.mkv"
    check_top attachment "${file}" --start 3 --end 5
    mv 003.dpx attachment "${directory}/" || fatal "internal" "mv command failed"

    # another case of the name: only if it is the same directory for the file system
    upper="$(echo "${directory}" | tr "a-z" "A-Z")"
    if [ -n "${WINDOWS}" ] && [ -e "${upper}/000.dpx" ] ; then
        run_rawcooked --check "${file}" -o "${upper}"
        check_success "test failed on valid mkv with output set to ${upper}" "test succeeded on valid mkv with output set to ${upper}"
        if ! contains "${top_info}${upper} itself" "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, compared directory is not shown with output set to ${upper}: ${cmd_stdout}" >&${fd}
            status=1
        fi
    fi
    mkdir "${test}_case" || fatal "internal" "mkdir command failed"
    if [ -z "${WINDOWS}" ] || MSYS_NO_PATHCONV=1 fsutil.exe file setCaseSensitiveInfo "$(cygpath -w "${PWD}/${test}_case")" enable >/dev/null 2>&1 ; then
        cp -r "${directory}" "${test}_case/${directory}" || fatal "internal" "cp command failed"
        if mkdir "${test}_case/${upper}" 2>/dev/null ; then # Else the file system ignores the case
            cp "${directory}/"* "${test}_case/${upper}/" || fatal "internal" "cp command failed"
            echo "b" > "${test}_case/${upper}/attachment"
            run_rawcooked --check "${file}" -o "${test}_case/${upper}"
            check_failure "test failed with output set to another directory whose name differs by its case" "test succeeded with output set to another directory whose name differs by its case"
            if contains "${top_info}" "${cmd_stdout}" ; then
                echo "NOK: ${test}/${file}, unexpected directory with output set to ${test}_case/${upper}: ${cmd_stdout}" >&${fd}
                status=1
            fi
        fi
    fi
    rm -r "${test}_case" || fatal "internal" "rm command failed"

    # directories without the source files, the second one has the name of their directory
    mkdir -p "${test}_other/${directory}" || fatal "internal" "mkdir command failed"
    for output in "${test}_other" "${test}_other/${directory}" "${test}_none/${directory}" ; do
        run_rawcooked --check "${file}" -o "${output}"
        check_failure "test failed with output set to ${output}" "test succeeded with output set to ${output}"
        if contains "${top_info}" "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, unexpected directory with output set to ${output}: ${cmd_stdout}" >&${fd}
            status=1
        fi
    done

    # source files in another directory than the one with the same name as the output
    mv "${directory}" "${test}_source" || fatal "internal" "mv command failed"
    run_rawcooked --check "${file}" -o "${test}_source"
    check_failure "test failed with output set to a renamed source directory" "test succeeded with output set to a renamed source directory"
    mv "${test}_source" "${directory}" || fatal "internal" "mv command failed"

    # no change for the decoding, the files are written in a sub-directory
    run_rawcooked -y "${file}" -o "${directory}"
    check_success "mkv decoding failed with output set to the source directory" "mkv decoded with output set to the source directory"
    if [ ! -e "${directory}/${directory}/000.dpx" ] || [ ! -e "${directory}/${directory}/attachment" ] ; then
        echo "NOK: ${test}/${file}, files are not decoded in ${directory}/${directory}" >&${fd}
        status=1
    fi

    # source files in both places, the sub-directory of the output is used
    echo "b" > "${directory}/${directory}/attachment"
    run_rawcooked --check "${file}" -o "${directory}"
    check_failure "test failed with a modified file in the sub-directory of the output" "test succeeded with a modified file in the sub-directory of the output"

    # also if the files of the sub-directory are not in the range of files
    rm "${directory}/${directory}/attachment" "${directory}/${directory}/"00[3-5].dpx || fatal "internal" "rm command failed"
    run_rawcooked --check "${file}" -o "${directory}" --start 3 --end 5
    check_failure "test failed with a range of files missing in the sub-directory of the output" "test succeeded with a range of files missing in the sub-directory of the output"
    rm -r "${directory:?}/${directory}" "${test}_other" || fatal "internal" "rm command failed"

    # name without directory
    cp "${directory}/000.dpx" "${test}_file.dpx" || fatal "internal" "cp command failed"
    run_rawcooked -y --file "${test}_file.dpx" -o "${test}_file.mkv"
    check_success "failed to generate mkv from a file" "mkv generated from a file"
    run_rawcooked --check "${test}_file.mkv" -o ./
    check_success "test failed on mkv without directory in the names" "test succeeded on mkv without directory in the names"
    run_rawcooked --check "${test}_file.mkv" -o "${directory}"
    check_failure "test failed on mkv without directory in the names and output set to another directory" "test succeeded on mkv without directory in the names and output set to another directory"

    # durations in the statistics
    run_rawcooked --show-stats --check "${file}"
    if check_success "test failed on valid mkv with statistics" "test succeeded on valid mkv with statistics" ; then
        duration="[0-9][0-9]:[0-9][0-9]:[0-9][0-9][.][0-9][0-9][0-9]"
        decoding_pattern="Info: Decoding: [^"$'\n'"]* in ${duration}"
        total_pattern="Info: Total duration: ${duration}[.]"
        if ! [[ "${cmd_stdout}" =~ ${decoding_pattern} ]] || ! [[ "${cmd_stdout}" =~ ${total_pattern} ]] ; then
            echo "NOK: ${test}/${file}, durations missing in the statistics: ${cmd_stdout}" >&${fd}
            status=1
        fi
    fi

    # sizes in the statistics
    files_size="$(cat "${directory}"/* | wc -c)"
    stats_file="${directory}.stats.mkv"
    run_rawcooked --show-stats --check "${file}"
    if check_success "test failed on valid mkv with sizes" "test succeeded on valid mkv with sizes" ; then
        check_sizes "Compressed" "$(${fsize} "${file}")" "decoded" "${files_size}" "$(${fsize} "${file}")" "${files_size}"
    fi
    run_rawcooked --check "${file}"
    check_no_sizes
    for version in 1 2 ; do
        rm -f "${stats_file}"
        run_rawcooked -y --show-stats --output-version ${version} --check "${directory}" -o "${stats_file}"
        if check_success "failed to generate mkv with statistics" "mkv generated with statistics" ; then
            check_sizes "Input" "${files_size}" "output" "$(${fsize} "${stats_file}")" "$(${fsize} "${stats_file}")" "${files_size}"
        fi
        run_rawcooked -y --show-stats "${stats_file}" -o "${directory}.stats"
        if check_success "failed to decode mkv with statistics" "mkv decoded with statistics" ; then
            check_sizes "Compressed" "$(${fsize} "${stats_file}")" "decoded" "${files_size}" "$(${fsize} "${stats_file}")" "${files_size}"
        fi
        rm -fr "${directory}.stats"
    done
    run_rawcooked -y --show-stats "${stats_file}" -to 5 -o "${directory}.stats"
    check_success "failed to decode a range with statistics" "range decoded with statistics"
    check_no_sizes
    rm -fr "${directory}.stats" "${stats_file}"
    run_rawcooked -y --show-stats -d "${directory}" -o "${stats_file}"
    check_no_sizes
    run_rawcooked -y "${directory}" -o "${stats_file}"
    check_success "failed to generate mkv without statistics" "mkv generated without statistics"
    check_no_sizes
    rm -f "${stats_file}"

    # sizes in the statistics, WAV with a chunk after its audio data and AVI (one file for all the tracks)
    ffmpeg -nostdin -f lavfi -i sine=duration=1 -write_peak on "${directory}.stats.wav" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    cp "Formats/AVI/Flavors/v210_48000_16_1_S_LE/v210_48000_16_1_S_LE.avi" "${directory}.stats.avi" || fatal "internal" "cp command failed"
    for source in "${directory}.stats.wav" "${directory}.stats.avi" ; do
        source_size="$(${fsize} "${source}")"
        run_rawcooked -y --show-stats "${source}" -o "${stats_file}"
        if check_success "failed to generate mkv from ${source} with statistics" "mkv generated from ${source} with statistics" ; then
            check_sizes "Input" "${source_size}" "output" "$(${fsize} "${stats_file}")" "$(${fsize} "${stats_file}")" "${source_size}"
        fi
        run_rawcooked --show-stats --check "${stats_file}"
        if check_success "failed to check ${source} with statistics" "${source} checked with statistics" ; then
            check_sizes "Compressed" "$(${fsize} "${stats_file}")" "decoded" "${source_size}" "$(${fsize} "${stats_file}")" "${source_size}"
        fi
        run_rawcooked -y --show-stats "${stats_file}" -o "${directory}.stats"
        if check_success "failed to decode ${source} with statistics" "${source} decoded with statistics" ; then
            check_sizes "Compressed" "$(${fsize} "${stats_file}")" "decoded" "$(${fsize} "${directory}.stats/${source}")" "$(${fsize} "${stats_file}")" "${source_size}"
        fi
        # not all the content is decoded by the conformance check alone
        run_rawcooked --show-stats --conch "${stats_file}"
        check_success "conformance check of ${source} failed" "conformance check of ${source} succeeded"
        check_no_sizes
        rm -fr "${directory}.stats" "${stats_file}" "${source}"
    done

    # missing video frames
    cp -f "${file}.orig" "${file}" || fatal "internal" "mv command failed"

    find_and_truncate "1F43B675" "${file}" 1
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing video frames (first occurence) and output set to source directory" "test succeeded on mkv with missing video frames (first occurence) and output set to source directory"
    run_rawcooked --check "${file}"
    check_failure "test failed on mkv with missing video frames (first occurence)" "test succeeded on mkv with missing video frames (first occurence)"

    cp -f "${file}.orig" "${file}" || fatal "internal" "mv command failed"

    find_and_truncate "1F43B675" "${file}" 2
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing video frames (second occurence) and output set to source directory" "test succeeded on mkv with missing video frames (second occurence) and output set to source directory"
    run_rawcooked --check "${file}"
    check_failure "test failed on mkv with missing video frames (second occurence)" "test succeeded on mkv with missing video frames (second occurence)"

    # missing attachment
    cp -f "${file}.orig" "${file}" || fatal "internal" "mv command failed"

    if find "61A70100" "${file}" 1 ; then
        find_and_replace "61A70100" "EC80EC02" "${file}" 1
    else
        find_and_replace "61A7" "42EC" "${file}" 1
    fi
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing attachment and output set to source directory" "test succeeded on mkv with missing attachment and output set to source directory"
    run_rawcooked --check "${file}"
    check_failure "test failed on mkv mkv with missing attachment" "test missing on mkv with modified attachment"

    # missing reversibility file
    cp -f "${file}.orig" "${file}" || fatal "internal" "mv command failed"

    if find "61A70100" "${file}" 2 ; then
        find_and_replace "61A70100" "EC80EC02" "${file}" 2
    else
        find_and_replace "61A7" "42EC" "${file}" 2
    fi
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing reversibility file and output set to source directory" "test succeeded on mkv with missing reversibility file and output set to source directory"
    run_rawcooked --check "${file}"
    check_failure "test failed on mkv mkv with missing reversibility file" "test succeeded on mkv with missing reversibility file"

    # missing attachment in source directory
    rm -f "${directory}/attachment" || fatal "internal" "rm command failed"
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing attachment in source directory" "test succeeded on mkv with missing attachment in source directory"

    # generate audio only source directory
    rm -f "${directory}/*" "${file}" "${file}.orig" || fatal "internal" "rm command failed"
    ffmpeg -nostdin -f lavfi -i anoisesrc=duration=60 "${directory}/audio.wav" >/dev/null 2>&1|| fatal "internal" "ffmpeg command failed"

    run_rawcooked -y "${directory}"
    check_success "failed to generate mkv" "mkv generated"

    cp -f "${file}" "${file}.orig" || fatal "internal" "cp command failed"

    # missing audio frames
    cp -f "${file}.orig" "${file}" || fatal "internal" "mv command failed"

    find_and_truncate "1F43B675" "${file}" 1
    run_rawcooked --check "${file}" -o ./
    check_failure "test failed on mkv with missing audio frames (first occurence) and output set to source directory" "test succeeded on mkv with missing audio frames (first occurence) and output set to source directory"
    run_rawcooked --check "${file}"
    check_failure "test failed on mkv with missing audio frames (first occurence)" "test succeeded on mkv with missing audio frames (first occurence)"

    # output file name without encoding: the file is checked if it exists, else a message says why it is not created
    cp -f "${file}.orig" "${file}" || fatal "internal" "cp command failed"
    for option in --info --conch --no-encode ; do
        run_rawcooked --encode ${option} "${directory}" -o "${file}"
        check_success "check of the output file failed with ${option}" "output file checked with ${option}"
        run_rawcooked --encode ${option} "${directory}" -o "${file}.missing.mkv"
        check_failure "missing output file rejected with ${option}" "missing output file accepted with ${option}"
        if ! contains "Error: output file '${file}.missing.mkv' can not be opened" "${cmd_stderr}" || ! contains "encoding is disabled by ${option}, add --encode as last option" "${cmd_stderr}" ; then
            echo "NOK: ${test}/${file}, wrong message for a missing output file with ${option}: ${cmd_stderr}" >&${fd}
            status=1
        fi
        if [ -e "${file}.missing.mkv" ] ; then
            echo "NOK: ${test}/${file}, output file created with ${option}" >&${fd}
            status=1
        fi
    done
    run_rawcooked --info --encode "${directory}" -o "${file}.missing.mkv"
    check_success "encoding failed with --info --encode" "encoded with --info --encode"
    if [ ! -s "${file}.missing.mkv" ] ; then
        echo "NOK: ${test}/${file}, output file not created with --info --encode" >&${fd}
        status=1
    fi

    # cleaning
    clean
popd >/dev/null 2>&1

exit ${status}
