#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="exclude"

if test -n "${WSL}" ; then
    exit 77 # The patterns are changed for rawcooked as a Windows program
fi

set -f # The patterns are for rawcooked

message="excluded from the input (see --exclude and --no-exclude):"

# content of the input directory, without the files that the systems or storage devices write; an AppleDouble file (._name) may be needed if it is not the one of an image
user_files="._note.txt note.txt perftest.raw scan/._image_0001.sd2 scan/._image_0099.dpx scan/image_0001.dpx scan/image_0002.dpx scan/image_0003.dpx scan/image_0004.dpx scan/image_0005.dpx scan/perftest.raw scan/proxy/a.mov scan/proxy/sub/b.txt"
system_files=".DS_Store desktop.ini thumbs.DB scan/._image_0001.dpx scan/Thumbs.db scan/@eaDir/image_0001.dpx/thumb.jpg .Trash-1000/files/note.txt"

create_input() {
    local name
    mkdir -p "${file}/scan"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -r 1 -t 5 -start_number 1 "${file}/scan/image_%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    for name in ${user_files} ${system_files} ; do
        if [[ "${name}" != *"/image_"*".dpx" || "${name}" == *"._"* ]] ; then
            mkdir -p "$(dirname "${file}/${name}")"
            echo "${name}" > "${file}/${name}"
        fi
    done
}

# lines ${*} (starting with "Info: " for the first one, then with the indentation of the names) in the messages of the last command
check_info() {
    local name lines="Info: ${1}" newline=$'\n'
    shift
    for name in "${@}" ; do
        lines="${lines}${newline}      ${name}"
    done
    if ! contains "${lines}${newline}" "${cmd_stderr}${newline}" ; then
        echo "NOK: ${test}/${file}, '${lines}' expected: ${cmd_stderr}" >&${fd}
        status=1
    fi
}

# encoding with the options after the 2nd parameter, then decoding: exactly the files ${1} (names in alphabetical order), and the info line is ${2}
check_package() {
    local expected="${1}" info="${2}" names name
    shift 2
    run_rawcooked -y "${@}" "${file}"
    if ! check_success "encoding failed" "encoded" ; then
        return
    fi
    if [ -n "${info}" ] ; then
        check_info "${info} ${message}"
    elif contains "excluded" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file} ${*}, unwanted info: ${cmd_stderr}" >&${fd}
        status=1
    fi
    rm -fr "${file}.mkv.RAWcooked"
    run_rawcooked -y "${file}.mkv"
    if ! check_success "mkv decoding failed" "mkv decoded" ; then
        return
    fi
    names="$(cd "${file}.mkv.RAWcooked/${file}" && find . -type f | sed 's/^\.\///' | LC_ALL=C sort)"
    if [ "${names}" != "$(tr ' ' '\n' <<< "${expected}" | LC_ALL=C sort)" ] ; then
        echo "NOK: ${test}/${file} ${*}, wrong list of decoded files: ${names}" >&${fd}
        status=1
        return
    fi
    for name in ${expected} ; do
        check_files "${file}/${name}" "${file}.mkv.RAWcooked/${file}/${name}" -n
    done
    echo "OK: ${test}/${file} ${*}" >&${fd}
}

# the files ${1} without the ones after it
without() {
    local name list=" ${1} "
    shift
    for name in "${@}" ; do
        list="${list/ ${name} / }"
    done
    list="${list# }"
    echo "${list% }"
}

# the option is refused with the message ${1}
check_refused() {
    local line="${1}"
    shift
    run_rawcooked -y "${@}"
    if check_failure "option rejected" "option accepted" && ! contains "${line}" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file} ${*}, wrong error message: ${cmd_stderr}" >&${fd}
        status=1
    fi
}

