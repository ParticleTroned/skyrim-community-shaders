include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Menu.cpp" source)
extract_between("${source}" "bool Menu::HasUnsavedTheme(" "std::vector<std::string> Menu::DiscoverThemes(" "theme_dirty_under_test.h")
