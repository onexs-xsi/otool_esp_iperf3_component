cmake_minimum_required(VERSION 3.16)

# NOTE: To use this example standalone, you need:
# - Either use it within a project that has otool_esp_iperf3_component as a component
# - Or copy the component to your project's components/ directory
#
# For standalone use, set EXTRA_COMPONENT_DIRS to point to the component:
#   idf.py -DEXTRA_COMPONENT_DIRS=../.. build

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(otool_esp_iperf3_basic_client)
