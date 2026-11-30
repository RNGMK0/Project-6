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

add_library(project6_shader_container STATIC src/shader_container.cpp)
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

    add_executable(rhi_linear_texture_test tests/linear_texture.cpp)
    target_link_libraries(rhi_linear_texture_test PRIVATE project6_linear_texture)
    add_test(NAME rhi.linear_texture COMMAND rhi_linear_texture_test)

    add_executable(p6_xbox_texture_layout_test tests/xbox_texture_layout.cpp)
    target_link_libraries(p6_xbox_texture_layout_test PRIVATE project6_xbox_texture_layout)
    add_test(NAME rhi.xbox_texture_layout COMMAND p6_xbox_texture_layout_test)
endif()

if(WIN32)
    add_library(project6_rhi STATIC src/d3d12_device.cpp src/d3d12_descriptor_slots.cpp
                                    src/d3d12_descriptor_pool.cpp
                                    src/d3d12_root_signature.cpp src/memory_contracts.cpp
                                    src/texture_replay.cpp)
    target_include_directories(project6_rhi PUBLIC include)
    target_compile_features(project6_rhi PUBLIC cxx_std_20)
    target_compile_definitions(project6_rhi PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(project6_rhi PUBLIC project6_descriptors project6_linear_texture project6_vram
                          project6_pipeline_cache
                          PRIVATE project6_constants d3d12 dxgi d3dcompiler user32 psapi)

    add_library(project6_scarlett_abi STATIC src/scarlett_rhi_adapter.cpp)
    target_include_directories(project6_scarlett_abi PUBLIC include)
    target_compile_features(project6_scarlett_abi PUBLIC cxx_std_20)
    target_link_libraries(project6_scarlett_abi PUBLIC project6_rhi project6_xbox_texture_layout
                          project6_shader_container)

    if(BUILD_TESTING)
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
        target_compile_definitions(rhi_memory_manager_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(rhi_memory_manager_test PRIVATE project6_rhi)
        add_test(NAME rhi.warp.memory_manager COMMAND rhi_memory_manager_test --warp)
        add_test(NAME rhi.heap_allocator COMMAND rhi_memory_manager_test --allocator-only)

        add_executable(p6_scarlett_abi_test tests/scarlett_abi_adapter.cpp)
        target_link_libraries(p6_scarlett_abi_test PRIVATE project6_scarlett_abi)
        add_test(NAME rhi.warp.scarlett_abi_adapter COMMAND p6_scarlett_abi_test --warp)

        set_tests_properties(rhi.warp.root_signature rhi.warp.descriptor_dispatch
                             rhi.warp.transfer_roundtrip rhi.warp.texture_replay rhi.warp.presentation rhi.warp.blit_stress
                             rhi.warp.correctness rhi.warp.memory_manager rhi.heap_allocator
                             rhi.descriptor_allocator rhi.pipeline_cache
                             rhi.warp.scarlett_abi_adapter
                             PROPERTIES TIMEOUT 60)
    endif()
endif()
