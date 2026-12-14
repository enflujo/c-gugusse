cmake_minimum_required(VERSION 3.16)
# The Debian changelog is also the version source for development builds.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../debian/changelog" PACKAGE_HEADER LIMIT_COUNT 1)
if(NOT PACKAGE_HEADER MATCHES "^c-gugusse \\(1:([0-9]+\\.[0-9]+\\.[0-9]+)\\)")
	message(FATAL_ERROR "Invalid EnFlujo version in debian/changelog")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/../debian/changelog")
project(c-gugusse VERSION "${CMAKE_MATCH_1}" LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(TIFF REQUIRED)
find_package(JPEG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GPIOD REQUIRED IMPORTED_TARGET libgpiod)
pkg_check_modules(LIBCAMERA REQUIRED IMPORTED_TARGET libcamera)
find_package(nlohmann_json REQUIRED)
find_package(CURL REQUIRED)

# Qt-free core: camera (libcamera), image writers (DNG/JPEG), GPIO (lights +
# motors), config files, FTP upload / local copy. Kept separate from the GUI so it stays
# reusable by headless tools.
add_library(hqcore STATIC
	core/HqCamera.cpp
	core/DngWriter.cpp
	core/JpegWriter.cpp
	core/Histogram.cpp
	core/Gpio.cpp
	core/LightController.cpp
	core/CameraSettings.cpp
	core/Preferences.cpp
	core/HardwareConfig.cpp
	core/Motor.cpp
	core/SpeedAdapter.cpp
	core/FtpConfig.cpp
	core/FtpUploader.cpp
	core/FtpTest.cpp
	core/LocalMover.cpp
	core/ExportSettings.cpp
	core/FrameIndex.cpp
	core/AppPaths.cpp
)
target_include_directories(hqcore PUBLIC core)
# Where the installed app finds defaults/ and assets/ (see core/AppPaths.h).
target_compile_definitions(hqcore PRIVATE
	C_GUGUSSE_DATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/c-gugusse")
target_link_libraries(hqcore PUBLIC
	Threads::Threads
	TIFF::TIFF
	JPEG::JPEG
	PkgConfig::GPIOD
	PkgConfig::LIBCAMERA
	nlohmann_json::nlohmann_json
	CURL::libcurl
)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network DBus)
qt_standard_project_setup()

# The capture application: live preview + raw histogram, single-exposure /
# white-balance / image controls, DNG or JPG saving, motor + film transport
# sequence, FTP upload.
add_executable(c-gugusse
	src/main.cpp
	src/CaptureWindow.cpp
	src/FocusPeaking.cpp
	src/HistogramWidget.cpp
	src/ClickableLabel.cpp
	src/OtherSettingsDialog.cpp
	src/ReleaseUpdater.cpp
)
target_link_libraries(c-gugusse PRIVATE hqcore Qt6::Widgets Qt6::Network Qt6::DBus)
target_compile_definitions(c-gugusse PRIVATE C_GUGUSSE_VERSION="${PROJECT_VERSION}")

# --- Install (used by the Debian package; the source tree holds the data) ---
set(REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
qt_add_resources(c-gugusse "desktop_icon"
	PREFIX "/icons"
	BASE "${REPO_ROOT}/packaging"
	FILES "${REPO_ROOT}/packaging/c-gugusse-enflujo.svg")
install(TARGETS c-gugusse RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY ${REPO_ROOT}/assets/ DESTINATION ${CMAKE_INSTALL_DATADIR}/c-gugusse/assets)
install(DIRECTORY ${REPO_ROOT}/defaults/ DESTINATION ${CMAKE_INSTALL_DATADIR}/c-gugusse/defaults)
install(FILES ${REPO_ROOT}/packaging/c-gugusse.desktop
	DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES ${REPO_ROOT}/packaging/c-gugusse-enflujo.svg
	DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
