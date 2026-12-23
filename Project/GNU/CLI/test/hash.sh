#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="hash"

while read file ; do
    if [ ! -e "${files_path}/${file}" ] ; then
        echo "NOK: ${test}/${file}, file not found" >&${fd}
        status=1
        continue
    fi

    output="${files_path}/${file}.mkv"

    # --output-version 1
    run_rawcooked --file --all --compute-output-hash "${files_path}/${file}"
    check_success "file rejected at input" "file accepted at input"
    
    computed_md5=$(echo "${cmd_stdout}" | sed -nE 's/.*MD5 is ([a-f0-9]{32}).*/\1/p')
    output_md5=$(${md5cmd} "${output}" | cut -d' ' -f1)
    
    # check result
    if [ "${computed_md5}" != "${output_md5}" ] ; then
        echo "NOK: ${test}/${file}, computed and output md5 differs, computed: ${computed_md5}, output: ${output_md5} " >&${fd}
        status=1
        clean
        continue
    fi

    clean

    # --output-version 2
    run_rawcooked --file --all --compute-output-hash --output-version 2 "${files_path}/${file}"
    check_success "file rejected at input" "file accepted at input"
    
    computed_md5=$(echo "${cmd_stdout}" | sed -nE 's/.*MD5 is ([a-f0-9]{32}).*/\1/p')
    output_md5=$(${md5cmd} "${output}" | cut -d' ' -f1)
    
    # check result
    if [ "${computed_md5}" != "${output_md5}" ] ; then
        echo "NOK: ${test}/${file}, computed and output md5 differs, computed: ${computed_md5}, output: ${output_md5} " >&${fd}
        status=1
        clean
        continue
    fi

    clean

    # --no-compute-output-hash
    run_rawcooked --file --all --no-compute-output-hash "${files_path}/${file}"
    check_success "file rejected at input" "file accepted at input"

    # check result
    if echo "${cmd_stdout}" | grep -q "MD5 is" ; then
        echo "NOK: ${test}/${file}, md5 of the output computed with --no-compute-output-hash" >&${fd}
        status=1
    fi

    clean
done < "${script_path}/hash.txt"

# checksum file ${1} with the content ${2} (as printf) in the directory: conformance check of the directory and of the package, "valid",
# "bad" (reported with the message ${4}) or "ignored" (not a checksum file)
check_hash_file() {
    local name="${1}" content="${2}" expected="${3}" message="${4}" input found
    printf "${content}" > "${file}/${name}" || fatal "internal" "printf command failed"
    run_rawcooked -y "${file}"
    check_success "encoding with ${name} failed" "encoded with ${name}"
    for input in "--hash ${file}" "${file}.mkv" ; do
        run_rawcooked --conch ${input}
        if [ "${expected}" == "bad" ] ; then
            if check_failure "${input} with ${name} rejected" "${input} with ${name} accepted" && ! contains "${message}" "${cmd_stderr}" ; then
                echo "NOK: ${test}/${input}, '${message}' missing with ${name}: ${cmd_stderr}" >&${fd}
                status=1
            fi
        else
            check_success "${input} with ${name} rejected" "${input} with ${name} accepted"
        fi
    done
    run_rawcooked --info "${file}.mkv"
    found=ignored
    if contains "1 hash file (used by conformance check) found" "${cmd_stdout}" ; then
        found=found
    fi
    if { [ "${expected}" == "ignored" ] && [ "${found}" != "ignored" ] ; } || { [ "${expected}" != "ignored" ] && [ "${found}" == "ignored" ] ; } ; then
        echo "NOK: ${test}/${file}.mkv, ${name} ${found} as a checksum file" >&${fd}
        status=1
    fi
    rm -f "${file}/${name}" "${file}.mkv"
}

# checksum files with and without the end of line of the last line
pushd "${files_path}" >/dev/null 2>&1
    file="hash_eol"
    mkdir -p "${file}" || fatal "internal" "mkdir command failed"
    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -r 1 -t 2 -start_number 1 "${file}/%04d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
    compute_checksums "${file}/0001.dpx" "${file}/0002.dpx" || fatal "internal" "md5 command failed"
    good1="${checksums[0]}"
    good2="${checksums[1]}"
    bad2="00000000000000000000000000000000"
    for eol in '\n' '\r\n' ; do
        for last in "${eol}" "" ; do
            case "${eol}${last}" in
                '\n\n')     name="lf.md5" ;;
                '\n')       name="lf_no_final_eol.md5" ;;
                '\r\n\r\n') name="crlf.md5" ;;
                *)          name="crlf_no_final_eol.md5" ;;
            esac
            check_hash_file "${name}" "${good1}  0001.dpx${eol}${good2}  0002.dpx${last}" valid
            check_hash_file "${name}" "${good1}  0001.dpx${eol}${bad2}  0002.dpx${last}" bad "computed hashes are not same as hashes in hash files"
            check_hash_file "bsd_${name}" "MD5 (0001.dpx) = ${good1}${eol}MD5 (0002.dpx) = ${bad2}${last}" bad "computed hashes are not same as hashes in hash files"
            check_hash_file "bsd_incomplete_${name}" "MD5 (0001.dpx) = ${good1}${eol}MD5 (0002.dpx) = 0123456789abcdef${last}" ignored
            check_hash_file "text_${name}.txt" "My notes about the scan of this reel${eol}My other notes about the scan of this reel${last}" ignored
        done
    done

    clean
popd >/dev/null 2>&1

exit ${status}
