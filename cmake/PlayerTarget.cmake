# TartarusGame.exe: the game without the editor. One static executable built from the runtime (every module up to
# App) and src/Player. It has no TartarusCore.dll, no editor, no test harnesses, no ImGui test-engine hooks and no
# Tracy. Release adds whole-program optimisation (/GL + /LTCG) and /Ob3, which the editor's DLL split rules out.
# tools/check_layering.py keeps Editor, Tests and Host out of src/Player.
#
# Included from CMakeLists.txt after the editor targets: it reads ENGINE_SOURCES, IMGUI_SOURCES, MESHOPT_SOURCES,
# _stage_commands and _physx_runtime_dlls from there.
option(TARTARUS_PLAYER "Build TartarusGame.exe, the standalone player" ON)
if(NOT TARTARUS_PLAYER)
  return()
endif()

set(_player_sources ${ENGINE_SOURCES})
list(FILTER _player_sources EXCLUDE REGEX "/src/(Editor|Tests|Host|Tools)/")
list(FILTER _player_sources EXCLUDE REGEX "/src/main[.]cpp$")
list(FILTER _player_sources EXCLUDE REGEX "/extern/ImViewGuizmo_impl[.]cpp$")
file(GLOB _player_own CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/Player/*.cpp)
# ImGui (the HUD), compiled here without the test engine's item hooks; the backends are the patched copies.
set(_player_imgui
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${IMGUI_GLFW_BACKEND}
  ${IMGUI_GL3_BACKEND}
)
set_source_files_properties(${_player_imgui} PROPERTIES
  COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/W1>$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>"
  SKIP_PRECOMPILE_HEADERS ON)

add_executable(TartarusGame ${_player_sources} ${_player_own} ${_player_imgui} ${MESHOPT_SOURCES})

target_include_directories(TartarusGame PRIVATE
  ${CMAKE_BINARY_DIR}/generated
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/Core
  ${CMAKE_SOURCE_DIR}/src/Core/Math
  ${CMAKE_SOURCE_DIR}/src/Renderer
  ${CMAKE_SOURCE_DIR}/src/Renderer/Resources
  ${CMAKE_SOURCE_DIR}/src/Scene
  ${CMAKE_SOURCE_DIR}/src/SceneRender
  ${CMAKE_SOURCE_DIR}/src/Game
  ${CMAKE_SOURCE_DIR}/src/Physics
  ${CMAKE_SOURCE_DIR}/src/Audio
  ${CMAKE_SOURCE_DIR}/src/Assets
  ${CMAKE_SOURCE_DIR}/src/Animation
  ${CMAKE_SOURCE_DIR}/extern/glloader
  ${CMAKE_SOURCE_DIR}/extern
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
  ${meshoptimizer_SOURCE_DIR}/src
  ${enkits_SOURCE_DIR}/src
)
target_compile_definitions(TartarusGame PRIVATE GLM_ENABLE_EXPERIMENTAL GLFW_INCLUDE_NONE IMGUI_DEFINE_MATH_OPERATORS
  TARTARUS_PLAYER_BUILD $<$<CONFIG:Debug>:TARTARUS_PHYSX_PVD>)
target_link_libraries(TartarusGame PRIVATE glfw glm::glm assimp EnTT::EnTT physx)
if(WIN32)
  target_link_libraries(TartarusGame PRIVATE opengl32 comdlg32 dwmapi winmm Dbghelp ole32 shell32 uuid)
  set_target_properties(TartarusGame PROPERTIES WIN32_EXECUTABLE $<NOT:$<CONFIG:Debug>>)
  target_link_options(TartarusGame PRIVATE $<$<NOT:$<CONFIG:Debug>>:/ENTRY:mainCRTStartup>)
endif()
add_dependencies(TartarusGame physx_external)

target_compile_options(TartarusGame PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /MP /bigobj>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra>
)
tartarus_enable_release_debug_info(TartarusGame)
tartarus_use_pch(TartarusGame)
if(MSVC)
  # Whole-program optimisation: inlining across every module, which the editor's DLL boundary prevents.
  target_compile_options(TartarusGame PRIVATE $<$<CONFIG:Release>:/GL /Ob3>)
  # The link generates all the code, on 8 threads (/CGTHREADS; 4 by default, 8 the most). A developer's build relinks
  # incrementally (/LTCG:INCREMENTAL: after an edit only the changed functions are generated again; an edit-and-build of
  # editor and player went to ~19 s); CI, which always builds clean, skips the bookkeeping that costs a clean link.
  if(DEFINED ENV{CI})
    set(_player_ltcg /LTCG)
  else()
    set(_player_ltcg /LTCG:INCREMENTAL)
  endif()
  target_link_options(TartarusGame PRIVATE $<$<CONFIG:Release>:${_player_ltcg} /CGTHREADS:8>)
endif()

# Beside the editor in the same folder, sharing its staged shaders, fonts and runtimes. They are staged again here
# so the player also builds and runs on its own.
add_custom_command(TARGET TartarusGame POST_BUILD ${_stage_commands} VERBATIM)
foreach(_pxdll ${_physx_runtime_dlls})
  add_custom_command(TARGET TartarusGame POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${PHYSX_STAGE}/${_physx_stage_for_config}/${_pxdll}.dll"
      "$<TARGET_FILE_DIR:TartarusGame>/${_pxdll}.dll"
    VERBATIM)
endforeach()
if(TARTARUS_CORE_DLL)
  # GLFW is a DLL in this configuration (the editor and the core share it).
  add_custom_command(TARGET TartarusGame POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:glfw>" "$<TARGET_FILE_DIR:TartarusGame>"
    VERBATIM)
endif()
