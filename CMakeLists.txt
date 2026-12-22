cmake_minimum_required( VERSION 3.15 )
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

foreach( name CorpLayout CorpLayoutSource )
	add_library( ${name} SHARED CorpLayout.cpp Hub.cpp Camera.cpp NdiInput.cpp SpoutInput.cpp ${FFGL_SOURCES} )
	target_include_directories( ${name} PRIVATE "${FFGL_DIR}/source/lib" "${FFGL_DIR}/deps/glew-2.1.0/include" )
	target_compile_definitions( ${name} PRIVATE GLEW_STATIC )
	target_link_libraries( ${name} PRIVATE spout "${GLEW_LIB}" opengl32 mf mfplat mfreadwrite mfuuid ole32 )
	set_target_properties( ${name} PROPERTIES PREFIX "" )
endforeach()
target_compile_definitions( CorpLayoutSource PRIVATE CORP_SOURCE )
