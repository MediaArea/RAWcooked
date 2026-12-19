/*  Copyright (c) MediaArea.net SARL & Reto Kromer.
 *
 *  Use of this source code is governed by a BSD-style license that can
 *  be found in the License.html file in the root of the source tree.
 */

//---------------------------------------------------------------------------
#include <QString>
#import <AppKit/AppKit.h>
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// Text on the icon of the program in the Dock, none if it is empty
void GUI_System_Mac_Badge(const QString& Text)
{
    [[NSApp dockTile] setBadgeLabel:Text.isEmpty() ? nil : Text.toNSString()];
}
