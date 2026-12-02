#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="sanitization"

# names of the decoded files never out of the output directory, also with a crafted file (directory traversals, absolute names, "\" on Windows):
# a package is encoded, then names are replaced (same size) in the Matroska file, for the files of a track, for an attachment and for a directory;
# the file system metadata is not restored on a file out of the output directory either

# permissions (not on Windows) and modification time of ${1}
case "${OSTYPE}" in
    darwin*|bsd*)
        fs_stat() { stat -f '%Lp %m' "${1}" 2>/dev/null; }
        ;;
    *)
        if test -n "${WINDOWS}" ; then
            fs_stat() { stat -c '%Y' "${1}" 2>/dev/null; }
        else
            fs_stat() { stat -c '%a %Y' "${1}" 2>/dev/null; }
        fi
        ;;
esac

# ${1} with each occurrence of ${2} replaced by ${3} (same size), in ${4}
craft() {
    if [ "${#2}" -ne "${#3}" ] ; then
        fatal "internal" "crafted name '${3}' has not the size of '${2}'"
    fi
    A="${2}" B="${3}" perl -0777 -pe 'BEGIN { $a = $ENV{A}; $b = $ENV{B} } s/\Q$a\E/$b/g' "${1}" > "${4}" || fatal "internal" "perl command failed"
}

# decoding of ${1} in a deep output directory, the files and directories are expected in it with the names ${2}..., and nothing elsewhere;
# if ${outside} is set, a file with this name is created in the root directory before the decoding and must not be modified
check_decoded() {
    local mkv="${1}" name extra outside_stat
    shift
    rm -fr "${root}"
    mkdir -p "${output}" || fatal "internal" "mkdir command failed"
    if [ -n "${outside}" ] ; then
        printf 'outside\n' > "${root}/${outside}" || fatal "internal" "printf command failed"
        chmod 0644 "${root}/${outside}" && touch -m -d "2010-06-15T12:00:00" "${root}/${outside}" || fatal "internal" "touch command failed"
        outside_stat="$(fs_stat "${root}/${outside}")"
    fi
    run_rawcooked --decode "${mkv}" -o "${output}/"
    check_success "decoding failed" "decoded" || return
    for name in "${@}" ; do
        if [ -e "${output}/${name}" ] ; then
            echo "OK: ${test}/${mkv}, ${name} in the output directory" >&${fd}
        else
            echo "NOK: ${test}/${mkv}, ${name} missing in the output directory" >&${fd}
            status=1
        fi
    done
    extra="$(find "${root}" ! -path "${output}" ! -path "${output}/*" ! -path "${root}/${outside:-/}" | grep -v -x -F -e "${root}" -e "${root}/a" -e "${root}/a/b" -e "${root}/a/b/c" -e "${root}/a/b/c/d")"
    if [ -n "${extra}" ] ; then
        echo "NOK: ${test}/${mkv}, written out of the output directory: $(echo "${extra}" | tr '\n' ' ')" >&${fd}
        status=1
    fi
    if [ -n "${outside}" ] ; then
        if [ "$(cat "${root}/${outside}")" != "outside" ] || [ "$(fs_stat "${root}/${outside}")" != "${outside_stat}" ] ; then
            echo "NOK: ${test}/${mkv}, ${outside} out of the output directory modified ($(fs_stat "${root}/${outside}") instead of ${outside_stat})" >&${fd}
            status=1
        else
            echo "OK: ${test}/${mkv}, ${outside} out of the output directory not modified" >&${fd}
        fi
    fi
    if [ -e "/tmp/sanitization_x.txt" ] || [ -e "/tmp/sanitization_dir_abc" ] ; then
        echo "NOK: ${test}/${mkv}, file or directory written with an absolute name" >&${fd}
        rm -fr "/tmp/sanitization_x.txt" "/tmp/sanitization_dir_abc"
        status=1
    fi
}

source_dpx="$(ls "${files_path}/Formats/DPX/Flavors/RGBA_8_FilledA_BE/"*.dpx 2>/dev/null | head -n 1)"
if [ -z "${source_dpx}" ] ; then
    fatal "internal" "DPX file not found in the test files"
fi

pushd "${files_path}" >/dev/null 2>&1
    file="sanitize_pkg"
    root="${files_path}/sanitize_out"
    output="${root}/a/b/c/d/e" # 5 levels, as the directory traversals
    rm -fr "${file}" "${root}"
    mkdir -p "${file}" || fatal "internal" "mkdir command failed"
    for i in 1 2 3 ; do
        cp "${source_dpx}" "${file}/frame_000${i}.dpx" || fatal "internal" "cp command failed"
    done
    printf 'attachment\n' > "${file}/xxxxxx.txt" || fatal "internal" "printf command failed"
    chmod 0600 "${file}/xxxxxx.txt" && touch -m -d "2002-03-04T05:06:07" "${file}/xxxxxx.txt" || fatal "internal" "touch command failed"
    mkdir "${file}/emptydir_abc" && touch -m -d "2003-03-04T05:06:07" "${file}/emptydir_abc" || fatal "internal" "mkdir command failed"
    rm -fr "/tmp/sanitization_x.txt" "/tmp/sanitization_dir_abc"

    for version in 1 2 ; do
        mkv="v${version}.mkv"
        run_rawcooked --output-version ${version} "${file}" -o "${mkv}"
        check_success "encoding failed" "encoded" || continue

        # names with directory traversals ("frame_01.dpx": the names of the other files of the track have the same mask, their last digit differs)
        # (the metadata of the attachment, other permissions and time, must not go to a file with the name before its sanitization)
        craft "${mkv}" "${file}/xxxxxx.txt" "../../../../../evil.txt" "traversal_attachment_${mkv}"
        outside="evil.txt"
        check_decoded "traversal_attachment_${mkv}" "evil.txt" "${file}/frame_0001.dpx"
        outside=
        craft "${mkv}" "${file}/frame_0001.dpx" "../../../../../frame_01.dpx" "traversal_track_${mkv}"
        check_decoded "traversal_track_${mkv}" "frame_01.dpx" "frame_02.dpx" "frame_03.dpx" "${file}/xxxxxx.txt"
        craft "${mkv}" "${file}/emptydir_abc" "../../../../../outsidedir" "traversal_directory_${mkv}"
        check_decoded "traversal_directory_${mkv}" "outsidedir" "${file}/xxxxxx.txt"

        # absolute names
        craft "${mkv}" "${file}/xxxxxx.txt" "/tmp/sanitization_x.txt" "absolute_attachment_${mkv}"
        check_decoded "absolute_attachment_${mkv}" "tmp/sanitization_x.txt"
        craft "${mkv}" "${file}/emptydir_abc" "/tmp/sanitization_dir_abc" "absolute_directory_${mkv}"
        check_decoded "absolute_directory_${mkv}" "tmp/sanitization_dir_abc"

        # "\" as path separator (Windows only, a valid character elsewhere)
        if test -n "${WINDOWS}" ; then
            craft "${mkv}" "${file}/frame_0001.dpx" '..\..\..\..\..\frame_01.dpx' "backslash_track_${mkv}"
            check_decoded "backslash_track_${mkv}" "frame_01.dpx" "frame_02.dpx" "frame_03.dpx"
        fi
    done

    rm -fr "${root}"
    clean
popd >/dev/null 2>&1

exit ${status}
