#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

# DPX with RGB 12-bit filled, 6 bytes per pixel: with an odd width, padded lines are rejected and lines without padding are supported
test="paddingbits"

check_padded_lines_rejected() {
    if check_failure "${1} rejected" "${1} accepted" && ! contains "unsupported DPX end-of-line padding" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, ${1}, unexpected message: ${cmd_stderr}" >&${fd}
        status=1
    fi
    if [ -e "${file}.mkv" ] ; then
        echo "NOK: ${test}/${file}, ${1}, file written" >&${fd}
        status=1
    fi
    rm -f "${file}.mkv"
}

check_12bit_filled() {
    run_rawcooked -y --check-padding -o "${file}.mkv" "${file}"
    check_success "encoding failed, ${1}" "encoded, ${1}"
    run_rawcooked -y -o "${file}.out" "${file}.mkv"
    check_success "decoding failed, ${1}" "decoded, ${1}"
    check_directories "${file}" "${file}.out" -n
    rm -fr "${file}.mkv" "${file}.out"
}

pushd "${files_path}" >/dev/null 2>&1
    # pixel format, width and height of 99x32 and of 211x15 in the header
    while read -r pix_fmt size_99x32 size_211x15 <&3 ; do
        for width in 64 65 66 67 ; do
            file="${test}_${pix_fmt}_${width}"
            mkdir "${file}"
            ffmpeg -nostdin -f lavfi -i testsrc=size=${width}x48:rate=24 -frames:v 3 -pix_fmt ${pix_fmt} "${file}/%03d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
            if [ "$((width % 2))" == "0" ] ; then
                check_12bit_filled "even width"
                continue
            fi
            for option in "" --check-padding --no-check-padding --check ; do
                run_rawcooked -y ${option} -o "${file}.mkv" "${file}"
                check_padded_lines_rejected "padded lines ${option}"
            done
        done

        # odd width and height, the size of the image data is not a multiple of 32 bits (18 bytes after the image data)
        file="${test}_${pix_fmt}_66"
        for path in "${file}"/*.dpx ; do
            printf "${size_211x15}" | dd of="${path}" bs=1 seek=772 conv=notrunc 2>/dev/null || fatal "${file}" "internal: dd issue"
        done
        check_12bit_filled "odd width and height without padding"

        # same count of bytes with 66x48 and 99x32, so lines without padding, up to 63 bytes after the image data are too few for 32 padded lines
        for path in "${file}"/*.dpx ; do
            printf "${size_99x32}" | dd of="${path}" bs=1 seek=772 conv=notrunc 2>/dev/null || fatal "${file}" "internal: dd issue"
        done
        check_12bit_filled "odd width without padding"
        printf "%063d" 0 >>"${file}/003.dpx"
        check_12bit_filled "odd width without padding, 63 bytes after the image data"
        printf "0" >>"${file}/003.dpx"
        run_rawcooked -y --check-padding -o "${file}.mkv" "${file}"
        check_padded_lines_rejected "last file big enough for padded lines"

        clean
    done 3<<EOF2
gbrp12le \\x63\\x00\\x00\\x00\\x20\\x00\\x00\\x00 \\xd3\\x00\\x00\\x00\\x0f\\x00\\x00\\x00
gbrp12be \\x00\\x00\\x00\\x63\\x00\\x00\\x00\\x20 \\x00\\x00\\x00\\xd3\\x00\\x00\\x00\\x0f
EOF2
popd >/dev/null 2>&1

while read line ; do
    read -r entry filetomodify want options <<< "${line}"
    file="${entry##*/}"
    path="${entry%/*}"
    test="${file} $filetomodify $options"

    pushd "${files_path}/${path}" >/dev/null 2>&1
        if [ "${filetomodify}" != "X" ] ; then
          filenametomodify=$(ls ${file} | sed -n ${filetomodify}p)
          chmod u+w ${file}/${filenametomodify} || fatal "${test}" "internal: chmod issue"
          truncate -s -1 ${file}/${filenametomodify} 2> $fd || fatal "${test}" "internal: truncate issue"
          printf "\x5f" >> ${file}/${filenametomodify} || echo fatal "${test}" "internal: printf issue"
        fi
        
        run_rawcooked -y $options "${file}"

        # check expected result
        if [ "${want}" == "fail" ] ; then
            if check_failure "file rejected at input" "file accepted at input" ; then
                 echo "OK: ${test}, file rejected at input" >&${fd}
            fi
            continue
        else
            if check_success "file rejected at input" "file accepted at input" ; then
               echo "OK: ${test}, file accepted at input" >&${fd}
           fi
        fi

        clean
    popd >/dev/null 2>&1
done < "${script_path}/paddingbits.txt"

# DPX with 8-bit or 16-bit components, lines padded to a 32-bit boundary
test="paddingbits"

# all the padding bytes of the first and last lines of the file ${1} (48 lines after a header of 1664 bytes, no data after them)
set_padding() {
    local size offset
    size=$(${fsize} "${1}")
    for offset in $((1664 + (size - 1664) / 48 - padding)) $((size - padding)) ; do
        printf "\x5f\xa0\x01" | dd of="${1}" bs=1 count=${padding} seek=${offset} conv=notrunc 2>/dev/null || fatal "${file}" "internal: dd issue"
    done
}

