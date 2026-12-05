# Offline integration contract for Player + a simulated Spotify Desktop remote output.
# No Spotify client, GSMTC session or physical audio device is required.
add_executable(spotify_output_test spotify_output_test.cpp)
target_link_libraries(spotify_output_test PRIVATE st_player st_catalog st_core)
