cmake_minimum_required( VERSION 3.18 )
project( CorpLayout CXX )

# folder checkout resolume/ffgl dan leadedge/Spout2
set( FFGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ffgl" CACHE PATH "" )
set( SPOUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/spout" CACHE PATH "" )
set( GLEW_LIB "${FFGL_DIR}/deps/glew-2.1.0/lib/Release/x64/glew32s.lib" CACHE FILEPATH "" )

set( CMAKE_CXX_STANDARD 17 )
set( CMAKE_CXX_STANDARD_REQUIRED ON )
set( CMAKE_POSITION_INDEPENDENT_CODE ON )

file( GLOB FFGL_SOURCES "${FFGL_DIR}/source/lib/ffgl/*.cpp" "${FFGL_DIR}/source/lib/ffglex/*.cpp" )
file( GLOB SPOUT_SOURCES "${SPOUT_DIR}/SPOUTSDK/SpoutGL/*.cpp" )

add_library( spout STATIC ${SPOUT_SOURCES} )
target_include_directories( spout PUBLIC "${SPOUT_DIR}/SPOUTSDK/SpoutGL" )
target_compile_definitions( spout PUBLIC SPOUT_BUILD_STATIC )
target_link_libraries( spout PUBLIC opengl32 user32 gdi32 advapi32 shell32 ole32 comctl32 comdlg32 uuid d3d9 d3d11 dxgi version winmm )
if( MINGW )
	target_compile_options( spout PRIVATE -msse4 -w )
endif()

set( CORP_INPUTS Hub.cpp Camera.cpp MediaFile.cpp NdiInput.cpp SpoutInput.cpp )
foreach( name WMGZ_LayouterFX WMGZ_Layouter WMGZ_KirimLayer )
	if( name STREQUAL "WMGZ_KirimLayer" )
		add_library( ${name} SHARED LayerSender.cpp ${CORP_INPUTS} ${FFGL_SOURCES} )
	else()
		add_library( ${name} SHARED CorpLayout.cpp ${CORP_INPUTS} ${FFGL_SOURCES} )
	endif()
	target_include_directories( ${name} PRIVATE "${FFGL_DIR}/source/lib" "${FFGL_DIR}/deps/glew-2.1.0/include" )
	target_compile_definitions( ${name} PRIVATE GLEW_STATIC )
	target_link_libraries( ${name} PRIVATE spout "${GLEW_LIB}" opengl32 mf mfplat mfreadwrite mfuuid windowscodecs ole32 )
	set_target_properties( ${name} PROPERTIES PREFIX "" )
endforeach()
target_compile_definitions( WMGZ_Layouter PRIVATE CORP_SOURCE )

# WMGZ_Slides: PDF dan PowerPoint. PDFium ditanam di dalam DLL-nya, jadi cukup satu file yang disalin.
enable_language( RC )
set( PDFIUM_VERSION 162.0.8230 )
set( PDFIUM_DIR "${CMAKE_CURRENT_BINARY_DIR}/pdfium-${PDFIUM_VERSION}" )
if( NOT EXISTS "${PDFIUM_DIR}/runtimes/win-x64/native/pdfium.dll" )
	file( DOWNLOAD
		"https://api.nuget.org/v3-flatcontainer/bblanchon.pdfium.win32/${PDFIUM_VERSION}/bblanchon.pdfium.win32.${PDFIUM_VERSION}.nupkg"
		"${PDFIUM_DIR}.zip"
		EXPECTED_HASH SHA256=2830b386da622df8cbe96af09ad9b9c30edc6b4e4f58e1d6436fe8f4f8e97694 )
	file( ARCHIVE_EXTRACT INPUT "${PDFIUM_DIR}.zip" DESTINATION "${PDFIUM_DIR}" )
endif()
file( WRITE "${CMAKE_CURRENT_BINARY_DIR}/WMGZSlides.rc" "PDFIUM RCDATA \"${PDFIUM_DIR}/runtimes/win-x64/native/pdfium.dll\"\n" )
add_library( WMGZ_Slides SHARED WMGZSlides.cpp SlideFile.cpp PowerPoint.cpp Clicker.cpp "${CMAKE_CURRENT_BINARY_DIR}/WMGZSlides.rc" ${FFGL_SOURCES} )
target_include_directories( WMGZ_Slides PRIVATE "${FFGL_DIR}/source/lib" "${FFGL_DIR}/deps/glew-2.1.0/include" "${PDFIUM_DIR}/build/native/include/pdfium" )
target_compile_definitions( WMGZ_Slides PRIVATE GLEW_STATIC PDFIUM_VERSION=L"${PDFIUM_VERSION}" )
target_link_libraries( WMGZ_Slides PRIVATE "${GLEW_LIB}" opengl32 ole32 oleaut32 shell32 user32 uuid )
set_target_properties( WMGZ_Slides PROPERTIES PREFIX "" )

# WMGZ_Web: halaman web lewat WebView2 (mesin Edge). Loader-nya ditanam di dalam DLL.
set( WEBVIEW2_VERSION 1.0.4402.50 )
set( WEBVIEW2_DIR "${CMAKE_CURRENT_BINARY_DIR}/webview2-${WEBVIEW2_VERSION}" )
if( NOT EXISTS "${WEBVIEW2_DIR}/build/native/x64/WebView2Loader.dll" )
	file( DOWNLOAD
		"https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${WEBVIEW2_VERSION}/microsoft.web.webview2.${WEBVIEW2_VERSION}.nupkg"
		"${WEBVIEW2_DIR}.zip"
		EXPECTED_HASH SHA256=ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b )
	file( ARCHIVE_EXTRACT INPUT "${WEBVIEW2_DIR}.zip" DESTINATION "${WEBVIEW2_DIR}" )
endif()
file( WRITE "${CMAKE_CURRENT_BINARY_DIR}/WMGZWeb.rc" "WEBVIEW2LOADER RCDATA \"${WEBVIEW2_DIR}/build/native/x64/WebView2Loader.dll\"\n" )
add_library( WMGZ_Web SHARED WMGZWeb.cpp WebPage.cpp WebTexture.cpp "${CMAKE_CURRENT_BINARY_DIR}/WMGZWeb.rc" ${FFGL_SOURCES} )
target_include_directories( WMGZ_Web PRIVATE "${FFGL_DIR}/source/lib" "${FFGL_DIR}/deps/glew-2.1.0/include" "${WEBVIEW2_DIR}/build/native/include" )
target_compile_definitions( WMGZ_Web PRIVATE GLEW_STATIC WEBVIEW2_VERSION=L"${WEBVIEW2_VERSION}" )
target_link_libraries( WMGZ_Web PRIVATE "${GLEW_LIB}" opengl32 runtimeobject d3d11 dxgi user32 gdi32 ole32 oleaut32 shell32 uuid )
set_target_properties( WMGZ_Web PROPERTIES PREFIX "" )
