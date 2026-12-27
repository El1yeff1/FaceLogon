cmake_minimum_required(VERSION 3.20)
project(FaceLogon VERSION 1.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(FACELOGON_CORE_SOURCES
    src/core/src/string_util.cpp
    src/core/src/embedding.cpp
    src/core/src/storage.cpp
    src/core/src/kerb_pack.cpp
    src/core/src/result_text.cpp
    src/core/src/liveness.cpp
    src/core/src/scan_animation.cpp
)

set(FACELOGON_WIN_SOURCES
    src/win/system.cpp
    src/win/auth.cpp
    src/win/protect.cpp
    src/win/gallery.cpp
    src/win/process_util.cpp
)

function(facelogon_configure_object target sources runtime)
    add_library(${target} OBJECT ${sources})
    target_include_directories(${target} PUBLIC
        ${CMAKE_SOURCE_DIR}/src/core/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_features(${target} PUBLIC cxx_std_17)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /EHsc /utf-8 /GS /guard:cf)
        if(runtime)
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "${runtime}")
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -Wpedantic)
    endif()
endfunction()

if(WIN32 AND MSVC)
    set(FACELOGON_RT_MT "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(FACELOGON_RT_MD "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    facelogon_configure_object(facelogon_core_mt "${FACELOGON_CORE_SOURCES}" "${FACELOGON_RT_MT}")
    facelogon_configure_object(facelogon_core_md "${FACELOGON_CORE_SOURCES}" "${FACELOGON_RT_MD}")
    facelogon_configure_object(facelogon_win_mt "${FACELOGON_WIN_SOURCES}" "${FACELOGON_RT_MT}")
    facelogon_configure_object(facelogon_win_md "${FACELOGON_WIN_SOURCES}" "${FACELOGON_RT_MD}")
else()
    facelogon_configure_object(facelogon_core "${FACELOGON_CORE_SOURCES}" "")
endif()

include(CTest)
if(BUILD_TESTING)
    file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}" FACELOGON_SOURCE_DIR_POSIX)
    if(WIN32 AND MSVC)
        add_executable(facelogon_tests src/tests/test_main.cpp)
        target_link_libraries(facelogon_tests PRIVATE facelogon_core_mt)
        set_property(TARGET facelogon_tests PROPERTY MSVC_RUNTIME_LIBRARY "${FACELOGON_RT_MT}")
        target_compile_options(facelogon_tests PRIVATE /W4 /EHsc /utf-8)
    else()
        add_executable(facelogon_tests src/tests/test_main.cpp)
        target_link_libraries(facelogon_tests PRIVATE facelogon_core)
        target_compile_options(facelogon_tests PRIVATE -Wall -Wextra -Werror -Wpedantic)
        if(NOT WIN32)
            target_compile_options(facelogon_tests PRIVATE -fsanitize=address,undefined)
            target_link_options(facelogon_tests PRIVATE -fsanitize=address,undefined)
            target_compile_options(facelogon_core PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
    target_compile_definitions(facelogon_tests PRIVATE "FACELOGON_SOURCE_DIR=\"${FACELOGON_SOURCE_DIR_POSIX}\"")
    add_test(NAME facelogon_tests COMMAND facelogon_tests)
endif()

if(WIN32)
    set(FACELOGON_WIN_LIBS advapi32 ole32 oleaut32 uuid secur32 user32 gdi32 shlwapi shell32 credui comctl32)

    add_library(FaceLogonCredProv SHARED
        src/credprov/dllmain.cpp
        src/credprov/provider.cpp
        src/credprov/credential.cpp
        src/credprov/serialize.cpp
        src/credprov/bitmap.cpp
        src/win/scan_overlay.cpp
        src/credprov/FaceLogonCredProv.def
        src/credprov/FaceLogonCredProv.rc
    )
    target_include_directories(FaceLogonCredProv PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(FaceLogonCredProv PRIVATE facelogon_core_mt facelogon_win_mt ${FACELOGON_WIN_LIBS} gdiplus)
    set_property(TARGET FaceLogonCredProv PROPERTY MSVC_RUNTIME_LIBRARY "${FACELOGON_RT_MT}")
    target_compile_options(FaceLogonCredProv PRIVATE /W4 /EHsc /utf-8 /GS /guard:cf)
    target_compile_definitions(FaceLogonCredProv PRIVATE UNICODE _UNICODE)
    set_target_properties(FaceLogonCredProv PROPERTIES OUTPUT_NAME "FaceLogonCredProv" PREFIX "")
    target_link_options(FaceLogonCredProv PRIVATE "/DYNAMICBASE" "/NXCOMPAT" "/HIGHENTROPYVA" "/GUARD:CF")

    add_executable(FaceLogonEnroll
        src/enroll/main.cpp
        src/enroll/actions.cpp
        src/enroll/live_map.cpp
        src/win/scan_overlay.cpp
        src/enroll/enroll.rc
    )
    target_include_directories(FaceLogonEnroll PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(FaceLogonEnroll PRIVATE facelogon_core_mt facelogon_win_mt ${FACELOGON_WIN_LIBS} gdiplus)
    set_property(TARGET FaceLogonEnroll PROPERTY MSVC_RUNTIME_LIBRARY "${FACELOGON_RT_MT}")
    target_compile_options(FaceLogonEnroll PRIVATE /W4 /EHsc /utf-8 /GS /guard:cf)
    target_compile_definitions(FaceLogonEnroll PRIVATE UNICODE _UNICODE)
    target_link_options(FaceLogonEnroll PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:wWinMainCRTStartup" "/MANIFEST:NO" "/DYNAMICBASE" "/NXCOMPAT" "/HIGHENTROPYVA" "/GUARD:CF")

    option(FACELOGON_BUILD_HELPER "Build the OpenCV face helper" ON)
    if(FACELOGON_BUILD_HELPER)
        find_package(OpenCV QUIET)
        if(OpenCV_FOUND)
            add_executable(FaceLogonHelper
                src/helper/main.cpp
                src/helper/engine.cpp
                src/helper/liveness_probe.cpp
                src/helper/presentation.cpp
                src/helper/helper.rc
            )
            # Static OpenCV is built with the static CRT. The official OpenCV DLL is /MD.
            if(DEFINED OpenCV_SHARED AND NOT OpenCV_SHARED)
                set(FACELOGON_HELPER_CORE facelogon_core_mt)
                set(FACELOGON_HELPER_WIN facelogon_win_mt)
                set(FACELOGON_HELPER_RT "${FACELOGON_RT_MT}")
            else()
                set(FACELOGON_HELPER_CORE facelogon_core_md)
                set(FACELOGON_HELPER_WIN facelogon_win_md)
                set(FACELOGON_HELPER_RT "${FACELOGON_RT_MD}")
            endif()
            target_include_directories(FaceLogonHelper PRIVATE ${CMAKE_SOURCE_DIR}/src ${OpenCV_INCLUDE_DIRS})
            target_link_libraries(FaceLogonHelper PRIVATE
                ${FACELOGON_HELPER_CORE}
                ${FACELOGON_HELPER_WIN}
                ${OpenCV_LIBS}
                advapi32
                ole32
                oleaut32
                user32
                strmiids
                mf
                mfplat
                mfreadwrite
                mfuuid
            )
            set_property(TARGET FaceLogonHelper PROPERTY MSVC_RUNTIME_LIBRARY "${FACELOGON_HELPER_RT}")
            target_compile_options(FaceLogonHelper PRIVATE /W4 /EHsc /utf-8 /GS /guard:cf)
            target_compile_definitions(FaceLogonHelper PRIVATE UNICODE _UNICODE)
            target_link_options(FaceLogonHelper PRIVATE "/SUBSYSTEM:CONSOLE" "/MANIFEST:NO" "/DYNAMICBASE" "/NXCOMPAT" "/HIGHENTROPYVA" "/GUARD:CF")
        else()
            message(WARNING "OpenCV was not found. FaceLogonHelper will not be built. Pass -DOpenCV_DIR= to the OpenCV build directory.")
        endif()
    endif()
endif()

if(WIN32 AND BUILD_TESTING AND FACELOGON_BUILD_HELPER AND OpenCV_FOUND)
    add_executable(facelogon_image_tests src/tests/test_images.cpp src/tests/test_facial.cpp src/helper/liveness_probe.cpp src/helper/presentation.cpp)
    target_include_directories(facelogon_image_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/core/include ${OpenCV_INCLUDE_DIRS})
    if(DEFINED OpenCV_SHARED AND NOT OpenCV_SHARED)
        target_link_libraries(facelogon_image_tests PRIVATE facelogon_core_mt facelogon_win_mt ${OpenCV_LIBS})
        set_property(TARGET facelogon_image_tests PROPERTY MSVC_RUNTIME_LIBRARY ${FACELOGON_RT_MT})
    else()
        target_link_libraries(facelogon_image_tests PRIVATE facelogon_core_md facelogon_win_md ${OpenCV_LIBS})
        set_property(TARGET facelogon_image_tests PROPERTY MSVC_RUNTIME_LIBRARY ${FACELOGON_RT_MD})
    endif()
    target_link_libraries(facelogon_image_tests PRIVATE ${FACELOGON_WIN_LIBS})
    target_compile_options(facelogon_image_tests PRIVATE /W4 /EHsc /utf-8)
    target_compile_definitions(facelogon_image_tests PRIVATE UNICODE _UNICODE)
endif()
