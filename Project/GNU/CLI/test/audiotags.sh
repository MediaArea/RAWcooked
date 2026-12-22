#!/usr/bin/env bash

script_path="${PWD}/test"
. ${script_path}/helpers.sh

test="audiotags"

# The tags of an audio file are the ones of its track in the compressed file, not the ones of the whole compressed file, whatever is the order of the tracks

# tags of the compressed file (Matroska has some names in upper case), ${1} is empty for the whole file, else the stream (e.g. s:a:0)
read_tags() {
    tags="$(ffmpeg -nostdin -i "${file}.mkv" -map_metadata "0${1:+:}${1}" -f ffmetadata - 2>/dev/null | tr -d '\r')"$'\n'
    [[ "${tags}" == ";FFMETADATA"* ]] || fatal "internal" "ffmpeg command failed"
}

# encoder tag of the audio track ${1}, in encoder (the one shown by read_tags is written by ffmpeg when it writes the tags)
read_encoder() {
    encoder="$(ffmpeg -nostdin -i "${file}.mkv" -map "0:a:${1}" -c copy -f ffmetadata - 2>/dev/null | tr -d '\r')"
    [[ "${encoder}" == *"[STREAM]"* ]] || fatal "internal" "ffmpeg command failed"
    encoder="$(sed -n '/^\[STREAM\]/,$p' <<< "${encoder}" | grep -i '^encoder=')"
}

check_tag() {
    if ! ( shopt -s nocasematch ; [[ "${tags}" == *$'\n'"${1}"$'\n'* ]] ) ; then
        echo "NOK: ${test}/${file}, ${2}, tag ${1} is missing: ${tags}" >&${fd}
        status=1
    fi
}

check_no_tag() {
    local tag
    for tag in ${1} ; do
        if ( shopt -s nocasematch ; [[ "${tags}" == *$'\n'"${tag}="* ]] ) ; then
            echo "NOK: ${test}/${file}, ${2}, unexpected tag ${tag}: ${tags}" >&${fd}
            status=1
        fi
    done
}

umid="0x$(printf '0A%.0s' {1..64})"

# lines at the end of the loop: name, extension of the audio files, audio format of the compressed file, sources in the order of their names (I for images, A and B for audio files)
pushd "${files_path}" >/dev/null 2>&1
    while read -r file ext codec sources ; do
        mkdir "${file}" || fatal "internal" "mkdir command failed"
        i=0
        for source in ${sources} ; do
            i=$((i + 1))
            case "${source}" in
                I)
                    mkdir "${file}/${i}" || fatal "internal" "mkdir command failed"
                    ffmpeg -nostdin -f lavfi -i testsrc=size=16x16 -frames:v 5 "${file}/${i}/%03d.dpx" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
                    ;;
                *)
                    options=
                    if [ "${ext}" == "wav" ] ; then
                        options="-write_bext 1 -metadata originator=Originator -metadata time_reference=48000 -metadata coding_history=History -metadata artist=Artist${source} -metadata language=French -metadata track=3 -metadata timecode=01:02:03:04 -metadata ISRC=Source -metadata umid=${umid}"
                    fi
                    ffmpeg -nostdin -f lavfi -i sine=duration=1 -metadata title=Title${source} -metadata comment=Comment${source} ${options} "${file}/${i}.${ext}" >/dev/null 2>&1 || fatal "internal" "ffmpeg command failed"
                    ;;
            esac
        done

        run_rawcooked -y --check -c:a "${codec}" "${file}"
        check_success "encoding failed" "encoded" || continue

        read_tags
        check_no_tag "title artist comment date language track timecode time_reference coding_history encoded_by isrc umid" "whole file"

        audio=0
        for source in ${sources} ; do
            if [ "${source}" == "I" ] ; then
                read_tags "s:v:0"
                check_no_tag "title artist comment" "video track"
                continue
            fi
            read_tags "s:a:${audio}"
            check_tag "title=Title${source}" "audio track ${audio}"
            check_tag "comment=Comment${source}" "audio track ${audio}"
            if [ "${ext}" == "wav" ] ; then
                check_tag "artist=Artist${source}" "audio track ${audio}"
            fi
            check_no_tag "track timecode time_reference coding_history encoded_by isrc umid" "audio track ${audio}"
            if [[ "${tags}" == *"French"* ]] ; then
                echo "NOK: ${test}/${file}, unexpected language: ${tags}" >&${fd}
                status=1
            fi
            # name of the encoder used by FFmpeg, not of the software which wrote the audio file
            read_encoder "${audio}"
            if [ "${codec}" == "copy" ] ; then
                if [ -n "${encoder}" ] ; then
                    echo "NOK: ${test}/${file}, audio track ${audio}, unexpected encoder: ${encoder}" >&${fd}
                    status=1
                fi
            elif ! contains "${codec}" "${encoder}" ; then
                echo "NOK: ${test}/${file}, audio track ${audio}, encoder is not the one of FFmpeg: ${encoder}" >&${fd}
                status=1
            fi
            audio=$((audio + 1))
        done

        # decoded files
        run_rawcooked -y "${file}.mkv"
        if check_success "mkv decoding failed" "mkv decoded" ; then
            check_directories "${file}" "${file}.mkv.RAWcooked"
        fi
    done <<EOF
audiotags_audio wav flac A
audiotags_2audio wav flac A B
audiotags_audio_images wav flac A I
audiotags_images_audio wav flac I A
audiotags_copy wav copy A B
audiotags_aiff aiff flac A
EOF

    # cleaning
    clean
popd >/dev/null 2>&1

exit ${status}
