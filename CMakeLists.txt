cmake_minimum_required(VERSION 3.16)

project(cloud_client VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network Sql Concurrent)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)

add_library(cloud_contracts STATIC
    src/network/frame.cpp
    src/network/frame.h
    src/network/tcp_transport.cpp
    src/network/tcp_transport.h
    src/network/tls_peer_transport.cpp
    src/network/tls_peer_transport.h
    src/network/device_discovery.cpp
    src/network/device_discovery.h
    src/core/types.h
    src/core/contracts.h
    src/storage/local_index.cpp
    src/storage/local_index.h
    src/security/profile_security.cpp
    src/security/profile_security.h
    src/sync/index_exchange.cpp
    src/sync/index_exchange.h
)
target_link_libraries(cloud_contracts PUBLIC Qt6::Network Qt6::Sql Qt6::Concurrent OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(cloud_contracts PUBLIC Advapi32)
endif()
target_include_directories(cloud_contracts PUBLIC src)

add_executable(cloud_client
    src/main.cpp
    src/mainwindow.cpp
    src/mainwindow.h
)

target_link_libraries(cloud_client PRIVATE Qt6::Widgets Qt6::Concurrent cloud_contracts)

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(frame_tests tests/frame_tests.cpp)
    target_link_libraries(frame_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME frame_tests COMMAND frame_tests)
    add_executable(tcp_transport_tests tests/tcp_transport_tests.cpp)
    target_link_libraries(tcp_transport_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME tcp_transport_tests COMMAND tcp_transport_tests)
    add_executable(local_index_tests tests/local_index_tests.cpp)
    target_link_libraries(local_index_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME local_index_tests COMMAND local_index_tests)
    add_executable(mainwindow_tests tests/mainwindow_tests.cpp src/mainwindow.cpp src/mainwindow.h)
    target_link_libraries(mainwindow_tests PRIVATE Qt6::Widgets Qt6::Concurrent Qt6::Test cloud_contracts)
    add_test(NAME mainwindow_tests COMMAND mainwindow_tests)
    set_tests_properties(mainwindow_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(profile_security_tests tests/profile_security_tests.cpp)
    target_link_libraries(profile_security_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME profile_security_tests COMMAND profile_security_tests)
    add_executable(tls_peer_transport_tests tests/tls_peer_transport_tests.cpp)
    target_link_libraries(tls_peer_transport_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME tls_peer_transport_tests COMMAND tls_peer_transport_tests)
    add_executable(index_exchange_tests tests/index_exchange_tests.cpp)
    target_link_libraries(index_exchange_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME index_exchange_tests COMMAND index_exchange_tests)
    add_executable(device_discovery_tests tests/device_discovery_tests.cpp)
    target_link_libraries(device_discovery_tests PRIVATE cloud_contracts Qt6::Test)
    add_test(NAME device_discovery_tests COMMAND device_discovery_tests)
endif()
