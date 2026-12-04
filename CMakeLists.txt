cmake_minimum_required(VERSION 3.16)
project(g4_doom LANGUAGES C CXX)

find_package(Geant4 11.4 REQUIRED COMPONENTS qt)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(X11 REQUIRED COMPONENTS Xi)

set(doom_dir "${CMAKE_CURRENT_SOURCE_DIR}/vendor/doomgeneric")
set(doom_sources
    dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop
    d_main d_mode d_net f_finale f_wipe g_game hu_lib hu_stuff info i_cdmus
    i_endoom i_joystick i_scale i_sound i_system i_timer memio m_argv m_bbox
    m_cheat m_config m_controls m_fixed m_menu m_misc m_random p_ceilng
    p_doors p_enemy p_floor p_inter p_lights p_map p_maputl p_mobj p_plats
    p_pspr p_saveg p_setup p_sight p_spec p_switch p_telept p_tick p_user
    r_bsp r_data r_draw r_main r_plane r_segs r_sky r_things sha1 sounds
    statdump st_lib st_stuff s_sound tables v_video wi_stuff w_checksum
    w_file w_main w_wad z_zone w_file_stdc i_input i_video doomgeneric
)
list(TRANSFORM doom_sources PREPEND "${doom_dir}/")
list(TRANSFORM doom_sources APPEND ".c")

add_library(doom_engine OBJECT ${doom_sources})
target_include_directories(doom_engine INTERFACE "${doom_dir}")
target_compile_definitions(doom_engine
    PRIVATE NORMALUNIX LINUX _DEFAULT_SOURCE
    PUBLIC DOOMGENERIC_RESX=320 DOOMGENERIC_RESY=200
)
set_target_properties(doom_engine PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_link_libraries(doom_engine PUBLIC m)

add_executable(g4-doom main.cc doom-state.c particle-display.cc display-backend.cc benchmark.cc relative-mouse.cc)
target_compile_features(g4-doom PRIVATE cxx_std_17)
target_link_options(g4-doom PRIVATE "LINKER:--wrap=D_RegisterLoopCallbacks" "LINKER:--wrap=I_GetEvent" "LINKER:--wrap=I_Quit")
target_link_libraries(g4-doom PRIVATE doom_engine Geant4::G4interfaces Geant4::G4run Geant4::G4particles Qt6::Widgets X11::X11 X11::Xi)
