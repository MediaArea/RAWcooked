#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="filesystem"

# file system metadata (times, permissions) of the files and of the directories (also empty or read-only ones), restored by the decoding as ZIP archivers do

# permissions (not on Windows, emulated there), modification and access times (in seconds with 9 decimals, access time not on Windows where stat reads
# the files), creation time where it is restored (macOS, Windows)
case "${OSTYPE}" in
    darwin*|bsd*)
        fs_stat() { stat -f '%Lp %Fm %Fa %FB' "${1}" 2>/dev/null; }
        ;;
    *)
        if test -n "${WINDOWS}" ; then
            fs_stat() { stat -c '%.9Y %.9W' "${1}" 2>/dev/null; }
        else
            fs_stat() { stat -c '%a %.9Y %.9X' "${1}" 2>/dev/null; } # creation time not restorable on Linux
        fi
        ;;
esac

# modification time ${2} and access time ${3} (local time, YYYY-MM-DDThh:mm:SS[.frac], accepted by GNU and BSD touch) of ${1}
set_times() {
    touch -m -d "${2}" "${1}" && touch -a -d "${3}" "${1}" || fatal "internal" "touch command failed"
}

# metadata of each path of ${paths} in ${1} compared with the expected one, ${2} is the step for the messages,
# only the paths after ${2} if any
check_metadata() {
    local i result only
    for ((i = 0; i < ${#paths[@]}; i++)) ; do
        if [ ${#} -gt 2 ] ; then
            for only in "${@:3}" "" ; do
                [ "${paths[i]}" = "${only}" ] && break
            done
            [ -n "${only}" ] || continue
        fi
        result="$(fs_stat "${1}/${paths[i]}")"
        if [ "${result}" != "${expected[i]}" ] ; then
            echo "NOK: ${test}/${paths[i]}, ${2}, file system metadata is '${result}' instead of '${expected[i]}'" >&${fd}
            status=1
        else
            echo "OK: ${test}/${paths[i]}, ${2}, file system metadata restored" >&${fd}
        fi
    done
}

# read and write access for the deletion of the files (read-only directories, directory which can not be read)
allow_write() {
    chmod -R u+rwX "${@}" 2>/dev/null
}

source_dpx="$(ls "${files_path}/Formats/DPX/Flavors/RGBA_8_FilledA_BE/"*.dpx 2>/dev/null | head -n 1)"
if [ -z "${source_dpx}" ] ; then
    fatal "internal" "DPX file not found in the test files"
fi

pushd "${files_path}" >/dev/null 2>&1
    file="filesystem_package"
    allow_write "${file}" "${file}.mkv.RAWcooked"
    rm -fr "${file}" "${file}.mkv" "${file}.mkv.RAWcooked"

    # package: an image sequence, an attachment, hidden files, a nested empty directory, an empty directory, a hidden directory, a read-only directory
    mkdir -p "${file}/images" "${file}/docs/empty_nested" "${file}/empty" "${file}/.hidden" "${file}/read_only" || fatal "internal" "mkdir command failed"
    for i in 1 2 3 ; do
        cp "${source_dpx}" "${file}/images/frame_000${i}.dpx" || fatal "internal" "cp command failed"
    done
    printf 'notes\n' > "${file}/docs/notes.txt" || fatal "internal" "printf command failed"
    printf 'read only\n' > "${file}/read_only/file.txt" || fatal "internal" "printf command failed"
    for path in ".hidden.txt" ".hidden/file.txt" ".hidden/.hidden.txt" "docs/hidden.txt" ; do
        printf '%s\n' "${path}" > "${file}/${path}" || fatal "internal" "printf command failed"
    done
    if test -n "${WINDOWS}" ; then # names starting with a dot are not hidden on Windows
        MSYS_NO_PATHCONV=1 attrib +H "${file}/docs/hidden.txt" && MSYS_NO_PATHCONV=1 attrib +H "${file}/.hidden" || fatal "internal" "attrib command failed"
    fi

    # content first, then the directories from the deepest (the creation of a content changes the modification time of its directory)
    chmod 640 "${file}/images/frame_0001.dpx"
    chmod 600 "${file}/docs/notes.txt"
    chmod 444 "${file}/read_only/file.txt"
    set_times "${file}/images/frame_0001.dpx"   "2001-01-01T01:01:01.5"         "2001-02-02T02:02:02.25"
    set_times "${file}/images/frame_0002.dpx"   "2001-01-01T01:01:02.5"         "2001-02-02T02:02:03"
    set_times "${file}/images/frame_0003.dpx"   "2001-01-01T01:01:03.5"         "2001-02-02T02:02:04"
    set_times "${file}/docs/notes.txt"          "1999-12-31T23:59:58.1234567"   "2030-01-01T00:00:00"
    set_times "${file}/.hidden.txt"             "2008-01-02T03:04:05"           "2008-01-02T03:04:06"
    set_times "${file}/read_only/file.txt"      "2002-03-04T05:06:07"           "2002-03-04T05:06:08"
    chmod 750 "${file}/images"
    chmod 700 "${file}/docs/empty_nested"
    chmod 711 "${file}/empty"
    set_times "${file}/images"                  "2003-03-03T03:03:03.75"        "2003-04-04T04:04:04"
    set_times "${file}/docs/empty_nested"       "2004-04-04T04:04:04.5"         "2004-05-05T05:05:05"
    set_times "${file}/docs"                    "2005-05-05T05:05:05"           "2005-06-06T06:06:06"
    set_times "${file}/empty"                   "1965-07-08T09:10:11.5"         "1966-07-08T09:10:11"
    set_times "${file}/.hidden"                 "2009-01-02T03:04:05"           "2009-01-02T03:04:06"
    set_times "${file}/read_only"               "2006-06-06T06:06:06"           "2006-07-07T07:07:07"
    chmod 555 "${file}/read_only"
    set_times "${file}"                         "2007-07-07T07:07:07.5"         "2007-08-08T08:08:08"

    # expected metadata, read before the encoding (which reads the files and lists the directories)
    paths=("" "images" "images/frame_0001.dpx" "images/frame_0002.dpx" "images/frame_0003.dpx" "docs" "docs/notes.txt" "docs/empty_nested" "empty" ".hidden.txt" ".hidden" "read_only" "read_only/file.txt")
    expected=()
    for path in "${paths[@]}" ; do
        expected[${#expected[@]}]="$(fs_stat "${file}/${path}")"
    done

    run_rawcooked --no-check-padding "${file}"
    if check_success "encoding failed" "encoded" ; then
        # decoding: files, empty directories and metadata of all of them
        run_rawcooked --decode "${file}.mkv"
        if check_success "decoding failed" "decoded" ; then
            check_metadata "${file}.mkv.RAWcooked/${file}" "decoded"
            check_directories "${file}" "${file}.mkv.RAWcooked" -n
        fi

        # decoding in existing directories: their metadata is not restored (the existing files with the same content are not modified), it is restored on the missing ones
        allow_write "${file}.mkv.RAWcooked"
        rm -f "${file}.mkv.RAWcooked/${file}/images/frame_0002.dpx"
        chmod 777 "${file}.mkv.RAWcooked/${file}/empty"
        set_times "${file}.mkv.RAWcooked/${file}/empty" "2020-01-01T00:00:00" "2020-01-01T00:00:00"
        set_times "${file}.mkv.RAWcooked/${file}/docs/empty_nested" "2020-01-01T00:00:00" "2020-01-01T00:00:00"
        rm -fr "${file}.mkv.RAWcooked/${file}/read_only" # created again, with its file
        existing=("docs/empty_nested" "empty") # without creation of a content, so without a change of their modification time
        for i in "${!existing[@]}" ; do
            existing_expected[i]="$(fs_stat "${file}.mkv.RAWcooked/${file}/${existing[i]}")"
        done
        run_rawcooked --decode "${file}.mkv"
        if check_success "decoding in existing directories failed" "decoded in existing directories" ; then
            for i in "${!existing[@]}" ; do
                result="$(fs_stat "${file}.mkv.RAWcooked/${file}/${existing[i]}")"
                if [ "${result}" != "${existing_expected[i]}" ] ; then
                    echo "NOK: ${test}/${existing[i]}, existing directory, file system metadata is '${result}' instead of '${existing_expected[i]}'" >&${fd}
                    status=1
                else
                    echo "OK: ${test}/${existing[i]}, existing directory, file system metadata not modified" >&${fd}
                fi
            done
            check_metadata "${file}.mkv.RAWcooked/${file}" "decoded in existing directories" "images/frame_0002.dpx" "read_only" "read_only/file.txt"
        fi

        # check only: nothing is created
        allow_write "${file}.mkv.RAWcooked"
        rm -fr "${file}.mkv.RAWcooked"
        run_rawcooked --check "${file}.mkv"
        if check_success "check failed" "checked" ; then
            if [ -e "${file}.mkv.RAWcooked" ] ; then
                echo "NOK: ${test}/${file}, directories created when only checking" >&${fd}
                status=1
            fi
        fi

        # check after encoding: the source files and directories are not modified (the access time is not tested, the files are read)
        for options in "--check" "--check --hash" ; do
            run_rawcooked -y --no-check-padding ${options} -o "${file}.mkv" "${file}"
            if check_success "encoding with ${options} failed" "encoded with ${options}" ; then
                for ((i = 0; i < ${#paths[@]}; i++)) ; do
                    result="$(fs_stat "${file}/${paths[i]}" | cut -d ' ' -f 1,2)"
                    if [ "${result}" != "$(echo "${expected[i]}" | cut -d ' ' -f 1,2)" ] ; then
                        echo "NOK: ${test}/${paths[i]}, source modified by the encoding with ${options}" >&${fd}
                        status=1
                    fi
                done
            fi
        done
    fi

    # directory which can not be read: error, its content is not silently missing (not tested if the access can not be denied, e.g. administrator)
    allow_write "${file}" "${file}.mkv.RAWcooked"
    rm -fr "${file}.mkv" "${file}.mkv.RAWcooked"
    mkdir "${file}/docs/denied" && printf 'denied\n' > "${file}/docs/denied/file.txt" || fatal "internal" "mkdir command failed"
    if test -n "${WINDOWS}" ; then
        deny_access "${file}/docs/denied"
    else
        chmod 0000 "${file}/docs/denied" # only the directory, chmod -R can not list its content after the change
    fi || fatal "internal" "access rights change failed"
    if test -n "${WINDOWS}" || ! ls "${file}/docs/denied" >/dev/null 2>&1 ; then
        run_rawcooked --no-check-padding "${file}"
        if check_failure "encoding with a directory which can not be read failed" "encoding with a directory which can not be read accepted" ; then
            if ! contains "denied" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${file}, directory which can not be read not in the error message" >&${fd}
                status=1
            elif [ -e "${file}.mkv" ] ; then
                echo "NOK: ${test}/${file}, file created with a directory which can not be read" >&${fd}
                status=1
            else
                echo "OK: ${test}/${file}, directory which can not be read rejected" >&${fd}
            fi
        fi
    fi
    if test -n "${WINDOWS}" ; then
        MSYS_NO_PATHCONV=1 icacls "${file}/docs/denied" /remove:d '*S-1-1-0' /T /Q >/dev/null
    fi

    allow_write "${file}" "${file}.mkv.RAWcooked"
    clean
popd >/dev/null 2>&1

exit ${status}
