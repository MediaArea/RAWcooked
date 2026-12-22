/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef FileMetadataH
#define FileMetadataH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include <cstdint>
#include <string>
using namespace std;
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// File system metadata of a file or of a directory (times, owner, permissions or attributes), stored in the reversibility data and
// restored when the file or the directory is created by the decoding, as ZIP archivers (Info-ZIP zip and unzip) do:
// - modification and access times: stored and restored on all systems;
// - creation time: stored when the system provides it, restored on Windows and macOS (other systems have no API for setting it);
// - user and group (POSIX): stored, restored only on request (RestoreOwner, as "unzip -X") and on POSIX systems;
// - permissions (POSIX mode bits, stored on POSIX systems): restored on POSIX systems without the set-user-ID, set-group-ID and sticky
//   bits (as unzip without -K), and on Windows as the read-only attribute if the owner has no write permission;
// - attributes (Windows, stored on Windows): read-only, hidden, system and archive restored on Windows, and the read-only attribute
//   removes the write permissions on POSIX systems (the other permissions are the default ones of a new file).
// Times are in nanoseconds since 1970-01-01T00:00:00 UTC (signed).
struct file_metadata
{
    enum field : uint8_t
    {
        ModificationTime,
        AccessTime,
        CreationTime,
        UserId,
        GroupId,
        Permissions,
        Attributes,
        field_Max
    };

    // Values, valid only if the field is present
    int64_t                     Times[3] = {}; // ModificationTime, AccessTime, CreationTime
    uint32_t                    UserId_ = 0;
    uint32_t                    GroupId_ = 0;
    uint32_t                    Permissions_ = 0; // POSIX mode bits (07777)
    uint32_t                    Attributes_ = 0; // Windows file attributes
    uint8_t                     Present = 0; // A bit per field

    // Fields
    bool                        Has(field Field) const { return Present & (1 << Field); }
    void                        Set(field Field, uint64_t Value); // Value as stored (two's complement for times), ignored if out of range
    uint64_t                    Get(field Field) const; // Value as stored, 0 if not present
    static bool                 IsSigned(field Field) { return Field <= CreationTime; }
    explicit                    operator bool() const { return Present != 0; }
    void                        Clear() { *this = file_metadata(); }

    // Metadata of an existing file (the file it points to if it is a symbolic link, as its content), false on error (nothing is set then)
    bool                        Read(const string& FileName);

    // Size and modification time only, of an existing file (the file it points to if it is a symbolic link), with one request and without reading it, false on error
    static const int64_t        Time_Unknown = INT64_MIN;
    static bool                 Read_SizeAndTime(const string& FileName, uintmax_t& Size, int64_t& Time);
    #if defined(_WIN32) || defined(_WINDOWS)
    static int64_t              Time_FromSystem(uint32_t High, uint32_t Low); // From the parts of a FILETIME
    #endif

    // Restores the metadata on an existing file created by the decoding, the fields which can not be restored on this system are ignored
    // Returns false if a restoration failed (other fields are restored)
    bool                        Write(const string& FileName, bool RestoreOwner) const;
};

#endif
