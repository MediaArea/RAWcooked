#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

# files with 1 damaged block of compressed reversibility data: they are rejected with an error naming the files which are not right, the other files are
# decoded; the list has first the file without damage, then the damaged files with the files in the error, for the data of a file ("file") or for the data
# shared by the files of the track ("common"), a number is the position of a file having its name not readable
test="reversibilitydata"

file_message="Error: undecodable reversibility data of the file (damaged, or not enough memory)."
common_message="Error: undecodable reversibility data shared by the files of the track (damaged, or not enough memory)."

# lines after the line ${1} in the error, until the next error, in the variable named files
read_error_files() {
    local line found=
    files=
    while IFS= read -r line ; do
        if [ "${line}" == "${1}" ] ; then
            found=1
        elif [ -n "${found}" ] ; then
            [[ "${line}" == " "* ]] || break
            line="${line##*[/\\]}"
            line="${line#"${line%%[! ]*}"}"
            files="${files}${files:+, }${line}"
        fi
    done <<< "${cmd_stderr}"
}

pushd "${files_path}/BuggyPackages/DamagedReversibilityData" >/dev/null 2>&1 || fatal "internal" "directory BuggyPackages/DamagedReversibilityData not found in the test files"
    while read -r file issues <&3 ; do
        if [ ! -e "${file}" ] ; then
            echo "NOK: ${test}/${file}, file not found" >&${fd}
            status=1
            continue
        fi

        if [ -z "${issues}" ] ; then
            clean
            reference="${file}.RAWcooked"
            run_rawcooked --check "${file}"
            check_success "check failed" "checked"
            run_rawcooked --decode "${file}"
            check_success "decoding failed" "decoded" && echo "OK: ${test}/${file}, decoded" >&${fd}
            continue
        fi

        expected_file=
        expected_common=
        wrong=" "
        for issue in ${issues} ; do
            name="${issue#*:}"
            case "${name}" in
                [0-9]) expected="file ${name} of the track (name not readable)" ; wrong="${wrong}00000${name} " ;;
                *)     expected="${name}" ; wrong="${wrong}${name%.*} " ;;
            esac
            if [ "${issue%%:*}" == "file" ] ; then
                expected_file="${expected_file}${expected_file:+, }${expected}"
            else
                expected_common="${expected_common}${expected_common:+, }${expected}"
            fi
        done

        file_status=OK
        for action in --check --decode ; do
            run_rawcooked ${action} "${file}"
            if ! check_failure "${action} failed" "${action} succeeded" ; then
                file_status=NOK
                continue
            fi
            read_error_files "${file_message}"
            error_file="${files}"
            read_error_files "${common_message}"
            if [ "${error_file}" != "${expected_file}" ] || [ "${files}" != "${expected_common}" ] ; then
                echo "NOK: ${test}/${file}, ${action}, unexpected message: ${cmd_stderr}" >&${fd}
                status=1
                file_status=NOK
            fi
        done

        # the other files
        while IFS= read -r path ; do
            name="${path##*/}"
            if ! contains " ${name%.*} " "${wrong}" && ! cmp -s "${reference}/${path}" "${file}.RAWcooked/${path}" ; then
                echo "NOK: ${test}/${file}, ${path} is not same as without damage" >&${fd}
                status=1
                file_status=NOK
            fi
        done <<< "$(cd "${reference}" && find . -type f)"
        if [ "${file_status}" == "OK" ] ; then
            echo "OK: ${test}/${file}, damaged reversibility data detected" >&${fd}
        fi
    done 3< "${script_path}/reversibilitydata.txt"

    clean
popd >/dev/null 2>&1

exit ${status}