# files of the directory ${1} with lines without padding, written in the directory ${2}
remove_padding() {
    local path
    mkdir "${2}"
    for path in "${1}"/*.dpx ; do
        head -c 1664 "${path}" >"${2}/${path##*/}"
        ffmpeg -nostdin -i "${path}" -f rawvideo -pix_fmt ${pix_fmt} - >>"${2}/${path##*/}" 2>/dev/null || fatal "internal" "ffmpeg command failed"
    done
}

# version of the library in the file ${1} replaced by an old one with the same length
set_old_version() {
    local version old size
    run_rawcooked --version
    version="${cmd_stdout#RAWcooked }"
    version="${version%%[!0-9.]*}"
    old="21.09.00000000"
    old="${old:0:${#version}}"
    size=$(${fsize} "${1}")
    LC_ALL=C sed ${WINDOWS:+-b} "s/${version//./\\.}/${old}/g" "${1}" >"${1}.tmp"
    truncate -s ${size} "${1}.tmp" # sed may add an end of line
    if [ -z "${version}" ] || cmp -s "${1}" "${1}.tmp" ; then
        fatal "${file}" "internal: version not found"
    fi
    mv "${1}.tmp" "${1}"
}

check_decoding() {
    local decoder
    for decoder in internal ffmpeg ; do
        run_rawcooked -y --decoder ${decoder} -o "${file}_${decoder}.out" "${file}.mkv"
        if [ "${decoder}" == "ffmpeg" ] && contains "is not available" "${cmd_stderr}" ; then
            continue # FFmpeg libraries not found or not supported in this build
        fi
        check_success "decoding with the ${decoder} decoder failed, ${1}" "decoded with the ${decoder} decoder, ${1}"
        check_directories "${file}" "${file}_${decoder}.out" -n
    done
    rm -fr "${file}.mkv" "${file}_internal.out" "${file}_ffmpeg.out"
}

pushd "${files_path}" >/dev/null 2>&1
    # pixel format, width, count of padding bytes per line
    while read -r pix_fmt width padding <&3 ; do
        file="${test}_${pix_fmt}_${width}"
        mkdir "${file}"
        ffmpeg -nostdin -f lavfi -i testsrc=size=${width}x48:rate=24 -frames:v 3 -pix_fmt ${pix_fmt} "${file}/%03d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"

        # padding is zero
        run_rawcooked -y -o "${file}.mkv" "${file}"
        if [ "${padding}" == "0" ] ; then
            check_success "encoding failed" "encoded"
            check_decoding "no padding"
            clean
            continue
        fi
        if check_failure "encoding without check of the padding rejected" "encoding without check of the padding accepted" && ! contains "non-zero padding bits" "${cmd_stderr}" ; then
            echo "NOK: ${test}/${file}, unexpected message: ${cmd_stderr}" >&${fd}
            status=1
        fi
        rm -f "${file}.mkv"
        run_rawcooked -y --no-check-padding -o "${file}.mkv" "${file}"
        check_success "encoding failed, padding is zero" "encoded, padding is zero"
        cp "${file}.mkv" "${file}_old.mkv"
        check_decoding "padding is zero"

        # file made by a version without support of the padding, from files without padding: same content except the version
        if [ "${width}" == "65" ] ; then
            mv "${file}_old.mkv" "${file}.mkv"
            set_old_version "${file}.mkv"
            mv "${file}" "${file}_padded"
            remove_padding "${file}_padded" "${file}"
            check_decoding "old version without padding"
            rm -fr "${file}"
            mv "${file}_padded" "${file}"
        fi

        # padding is not zero in the last file only
        set_padding "${file}/003.dpx"
        run_rawcooked -y --check -o "${file}.mkv" "${file}"
        if check_failure "loss of the padding of the last file detected" "loss of the padding of the last file not detected" ; then
            if ! contains "are not same" "${cmd_stderr}" || ! contains "003.dpx" "${cmd_stderr}" || contains "001.dpx" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, unexpected message: ${cmd_stderr}" >&${fd}
                status=1
            fi
        fi
        run_rawcooked -y --check-padding -o "${file}.mkv" "${file}"
        check_success "encoding failed, padding of the last file" "encoded, padding of the last file"
        check_decoding "padding of the last file"

        # padding is not zero in the first file, found without option
        set_padding "${file}/001.dpx"
        run_rawcooked -y -o "${file}.mkv" "${file}"
        check_success "encoding failed, padding of the first file" "encoded, padding of the first file"
        check_decoding "padding of the first file"

        clean
    done 3<<EOF2
gray 64 0
gray 65 3
gray 66 2
gray 67 1
rgb24 64 0
rgb24 65 1
rgb24 66 2
rgb24 67 3
rgba 65 0
gray16be 65 2
gray16le 66 0
rgb48be 65 2
rgb48le 67 2
EOF2
popd >/dev/null 2>&1

exit ${status}
