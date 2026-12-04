cmake_minimum_required(VERSION 3.16)

option(PSEUDO_DATA_TEST "Inject synthetic ZC/NW records for UI testing" OFF)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(CMake_CAN_Project_ESP32)
