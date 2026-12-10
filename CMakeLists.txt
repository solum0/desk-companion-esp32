cmake_minimum_required(VERSION 3.16)

# 版本由项目宏控制；其他层通过构建绑定接收板型和资源契约，不 include App。
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/config/firmware_version.h")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/config/firmware_version.h" desk_version_line
    REGEX "^#define DESK_FIRMWARE_VERSION ")
string(REGEX REPLACE "^#define DESK_FIRMWARE_VERSION \"([^\"]+)\"$" "\\1" PROJECT_VER "${desk_version_line}")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/config/firmware_version.h" desk_board_line
    REGEX "^#define DESK_FIRMWARE_BOARD_ID ")
string(REGEX REPLACE "^#define DESK_FIRMWARE_BOARD_ID \"([^\"]+)\"$" "\\1" desk_board_id "${desk_board_line}")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/config/firmware_version.h" desk_assets_line
    REGEX "^#define DESK_FIRMWARE_ASSETS_VERSION ")
string(REGEX REPLACE "^#define DESK_FIRMWARE_ASSETS_VERSION ([0-9]+)$" "\\1" desk_assets_version "${desk_assets_line}")
if(NOT PROJECT_VER MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$" OR NOT desk_board_id MATCHES "^[a-z0-9_]+$")
    message(FATAL_ERROR "Invalid firmware version or board identifier macro")
endif()

# 平台/板级实现单独注册；App 启动服务由 main 编译，协议能力使用托管组件。
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/main/Impl")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 可移植锁文件固定依赖版本，组件管理器在构建目录保存本机组件路径。
set(desk_build_lock "${CMAKE_BINARY_DIR}/dependencies.lock")
if(NOT EXISTS "${desk_build_lock}")
    configure_file("${CMAKE_CURRENT_LIST_DIR}/dependencies.lock" "${desk_build_lock}" COPYONLY)
endif()
idf_build_set_property(DEPENDENCIES_LOCK "${desk_build_lock}")
project(esp32_xiaozhi_ai)
if(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE AND NOT CONFIG_DESK_COMPANION_SELF_TEST_AFTER_OTA)
    message(FATAL_ERROR "OTA rollback requires post-update self-test")
endif()

execute_process(COMMAND git describe --always --dirty WORKING_DIRECTORY "${PROJECT_DIR}"
    OUTPUT_VARIABLE desk_build_revision OUTPUT_STRIP_TRAILING_WHITESPACE)
idf_component_get_property(desk_impl_lib Impl COMPONENT_LIB)
target_compile_definitions(${desk_impl_lib} PRIVATE DESK_PRODUCT_BOARD_ID="${desk_board_id}"
    DESK_PRODUCT_ASSETS_VERSION=${desk_assets_version} DESK_BUILD_REVISION="${desk_build_revision}")
idf_component_get_property(desk_xiaozhi_lib espressif__esp_xiaozhi COMPONENT_LIB)
target_compile_definitions(${desk_xiaozhi_lib} PRIVATE DESK_PRODUCT_BOARD_ID="${desk_board_id}"
    DESK_PRODUCT_ASSETS_VERSION=${desk_assets_version})

# 全屏预览的实测瓶颈在 LVGL 绘制。只优化图形库，避免改变音频/网络调试配置。
# 在项目中设置目标属性，托管组件重新下载后仍然生效。
idf_component_get_property(desk_lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${desk_lvgl_lib} PRIVATE -O2)
