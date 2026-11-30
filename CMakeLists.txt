cmake_minimum_required(VERSION 3.20)
project(Project6RHI VERSION 0.1.0 LANGUAGES CXX)

find_package(Threads REQUIRED)
add_library(project6_descriptors STATIC src/descriptor_writes.cpp src/descriptor_allocator.cpp)
target_include_directories(project6_descriptors PUBLIC include)
target_compile_features(project6_descriptors PUBLIC cxx_std_20)
target_link_libraries(project6_descriptors PRIVATE Threads::Threads)

add_library(project6_pipeline_cache STATIC src/pipeline_cache.cpp)
target_include_directories(project6_pipeline_cache PUBLIC include)
target_compile_features(project6_pipeline_cache PUBLIC cxx_std_20)

add_library(project6_constants STATIC src/constant_ring.cpp)
target_include_directories(project6_constants PUBLIC include)
target_compile_features(project6_constants PUBLIC cxx_std_20)

add_library(project6_linear_texture STATIC src/linear_texture.cpp)
target_include_directories(project6_linear_texture PUBLIC include)
target_compile_features(project6_linear_texture PUBLIC cxx_std_20)

add_library(project6_pe_imports STATIC src/pe_imports.cpp)
target_include_directories(project6_pe_imports PUBLIC include)
target_compile_features(project6_pe_imports PUBLIC cxx_std_20)

