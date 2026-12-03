function(kite_stage_runtime_dlls target)
    cmake_parse_arguments(KITE_STAGE "WITH_DXC;WITH_RUNTIME_HOST;WITH_EDITOR_HOST;WITH_PLUGIN_HOSTS" "" "" ${ARGN})
    if(WIN32)
        if(KITE_BUILD_SHARED_ENGINE)
            if(TARGET KiteEngine)
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:KiteEngine>"
                        "$<TARGET_FILE_DIR:${target}>"
                    VERBATIM)
            endif()
            if(TARGET glfw)
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:glfw>"
                        "$<TARGET_FILE_DIR:${target}>"
                    VERBATIM)
            endif()
        endif()

        if(KITE_STAGE_WITH_DXC)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll"
                    "$<TARGET_FILE_DIR:${target}>/dxcompiler.dll"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll"
                    "$<TARGET_FILE_DIR:${target}>/dxil.dll"
                VERBATIM)
        endif()

        if(KITE_STAGE_WITH_RUNTIME_HOST OR KITE_STAGE_WITH_PLUGIN_HOSTS)
            if(TARGET KiteRuntimeHost)
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:KiteRuntimeHost>"
                        "$<TARGET_FILE_DIR:${target}>"
                    VERBATIM)
            endif()
        endif()

        if((KITE_STAGE_WITH_EDITOR_HOST OR KITE_STAGE_WITH_PLUGIN_HOSTS) AND KITE_BUILD_EDITOR)
            if(TARGET KiteEditorHost)
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:KiteEditorHost>"
                        "$<TARGET_FILE_DIR:${target}>"
                    VERBATIM)
            endif()
        endif()
    endif()
endfunction()
