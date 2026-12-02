#pragma once

// AuraLite-Defrag String Table & Resource IDs (Clean-Room Original IDs)
#define IDI_AURALITE_APP              101

#define IDC_DRIVE_LIST                201
#define IDC_MAIN_TABS                 202
#define IDC_FILE_LIST                 203
#define IDC_MAP_TABLE                 204
#define IDC_STATUS_BAR                204
#define IDC_TOOLBAR                   205
#define IDC_DETAIL_HEADER             210
#define IDC_DETAIL_LIST               211
#define IDC_DETAIL_REFRESH            212
#define IDC_DETAIL_CLOSE              213
#define IDC_SETTINGS_STATUS           220
#define IDC_SETTINGS_EXC_ADD          221
#define IDC_SETTINGS_EXC_REMOVE       222
#define IDC_SETTINGS_EXC_TOGGLE       223
#define IDC_HISTORY_SEARCH            230
#define IDC_HISTORY_LIST              231
#define IDC_HISTORY_EXPORT            232
#define IDC_HISTORY_CLEAR             233

#define IDM_FILE_OPEN_VOLUME          301
#define IDM_FILE_EXPORT_PNG           302
#define IDM_FILE_EXPORT_CSV           303
#define IDM_FILE_EXIT                 304

#define IDM_ACTION_ANALYZE            310
#define IDM_ACTION_DEFRAG             311
#define IDM_ACTION_QUICK              312
#define IDM_ACTION_FREE_SPACE         313
#define IDM_ACTION_MOVE_LARGE         314
#define IDM_ACTION_DEFRAG_SELECTED    315
#define IDM_ACTION_PAUSE              316
#define IDM_ACTION_RESUME             317
#define IDM_ACTION_STOP               318
#define IDM_ACTION_DRY_RUN            319
#define IDM_ACTION_MFT_OPT            320

#define IDM_VIEW_DRIVE_MAP            330
#define IDM_VIEW_FILE_LIST            331
#define IDM_VIEW_REFRESH              332
#define IDM_VIEW_TOGGLE_THEME         333
#define IDM_VIEW_ZOOM_1X              334
#define IDM_VIEW_ZOOM_4X              335
#define IDM_VIEW_ZOOM_16X             336

#define IDM_VIEW_SORT_NAME            360
#define IDM_VIEW_SORT_SIZE            361
#define IDM_VIEW_SORT_FRAGMENTS       362
#define IDM_VIEW_SORT_STATE           363
#define IDM_VIEW_SORT_PATH            364
#define IDM_VIEW_SORT_TYPE            365
#define IDM_VIEW_FILTER_FRAGMENTED    366
#define IDM_VIEW_FILE_DETAIL          367
#define IDM_VIEW_MAP_TABLE            368

#define IDM_TOOLS_SETTINGS            340
#define IDM_TOOLS_EXCLUSIONS          341
#define IDM_TOOLS_SCHEDULER           342
#define IDM_TOOLS_HISTORY             343
#define IDM_TOOLS_DEMO_MODE           344
#define IDM_TOOLS_DEMO_SCENARIO       369

#define IDM_HELP_USER_GUIDE           350
#define IDM_HELP_ABOUT                351

// String table IDs matching src/core/strings.cpp
#define IDS_APP_TITLE                 1000
#define IDS_ELEVATION_OK              1001
#define IDS_ELEVATION_REQUIRED        1002
#define IDS_STATE_IDLE                1003
#define IDS_STATE_ANALYZING           1004
#define IDS_STATE_DEFRAGMENTING       1005
#define IDS_STATE_PAUSED              1006
#define IDS_OP_CANCELLED              1007
#define IDS_OP_STOPPED                1008
#define IDS_OP_COMPLETE               1009
#define IDS_RESUME_OK                 1010

#define IDS_SSD_BLOCKED_TITLE         1020
#define IDS_SSD_BLOCKED_BODY          1021
#define IDS_SSD_UNKNOWN_BODY          1022
#define IDS_SSD_ANALYZE_ONLY          1023
#define IDS_SSD_CLI_REFUSAL           1024
#define IDS_SSD_NO_OVERRIDE           1025

#define IDS_MFT_TIER1_OK              1030
#define IDS_MFT_TIER1_UNAVAILABLE     1031
#define IDS_MFT_TIER1_FAILED          1032
#define IDS_MFT_TIER2_APPLIED         1033
#define IDS_MFT_TIER3_REPORT_ONLY     1034
#define IDS_MFT_TIER4_UNAVAILABLE     1035
#define IDS_MFT_CONFIRM               1036
#define IDS_MFT_ZONE_GUIDANCE         1037
#define IDS_MFT_ZONE_EVACUATED        1038
#define IDS_MFT_SKIPPED               1039

#define IDS_PREFLIGHT_FAILED_GENERIC  1050
#define IDS_PREFLIGHT_READ_ONLY       1051
#define IDS_PREFLIGHT_BITLOCKER       1052
#define IDS_PREFLIGHT_UNSUPPORTED_FS  1053
#define IDS_DIRTY_VOLUME              1054
#define IDS_DRY_RUN_HEADER            1055
#define IDS_JOURNAL_RECOVERY          1056
#define IDS_DEMO_BANNER               1057

