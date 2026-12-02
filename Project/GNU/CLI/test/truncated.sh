#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="truncated"

# decoding of truncated or corrupted Matroska files: it ends (no endless parsing of an incomplete element header at the end of the file) without crash

source_dpx="$(ls "${files_path}/Formats/DPX/Flavors/RGBA_8_FilledA_BE/"*.dpx 2>/dev/null | head -n 1)"
if [ -z "${source_dpx}" ] ; then
    fatal "internal" "DPX file not found in the test files"
fi

pushd "${files_path}" >/dev/null 2>&1
    file="truncated_pkg"
    rm -fr "${file}"
    mkdir -p "${file}" || fatal "internal" "mkdir command failed"
    for i in 1 2 3 ; do
        cp "${source_dpx}" "${file}/frame_000${i}.dpx" || fatal "internal" "cp command failed"
    done

    for version in 1 2 ; do
        mkv="v${version}.mkv"
        run_rawcooked --output-version ${version} "${file}" -o "${mkv}"
        check_success "encoding failed" "encoded" || continue
        size=$(${fsize} "${mkv}")

        # truncated files, the end of the reversibility data in version 2 (a timeout or a crash is reported by run_rawcooked)
        for cut in $(seq 1 64) ; do
            head -c $((size - cut)) "${mkv}" > "truncated_${mkv}" || fatal "internal" "head command failed"
            rm -fr "truncated_${mkv}.RAWcooked"
            run_rawcooked --decode "truncated_${mkv}"
        done
        echo "OK: ${test}/${mkv}, decoding of truncated files ended" >&${fd}

        # a byte added in the reversibility data (version 2: at the end of the file, the last element header is incomplete)
        if [ "${version}" -eq "2" ] ; then
            A="${file}/frame_0001.dpx" B="${file}/frame_00001.dpx" perl -0777 -pe 'BEGIN { $a = $ENV{A}; $b = $ENV{B} } s/\Q$a\E/$b/g' "${mkv}" > "shifted_${mkv}" || fatal "internal" "perl command failed"
            run_rawcooked --decode "shifted_${mkv}"
            if check_failure "decoding of a corrupted file failed" "decoding of a corrupted file succeeded" ; then
                echo "OK: ${test}/shifted_${mkv}, decoding of a corrupted file ended with an error" >&${fd}
            fi
        fi
    done

    clean
popd >/dev/null 2>&1

exit ${status}
