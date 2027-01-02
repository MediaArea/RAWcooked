#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="truncated"

# decoding and check of truncated or corrupted Matroska files: they end with an error (no endless parsing of an incomplete element header at the end of the
# file, no silent acceptance of an incomplete element) and without crash, and the partial values of the incomplete elements are not used

source_dpx="$(ls "${files_path}/Formats/DPX/Flavors/RGBA_8_FilledA_BE/"*.dpx 2>/dev/null | head -n 1)"
if [ -z "${source_dpx}" ] ; then
    fatal "internal" "DPX file not found in the test files"
fi

# permissions (not on Windows) and modification time in seconds of ${1}
case "${OSTYPE}" in
    darwin*|bsd*)
        fs_stat() { stat -f '%Lp %m' "${1}" 2>/dev/null; }
        ;;
    *)
        if test -n "${WINDOWS}" ; then
            fs_stat() { echo "- $(stat -c '%Y' "${1}" 2>/dev/null)"; }
        else
            fs_stat() { stat -c '%a %Y' "${1}" 2>/dev/null; }
        fi
        ;;
esac

# the files and directories decoded from ${1} are in ${reference} (complete file decoded), with the same permissions and not an older modification time,
# the content of a file is the beginning of the content of the file of the package: no partial value (e.g. a name, a time or permissions) of an
# incomplete element is used, only the available part of the content of a file is written
check_partial() {
    local mkv="${1}" description="${2}" path result expected
    [ -d "${mkv}.RAWcooked" ] || return 0
    while IFS= read -r path ; do
        [ -n "${path}" ] || continue
        if [ ! -e "${reference}/${path}" ] ; then
            echo "NOK: ${test}/${mkv}, ${description}, ${path} is not in the package" >&${fd}
            status=1
            partial=
            continue
        fi
        # not "cmp -s -n": the BSD one (macOS) reports a difference as soon as the sizes are different, before the limit is applied
        if [ -f "${mkv}.RAWcooked/${path}" ] && ! head -c "$(${fsize} "${mkv}.RAWcooked/${path}")" "${reference}/${path}" | cmp -s "${mkv}.RAWcooked/${path}" - ; then
            echo "NOK: ${test}/${mkv}, ${description}, ${path} is not a part of the file of the package" >&${fd}
            status=1
            partial=
        fi
        result=($(fs_stat "${mkv}.RAWcooked/${path}"))
        expected=($(fs_stat "${reference}/${path}"))
        if [ "${result[0]}" != "${expected[0]}" ] || [ "${result[1]}" -lt "${expected[1]}" ] ; then
            echo "NOK: ${test}/${mkv}, ${description}, ${path} has wrong metadata (${result[*]} instead of ${expected[*]})" >&${fd}
            status=1
            partial=
        fi
    done <<< "$(cd "${mkv}.RAWcooked" && find * 2>/dev/null)"
    chmod -R u+rwX "${mkv}.RAWcooked" 2>/dev/null # Still removable if wrong permissions were restored
}

# ${1} is rejected with an error by each action of ${3}... (a timeout or a crash is reported by run_rawcooked)
check_rejected() {
    local mkv="${1}" description="${2}" action local_status=0
    shift 2
    for action in "${@}" ; do
        chmod -R u+rwX "${mkv}.RAWcooked" 2>/dev/null
        rm -fr "${mkv}.RAWcooked"
        run_rawcooked ${action} "${mkv}"
        if ! check_failure "${mkv} ${description}, ${action} failed" "${mkv} ${description}, ${action} succeeded" ; then
            local_status=1
        elif ! contains "Error:" "${cmd_stderr}" || contains "no issue detected" "${cmd_stdout}${cmd_stderr}" ; then
            echo "NOK: ${test}/${mkv}, ${description}, ${action} failed without an error about the content" >&${fd}
            status=1
            local_status=1
        fi
        if [ -n "${reference}" ] ; then
            check_partial "${mkv}" "${description}"
        fi
    done
    return ${local_status}
}

