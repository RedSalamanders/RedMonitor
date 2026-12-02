#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace WndMsg
{
// Messages for the ColorTextView child window. Keep the existing IDs for its worker payloads.
inline constexpr UINT kColorTextViewLayoutReady = WM_APP + 0x620;
inline constexpr UINT kColorTextViewWidthReady  = WM_APP + 0x621;
inline constexpr UINT kColorTextViewEtwBatch    = WM_APP + 0x622;
} // namespace WndMsg
