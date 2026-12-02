# Structure of RAWcooked reversibility data

To guarantee the reversibility to the original files, RAWcooked stores sidecar data, the reversibility data, next to the FFV1 and FLAC (or PCM) streams. It contains everything which is not in the audio-visual streams: the names of the files, their headers and trailers, the bytes the codecs do not keep, the content of the other files, hashes...

The reversibility data is built for each specific file, with specific options. It is designed to be still usable after a remux (for example from Matroska .mkv to QuickTime .mov with the reversibility data in a sidecar file) or after a transcode (such as FFV1 version 1 to FFV1 version 3, keeping the same tracks in the same order), this is not guaranteed for all cases. RAWcooked currently reads it only from Matroska files, see [Storage of the reversibility data](#storage-of-the-reversibility-data).

## Base design

The reversibility data is an EBML stream, with EBML DocType "rawcooked", EBML DocTypeVersion and DocTypeReadVersion 1 (2 for the version 2 storage, see [At the end of the Matroska file](#at-the-end-of-the-matroska-file-version-2)).

After the EBML header, it contains a sequence of top level elements:
- RawCookedSegment: information about the whole package, written first,
- RawCookedTrack: information about a track, in the order of the tracks of the container (by position, whatever their track numbers),
- RawCookedBlock: information about a file of the track of the previous RawCookedTrack element, one per frame in the order of the frames of the track,
- RawCookedAttachment: information about a file which is not in a track, anywhere after RawCookedSegment.

```
EBML header (DocType "rawcooked")
RawCookedSegment
RawCookedTrack                  first track
    RawCookedBlock              first file of the track
    RawCookedBlock              second file of the track
    ...
RawCookedAttachment             e.g. a file which is not audio-visual content
RawCookedTrack                  second track
    RawCookedBlock
    ...
```

A reader skips the elements it does not know.

### Element IDs

IDs are given as numbers. As in EBML, an ID is written as an EBML variable-size integer: e.g. 0x01 is written 0x81, 0x10 is written 0x90, 0x7263 is written 0x20 0x72 0x63.

| ID     | Name                  | Parent                                                              | Type             |
|--------|-----------------------|---------------------------------------------------------------------|------------------|
| 0x7273 | RawCookedSegment      | top level                                                           | Master           |
| 0x7274 | RawCookedTrack        | top level                                                           | Master           |
| 0x7262 | RawCookedBlock        | top level                                                           | Master           |
| 0x7261 | RawCookedAttachment   | top level                                                           | Master           |
| 0x7263 | RawCooked             | root, version 2 storage only                                        | Master           |
| 0x01   | BeforeData            | RawCookedTrack, RawCookedBlock                                      | Compressed       |
| 0x02   | AfterData             | RawCookedTrack, RawCookedBlock                                      | Compressed       |
| 0x03   | MaskBaseBeforeData    | RawCookedTrack                                                      | Compressed       |
| 0x03   | MaskAdditionBeforeData| RawCookedBlock                                                      | Compressed       |
| 0x04   | MaskBaseAfterData     | RawCookedTrack                                                      | Compressed       |
| 0x04   | MaskAdditionAfterData | RawCookedBlock                                                      | Compressed       |
| 0x05   | InData                | RawCookedSegment, RawCookedTrack, RawCookedBlock, RawCookedAttachment | Compressed     |
| 0x06   | MaskBaseInData        | RawCookedTrack (not written by RAWcooked)                           | Compressed       |
| 0x06   | MaskAdditionInData    | RawCookedBlock (not written by RAWcooked)                           | Compressed       |
| 0x10   | FileName              | RawCookedSegment, RawCookedTrack, RawCookedBlock, RawCookedAttachment | Compressed     |
| 0x11   | MaskBaseFileName      | RawCookedTrack                                                      | Compressed       |
| 0x11   | MaskAdditionFileName  | RawCookedBlock                                                      | Compressed       |
| 0x20   | FileHash              | RawCookedSegment, RawCookedTrack, RawCookedBlock, RawCookedAttachment | Hash           |
| 0x30   | FileSize              | RawCookedSegment, RawCookedBlock, RawCookedAttachment               | Unsigned integer |
| 0x70   | LibraryName           | RawCookedSegment                                                    | String           |
| 0x71   | LibraryVersion        | RawCookedSegment                                                    | String           |
| 0x72   | PathSeparator         | RawCookedSegment                                                    | String           |

The same ID has a different meaning in RawCookedTrack (MaskBase) and in RawCookedBlock (MaskAddition), but the two are related: the MaskAddition element of a block is added to the MaskBase element with the same ID of its track (see [Masks](#masks)).

### Types

#### Unsigned integer

Big-endian value, 1 to 8 bytes (RAWcooked writes the smallest count of bytes).

#### String

UTF-8 text, without terminating null byte.

#### Compressed

Elements with the type "Compressed" have the following structure:
- an EBML variable-size integer (same coding as an EBML element data size, 1 to 8 bytes) giving the size of the uncompressed content, 0 if the content is not compressed,
- then the zlib stream of the content if this size is not 0, else the raw content.

RAWcooked compresses the content with zlib level 1, and stores it raw if the zlib stream is bigger than the content. An element with an empty content is not written.  
A reader rejects a declared uncompressed size above 1032 times the stream size plus 64 (above the maximal deflate ratio) before any allocation.

#### Hash

- an EBML variable-size integer giving the hash algorithm: 0 for MD5 (written 0x80),
- then the hash value (16 bytes for MD5).

Some files written by previous versions have a single 0x00 byte as the first part in RawCookedTrack, a reader accepts it as MD5 there.

### Masks

The files of a track are usually very similar (same header, same name except the frame number), so their content is stored as the difference with the content of the first file of the track:
- the RawCookedTrack element has a MaskBase element with the content of the first file of the track (the mask), if not empty,
- each RawCookedBlock element, including the one of the first file, has a MaskAddition element instead of the plain element: its content is the content of the file minus the mask, byte per byte (modulo 256), on the size of the mask; the bytes after the size of the mask are as is.

A reader adds the mask byte per byte (modulo 256) to the content of the MaskAddition element, on the size of the shortest of both; it is the same as when the mask is shorter and the missing bytes are 0. The result is the content of the plain element.  
Content is masked before its compression, the differences of similar files are mostly zeroes and are well compressed.

RAWcooked uses masks for FileName, BeforeData and AfterData of the files of the tracks, not for the unique files (see below) nor for InData.

## Generic reconstructed file related elements

These elements describe a file to rebuild. They may be found in RawCookedBlock (a file of a track, e.g. an image of a sequence), RawCookedTrack (the unique file of a track, e.g. a WAV file), RawCookedSegment (a container file, e.g. an AVI file) and RawCookedAttachment (a file which is not in a track).  
FileName is the first one, the other elements after it are related to this file.

#### FileName

Name of the file, relative to the directory of the package, with "/" as path separator, in UTF-8.

Known issue: on Windows, RAWcooked versions before 26.11 stored the file names in the ANSI code page of the system (e.g. Windows-1252 or Shift-JIS) instead of UTF-8, and the code page used was not stored. Since version 26.11, a reader handles a name which is not valid UTF-8 as such a name and converts it to UTF-8 from the ANSI code page of the system on Windows, and from Windows-1252 on other platforms; the characters are wrong if the file was written with another code page. A name in ASCII only is not affected.

A reader removes from the name the leading path separators and the ".." parts (so a file is never written outside the output directory), and on Windows it replaces the characters not allowed in file names by "_".

Type: Compressed.

#### BeforeData

Content of the file before the audio-visual content (e.g. the header of a DPX file).

If not present, the size of BeforeData is 0.

Type: Compressed.

#### AfterData

Content of the file after the audio-visual content (e.g. padding or other data at the end of a DPX file).

If not present, the size of AfterData is 0.

Type: Compressed.

#### InData

Content in the middle of the file which is not in the audio-visual stream. Its meaning depends on the file:
- image file (e.g. DPX or TIFF): bytes with the size of the image content, combined with the decoded image content with a bitwise XOR; RAWcooked writes it when the padding bits of the image content are not all zero, they are not kept by FFV1,
- container file (e.g. AVI, in RawCookedSegment): the content of the container which is not in the frames (headers of the chunks, index...),
- attachment, version 2 storage: the whole content of the file.

If not present, there is no such content.

Type: Compressed.

#### FileHash

Hash of the whole file, written when the hashes are requested during the encoding (--hash). A reader compares it with the hash of the rebuilt file.

Type: Hash.

#### FileSize

Size of the whole file in bytes, written when the encoder knows it is needed (e.g. TIFF, PSD and AVI files, attachments in the version 1 storage).

For an attachment in the version 1 storage, the content of the file is in a container attachment with the same name; a file with a size of 0 has no container attachment, a reader creates it empty.

Type: Unsigned integer.

## RawCookedSegment

Information about the whole package, written first:

#### LibraryName

Name of the library which wrote the reversibility data ("RAWcooked").

Type: String.

#### LibraryVersion

Version of the library which wrote the reversibility data (e.g. "26.11").

Type: String.

#### PathSeparator

Path separator of the file names. If not present, it is "/".  
RAWcooked does not write it, and rejects reversibility data with another value.

Type: String.

When the input is a container file (e.g. AVI), RawCookedSegment also contains the [file related elements](#generic-reconstructed-file-related-elements) of this file.

## RawCookedTrack

Information about a track, used by the RawCookedBlock elements after it and before the next RawCookedTrack element.

It contains either:
- the [masks](#masks) of the files of the track (MaskBaseFileName, MaskBaseBeforeData, MaskBaseAfterData), when each frame of the track is a file (e.g. an image sequence),
- or the [file related elements](#generic-reconstructed-file-related-elements) of the unique file of the track (e.g. a WAV or AIFF file), without RawCookedBlock element.

#### MaskBaseFileName, MaskBaseBeforeData, MaskBaseAfterData, MaskBaseInData

[Mask](#masks) of FileName, BeforeData, AfterData or InData of the files of the track.

Type: Compressed.

## RawCookedBlock

Information about a file of the track, in the order of the frames of the track: the Nth RawCookedBlock element after a RawCookedTrack element is related to the Nth frame of the track.

It contains the [file related elements](#generic-reconstructed-file-related-elements) of the file, with MaskAddition elements instead of the plain elements when the track has masks:

#### MaskAdditionFileName, MaskAdditionBeforeData, MaskAdditionAfterData, MaskAdditionInData

Same meaning as FileName, BeforeData, AfterData or InData, after the addition of the [mask](#masks) of the track.

Type: Compressed.

## RawCookedAttachment

Information about a file which is not in a track (e.g. a text file or a hash file in the package), with its [file related elements](#generic-reconstructed-file-related-elements): FileName, then FileSize (version 1 storage, the content is in a container attachment) or InData (version 2 storage, the content of the file), and FileHash if hashes are requested.

## Storage of the reversibility data

As a general rule, we try to populate sidecar data in a location suited to receive a description.  
The description should contain the text "rawcooked_reversibility_data" or a variation of this (letters can be uppercase or include a space instead of underscore). The preferred form, when there is no constraints from legacy systems, is "RAWcooked reversibility data".

### As container attachment (version 1)

By default, RAWcooked stores the reversibility data in a Matroska attachment, with the file name "RAWcooked reversibility data" and the MIME type "application/octet-stream". The other files of the package which are not in a track are other Matroska attachments, with their name as file name.  
A reader detects the reversibility data from the content of the attachment (EBML header), not from its name.

FFmpeg, which writes the Matroska file, does not handle well big attachments: RAWcooked stops the encoding if the reversibility data is bigger than 256 MiB, the version 2 storage is needed for such content.

### At the end of the Matroska file (version 2)

With the --output-version 2 option, RAWcooked stores the reversibility data after the Matroska Segment, at the end of the file:
- an EBML header with DocType "rawcooked", DocTypeVersion and DocTypeReadVersion 2,
- a RawCooked element (ID 0x7263) containing the top level elements described above.

The files which are not in a track are not Matroska attachments, their content is in the InData element of their RawCookedAttachment element.  
RAWcooked versions older than 21.09 can not decode such files.

### In a standalone file

Using the name "FileName.Ext" as an example, RAWcooked reversibility data should be in a sidecar file named "FileName.Ext.rawcooked_reversibility_data".  
The file name doesn't influence the automatic check for the presence of RAWcooked reversibility data, and the RAWcooked reversibility data file name can be provided to the demux tool if automatic detection does not work.

During the encoding, RAWcooked writes the reversibility data in such a file in the temporary directory of the system, with the identifier of the process in its name (or with the name given with --rawcooked-file-name), then attaches it and deletes it. With --display-command, the file is kept for the displayed command.  
Decoding from a standalone file is not implemented in RAWcooked.

### As atom/chunk/element defined by a UUID

RAWcooked reversibility data can be in a container atom/chunk/element (or whatever the name of the sub-element is inside another element) defined by a UUID. If this is the case the UUID should be "(TODO)".  
Not implemented in RAWcooked.

### As atom/chunk/element defined by a 4CC

RAWcooked reversibility data can be in a container atom/chunk/element (or whatever the name of the sub-element is inside another element) defined by a 4CC. If this is the case the 4CC should be "RAWc".  
Not implemented in RAWcooked.
