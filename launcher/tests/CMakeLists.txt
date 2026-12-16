find_package(Qt6 REQUIRED COMPONENTS Test)

function(xsemu_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE xsemu_core Qt6::Test)
    target_compile_definitions(${name} PRIVATE
        XSEMU_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        XSEMU_PROTOCOL_DOC="${CMAKE_CURRENT_SOURCE_DIR}/../../docs/launcher-protocol.md")
    xsemu_warnings(${name})
    # The plain-text log. On Windows `-o -,txt` leaves ctest's capture empty, so the test writes its
    # own file there and the workflow prints it; on the other platforms stdout keeps its old shape.
    if(WIN32)
        add_test(NAME ${name} COMMAND ${name} -o ${name}.log,txt)
    else()
        add_test(NAME ${name} COMMAND ${name} -o -,txt)
    endif()
    # no test reaches the real art proxy: lookups for fixture games fail fast on a closed port
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XSEMU_SGDB_PROXY=http://127.0.0.1:9/api/v2")
endfunction()

xsemu_test(tst_protocol)
xsemu_test(tst_titleconfig)
xsemu_test(tst_library)
xsemu_test(tst_coverart)
xsemu_test(tst_shadercache)
xsemu_test(tst_toolchains)
xsemu_test(tst_settings)
xsemu_test(tst_translation)
target_compile_definitions(tst_translation PRIVATE XSEMU_TRANSLATIONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../translations")
xsemu_test(tst_runners)
xsemu_test(tst_runnercatalog)
xsemu_test(tst_runnerdetect)
target_compile_definitions(tst_runnercatalog PRIVATE XSEMU_RUNNER_CATALOG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/../../runners/catalog.json")
xsemu_test(tst_settingsprofile)
xsemu_test(tst_quickstart)
target_link_libraries(tst_quickstart PRIVATE xsemu_ui)
xsemu_test(tst_runnerterms)
target_link_libraries(tst_runnerterms PRIVATE xsemu_ui)
xsemu_test(tst_customrunner)
target_link_libraries(tst_customrunner PRIVATE xsemu_ui)
add_executable(fake-custom-runner-tools fake-custom-runner-tools.cpp)
target_link_libraries(fake-custom-runner-tools PRIVATE Qt6::Core)
xsemu_warnings(fake-custom-runner-tools)
add_dependencies(tst_customrunner fake-custom-runner-tools)
target_compile_definitions(tst_customrunner PRIVATE XSEMU_FAKE_CUSTOM_TOOLS="$<TARGET_FILE:fake-custom-runner-tools>")
xsemu_test(tst_savearchive)
xsemu_test(tst_saveimport)
xsemu_test(tst_savenativezip)
xsemu_test(tst_savestore)
xsemu_test(tst_savetransfer)
xsemu_test(tst_savesync)
xsemu_test(tst_savewgs)
xsemu_test(tst_mods)
# the theme's scroll bars and touch scrolling on a scroll area (one finger, from a stand-in touch screen)
xsemu_test(tst_scrolling)
target_link_libraries(tst_scrolling PRIVATE xsemu_ui)
xsemu_test(tst_savespage)
target_link_libraries(tst_savespage PRIVATE xsemu_ui)
# the Runners page's cards shut to one strip each, opened by a click or the keyboard and remembered
xsemu_test(tst_runnerspage)
target_link_libraries(tst_runnerspage PRIVATE xsemu_ui)

# a DexNom-shaped source build read back through every runner surface, then after a restart
# (cargo is a small program here, so the build step starts the same way on every OS)
# installed runners checked against their own GitHub repository (a local stand-in in the test), and
# the deliberate update that follows
xsemu_test(tst_runnerupdate)
target_link_libraries(tst_runnerupdate PRIVATE xsemu_ui)

add_executable(fake-cargo fake-cargo.cpp)
xsemu_warnings(fake-cargo)
xsemu_test(tst_runnerstate)
target_link_libraries(tst_runnerstate PRIVATE xsemu_ui)
add_dependencies(tst_runnerstate fake-cargo)
target_compile_definitions(tst_runnerstate PRIVATE XSEMU_FAKE_CARGO="$<TARGET_FILE:fake-cargo>")

if(WIN32)
    # a window from another process reparented into a Qt host (the test picks the real windows platform)
    add_executable(reparent-helper WIN32 reparent-helper.cpp)
    xsemu_warnings(reparent-helper)
    xsemu_test(tst_reparent)
    target_link_libraries(tst_reparent PRIVATE Qt6::Widgets user32)
    add_dependencies(tst_reparent reparent-helper)
    target_compile_definitions(tst_reparent PRIVATE XSEMU_REPARENT_HELPER="$<TARGET_FILE:reparent-helper>")
endif()

if(XSEMU_FAKE_EMULATOR)
    xsemu_test(tst_controllers)
    add_dependencies(tst_controllers fake-xsemu)
    target_compile_definitions(tst_controllers PRIVATE XSEMU_FAKE_EMULATOR_PATH="$<TARGET_FILE:fake-xsemu>")

    # The in-game view end to end: real clicks on the shipped widgets, fake-xsemu hosted in the view.
    # Runs offscreen by default; CI also runs it on Xvfb so the game window is a real embedded child.
    xsemu_test(tst_ingame)
    target_link_libraries(tst_ingame PRIVATE xsemu_ui)
    add_dependencies(tst_ingame fake-xsemu)
    target_compile_definitions(tst_ingame PRIVATE XSEMU_FAKE_EMULATOR_PATH="$<TARGET_FILE:fake-xsemu>")

    # The launcher update needs no stand-in emulator, but it takes turns with the tests that run one
    # (the lock below), so it is built with them.
    xsemu_test(tst_update)

    # page switches and stats ticks timed on a generated PC-shaped shader cache and library
    xsemu_test(tst_perf)
    target_link_libraries(tst_perf PRIVATE xsemu_ui)
    add_dependencies(tst_perf fake-xsemu)
    target_compile_definitions(tst_perf PRIVATE XSEMU_FAKE_EMULATOR_PATH="$<TARGET_FILE:fake-xsemu>")
    set_tests_properties(tst_perf PROPERTIES TIMEOUT 600)

    # The launcher allows one emulator per PC, and tst_controllers runs a stand-in named xcl.exe to
    # prove it. Every test that asks that question therefore takes turns under ctest -j: the ones that
    # start an emulator, and the ones whose page action is refused while any other test's stand-in is
    # running (a save transfer, a launcher update). Without the shared lock they read each other's
    # processes as another emulator and fail where a serial run passes.
    set_tests_properties(tst_controllers tst_ingame tst_perf tst_update tst_savespage
                         PROPERTIES RESOURCE_LOCK emulator_slot)
endif()

# a runner's setup step (RunnerSetup): its exit codes, the run as administrator behind a stand-in elevator,
# and what is kept of each answer, with a stand-in for the runner's own command
add_executable(fake-setup-step fake-setup-step.cpp)
target_link_libraries(fake-setup-step PRIVATE Qt6::Core)
xsemu_warnings(fake-setup-step)
xsemu_test(tst_runnersetup)
target_link_libraries(tst_runnersetup PRIVATE xsemu_ui)
add_dependencies(tst_runnersetup fake-setup-step)
target_compile_definitions(tst_runnersetup PRIVATE XSEMU_FAKE_SETUP_STEP="$<TARGET_FILE:fake-setup-step>")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # How a Windows runner starts on Linux (WineLauncher): the tool and Proton pick, the prefix's setup
    # script end to end, and the whole tree tracked and killed, with one stand-in playing umu-run,
    # proton, wine and winetricks by the name it is started as
    add_executable(fake-wine-tool fake-wine-tool.cpp)
    xsemu_warnings(fake-wine-tool)
    xsemu_test(tst_winelauncher)
    add_dependencies(tst_winelauncher fake-wine-tool)
    target_compile_definitions(tst_winelauncher PRIVATE XSEMU_FAKE_WINE_TOOL="$<TARGET_FILE:fake-wine-tool>")
    # it starts a process named like an emulator, which the tests that ask "is another one running" would see
    set_tests_properties(tst_winelauncher PROPERTIES RESOURCE_LOCK emulator_slot)
    # the GPU read from a Vulkan loader, with fake-vulkan standing in for libvulkan.so.1
    add_library(fake-vulkan SHARED fake-vulkan.cpp)
    target_include_directories(fake-vulkan PRIVATE ${XSEMU_VULKAN_INCLUDE})
    xsemu_warnings(fake-vulkan)
    xsemu_test(tst_hardwareinfo)
    add_dependencies(tst_hardwareinfo fake-vulkan)
    target_compile_definitions(tst_hardwareinfo PRIVATE XSEMU_FAKE_VULKAN="$<TARGET_FILE:fake-vulkan>")
endif()
