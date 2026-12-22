#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="check"

# local helper functions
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