add_executable(p6_pe_import_inventory tools/pe_import_inventory.cpp)
target_link_libraries(p6_pe_import_inventory PRIVATE project6_pe_imports)
if(WIN32)
    target_sources(p6_pe_import_inventory PRIVATE tools/windows_import_census.cpp)
    target_compile_definitions(p6_pe_import_inventory PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

add_library(project6_shader_container STATIC src/shader_container.cpp src/priv_root_signature.cpp)
target_include_directories(project6_shader_container PUBLIC include)
target_compile_features(project6_shader_container PUBLIC cxx_std_20)

add_library(project6_xbox_texture_layout STATIC src/xbox_texture_layout.cpp)
target_include_directories(project6_xbox_texture_layout PUBLIC include)
target_compile_features(project6_xbox_texture_layout PUBLIC cxx_std_20)

add_executable(p6_shader_inventory tools/shader_inventory.cpp)
target_link_libraries(p6_shader_inventory PRIVATE project6_shader_container)

add_library(project6_vram STATIC src/vram_manager.cpp)
target_include_directories(project6_vram PUBLIC include)
target_compile_features(project6_vram PUBLIC cxx_std_20)
target_link_libraries(project6_vram PRIVATE Threads::Threads)

include(CTest)
if(BUILD_TESTING)
    add_executable(rhi_descriptor_test tests/descriptor_writes.cpp)
    target_link_libraries(rhi_descriptor_test PRIVATE project6_descriptors)
    add_test(NAME rhi.descriptor_writes COMMAND rhi_descriptor_test)

    add_executable(rhi_descriptor_allocator_test tests/descriptor_allocator.cpp)
    target_link_libraries(rhi_descriptor_allocator_test PRIVATE project6_descriptors)
    add_test(NAME rhi.descriptor_allocator COMMAND rhi_descriptor_allocator_test)

    add_executable(rhi_pipeline_cache_test tests/pipeline_cache.cpp)
    target_link_libraries(rhi_pipeline_cache_test PRIVATE project6_pipeline_cache)
    add_test(NAME rhi.pipeline_cache COMMAND rhi_pipeline_cache_test)

    add_executable(rhi_constant_ring_test tests/constant_ring.cpp)
    target_link_libraries(rhi_constant_ring_test PRIVATE project6_constants)
    add_test(NAME rhi.constant_ring COMMAND rhi_constant_ring_test)

    add_executable(p6_pe_import_test tests/pe_imports.cpp)
    target_link_libraries(p6_pe_import_test PRIVATE project6_pe_imports)
    add_test(NAME rhi.pe_imports COMMAND p6_pe_import_test)

    add_executable(p6_shader_container_test tests/shader_container.cpp)
    target_link_libraries(p6_shader_container_test PRIVATE project6_shader_container)
    add_test(NAME rhi.shader_container COMMAND p6_shader_container_test)

    add_executable(p6_priv_root_signature_test tests/priv_root_signature.cpp)
    target_link_libraries(p6_priv_root_signature_test PRIVATE project6_shader_container)
    add_test(NAME rhi.priv_root_signature COMMAND p6_priv_root_signature_test)

    add_executable(rhi_linear_texture_test tests/linear_texture.cpp)
    target_link_libraries(rhi_linear_texture_test PRIVATE project6_linear_texture)
    add_test(NAME rhi.linear_texture COMMAND rhi_linear_texture_test)

    add_executable(p6_xbox_texture_layout_test tests/xbox_texture_layout.cpp)
    target_link_libraries(p6_xbox_texture_layout_test PRIVATE project6_xbox_texture_layout)
    add_test(NAME rhi.xbox_texture_layout COMMAND p6_xbox_texture_layout_test)
endif()

if(WIN32)
    enable_language(ASM_MASM)

    add_library(project6_native_shader_lowering STATIC src/native_shader_lowering.cpp)
    target_include_directories(project6_native_shader_lowering PUBLIC include)
    target_compile_features(project6_native_shader_lowering PUBLIC cxx_std_20)
    target_compile_definitions(project6_native_shader_lowering PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(project6_native_shader_lowering PRIVATE bcrypt)
    target_link_libraries(p6_shader_inventory PRIVATE project6_native_shader_lowering)

    add_library(project6_rhi STATIC src/d3d12_device.cpp src/d3d12_descriptor_slots.cpp
                                    src/d3d12_descriptor_pool.cpp src/d3d12_priv_root_signature.cpp
                                    src/d3d12_root_signature.cpp src/memory_contracts.cpp
                                    src/texture_replay.cpp)
    target_include_directories(project6_rhi PUBLIC include)
    target_compile_features(project6_rhi PUBLIC cxx_std_20)
    target_compile_definitions(project6_rhi PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(project6_rhi PUBLIC project6_descriptors project6_linear_texture project6_vram
                          project6_pipeline_cache
                          PRIVATE project6_constants project6_shader_container d3d12 dxgi d3dcompiler user32 psapi)

    add_library(project6_scarlett_abi STATIC src/scarlett_rhi_adapter.cpp)
    target_include_directories(project6_scarlett_abi PUBLIC include)
    target_compile_features(project6_scarlett_abi PUBLIC cxx_std_20)
    target_link_libraries(project6_scarlett_abi PUBLIC project6_rhi project6_xbox_texture_layout
                          project6_shader_container)

    add_library(project6_rage_runtime SHARED src/rage_runtime.cpp)
    target_include_directories(project6_rage_runtime PUBLIC include)
    target_compile_features(project6_rage_runtime PUBLIC cxx_std_20)
    target_compile_definitions(project6_rage_runtime PRIVATE
        PROJECT6_RAGE_RUNTIME_EXPORTS WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(project6_rage_runtime PRIVATE bcrypt)

    add_library(project6_rage_buffer_routing STATIC src/rage_buffer_routing.cpp
                                               src/renderer_trace_recorder.cpp
                                               src/native_submission_trace.cpp)
    target_include_directories(project6_rage_buffer_routing PUBLIC include)
    target_compile_features(project6_rage_buffer_routing PUBLIC cxx_std_20)
    target_link_libraries(project6_rage_buffer_routing PUBLIC project6_rage_runtime project6_scarlett_abi)

    add_library(project6_cooperative_host_core STATIC src/cooperative_host.cpp)
    target_include_directories(project6_cooperative_host_core PUBLIC include)
    target_compile_features(project6_cooperative_host_core PUBLIC cxx_std_20)
    target_link_libraries(project6_cooperative_host_core PUBLIC project6_rage_buffer_routing)

    add_library(project6_cooperative_host SHARED src/cooperative_hooks.cpp cooperative_hooks.asm)
    target_include_directories(project6_cooperative_host PUBLIC include)
    target_compile_features(project6_cooperative_host PUBLIC cxx_std_20)

    add_library(project6_xcl_bridge SHARED src/xcl_native_bridge.cpp)
    target_include_directories(project6_xcl_bridge PUBLIC include)
    target_compile_features(project6_xcl_bridge PUBLIC cxx_std_20)
    target_compile_definitions(project6_xcl_bridge PRIVATE
        PROJECT6_XCL_BRIDGE_EXPORTS WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(project6_xcl_bridge PUBLIC project6_rage_buffer_routing PRIVATE d3d12 dxgi)
    target_compile_definitions(project6_cooperative_host PRIVATE
        PROJECT6_COOPERATIVE_HOST_EXPORTS WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(project6_cooperative_host PRIVATE project6_cooperative_host_core
                          project6_rage_buffer_routing d3d12 dxgi)

    add_executable(p6_cooperative_host_test tests/cooperative_host.cpp)
    target_compile_definitions(p6_cooperative_host_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(p6_cooperative_host_test PRIVATE project6_cooperative_host_core)
    add_test(NAME rhi.cooperative.one_buffer_native_bind COMMAND p6_cooperative_host_test
             ${CMAKE_CURRENT_BINARY_DIR}/renderer-trace-cooperative.jsonl)
    add_test(NAME rhi.cooperative.reject_foreign_device COMMAND p6_cooperative_host_test
             ${CMAKE_CURRENT_BINARY_DIR}/cooperative-foreign.jsonl --validate --check-foreign)
    add_test(NAME rhi.cooperative.release_before_bind COMMAND p6_cooperative_host_test
             ${CMAKE_CURRENT_BINARY_DIR}/cooperative-early-release.jsonl --check-release-before-bind)
    add_test(NAME rhi.cooperative.bind_pending_copy COMMAND p6_cooperative_host_test
             ${CMAKE_CURRENT_BINARY_DIR}/cooperative-pending-copy.jsonl --validate --check-non-common)

    add_executable(p6_rage_probe tools/rage_probe.cpp)
    target_link_libraries(p6_rage_probe PRIVATE project6_rage_runtime)

    add_library(project6_windows_game_input STATIC src/windows_game_input.cpp)
    target_include_directories(project6_windows_game_input PUBLIC include)
    target_compile_features(project6_windows_game_input PUBLIC cxx_std_20)
    target_compile_definitions(project6_windows_game_input PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

    add_library(project6_windows_app_state STATIC src/windows_app_state.cpp)
    target_include_directories(project6_windows_app_state PUBLIC include)
    target_compile_features(project6_windows_app_state PUBLIC cxx_std_20)
    target_compile_definitions(project6_windows_app_state PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

    add_library(project6_windows_storage STATIC src/windows_storage.cpp)
    target_include_directories(project6_windows_storage PUBLIC include)
    target_compile_features(project6_windows_storage PUBLIC cxx_std_20)
    target_compile_definitions(project6_windows_storage PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    find_path(PROJECT6_DSTORAGE_INCLUDE_DIR NAMES dstorage.h)
    if(PROJECT6_DSTORAGE_INCLUDE_DIR)
        target_include_directories(project6_windows_storage SYSTEM PRIVATE "${PROJECT6_DSTORAGE_INCLUDE_DIR}")
        target_compile_definitions(project6_windows_storage PRIVATE PROJECT6_HAS_DSTORAGE_SDK)
    endif()

    add_executable(p6_windows_host tools/windows_host.cpp)
    target_compile_definitions(p6_windows_host PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(p6_windows_host PRIVATE project6_rage_runtime project6_pe_imports
                          project6_windows_game_input project6_windows_app_state project6_windows_storage)

    if(BUILD_TESTING)
        target_compile_definitions(project6_rhi PRIVATE PROJECT6_COPY_FAULT_TESTING)
        add_test(NAME host.windows_app_state COMMAND p6_windows_host --app-state-check)
        add_executable(p6_windows_storage_test tests/windows_storage.cpp)
        target_compile_definitions(p6_windows_storage_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(p6_windows_storage_test PRIVATE project6_windows_storage)
        add_test(NAME host.windows_storage COMMAND p6_windows_storage_test)
        add_executable(p6_windows_input_test tests/windows_game_input.cpp)
        target_link_libraries(p6_windows_input_test PRIVATE project6_windows_game_input)
        add_test(NAME host.windows_game_input COMMAND p6_windows_input_test)
        set_tests_properties(host.windows_game_input PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME host.preflight_rejects_unrelated_image COMMAND p6_windows_host --preflight
                 $<TARGET_FILE:p6_windows_input_test>)
        set_tests_properties(host.preflight_rejects_unrelated_image PROPERTIES WILL_FAIL TRUE)
        add_test(NAME host.import_census COMMAND p6_pe_import_inventory
                 $<TARGET_FILE:p6_windows_input_test> --census)
        add_executable(p6_native_pixel_lowering_test tests/native_pixel_lowering.cpp)
        target_link_libraries(p6_native_pixel_lowering_test PRIVATE project6_native_shader_lowering)
        add_test(NAME rhi.native_pixel_lowering COMMAND p6_native_pixel_lowering_test)

        add_executable(p6_d3d12_native_pixel_test tests/d3d12_native_pixel.cpp)
        target_link_libraries(p6_d3d12_native_pixel_test PRIVATE project6_rhi project6_shader_container
                              project6_native_shader_lowering d3d12 dxgi)

        add_test(NAME rhi.rage_runtime_rejects_unrelated_image COMMAND p6_rage_probe --self-test)

        add_executable(p6_rage_observation_test tests/rage_observation.cpp tests/rage_buffer_routing.cpp)
        target_compile_definitions(p6_rage_observation_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(p6_rage_observation_test PRIVATE project6_rage_buffer_routing)
        add_test(NAME rhi.rage_runtime_rejects_unregistered_host COMMAND p6_rage_observation_test)

        add_executable(p6_renderer_trace_recorder_test tests/renderer_trace_recorder.cpp)
        target_compile_definitions(p6_renderer_trace_recorder_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(p6_renderer_trace_recorder_test PRIVATE project6_rage_buffer_routing)
        add_test(NAME rhi.recorder.one_buffer_trace COMMAND p6_renderer_trace_recorder_test
                 ${CMAKE_CURRENT_BINARY_DIR}/renderer-trace-warp.jsonl)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            set_tests_properties(rhi.cooperative.one_buffer_native_bind PROPERTIES FIXTURES_SETUP cooperative_trace)
            add_test(NAME rhi.cooperative.validate_output COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/check_cooperative_recorder.py
                     ${CMAKE_CURRENT_BINARY_DIR}/renderer-trace-cooperative.jsonl)
            set_tests_properties(rhi.cooperative.validate_output PROPERTIES FIXTURES_REQUIRED cooperative_trace)
            set_tests_properties(rhi.recorder.one_buffer_trace PROPERTIES FIXTURES_SETUP warp_trace)
            add_test(NAME rhi.recorder.validate_output COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/check_warp_recorder.py
                     ${CMAKE_CURRENT_BINARY_DIR}/renderer-trace-warp.jsonl)
            set_tests_properties(rhi.recorder.validate_output PROPERTIES FIXTURES_REQUIRED warp_trace)
        endif()

        add_executable(p6_d3d12_priv_root_signature_test tests/d3d12_priv_root_signature.cpp)
        target_link_libraries(p6_d3d12_priv_root_signature_test PRIVATE project6_rhi d3d12)
        add_test(NAME rhi.d3d12.priv_root_signature COMMAND p6_d3d12_priv_root_signature_test)

        add_executable(rhi_root_signature_test tests/d3d12_root_signature.cpp)
        target_link_libraries(rhi_root_signature_test PRIVATE project6_rhi d3d12 dxgi)
        add_test(NAME rhi.warp.root_signature COMMAND rhi_root_signature_test)

        add_executable(rhi_descriptor_dispatch_test tests/d3d12_descriptor_dispatch.cpp)
        target_include_directories(rhi_descriptor_dispatch_test PRIVATE src)
        target_link_libraries(rhi_descriptor_dispatch_test PRIVATE project6_rhi d3d12 dxgi d3dcompiler)
        add_test(NAME rhi.warp.descriptor_dispatch COMMAND rhi_descriptor_dispatch_test)

        add_executable(rhi_transfer_test tests/transfer_roundtrip.cpp)
        target_link_libraries(rhi_transfer_test PRIVATE project6_rhi)
        add_test(NAME rhi.warp.transfer_roundtrip COMMAND rhi_transfer_test --warp)

        add_executable(rhi_texture_replay_test tests/texture_replay.cpp)
        target_link_libraries(rhi_texture_replay_test PRIVATE project6_rhi)
        add_test(NAME rhi.warp.texture_replay COMMAND rhi_texture_replay_test --warp)

        add_executable(rhi_presentation_test tests/presentation.cpp)
        target_link_libraries(rhi_presentation_test PRIVATE project6_rhi user32)
        add_test(NAME rhi.warp.presentation COMMAND rhi_presentation_test --hidden)

        add_executable(rhi_blit_stress tests/blit_stress.cpp)
        target_link_libraries(rhi_blit_stress PRIVATE project6_rhi)
        add_test(NAME rhi.warp.blit_stress COMMAND rhi_blit_stress --warp 3 4 --gpu-timing)

        add_executable(rhi_correctness_test tests/correctness.cpp)
        target_link_libraries(rhi_correctness_test PRIVATE project6_rhi project6_xbox_texture_layout)
        add_test(NAME rhi.warp.correctness COMMAND rhi_correctness_test --warp)

        add_executable(rhi_memory_manager_test tests/memory_manager.cpp)
        target_compile_definitions(rhi_memory_manager_test PRIVATE PROJECT6_COPY_FAULT_TESTING)
        target_compile_definitions(rhi_memory_manager_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(rhi_memory_manager_test PRIVATE project6_rhi)
        add_test(NAME rhi.warp.memory_manager COMMAND rhi_memory_manager_test --warp)
        add_test(NAME rhi.heap_allocator COMMAND rhi_memory_manager_test --allocator-only)

        add_executable(p6_scarlett_abi_test tests/scarlett_abi_adapter.cpp)
        target_link_libraries(p6_scarlett_abi_test PRIVATE project6_scarlett_abi)
        add_test(NAME rhi.warp.scarlett_abi_adapter COMMAND p6_scarlett_abi_test --warp)

        add_executable(rhi_native_device_test tests/native_device.cpp)
        target_link_libraries(rhi_native_device_test PRIVATE project6_rhi d3d12 dxgi)
        add_test(NAME rhi.native.adopt_device COMMAND rhi_native_device_test)

        add_executable(rhi_external_commands_test tests/external_command_list.cpp)
        target_link_libraries(rhi_external_commands_test PRIVATE project6_rhi d3d12 dxgi)
        add_test(NAME rhi.native.external_commands COMMAND rhi_external_commands_test)

        add_executable(p6_native_submission_trace_test tests/native_submission_trace.cpp)
        target_link_libraries(p6_native_submission_trace_test PRIVATE project6_rage_buffer_routing d3d12 dxgi)
        add_test(NAME rhi.native.submission_trace COMMAND p6_native_submission_trace_test
                 ${CMAKE_CURRENT_BINARY_DIR}/native-submission-trace.jsonl)
        if(Python3_Interpreter_FOUND)
            set_tests_properties(rhi.native.submission_trace PROPERTIES FIXTURES_SETUP native_submission_trace)
            add_test(NAME rhi.native.submission_trace.validate COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/check_native_submission.py
                     ${CMAKE_CURRENT_BINARY_DIR}/native-submission-trace.jsonl)
            set_tests_properties(rhi.native.submission_trace.validate
                                 PROPERTIES FIXTURES_REQUIRED native_submission_trace)
        endif()

        add_executable(p6_xcl_bridge_test tests/xcl_native_bridge.cpp)
        target_link_libraries(p6_xcl_bridge_test PRIVATE project6_xcl_bridge d3d12 dxgi)
        add_test(NAME rhi.native.xcl_bridge COMMAND p6_xcl_bridge_test
                 ${CMAKE_CURRENT_BINARY_DIR}/xcl-bridge-trace.jsonl)
        if(Python3_Interpreter_FOUND)
            set_tests_properties(rhi.native.xcl_bridge PROPERTIES FIXTURES_SETUP xcl_bridge_trace)
            add_test(NAME rhi.native.xcl_bridge.validate COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/tools/renderer_trace_validate.py
                     ${CMAKE_CURRENT_BINARY_DIR}/xcl-bridge-trace.jsonl)
            set_tests_properties(rhi.native.xcl_bridge.validate
                                 PROPERTIES FIXTURES_REQUIRED xcl_bridge_trace)
        endif()

        set_tests_properties(rhi.warp.root_signature rhi.warp.descriptor_dispatch
                             rhi.warp.transfer_roundtrip rhi.warp.texture_replay rhi.warp.presentation rhi.warp.blit_stress
                             rhi.warp.correctness rhi.warp.memory_manager rhi.heap_allocator
                             rhi.descriptor_allocator rhi.pipeline_cache
                             rhi.warp.scarlett_abi_adapter rhi.native.adopt_device
                             rhi.native.external_commands rhi.native.submission_trace
                             rhi.native.submission_trace.validate rhi.native.xcl_bridge
                             rhi.native.xcl_bridge.validate
                             PROPERTIES TIMEOUT 60)
    endif()
endif()