pushd "${files_path}" >/dev/null 2>&1
    file="truncated_pkg"
    rm -fr "${file}"
    mkdir -p "${file}" || fatal "internal" "mkdir command failed"
    for i in 1 2 3 ; do
        cp "${source_dpx}" "${file}/frame_000${i}.dpx" || fatal "internal" "cp command failed"
    done
    printf 'attachment\n' > "${file}/notes.txt" || fatal "internal" "printf command failed"
    : > "${file}/empty.txt" || fatal "internal" "file creation failed"

    for version in 1 2 ; do
        mkv="v${version}.mkv"
        run_rawcooked --output-version ${version} "${file}" -o "${mkv}"
        check_success "encoding failed" "encoded" || continue
        size=$(${fsize} "${mkv}")

        # complete file
        run_rawcooked --decode "${mkv}"
        if check_success "decoding failed" "decoded" ; then
            check_directories "${file}" "${mkv}.RAWcooked" -n
        fi

        # truncated files: the index (not used by the decoding) at the end in version 1, the reversibility data with the attachment at the end in version 2
        rejected=1
        partial=1
        reference="${mkv}.RAWcooked"
        actions="--decode --check" # Check only for the first one, it has the same parsing
        for cut in $(seq 1 64) ; do
            head -c $((size - cut)) "${mkv}" > "truncated_${mkv}" || fatal "internal" "head command failed"
            check_rejected "truncated_${mkv}" "without its last ${cut} bytes" ${actions} || rejected=
            # the expected and the actual sizes are in the error
            if ! contains "end offset ${size}, file size $((size - cut))" "${cmd_stderr}" ; then
                echo "NOK: ${test}/truncated_${mkv}, without its last ${cut} bytes, sizes not in the error" >&${fd}
                status=1
                rejected=
            fi
            actions="--decode"
        done
        reference=
        if [ -n "${rejected}" ] ; then
            echo "OK: ${test}/${mkv}, truncated files rejected" >&${fd}
        fi
        if [ -n "${partial}" ] ; then
            echo "OK: ${test}/${mkv}, no partial value of the truncated files used" >&${fd}
        fi

        # the content which is still complete is decoded (version 1: all of it)
        if [ "${version}" -eq "1" ] ; then
            head -c $((size - 10)) "${mkv}" > "truncated_${mkv}" || fatal "internal" "head command failed"
            rm -fr "truncated_${mkv}.RAWcooked"
            run_rawcooked --decode "truncated_${mkv}"
            check_directories "${file}" "truncated_${mkv}.RAWcooked" -n
        fi

        # a byte added in the reversibility data (version 2: at the end of the file, the last element header is incomplete)
        if [ "${version}" -eq "2" ] ; then
            A="${file}/frame_0001.dpx" B="${file}/frame_00001.dpx" perl -0777 -pe 'BEGIN { $a = $ENV{A}; $b = $ENV{B} } s/\Q$a\E/$b/g' "${mkv}" > "shifted_${mkv}" || fatal "internal" "perl command failed"
            if check_rejected "shifted_${mkv}" "with a byte added" --decode --check ; then
                echo "OK: ${test}/shifted_${mkv}, corrupted file rejected" >&${fd}
            fi
        fi

        # RawCookedSegment ending in the middle of the header of its LibraryVersion element, and a size of LibraryVersion bigger than the file
        perl -0777 -pe 's/(\x20\x72\x73)[\x80-\xFF](\xF0\x89RAWcooked\xF1)./$1\x8C$2\x08/s' "${mkv}" > "oversized_${mkv}" || fatal "internal" "perl command failed"
        if cmp -s "${mkv}" "oversized_${mkv}" ; then
            fatal "internal" "RawCookedSegment not found"
        fi
        if check_rejected "oversized_${mkv}" "with an element bigger than its parent" --decode --check ; then
            if contains "element at offset " "${cmd_stderr}" && contains ", parent end offset " "${cmd_stderr}" ; then
                echo "OK: ${test}/oversized_${mkv}, corrupted file rejected" >&${fd}
            else
                echo "NOK: ${test}/oversized_${mkv}, offsets not in the error" >&${fd}
                status=1
            fi
        fi
    done

    clean
popd >/dev/null 2>&1

exit ${status}
