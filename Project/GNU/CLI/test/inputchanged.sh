#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="inputchanged"

if test -n "${WSL}" ; then
    exit 77 # rawcooked is a Windows program, it can not run the script used as FFmpeg
fi

# directory which can not be read, and as before
# on Windows, a link to nothing (an administrator lists a directory without access rights if Git Bash is the parent process)
deny_directory() {
    if test -n "${WINDOWS}" ; then
        mv "${1}" "${1}_denied"
        MSYS_NO_PATHCONV=1 cmd /c "mklink /J ${1//\//\\} missing" >/dev/null
    else
        chmod 0000 "${1}"
    fi
}
allow_directory() {
    if test -n "${WINDOWS}" ; then
        MSYS_NO_PATHCONV=1 cmd /c "rmdir ${1//\//\\}"
        mv "${1}_denied" "${1}"
    else
        chmod 0755 "${1}"
    fi
}

# FFmpeg for the tests: runs the command ${change_before} before an encoding and the command ${change_after} after it
export change_before change_after ffmpeg_real="$(command -v ffmpeg)"
{
echo '#!/usr/bin/env bash'
declare -p WINDOWS
declare -f deny_directory allow_directory
cat <<'EOT'
if [[ " ${*} " != *" -f matroska "* ]] ; then
    exec "${ffmpeg_real}" "${@}"
fi
eval "${change_before}"
"${ffmpeg_real}" "${@}"
result="${?}"
eval "${change_after}"
exit "${result}"
EOT
} > "${temp_path}/ffmpeg_change.sh"
chmod +x "${temp_path}/ffmpeg_change.sh"
ffmpeg_change="${temp_path}/ffmpeg_change.sh"
if test -n "${WINDOWS}" ; then
    printf '@"%s" "%s" %%*\r\n' "$(cygpath -w "${BASH}")" "$(cygpath -m "${ffmpeg_change}")" > "${temp_path}/ffmpeg_change.cmd"
    ffmpeg_change="$(cygpath -w "${temp_path}/ffmpeg_change.cmd")"
fi

message="change of the input during the encoding"

# input directory: 3 images, an audio file, an attachment and an attachment in a sub-directory
create_input() {
    rm -fr "${file}" "${file}.mkv" "${file}.log"
    mkdir -p "${file}/sub" || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -r 1 -t 3 -start_number 1 "${file}/image_%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    ffmpeg -nostdin -f lavfi -i anullsrc=r=48000:cl=mono -t 3 "${file}/audio.wav" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    echo "note" > "${file}/note.txt"
    echo "note" > "${file}/sub/note.txt"
}

# encoding with the changes ${1} (before FFmpeg) and ${2} (after FFmpeg), other options after them
encode() {
    change_before="${1}"
    change_after="${2}"
    shift 2
    run_rawcooked -y -b "${ffmpeg_change}" "${@}"
}

# the encoding fails with each line given, the output file is kept
check_changed() {
    local line
    if ! check_failure "change rejected" "change of the input not detected" ; then
        return
    fi
    for line in "${@}" ; do
        if [[ "${cmd_stderr}" != *"${line}"* ]] ; then
            echo "NOK: ${test}/${file}, '${line}' missing in the error message: ${cmd_stderr}" >&${fd}
            status=1
        fi
    done
    if contains "no issue detected" "${cmd_stdout}" ; then
        echo "NOK: ${test}/${file}, no issue detected although the input changed" >&${fd}
        status=1
    fi
    if [ ! -s "${file}.mkv" ] ; then
        echo "NOK: ${test}/${file}, output file not kept" >&${fd}
        status=1
    fi
}

# the encoding is fine and nothing is said about a change
check_not_changed() {
    if check_success "encoding failed" "encoded" && contains "${message}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, false change of the input: ${cmd_stderr}" >&${fd}
        status=1
    fi
}

