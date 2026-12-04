cmake_minimum_required(VERSION 3.16)
project(GST_Doom_RV32 LANGUAGES CXX)

add_executable(rv32-doom main.cc rv32_machine.cc gst_circuit_fault.cc)
target_compile_features(rv32-doom PRIVATE cxx_std_17)
target_compile_options(rv32-doom PRIVATE -Wall -Wextra -Wpedantic)

include(CTest)
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/rv32_smoke.cc")
    add_executable(rv32-smoke rv32_smoke.cc rv32_machine.cc gst_circuit_fault.cc)
    target_compile_features(rv32-smoke PRIVATE cxx_std_17)
    target_compile_options(rv32-smoke PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME rv32-machine COMMAND rv32-smoke)
    add_test(NAME rv32-circuit COMMAND rv32-smoke circuit)
    add_test(NAME rv32-gst COMMAND rv32-smoke gst)
endif()

set(G4DOOM_CRT_SOURCE "" CACHE PATH "Geant4Doom source directory for the optional CRT viewer")
if(G4DOOM_CRT_SOURCE)
    find_package(Geant4 11.4 REQUIRED COMPONENTS qt)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)

    add_executable(rv32-doom-crt
        crt_viewer.cc
        "${G4DOOM_CRT_SOURCE}/particle-display.cc"
        "${G4DOOM_CRT_SOURCE}/display-backend.cc")
    target_include_directories(rv32-doom-crt PRIVATE "${G4DOOM_CRT_SOURCE}")
    target_compile_features(rv32-doom-crt PRIVATE cxx_std_17)
    target_link_libraries(rv32-doom-crt PRIVATE
        Geant4::G4interfaces Geant4::G4run Geant4::G4particles Qt6::Widgets)
endif()

