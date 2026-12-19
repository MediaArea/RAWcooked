/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#ifndef Embarc_CliH
#define Embarc_CliH
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#include "Lib/Core/Config.h"
#ifdef EMBARC
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Command line of embARC CLI (https://github.com/LibraryOfCongress/embARC) for DPX files: -print, -csv, -json,
// -conformanceInputJSON, -conformanceOutputCSV, -applyChangesFromJSON, -mixedAsciiMode, with the same outputs
bool Embarc_Cli_IsCommandLine(int argc, const char* argv[]); // Program named embarc, or an option of embARC and no native option
int Embarc_Cli_Main(int argc, const char* argv[]);

//---------------------------------------------------------------------------
#endif
#endif
