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
    # pixel format, width and height of 99x32 in the header
    while read -r pix_fmt size_99x32 <&3 ; do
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

        # same count of bytes with 66x48 and 99x32, so lines without padding, up to 63 bytes after the image data are too few for 32 padded lines
        file="${test}_${pix_fmt}_66"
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
gbrp12le \\x63\\x00\\x00\\x00\\x20\\x00\\x00\\x00
gbrp12be \\x00\\x00\\x00\\x63\\x00\\x00\\x00\\x20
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

exit ${status}

