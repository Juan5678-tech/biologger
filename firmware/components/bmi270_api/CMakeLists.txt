# ESP-IDF analyse une premiere fois les composants en mode script
# pour identifier leurs dependances.
# FetchContent ne doit pas etre execute pendant cette phase.
if(CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_register()
    return()
endif()

include(FetchContent)

# Version Bosch figee pour conserver un build reproductible.
FetchContent_Declare(
    bosch_bmi270
    GIT_REPOSITORY https://github.com/boschsensortec/BMI270_SensorAPI.git
    GIT_TAG v2.113.0
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE

    # Telecharger les sources sans integrer un eventuel projet CMake
    # du depot Bosch : le composant est enregistre ci-dessous.
    SOURCE_SUBDIR _boartag_no_upstream_cmake
)

FetchContent_MakeAvailable(bosch_bmi270)

idf_component_register(
    SRCS
        "${bosch_bmi270_SOURCE_DIR}/bmi2.c"
        "${bosch_bmi270_SOURCE_DIR}/bmi270.c"
    INCLUDE_DIRS
        "${bosch_bmi270_SOURCE_DIR}"
)