pushd "${files_path}" >/dev/null 2>&1
    file="exclude_input"
    create_input

    # default names, any case
    check_package "${user_files}" "2 directories (with their content) and 5 files" --check
    run_rawcooked -d "${file}"
    check_info "2 directories (with their content) and 5 files ${message}" "${file}/.Trash-1000/" "${file}/scan/@eaDir/" "${file}/.DS_Store" "${file}/desktop.ini" "${file}/scan/._image_0001.dpx" "${file}/scan/Thumbs.db" "${file}/thumbs.DB"

    # analysis only
    run_rawcooked --info "${file}"
    check_info "2 directories (with their content) and 5 files ${message}" "${file}/.Trash-1000/"

    # only the first files are shown, all of them are in the log; with --quiet, only the count is shown
    for name in "" --quiet ; do
        rm -f "${file}.log"
        run_rawcooked --info ${name} --log-name "${file}.log" --exclude "*.dpx" --exclude "*.raw" "${file}"
        read_file log "${file}.log"
        if [ -n "${name}" ] ; then
            check_info "2 directories (with their content) and 13 files ${message%:}."
        else
            check_info "2 directories (with their content) and 13 files ${message}" "${file}/.Trash-1000/" "${file}/scan/@eaDir/"
        fi
        if [ -n "${name}" ] && contains "      ${file}/" "${cmd_stderr}" || ! contains "      ${file}/thumbs.DB" "${log}" || contains "..." "${log}" ; then
            echo "NOK: ${test}/${file} ${name}, wrong list of files: ${cmd_stderr}, log: ${log}" >&${fd}
            status=1
        fi
    done

    # without the default names, then with only other names
    check_package "${user_files} ${system_files}" "" --no-exclude
    check_package "$(without "${user_files} ${system_files}" perftest.raw scan/perftest.raw)" "2 files" --exclude "*.raw" --no-exclude

    # other names are added to the default ones: pattern on the name, several options, any case, one character
    check_package "$(without "${user_files}" perftest.raw scan/perftest.raw)" "2 directories (with their content) and 7 files" --exclude "PerfTest.RAW"
    check_package "$(without "${user_files}" perftest.raw scan/perftest.raw note.txt)" "2 directories (with their content) and 8 files" --exclude "perf????.raw" --exclude "n*t"
    check_package "${user_files}" "2 directories (with their content) and 5 files" --exclude "perf???.raw" --exclude "erftest.raw" --exclude "perftest" --exclude "scan/perftest"

    # pattern on the path from the input directory
    check_package "$(without "${user_files}" scan/perftest.raw)" "2 directories (with their content) and 6 files" --exclude "scan/*.raw"
    check_package "$(without "${user_files}" perftest.raw)" "2 directories (with their content) and 6 files" --exclude "./perftest.raw"
    check_package "${user_files}" "2 directories (with their content) and 5 files" --exclude "*/b.txt"

    # path beginning with the input directory, except if there is a directory with this path in it
    for name in "${file}/note.txt" "${files_path}/${file}/note.txt" "${file}//./note.txt" ".//note.txt" ; do
        run_rawcooked --info --exclude "${name}" "${file}"
        check_info "2 directories (with their content) and 6 files ${message}" "${file}/.Trash-1000/" "${file}/scan/@eaDir/" "${file}/.DS_Store" "${file}/desktop.ini" "${file}/note.txt"
    done
    mkdir "${file}/${file}"
    echo 1 > "${file}/${file}/note.txt"
    run_rawcooked --info --no-exclude --exclude "${file}/note.txt" "${file}"
    check_info "1 file ${message}" "${file}/${file}/note.txt"
    rm -r "${file}/${file}"

    # patterns without effect
    run_rawcooked --info --exclude "note.txt" --exclude "../${file}/note.txt" --exclude "scan/note.txt" --exclude "n*.txt" "${file}"
    check_info "nothing in the input directory matches --exclude \"../${file}/note.txt\"."
    check_info "nothing in the input directory matches --exclude \"scan/note.txt\"."
    if contains "matches --exclude \"n" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, info about a used pattern: ${cmd_stderr}" >&${fd}
        status=1
    fi
    if test -n "${WINDOWS}" ; then
        check_package "$(without "${user_files}" scan/perftest.raw)" "2 directories (with their content) and 6 files" --exclude "scan\\perf*"
    fi

    # directory with its content; with a separator at the end, not a file
    check_package "$(without "${user_files}" scan/proxy/a.mov scan/proxy/sub/b.txt)" "3 directories (with their content) and 5 files" --exclude "proxy"
    check_package "$(without "${user_files}" scan/proxy/sub/b.txt)" "3 directories (with their content) and 5 files" --exclude "scan/proxy/*/" --exclude "note.txt/"

    # images: the last ones are not read by FFmpeg, in the middle it is a gap
    check_package "$(without "${user_files}" scan/image_0004.dpx scan/image_0005.dpx)" "2 directories (with their content) and 7 files" --check --exclude "image_0004.dpx" --exclude "image_0005.dpx"
    check_package "$(without "${user_files}" scan/image_0001.dpx)" "2 directories (with their content) and 6 files" --check --exclude "image_0001.dpx"
    check_package "$(without "${user_files}" scan/image_0003.dpx)" "2 directories (with their content) and 6 files" --check --accept-gaps --exclude "image_0003.dpx"
    if contains "with gaps" "$(rawcooked --info --exclude image_0005.dpx "${file}" 2>&1)" || ! contains "with gaps" "$(rawcooked --info --exclude image_0003.dpx "${file}" 2>&1)" ; then
        echo "NOK: ${test}/${file}, wrong info about the gaps" >&${fd}
        status=1
    fi
    check_refused "gap in file names" --no-accept-gaps --exclude "image_0003.dpx" "${file}"

    # images after a missing one: FFmpeg must not search the missing one
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -r 1 -t 12 -start_number 7 "${file}/scan/image_%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    check_package "${user_files}" "2 directories (with their content) and 17 files" --check --exclude "image_0007.dpx" --exclude "image_0008.dpx" --exclude "image_0009.dpx" --exclude "image_001?.dpx"
    for name in 07 08 09 10 11 12 13 14 15 16 17 18 ; do
        rm "${file}/scan/image_00${name}.dpx"
    done

    # checksum file having the names of excluded files
    pushd "${file}" >/dev/null 2>&1
        ${md5cmd} ${user_files} thumbs.DB scan/._image_0001.dpx scan/@eaDir/image_0001.dpx/thumb.jpg > "${temp_path}/exclude.md5"
    popd >/dev/null 2>&1
    mv "${temp_path}/exclude.md5" "${file}/note.md5"
    listed="3 files listed in a checksum file are excluded from the input, the checksum file does not match the package:"
    not_found="3 files listed in a checksum file are not in the package, their names are in the excluded names (see --exclude and --no-exclude):"
    run_rawcooked --conch --hash "${file}"
    check_success "conformance check of the directory failed" "conformance of the directory checked"
    check_info "${listed}" "${file}/scan/._image_0001.dpx" "${file}/scan/@eaDir/image_0001.dpx/thumb.jpg" "${file}/thumbs.DB"
    run_rawcooked -y "${file}"
    check_success "encoding failed" "encoded"
    check_info "${listed}" "${file}/scan/._image_0001.dpx" "${file}/scan/@eaDir/image_0001.dpx/thumb.jpg" "${file}/thumbs.DB"
    run_rawcooked --conch "${file}.mkv"
    check_success "conformance check failed" "conformance checked"
    cmd_stderr="${cmd_stdout}"
    check_info "${not_found}" "${file}/scan/._image_0001.dpx" "${file}/scan/@eaDir/image_0001.dpx/thumb.jpg" "${file}/thumbs.DB"
    run_rawcooked --conch --no-exclude "${file}.mkv"
    if check_failure "missing files rejected" "missing files accepted" && ! contains "listed in hash file but not present" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}.mkv, missing files not found by the check of the hash file" >&${fd}
        status=1
    fi

    # files listed in the checksum file and really missing, excluded names or not
    rm "${file}/thumbs.DB" "${file}/scan/._image_0001.sd2"
    run_rawcooked --conch --hash "${file}"
    if check_failure "missing files rejected" "missing files accepted" && ! contains "listed in hash file but not present"$'.\n'"       ${file}/scan/._image_0001.sd2"$'\n'"       ${file}/thumbs.DB" "${cmd_stderr}" ; then
        echo "NOK: ${test}/${file}, missing files not found by the check of the hash file: ${cmd_stderr}" >&${fd}
        status=1
    fi
    echo "scan/._image_0001.sd2" > "${file}/scan/._image_0001.sd2"
    rm "${file}/note.md5"

    # names given as input
    cp "${file}/note.txt" "${temp_path}/note.txt"
    mkdir -p "${file}/@eaDir"
    cp "${file}/scan/image_0001.dpx" "${file}/@eaDir/._image_0001.dpx"
    run_rawcooked -y --file --exclude "*.dpx" "${file}/@eaDir/._image_0001.dpx" -o "${file}.mkv"
    check_success "file given as input excluded" "file given as input"
    mv "${file}/@eaDir/._image_0001.dpx" "${file}/@eaDir/image_0001.dpx"
    run_rawcooked -y "${file}/@eaDir" -o "${file}.mkv"
    check_success "directory given as input excluded" "directory given as input"
    rm -fr "${file}/@eaDir"

    # input file, and input directory having only excluded files, with a shorter path
    mkdir -p "exclude_other"
    echo 1 > "exclude_other/Thumbs.db"
    run_rawcooked -y --file "${file}/scan/image_0001.dpx" "exclude_other" -o "${file}.mkv"
    check_success "encoding failed" "encoded"
    check_info "1 file ${message}" "exclude_other/Thumbs.db"

    # edit
    cp "${file}/scan/image_0002.dpx" "${temp_path}/image_0002.dpx"
    mkdir "${file}/scan/#recycle"
    cp "${file}/scan/image_0002.dpx" "${file}/scan/#recycle/image_0002.dpx"
    rawcooked -y --edit "Project name=test" "${file}" </dev/null >/dev/null 2>"${temp_path}/stderr"
    cmd_status="${?}"
    read_file cmd_stderr "${temp_path}/stderr"
    check_success "edit failed" "edited"
    if cmp -s "${file}/scan/image_0002.dpx" "${temp_path}/image_0002.dpx" || ! cmp -s "${file}/scan/#recycle/image_0002.dpx" "${temp_path}/image_0002.dpx" ; then
        echo "NOK: ${test}/${file}, edit: only the files which are not excluded must be edited" >&${fd}
        status=1
    fi

    # errors
    check_refused "Error: all files of the input are excluded" --exclude "*" "${file}"
    check_refused "Error: missing argument for option '--exclude'." "${file}" --exclude

    clean
popd >/dev/null 2>&1

exit ${status}
