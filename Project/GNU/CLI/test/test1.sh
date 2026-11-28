#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

while read line ; do
    read -r entry want dummy <<< "${line}"
    file="${entry##*/}"
    path="${entry%/*}"
    test="${path##*/}"

    if [ ! -e "${files_path}/${path}/${file}" ] ; then
        echo "NOK: ${test}/${file}, file not found" >&${fd}
        status=1
        continue
    fi

    pushd "${files_path}/${path}" >/dev/null 2>&1
        if [[ ${file} == *".exr" ]]; then
            encode_extra="--check"
        fi
        run_rawcooked -y --conch --encode --file ${encode_extra} -d "${file}"

        # check expected result
        if [ "${want}" == "fail" ] ; then
            if check_failure "file rejected at input" "file accepted at input" ; then
                echo "OK: ${test}/${file}, file rejected at input" >&${fd}
            fi
            continue
        else
            check_success "file rejected at input" "file accepted at input" || continue
        fi

        reversibility_data_name
        if [ -z "${reversibility_data}" ] || [ ! -e "${reversibility_data}" ] ; then
            echo "NOK: ${test}/${file}, reversibility_data is missing" >&${fd}
            status=1
            clean
            continue
        fi
        grep_lines source_warnings "Warning: " "${cmd_stderr}"

        # check result file generation
        run_ffmpeg "${cmd_stdout}"

        # Flavor supported by recent FFmpeg versions only
        if [ "${ffmpeg_status:-0}" -ne "0" ] && grep -q "This format is not supported" "${temp_path}/ffmpeg" ; then
            echo "SKIP: ${test}/${file}, not supported by this FFmpeg" >&${fd}
            clean
            continue
        fi

        if [ ! -e "${file}.mkv" ] ; then
            echo "NOK: ${test}/${file}, mkv not generated" >&${fd}
            status=1
            clean
            continue
        fi

        # check decoding
        run_rawcooked -y --conch --decode "${file}.mkv"
        if ! check_success "mkv decoding failed" "mkv decoded" ; then
            clean
            continue
        fi

        grep_lines decoded_warnings "Warning: " "${cmd_stderr}"
        if [ "${source_warnings}" != "${decoded_warnings}" ] ; then
            echo "NOK: ${test}/${file}, warnings differs between the source and the decoded files" >&${fd}
            status=1
            clean
            continue
        fi

        check_files "${file}" "${file}.mkv.RAWcooked/${file}"
        clean
    popd >/dev/null 2>&1
done < "${script_path}/test1.txt"

exit ${status}
