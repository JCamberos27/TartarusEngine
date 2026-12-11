cmake_minimum_required(VERSION 3.16)
# The engine's own version, distinct from the per-project "product version" a user sets in
# Build Settings for the game they ship. Bump it here; the packaged ZIP name, the generated
# TartarusVersion.h and the About panel all follow from this one line. (#173 suggestion 4)
project(TartarusEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Version header ---------------------------------------------------------------------
# Generated into the build tree so nothing version-specific is checked in. Captured at CONFIGURE
# time on purpose: regenerating on every build would relink the engine after every commit, for a
# string whose only job is to identify a release build. CI configures from a clean checkout, so a
# packaged build always carries the right SHA.
# `git describe` is captured once per build folder, not on every reconfigure: TartarusVersion.h feeds CrashHandler.cpp
# and the version resource, both in TartarusCore.dll, so a new describe string (any commit, or the dirty flag flipping)
# recompiles them and relinks the core. A reconfigure is routine (a glob or a model-cook input changed), and it
# came right before the editor-module rebuild, whose cmake --build then relinked TartarusCore.dll while the engine
# held it open (LNK1104). A fresh folder (CI, a package) always captures it; -DTARTARUS_REFRESH_GIT_DESCRIBE=ON
# re-reads it once.
option(TARTARUS_REFRESH_GIT_DESCRIBE "Re-read git describe on this configure" OFF)
set(TARTARUS_GIT_DESCRIBE "${TARTARUS_GIT_DESCRIBE_CACHED}")
if((NOT TARTARUS_GIT_DESCRIBE OR TARTARUS_REFRESH_GIT_DESCRIBE) AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND ${GIT_EXECUTABLE} describe --always --dirty
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
      OUTPUT_VARIABLE _git_describe
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(_git_describe)
      set(TARTARUS_GIT_DESCRIBE "${_git_describe}")
    endif()
  endif()
endif()
if(NOT TARTARUS_GIT_DESCRIBE)
  set(TARTARUS_GIT_DESCRIBE "unknown")
endif()
set(TARTARUS_GIT_DESCRIBE_CACHED "${TARTARUS_GIT_DESCRIBE}" CACHE INTERNAL "git describe captured at first configure")
set(TARTARUS_REFRESH_GIT_DESCRIBE OFF CACHE BOOL "Re-read git describe on this configure" FORCE)
configure_file(
  ${CMAKE_SOURCE_DIR}/cmake/TartarusVersion.h.in
  ${CMAKE_BINARY_DIR}/generated/TartarusVersion.h
  @ONLY
)
if(WIN32)
  # VERSIONINFO resource: puts the version where Explorer and minidump module lists read it.
  configure_file(
    ${CMAKE_SOURCE_DIR}/cmake/TartarusVersion.rc.in
    ${CMAKE_BINARY_DIR}/generated/TartarusVersion.rc
    @ONLY
  )
endif()
# Visual Studio builds: MSBuild's MultiToolTask schedules single source files across every project being built, within
# one machine-wide process count, instead of each project's `cl /MP` taking all the cores in turn. The core DLL and the
# editor's objects then compile side by side; a clean editor build went 139 s -> about 90 s with the PCH and the
# object library below (Phase 1d, measured on 36 threads).
set(CMAKE_VS_GLOBALS "UseMultiToolTask=true" "EnforceProcessCountAcrossBuilds=true")

# TartarusCore.dll (see the TARTARUS_CORE_DLL block below). Set before the dependencies: GLFW then
# builds as glfw3.dll, so the exe and the core DLL share one GLFW (a static copy in each would leave
# the exe's never initialised: glfwGetTime() 0, its window calls ignored).
option(TARTARUS_CORE_DLL "Build the engine core as TartarusCore.dll (OFF: one executable)" ON)
if(TARTARUS_CORE_DLL)
  set(GLFW_LIBRARY_TYPE SHARED CACHE STRING "" FORCE)
else()
  set(GLFW_LIBRARY_TYPE STATIC CACHE STRING "" FORCE)
endif()
include(${CMAKE_SOURCE_DIR}/cmake/Dependencies.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/PhysX.cmake)

file(GLOB_RECURSE ENGINE_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/src/*.cpp
  ${CMAKE_SOURCE_DIR}/extern/glloader/*.cpp
  ${CMAKE_SOURCE_DIR}/extern/stb_image_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/stb_dxt_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/miniaudio_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/ImViewGuizmo_impl.cpp
)

# The cooked model cache (src/Renderer/ModelCache.h, project/Library/Models) keys every entry on the code that decides
# what a model import produces, so an entry cooked by older import code is never read. Editing one of these files
# re-runs configure, which re-hashes them into TARTARUS_MODEL_COOK_CODE.
set(TARTARUS_MODEL_COOK_INPUTS
  ${CMAKE_SOURCE_DIR}/src/Renderer/ModelImport.cpp
  ${CMAKE_SOURCE_DIR}/src/Renderer/ModelCache.cpp
  ${CMAKE_SOURCE_DIR}/src/Renderer/ModelCache.h
  ${CMAKE_SOURCE_DIR}/src/Renderer/Model.h
  ${CMAKE_SOURCE_DIR}/src/Renderer/ModelVertex.h
  ${CMAKE_SOURCE_DIR}/src/Animation/Animation.h
  ${CMAKE_SOURCE_DIR}/src/Animation/Animation.cpp
  ${CMAKE_SOURCE_DIR}/src/Renderer/ModelSkinning.cpp
  ${ASSIMP_LOCAL_PATCHES}
)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TARTARUS_MODEL_COOK_INPUTS})
set(_model_cook "")
foreach(_f IN LISTS TARTARUS_MODEL_COOK_INPUTS)
  file(SHA1 ${_f} _h)
  string(APPEND _model_cook ${_h})
endforeach()
string(SHA1 _model_cook "${_model_cook}")
string(SUBSTRING ${_model_cook} 0 16 _model_cook)
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/Renderer/ModelCache.cpp PROPERTIES
  COMPILE_DEFINITIONS "TARTARUS_MODEL_COOK_CODE=0x${_model_cook}ull")

# Editor tools live in a separately-built DLL so they can be rebuilt and reloaded while the
# editor executable remains open. Keep module entry points out of the host target.
set(TARTARUS_EDITOR_MODULE_SOURCES
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModule.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleToolbar.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleAssetBrowser.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleHierarchy.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleInspector.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleConsole.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleStats.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleHistory.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModulePhysicsDebug.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/EditorModuleStatusBar.cpp
)
list(APPEND ENGINE_SOURCES ${ENKITS_SOURCES}) # the job system's scheduler (Core/Jobs); in the core DLL
list(FILTER ENGINE_SOURCES EXCLUDE REGEX "/src/Player/") # TartarusGame.exe's own (cmake/PlayerTarget.cmake)
list(REMOVE_ITEM ENGINE_SOURCES ${TARTARUS_EDITOR_MODULE_SOURCES}
  ${CMAKE_SOURCE_DIR}/src/Editor/ImGuiTestHooks.cpp) # built with ImGui itself (tartarus_imgui_core)

# Rebuild & Restart rebuilds the editor module from these sources (EditorModuleBuild.cpp reads
# this list), so the list lives here once instead of being copied into the editor.
set(_tartarus_module_manifest "")
foreach(_src IN LISTS TARTARUS_EDITOR_MODULE_SOURCES)
  file(RELATIVE_PATH _rel ${CMAKE_SOURCE_DIR} ${_src})
  string(APPEND _tartarus_module_manifest "${_rel}\n")
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/TartarusModules.sources.tmp "${_tartarus_module_manifest}")
configure_file(${CMAKE_BINARY_DIR}/TartarusModules.sources.tmp ${CMAKE_BINARY_DIR}/TartarusModules.sources COPYONLY)

include(${CMAKE_SOURCE_DIR}/cmake/ImGuiPatches.cmake)

# #202 / #346 - Release keeps its optimisations but now also emits a PDB (/Zi + /DEBUG).
# Without one, dbghelp has no symbols in the shipped configuration, which made two features
# silently do nothing there: the Console stack traces on warnings and errors, and the crash
# handler minidumps - a dump from a Release build could not be symbolicated, so the one artifact
# produced when the engine actually falls over was unreadable.
#
# /DEBUG defaults the linker to /OPT:NOREF, which would stop it folding unused code and bloat the
# binary, so the usual pair is restored explicitly. Code generation is unaffected: /Zi changes
# what is written alongside the object, not what is in it. (/Z7 instead was measured in 2026-11:
# a full engine recompile went 158 s -> 154 s, inside run-to-run noise, so it wasn't adopted.)
function(tartarus_enable_release_debug_info target)
  if(MSVC)
    # /Zc:inline: an unreferenced inline function or variable is dropped at compile time instead of being compiled,
    # written to the object and left for the linker to discard (the standard's rule; MSVC's IDE default).
    target_compile_options(${target} PRIVATE /Zc:inline)
    target_compile_options(${target} PRIVATE $<$<CONFIG:Release,RelWithDebInfo>:/Zi>)
    target_link_options(${target} PRIVATE $<$<CONFIG:Release,RelWithDebInfo>:/DEBUG /OPT:REF /OPT:ICF>)
  endif()
endfunction()

# ImGui's core, compiled once. With TARTARUS_CORE_DLL it goes into TartarusCore.dll, the one copy the
# exe and TartarusEditor.dll both call; without it, the exe and TartarusEditor.dll each link these
# objects and share the host's ImGuiContext (ImGui's multi-module setup).
# IMGUI_ENABLE_TEST_ENGINE: the --editor-tests item hooks. ImGuiTestHooks.cpp, built with them,
# forwards them to the harness's table in ImGuiContext::TestEngine (see EditorTestHooks.h).
set(IMGUI_CORE_SOURCES
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${CMAKE_SOURCE_DIR}/src/Editor/ImGuiTestHooks.cpp
)
add_library(tartarus_imgui_core OBJECT ${IMGUI_CORE_SOURCES})
target_include_directories(tartarus_imgui_core PRIVATE ${imgui_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src/Editor)
target_compile_definitions(tartarus_imgui_core PRIVATE IMGUI_DEFINE_MATH_OPERATORS IMGUI_ENABLE_TEST_ENGINE)
target_compile_options(tartarus_imgui_core PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/W1 /MP>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>
)
tartarus_enable_release_debug_info(tartarus_imgui_core)

set(IMGUI_SOURCES
  ${IMGUI_GLFW_BACKEND}
  ${IMGUI_GL3_BACKEND}
  ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp
)
set(MESHOPT_SOURCES
  ${meshoptimizer_SOURCE_DIR}/src/allocator.cpp
  ${meshoptimizer_SOURCE_DIR}/src/vcacheoptimizer.cpp
  ${meshoptimizer_SOURCE_DIR}/src/simplifier.cpp
  ${meshoptimizer_SOURCE_DIR}/src/vfetchoptimizer.cpp
  ${meshoptimizer_SOURCE_DIR}/src/indexgenerator.cpp
)

# Version info (Windows only — .rc is an MSVC resource script). The exe carries no icon of its own.
if(WIN32)
  list(APPEND ENGINE_SOURCES ${CMAKE_BINARY_DIR}/generated/TartarusVersion.rc)
  # UTF-8 active code page + long-path awareness (#139 / #149) — see the file's comment.
  list(APPEND ENGINE_SOURCES ${CMAKE_SOURCE_DIR}/src/TartarusEngine.manifest)
endif()

set(TRACY_SOURCES "")
if(TARTARUS_PROFILE)
  set(TRACY_SOURCES ${tracy_SOURCE_DIR}/public/TracyClient.cpp)
endif()

add_executable(TartarusEngine ${ENGINE_SOURCES} ${IMGUI_SOURCES} ${MESHOPT_SOURCES} ${TRACY_SOURCES}
  $<TARGET_OBJECTS:tartarus_imgui_core>)

# Reloadable editor tools intentionally use a narrow host callback table rather than sharing
# EditorLayer's ImGui/undo/scene lifetime across a DLL boundary. That lets a tool panel reload
# live without invalidating an open scene or an active ImGui frame.
#
# The module draws real ImGui panels (the Console, as of the first migrated panel), so it links
# its own copy of ImGui's core (tartarus_imgui_core) and is handed the host's ImGuiContext + allocator pair at
# Draw() time — ImGui's documented multi-module setup, where all shared state stays in that one
# host-owned context. Backends (glfw/opengl3) are deliberately NOT built here: the host alone
# drives platform/renderer. Core/Log.cpp is likewise NOT built here — a second copy would give the
# DLL its own private, permanently-empty log; it reads the host's through the callback table.
add_library(TartarusEditor SHARED
  ${TARTARUS_EDITOR_MODULE_SOURCES}
  $<TARGET_OBJECTS:tartarus_imgui_core>
)
target_include_directories(TartarusEditor PRIVATE
  ${CMAKE_SOURCE_DIR}/src/Editor
  ${CMAKE_SOURCE_DIR}/extern   # IconsFontAwesome6.h
  ${imgui_SOURCE_DIR}
)
# The module's own sources see ImGui configured as tartarus_imgui_core is.
target_compile_definitions(TartarusEditor PRIVATE IMGUI_DEFINE_MATH_OPERATORS IMGUI_ENABLE_TEST_ENGINE)
target_compile_options(TartarusEditor PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /MP>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra>
)
tartarus_enable_release_debug_info(TartarusEditor)

# A normal TartarusEngine build also produces its current editor module next to the exe.
add_dependencies(TartarusEngine TartarusEditor)

# The actual DLL filename the host watches for (rather than a hardcoded "TartarusEditor.dll"):
# No CMAKE_DEBUG_POSTFIX is set in this project, so today the names are the same in every
# config. If a postfix is ever added (globally or per target), it would apply to this
# library target in Debug builds and a hardcoded name would silently stop matching.
# $<TARGET_FILE_NAME:...> always resolves to whatever the linker actually produced for the
# active config.
target_compile_definitions(TartarusEngine PRIVATE
  TARTARUS_EDITOR_MODULE_FILENAME="$<TARGET_FILE_NAME:TartarusEditor>"
  # Rebuild & Restart rebuilds the reloadable editor module in place (EditorModuleBuild.cpp). A packaged
  # player has no source tree here and simply reports the rebuild as unavailable.
  TARTARUS_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  TARTARUS_BINARY_DIR="${CMAKE_BINARY_DIR}"
  TARTARUS_CMAKE_COMMAND="${CMAKE_COMMAND}"
  # Shown in the viewport status bar so the running build (Debug vs an optimized config) is
  # obvious at a glance — Debug is ~2x the frame time.
  TARTARUS_BUILD_CONFIG="$<CONFIG>"
)

# A console-subsystem build makes Windows open a terminal window alongside the editor, which
# looks like a launch error to anyone who didn't expect it. Release builds use the GUI
# subsystem so only the editor appears; Debug keeps the console, where seeing stdout/stderr
# immediately is worth more than the cosmetics.
#
# /ENTRY:mainCRTStartup is required alongside it: the GUI subsystem makes MSVC look for
# WinMain, and the engine has an ordinary main(). Log output still reaches the editor's own
# Console panel either way, and shell redirection to a file keeps working in both.
if(WIN32)
  set_target_properties(TartarusEngine PROPERTIES
    WIN32_EXECUTABLE $<NOT:$<CONFIG:Debug>>)
  target_link_options(TartarusEngine PRIVATE
    $<$<NOT:$<CONFIG:Debug>>:/ENTRY:mainCRTStartup>)
endif()

target_include_directories(TartarusEngine PRIVATE
  ${CMAKE_BINARY_DIR}/generated   # TartarusVersion.h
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
  ${CMAKE_SOURCE_DIR}/src/Editor
  ${CMAKE_SOURCE_DIR}/src/Assets
  ${CMAKE_SOURCE_DIR}/src/Animation
  ${CMAKE_SOURCE_DIR}/extern/glloader
  ${CMAKE_SOURCE_DIR}/extern
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
  ${imguizmo_SOURCE_DIR}/src
  ${meshoptimizer_SOURCE_DIR}/src
  ${enkits_SOURCE_DIR}/src
)

target_link_libraries(TartarusEngine PRIVATE glfw glm::glm assimp EnTT::EnTT physx)

# Tracy (cmake/Dependencies.cmake). Every module that includes Profiler.h must see the same TRACY_* defines; the
# core DLL copies these, and the DLL block below adds TRACY_EXPORTS / TRACY_IMPORTS.
if(TARTARUS_PROFILE)
  target_include_directories(TartarusEngine PRIVATE ${tracy_SOURCE_DIR}/public)
  # TRACY_NO_CALLSTACK: Tracy's callstack support calls SymInitialize at startup, and DbgHelp allows one per process -
  # the engine's own (Core/DbgSymbols.cpp, Console stack traces) then fails. Sampling needs callstacks too.
  target_compile_definitions(TartarusEngine PRIVATE TRACY_ENABLE TRACY_ON_DEMAND TRACY_ONLY_LOCALHOST TRACY_NO_BROADCAST
    TRACY_NO_CALLSTACK TRACY_NO_SAMPLING)
  if(WIN32)
    target_link_libraries(TartarusEngine PRIVATE ws2_32)
  endif()
endif()

if(WIN32)
  target_link_libraries(TartarusEngine PRIVATE opengl32 comdlg32 dwmapi winmm Dbghelp ole32 shell32 uuid)
endif()

# PhysX Visual Debugger hookup (#185) — Debug builds only. Lets PR 2-3's colliders / character
# capsule be inspected live in PVD; a no-op when no PVD instance is listening.
target_compile_definitions(TartarusEngine PRIVATE $<$<CONFIG:Debug>:TARTARUS_PHYSX_PVD>)

# Linking an INTERFACE lib does NOT inherit its add_dependencies(), so state the build-order
# dependency on the ExternalProject directly: the staged .libs must exist before the engine links.
add_dependencies(TartarusEngine physx_external)

target_compile_definitions(TartarusEngine PRIVATE GLM_ENABLE_EXPERIMENTAL GLFW_INCLUDE_NONE IMGUI_DEFINE_MATH_OPERATORS)
# --editor-tests: ImGui's test-engine item hooks (id, rect, label per widget) in the host executable
# only. They cost one bool test per item while no test runs (ImGuiContext::TestEngineHookItems).
target_compile_definitions(TartarusEngine PRIVATE IMGUI_ENABLE_TEST_ENGINE)

# Warning flags (#180) — the build previously set none, so it ran at MSVC's default /W1 and hid
# most latent problems (unused results, signed/unsigned mismatch, uninitialized reads, shadowed
# variables, truncating conversions). /MP is unrelated to warnings but cheap to add here too —
# parallel compilation noticeably cuts build times.
# #173 - warnings are errors (MSVC /WX) for all three engine targets: the tree builds clean at /W4.
# /bigobj: main.cpp's unoptimized Debug object outgrows the default COFF section limit (C1128).
target_compile_options(TartarusEngine PRIVATE
  $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX /MP /bigobj>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra>
)
tartarus_enable_release_debug_info(TartarusEngine)

# Vendored sources compiled directly into this target (ImGui, ImGuizmo, ImViewGuizmo, stb_image,
# meshoptimizer) are third-party code we don't own and aren't the "fallout" #180 means to fix — dial
# them back to the default warning level rather than flooding the build with warnings in code we
# can't reasonably change.
set(TARTARUS_VENDORED_SOURCES
  ${IMGUI_SOURCES}
  ${MESHOPT_SOURCES}
  ${ENKITS_SOURCES}
  ${TRACY_SOURCES}
  ${CMAKE_SOURCE_DIR}/extern/stb_image_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/stb_dxt_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/miniaudio_impl.cpp
  ${CMAKE_SOURCE_DIR}/extern/ImViewGuizmo_impl.cpp
)
set_source_files_properties(${TARTARUS_VENDORED_SOURCES} PROPERTIES
  COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/W1>$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>"
)

# --- TartarusCore.dll (the engine core as its own module, a step toward hot reload) ---------
# The engine core builds as its own DLL, which the exe and TartarusEditor.dll link: the modules below
# Game in tools/check_layering.py (Core, Assets, Animation, Renderer, Scene, Physics, Audio, SceneRender), and the vendored code (glloader, stb,
# miniaudio, meshoptimizer, ImGui with its backends, ImGuizmo). ImViewGuizmo stays in the exe: its header keeps its state in an inline function's static
# (GetContext), so the exe's inline calls and a core copy of the rest would each see their own. That leaves one copy of every global those layers share (ImGui's context, the
# GL function pointers, the material wind) and is the base the reloadable editor DLL sits on.
#
# Functions are exported wholesale (WINDOWS_EXPORT_ALL_SYMBOLS). Exported DATA needs
# TARTARUS_CORE_API (src/Core/CoreApi.h) or IMGUI_API on its declaration, and core state must not
# live in a header-inline static (each module would get its own copy): define it in a core .cpp.
if(TARTARUS_CORE_DLL)
  get_target_property(_exe_sources TartarusEngine SOURCES)
  set(_core_sources "")
  foreach(_s IN LISTS _exe_sources)
    if(_s MATCHES "/src/(Core|Assets|Animation|Renderer|Scene|SceneRender|Physics|Audio)/"
       OR _s MATCHES "/extern/glloader/"
       OR _s MATCHES "/extern/(stb_image_impl|stb_dxt_impl|miniaudio_impl)[.]cpp$"
       OR _s MATCHES "/enkits-src/"                     # one job system for every module
       OR _s MATCHES "/public/TracyClient[.]cpp$")     # one Tracy instance for every module
      list(APPEND _core_sources ${_s})
    endif()
  endforeach()
  list(APPEND _core_sources ${IMGUI_SOURCES} ${MESHOPT_SOURCES})
  list(REMOVE_ITEM _exe_sources ${_core_sources} "$<TARGET_OBJECTS:tartarus_imgui_core>")
  set_property(TARGET TartarusEngine PROPERTY SOURCES ${_exe_sources})

  # ImGui's core compiles in the core DLL itself rather than through tartarus_imgui_core, whose objects the DLL had to
  # wait for before compiling anything (2-18 s at the start of every clean build). Same defines (the core's own:
  # IMGUI_ENABLE_TEST_ENGINE, the dllexport IMGUI_API) and warning level; nothing else uses tartarus_imgui_core here.
  add_library(TartarusCore SHARED ${_core_sources} ${IMGUI_CORE_SOURCES})
  set_source_files_properties(${IMGUI_CORE_SOURCES} PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/W1>$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>"
    SKIP_PRECOMPILE_HEADERS ON)
  set_target_properties(tartarus_imgui_core PROPERTIES EXCLUDE_FROM_ALL ON)
  set_target_properties(TartarusCore PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
  # The core compiles exactly as these files did inside the exe: same include paths, defines, flags.
  foreach(_p INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(_v TartarusEngine ${_p})
    if(_v)
      set_property(TARGET TartarusCore PROPERTY ${_p} "${_v}")
    endif()
  endforeach()
  target_link_libraries(TartarusCore PRIVATE glfw glm::glm assimp EnTT::EnTT physx)
  if(WIN32)
    target_link_libraries(TartarusCore PRIVATE opengl32 comdlg32 dwmapi winmm Dbghelp ole32 shell32 uuid)
  endif()
  add_dependencies(TartarusCore physx_external)
  tartarus_enable_release_debug_info(TartarusCore)

  # ImGui's API (its functions and GImGui) is exported by the core and imported by the exe and the
  # editor module, which call the core's ImGui instead of linking their own.
  set(_imgui_export "IMGUI_API=__declspec(dllexport)")
  set(_imgui_import "IMGUI_API=__declspec(dllimport)")
  target_compile_definitions(tartarus_imgui_core PRIVATE ${_imgui_export})
  target_compile_definitions(TartarusCore PRIVATE TARTARUS_CORE_BUILD ${_imgui_export})
  target_compile_definitions(TartarusEngine PRIVATE ${_imgui_import})
  get_target_property(_editor_sources TartarusEditor SOURCES)
  list(REMOVE_ITEM _editor_sources "$<TARGET_OBJECTS:tartarus_imgui_core>")
  set_property(TARGET TartarusEditor PROPERTY SOURCES ${_editor_sources})
  target_compile_definitions(TartarusEditor PRIVATE ${_imgui_import})
  target_link_libraries(TartarusEditor PRIVATE TartarusCore)
  foreach(_t TartarusCore TartarusEngine TartarusEditor)
    target_compile_definitions(${_t} PRIVATE TARTARUS_CORE_DLL_ON)
  endforeach()
  if(TARTARUS_PROFILE)
    # TRACY_API: exported by the core, imported by the exe. The editor module is built without TRACY_ENABLE, so its
    # PROFILE_SCOPEs compile to the engine's own timers only.
    target_compile_definitions(TartarusCore PRIVATE TRACY_EXPORTS)
    target_compile_definitions(TartarusEngine PRIVATE TRACY_IMPORTS)
    if(WIN32)
      target_link_libraries(TartarusCore PRIVATE ws2_32)
    endif()
  endif()
  target_link_libraries(TartarusEngine PRIVATE TartarusCore)

  # glfw3.dll next to the exe (TartarusCore.dll is already built there).
  add_custom_command(TARGET TartarusEngine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:glfw>" "$<TARGET_FILE_DIR:TartarusEngine>"
    VERBATIM)
  install(FILES $<TARGET_FILE:TartarusCore> $<TARGET_FILE:glfw> DESTINATION ".")
endif()

# Engine-owned content staged next to the exe (POST_BUILD) and shipped in the package (install),
# from ONE list so the two can't drift. The layout is what EnginePaths resolves against at runtime.
# Each entry: "<source, relative to the repo>|<destination folder>[|<new file name>]". A source
# folder copies its contents.
#   - fonts: Font Awesome Free (icons), Inter (UI text, #48), JetBrains Mono (Console, numbers); SIL OFL 1.1
#   - shaders: read by ShaderLibrary from assets/shaders
#   - test-scenes: engine-owned smoke scenes for --smoke-test (audit TEST-101), independent of project/
set(TARTARUS_STAGED_ASSETS
  "extern/fonts/fa-solid-900.ttf|assets/fonts"
  "extern/fonts/InterVariable.ttf|assets/fonts"
  "extern/fonts/JetBrainsMono-Regular.ttf|assets/fonts"
  "src/Renderer/shaders|assets/shaders"
  "tests/smoke-scenes|assets/test-scenes"
)
# One staged entry: its source (relative to the repo), destination folder and file name (the source's own unless
# the entry renames it). Shared by the POST_BUILD copy and the install rules so the two read entries the same way.
function(tartarus_staged_entry entry out_src out_dst out_name)
  string(REPLACE "|" ";" _parts "${entry}")
  list(GET _parts 0 _src)
  list(GET _parts 1 _dst)
  get_filename_component(_name "${_src}" NAME)
  list(LENGTH _parts _n)
  if(_n GREATER 2)
    list(GET _parts 2 _name)
  endif()
  set(${out_src} "${_src}" PARENT_SCOPE)
  set(${out_dst} "${_dst}" PARENT_SCOPE)
  set(${out_name} "${_name}" PARENT_SCOPE)
endfunction()

set(_stage_commands "")
foreach(_entry IN LISTS TARTARUS_STAGED_ASSETS)
  tartarus_staged_entry("${_entry}" _src _dst _name)
  set(_dst_dir "$<TARGET_FILE_DIR:TartarusEngine>/${_dst}")
  if(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/${_src}")
    # Cleared first: copy_directory only adds, so a file deleted from the source stayed staged (the 12 smoke scenes
    # #1346 removed kept running locally while CI, from a clean tree, ran without them).
    list(APPEND _stage_commands COMMAND ${CMAKE_COMMAND} -E rm -rf "${_dst_dir}")
    list(APPEND _stage_commands COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/${_src}" "${_dst_dir}")
  else()
    list(APPEND _stage_commands
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst_dir}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/${_src}" "${_dst_dir}/${_name}")
  endif()
endforeach()
add_custom_command(TARGET TartarusEngine POST_BUILD ${_stage_commands} VERBATIM)

# PhysX runtime DLLs (#185) — copied next to the exe like the fonts above. The set for the
# CPU-only, non-GPU build is just these three (PhysX.dll load-time-depends on PhysXCommon +
# PhysXFoundation; Cooking / Gpu aren't built). Pulled from the staged Debug/ or Release/
# folder to match the config being built.
foreach(_pxdll ${_physx_runtime_dlls})
  add_custom_command(TARGET TartarusEngine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${PHYSX_STAGE}/${_physx_stage_for_config}/${_pxdll}.dll"
      "$<TARGET_FILE_DIR:TartarusEngine>/${_pxdll}.dll"
    VERBATIM
  )
endforeach()

# Precompiled header (src/Pch.h: the standard library, GLM, EnTT), one per engine target. Vendored sources and
# ModelCache.cpp (its own TARTARUS_MODEL_COOK_CODE define) compile without it.
option(TARTARUS_PCH "Precompile the standard library, GLM and EnTT for each engine target" ON)
function(tartarus_use_pch target)
  if(TARTARUS_PCH)
    target_precompile_headers(${target} PRIVATE ${CMAKE_SOURCE_DIR}/src/Pch.h)
  endif()
endfunction()
set_source_files_properties(${TARTARUS_VENDORED_SOURCES} ${CMAKE_SOURCE_DIR}/src/Renderer/ModelCache.cpp
  PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# The exe's C++ sources compile in an OBJECT library that depends on nothing of the engine's own, so they build while
# TartarusCore.dll does and only the exe's link waits for the core. As one exe target, MSBuild compiled none of them
# until the core had compiled and linked: a clean editor build was the core's time plus the exe's, back to back.
if(TARTARUS_CORE_DLL)
  get_target_property(_exe_all TartarusEngine SOURCES)
  set(_exe_cxx "")
  set(_exe_rest "")
  foreach(_s IN LISTS _exe_all)
    if(_s MATCHES "[.]cpp$")
      list(APPEND _exe_cxx ${_s})
    else()
      list(APPEND _exe_rest ${_s}) # the version resource and the manifest
    endif()
  endforeach()
  # The slowest sources (30-45 s each in a Release build, measured with /Bt+) go first: MSBuild compiles in list order,
  # and one of these started last was the build's tail (EditorUiTests.cpp: 40 s alone at the end). Only an ordering
  # hint: a file missing from here or no longer slow just compiles in its usual place.
  set(_exe_slow_first
    Tools/AnimBake.cpp Editor/EditorLayer_Inspector.cpp Tests/EditorUiTests.cpp Editor/EditorLayer_AssetBrowser.cpp
    Editor/EditorLayer_Hierarchy.cpp Editor/EditorLayer_Scene.cpp Editor/EditorLayer.cpp Editor/EditorLayer_Gizmos.cpp
    Host/Application.cpp Game/ComponentRegistryScene.cpp Editor/RestartState.cpp Editor/EditorLayer_AssetLibraryPanel.cpp
    Game/SceneAssetLibraryJson.cpp Game/Audio/GameAudio.cpp Editor/EditorLayer_PrefabMode.cpp
    Game/ComponentRegistryGameplay.cpp Game/PlayerBody.cpp)
  set(_exe_first "")
  foreach(_f IN LISTS _exe_slow_first)
    set(_abs ${CMAKE_SOURCE_DIR}/src/${_f})
    if(_abs IN_LIST _exe_cxx)
      list(REMOVE_ITEM _exe_cxx ${_abs})
      list(APPEND _exe_first ${_abs})
    endif()
  endforeach()
  add_library(TartarusEngineObjs OBJECT ${_exe_first} ${_exe_cxx})
  foreach(_p INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(_v TartarusEngine ${_p})
    if(_v)
      set_property(TARGET TartarusEngineObjs PROPERTY ${_p} "${_v}")
    endif()
  endforeach()
  # The usage requirements (include paths, defines) of what the exe links, minus TartarusCore: its headers are on the
  # include path already, and depending on it would put the wait back.
  target_link_libraries(TartarusEngineObjs PRIVATE glfw glm::glm assimp EnTT::EnTT physx)
  add_dependencies(TartarusEngineObjs physx_external)
  set_property(TARGET TartarusEngine PROPERTY SOURCES ${_exe_rest} $<TARGET_OBJECTS:TartarusEngineObjs>)
  tartarus_use_pch(TartarusEngineObjs)
else()
  tartarus_use_pch(TartarusEngine)
endif()
if(TARGET TartarusCore)
  tartarus_use_pch(TartarusCore)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/PlayerTarget.cmake)

# --- Install + package (#173 suggestion 4) -----------------------------------------------
# Produces a self-contained ZIP: unzip anywhere, run TartarusEngine.exe. The layout matches
# what the POST_BUILD steps above stage next to the exe, because that is the layout the engine
# resolves against at runtime (EnginePaths walks out from the executable, ProjectPaths looks for
# a "project" folder beside it).
#
#   cmake --build build --config Release --target package
#   cpack --config build/CPackConfig.cmake -C Release      # equivalent
#
# Deliberately NOT "install the whole build/<config> directory". That directory picks things up
# that must not ship: import libraries, imgui.ini, crash dumps, and - on CI - Mesa's software
# opengl32.dll, which would silently force every user onto llvmpipe. Everything below is
# enumerated instead, and the CI package check diffs the staged assets tree against the packaged
# one so a new POST_BUILD asset directory cannot be forgotten here without failing the build.

# Executable and the hot-reloadable editor module. $<TARGET_FILE:...> is the .dll for a SHARED
# library on Windows, which skips the .lib/.exp import pair an end user has no use for.
install(TARGETS TartarusEngine RUNTIME DESTINATION ".")
if(TARGET TartarusGame)
  install(TARGETS TartarusGame RUNTIME DESTINATION ".") # the standalone player (cmake/PlayerTarget.cmake)
endif()
install(FILES
  $<TARGET_FILE:TartarusEditor>
  DESTINATION "."
)

# PhysX runtime, from the same staged per-config folder the POST_BUILD copy uses.
foreach(_pxdll ${_physx_runtime_dlls})
  install(FILES "${PHYSX_STAGE}/${_physx_stage_for_config}/${_pxdll}.dll" DESTINATION ".")
endforeach()

# Engine-owned content (TARTARUS_STAGED_ASSETS above), from the source tree rather than the
# build tree so `cpack` does not depend on which config was staged last.
foreach(_entry IN LISTS TARTARUS_STAGED_ASSETS)
  tartarus_staged_entry("${_entry}" _src _dst _name)
  if(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/${_src}")
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/${_src}/" DESTINATION "${_dst}")
  else()
    install(FILES "${CMAKE_SOURCE_DIR}/${_src}" DESTINATION "${_dst}" RENAME "${_name}")
  endif()
endforeach()

# The sample project, as an ALLOW-LIST of directories rather than "project/ minus exclusions".
#
# That choice is load-bearing. project/assets/sky/ (Poly Haven HDRIs) is gitignored and absent
# on CI, but it DOES exist in a developer's working tree; and third-party packs were never part
# of the sample (their licences don't allow redistributing such files). An exclude-list that someone
# later edits wrongly ships them; an allow-list
# that someone later forgets to extend merely omits a folder from the sample. Wrong in the safe
# direction.
#
# Library/ and screenshots/ are per-user output, not content.
#
# The allowed folders also hold third-party files a developer fetched from the shared Drive
# (project/external_assets.csv lists them): the recorded sounds under assets/Audio/<category>/,
# the Apartment's baked textures and the prop packs' meshes and textures under assets/Props/.
# Absent on CI, present locally - so they are excluded here too. What remains is what git
# tracks (the Apartment meshes, the prop materials and .meta sidecars, ...).
# audio/ is the sound data (sound events, mix, reverb): text only, its recordings live under assets/Sound/.
foreach(_projdir scenes audio assets/Audio assets/Environments assets/Props assets/Materials assets/Test)
  if(EXISTS "${CMAKE_SOURCE_DIR}/project/${_projdir}")
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/project/${_projdir}/"
            DESTINATION "project/${_projdir}"
            PATTERN "*.recovery.json" EXCLUDE
            PATTERN "*.json.bak"      EXCLUDE
            PATTERN "*.log"           EXCLUDE
            REGEX "/assets/Audio/[^/]+/.*\\.wav$" EXCLUDE
            REGEX "/assets/Environments/Apartment/Textures/.*\\.png$" EXCLUDE
            REGEX "/assets/Props/.*\\.(png|fbx)$" EXCLUDE)
  endif()
endforeach()

# Licences and the first-run notes (which explain the two asset sets the ZIP cannot carry).
configure_file(
  "${CMAKE_SOURCE_DIR}/packaging/README-FIRST-RUN.txt.in"
  "${CMAKE_BINARY_DIR}/generated/README-FIRST-RUN.txt"
  @ONLY
)
install(FILES
  "${CMAKE_SOURCE_DIR}/LICENSE"
  "${CMAKE_SOURCE_DIR}/THIRD-PARTY-NOTICES.md"
  "${CMAKE_BINARY_DIR}/generated/README-FIRST-RUN.txt"
  DESTINATION "."
)

set(CPACK_GENERATOR "ZIP")
set(CPACK_PACKAGE_NAME "TartarusEngine")
set(CPACK_PACKAGE_VENDOR "Jacob Camberos")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Tartarus Engine - a hand-rolled C++17 / OpenGL 4.6 game engine and editor")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
# Unzips to a single TartarusEngine-<version>-win64/ folder rather than spraying the contents
# into whatever directory the user extracted into.
set(CPACK_PACKAGE_FILE_NAME "TartarusEngine-${PROJECT_VERSION}-win64")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "TartarusEngine-${PROJECT_VERSION}-win64")
# Left OFF deliberately. Scoping the package to a "runtime" component does keep a dependency's
# own install rules out, but archive generators drop the top-level wrapper folder when component
# install is on - the ZIP then sprays its contents over whatever directory someone extracted
# into, and CPACK_INCLUDE_TOPLEVEL_DIRECTORY does not put it back. Dependencies are kept from
# installing at the source instead (see EnTT above), and CI asserts the package's top-level
# entries are exactly the expected set, so a new dependency that leaks fails the build.
set(CPACK_ARCHIVE_COMPONENT_INSTALL OFF)
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package")
# CPack otherwise sweeps in the FetchContent source trees (assimp's test data alone is larger
# than everything the engine actually ships).
set(CPACK_SOURCE_IGNORE_FILES "/\\.git/;/build/;/_deps/")
include(CPack)

