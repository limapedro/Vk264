# Deploy the Vulkan loader (vulkan-1.dll) next to executables post-build.
#
# The Vulkan SDK ships only the import library (vulkan-1.lib); the loader
# DLL itself comes from the Vulkan Runtime installer or another bundled
# copy. On machines without it in System32 or PATH, executables fail to
# start at all ("vulkan-1.dll was not found", exit 0xC0000135) before any
# Vulkan call is made. Copying the loader next to the executable (the
# application directory is first in the Windows DLL search order) makes
# build-tree binaries runnable without SDK/system installs.
#
# Override the located DLL with:
#   cmake -DWX_VULKAN_RUNTIME_DLL=C:/path/to/vulkan-1.dll ...
include_guard(GLOBAL)

if(WIN32)
    if(NOT DEFINED WX_VULKAN_RUNTIME_DLL OR "${WX_VULKAN_RUNTIME_DLL}" STREQUAL "")
        set(_vk264_vulkan_lib_dir "")
        if(DEFINED Vulkan_LIBRARY AND NOT "${Vulkan_LIBRARY}" STREQUAL "")
            get_filename_component(_vk264_vulkan_lib_dir "${Vulkan_LIBRARY}" DIRECTORY)
        endif()
        find_file(WX_VULKAN_RUNTIME_DLL
            NAMES vulkan-1.dll
            HINTS
                "${_vk264_vulkan_lib_dir}/../Bin"
                "${_vk264_vulkan_lib_dir}/../Bin/x64"
                "$ENV{VULKAN_SDK}/Bin"
                "$ENV{VULKAN_SDK}/Bin/x64"
                "$ENV{SystemRoot}/System32"
            DOC "Vulkan loader DLL copied next to executables post-build")
        unset(_vk264_vulkan_lib_dir)
    endif()
    if(NOT WX_VULKAN_RUNTIME_DLL)
        message(WARNING
            "vulkan-1.dll not found: executables linking Vulkan::Vulkan will "
            "fail to start (0xC0000135) unless the loader is on PATH. Install "
            "the Vulkan Runtime Loader, or reconfigure with "
            "-DWX_VULKAN_RUNTIME_DLL=<path-to-vulkan-1.dll>.")
    endif()
endif()

# vk264_deploy_vulkan_runtime(<target>)
# Post-build copy of vulkan-1.dll next to <target> (no-op when the loader
# was not located or the platform is not Windows).
function(vk264_deploy_vulkan_runtime target)
    if(WIN32 AND WX_VULKAN_RUNTIME_DLL AND EXISTS "${WX_VULKAN_RUNTIME_DLL}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${WX_VULKAN_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:${target}>/vulkan-1.dll"
            COMMENT "Deploying vulkan-1.dll next to ${target}"
            VERBATIM)
    endif()
endfunction()
