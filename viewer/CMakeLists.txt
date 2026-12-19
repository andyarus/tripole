find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Qml Quick)

add_executable(tripole-viewer main.cpp)
set_target_properties(tripole-viewer PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC ON)
target_link_libraries(tripole-viewer PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick)

# Both launchers load exactly the same QML files.
set(viewer_files Main.qml Scope.qml Analog.qml protocol.py)
foreach(viewer_file IN LISTS viewer_files)
    configure_file("${viewer_file}" "${CMAKE_CURRENT_BINARY_DIR}/${viewer_file}" COPYONLY)
    if(CMAKE_CONFIGURATION_TYPES)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/${viewer_file}"
             INPUT "${CMAKE_CURRENT_SOURCE_DIR}/${viewer_file}")
    endif()
endforeach()
install(TARGETS tripole-viewer RUNTIME DESTINATION bin)
install(FILES ${viewer_files} DESTINATION bin)
