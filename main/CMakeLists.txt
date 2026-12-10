# composition root 负责启动及小智绑定，硬件适配留在 Impl。
idf_component_register(
    SRCS "main.c" "Desk_Companion_startup.c" "App/Desk_Companion_xiaozhi_app.c"
         "Middleware/Desk_Companion_voice.c"
         "App/desk_companion_reminder.c" "App/desk_companion_reminder_model.c"
         "App/desk_companion_reminder_mcp.c" "App/desk_companion_reminder_font.c"
         "App/desk_companion_camera_preview.c" "App/desk_companion_camera_image.c"
         "App/desk_companion_camera_monitor.c" "App/desk_companion_device_state.c"
         "App/desk_companion_expression.c" "App/desk_companion_expression_model.c"
         "App/desk_companion_self_test.c" "App/desk_companion_self_test_ui.c"
         "App/desk_companion_ota_model.c" "App/desk_companion_ota_ui.c"
    PRIV_INCLUDE_DIRS "." "App" "Middleware"
    PRIV_REQUIRES Impl espressif__esp_xiaozhi espressif__mcp-c-sdk
                  esp_event esp_timer freertos log lvgl__lvgl
                  espressif__esp_audio_codec json
                  78__xiaozhi-fonts
    EMBED_FILES "assets/reminder_ring.pcm" "assets/reminder_cjk.bin"
    LDFRAGMENTS "App/desk_companion_reminder_memory.lf"
)

if(CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME)
    target_sources(${COMPONENT_LIB} PRIVATE "App/desk_companion_camera_frame_pool.c")
endif()

# 固定比例的像素转换是逐帧热路径，不对整个 App 改变优化级别。
set_source_files_properties("App/desk_companion_camera_image.c"
    PROPERTIES COMPILE_OPTIONS "-O2")

# 新诊断流程没有逐帧实时业务，使用体积优化减少 Flash 开销。
set_source_files_properties("App/desk_companion_self_test.c" "App/desk_companion_self_test_ui.c"
    PROPERTIES COMPILE_OPTIONS "-Os")

# 仅重编译诊断源码的实机验证开关；最终日常构建关闭。
if(DESK_SELF_TEST_SCREEN_CAPTURE)
    set_property(SOURCE "App/desk_companion_self_test_ui.c" APPEND PROPERTY
        COMPILE_DEFINITIONS DESK_SELF_TEST_SCREEN_CAPTURE=1)
    set_property(SOURCE "App/desk_companion_ota_ui.c" APPEND PROPERTY
        COMPILE_DEFINITIONS DESK_SELF_TEST_SCREEN_CAPTURE=1)
endif()
if(DESK_SELF_TEST_CAMERA_FAILURE_DEMO)
    set_property(SOURCE "App/desk_companion_self_test_ui.c" APPEND PROPERTY
        COMPILE_DEFINITIONS DESK_SELF_TEST_CAMERA_FAILURE_DEMO=1)
endif()

# 使用组件原始 PNG 构建只读分区，设备不加载 PNG 解码器或整套文字字体。
idf_component_get_property(desk_noto_dir 78__xiaozhi-fonts COMPONENT_DIR)
idf_build_get_property(desk_build_dir BUILD_DIR)
set(desk_expression_bin "${desk_build_dir}/expression_assets.bin")
file(GLOB desk_expression_pngs "${desk_noto_dir}/png/noto-color-emoji_128/*.png")
add_custom_command(
    OUTPUT "${desk_expression_bin}"
    COMMAND ${PYTHON} "${PROJECT_DIR}/tools/prepare_expression_assets.py"
            --component-dir "${desk_noto_dir}" --output "${desk_expression_bin}"
    DEPENDS ${desk_expression_pngs} "${PROJECT_DIR}/tools/prepare_expression_assets.py"
    VERBATIM
)
add_custom_target(desk_expression_assets ALL DEPENDS "${desk_expression_bin}")
add_dependencies(flash desk_expression_assets)
esptool_py_flash_to_partition(flash "expression" "${desk_expression_bin}")
