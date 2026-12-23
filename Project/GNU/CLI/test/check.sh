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

    # cleaning
    clean
popd >/dev/null 2>&1

exit ${status}
