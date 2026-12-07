# Модель, предметные модули, автомобиль, генератор и UI используются из part4/part3.
# TCP-транспорт к UDP-бинарникам не линкуется.
add_library(parking_udp_common STATIC
    src/net.c src/client.c src/session.c src/snapshot.c
    ../part4/src/model.c ../part4/src/car_client.c
    ../part3/common/src/io.c ../part3/common/src/params.c
    ../part3/common/src/queue.c ../part3/common/src/strategy.c
    ../part3/common/src/dispatcher.c ../part3/common/src/traffic.c
    ../part3/common/src/sim_clock.c ../part3/common/src/ui.c
    ../part3/common/src/process_utils.c)
target_include_directories(parking_udp_common PUBLIC include ../part4/include ../part3/common/include)
# Только прежние имена обработчиков сигналов; поведение исходников ролей не меняется.
target_compile_definitions(parking_udp_common PUBLIC tcp_signals=udp_signals tcp_interrupted=udp_interrupted)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/part5")
add_executable(parking_udp_server src/server.c)
target_link_libraries(parking_udp_server PRIVATE parking_udp_common)
set_target_properties(parking_udp_server PROPERTIES OUTPUT_NAME parking_server)
foreach(role car arrivals monitor)
    add_executable(parking_udp_${role} ../part4/src/${role}.c)
    target_link_libraries(parking_udp_${role} PRIVATE parking_udp_common)
    set_target_properties(parking_udp_${role} PROPERTIES OUTPUT_NAME parking_${role})
endforeach()
add_dependencies(parking_udp_arrivals parking_udp_car)
add_custom_target(parking_udp DEPENDS parking_udp_server parking_udp_car parking_udp_arrivals parking_udp_monitor)

foreach(check protocol sessions)
    add_executable(parking_udp_check_${check} EXCLUDE_FROM_ALL tests/check_${check}.c)
    target_link_libraries(parking_udp_check_${check} PRIVATE parking_udp_common)
    target_compile_options(parking_udp_check_${check} PRIVATE -UNDEBUG)
endforeach()
# Та же фактическая модель, что у TCP; общий тест применяется к UDP-библиотеке.
add_executable(parking_udp_check_model EXCLUDE_FROM_ALL ../part4/tests/check_model.c)
target_link_libraries(parking_udp_check_model PRIVATE parking_udp_common)
target_compile_options(parking_udp_check_model PRIVATE -UNDEBUG)
add_custom_target(parking_udp_checks DEPENDS parking_udp_check_protocol parking_udp_check_sessions parking_udp_check_model)
