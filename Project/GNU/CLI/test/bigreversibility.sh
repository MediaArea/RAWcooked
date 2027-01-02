#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

# reversibility data too big for the version 1 of the output: version 2 by default, rejected if the version 1 is requested
test="bigreversibility"

info="RAWcooked reversibility file version is set to 2."

# DPX files with 45 MiB of random data between the header and the image, the limit is 256 MiB
make_sequence() {
    local name
    ffmpeg -nostdin -f lavfi -i testsrc=size=32x16 -frames:v 1 -pix_fmt rgb24 model.dpx >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    for name in 001 002 003 004 005 006 ; do
        name="${file}/b/${name}.dpx"
        { head -c 2048 model.dpx && head -c 47185920 /dev/urandom && tail -c +2049 model.dpx ; } >"${name}" || fatal "internal" "file creation failed"
        printf "\x02\xd0\x08\x00" | dd of="${name}" bs=1 seek=4 conv=notrunc 2>/dev/null || fatal "internal" "dd issue" # Offset to image data
        printf "\x02\xd0\x0e\x00" | dd of="${name}" bs=1 seek=16 conv=notrunc 2>/dev/null || fatal "internal" "dd issue" # File size
        printf "\x02\xd0\x08\x00" | dd of="${name}" bs=1 seek=808 conv=notrunc 2>/dev/null || fatal "internal" "dd issue" # Offset to data of the image element
    done
}

pushd "${files_path}" >/dev/null 2>&1
    # attachments before and after the change of version
    file="bigreversibility"
    mkdir -p "${file}/a" "${file}/b" "${file}/c" || fatal "internal" "mkdir command failed"
    echo "first" >"${file}/a/first"
    echo "last" >"${file}/c/last"
    make_sequence

    run_rawcooked --output-version 1 -o "${file}.mkv" "${file}"
    if check_failure "version 1 rejected" "version 1 accepted" && ! contains "--output-version 2" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, unexpected message: ${cmd_stderr}" >&${fd}
        status=1
    fi
    rm -f "${file}.mkv"

    # encoding by rawcooked, or by the displayed command
    for option in "" -d ; do
        run_rawcooked ${option} -o "${file}.mkv" "${file}"
        check_success "encoding failed ${option}" "encoded ${option}"
        if ! contains "${info}" "${cmd_stderr}" ; then
            echo "NOK: ${test}/${file}, change of version not shown ${option}: ${cmd_stderr}" >&${fd}
            status=1
        fi
        if [ -n "${option}" ] && ! run_ffmpeg "${cmd_stdout}" ; then
            echo "NOK: ${test}/${file}, displayed command failed: ${ffmpeg_stderr}" >&${fd}
            status=1
        fi
        run_rawcooked -o "${file}.out" "${file}.mkv"
        check_success "decoding failed ${option}" "decoded ${option}"
        check_directories "${file}" "${file}.out"
        rm -fr "${file}.mkv" "${file}.out"
    done

    clean
popd >/dev/null 2>&1

exit ${status}
