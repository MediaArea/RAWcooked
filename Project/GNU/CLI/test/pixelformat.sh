#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="pixelformat"

# The coded format of the FFV1 stream must be the one of the source files, else they can not be restored (e.g. an old FFmpeg encoding RGB as YUV):
# error at the end of the encoding, by the check and by the decoding

# FFmpeg with another pixel format (${PIX_FMT}) for the FFV1 stream
cat >"${temp_path}/ffmpeg.sh" <<'EOF2'
#!/usr/bin/env bash
arguments=()
previous=
for argument in "${@}" ; do
    arguments[${#arguments[@]}]="${argument}"
    if [ "${previous}" == "-f" ] && [ "${argument}" == "matroska" ] ; then
        arguments[${#arguments[@]}]="-pix_fmt"
        arguments[${#arguments[@]}]="${PIX_FMT}"
    fi
    previous="${argument}"
done
exec ffmpeg "${arguments[@]}"
EOF2
chmod +x "${temp_path}/ffmpeg.sh"
wrapper="${temp_path}/ffmpeg.sh"
if test -n "${WINDOWS}" ; then
    wrapper="$(cygpath -m "${temp_path}")/ffmpeg.bat"
    printf '@"%s" "%%~dp0ffmpeg.sh" %%*\r\n' "$(cygpath -w "${BASH}")" >"${wrapper}"
fi

# error of the last run of rawcooked: ${1} is the action, ${2} the expected formats
check_error() {
    if ! check_failure "${1} rejected" "${1} accepted" ; then
        return 1
    fi
    if ! contains "undecodable track, the source files can not be restored" "${cmd_stderr}" || ! contains "(${2})" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, ${1}, unexpected message: ${cmd_stderr}" >&${fd}
        status=1
    fi
    if contains "no issue detected" "${cmd_stdout}" || contains "missing" "${cmd_stderr}" || contains "not present" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, ${1}, unexpected message: ${cmd_stdout} ${cmd_stderr}" >&${fd}
        status=1
    fi
}

pushd "${files_path}" >/dev/null 2>&1
    # name, extension and pixel format of the source files, pixel format of the stream, expected formats (none if the source files can be restored), options
    while IFS="|" read -r name extension source PIX_FMT expected options ; do
        file="${test}_${name}"
        export PIX_FMT
        mkdir "${file}" "${file}/images" "${file}/audio"
        source_options=
        if [ "${extension}" == "tiff" ] ; then
            source_options="-compression_algo raw"
        fi
        ffmpeg -nostdin -f lavfi -i testsrc2=size=64x48:rate=24 -frames:v 3 -pix_fmt ${source} ${source_options} "${file}/images/%03d.${extension}" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
        ffmpeg -nostdin -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=0.125" "${file}/audio/1.wav" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"

        # quick check after the encoding (default), and full check after the encoding
        run_rawcooked -y -b "${wrapper}" ${options} --check -o "${file}_check.mkv" "${file}"
        if [ -n "${expected}" ] ; then
            check_error "encoding with check" "${expected}"
        else
            check_success "encoding with check failed" "encoded and checked"
        fi
        run_rawcooked -y -b "${wrapper}" ${options} -o "${file}.mkv" "${file}"
        if [ -n "${expected}" ] ; then
            check_error "encoding" "${expected}"
        else
            check_success "encoding failed" "encoded"
        fi

        # check and decoding
        for decoder in internal ffmpeg ; do
            run_rawcooked -y --decoder ${decoder} --check "${file}.mkv"
            if [ "${decoder}" == "ffmpeg" ] && contains "is not available" "${cmd_stderr}" ; then
                continue # FFmpeg libraries not found or not supported in this build
            fi
            if [ -n "${expected}" ] ; then
                check_error "check with the ${decoder} decoder" "${expected}"
            else
                check_success "check with the ${decoder} decoder failed" "checked with the ${decoder} decoder"
            fi
            run_rawcooked -y --decoder ${decoder} -o "${file}_${decoder}.out" "${file}.mkv"
            if [ -n "${expected}" ] ; then
                check_error "decoding with the ${decoder} decoder" "${expected}"

                # no file of the wrong track, the other track is decoded
                if [ -e "${file}_${decoder}.out/${file}/images/001.${extension}" ] || [ -e "${file}_${decoder}.out/${file}/images/003.${extension}" ] ; then
                    echo "NOK: ${test}/${file}, wrong files written" >&${fd}
                    status=1
                fi
                check_files "${file}/audio/1.wav" "${file}_${decoder}.out/${file}/audio/1.wav" -n
            else
                check_success "decoding with the ${decoder} decoder failed" "decoded with the ${decoder} decoder"
                check_directories "${file}" "${file}_${decoder}.out" -n
            fi
        done

        clean
    done <<EOF2
rgb16_yuv|dpx|rgb48be|yuv444p16le|16-bit YUV 4:4:4 in the compressed file instead of 16-bit RGB|
rgb16_yuv_v1|dpx|rgb48be|yuv444p16le|16-bit YUV 4:4:4 in the compressed file instead of 16-bit RGB|-slices 1
rgb16_yuv_hash|dpx|rgb48be|yuv444p16le|16-bit YUV 4:4:4 in the compressed file instead of 16-bit RGB|--hash
rgb16_yuv_version2|dpx|rgb48be|yuv444p16le|16-bit YUV 4:4:4 in the compressed file instead of 16-bit RGB|--output-version 2
rgb16_rgb12|dpx|rgb48be|gbrp12le|12-bit RGB in the compressed file instead of 16-bit RGB|
rgb8_yuv|dpx|rgb24|yuv420p|8-bit YUV 4:2:0 in the compressed file instead of 8-bit RGB|
rgba8_rgb|dpx|rgba|bgr0|8-bit RGB in the compressed file instead of 8-bit RGBA|
tiff16_gray|tiff|rgb48le|gray16le|16-bit gray in the compressed file instead of 16-bit RGB|
gray8_yuv|tiff|gray|yuv444p|8-bit YUV 4:4:4 in the compressed file instead of 8-bit gray|
rgb16|dpx|rgb48be|gbrp16le||
rgb16_v1|dpx|rgb48be|gbrp16le||-slices 1
rgb8_rgba|dpx|rgb24|bgra||
rgb16_rgba|dpx|rgb48be|gbrap16le||
gray8_gray16|tiff|gray|gray16le||
EOF2

    # with a checksum file of the images: only the error, not also one per image
    file="${test}_files"
    expected="16-bit YUV 4:4:4 in the compressed file instead of 16-bit RGB"
    export PIX_FMT=yuv444p16le
    mkdir "${file}" "${file}/images" "${file}_other" "${file}_other/text"
    ffmpeg -nostdin -f lavfi -i testsrc2=size=64x48:rate=24 -frames:v 4 -pix_fmt rgb48be "${file}/images/%03d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    (cd "${file}" && ${md5cmd} images/*.dpx >images.md5)
    run_rawcooked -y -b "${wrapper}" --all -o "${file}.mkv" "${file}"
    check_error "encoding with a checksum file" "${expected}"
    run_rawcooked -y --check --conch "${file}.mkv"
    check_error "check with a checksum file" "${expected}"

    # range of files
    run_rawcooked -y --check --start 2 --end 3 "${file}.mkv"
    check_error "check of a range of files" "${expected}"
    if contains "range of files" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, check of a range of files, unexpected message: ${cmd_stdout}" >&${fd}
        status=1
    fi
    run_rawcooked -y --start 2 --end 3 -o "${file}.out" "${file}.mkv"
    check_error "decoding of a range of files" "${expected}"
    if [ -e "${file}.out/${file}/images/002.dpx" ] ; then
        echo "NOK: ${test}/${file}, wrong file written" >&${fd}
        status=1
    fi
    check_files "${file}/images.md5" "${file}.out/${file}/images.md5" -n

    # quick check after the encoding: only the MKV is read, not the source files (an empty file, not found from the directory of the first file)
    : >"${file}_other/text/empty.txt"
    export PIX_FMT=gbrp16le
    run_rawcooked -y -b "${wrapper}" -o "${file}.mkv" --file "${file}/images/001.dpx" "${file}_other/text/empty.txt"
    check_success "encoding of files in 2 directories failed" "files in 2 directories encoded"

    clean

    # AVI: the content of all the tracks is in the same file, not written
    file="${test}_avi"
    mkdir "${file}"
    ffmpeg -nostdin -f lavfi -i testsrc2=size=48x32:rate=24 -f lavfi -i "sine=frequency=440:sample_rate=48000" -t 0.25 -c:v v210 -c:a pcm_s16le "${file}/1.avi" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    export PIX_FMT=yuv444p10le
    run_rawcooked -y -b "${wrapper}" -o "${file}.mkv" "${file}/1.avi"
    check_error "encoding" "10-bit YUV 4:4:4 in the compressed file instead of 10-bit YUV 4:2:2"
    run_rawcooked -y --check "${file}.mkv"
    check_error "check" "10-bit YUV 4:4:4 in the compressed file instead of 10-bit YUV 4:2:2"
    run_rawcooked -y -o "${file}.out" "${file}.mkv"
    check_error "decoding" "10-bit YUV 4:4:4 in the compressed file instead of 10-bit YUV 4:2:2"
    if [ -n "$(find "${file}.out" -type f 2>/dev/null)" ] ; then
        echo "NOK: ${test}/${file}, wrong file written" >&${fd}
        status=1
    fi

    # AVI, format known only from the first frame, which is after audio
    run_rawcooked -y -b "${wrapper}" -slices 1 -o "${file}.mkv" "${file}/1.avi"
    check_error "encoding with FFV1 version 1" "10-bit YUV 4:4:4 in the compressed file instead of 10-bit YUV 4:2:2"
    ffmpeg -nostdin -i "${file}.mkv" -itsoffset 0.03 -i "${file}.mkv" -map 1:v -map 0:a -map 0:t -c copy "${file}_delay.mkv" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    run_rawcooked -y -o "${file}_delay.out" "${file}_delay.mkv"
    check_error "decoding with FFV1 version 1" "10-bit YUV 4:4:4 in the compressed file instead of 10-bit YUV 4:2:2"
    if [ -n "$(find "${file}_delay.out" -type f 2>/dev/null)" ] ; then
        echo "NOK: ${test}/${file}, wrong file written with FFV1 version 1" >&${fd}
        status=1
    fi

    clean
popd >/dev/null 2>&1

exit ${status}
