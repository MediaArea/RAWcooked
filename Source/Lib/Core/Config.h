/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef ConfigH
#define ConfigH
//---------------------------------------------------------------------------

typedef enum ReturnValue
{
    ReturnValue_OK    = 0,
    ReturnValue_ERROR,
} ReturnValue;

// Options of embARC CLI in the command line (remove the line for a build without them)
#define EMBARC

//---------------------------------------------------------------------------
#endif

