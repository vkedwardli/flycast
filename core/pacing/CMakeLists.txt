target_sources(${PROJECT_NAME} PRIVATE pacing.h)

if(LIBRETRO OR NOT (TARGET_MAC OR (WIN32 AND NOT WINDOWS_STORE)))
    # The rest of the program gets empty functions from pacing.h
    return()
endif()

target_sources(${PROJECT_NAME} PRIVATE
        even_rate.h
        pacing.cpp
        precise_wait.cpp
        precise_wait.h
        refresh_lock.cpp
        refresh_lock.h)

if(WIN32)
    target_sources(${PROJECT_NAME} PRIVATE
            driver_vrr.cpp
            driver_vrr.h
            dx_present.cpp
            dx_present.h
            lock_clock.cpp
            nvidia_profile.cpp
            nvidia_profile.h
            vblank_clock_win.cpp
            vblank_clock_win.h
            vrr_trial.h)
    target_link_libraries(${PROJECT_NAME} PRIVATE dwmapi)
else()
    set(PACING_MAC_SOURCES
            metal_presenter.h
            metal_presenter.mm
            screen_mac.mm)
    if(USE_OPENGL)
        list(APPEND PACING_MAC_SOURCES
                gl_layer.h
                gl_layer.mm)
    endif()
    target_sources(${PROJECT_NAME} PRIVATE lock_shown.cpp ${PACING_MAC_SOURCES})
    set_source_files_properties(${PACING_MAC_SOURCES} TARGET_DIRECTORY ${PROJECT_NAME}
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(${PROJECT_NAME} PRIVATE
            "-framework AppKit"
            "-framework IOSurface"
            "-framework Metal"
            "-framework QuartzCore")
endif()