#define IDS_ERR_ANALYSIS              1070
#define IDS_ERR_ACCESS                1071
#define IDS_ERR_STALE_BITMAP          1072
#define IDS_ERR_MOVE_GENERIC          1073
#define IDS_ERR_UNSUPPORTED_STREAM    1074
#define IDS_ERR_FILE_VANISHED         1075
#define IDS_ERR_VERIFY                1076
#define IDS_ERR_JOURNAL               1077
#define IDS_ERR_CONFIG                1078
#define IDS_ERR_EXPORT                1079
#define IDS_ERR_PATH                  1080
#define IDS_ERR_VOLUME_REMOVED        1081
#define IDS_ERR_INTERNAL              1082

#define IDS_TAB_DRIVE_MAP             1100
#define IDS_TAB_FILE_LIST             1101
#define IDS_BTN_ANALYZE               1102
#define IDS_BTN_DEFRAG                1103
#define IDS_BTN_PAUSE                 1104
#define IDS_BTN_STOP                  1105
#define IDS_BTN_QUICK                 1106
#define IDS_BTN_FREE_SPACE            1107

// P6-T07 settings validation messages
#define IDS_STARTUP_SUMMARY 1129
#define IDS_HISTORY_TITLE 1130
#define IDS_HISTORY_SEARCH_HINT 1131
#define IDS_HISTORY_ERRORS_ONLY 1132
#define IDS_HISTORY_EXPORT 1133
#define IDS_HISTORY_CLOSE 1134
#define IDS_HISTORY_EMPTY 1135
#define IDS_HISTORY_STATUS 1136
#define IDS_HISTORY_EXPORT_OK 1137
#define IDS_HISTORY_EXPORT_FAILED 1138
#define IDS_HISTORY_CLEAR 1139
#define IDS_HISTORY_CLEAR_CONFIRM 1140
#define IDS_NOTIFY_DONE_TITLE 1141
#define IDS_NOTIFY_DONE_BODY 1142
#define IDS_NOTIFY_SKIPS_BODY 1143
#define IDS_NOTIFY_CANCELLED_TITLE 1144
#define IDS_NOTIFY_CANCELLED_BODY 1145
#define IDS_NOTIFY_STOPPED_BODY 1146
#define IDS_NOTIFY_FAILED_TITLE 1147
#define IDS_NOTIFY_FAILED_BODY 1148
#define IDS_NOTIFY_REFUSED_TITLE 1149
#define IDS_NOTIFY_REFUSED_BODY 1150
#define IDS_NOTIFY_SIMULATED_TITLE 1151
#define IDS_NOTIFY_SIMULATED_BODY 1152
#define IDS_NOTIFY_DEMO_TITLE 1153
#define IDS_NOTIFY_DEMO_BODY 1154
#define IDS_OP_FAILED 1155
#define IDS_TRAY_TOOLTIP 1156
#define IDS_TRAY_OPEN 1157
#define IDS_TRAY_ANALYZE 1158
#define IDS_TRAY_DEFRAG 1159
#define IDS_TRAY_PAUSE 1160
#define IDS_TRAY_RESUME 1161
#define IDS_TRAY_STOP 1162
#define IDS_TRAY_SETTINGS 1163
#define IDS_TRAY_HISTORY 1164
#define IDS_TRAY_EXIT 1165
#define IDS_TRAY_MINIMIZED_HINT 1166
#define IDS_A11Y_CAT_FREE 1170
#define IDS_A11Y_CAT_USED 1171
#define IDS_A11Y_CAT_FRAG 1172
#define IDS_A11Y_CAT_UNMOVABLE 1173
#define IDS_A11Y_CAT_MFTZONE 1174
#define IDS_A11Y_CAT_MFT 1175
#define IDS_A11Y_CAT_EXCLUDED 1176
#define IDS_A11Y_CAT_SELECTED 1177
#define IDS_A11Y_CAT_PROCESSING 1178
#define IDS_A11Y_MAP_TABLE 1180
#define IDS_A11Y_MAP_REGION 1181
#define IDS_A11Y_MAP_CATEGORY 1182
#define IDS_A11Y_MAP_FILE 1183
#define IDS_A11Y_MAP_MORE 1184
#define IDS_A11Y_ROW 1185
#define IDS_A11Y_ROW_FILE 1186
#define IDS_A11Y_DRIVE_LIST 1187
#define IDS_A11Y_VIEWS 1188
#define IDS_A11Y_STATUS 1189
#define IDS_A11Y_SETTINGS 1190
#define IDS_A11Y_OK 1191
#define IDS_A11Y_CANCEL 1192
#define IDS_A11Y_CLOSE 1193
#define IDS_A11Y_EXCLUSIONS 1194
#define IDS_A11Y_DETAIL 1195
#define IDS_A11Y_MAP_HELP 1196
#define IDS_SETTINGS_ERR_NUMBER 1120
#define IDS_SETTINGS_ERR_RANGE 1121
#define IDS_SETTINGS_ERR_CHOICE 1122
#define IDS_SETTINGS_ERR_PATTERN_REQUIRED 1123
#define IDS_SETTINGS_ERR_PATTERN_INVALID 1124
#define IDS_SETTINGS_ERR_SIZE_RANGE 1125

// P6-T12: demo / simulation mode
#define IDS_DEMO_MENU_OPEN 1200
#define IDS_DEMO_PICKER_TITLE 1201
#define IDS_DEMO_PICKER_PROMPT 1202
#define IDS_DEMO_BANNER_LABEL 1203
#define IDS_DEMO_BANNER_LINE 1204
#define IDS_DEMO_STATUS 1205
#define IDS_DEMO_DRIVE_LABEL 1206
#define IDS_DEMO_ERR_NO_SCENARIOS 1207
#define IDS_DEMO_ERR_BAD_SCENARIO 1208
