include(FetchContent)
FetchContent_Declare(heisha_sodium
    GIT_REPOSITORY https://github.com/esphome-libs/libsodium.git
    GIT_TAG 95c5e60d991b3f735619da8a307951c0483ef567
    GIT_SUBMODULES libsodium
    PATCH_COMMAND git -C libsodium checkout -- .
    COMMAND git -C libsodium clean -fd
    COMMAND sh patches/apply.sh)
FetchContent_MakeAvailable(heisha_sodium)
FetchContent_Declare(heisha_noise
    GIT_REPOSITORY https://github.com/esphome-libs/noise-c.git
    GIT_TAG e6c00142f34ce52d32ef24b9128410729c21a8fb)
FetchContent_MakeAvailable(heisha_noise)
set_target_properties(sodium noise_c PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(noise_c PRIVATE NOISE_USE_CUSTOM_RAND=0 NOISE_USE_FALLBACK=0 NOISE_USE_HFS=0)