pushd "${files_path}" >/dev/null 2>&1
    file="changed_input"

    # nothing changed, with the outputs next to the input or in it, with different ways to name the same directory
    create_input
    encode "" "" "${file}"
    check_not_changed
    encode "" "" --check --hash "${file}/"
    check_not_changed
    encode "" "" --framemd5 --framemd5-name "${file}/out.framemd5" --metadata-report-name "${file}/out.csv" --log-name "${file}/out.log" "${file}" -o "${PWD}/${file}/sub/out.mkv"
    check_not_changed
    create_input
    pushd "${file}" >/dev/null 2>&1
        encode "" "" . -o out.mkv
        check_not_changed
    popd >/dev/null 2>&1

    # without the check after the encoding, and output file already there (an empty file is not in the package)
    create_input
    encode "" "" --no-check "${file}"
    check_not_changed
    : > "${file}/out.mkv"
    encode "" "" "${file}" -o "${file}/out.mkv"
    check_not_changed
    create_input
    encode "" "" --no-check "${file}" -o "file:${file}/out2.mkv"
    check_not_changed

    # output file in the input directory through another name of this directory
    create_input
    if test -n "${WINDOWS}" ; then
        encode "" "" "${file}" -o "CHANGED_input\\out.mkv"
    else
        ln -s "${file}" "${file}_link"
        encode "" "" "${file}" -o "${file}_link/out.mkv"
        rm -f "${file}_link"
    fi
    check_not_changed

    # standard output redirected in the input directory (not possible on Windows, the file can not be opened by the analysis)
    if test -z "${WINDOWS}" ; then
        create_input
        change_before="" change_after="" rawcooked -n -threads 1 -y -b "${ffmpeg_change}" "${file}" > "${file}/stdout.txt" 2> "${temp_path}/stderr"
        cmd_status="${?}"
        read_file cmd_stdout "${file}/stdout.txt"
        read_file cmd_stderr "${temp_path}/stderr"
        check_not_changed
    fi

    # RAWcooked file in the input directory, decoded in it by the same run
    create_input
    mkdir "${file}_other"
    cp "${file}/image_0001.dpx" "${file}_other"
    run_rawcooked -y "${file}_other" -o "${file}/other.mkv"
    encode "" "" "${file}"
    check_not_changed
    if [ ! -s "${file}/other.mkv.RAWcooked/${file}_other/image_0001.dpx" ] ; then
        echo "NOK: ${test}/${file}, RAWcooked file of the input not decoded" >&${fd}
        status=1
    fi
    encode "" "echo > ${file}/new.txt" "${file}"
    check_changed "${message} (file added)." "       ${file}/new.txt"
    rm -fr "${file}_other"

    # same size: modification time
    create_input
    touch -t 203801010000 "${file}/image_0001.dpx" "${file}/note.txt" # Later than the start of the run, but not modified during the run
    encode "" "" "${file}"
    check_not_changed
    encode "" "touch ${file}/image_0002.dpx ; echo etno > ${file}/note.txt" "${file}"
    check_changed "Error: unsupported ${message} (file modified, same size)." "       ${file}/image_0002.dpx" "       ${file}/note.txt"
    if contains "image_0001.dpx" "${cmd_stderr/*Error:/}" || contains "(file size)" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, false change of the input: ${cmd_stderr}" >&${fd}
        status=1
    fi
    create_input
    encode "" "cp -p ${file}/note.txt ${file}/copy ; rm ${file}/note.txt ; mv ${file}/copy ${file}/note.txt" "${file}" # Same file from a copy with its time
    check_not_changed

    # empty directories
    create_input
    mkdir "${file}/empty"
    encode "" "" "${file}"
    check_not_changed
    encode "" "rmdir ${file}/empty ; mkdir ${file}/new ${file}/new2 ; echo > ${file}/new2/a.txt" "${file}"
    check_changed "${message} (directory added)." "       ${file}/new" "${message} (directory removed)." "       ${file}/empty" "${message} (file added)." "       ${file}/new2/a.txt"

    # file added: next image (read or not by FFmpeg), other file, file in a new directory
    create_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0004.dpx" "${file}"
    check_changed "Error: unsupported ${message} (file added)." "       ${file}/image_0004.dpx" "Warning: ${file}.mkv is not checked and may not have the content of the input, encode again when the input is complete, or use --check on this file"
    run_rawcooked --check "${file}.mkv"
    check_success "check of the output file failed" "check of the output file"
    create_input
    encode "cp ${file}/image_0003.dpx ${file}/image_0004.dpx" "" --check "${file}"
    check_changed "${message} (file added)." "       ${file}/image_0004.dpx"
    create_input
    encode "" "mkdir ${file}/new ; echo a > ${file}/new/a.txt ; echo b > ${file}/sub/b.txt" "${file}"
    check_changed "${message} (file added)." "       ${file}/new/a.txt" "       ${file}/sub/b.txt"

    # many files added
    create_input
    encode "" "for i in {10..34} ; do echo > ${file}/new\${i}.txt ; done" "${file}"
    check_changed "${message} (file added)." "       ${file}/new18.txt" "       ... (25 files)"
    if contains "new19.txt" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, too many names in the error message" >&${fd}
        status=1
    fi

    # file removed
    create_input
    encode "" "rm ${file}/image_0002.dpx ${file}/note.txt" "${file}"
    check_changed "${message} (file removed)." "       ${file}/image_0002.dpx" "       ${file}/note.txt"

    # other size: image, audio, attachment, all kinds of changes together
    create_input
    size=$(${fsize} "${file}/image_0001.dpx")
    encode "" "echo 1234567 >> ${file}/image_0001.dpx ; echo 1 >> ${file}/audio.wav ; echo 1 > ${file}/note.txt" "${file}"
    check_changed "${message} (file size)." "       ${file}/image_0001.dpx ($((size + 8)) bytes instead of ${size})" "       ${file}/audio.wav (" "       ${file}/note.txt (2 bytes instead of 5)"
    create_input
    encode "" "echo 1 > ${file}/new.txt ; rm ${file}/note.txt ; echo 1 > ${file}/sub/note.txt" "${file}"
    check_changed "${message} (file added)." "${message} (file removed)." "${message} (file size)."

    # hidden files are not reported
    create_input
    echo 1 > "${file}/.hidden"
    change_hidden="echo 1 > ${file}/.new ; mkdir ${file}/.dir ; echo 1 > ${file}/.dir/a.txt ; echo 123 > ${file}/.hidden"
    if test -n "${WINDOWS}" ; then
        MSYS_NO_PATHCONV=1 attrib +h "${file}/.hidden"
        change_hidden="echo 1 > ${file}/.new ; mkdir ${file}/.dir ; echo 1 > ${file}/.dir/a.txt ; rm -f ${file}/.hidden ; attrib +h ${file}/.new ; attrib +h ${file}/.dir"
    fi
    encode "" "${change_hidden}" "${file}"
    check_not_changed

    # excluded files are not input: not reported, and FFmpeg does not read an excluded next image which is added
    create_input
    echo 1 > "${file}/Thumbs.db"
    encode "cp ${file}/image_0003.dpx ${file}/image_0004.dpx" "echo 123 > ${file}/Thumbs.db ; echo 1 > ${file}/desktop.ini ; mkdir ${file}/@eaDir ; echo 1 > ${file}/@eaDir/a.txt ; rm ${file}/note.txt" --check --exclude note.txt --exclude image_0004.dpx "${file}"
    check_not_changed
    create_input
    encode "" "echo 1 > ${file}/desktop.ini" --no-exclude "${file}"
    check_changed "${message} (file added)." "       ${file}/desktop.ini"

    # log file
    create_input
    encode "" "echo > ${file}/new.txt" --log-name "${file}.log" "${file}"
    check_changed "${message} (file added)."
    read_file log "${file}.log"
    if ! contains "${message} (file added)." "${log}" || ! contains "       ${file}/new.txt" "${log}" || ! contains "Warning: ${file}.mkv is not checked" "${log}" ; then
        echo "NOK: ${test}/${file}, change of the input missing in the log: ${log}" >&${fd}
        status=1
    fi

    # one file of a sequence: the other files are not in the package, except if the next file was not there (FFmpeg may read it)
    create_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0004.dpx ; echo 1 > ${file}/new.txt ; echo 1 >> ${file}/image_0002.dpx" --file "${file}/image_0001.dpx" -o "${file}.mkv"
    check_not_changed
    create_input
    encode "" "echo 1 >> ${file}/image_0001.dpx" --file "${file}/image_0001.dpx" -o "${file}.mkv"
    check_changed "${message} (file size)." "/image_0001.dpx ("
    create_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0004.dpx" --file "${file}/image_0003.dpx" -o "${file}.mkv"
    check_changed "${message} (file added)." "/image_0004.dpx"

    # other file
    create_input
    encode "" "echo 1 > ${file}/new.txt" "${file}/audio.wav" -o "${file}.mkv"
    check_not_changed
    encode "" "touch ${file}/audio.wav" "${file}/audio.wav" -o "${file}.mkv"
    check_changed "${message} (file modified, same size)." "/audio.wav"

    # several files: these files and the whole sequences
    create_input
    encode "" "echo 1 > ${file}/new.txt ; cp ${file}/image_0003.dpx ${file}/image_0005.dpx" --file "${file}/image_0001.dpx" "${file}/audio.wav" -o "${file}.mkv"
    check_not_changed
    create_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0004.dpx ; cp ${file}/image_0003.dpx ${file}/image_0005.dpx ; touch ${file}/image_0002.dpx ; echo 1 >> ${file}/image_0003.dpx ; rm ${file}/audio.wav" --file "${file}/image_0001.dpx" "${file}/audio.wav" -o "${file}.mkv"
    check_changed "${message} (file added)." "/image_0004.dpx" "/image_0005.dpx" "${message} (file modified, same size)." "/image_0002.dpx" "${message} (file size)." "/image_0003.dpx (" "${message} (file removed)." "/audio.wav"

    # file and directory, the names of the files added in the directory are shorter than the path which is not in the package
    create_input
    mkdir -p "${file}_other/directory/audio" "${file}/directory/images"
    mv "${file}"/*.dpx "${file}/directory/images"
    mv "${file}/audio.wav" "${file}_other/directory/audio"
    rm -r "${file}/note.txt" "${file}/sub"
    encode "" "" --file "${file}_other/directory/audio/audio.wav" "${file}" -o "${file}.mkv"
    check_not_changed
    encode "" "echo > ${file}/a ; echo > ${file}/new.txt ; touch ${file}_other/directory/audio/audio.wav" --file "${file}_other/directory/audio/audio.wav" "${file}" -o "${file}.mkv"
    check_changed "${message} (file added)." "       ${file}/a" "       ${file}/new.txt" "${message} (file modified, same size)." "/audio.wav"
    rm -fr "${file}_other"

    # range of files: a file of the image sequence added or removed is a change only if the range could select it
    create_range_input() {
        create_input
        rm "${file}/audio.wav"
        for i in 4 5 6 ; do
            cp "${file}/image_0003.dpx" "${file}/image_000${i}.dpx"
        done
    }
    create_range_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0007.dpx ; rm ${file}/image_0006.dpx" --start 2 --end 4 "${file}"
    check_not_changed
    create_range_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0007.dpx" --start 2 --count 2 "${file}"
    check_not_changed
    create_range_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0007.dpx" --start 2 "${file}"
    check_changed "${message} (file added)." "/image_0007.dpx"
    create_range_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0007.dpx" --start 5 --count 5 "${file}"
    check_changed "${message} (file added)." "/image_0007.dpx"
    create_range_input
    encode "" "cp ${file}/image_0003.dpx ${file}/image_0000.dpx" --end 4 "${file}"
    check_changed "${message} (file added)." "/image_0000.dpx"
    create_range_input
    encode "" "echo 1 >> ${file}/image_0003.dpx ; echo 1 > ${file}/new.txt ; cp ${file}/image_0003.dpx ${file}/image_0007.dpx" --start 2 --end 4 "${file}"
    check_changed "${message} (file size)." "/image_0003.dpx (" "${message} (file added)." "/new.txt"
    if contains "/image_0007.dpx" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, file out of the range reported as a change: ${cmd_stderr}" >&${fd}
        status=1
    fi

    # output file which can not be written after FFmpeg: the reversibility data of version 2 is not appended
    create_input
    encode "" "" --output-version 2 "${file}"
    check_not_changed
    changes=("rm ${file}.mkv ; mkdir ${file}.mkv") # Also not possible for a user having all rights
    if test -n "${WINDOWS}" ; then
        changes+=("chmod 0444 ${file}.mkv")
    elif [ -c /dev/full ] ; then
        changes+=("ln -s -f /dev/full ${file}.mkv") # Opened, then no space left
    fi
    for change in "${changes[@]}" ; do
        for option in --check --no-check --show-stats ; do
            create_input
            encode "" "${change}" --output-version 2 "${option}" --log-name "${file}.log" "${file}"
            read_file log "${file}.log"
            if check_failure "failed append rejected" "failed append of the reversibility data not detected" ; then
                for line in "Error: undecodable cannot write to the file." "       ${file}.mkv" "Warning: ${file}.mkv is incomplete" ; do
                    if ! contains "${line}" "${cmd_stderr}" || ! contains "${line}" "${log}" ; then
                        echo "NOK: ${test}/${file}, '${line}' missing after a failed append: ${cmd_stderr}, log: ${log}" >&${fd}
                        status=1
                    fi
                done
            fi
            if contains "no issue detected" "${cmd_stdout}" || contains "output size" "${cmd_stdout}" || contains "${message}" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, unexpected message after a failed append: ${cmd_stdout} ${cmd_stderr}" >&${fd}
                status=1
            fi
            [ -L "${file}.mkv" ] || chmod -f 0755 "${file}.mkv" # Not the device of the link
            rm -fr "${file}.mkv"
        done
    done

    # reversibility data file cut, bigger, emptied or removed during the encoding: not appended
    reversibility_data="${temp_path}/*.rawcooked_reversibility_data"
    changes=(
        "for i in ${reversibility_data} ; do head -c 100 \"\${i}\" > \"\${i}.cut\" ; mv -f \"\${i}.cut\" \"\${i}\" ; done"
        "for i in ${reversibility_data} ; do echo >> \"\${i}\" ; done"
        "for i in ${reversibility_data} ; do : > \"\${i}\" ; done"
        "rm ${reversibility_data}"
    )
    for change in "${changes[@]}" ; do
        for option in --check --no-check ; do
            create_input
            encode "" "${change}" --output-version 2 "${option}" --log-name "${file}.log" "${file}"
            read_file log "${file}.log"
            if check_failure "wrong reversibility data file rejected" "wrong reversibility data file not detected (${change}, ${option})" ; then
                for line in "Error: undecodable reversibility data file (can not be read, or its size changed)." ".rawcooked_reversibility_data" "Warning: ${file}.mkv is incomplete" ; do
                    if ! contains "${line}" "${cmd_stderr}" || ! contains "${line}" "${log}" ; then
                        echo "NOK: ${test}/${file}, '${line}' missing with a wrong reversibility data file (${change}, ${option}): ${cmd_stderr}, log: ${log}" >&${fd}
                        status=1
                    fi
                done
            fi
            if contains "no issue detected" "${cmd_stdout}" || contains "cannot write" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, unexpected message with a wrong reversibility data file (${change}, ${option}): ${cmd_stdout} ${cmd_stderr}" >&${fd}
                status=1
            fi
        done
    done

    # directory which can not be read after the encoding, for a while or not
    create_input
    deny_directory "${file}/sub"
    if test -n "${WINDOWS}" || ! ls "${file}/sub" >/dev/null 2>&1 ; then # Not for a user having all rights
        allow_directory "${file}/sub"
        encode "" "deny_directory ${file}/sub ; (sleep 2 ; allow_directory ${file}/sub) >/dev/null 2>&1 &" "${file}"
        check_not_changed
        encode "" "deny_directory ${file}/sub" "${file}"
        check_changed "Error: undecodable directory (can not be read again after the encoding)." "sub (" "Warning: ${file}.mkv is not checked, the input can not be read again after the encoding"
        if contains "${message}" "${cmd_stderr}" ; then
            echo "NOK: ${test}/${file}, false change of the input: ${cmd_stderr}" >&${fd}
            status=1
        fi
    fi
    allow_directory "${file}/sub"

    clean
popd >/dev/null 2>&1

exit ${status}
