#pragma once
#ifndef HELPVIEWER_H
#define HELPVIEWER_H

// Offline user guide. The guide is help/UserGuide.html, compiled into the
// executable as the RCDATA resource "USERGUIDE" (see VEXOTControl.rc), so
// it is always available and always matches the program version.
//
// The viewer shows a table of contents built from the guide's
// <h2>/<h3><a name="..."> headings, a search box that lists the sections
// containing the text, and buttons to print or open the guide in a browser.

#include "wx/wx.h"

namespace UserGuide
{
	// Opens (or raises) the guide window, optionally at a section anchor
	// such as "scan-explorer". darkMode picks the colours.
	void Show(wxWindow* parent, bool darkMode, const wxString& anchor = wxEmptyString);

	// The guide's HTML, or an empty string if it can't be found.
	auto LoadHtml() -> wxString;
}

#endif // !HELPVIEWER_H
