idf_component_register(SRCS "app_selftest.c" "WT588F.c" "bsp_WT588F.c" "cJSON.c" "DataStruct.c" "Checklist.c" "Timetable.c" "gb2312_map.c" "bsp_key.c" "bsp_GT30L32S4W.c" "GT30L32S4W.c" "bsp_http.c" "bsp_rtc.c" "http.c" "wifi.c" "GUI.c" "EPD_Data.c" "EPD.c" "sm3.c" "sm2.c" "energy_parse.c" "energy_pay.c" "main.c"
                    INCLUDE_DIRS "."
                    EMBED_FILES "gb2312_map.bin")

# SM2/SM3/energy_pay are pure logic; -Os keeps the tight app partition comfortable.
set_source_files_properties(sm2.c sm3.c energy_parse.c energy_pay.c
                            PROPERTIES COMPILE_OPTIONS "-Os")
