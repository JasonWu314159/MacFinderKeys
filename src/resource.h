#pragma once

#define IDI_APP_ICON 101

// Custom window messages
#define WM_APP_TRAY         (WM_APP + 1)
#define WM_APP_ACTION         (WM_APP + 2)
#define WM_APP_EXPLORER_NAV   (WM_APP + 3)
#define WM_APP_INVENTOR_READY (WM_APP + 4)

// Tray menu command IDs
#define IDM_TOGGLE_ALL           1001
#define IDM_TOGGLE_QUICKLOOK     1002
#define IDM_TOGGLE_ENTER_RENAME  1003
#define IDM_TOGGLE_CTRL_OPEN     1004
#define IDM_TOGGLE_CTRL_UP       1005
#define IDM_TOGGLE_CTRL_DELETE   1006
#define IDM_TOGGLE_CTRL_INFO     1007
#define IDM_TOGGLE_CTRL_DUP      1008
#define IDM_TOGGLE_CTRL_NAV      1009
#define IDM_TOGGLE_AUTOSTART     1010
#define IDM_SHOW_HELP            1011
#define IDM_EXIT                 1012
#define IDM_UNINSTALL            1013
#define IDM_CHECK_UPDATE         1014
#define IDM_TOGGLE_AUTO_UPDATE   1015

// Preview window control IDs
#define IDC_PREVIEW_OPEN_BTN     2001
#define IDC_PREVIEW_AUDIO_BTN    2002
#define IDC_PREVIEW_TEXT_EDIT    2003
#define IDC_PREVIEW_HOST         2004
#define IDC_PREVIEW_CAD_VIEWER     2005
#define IDC_PREVIEW_CAD_MODE_BTN   2006
#define IDC_PREVIEW_VIDEO_HOST     2007
#define IDC_PREVIEW_VIDEO_PLAY_BTN 2008
#define IDC_PREVIEW_VIDEO_MUTE_BTN 2009
