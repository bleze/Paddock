cmake_minimum_required(VERSION 3.25)

project(Paddock
	VERSION 0.9.5
	DESCRIPTION "Launcher, hardware planner and model browser for llama.cpp's llama-server"
	LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(MSVC)
	add_compile_options(/utf-8 /MP)
	add_compile_definitions(_UNICODE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
	add_compile_options(/external:anglebrackets /external:W0)
	set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
	string(APPEND CMAKE_EXE_LINKER_FLAGS_RELEASE " /DEBUG")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent)
qt_standard_project_setup()

configure_file(
	"${CMAKE_SOURCE_DIR}/include/core/PdVersion.h.in"
	"${CMAKE_BINARY_DIR}/generated/core/PdVersion.h"
	@ONLY
)

# ── core library (no widgets) ────────────────────────────────────────────────
add_library(pdcore STATIC
	src/core/PdFormat.cpp
	src/core/PdGguf.cpp
	src/core/PdHardware.cpp
	src/core/PdHardwareMonitor.cpp
	src/core/PdGpuWatch.cpp
	src/core/PdWinGpu.cpp
	src/core/PdLaunchConfig.cpp
	src/core/PdWebTools.cpp
	src/core/PdToolCheck.cpp
	src/core/PdWebPolicy.cpp
	src/core/PdPlanner.cpp
	src/core/PdServerProcess.cpp
	src/core/PdHfClient.cpp
	src/core/PdDownloadManager.cpp
	src/core/PdLlamaUpdater.cpp
	src/core/PdAppUpdater.cpp
	src/core/PdCodingTools.cpp
	src/core/PdSettings.cpp
	src/core/PdShortcut.cpp
	src/core/PdDiagnostics.cpp
	src/core/PdGateway.cpp
	src/core/PdMakers.cpp
	src/core/PdNetwork.cpp
	include/core/PdNetwork.h
	include/core/PdFormat.h
	include/core/PdGguf.h
	include/core/PdHardware.h
	include/core/PdHardwareMonitor.h
	include/core/PdGpuWatch.h
	include/core/PdWinGpu.h
	include/core/PdLaunchConfig.h
	include/core/PdPlanner.h
	include/core/PdServerProcess.h
	include/core/PdHfClient.h
	include/core/PdDownloadManager.h
	include/core/PdLlamaUpdater.h
	include/core/PdAppUpdater.h
	include/core/PdCodingTools.h
	include/core/PdSettings.h
	include/core/PdShortcut.h
	include/core/PdDiagnostics.h
	include/core/PdGateway.h
	include/core/PdToolCheck.h
)
target_include_directories(pdcore PUBLIC
	"${CMAKE_SOURCE_DIR}/include"
	"${CMAKE_BINARY_DIR}/generated"
)
target_link_libraries(pdcore PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent)
if(WIN32)
	target_link_libraries(pdcore PUBLIC ole32 shell32 uuid advapi32 psapi user32 pdh dxgi)
endif()
if(MSVC)
	target_compile_options(pdcore PRIVATE /W4 /WX-)
endif()

# ── application ───────────────────────────────────────────────────────────────
set(PD_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/paddock.ico")
configure_file(resources/paddock.rc.in "${CMAKE_CURRENT_BINARY_DIR}/paddock.rc" @ONLY)

qt_add_executable(Paddock WIN32
	"${CMAKE_CURRENT_BINARY_DIR}/paddock.rc"
	src/main.cpp
	src/ui/PdAppContext.cpp
	src/ui/PdFit.cpp
	src/ui/PdSetupDialog.cpp
	src/ui/PdMainWindow.cpp
	src/ui/PdSystemPage.cpp
	src/ui/PdModelsPage.cpp
	src/ui/PdLaunchPage.cpp
	src/ui/PdServerPage.cpp
	src/ui/PdBenchPage.cpp
	src/ui/PdMakerIcons.cpp
	include/ui/PdMakerIcons.h
	src/ui/PdHubPage.cpp
	src/ui/PdToolsPage.cpp
	src/ui/PdMosavoPage.cpp
	include/ui/PdMosavoPage.h
	src/ui/PdSettingsPage.cpp
	src/ui/PdMemoryBar.cpp
	src/ui/PdSparkline.cpp
	src/ui/PdTheme.cpp
	src/ui/PdWebActivity.cpp
	src/ui/PdAboutDialog.cpp
	src/ui/PdDonateDialog.cpp
	include/ui/PdAppContext.h
	include/ui/PdFit.h
	include/ui/PdSetupDialog.h
	include/ui/PdMainWindow.h
	include/ui/PdSystemPage.h
	include/ui/PdModelsPage.h
	include/ui/PdLaunchPage.h
	include/ui/PdServerPage.h
	include/ui/PdBenchPage.h
	include/ui/PdHubPage.h
	include/ui/PdToolsPage.h
	include/ui/PdSettingsPage.h
	include/ui/PdMemoryBar.h
	include/ui/PdSparkline.h
	include/ui/PdTheme.h
	include/ui/PdWebActivity.h
	include/ui/PdAboutDialog.h
	include/ui/PdDonateDialog.h
)
if(MSVC)
	target_compile_options(Paddock PRIVATE /W4 /WX-)
endif()
target_link_libraries(Paddock PRIVATE pdcore Qt6::Gui Qt6::Widgets)
find_package(Qt6 REQUIRED COMPONENTS Svg)
target_link_libraries(Paddock PRIVATE Qt6::Svg)
qt_add_resources(Paddock "tools"
	PREFIX "/"
	BASE "resources"
	FILES
		resources/tools/aider.png
		resources/tools/claude.png
		resources/tools/continue.png
		resources/tools/opencode.png
		resources/tools/vscodium.png
)
qt_add_resources(Paddock "makers"
	PREFIX "/"
	BASE "resources"
	FILES
		resources/makers/allenai.png
		resources/makers/qualcomm.png
		resources/makers/ggml-org.png
		resources/makers/intel.png
		resources/makers/amd.png
		resources/makers/baidu.png
		resources/makers/bytedance-seed.png
		resources/makers/coherelabs.png
		resources/makers/deepseek-ai.png
		resources/makers/google.png
		resources/makers/huggingfacetb.png
		resources/makers/ibm-granite.png
		resources/makers/internlm.png
		resources/makers/lgai-exaone.png
		resources/makers/liquidai.png
		resources/makers/meta-llama.png
		resources/makers/microsoft.png
		resources/makers/minimaxai.png
		resources/makers/mistralai.png
		resources/makers/moonshotai.png
		resources/makers/nvidia.png
		resources/makers/openai.png
		resources/makers/ornith-ai.png
		resources/makers/qwen.png
		resources/makers/swiss-ai.png
		resources/makers/tencent.png
		resources/makers/tiiuae.png
		resources/makers/unsloth.png
		resources/makers/xai-org.png
		resources/makers/zai-org.png
)
qt_add_resources(Paddock "icons"
	PREFIX "/"
	BASE "resources"
	FILES
		resources/icons/paddock.svg
		resources/icons/paddock-small.svg
		resources/icons/up.svg
		resources/icons/down.svg
		resources/icons/back.svg
		resources/icons/next.svg
		resources/icons/play.svg
		resources/icons/stop.svg
		resources/icons/restart.svg
		resources/icons/memory.svg
		resources/icons/storage.svg
		resources/icons/tips.svg
		resources/icons/download.svg
		resources/icons/check.svg
		resources/icons/partial.svg
		resources/icons/dot.svg
		resources/icons/grip-v.svg
		resources/icons/grip-h.svg
		resources/icons/heart.svg
		resources/icons/copy.svg
		resources/icons/open.svg
)
qt_add_resources(Paddock "donate"
	PREFIX "/"
	BASE "resources"
	FILES
		resources/donate/paypal_qr.png
		resources/donate/lightning_qr.png
)

if(WIN32)
	find_program(WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin")
	if(WINDEPLOYQT)
		add_custom_command(TARGET Paddock POST_BUILD
			COMMAND "${WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw
				--no-compiler-runtime "$<TARGET_FILE:Paddock>"
			COMMENT "Running windeployqt to copy Qt DLLs"
		)
	endif()
	# MSVC runtime next to the exe: a fresh PC needs no separate VC++ redistributable
	set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
	set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
	include(InstallRequiredSystemLibraries)
	if(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
		add_custom_command(TARGET Paddock POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}
				"$<TARGET_FILE_DIR:Paddock>"
			COMMENT "Copying the MSVC runtime DLLs"
		)
	endif()
endif()
