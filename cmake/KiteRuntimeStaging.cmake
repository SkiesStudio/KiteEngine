function(_kite_add_dll_stage_dep target dirTag dllTarget destDir)
    if(NOT TARGET "${dllTarget}")
        return()
    endif()
    set(stageTarget "_KiteStage_${dirTag}_${dllTarget}")
    if(NOT TARGET "${stageTarget}")
        add_custom_target("${stageTarget}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${dllTarget}>"
                "${destDir}"
            DEPENDS "${dllTarget}"
            VERBATIM)
    endif()
    add_dependencies("${target}" "${stageTarget}")
endfunction()

function(kite_stage_runtime_dlls target)
    cmake_parse_arguments(KITE_STAGE "WITH_DXC;WITH_RUNTIME_HOST;WITH_EDITOR_HOST;WITH_PLUGIN_HOSTS" "" "" ${ARGN})
    if(WIN32)
        string(MD5 _kite_dir_tag "${CMAKE_CURRENT_BINARY_DIR}")
        string(SUBSTRING "${_kite_dir_tag}" 0 8 _kite_dir_tag)
        set(_kite_dest_dir "$<TARGET_FILE_DIR:${target}>")

        if(KITE_BUILD_SHARED_ENGINE)
            _kite_add_dll_stage_dep("${target}" "${_kite_dir_tag}" KiteEngine "${_kite_dest_dir}")
            _kite_add_dll_stage_dep("${target}" "${_kite_dir_tag}" glfw "${_kite_dest_dir}")
        endif()

        if(KITE_STAGE_WITH_DXC)
            set(_kite_dxc_stage "_KiteStage_${_kite_dir_tag}_DXC")
            if(NOT TARGET "${_kite_dxc_stage}")
                add_custom_target("${_kite_dxc_stage}"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll"
                        "${_kite_dest_dir}/dxcompiler.dll"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll"
                        "${_kite_dest_dir}/dxil.dll"
                    VERBATIM)
            endif()
            add_dependencies("${target}" "${_kite_dxc_stage}")
        endif()

        if(KITE_STAGE_WITH_RUNTIME_HOST OR KITE_STAGE_WITH_PLUGIN_HOSTS)
            _kite_add_dll_stage_dep("${target}" "${_kite_dir_tag}" KiteRuntimeHost "${_kite_dest_dir}")
        endif()

        if((KITE_STAGE_WITH_EDITOR_HOST OR KITE_STAGE_WITH_PLUGIN_HOSTS) AND KITE_BUILD_EDITOR)
            _kite_add_dll_stage_dep("${target}" "${_kite_dir_tag}" KiteEditorHost "${_kite_dest_dir}")
        endif()
    endif()
endfunction()
